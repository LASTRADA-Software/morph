// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <algorithm>
#include <cassert>
#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "../core/action_refusal.hpp"
#include "../core/model_facts.hpp"
#include "../core/model_key.hpp"
#include "../core/registry.hpp"
#include "../util/datetime.hpp"
#include "../util/json_write.hpp"
#include "morph/export.hpp"

/// @file
/// @brief The types of a job, the registration that makes an action one, and `prepare`, which builds its row.
///
/// Specified in `docs/spec/core/jobs.md`, which also names the parts of it that are built.

namespace morph::procedure {
struct Procedures;
}  // namespace morph::procedure

namespace morph::jobs {

/// @brief How far a job has come, as its last step reported it.
struct Progress {
    /// @brief How much is done.
    std::int64_t done = 0;
    /// @brief How much there is; 0 when that is not known.
    std::int64_t total = 0;
    /// @brief Optional: a message catalogue key that says what is being done.
    std::string code;
    /// @brief The arguments of `code`, as a refusal's.
    std::vector<::morph::model::RefusalArg> args;
};

/// @brief What a stepped action returns: the job's result, or where its next step starts. Exactly one of the two is
///        engaged.
/// @tparam R The job's result.
/// @tparam C The cursor. The action takes it back in its member `std::optional<C> resume`.
template <typename R, typename C>
struct Step {
    /// @brief The job is finished, with this result.
    std::optional<R> result;
    /// @brief The job goes on from here.
    std::optional<C> next;
    /// @brief How far the job is after this step.
    Progress progress;
};

/// @brief A file as a job's result: what an action returns, or the `result` of its last `Step`.
///
/// Its bytes are in no JSON: the runner gives them to `JobsConfig::files` for the job's principal, and `JobView::file`
/// has the reference. An action that returns one runs only as a job (`morph.jobs.onlyAsJob`).
struct File {
    /// @brief The file's name.
    std::string name;
    /// @brief Its media type.
    std::string type;
    /// @brief Its content.
    std::string bytes;
    /// @brief Its size in bytes, as its JSON has it. The framework sets it.
    std::int64_t size = 0;
};

/// @brief Which jobs never overlap. Of the jobs in one lane, at most one has begun and not ended.
enum class Lane : std::uint8_t {
    /// @brief The job is in no lane.
    Free = 0,
    /// @brief One lane for each model, action and principal.
    PerPrincipal = 1,
    /// @brief One lane for each model and action.
    PerAction = 2,
};

/// @brief That an action may be run again for the same step, how often and how soon.
///
/// Only an action whose step has the same effect run twice as run once may be registered with one.
struct Repeat {
    /// @brief How often a step is run at most, the first time included: 2 to 100.
    int attempts = 5;
    /// @brief The wait before the second attempt, doubled after each failure: 1 ms to 24 h, at most `most`.
    std::chrono::milliseconds first{10'000};
    /// @brief The longest wait between two attempts: 1 ms to 24 h.
    std::chrono::milliseconds most{3'600'000};

    /// @brief Whether two are the same.
    /// @param other The other one.
    /// @return `true` when every member is equal.
    [[nodiscard]] constexpr bool operator==(Repeat const& other) const noexcept = default;
};

/// @brief How the jobs of an action behave; the third argument of `BRIDGE_REGISTER_JOB`.
struct JobOptions {
    /// @brief Whether a client may start a job of the action, with `Start<Action>`. Needs `morph/jobs/jobs.hpp`.
    bool startable = false;
    /// @brief Which jobs of the action never overlap.
    Lane lane = Lane::Free;
    /// @brief Absent: no step is ever run again by itself, and an interrupted one fails the job.
    std::optional<Repeat> repeat;
    /// @brief How long one step may take: 1 ms to 24 h.
    std::chrono::milliseconds stepTimeout{600'000};
    /// @brief How long the job is kept after it ended: 1 minute to 3650 days.
    std::chrono::seconds keepFor{604'800};

    /// @brief Whether two are the same.
    /// @param other The other one.
    /// @return `true` when every member is equal.
    [[nodiscard]] constexpr bool operator==(JobOptions const& other) const noexcept = default;
};

/// @brief Where a job stands. The numbers are stored, so they never change their meaning.
enum class JobState : std::uint8_t {
    /// @brief It has taken no step since it was queued.
    Queued = 0,
    /// @brief It has begun and not ended, whether or not a step runs at this moment.
    Running = 1,
    /// @brief It takes no step until it is resumed.
    Paused = 2,
    /// @brief It ended with its result.
    Succeeded = 3,
    /// @brief It ended with an error.
    Failed = 4,
    /// @brief It was cancelled.
    Cancelled = 5,
};

/// @brief Whether a job in @p state has ended.
/// @param state The state.
/// @return `true` for `Succeeded`, `Failed` and `Cancelled`. A state this build does not know has not ended, so that
///         nothing removes its row.
[[nodiscard]] constexpr bool hasEnded(JobState state) noexcept {
    switch (state) {
        case JobState::Succeeded:
        case JobState::Failed:
        case JobState::Cancelled:
            return true;
        case JobState::Queued:
        case JobState::Running:
        case JobState::Paused:
        default:  // a number a newer build stored
            return false;
    }
}

/// @brief What was asked of a job while a step of it ran. The numbers are stored, so they never change their meaning.
enum class Requested : std::uint8_t {
    /// @brief Nothing.
    Nothing = 0,
    /// @brief To pause after the step.
    Pause = 1,
    /// @brief To end, cancelled, after the step.
    Cancel = 2,
};

/// @brief Why a job failed.
struct JobError {
    /// @brief The refusal's code, or empty for an error that has only a message.
    std::string code;
    /// @brief The code's named arguments.
    std::vector<::morph::model::RefusalArg> args;
    /// @brief The text a client may see.
    std::string message;
};

/// @brief The file a job left as its result. Its bytes are in the application's file store.
struct JobFile {
    /// @brief The file store's reference.
    std::string ref;
    /// @brief The file's name.
    std::string name;
    /// @brief Its media type.
    std::string type;
    /// @brief Its size in bytes.
    std::int64_t size = 0;
};

/// @brief A job as the store keeps it. A store must keep every member; each says when a store also reads it.
///
/// It is read into a fresh object: a member a store's text does not have is the default given here.
struct JobRecord {
    /// @brief `job:` and 32 hex digits, unique everywhere. Read by the store.
    std::string id;
    /// @brief Whom the job belongs to and runs as. Read by the store.
    std::string principal;
    /// @brief When not empty, unique together with `principal` among the rows kept. Read by the store.
    std::string dedupKey;
    /// @brief The lane, or empty for none. Read by the store.
    std::string lane;
    /// @brief Where the job stands. Read by the store.
    JobState state = JobState::Queued;
    /// @brief Whether it took a step since it was queued, and so holds its lane. Read by the store.
    bool begun = false;
    /// @brief When it was created. Read by the store.
    ::morph::time::Timestamp createdAt;
    /// @brief It takes no step before this. Read by the store.
    ::morph::time::Timestamp readyAt;
    /// @brief When its first step started.
    ::morph::time::Timestamp startedAt;
    /// @brief When it ended.
    ::morph::time::Timestamp finishedAt;
    /// @brief When its row may be removed; set when it ends. Read by the store.
    ::morph::time::Timestamp expiresAt;
    /// @brief The id of the schedule that queued it, or empty. Read by the store.
    std::string schedule;
    /// @brief Who asked for it, when that is not `principal`.
    std::string startedBy;
    /// @brief The type id of the model its action runs on. Read by the store.
    std::string modelType;
    /// @brief The type id of its action. Read by the store.
    std::string actionType;
    /// @brief The action as JSON, the cursor in its member `resume`.
    std::string payload;
    /// @brief The fingerprint of the payload's shape.
    std::string schema;
    /// @brief The locale its steps run with.
    std::string locale;
    /// @brief The session metadata its steps run with.
    std::map<std::string, std::string> metadata;
    /// @brief What was asked of it while a step ran.
    Requested requested = Requested::Nothing;
    /// @brief The number of its current step.
    std::int64_t step = 1;
    /// @brief How often its current step was started.
    std::int32_t attempt = 0;
    /// @brief Whether it failed and what its last step wrote is not known.
    bool mayHaveRun = false;
    /// @brief How far it is.
    Progress progress;
    /// @brief Why it failed.
    std::optional<JobError> error;
    /// @brief Its result as JSON.
    std::string result;
    /// @brief Its result as a file.
    std::optional<JobFile> file;
};

/// @brief The longest `dedupKey`, in bytes.
inline constexpr std::size_t kMaxDedupKeyBytes = 256;

/// @brief What the caller of `prepare` says about the job beside its action.
struct PrepareOptions {
    /// @brief Whom the job belongs to and runs as.
    std::string principal;
    /// @brief Allows an empty `principal`.
    bool anonymous = false;
    /// @brief When not empty, a second insert with the same key and principal stores nothing. At most
    ///        `kMaxDedupKeyBytes` bytes, and not beginning with `schedule:`, which the framework uses.
    std::string dedupKey;
    /// @brief The job takes no step before this; empty: at once.
    ::morph::time::Timestamp readyAt;
    /// @brief The locale its steps run with.
    std::string locale;
};

}  // namespace morph::jobs

/// @cond detail
template <>
struct glz::meta<morph::jobs::File> {
    using T = morph::jobs::File;
    static constexpr auto value = object("name", &T::name, "type", &T::type, "size", &T::size);
};

namespace morph::model::detail {

template <>
struct ResultFile<::morph::jobs::File> {
    static constexpr bool kCarries = true;
    static std::optional<std::string> takeBytes(::morph::jobs::File& file) {
        file.size = static_cast<std::int64_t>(file.bytes.size());
        return std::move(file.bytes);
    }
};
template <typename Cursor>
struct ResultFile<::morph::jobs::Step<::morph::jobs::File, Cursor>> {
    static constexpr bool kCarries = true;
    static std::optional<std::string> takeBytes(::morph::jobs::Step<::morph::jobs::File, Cursor>& step) {
        return step.result ? ResultFile<::morph::jobs::File>::takeBytes(*step.result) : std::nullopt;
    }
};

}  // namespace morph::model::detail
/// @endcond

namespace morph::jobs {

/// @cond detail
namespace detail {

template <typename T>
inline constexpr bool isStep = false;
template <typename R, typename C>
inline constexpr bool isStep<Step<R, C>> = true;

template <typename T>
inline constexpr bool isOptional = false;
template <typename T>
inline constexpr bool isOptional<std::optional<T>> = true;

/// How an action and its result fit together as a job.
enum class Shape : std::uint8_t { OneStep, Stepped, Mismatched };

template <typename Action>
consteval bool hasOptionalResume() {
    if constexpr (requires { &Action::resume; }) {
        return isOptional<std::remove_cvref_t<decltype(std::declval<Action const&>().resume)>>;
    } else {
        return false;
    }
}

template <typename Action, typename Result>
struct ShapeOf {
    static constexpr Shape value = hasOptionalResume<Action>() ? Shape::Mismatched : Shape::OneStep;
};
template <typename Action, typename R, typename C>
struct ShapeOf<Action, Step<R, C>> {
    static constexpr Shape value = [] {
        if constexpr (requires(Action const& action) {
                          { action.resume } -> std::same_as<std::optional<C> const&>;
                      }) {
            return Shape::Stepped;
        } else {
            return Shape::Mismatched;
        }
    }();
};

/// Whether a step knows which instance to run on: a temporary one, or the one the payload's key names.
template <typename Model, typename Action>
inline constexpr bool hasInstance =
    std::same_as<Model, ::morph::procedure::Procedures> || ::morph::model::ModelFacts<Model>::stateless ||
    (::morph::model::KeyedModel<Model> && ::morph::model::detail::PayloadKeyed<Action>);

[[nodiscard]] constexpr bool repeatInRange(JobOptions const& options) noexcept {
    constexpr std::chrono::milliseconds kLongest{std::chrono::hours{24}};
    return !options.repeat || (options.repeat->attempts >= 2 && options.repeat->attempts <= 100 &&
                               options.repeat->first >= std::chrono::milliseconds{1} &&
                               options.repeat->first <= options.repeat->most && options.repeat->most <= kLongest);
}

[[nodiscard]] constexpr bool timesInRange(JobOptions const& options) noexcept {
    return options.stepTimeout >= std::chrono::milliseconds{1} && options.stepTimeout <= std::chrono::hours{24} &&
           options.keepFor >= std::chrono::minutes{1} && options.keepFor <= std::chrono::days{3650};
}

[[nodiscard]] constexpr bool laneKnown(JobOptions const& options) noexcept {
    return options.lane == Lane::Free || options.lane == Lane::PerPrincipal || options.lane == Lane::PerAction;
}

/// Specialised by `BRIDGE_REGISTER_JOB`; `options` are that registration's.
template <typename Model, typename Action>
struct JobTraits;

template <typename Model, typename Action>
concept RegisteredJob = requires { JobTraits<Model, Action>::options; };

/// The longest cursor, as JSON.
inline constexpr std::size_t kMaxCursorBytes = std::size_t{64} * 1024;
/// The longest result, as JSON.
inline constexpr std::size_t kMaxResultBytes = std::size_t{1024} * 1024;

/// What a step's result means for its job: one of `result`, `payload` and `refusal`.
struct StepEnd {
    /// The job's result as JSON: the job is finished.
    std::optional<std::string> result;
    /// The payload of the next step.
    std::optional<std::string> payload;
    /// The code the job fails with.
    std::string_view refusal;
    /// Absent for an action that is not stepped.
    std::optional<Progress> progress;
};

/// @p progress with each number moved to the nearest valid one.
[[nodiscard]] constexpr Progress clamped(Progress progress) {
    progress.total = std::max<std::int64_t>(progress.total, 0);
    progress.done = std::max<std::int64_t>(progress.done, 0);
    if (progress.total > 0) {
        progress.done = std::min(progress.done, progress.total);
    }
    return progress;
}

/// Reads what the stepped action @p Action returned, and writes the next step's payload.
template <typename Action>
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): both JSON, the step's payload and what the step returned
[[nodiscard]] StepEnd endStep(std::string_view payload, std::string_view resultJson) {
    using Traits = ::morph::model::ActionTraits<Action>;
    auto step = Traits::resultFromJson(resultJson);
    StepEnd end;
    end.progress = clamped(std::move(step.progress));
    if (step.result.has_value() == step.next.has_value()) {
        end.refusal = "morph.jobs.badStep";
    } else if (step.result) {
        end.result = ::morph::json::write(*step.result).value();
    } else {
        auto const next = ::morph::json::write(*step.next).value();
        Action action = Traits::fromJson(payload);
        if (next.size() > kMaxCursorBytes) {
            end.refusal = "morph.jobs.cursorTooLarge";
        } else if (action.resume && ::morph::json::write(*action.resume).value() == next) {
            end.refusal = "morph.jobs.noProgress";
        } else {
            action.resume = std::move(step.next);
            end.payload = Traits::toJson(action);
        }
    }
    return end;
}

/// One registered job action.
struct Registration {
    std::string modelType;
    std::string actionType;
    JobOptions options;
    /// Whether its result is a `File`.
    bool file = false;
    /// Reads a step's result; null for an action that is not stepped.
    StepEnd (*endStep)(std::string_view payload, std::string_view resultJson) = nullptr;
    /// The key of the instance a payload names; null when the step runs on a temporary one.
    std::string (*instanceKey)(std::string_view payload) = nullptr;
    /// The fingerprint of the payload's shape in this build.
    std::string schema;
};

/// The job actions of a process, by model and action id. Written during static initialisation only.
class Registry {
public:
    /// Adds @p entry. The same model and action again with the same options is one registration; with other options it
    /// throws `std::logic_error` and changes nothing.
    MORPH_API void add(Registration entry);
    /// The registration of @p actionType on @p modelType, or null.
    [[nodiscard]] MORPH_API Registration const* find(std::string_view modelType, std::string_view actionType) const;
    /// Every registration.
    [[nodiscard]] std::vector<Registration> const& all() const noexcept MORPH_LIFETIMEBOUND { return _entries; }

private:
    std::vector<Registration> _entries;
};

/// The process-wide registry.
MORPH_API Registry& registry();

/// The type id of the model `Jobs`.
inline constexpr std::string_view kJobsTypeId = "morph.Jobs";
/// What the id of a `Start` action begins with; the id of the action it starts follows.
inline constexpr std::string_view kStartPrefix = "Start.";

/// A model and an action, by id.
struct ActionIds {
    std::string_view modelType;
    std::string_view actionType;
};

/// Whether (@p modelType, @p actionType) is a `Start` action.
[[nodiscard]] constexpr bool isStart(std::string_view modelType, std::string_view actionType) noexcept {
    return modelType == kJobsTypeId && actionType.starts_with(kStartPrefix);
}

/// The action an authorizer is asked about for (@p modelType, @p actionType): the action a `Start` starts, else the
/// same one. The views point into the arguments or the registry.
[[nodiscard]] MORPH_API ActionIds judgedAs(std::string_view modelType MORPH_LIFETIMEBOUND,
                                           std::string_view actionType MORPH_LIFETIMEBOUND);

/// Registers `Start<Action>`. Defined in `morph/jobs/jobs.hpp`.
template <typename Action>
bool registerStartOnce();

/// Registers `Start<Action>` when @p Startable.
template <typename Action, bool Startable>
bool registerStartIf() {
    if constexpr (Startable) {
        return registerStartOnce<Action>();
    } else {
        return false;
    }
}

template <typename Model, typename Action>
bool registerJobOnce(JobOptions options) {
    using Result = ::morph::model::ActionTraits<Action>::Result;
    if constexpr (!std::same_as<Model, ::morph::procedure::Procedures>) {
        static_assert(
            requires(Model& model, Action const& action) { model.execute(action); },
            "BRIDGE_REGISTER_JOB: the model must execute the action");
    }
    // NOLINTNEXTLINE(misc-static-assert,cert-dcl03-c)
    assert(!::morph::model::registrationPhaseClosed() &&
           "registerJobOnce: registration after the registration phase closed. Load and register plugin modules "
           "before the first dispatch.");
    Registration entry{.modelType = std::string{::morph::model::ModelTraits<Model>::typeId()},
                       .actionType = std::string{::morph::model::ActionTraits<Action>::typeId()},
                       .options = options,
                       .schema = ::morph::model::ActionTraits<Action>::payloadSchema()};
    if constexpr (ShapeOf<Action, Result>::value == Shape::Stepped) {
        entry.endStep = &endStep<Action>;
    }
    entry.file = ::morph::model::detail::ResultFile<Result>::kCarries;
    if constexpr (!std::same_as<Model, ::morph::procedure::Procedures> &&
                  !::morph::model::ModelFacts<Model>::stateless) {
        entry.instanceKey = [](std::string_view payload) {
            return ::morph::model::ActionKeyTraits<Action>::key(
                ::morph::model::ActionTraits<Action>::fromJson(payload));
        };
    }
    try {
        registry().add(std::move(entry));
    } catch (std::logic_error const& error) {
        // Said here: the exception would leave a static initialiser, and Windows ends such a program without its text.
        ::morph::model::detail::abortRegistration(error);
    }
    return true;
}

/// What `prepare` knows from the types.
struct PreparedAction {
    std::string_view modelType;
    std::string_view actionType;
    Lane lane = Lane::Free;
    std::string payload;
    std::string schema;
};

[[nodiscard]] MORPH_API JobRecord prepareRow(PreparedAction action, PrepareOptions options);

}  // namespace detail
/// @endcond

/// @brief Builds the row of a job, for the caller to store in its own transaction. Reads and writes no store.
/// @tparam Model  The model the action runs on.
/// @tparam Action The action; `BRIDGE_REGISTER_JOB` must have registered it on @p Model.
/// @param action  The action to run.
/// @param options Whose job it is, and when it may start.
/// @return The row, `Queued`, with a new id.
/// @throws std::invalid_argument when the principal is empty and `anonymous` is not set, or the `dedupKey` is too long
///         or begins with `schedule:`.
template <typename Model, typename Action>
[[nodiscard]] JobRecord prepare(Action const& action, PrepareOptions options) {
    static_assert(detail::RegisteredJob<Model, Action>,
                  "prepare: the action is not registered as a job of this model; see BRIDGE_REGISTER_JOB");
    using Traits = ::morph::model::ActionTraits<Action>;
    return detail::prepareRow({.modelType = ::morph::model::ModelTraits<Model>::typeId(),
                               .actionType = Traits::typeId(),
                               .lane = detail::JobTraits<Model, Action>::options.lane,
                               .payload = Traits::toJson(action),
                               .schema = Traits::payloadSchema()},
                              std::move(options));
}

}  // namespace morph::jobs

// NOLINTBEGIN(cppcoreguidelines-macro-usage): a registration macro is the public API.

/// @brief Makes action @p A of model @p M a job: work the server keeps in a store and runs until it ends.
///
/// Used at global namespace scope, beside the action's own registration and after it. Refused at compile time: an
/// action that returns a `Step` and has no `resume` member for its cursor, or the other way round; an action that does
/// not say which instance of its model a step runs on; and options out of their range. Registering a pair twice with
/// different options stops the program at its start. A `MORPH_CLIENT_ONLY` build registers nothing.
/// @param M   The model type.
/// @param A   The action type.
/// @param ... A constant expression of type `morph::jobs::JobOptions`.
#ifdef MORPH_CLIENT_ONLY
#define BRIDGE_REGISTER_JOB(M, A, ...)                                                               \
    namespace {                                                                                      \
    [[maybe_unused]] const bool BRIDGE_DETAIL_CAT(bridge_job_start_reg_, __COUNTER__) =              \
        morph::jobs::detail::registerStartIf<A, ::morph::jobs::JobOptions{__VA_ARGS__}.startable>(); \
    }
#else
// clang-format off -- public macro surface; see CONTRIBUTING.md, "Formatting/linting".
// NOLINTBEGIN(bugprone-throwing-static-initialization,cert-err58-cpp,misc-anonymous-namespace-in-header,cert-dcl59-cpp)
#define BRIDGE_REGISTER_JOB(M, A, ...)                                                                                \
    template <>                                                                                                       \
    struct morph::jobs::detail::JobTraits<M, A> {                                                                     \
        static constexpr ::morph::jobs::JobOptions options{__VA_ARGS__};                                              \
    };                                                                                                                \
    static_assert(::morph::jobs::detail::ShapeOf<A, ::morph::model::ActionTraits<A>::Result>::value !=                \
                      ::morph::jobs::detail::Shape::Mismatched,                                                       \
                  "a stepped job action returns Step<R, C> and has the member std::optional<C> resume; this one has " \
                  "only one of the two");                                                                             \
    static_assert(::morph::jobs::detail::hasInstance<M, A>,                                                           \
                  "a job's step must know its instance: the model is stateless (ModelFacts), or it is keyed and the " \
                  "action carries the key (BRIDGE_KEY_FROM)");                                                        \
    static_assert(::morph::jobs::detail::repeatInRange(::morph::jobs::detail::JobTraits<M, A>::options),              \
                  "JobOptions::repeat: attempts is 2 to 100, first and most are 1 ms to 24 h, and first <= most");    \
    static_assert(::morph::jobs::detail::timesInRange(::morph::jobs::detail::JobTraits<M, A>::options),               \
                  "JobOptions: stepTimeout is 1 ms to 24 h and keepFor is 1 minute to 3650 days");                    \
    static_assert(::morph::jobs::detail::laneKnown(::morph::jobs::detail::JobTraits<M, A>::options),                  \
                  "JobOptions::lane is not a Lane");                                                                  \
    static_assert(!::morph::holdsSecret<A>(),                                                                         \
                  "a job stores its action until it runs, and this one holds a morph::Secret");                       \
    namespace {                                                                                                       \
    /* The options are written out again: read from JobTraits, those of another translation unit could be used. */    \
    [[maybe_unused]] const bool BRIDGE_DETAIL_CAT(bridge_job_reg_, __COUNTER__) =                                     \
        morph::jobs::detail::registerJobOnce<M, A>(::morph::jobs::JobOptions{__VA_ARGS__});                           \
    [[maybe_unused]] const bool BRIDGE_DETAIL_CAT(bridge_job_start_reg_, __COUNTER__) =                               \
        morph::jobs::detail::registerStartIf<A, ::morph::jobs::JobOptions{__VA_ARGS__}.startable>();                  \
    }
// NOLINTEND(bugprone-throwing-static-initialization,cert-err58-cpp,misc-anonymous-namespace-in-header,cert-dcl59-cpp)
// clang-format on
#endif
// NOLINTEND(cppcoreguidelines-macro-usage)
