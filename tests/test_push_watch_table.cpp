// SPDX-License-Identifier: Apache-2.0

// The server's watch table on its own: what each connection watches, under which session, and what is kept when a
// session's watches are dropped.

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <morph/core/detail/watch_table.hpp>
#include <morph/core/wire.hpp>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

using morph::backend::ConnectionId;
using morph::backend::detail::BasicWatchTable;
using morph::backend::detail::Watch;
using morph::backend::detail::WatchTable;
using morph::wire::InstanceTopic;
using morph::wire::WatchBody;

Watch watchAs(std::string const& principal, std::string const& token) {
    Watch watch;
    watch.principal = principal;
    watch.context.principal = principal;
    watch.context.token = token;
    return watch;
}

WatchBody records(std::vector<std::string> names) { return WatchBody{.records = std::move(names), .instances = {}}; }

WatchBody instance(std::string modelType, std::string primary) {
    return WatchBody{.records = {},
                     .instances = {InstanceTopic{.modelType = std::move(modelType), .primary = std::move(primary)}}};
}

/// Topic order that counts its comparisons, and throws on one chosen in advance.
struct ProbingLess {
    using is_transparent = void;

    static inline std::size_t comparisons = 0;
    static inline std::size_t throwOn = 0;  // 0: never; otherwise the comparison, from 1, that throws once.

    static void reset(std::size_t failing = 0) {
        comparisons = 0;
        throwOn = failing;
    }

    template <class Left, class Right>
    bool operator()(Left const& left, Right const& right) const {
        if (++comparisons == throwOn) {
            throw std::runtime_error{"probed comparison"};
        }
        return left < right;
    }
};

using ProbedTable = BasicWatchTable<ProbingLess>;

constexpr ConnectionId kConnections = 6;

std::vector<std::string> const& topicNames() {
    static std::vector<std::string> const names{"A", "B", "C", "D", "E"};
    return names;
}

/// The connections whose own table has the topic, ascending: what `watchersOf` must answer.
template <class Table, class... Topic>
std::vector<ConnectionId> watchersByTable(Table const& table, Topic const&... topic) {
    std::vector<ConnectionId> watchers;
    for (ConnectionId cid = 1; cid <= kConnections; ++cid) {
        if (table.watchOf(cid, topic...) != nullptr) {
            watchers.push_back(cid);
        }
    }
    return watchers;
}

/// Whether the index and the per-connection tables name the same watchers for every topic the tests use.
template <class Table>
bool indexAgrees(Table const& table) {
    return std::ranges::all_of(topicNames(), [&table](std::string const& name) {
        return table.watchersOf(name) == watchersByTable(table, name) &&
               std::ranges::all_of(topicNames(), [&table, &name](std::string const& primary) {
                   return table.watchersOf(name, primary) == watchersByTable(table, name, primary);
               });
    });
}

}  // namespace

TEST_CASE("watch_of_answers_null_for_an_unknown_connection_or_topic", "[push][watch]") {
    WatchTable table;
    CHECK(table.watchOf(1, "R") == nullptr);
    CHECK(table.watchOf(1, "M", "k") == nullptr);
    REQUIRE(table.add(1, records({"R"}), watchAs("alice", "t")).refusedRecords.empty());
    REQUIRE(table.add(1, instance("M", "k"), watchAs("alice", "t")).refusedInstances.empty());
    CHECK(table.watchOf(1, "Other") == nullptr);
    CHECK(table.watchOf(1, "M", "other") == nullptr);
    CHECK(table.watchOf(2, "R") == nullptr);
    CHECK(table.watchOf(2, "M", "k") == nullptr);
    REQUIRE(table.watchOf(1, "R") != nullptr);
    CHECK(table.watchOf(1, "R")->principal == "alice");
    REQUIRE(table.watchOf(1, "M", "k") != nullptr);
    CHECK(table.watchOf(1, "M", "k")->context.token == "t");
}

