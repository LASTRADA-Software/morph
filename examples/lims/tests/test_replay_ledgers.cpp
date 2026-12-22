// SPDX-License-Identifier: Apache-2.0
//
// The IReplayLedger conformance suite against a SQL ledger of this rung, which keeps its entries in a table with a
// unique index on (scope, id): the record-twice rule is decided there by the index, not by a map.

#include <Lightweight/DataMapper/DataMapper.hpp>
#include <Lightweight/SqlStatement.hpp>
#include <catch2/catch_test_macros.hpp>
#include <memory>
#include <morph/offline/replay_ledger.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "../../../tests/replay_ledger_conformance.hpp"
#include "lims/billing/db/billing_entity.hpp"
#include "lims/billing/db/consumed_events.hpp"
#include "testkit/db_fixture.hpp"

namespace {

/// A `ConsumedEvents` over a mapper of its own, on an emptied table: each one is the fresh, empty ledger the suite
/// asks its factory for.
class OwnedConsumedEvents final : public morph::offline::IReplayLedger {
public:
    OwnedConsumedEvents() {
        Lightweight::SqlStatement statement{_mapper.Connection()};
        static_cast<void>(statement.ExecuteDirect(
            _mapper.Connection().Query(lims::db::ConsumedEventRecord::TableName).Delete().ToSql()));
    }

protected:
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters) -- scope/opId, not interchangeable
    [[nodiscard]] std::optional<std::string> doLookup(std::string_view scope, std::string_view opId) const override {
        return _ledger.lookup(scope, opId);
    }
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters) -- scope/opId, not interchangeable
    [[nodiscard]] morph::offline::RecordOutcome doRecord(std::string_view scope, std::string_view opId,
                                                         std::string payload) override {
        return _ledger.record(scope, opId, std::move(payload));
    }

private:
    Lightweight::DataMapper _mapper;
    lims::ConsumedEvents _ledger{_mapper};
};

}  // namespace

// Mutation: record with a plain insert, refused by the unique index (a repeat throws instead of reporting
// AlreadyRecorded); report every insert as Recorded.
TEST_CASE("replay ledgers: billing's consumed events conform to IReplayLedger", "[lims][billing][replay_ledger]") {
    morph::ladder::testkit::DbFixture const fixture;
    morph::test::checkReplayLedgerContract("lims::ConsumedEvents",
                                           [] { return std::make_unique<OwnedConsumedEvents>(); });
}
