// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <exception>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "../attributes.hpp"
#include "../core/action_refusal.hpp"
#include "../core/completion.hpp"
#include "../core/confirmed_call.hpp"
#include "../core/executor.hpp"
#include "interpreter.hpp"

/// @file
/// The client's side of two-step confirmations for every call a screen makes: a `Dispatcher` that asks what an action
/// asks and sends the call again with the answer. See `docs/spec/core/confirmations.md`.

namespace morph::ui {

/// @brief A `Dispatcher` that puts each question an action asks to an `Asker`, and answers the call by sending it
/// again.
///
/// The caller's completion stays pending until the last attempt settles, so a mutation stays `pending` and a table
/// cell `stale` while the person thinks. Without an asker, and for an evaluation, the question is the call's failure,
/// which a screen words as any refusal.
///
/// A question belongs to the principal whose call asked it. After `principalChanged` an answer to an earlier one sends
/// nothing, and its call is rejected.
///
/// Single-threaded: every call runs on the owner the replies are delivered on.
class ConfirmingDispatcher final : public Dispatcher {
public:
    /// @brief Asks around @p inner, delivering on @p owner.
    /// @param inner The dispatcher calls go through. Borrowed: it must outlive this one and every channel it bound.
    /// @param owner The executor replies are delivered on: the runtime's owner. Borrowed.
    ConfirmingDispatcher(Dispatcher& inner MORPH_LIFETIMEBOUND, exec::IExecutor* owner MORPH_LIFETIMEBOUND)
        : _inner{&inner}, _state{std::make_shared<State>(State{.owner = owner, .ask = {}, .era = 0})} {}

    /// @brief Binds through the wrapped dispatcher.
    /// @param typeId      The model's registered type id.
    /// @param sharing     Private, or shared.
    /// @param instanceKey For a shared binding, the instance key; empty for the model's shared singleton.
    /// @return A channel whose calls ask.
    [[nodiscard]] std::shared_ptr<ModelChannel> bind(std::string const& typeId, bridge::BindSharing sharing,
                                                     std::string const& instanceKey) override {
        return std::make_shared<Channel>(_inner->bind(typeId, sharing, instanceKey), _state);
    }

    /// @brief Sets what asks. A question asked already keeps the asker it went to.
    /// @param ask The asker; empty for none.
    void setAsker(model::Asker ask) { _state->ask = std::move(ask); }

    /// @brief The code of the refusal a call is rejected with whose question another principal answered.
    static constexpr std::string_view kPrincipalChangedCode = "morph.confirm.principalChanged";

    /// @brief Another principal is signed in, or none: the answer to a question asked before is not sent.
    void principalChanged() { ++_state->era; }

private:
    struct State {
        exec::IExecutor* owner;
        model::Asker ask;
        std::uint64_t era;  // Moves on with every change of the principal.
    };

    class Channel final : public ModelChannel {
    public:
        Channel(std::shared_ptr<ModelChannel> inner, std::shared_ptr<State> state)
            : _inner{std::move(inner)}, _state{std::move(state)} {}

        [[nodiscard]] ChannelFacts facts() const override { return _inner->facts(); }

        [[nodiscard]] async::Completion<std::string> execute(std::string const& actionId, std::string const& bodyJson,
                                                             CallOptions options) override {
            if (options.evaluate || !_state->ask) {
                return _inner->execute(actionId, bodyJson, std::move(options));
            }
            session::Answers known = options.answers;
            return model::detail::ConfirmedCall<std::string>::start(
                _state->owner,
                [inner = _inner, actionId, bodyJson, options = std::move(options)](session::Answers const& answers) {
                    CallOptions attempt = options;
                    attempt.answers = answers;
                    return inner->execute(actionId, bodyJson, std::move(attempt));
                },
                _state->ask,
                [state = std::weak_ptr<State>{_state}, era = _state->era]() -> std::exception_ptr {
                    auto const current = state.lock();
                    if (current && current->era == era) {
                        return nullptr;
                    }
                    return std::make_exception_ptr(
                        model::ActionRefusal{std::string{kPrincipalChangedCode},
                                             {},
                                             "This was asked of another user, and the answer was not sent."});
                },
                std::move(known));
        }

    private:
        std::shared_ptr<ModelChannel> _inner;
        std::shared_ptr<State> _state;
    };

    Dispatcher* _inner;
    std::shared_ptr<State> _state;
};

}  // namespace morph::ui