// Mutation: drop every watch of the connection, whatever its session — the other session's topics go too.
TEST_CASE("drop_session_keeps_the_other_sessions_watches", "[push][watch]") {
    WatchTable table;
    table.dropSession(1, "alice", "t");
    REQUIRE(table.topicCount(1) == 0);
    static_cast<void>(table.add(1, records({"Mine"}), watchAs("alice", "t")));
    static_cast<void>(table.add(1, instance("M", "mine"), watchAs("alice", "t")));
    static_cast<void>(table.add(1, records({"Theirs"}), watchAs("alice", "other")));
    static_cast<void>(table.add(1, instance("M", "theirs"), watchAs("bob", "t")));
    REQUIRE(table.topicCount(1) == 4);

    table.dropSession(1, "alice", "t");
    CHECK(table.topicCount(1) == 2);
    CHECK(table.watchOf(1, "Mine") == nullptr);
    CHECK(table.watchOf(1, "M", "mine") == nullptr);
    CHECK(table.watchOf(1, "Theirs") != nullptr);
    CHECK(table.watchOf(1, "M", "theirs") != nullptr);

    table.dropSession(1, "alice", "other");
    table.dropSession(1, "bob", "t");
    CHECK(table.topicCount(1) == 0);
    CHECK(table.watchersOf("Theirs").empty());
}

// Mutation: let an instance past the cap — the connection watches more than kMaxWatchTopics topics.
TEST_CASE("an_instance_past_the_cap_is_refused", "[push][watch]") {
    WatchTable table;
    std::vector<std::string> names;
    names.reserve(morph::wire::kMaxWatchTopics);
    for (std::size_t index = 0; index < morph::wire::kMaxWatchTopics; ++index) {
        names.push_back("R" + std::to_string(index));
    }
    REQUIRE(table.add(1, records(names), watchAs("alice", "t")).refusedRecords.empty());
    auto const refused = table.add(1, instance("M", "k"), watchAs("alice", "t"));
    REQUIRE(refused.refusedInstances.size() == 1);
    CHECK(refused.refusedInstances.front().primary == "k");
    CHECK(table.topicCount(1) == morph::wire::kMaxWatchTopics);
    CHECK(table.watchersOf("M", "k").empty());
}

// Mutation: forget a session's answers whenever one of its topics is released, instead of when the last one is.
TEST_CASE("a_session_keeps_its_admission_answers_until_its_last_topic_goes", "[push][watch]") {
    using morph::backend::detail::AdmissionTopic;
    WatchTable table;
    auto const session = watchAs("alice", "t");
    REQUIRE(table.add(1, records({"A", "B"}), session).refusedRecords.empty());
    table.noteAdmission(session.context, AdmissionTopic::record, "A", true);
    table.noteAdmission(session.context, AdmissionTopic::modelType, "M", false);

    table.remove(1, records({"A"}));
    CHECK(table.admission(session.context, AdmissionTopic::record, "A") == std::optional<bool>{true});
    CHECK(table.admission(session.context, AdmissionTopic::modelType, "M") == std::optional<bool>{false});

    table.remove(1, records({"B"}));
    CHECK_FALSE(table.admission(session.context, AdmissionTopic::record, "A").has_value());
    CHECK_FALSE(table.admission(session.context, AdmissionTopic::modelType, "M").has_value());
}

// Mutation: answer by asking every connection — the comparisons grow with the idle connections.
TEST_CASE("finding_the_watchers_costs_nothing_per_idle_connection", "[push][watch]") {
    auto const comparisonsWith = [](ConnectionId idle) {
        ProbedTable table;
        for (ConnectionId cid = 1; cid <= idle; ++cid) {
            static_cast<void>(table.add(cid, records({"Idle"}), watchAs("alice", "t")));
            static_cast<void>(table.add(cid, instance("M", "idle"), watchAs("alice", "t")));
        }
        static_cast<void>(table.add(idle + 1, records({"Busy"}), watchAs("alice", "t")));
        static_cast<void>(table.add(idle + 1, instance("M", "busy"), watchAs("alice", "t")));
        ProbingLess::reset();
        CHECK(table.watchersOf("Busy") == std::vector<ConnectionId>{idle + 1});
        CHECK(table.watchersOf("M", "busy") == std::vector<ConnectionId>{idle + 1});
        CHECK(table.watchersOf("Nobody").empty());
        CHECK(table.watchersOf("M", "nobody").empty());
        return ProbingLess::comparisons;
    };
    CHECK(comparisonsWith(10) == comparisonsWith(1000));
}

