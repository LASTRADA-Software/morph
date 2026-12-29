// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../jobs/jobs.hpp"
#include "author.hpp"

/// @file
/// @brief The jobs list for a screen: a person's jobs with their state, progress and time, and what each allows.
///
/// Specified in `docs/spec/core/jobs.md`, "On screen and accessibility". Separate from `author.hpp` so that a screen
/// without jobs does not pull in the jobs headers.

namespace morph::ui::author {

/// @brief Options of `jobsList`.
struct JobsListOptions {
    /// @brief What the names the list declares on the screen begin with; two lists on one screen have two.
    std::string name = "jobs";
    /// @brief Whether it lists everyone's jobs, for an operator, with their principal; else the caller's own.
    bool everyones = false;
    /// @brief How many jobs one page holds: 1 to `jobs::kMaxListed`.
    std::int32_t pageSize = 50;
};

/// @cond detail
namespace detail {

/// The arguments of a message whose key a value gives.
using MessageArgs = std::vector<std::pair<std::string, AnyHandle>>;

/// The message a value names, with its arguments in the form `tAt` takes.
[[nodiscard]] inline Handle<std::string> messageAt(AnyHandle const& key, std::string const& fallback,
                                                   MessageArgs const& args) {
    std::vector<AnyHandle> listed;
    listed.reserve(args.size());
    for (auto const& [name, value] : args) {
        listed.push_back(obj({{"name", AnyHandle{name}}, {"value", value}}));
    }
    return tAt(key, fallback, list(listed));
}

/// A job's name: the catalogue's `jobs.<action id>`, else the id.
[[nodiscard]] inline Handle<std::string> jobName(Handle<jobs::JobView> const& job) {
    auto const action = job.at(&jobs::JobView::action);
    return messageAt(concat({AnyHandle{"jobs."}, action}), "{$action}", {{"action", action}});
}

/// A job state's word.
[[nodiscard]] inline Handle<std::string> jobStateWord(Handle<std::string> const& state) {
    return messageAt(concat({AnyHandle{"morph.jobs.state."}, state}), "{$state}", {{"state", state}});
}

/// Whether a job in @p state has ended.
[[nodiscard]] inline Handle<bool> jobEnded(Handle<std::string> const& state) {
    return includes(list({AnyHandle{"succeeded"}, AnyHandle{"failed"}, AnyHandle{"cancelled"}}), state);
}

/// Why a job failed, in the catalogue's words. An error with a code is a refusal; any other has a server's text, which
/// is not shown.
[[nodiscard]] inline Handle<std::string> jobErrorText(Handle<jobs::JobView> const& job) {
    AnyHandle const error = job.at("error");
    return cond<std::string>(eq(error.at("code"), ""), t("morph.failure.generic", "This could not be completed."),
                             refusalText(error));
}

/// What a failed call of the list tells the person.
template <typename Action>
[[nodiscard]] Command tellFailure(MutationHandle<Action> const& mutation) {
    return notify(coalesce({refusalText(AnyHandle::raw(mutation.refusal().json())), mutation.error()}), Role::Error);
}

/// What the cells of a jobs list read and run.
struct JobsListParts {
    JobsListOptions options;
    /// The jobs shown; a list even while none is loaded.
    Handle<std::vector<jobs::JobView>> shown;
    /// The key of the job that takes the focus when the dismissed one goes.
    Handle<std::string> successor;
    /// The button every row has: cancel, or dismiss.
    Element last;
    MutationHandle<jobs::CancelJob> cancel;
    MutationHandle<jobs::RetryJob> retry;
    MutationHandle<jobs::DismissJob> dismiss;
    MutationHandle<jobs::PauseJob> pause;
    MutationHandle<jobs::ResumeJob> resume;
};

/// The key of the row after the current one, or of the one before when it is the last; null when it is alone.
[[nodiscard]] inline Handle<std::string> jobRowBeside(JobsListParts const& parts) {
    AnyHandle const ids =
        map<jobs::JobView>(parts.shown, "job", [](Handle<jobs::JobView> const& job) { return job.at("id"); });
    auto const index =
        Handle<std::int64_t>::raw(author::call("indexOf", {ids, row<jobs::JobView>().at(&jobs::JobView::id)}).json());
    auto const atPlace = [&](Handle<std::int64_t> const& place) {
        return author::call<std::string>("first", {slice(ids, place, 1)});
    };
    return Handle<std::string>::raw(
        coalesce({atPlace(index + 1),
                  cond<std::string>(index > 0, atPlace(index - 1), Handle<std::string>::raw(constant(Value{})))})
            .json());
}

/// A node that is there only while @p shown holds, so its texts are looked up only then.
[[nodiscard]] inline Node onlyWhen(Handle<bool> const& shown, Node const& node) {
    return switchOn(shown, {Case{true, Nodes{node}}});
}

/// The state cell: the state's word, what was asked of the job, its progress, and why it waits or failed.
[[nodiscard]] inline Nodes jobStateCell() {
    auto const job = row<jobs::JobView>();
    auto const state = job.at(&jobs::JobView::state);
    auto const requested = job.at(&jobs::JobView::requested);
    auto const done = job.at("progress.done");
    auto const total = job.at("progress.total");
    auto const code = job.at("progress.code");
    auto const tone = cond<std::string>(
        eq(state, "failed"), "err",
        cond<std::string>(eq(state, "succeeded"), "ok", cond<std::string>(eq(state, "running"), "info", "neutral")));
    AnyHandle const fraction = AnyHandle::raw(
        cond<Any>(total > 0, AnyHandle::raw((done / total).json()), AnyHandle::raw(constant(Value{}))).json());
    auto const doing = messageAt(code, "{$code}", {{"code", code}});
    return column(
        {badge(jobStateWord(state), tone),
         onlyWhen(ne(requested, ""), badge(messageAt(concat({AnyHandle{"morph.jobs.requested."}, requested}),
                                                     "{$requested}", {{"requested", requested}}),
                                           "warn")),
         onlyWhen(eq(state, "running"), progress(fraction, cond<std::string>(eq(code, ""), jobName(job), doing))),
         onlyWhen(eq(state, "running") && ne(code, ""), text({.text = doing, .role = "caption"})),
         onlyWhen(engaged(job.at("error")), text({.text = jobErrorText(job), .role = "caption", .tone = "err"})),
         onlyWhen(engaged(job.at("retryAt")),
                  text({.text = t("morph.jobs.list.retryAt", "Tried again at {$time}",
                                  {{"time", author::call<std::string>("dateTime", {job.at("retryAt")})}}),
                        .role = "caption"}))},
        {.gap = 1});
}

/// The buttons a job's state allows.
[[nodiscard]] inline Nodes jobActionsCell(JobsListParts const& parts) {
    auto const job = row<jobs::JobView>();
    auto const jobId = job.at(&jobs::JobView::id);
    auto const state = job.at(&jobs::JobView::state);
    auto const requested = job.at(&jobs::JobView::requested);
    auto const file = job.at("file");
    auto const named = [&job](std::string const& key, std::string const& fallback) {
        return t(key, fallback, {{"job", jobName(job)}});
    };
    auto const small = [](Handle<std::string> const& label, Commands const& onClick) {
        return button(
            {.label = label, .emphasis = ButtonEmphasis::Ghost, .onClick = onClick, .size = ButtonSize::Small});
    };
    Node const cancel =
        small(t("morph.jobs.list.cancel", "Cancel"), run(parts.cancel, {{&jobs::CancelJob::id, jobId}}))
            .tooltip(named("morph.jobs.list.cancelJob", "Cancel {$job}"))
            .enabled(ne(requested, "cancel"))
            .id(parts.last);
    Node const dismiss =
        small(t("morph.jobs.list.dismiss", "Dismiss"),
              {set(parts.successor, jobRowBeside(parts)), run(parts.dismiss, {{&jobs::DismissJob::id, jobId}})})
            .tooltip(named("morph.jobs.list.dismissJob", "Dismiss {$job}"))
            .id(parts.last);
    auto const pausing = eq(state, "paused") || eq(requested, "pause");
    return author::row(
        {onlyWhen(engaged(file) && ne(file.at("ref"), ""),
                  small(t("morph.jobs.list.download", "Download"), downloadToFile(file.at("ref"), file.at("name")))
                      .tooltip(t("morph.jobs.list.downloadFile", "Download {$file}", {{"file", file.at("name")}}))),
         onlyWhen(eq(state, "failed"),
                  small(t("morph.jobs.list.retry", "Retry"), run(parts.retry, {{&jobs::RetryJob::id, jobId}}))
                      .tooltip(named("morph.jobs.list.retryJob", "Retry {$job}"))),
         onlyWhen(job.at(&jobs::JobView::operated) && !jobEnded(state) && !pausing,
                  small(t("morph.jobs.list.pause", "Pause"), run(parts.pause, {{&jobs::PauseJob::id, jobId}}))
                      .tooltip(named("morph.jobs.list.pauseJob", "Pause {$job}"))),
         onlyWhen(job.at(&jobs::JobView::operated) && pausing,
                  small(t("morph.jobs.list.resume", "Resume"), run(parts.resume, {{&jobs::ResumeJob::id, jobId}}))
                      .tooltip(named("morph.jobs.list.resumeJob", "Resume {$job}"))),
         switchOn(jobEnded(state), {Case{true, Nodes{dismiss}}}, Nodes{cancel})},
        {.gap = 1, .align = Align::Center});
}

/// Says, politely and once, that a job of the person's own has ended while the screen showed it.
inline void announceEnds(Scope& screen, JobsListParts const& parts) {
    auto const seen = screen.state<std::vector<std::string>>(parts.options.name + "Unfinished");
    auto const unfinished = Handle<std::vector<std::string>>::raw(
        map<jobs::JobView>(filter<jobs::JobView>(parts.shown, "job",
                                                 [](Handle<jobs::JobView> const& job) {
                                                     return !jobEnded(job.at(&jobs::JobView::state));
                                                 }),
                           "job", [](Handle<jobs::JobView> const& job) { return job.at("id"); })
            .json());
    auto const ended = Handle<std::vector<jobs::JobView>>::raw(
        filter<jobs::JobView>(parts.shown, "job", [&seen](Handle<jobs::JobView> const& job) {
            return includes(coalesce({seen, list({})}), job.at("id")) && jobEnded(job.at(&jobs::JobView::state)) &&
                   eq(job.at("principal"), coalesce({session("principal"), AnyHandle{""}}));
        }).json());
    auto const first = author::call<jobs::JobView>("first", {ended});
    screen.watch(
        unfinished,
        {ifThen(eq(count(ended), 1),
                notify(t("morph.jobs.list.ended", "{$job}: {$state}",
                         {{"job", jobName(first)}, {"state", jobStateWord(first.at(&jobs::JobView::state))}}))),
         ifThen(count(ended) > 1,
                notify(t("morph.jobs.list.endedMany", "{$count} jobs have ended", {{"count", count(ended)}}))),
         set(seen, unfinished)});
}

}  // namespace detail
/// @endcond

/// @brief A list of jobs, the newest first: each with its name, state, progress and time, and a button for whatever
///        its state allows (cancel, retry, download, dismiss; for its operator pause and resume).
///
/// It declares what it needs on @p screen: the model `morph.Jobs`, the query, the mutations, and a watch that
/// announces a job of the person's own that ends. It follows the jobs without the screen's help. The catalogue names a
/// job `jobs.<action id>`; every other word the framework has, and a catalogue may replace.
/// @param screen  The screen's scope.
/// @param options Whose jobs, and how many at once.
/// @return The list.
/// @throws AuthoringError when `pageSize` is out of its range.
[[nodiscard]] inline Node jobsList(Scope& screen, JobsListOptions const& options = {}) {
    if (options.pageSize < 1 || options.pageSize > jobs::kMaxListed) {
        throw AuthoringError{"jobsList: pageSize is 1 to 100"};
    }
    std::string const& prefix = options.name;
    auto const model = screen.model<jobs::Jobs>(prefix + "Model");
    auto const before = screen.state<std::optional<jobs::JobPosition>>(prefix + "Before");
    auto const page = screen.query<jobs::ListJobs>(prefix + "Page", model,
                                                   {{&jobs::ListJobs::all, options.everyones},
                                                    {&jobs::ListJobs::before, before},
                                                    {&jobs::ListJobs::limit, options.pageSize}});
    auto const shown = screen.let(prefix + "Shown", Handle<std::vector<jobs::JobView>>::raw(
                                                        coalesce({page.at(&jobs::JobList::jobs), list({})}).json()));
    auto const successor = screen.state<std::string>(prefix + "Successor");
    Element const last = element(prefix + "Last");
    auto const changing = [&]<typename Action>(std::string const& name, Commands const& onSuccess) {
        return screen.mutation<Action>(prefix + name, model,
                                       {.concurrency = Mode::Parallel,
                                        .onSuccess = onSuccess,
                                        .onError = detail::tellFailure(MutationHandle<Action>{prefix + name})});
    };
    Commands const again = refetch(page);
    detail::JobsListParts const parts{
        .options = options,
        .shown = shown,
        .successor = successor,
        .last = last,
        .cancel = changing.template operator()<jobs::CancelJob>("Cancel", again),
        .retry = changing.template operator()<jobs::RetryJob>("Retry", again),
        .dismiss = changing.template operator()<jobs::DismissJob>(
            "Dismiss", {ifThen(engaged(successor), focus(last, successor)), refetch(page)}),
        .pause = changing.template operator()<jobs::PauseJob>("Pause", again),
        .resume = changing.template operator()<jobs::ResumeJob>("Resume", again),
    };
    detail::announceEnds(screen, parts);

    auto const job = row<jobs::JobView>();
    std::vector<TableColumn> columns{
        {.name = "job",
         .label = t("morph.jobs.list.job", "Job"),
         .width = stretch(),
         .cell = Nodes{text({.text = detail::jobName(job)})}},
        {.name = "state",
         .label = t("morph.jobs.list.state", "State"),
         .width = stretch(),
         .cell = detail::jobStateCell()},
        {.name = "createdAt",
         .label = t("morph.jobs.list.created", "Started"),
         .width = content(),
         .cell = Nodes{text({.text = author::call<std::string>("dateTime", {job.at("createdAt")})})}},
        {.name = "actions",
         .label = t("morph.jobs.list.actions", "Actions"),
         .width = content(),
         .cell = detail::jobActionsCell(parts),
         .filterable = false},
    };
    if (options.everyones) {
        columns.insert(columns.begin() + 1, {.name = "principal",
                                             .label = t("morph.jobs.list.principal", "Person"),
                                             .width = content(),
                                             .cell = Nodes{text({.text = job.at("principal")})}});
    }
    auto const pageButton = [](Handle<std::string> const& label, Commands const& onClick) {
        return button({.label = label, .onClick = onClick, .size = ButtonSize::Small});
    };
    AnyHandle const next = page.value().at("next");
    return column(
        {table(shown, {.key = job.at("id"),
                       .columns = std::move(columns),
                       .rowLabel = detail::jobName(job),
                       .empty = Nodes{emptyState({.title = t("morph.jobs.list.empty", "No jobs")})}})
             .a11y(t("morph.jobs.list.title", "Jobs")),
         author::row({pageButton(t("morph.jobs.list.newest", "Newest"), reset(before)).visible(engaged(before)),
                      pageButton(t("morph.jobs.list.older", "Older"), set(before, next)).visible(engaged(next))},
                     {.gap = 1})
             .visible(engaged(before) || engaged(next)),
         text({.text = coalesce({refusalText(AnyHandle::raw(page.refusal().json())), page.error()}), .tone = "err"})
             .visible(engaged(page.error()))},
        {.gap = 2});
}

}  // namespace morph::ui::author
