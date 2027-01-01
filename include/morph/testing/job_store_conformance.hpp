// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <barrier>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include "../jobs/job_store.hpp"
#include "../util/json_write.hpp"

/// @file
/// @brief `morph::testing::jobStoreConformance`: the rules every `morph::jobs::IJobStore` must keep, as a list of what
///        a store breaks. It needs no test framework.

namespace morph::testing {

/// @brief Makes a new, empty store. The store of one call shares nothing with the store of another.
using JobStoreFactory = std::function<std::shared_ptr<::morph::jobs::IJobStore>()>;

/// @cond detail
namespace detail {

/// Collects what one rule finds wrong.
class JobStoreCheck {
public:
    /// Starts the rule @p rule.
    void begin(std::string_view rule) { _rule = rule; }
    /// Records @p what as broken unless @p holds.
    void expect(bool holds, std::string_view what) {
        if (!holds) {
            _broken.push_back(_rule + ": " + std::string{what});
        }
    }
    /// What is broken so far.
    [[nodiscard]] std::vector<std::string> const& broken() const { return _broken; }

private:
    std::string _rule;
    std::vector<std::string> _broken;
};

[[nodiscard]] inline ::morph::time::DateTime jobInstant(int milliseconds) {
    using namespace std::chrono_literals;
    return ::morph::time::DateTime{std::chrono::sys_days{std::chrono::year{2027} / 3 / 1},
                                   12h + std::chrono::milliseconds{milliseconds}};
}

/// A queued row of `ann`, created and ready at @p created.
[[nodiscard]] inline ::morph::jobs::JobRecord jobRow(std::string jobId, int created = 0, std::string lane = {}) {
    ::morph::jobs::JobRecord job;
    job.id = std::move(jobId);
    job.principal = "ann";
    job.lane = std::move(lane);
    job.createdAt = jobInstant(created);
    job.readyAt = jobInstant(created);
    job.modelType = "Model";
    job.actionType = "Action";
    job.payload = "{}";
    return job;
}

[[nodiscard]] inline ::morph::jobs::JobRecord begunRow(std::string jobId, int created, std::string lane,
                                                       ::morph::jobs::JobState state) {
    auto job = jobRow(std::move(jobId), created, std::move(lane));
    job.state = state;
    job.begun = true;
    return job;
}

/// A row with every member set, its texts holding what a store may get wrong.
[[nodiscard]] inline ::morph::jobs::JobRecord fullRow(std::string jobId) {
    // Quotes, a backslash, control characters, a trailing space and text beyond ASCII.
    std::string const awkward = "a\"b'c\\d\x01\t\r\n\xC3\xA9\xE2\x82\xAC%_; ";
    auto job = begunRow(std::move(jobId), 1, "lane " + awkward, ::morph::jobs::JobState::Failed);
    job.principal = "principal " + awkward;
    job.dedupKey = "key " + awkward;
    job.readyAt = jobInstant(2);
    job.startedAt = jobInstant(3);
    job.finishedAt = jobInstant(4);
    job.expiresAt = jobInstant(999);
    job.schedule = "schedule " + awkward;
    job.startedBy = "starter " + awkward;
    job.modelType = "Model " + awkward;
    job.actionType = "Action " + awkward;
    job.payload = R"({"text":"\u0001 \"quoted\""})";
    job.schema = "1:0123456789abcdef";
    job.locale = "de-DE";
    job.metadata = {{"", ""}, {awkward, awkward}};
    job.requested = ::morph::jobs::Requested::Cancel;
    job.step = std::int64_t{1} << 40;
    job.attempt = 7;
    job.mayHaveRun = true;
    job.progress = {.done = 3,
                    .total = std::int64_t{1} << 41,
                    .code = awkward,
                    .args = {{.name = awkward, .value = "1"}, {.name = "", .value = ""}}};
    job.error = {.code = awkward, .args = {{.name = "limit", .value = awkward}}, .message = awkward};
    job.result = "[]";
    job.file = {.ref = "file:1", .name = awkward, .type = "text/csv", .size = std::int64_t{1} << 42};
    return job;
}

/// Whether @p kept is @p given in every member.
[[nodiscard]] inline bool sameRow(std::optional<::morph::jobs::JobRecord> const& kept,
                                  ::morph::jobs::JobRecord const& given) {
    return kept && ::morph::json::write(*kept).value() == ::morph::json::write(given).value();
}

/// The ids of @p rows, each followed by a space.
[[nodiscard]] inline std::string idsOf(std::vector<::morph::jobs::JobRecord> const& rows) {
    std::string ids;
    for (auto const& row : rows) {
        ids += row.id + ' ';
    }
    return ids;
}

