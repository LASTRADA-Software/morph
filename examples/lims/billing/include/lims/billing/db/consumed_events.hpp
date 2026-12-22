// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <Lightweight/DataMapper/DataMapper.hpp>
#include <morph/offline/replay_ledger.hpp>
#include <optional>
#include <string>
#include <string_view>

/// @file
/// The events billing consumed, as an `IReplayLedger`. Billing-internal: no model header includes it.

namespace lims {

/// @brief The events billing consumed, as an `IReplayLedger` over `billing_consumed_events`, constructed over the
///        caller's open mapper so a recorded event id commits in the transaction of the line it made. The payload is
///        the line's id.
class ConsumedEvents final : public ::morph::offline::IReplayLedger {
public:
    /// @param mapper The caller's mapper. Borrowed: it must outlive this instance.
    explicit ConsumedEvents(Lightweight::DataMapper& mapper) : _mapper{mapper} {}

protected:
    /// @brief The line recorded for @p opId within @p scope.
    /// @param scope The scope.
    /// @param opId The event's id.
    /// @return The line's id as text, or nothing.
    [[nodiscard]] std::optional<std::string> doLookup(std::string_view scope, std::string_view opId) const override;

    /// @brief Records @p opId within @p scope with the line @p payload, unless it is recorded already.
    /// @param scope The scope.
    /// @param opId The event's id.
    /// @param payload The line's id as text.
    /// @return `Recorded` when this call inserted the row; `AlreadyRecorded` when the unique index on (scope, event
    /// id)
    ///         already held one, which is kept.
    [[nodiscard]] ::morph::offline::RecordOutcome doRecord(std::string_view scope, std::string_view opId,
                                                           std::string payload) override;

private:
    // Borrowed for one call; never reseated.
    // NOLINTNEXTLINE(cppcoreguidelines-avoid-const-or-ref-data-members)
    Lightweight::DataMapper& _mapper;
};

}  // namespace lims
