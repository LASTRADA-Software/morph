// SPDX-License-Identifier: Apache-2.0

#include <exception>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "morph/core/backend.hpp"
#include "morph/core/effects.hpp"
#include "morph/core/logger.hpp"
#include "morph/core/strand.hpp"
#include "morph/jobs/detail/runner.hpp"

/// @file
/// One step's run: the instance, its action gate, the dispatch, and what follows an execute's end on either backend.

namespace morph::jobs::detail {

namespace {

using ::morph::exec::detail::TaskResumer;

/// @brief Everything a step carries from its start to its end.
struct StepRun {
    std::shared_ptr<IJobHost> host;
    std::shared_ptr<StepCall const> call;
    std::function<void(StepOutcome)> done;
    OpenedStep opened;
    std::shared_ptr<::morph::procedure::detail::IProcedureHost> procedures;
    std::shared_ptr<::morph::exec::detail::ModelStrands> strands;
    ::morph::backend::detail::RunInstruments instruments;
};

/// @brief Announces what the step changed, as an execute's changes are. A failure is logged and goes no further.
void announceChanges(StepRun const& run, std::string_view result,
                     std::optional<::morph::model::detail::ProcedureReport> const& procedure) {
    try {
        std::string const& model = run.call->action->modelType;
        auto changes = ::morph::effects::detail::deriveChangesWith(
            ::morph::effects::detail::resolved(), run.call->action->actionType, result,
            [&] {
                auto const& key = run.call->action->instanceKey;
                return ::morph::effects::InstanceChange{
                    .modelType = model,
                    .instance = run.opened.ref.mid.v,
                    .primary = key != nullptr ? key(run.call->payload) : std::string{}};
            },
            [&](std::string_view acquiredModel, ::morph::effects::Changes& into) {
                if (!procedure) {
                    return;
                }
                for (auto const& acquired : procedure->acquired) {
                    if (acquired.modelType == acquiredModel) {
                        ::morph::effects::detail::addInstanceChange(
                            into, ::morph::effects::InstanceChange{.modelType = acquired.modelType,
                                                                   .instance = acquired.instance,
                                                                   .primary = acquired.primary});
                    }
                }
            });
        if (!changes.empty()) {
            run.host->announce(std::move(changes), run.call->session.principal);
        }
    } catch (std::exception const& error) {
        ::morph::log::logError("[jobs] the changes of {} were not announced: {}", run.call->origin.text, error.what());
    }
}

/// @brief Ends the step: hydration, changes, the gate, the instance's reference, then the outcome. On the strand.
void finish(StepRun& run, std::string result, std::exception_ptr const& error) {
    auto& holder = *run.opened.ref.holder;
    auto const unrecorded = ::morph::model::detail::resultOfUnrecorded(error);
    bool const reachedModel = !holder.takeRefusedBeforeModel();
    if (run.opened.ref.created && reachedModel) {
        run.opened.ref.created->settle(error == nullptr || unrecorded.has_value());
    }
    run.instruments.end(error == nullptr, run.call->action->modelType, run.call->action->actionType);
    auto const procedure = holder.takeProcedureReport();
    if (error == nullptr) {
        announceChanges(run, result, procedure);
    } else if (unrecorded) {
        announceChanges(run, *unrecorded, procedure);
    } else if (procedure && !procedure->commit.empty()) {
        announceChanges(run, {}, procedure);
    }
    std::shared_ptr<std::string> file;
    if (auto bytes = holder.takeFile()) {
        file = std::make_shared<std::string>(std::move(*bytes));
    }
    holder.actionGate().leave();
    if (run.opened.shared) {
        run.procedures->releaseShared(run.opened.ref.mid);
    }
    run.done(StepOutcome{.reached = true, .result = std::move(result), .file = std::move(file), .error = error});
}

/// @brief Runs an ordinary handler. On the strand, holding the gate.
void startOrdinary(StepRun& run) {
    StepCall const& call = *run.call;
    run.instruments.begin(call.session.requestId, call.action->modelType, call.action->actionType);
    std::string result;
    std::exception_ptr error;
    try {
        ::morph::session::detail::ScopedContext const session{call.session};
        ::morph::session::detail::ScopedOrigin const origin{&call.origin};
        std::optional<::morph::table::TableRuntimeScope> tables;
        if (auto const* runtime = run.host->tables()) {
            tables.emplace(*runtime);
        }
        result = run.host->dispatcher().dispatch(call.action->modelType, call.action->actionType,
                                                 *run.opened.ref.holder, call.payload);
    } catch (...) {
        error = std::current_exception();
    }
    finish(run, std::move(result), error);
}

/// @brief Starts a Task handler. On the strand, holding the gate.
void startTask(std::shared_ptr<StepRun> const& run) {
    StepCall const& call = *run->call;
    run->instruments.begin(call.session.requestId, call.action->modelType, call.action->actionType);
    std::shared_ptr<TaskResumer> executor;
    auto const mid = run->opened.ref.mid;
    try {
        ::morph::session::detail::ScopedContext const session{call.session};
        ::morph::session::detail::ScopedOrigin const origin{&call.origin};
        std::optional<::morph::table::TableRuntimeScope> tables;
        if (auto const* runtime = run->host->tables()) {
            tables.emplace(*runtime);
        }
        ::morph::procedure::detail::HostScope const hostScope{run->procedures};
        executor = std::make_shared<TaskResumer>(run->strands, mid, call.session, call.origin);
        run->strands->enroll(mid, executor);
        run->host->dispatcher().dispatchAsync(
            call.action->modelType, call.action->actionType, *run->opened.ref.holder, call.payload, executor,
            call.stop->get_token(),
            [run, mid, resumer = executor.get()](std::string result, std::exception_ptr error) {
                // A handler can end on another executor; leaving the gate belongs on the strand.
                auto const strands = run->strands;
                strands->withdraw(mid, resumer);
                strands->runOnStrand(
                    mid, [run, result = std::move(result), error = std::move(error)] { finish(*run, result, error); });
            });
    } catch (...) {
        run->strands->withdraw(mid, executor.get());
        finish(*run, {}, std::current_exception());
    }
}

}  // namespace

void runStep(std::shared_ptr<IJobHost> const& host, std::shared_ptr<StepCall const> call,
             std::function<void(StepOutcome)> done) {
    auto run = std::make_shared<StepRun>();
    run->host = host;
    run->call = std::move(call);
    run->done = std::move(done);
    run->procedures = host->procedures();
    run->strands = run->procedures->strands();
    host->open(*run->call, [run](OpenedStep opened) {
        if (!opened.ref.holder) {
            run->done(StepOutcome{.unauthorized = opened.unauthorized, .error = opened.error});
            return;
        }
        run->opened = std::move(opened);
        run->instruments.admitted();
        auto const& action = *run->call->action;
        bool const isTask = run->host->dispatcher().dispatchesAsync(action.modelType, action.actionType);
        run->strands->post(run->opened.ref.mid, [run, isTask] {
            run->opened.ref.holder->actionGate().enter([run, isTask] {
                if (isTask) {
                    startTask(run);
                } else {
                    startOrdinary(*run);
                }
            });
        });
    });
}

}  // namespace morph::jobs::detail
