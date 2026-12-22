// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <Lightweight/DataMapper/DataMapper.hpp>
#include <Lightweight/SqlConnection.hpp>
#include <Lightweight/SqlStatement.hpp>
#include <Lightweight/SqlTransaction.hpp>
#include <string>

/// @file
/// The pieces a module needs to run a write through `morph::offline::applyOnce`: a transaction of its own, and an
/// insert that reports a repeated unique key instead of failing on it.

namespace lims {

/// @brief A mapper and the transaction over its connection, for `morph::offline::applyOnce`: `commit()` commits, and
///        destroying it uncommitted rolls the write back.
///
/// The transaction opens with its first statement, so reads on other connections made before that statement hold no
/// lock this transaction waits on.
struct WriteTransaction {
    Lightweight::DataMapper mapper;
    Lightweight::SqlTransaction sqlTxn{mapper.Connection(), Lightweight::SqlTransactionMode::ROLLBACK};

    /// @brief Commits the write.
    void commit() { sqlTxn.Commit(); }
};

/// @brief Runs @p insertSql unless a row with the same unique key is there.
///
/// A row that repeats a unique key is skipped rather than refused (`ON CONFLICT DO NOTHING`, as SQLite and PostgreSQL
/// spell it), so the transaction around it stays usable and the caller learns the outcome from the row count, never
/// from an exception.
/// @param connection The caller's connection, inside its transaction.
/// @param insertSql A single-row `INSERT` statement.
/// @return `true` when the row was inserted; `false` when a row with its unique key was there already.
[[nodiscard]] inline bool insertUnlessPresent(Lightweight::SqlConnection& connection, std::string const& insertSql) {
    Lightweight::SqlStatement statement{connection};
    return statement.ExecuteDirect(insertSql + " ON CONFLICT DO NOTHING").NumRowsAffected() == 1U;
}

}  // namespace lims