/// Records @p what as broken unless the rows that are due are those of @p ids.
inline void expectDue(JobStoreCheck& check, ::morph::jobs::IJobStore& store, int now, std::string_view ids,
                      std::string_view what, std::vector<std::string> const& running = {}, std::size_t limit = 100) {
    auto const found = idsOf(store.due(jobInstant(now), running, limit));
    check.expect(found == ids, std::string{what} + " (due: " + found + ")");
}

inline void checkRoundTrip(JobStoreCheck& check, ::morph::jobs::IJobStore& store) {
    auto const full = fullRow("full");
    auto const plain = jobRow("plain");
    static_cast<void>(store.insert(full));
    static_cast<void>(store.insert(plain));
    check.expect(sameRow(store.find("full"), full), "a row with every member set comes back as it was inserted");
    check.expect(sameRow(store.find("plain"), plain), "a row with few members set comes back as it was inserted");
    auto swapped = fullRow("plain");
    swapped.dedupKey = "another";
    store.save(swapped);
    check.expect(sameRow(store.find("plain"), swapped), "a row comes back as it was saved");
    auto emptied = jobRow("full");
    store.save(emptied);
    check.expect(sameRow(store.find("full"), emptied), "saving a row clears the members that are no longer set");
    auto const listed = store.list({.principal = "ann"});
    check.expect(listed.size() == 1 && sameRow(listed.front(), emptied), "a listed row is whole");
    auto const ready = store.due(jobInstant(0), {}, 1);
    check.expect(ready.size() == 1 && sameRow(ready.front(), emptied), "a due row is whole");
}

inline void checkRows(JobStoreCheck& check, ::morph::jobs::IJobStore& store) {
    check.expect(!store.find("none"), "a row that was never stored is not found");
    store.save(jobRow("none"));
    check.expect(!store.find("none"), "saving a row that is not there stores nothing");
    check.expect(store.insert(jobRow("one")) == "one", "an insert answers with the new row's id");
    static_cast<void>(store.insert(jobRow("two")));
    store.remove("one");
    store.remove("none");
    check.expect(!store.find("one"), "a removed row is gone");
    check.expect(store.find("two").has_value(), "a remove leaves the other rows");

    auto same = jobRow("two");
    same.payload = "[1]";
    bool refused = false;
    try {
        static_cast<void>(store.insert(same));
    } catch (std::exception const&) {
        refused = true;
    }
    check.expect(refused, "an insert with the id of another row throws");
    check.expect(sameRow(store.find("two"), jobRow("two")), "an insert with the id of another row changes nothing");
}

inline void checkDedupKey(JobStoreCheck& check, ::morph::jobs::IJobStore& store) {
    auto const keyed = [](std::string jobId, std::string principal, std::string key) {
        auto job = jobRow(std::move(jobId));
        job.principal = std::move(principal);
        job.dedupKey = std::move(key);
        return job;
    };
    static_cast<void>(store.insert(keyed("first", "ann", "k")));
    check.expect(store.insert(keyed("second", "ann", "k")) == "first",
                 "a second insert with the same principal and key answers with the first row's id");
    check.expect(!store.find("second"), "a second insert with the same principal and key stores nothing");
    check.expect(store.insert(keyed("bens", "ben", "k")) == "bens", "two principals may use the same key");
    check.expect(store.insert(keyed("nobodys", "", "k")) == "nobodys", "the empty principal is one like any other");
    static_cast<void>(store.insert(keyed("plain1", "ann", "")));
    check.expect(store.insert(keyed("plain2", "ann", "")) == "plain2", "an empty key is not a key");
    auto ended = keyed("first", "ann", "k");
    ended.state = ::morph::jobs::JobState::Succeeded;
    store.save(ended);
    check.expect(store.insert(keyed("third", "ann", "k")) == "first",
                 "a key is taken while its row is kept, ended too");
    store.remove("first");
    check.expect(store.insert(keyed("fourth", "ann", "k")) == "fourth", "a key is free once its row is removed");
}

