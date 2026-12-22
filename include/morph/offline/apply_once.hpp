// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <concepts>
#include <optional>
#include <stdexcept>
#include <type_traits>
#include <utility>

#include "replay_ledger.hpp"

/// @file
/// @brief `applyOnce()`: a write guarded by a replay ledger, applied at most
///        once per id, with a lost race answered by the winner's result.
///
/// Specified in `docs/spec/offline/offline.md`, "`applyOnce`".

namespace morph::offline {

/// @brief What the write passed to `applyOnce()` did inside its transaction.
/// @tparam Result The answer a caller receives.
template <typename Result>
struct GuardedWrite {
    /// @brief What the guard reported: the `IReplayLedger::record()` call in
    ///        the write's transaction, or the host's own equivalent.
    RecordOutcome outcome{RecordOutcome::NotKeyed};
    /// @brief The write's answer. Required when `outcome` is
    ///        `RecordOutcome::Recorded` or `RecordOutcome::NotKeyed`; ignored
    ///        when it is `RecordOutcome::AlreadyRecorded`, where the winner's
    ///        result is looked up instead.
    std::optional<Result> result;
};

/// @brief A transaction `applyOnce()` can drive: `commit()` makes its writes
///        durable, and destroying it without a `commit()` rolls them back.
///        `Transaction` is the host's transaction type.
template <typename Transaction>
concept GuardTransaction = std::destructible<Transaction> && requires(Transaction& transaction) {
    { transaction.commit() };
};

/// @brief Thrown by `applyOnce()` when the guard reports a lost race and the
///        lookup that follows finds no winner, or when a write that won
///        returns no result.
///
/// Either means the host's lookup and its guard disagree about what is
/// recorded, so there is no answer to give. The transaction is rolled back
/// before it is thrown.
class GuardedWriteError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

/// @brief Applies a write at most once per id: looks up, else writes and
///        records in one transaction, and on a lost race rolls that back and
///        answers the winner.
///
/// The sequence, in order:
/// 1. `lookup()`. An engaged answer is returned, and nothing else runs.
/// 2. `begin()` opens the transaction, and `write(transaction)` makes the
///    write and records its id through the guard inside it, reporting the
///    guard's `RecordOutcome` in its `GuardedWrite`.
/// 3. `RecordOutcome::Recorded` or `RecordOutcome::NotKeyed`: the transaction
///    is committed and the write's result returned. An unkeyed write has no
///    identity to deduplicate on, so it is applied every time.
/// 4. `RecordOutcome::AlreadyRecorded`: another call recorded the id between
///    step 1 and the guard. The transaction is destroyed uncommitted, which
///    rolls this call's write back, and `lookup()` runs again: its answer —
///    the winner's result — is returned.
///
/// @par Failure
/// A throw from `begin()`, `write()` or `commit()` propagates unchanged; a
/// throw after the transaction exists destroys it uncommitted, so nothing
/// this call wrote is kept. A throw from either `lookup()` propagates
/// unchanged, and the second one runs only after the rollback.
///
/// @par Lookup
/// `lookup()` is the host's, not necessarily an `IReplayLedger::lookup()`: a
/// host whose dedup is its own row (an event table with a unique event id)
/// passes the read of that row, and reports the outcome of inserting it as
/// the guard's. It reads outside the write's transaction, so a read lock it
/// takes is not held across the write.
///
/// @tparam Lookup   Callable `() -> std::optional<Result>`.
/// @tparam Begin    Callable `() -> Transaction`, with `Transaction`
///                  satisfying `GuardTransaction`.
/// @tparam Write    Callable `(Transaction&) -> GuardedWrite<Result>`.
/// @param lookup The result an earlier call recorded for the id, if any.
/// @param begin  Opens the transaction the write and its guard run in.
/// @param write  Makes the write and records the id, inside the transaction.
/// @return The result of the call that recorded the id: this one, or the
///         winner of a race with it.
/// @throws GuardedWriteError if the guard reports a lost race and the second
///         lookup finds nothing, or a winning write returns no result.
template <typename Lookup, typename Begin, typename Write>
[[nodiscard]] auto applyOnce(Lookup lookup, Begin begin, Write write) ->
    typename std::invoke_result_t<Lookup&>::value_type {
    using Result = typename std::invoke_result_t<Lookup&>::value_type;
    using Transaction = std::invoke_result_t<Begin&>;
    static_assert(GuardTransaction<Transaction>, "applyOnce: begin() must return a GuardTransaction");
    static_assert(std::is_same_v<std::invoke_result_t<Write&, Transaction&>, GuardedWrite<Result>>,
                  "applyOnce: write(transaction) must return GuardedWrite<Result>");

    if (auto earlier = lookup()) {
        return std::move(*earlier);
    }
    {
        auto transaction = begin();
        GuardedWrite<Result> written = write(transaction);
        switch (written.outcome) {
            case RecordOutcome::Recorded:
            case RecordOutcome::NotKeyed:
                if (!written.result.has_value()) {
                    throw GuardedWriteError{"applyOnce: the write won but returned no result"};
                }
                transaction.commit();
                return std::move(*written.result);
            case RecordOutcome::AlreadyRecorded:
            default:
                // `default:` only for -Wswitch-default; every enumerator is listed, so -Wswitch-enum still names
                // this switch when one is added.
                break;
        }
    }
    if (auto winner = lookup()) {
        return std::move(*winner);
    }
    throw GuardedWriteError{"applyOnce: the guard reported the id recorded, and the lookup finds no result for it"};
}

}  // namespace morph::offline