// Mutation: leave a topic's entry behind when its last watcher goes — the lookups below compare against it.
TEST_CASE("a_topic_nobody_watches_any_more_leaves_nothing_behind", "[push][watch]") {
    ProbedTable table;
    auto const alice = watchAs("alice", "t");
    WatchBody const body{.records = {"R"}, .instances = {InstanceTopic{.modelType = "M", .primary = "k"}}};
    auto const nothingIsLeft = [&table] {
        ProbingLess::reset();
        CHECK(table.watchersOf("R").empty());
        CHECK(table.watchersOf("M", "k").empty());
        CHECK(ProbingLess::comparisons == 0);
    };
    static_cast<void>(table.add(1, body, alice));
    table.remove(1, body);
    nothingIsLeft();
    static_cast<void>(table.add(1, body, alice));
    table.dropConnection(1);
    nothingIsLeft();
    static_cast<void>(table.add(1, body, alice));
    table.dropSession(1, "alice", "t");
    nothingIsLeft();
}

// Mutation: skip the index in any one of add, remove, replace, dropSession or dropConnection.
TEST_CASE("the_index_agrees_with_every_connections_table_after_any_operation", "[push][watch]") {
    WatchTable table;
    std::mt19937 gen{20261217};  // NOLINT(bugprone-random-generator-seed,cert-msc32-c,cert-msc51-cpp): repeatable
    auto const pick = [&gen](std::size_t bound) { return static_cast<std::size_t>(gen() % bound); };
    auto const randomBody = [&] {
        WatchBody body;
        for (auto const& name : topicNames()) {
            if (pick(3) == 0) {
                body.records.push_back(name);
            }
            if (pick(3) == 0) {
                body.instances.push_back(
                    InstanceTopic{.modelType = name, .primary = topicNames()[pick(topicNames().size())]});
            }
        }
        return body;
    };
    std::vector<std::string> const principals{"alice", "bob"};
    std::vector<std::string> const tokens{"t1", "t2"};
    std::size_t watched = 0;
    for (int step = 0; step < 4000; ++step) {
        auto const cid = static_cast<ConnectionId>(1 + pick(kConnections));
        auto const& principal = principals[pick(principals.size())];
        auto const& token = tokens[pick(tokens.size())];
        auto const operation = pick(10);
        if (operation < 5) {
            auto body = randomBody();
            body.replace = operation == 0;
            static_cast<void>(table.add(cid, body, watchAs(principal, token)));
        } else if (operation < 8) {
            table.remove(cid, randomBody());
        } else if (operation == 8) {
            table.dropSession(cid, principal, token);
        } else {
            table.dropConnection(cid);
        }
        INFO("step " << step << ", operation " << operation << ", connection " << cid);
        REQUIRE(indexAgrees(table));
        watched += table.topicCount(cid);
    }
    // The sequence watched something, so the comparison was not between empty tables.
    CHECK(watched > 4000);
}

// Mutation: let a watch that failed to be stored keep its index entry — the index names a connection that watches
// nothing, for ever.
TEST_CASE("a_watch_that_fails_to_be_stored_is_not_in_the_index", "[push][watch]") {
    WatchBody const body{.records = {"B", "D"},
                         .instances = {InstanceTopic{.modelType = "B", .primary = "B"},
                                       InstanceTopic{.modelType = "D", .primary = "D"}}};
    std::size_t failures = 0;
    for (std::size_t failing = 1;; ++failing) {
        ProbedTable table;
        ProbingLess::reset();
        static_cast<void>(table.add(1, records({"A", "C"}), watchAs("alice", "t")));
        static_cast<void>(table.add(1, instance("C", "C"), watchAs("alice", "t")));
        static_cast<void>(table.add(2, records({"B"}), watchAs("alice", "t")));
        ProbingLess::reset(failing);
        bool threw = false;
        try {
            static_cast<void>(table.add(1, body, watchAs("bob", "t")));
        } catch (std::runtime_error const&) {
            threw = true;
        }
        ProbingLess::reset();
        INFO("comparison " << failing);
        REQUIRE(indexAgrees(table));
        if (!threw) {
            break;
        }
        ++failures;
        // The same watch succeeds afterwards, and the index follows it.
        static_cast<void>(table.add(1, body, watchAs("bob", "t")));
        REQUIRE(table.watchersOf("B") == std::vector<ConnectionId>{1, 2});
        REQUIRE(table.watchersOf("D", "D") == std::vector<ConnectionId>{1});
    }
    CHECK(failures > 4);
}