inline void checkDue(JobStoreCheck& check, ::morph::jobs::IJobStore& store) {
    using ::morph::jobs::JobState;
    for (auto const& [jobId, state] : {std::pair{"paused", JobState::Paused}, std::pair{"done", JobState::Succeeded},
                                       std::pair{"failed", JobState::Failed}, std::pair{"off", JobState::Cancelled}}) {
        static_cast<void>(store.insert(begunRow(jobId, 0, {}, state)));
    }
    expectDue(check, store, 50, "", "a job that is paused or has ended takes no step");

    auto late = jobRow("b", 1);
    late.readyAt = jobInstant(20);
    auto early = begunRow("c", 3, {}, JobState::Running);
    early.readyAt = jobInstant(10);
    auto tied = jobRow("d", 2);
    tied.readyAt = jobInstant(20);
    auto tiedById = jobRow("a", 2);
    tiedById.readyAt = jobInstant(20);
    for (auto const& job : {late, early, tied, tiedById}) {
        static_cast<void>(store.insert(job));
    }
    expectDue(check, store, 9, "", "a job takes no step before its readyAt");
    expectDue(check, store, 10, "c ", "a job may take a step at its readyAt");
    expectDue(check, store, 20, "c b a d ", "the earliest readyAt is first, then the smaller createdAt, then the id");
    expectDue(check, store, 20, "c b ", "at most `limit` rows are given, the first ones", {}, 2);
    expectDue(check, store, 20, "", "a limit of 0 gives none", {}, 0);
    expectDue(check, store, 20, "b d ", "a job a step of which runs is not given", {"c", "a"});
    expectDue(check, store, 20, "b a ", "a job a step of which runs does not count towards the limit", {"c"}, 2);
}

inline void checkLanes(JobStoreCheck& check, JobStoreFactory const& make) {
    using ::morph::jobs::JobRecord;
    using ::morph::jobs::JobState;
    auto const storeOf = [&](std::vector<JobRecord> const& rows) {
        auto store = make();
        for (auto const& row : rows) {
            static_cast<void>(store->insert(row));
        }
        return store;
    };
    auto const next = jobRow("next", 5, "L");

    auto store = storeOf({jobRow("free1", 1), jobRow("free2", 2), next, jobRow("other", 6, "M")});
    expectDue(check, *store, 9, "free1 free2 next other ",
              "jobs in no lane or in two lanes do not wait for each other");

    store = storeOf({begunRow("run", 1, "L", JobState::Running), next});
    expectDue(check, *store, 9, "run ", "a job that has begun keeps its lane between two steps");
    expectDue(check, *store, 9, "", "a job a step of which runs holds its lane", {"run"});

    auto waiting = begunRow("run", 1, "L", JobState::Running);
    waiting.readyAt = jobInstant(100);
    store = storeOf({waiting, next});
    expectDue(check, *store, 9, "", "a job that waits for a retry holds its lane");

    store = storeOf({begunRow("held", 1, "L", JobState::Paused), next});
    expectDue(check, *store, 9, "", "a job paused after it began holds its lane");

    auto paused = jobRow("held", 1, "L");
    paused.state = JobState::Paused;
    store = storeOf({paused, next});
    expectDue(check, *store, 9, "next ", "a job paused before it began does not hold its lane");

    store = storeOf({begunRow("ended", 1, "L", JobState::Succeeded), begunRow("failed", 2, "L", JobState::Failed),
                     begunRow("off", 3, "L", JobState::Cancelled), next});
    expectDue(check, *store, 9, "next ", "a job that has ended has left its lane");

    // `soon` is ready first, but created last; `a` and `b` were created together.
    auto soon = jobRow("soon", 7, "L");
    soon.readyAt = jobInstant(0);
    store = storeOf({soon, jobRow("b", 6, "L"), jobRow("a", 6, "L")});
    expectDue(check, *store, 9, "a ", "a lane is taken in the order of creation, then of the id");

    auto older = jobRow("older", 1, "L");
    older.readyAt = jobInstant(100);
    store = storeOf({older, next});
    expectDue(check, *store, 9, "", "an older job that is not ready is still before the younger ones");

    // A job tried again by hand is `Queued`, not begun and older than the one that has the lane.
    store = storeOf({jobRow("retried", 1, "L"), begunRow("run", 2, "L", JobState::Running)});
    expectDue(check, *store, 9, "run ", "a job that has begun goes on although an older one is queued");

    store = storeOf({begunRow("run", 1, "L", JobState::Running), begunRow("held", 2, "L", JobState::Paused)});
    expectDue(check, *store, 9, "", "a job that has begun waits while another that has begun is in its lane");
}

