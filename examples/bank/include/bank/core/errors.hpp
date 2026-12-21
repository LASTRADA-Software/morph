// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <morph/core/action_refusal.hpp>
#include <stdexcept>
#include <string>
#include <utility>

/// @file
/// Domain exceptions. A model's `execute(...)` throws one of these; morph
/// captures it as a `std::exception_ptr` and delivers it to the caller's
/// `.onError(...)` callback on the GUI executor.
///
/// Every `BankError` is an `ActionRefusal`: the caller did something the bank
/// refuses, so its code and text cross the wire to a remote client unchanged.
/// A `StoreError` is the server failing under the caller, so a remote client
/// reads only a reference to it and its text stays in the server's log.

namespace bank {

/// @brief Base class for all banking refusals.
struct BankError : morph::model::ActionRefusal {
    /// @brief A refusal with the generic code `bank.error`.
    /// @param message The text the caller reads.
    explicit BankError(std::string message) : BankError{"bank.error", std::move(message)} {}

protected:
    /// @brief A refusal with a subtype's code.
    /// @param code    The refusal's code.
    /// @param message The text the caller reads.
    BankError(std::string code, std::string message)
        : morph::model::ActionRefusal{std::move(code), {}, std::move(message)} {}
};

/// @brief A referenced entity (account, payee, loan, …) does not exist.
struct NotFound : BankError {
    /// @param message The text the caller reads.
    explicit NotFound(std::string message) : BankError{"bank.notFound", std::move(message)} {}
};

/// @brief An account lacked the funds (incl. overdraft) to complete a debit.
struct InsufficientFunds : BankError {
    /// @param message The text the caller reads.
    explicit InsufficientFunds(std::string message) : BankError{"bank.insufficientFunds", std::move(message)} {}
};

/// @brief The caller's session is not permitted to perform the action.
struct Unauthorized : BankError {
    /// @param message The text the caller reads.
    explicit Unauthorized(std::string message) : BankError{"bank.unauthorized", std::move(message)} {}
};

/// @brief The action's inputs failed validation.
struct ValidationError : BankError {
    /// @param message The text the caller reads.
    explicit ValidationError(std::string message) : BankError{"bank.validation", std::move(message)} {}
};

/// @brief The action conflicts with current state (e.g. closing a non-empty account).
struct ConflictError : BankError {
    /// @param message The text the caller reads.
    explicit ConflictError(std::string message) : BankError{"bank.conflict", std::move(message)} {}
};

/// @brief The store failed under the caller (a relation did not load). Not a refusal: its text, which names the
///        database's error, stays on the server.
struct StoreError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

}  // namespace bank
