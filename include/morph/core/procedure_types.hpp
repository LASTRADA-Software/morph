// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

/// @file
/// @brief The values and errors of procedures that a backend needs without the procedure machinery: the limits,
///        `ProcedureOptions`, `Phase`, `Incomplete` and the `Procedure*` errors. `procedure.hpp` includes it.
///
/// Specified in `docs/spec/core/procedures.md`.

namespace morph::procedure {

/// @brief How many instances one attempt of a procedure may hold, shared and temporary together, a duplicate
///        counted once. Inclusive.
inline constexpr std::size_t kMaxAcquired = 16;

/// @brief The acquire timeout a backend uses unless it is given another.
inline constexpr std::chrono::milliseconds kDefaultAcquireTimeout{5000};

/// @brief The longest acquire timeout a backend accepts. Inclusive.
inline constexpr std::chrono::milliseconds kMaxAcquireTimeout{60000};

/// @brief How many times, in total, the framework runs a procedure whose attempts end in a conflict.
inline constexpr int kConflictAttempts = 3;

/// @brief The shortest wait between two attempts of a procedure. Inclusive.
inline constexpr std::chrono::milliseconds kConflictBackoffMin{5};

/// @brief The longest wait between two attempts of a procedure. Inclusive.
inline constexpr std::chrono::milliseconds kConflictBackoffMax{50};

/// @brief What a backend lets its procedures do.
struct ProcedureOptions {
    /// @brief How long `acquire` waits for one gate before it fails with `ProcedureBusyError`.
    std::chrono::milliseconds acquireTimeout = kDefaultAcquireTimeout;

    /// @brief Refuses options a backend must not run with.
    /// @throws std::invalid_argument if `acquireTimeout` is not in (0, `kMaxAcquireTimeout`].
    void validate() const {
        if (acquireTimeout.count() <= 0) {
            throw std::invalid_argument("ProcedureOptions: acquireTimeout must be positive");
        }
        if (acquireTimeout > kMaxAcquireTimeout) {
            throw std::invalid_argument("ProcedureOptions: acquireTimeout must not exceed 60 s");
        }
    }
};

/// @brief Where a procedure stands relative to its commit point.
enum class Phase : std::uint8_t {
    Preparing,   ///< From the start until `commit` is called.
    Committing,  ///< While `commit`'s function runs.
    Committed,   ///< From the moment `commit`'s function returned until the procedure ends.
};

/// @brief What `onProcedureIncomplete` is told about a procedure that threw at or after its commit point.
struct Incomplete {
    /// @brief The procedure's action id.
    std::string procedure;
    /// @brief The phase the throw happened in: `Committing` or `Committed`.
    Phase phase = Phase::Committing;
    /// @brief `what()` of the throw.
    std::string cause;
};

/// @brief The acquire timeout ended a wait for a gate.
struct ProcedureBusyError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

/// @brief A gate that sorts below one the procedure holds was not free. The framework retries the procedure.
struct ProcedureConflictError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

/// @brief An `acquire` would have held more than `kMaxAcquired` instances, or a server's `maxLiveModels` refused
///        the instance it would have created.
struct ProcedureLimitError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

namespace detail {

/// @brief The type id of `morph::procedure::Procedures`, which `journal::replay` refuses.
inline constexpr std::string_view kProceduresTypeId = "morph.Procedures";

}  // namespace detail

/// @brief A procedure threw after its commit point: its writes are durable and part of its memory may be applied.
class ProcedureApplyError : public std::runtime_error {
public:
    /// @param cause `what()` of the throw.
    explicit ProcedureApplyError(std::string cause)
        : std::runtime_error{"procedure committed but did not finish: " + cause}, _cause{std::move(cause)} {}

    /// @brief The text of the throw that stopped the procedure after its commit point.
    /// @return The cause.
    [[nodiscard]] std::string const& cause() const noexcept { return _cause; }

private:
    std::string _cause;
};

}  // namespace morph::procedure