inline void checkNextReady(JobStoreCheck& check, ::morph::jobs::IJobStore& store) {
    using ::morph::jobs::JobState;
    check.expect(!store.nextReady(jobInstant(0)), "an empty store has no next instant");
    for (auto const& [jobId, ready, state] :
         {std::tuple{"paused", 11, JobState::Paused}, std::tuple{"done", 12, JobState::Succeeded},
          std::tuple{"failed", 13, JobState::Failed}, std::tuple{"off", 14, JobState::Cancelled},
          std::tuple{"queued", 30, JobState::Queued}, std::tuple{"running", 20, JobState::Running}}) {
        auto job = jobRow(jobId);
        job.state = state;
        job.readyAt = jobInstant(ready);
        static_cast<void>(store.insert(job));
    }
    auto const nextAfter = [&](int now) { return store.nextReady(jobInstant(now)); };
    check.expect(nextAfter(0) == jobInstant(20), "the earliest of the jobs that go on by themselves");
    check.expect(nextAfter(19) == jobInstant(20), "an instant one millisecond later counts");
    check.expect(nextAfter(20) == jobInstant(30), "an instant that is now does not count");
    check.expect(!nextAfter(30), "nothing once every job is ready");
}

inline void checkQueries(JobStoreCheck& check, ::morph::jobs::IJobStore& store) {
    using ::morph::jobs::JobKind;
    using ::morph::jobs::JobQuery;
    using ::morph::jobs::JobState;
    // Newest first: d, c, b, a. `b` and `c` were created together.
    auto rowA = jobRow("a", 1);
    rowA.state = JobState::Succeeded;
    rowA.expiresAt = jobInstant(50);
    auto rowB = jobRow("b", 2);
    rowB.principal = "";
    rowB.actionType = "Other";
    auto rowC = jobRow("c", 2);
    rowC.schedule = "nightly";
    rowC.state = JobState::Failed;
    rowC.expiresAt = jobInstant(51);
    auto rowD = jobRow("d", 3);
    rowD.modelType = "Second";
    for (auto const& job : {rowC, rowA, rowD, rowB}) {
        static_cast<void>(store.insert(job));
    }
    auto const expectRows = [&](JobQuery const& query, std::string_view ids, std::string_view what) {
        auto const found = idsOf(store.list(query));
        check.expect(found == ids, std::string{what} + " (listed: " + found + ")");
        auto const all = static_cast<std::size_t>(std::ranges::count(ids, ' '));
        check.expect(store.count(query) == all, std::string{what} + " (count)");
    };
    expectRows({}, "d c b a ", "the newest first, and of two created together the greater id");
    expectRows({.oldestFirst = true}, "a b c d ", "the oldest first");
    expectRows({.principal = "ann"}, "d c a ", "the rows of one principal");
    expectRows({.principal = ""}, "b ", "the rows of the empty principal");
    expectRows({.states = {{JobState::Failed, JobState::Queued}}}, "d c b ", "the rows in one of the states");
    expectRows({.states = std::vector<JobState>{}}, "", "no state matches no row");
    expectRows({.kinds = {{JobKind{.modelType = "Model", .actionType = "Other"},
                           JobKind{.modelType = "Second", .actionType = "Action"}}}},
               "d b ", "the rows of one of the actions, each with its model");
    expectRows({.kinds = std::vector<JobKind>{}}, "", "no action matches no row");
    expectRows({.schedule = "nightly"}, "c ", "the rows of one schedule");
    expectRows({.expiredAt = jobInstant(50)}, "a ", "the rows that expire now or earlier");
    expectRows({.expiredAt = jobInstant(49)}, "", "a row does not expire early");
    ::morph::jobs::JobPosition const placeOfC{.createdAt = jobInstant(2), .id = "c"};
    expectRows({.before = placeOfC}, "b a ", "the rows older than a place");
    expectRows({.before = placeOfC, .oldestFirst = true}, "a b ", "the rows older than a place, the oldest first");
    expectRows({.principal = "ann", .states = {{JobState::Succeeded, JobState::Queued}}, .before = placeOfC}, "a ",
               "the rows that match every member");
    check.expect(idsOf(store.list({.limit = 2})) == "d c ", "a limit gives the first rows");
    check.expect(idsOf(store.list({.oldestFirst = true, .limit = 1})) == "a ", "a limit gives the oldest row");
    check.expect(store.list({.limit = 0}).empty(), "a limit of 0 gives none");
    check.expect(store.count({.limit = 1}) == 4, "a count does not stop at the limit");
}

inline void checkUnknownState(JobStoreCheck& check, ::morph::jobs::IJobStore& store) {
    auto job = jobRow("newer");
    job.state = static_cast<::morph::jobs::JobState>(200);
    static_cast<void>(store.insert(job));
    expectDue(check, store, 9, "", "a job in a state this build does not know takes no step");
    check.expect(!store.nextReady(jobInstant(-1)), "a job in a state this build does not know is not waited for");
    check.expect(sameRow(store.find("newer"), job), "a state this build does not know is kept");
}

