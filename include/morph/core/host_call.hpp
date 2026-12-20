// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <concepts>
#include <exception>
#include <functional>
#include <stdexcept>
#include <type_traits>
#include <utility>

#include "completion.hpp"
#include "executor.hpp"

/// @file
/// @brief Calling what a host supplies from a producer that owes someone an
///        answer: the call's throw becomes the answer instead of leaving it
///        owed.

namespace morph::async {

/// @brief The failure a host's call that returned an empty `Completion` (one
///        with no state, which never settles) is reported as.
///
/// `callHost` rejects with it; a producer that fails such a call in place,
/// without `callHost`, uses it too, so the two report it alike.
/// @return A `std::runtime_error`.
[[nodiscard]] inline std::exception_ptr emptyCompletionError() {
    return std::make_exception_ptr(std::runtime_error{"a host's call returned an empty Completion"});
}

/// @brief Calls a host-supplied asynchronous producer so that its every
///        outcome arrives through the `Completion`.
///
/// A host's producer may fail in three ways: through its `Completion`, by
/// throwing before it returns one, and by returning one with no state, which
/// never settles. A caller that holds a promise, or a mark that a call is in
/// flight, would have to handle each. Through here all three reach its
/// `onError`, on @p owner, as a task of its own: never inside this call.
///
/// @tparam Call A callable returning a `Completion`.
/// @param owner Executor a rejection made here is delivered on. It must
///              outlive the returned completion's delivery.
/// @param call  The call to make; run once, before this returns.
/// @return What @p call returned, or a `Completion` rejected with what it
///         threw, or with `std::runtime_error` when it returned an empty one.
template <std::invocable Call>
[[nodiscard]] std::invoke_result_t<Call> callHost(::morph::exec::IExecutor& owner, Call&& call) {
    using Made = std::invoke_result_t<Call>;
    std::exception_ptr failure;
    try {
        Made made = std::invoke(std::forward<Call>(call));
        if (made.state() != nullptr) {
            return made;
        }
        failure = emptyCompletionError();
    } catch (...) {
        failure = std::current_exception();
    }
    auto [completion, promise] = Made::makeSettleable(&owner);
    promise.reject(failure);
    return std::move(completion);
}

/// @brief Settles @p promise with what @p make returns, or with what it throws.
/// @tparam Promise A `Completion<T>::Promise`.
/// @tparam Make    A callable returning a `T`.
/// @param promise The promise owed; settled when this returns.
/// @param make    Computes the value; run once, before this returns.
template <typename Promise, std::invocable Make>
void settleWith(Promise& promise, Make&& make) {
    try {
        promise.resolve(std::invoke(std::forward<Make>(make)));
    } catch (...) {
        promise.reject(std::current_exception());
    }
}

}  // namespace morph::async