inline void checkSchedules(JobStoreCheck& check, ::morph::jobs::IJobStore& store) {
    check.expect(store.schedules().empty(), "a new store has no schedule");
    store.saveSchedule({.id = R"(it's "one")", .last = jobInstant(1), .paused = true});
    store.saveSchedule({.id = "two", .last = jobInstant(2)});
    store.saveSchedule({.id = "two", .last = jobInstant(3)});
    auto states = store.schedules();
    std::ranges::sort(states, {}, &::morph::jobs::ScheduleState::id);
    check.expect(states.size() == 2, "saving a schedule again replaces it");
    check.expect(states.size() == 2 && states.at(0).id == R"(it's "one")" && states.at(0).last == jobInstant(1) &&
                     states.at(0).paused && states.at(1).last == jobInstant(3) && !states.at(1).paused,
                 "a schedule comes back as it was last saved");
}

/// Four threads insert each key at the same moment while this one works as the runner does.
inline void checkConcurrentInserts(JobStoreCheck& check, ::morph::jobs::IJobStore& store) {
    constexpr int kKeys = 50;
    static_cast<void>(store.insert(jobRow("runner")));
    std::array<std::vector<std::string>, 4> answers;
    std::barrier together{static_cast<std::ptrdiff_t>(answers.size())};
    int const inserts = static_cast<int>(answers.size()) * kKeys;
    std::atomic<int> finished{0};
    std::atomic<bool> threw{false};
    std::vector<std::thread> threads;
    threads.reserve(answers.size());
    for (std::size_t thread = 0; thread < answers.size(); ++thread) {
        threads.emplace_back([&, thread] {
            for (int key = 0; key < kKeys; ++key) {
                auto job = jobRow("t" + std::to_string(thread) + "-" + std::to_string(key), 1);
                job.dedupKey = "k" + std::to_string(key);
                together.arrive_and_wait();
                try {
                    answers.at(thread).push_back(store.insert(job));
                } catch (std::exception const&) {
                    threw = true;
                }
                ++finished;
                finished.notify_one();
            }
        });
    }
    int saves = 0;
    std::exception_ptr failure;
    try {
        // One round for each insert that ended, beside those that still run. A loop without this wait can keep a
        // store's lock from the inserts for minutes where threads take turns, as under Valgrind.
        for (int seen = 0; saves == 0 || seen < inserts;) {
            auto job = jobRow("runner");
            job.step = ++saves;
            store.save(job);
            static_cast<void>(store.due(jobInstant(5), {}, 10));
            finished.wait(seen);
            seen = finished;
        }
    } catch (...) {
        failure = std::current_exception();
    }
    for (auto& thread : threads) {
        thread.join();
    }
    if (failure) {
        std::rethrow_exception(failure);
    }
    check.expect(!threw, "an insert does not throw because of another call");
    check.expect(std::ranges::adjacent_find(answers, std::not_equal_to{}) == answers.end(),
                 "every insert of a key answers with the same row");
    check.expect(store.count({}) == kKeys + 1U, "one row is kept for each key");
    auto const runner = store.find("runner");
    check.expect(runner && runner->step == saves, "no save is lost beside the inserts");
}

}  // namespace detail
/// @endcond

/// @brief Checks a store against every rule of `docs/spec/core/jobs.md`, "The store".
///
/// It does not check that a call is durable, which only a new process over the same database shows.
/// @param make Gives a new, empty store each time it is called; it is called many times.
/// @return What the store breaks, one line for each check, beginning with the rule's name and a colon. Empty when it
///         keeps every rule.
[[nodiscard]] inline std::vector<std::string> jobStoreConformance(JobStoreFactory const& make) {
    detail::JobStoreCheck check;
    auto const run = [&](std::string_view rule, auto const& body) {
        check.begin(rule);
        try {
            body();
        } catch (std::exception const& error) {
            check.expect(false, std::string{"the store threw: "} + error.what());
        }
    };
    auto const onOne = [&](auto const& rule) { return [&] { rule(check, *make()); }; };
    run("round trip", onOne(detail::checkRoundTrip));
    run("rows", onOne(detail::checkRows));
    run("dedupKey", onOne(detail::checkDedupKey));
    run("due", onOne(detail::checkDue));
    run("lanes", [&] { detail::checkLanes(check, make); });
    run("nextReady", onOne(detail::checkNextReady));
    run("queries", onOne(detail::checkQueries));
    run("unknown state", onOne(detail::checkUnknownState));
    run("schedules", onOne(detail::checkSchedules));
    run("concurrent inserts", onOne(detail::checkConcurrentInserts));
    return check.broken();
}

}  // namespace morph::testing
