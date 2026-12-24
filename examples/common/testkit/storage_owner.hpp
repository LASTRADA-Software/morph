// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/async/Task.hpp>
#include <morph/core/executor.hpp>
#include <stdexcept>
#include <tuple>
#include <utility>

/// @file
/// The owner a ladder test gives the storage it builds on its own thread: an
/// action log, an offline queue. A mirror of `morph::testing::storageOwner()`
/// (`tests/test_support.hpp`), which has no include path from `examples/`.

namespace morph::ladder::testkit {

/// @brief This thread's storage owner: one `MainThreadExecutor` per thread.
///
/// Storage constructed on the test's thread counts that thread as its owner,
/// so the test body and a model it calls directly use the storage's verbs at
/// once. A write made from another thread (a model's strand on a pool) is
/// posted here and runs when the test pumps it (`storageOwner().drain()`).
/// @return This thread's storage owner.
inline ::morph::exec::MainThreadExecutor& storageOwner() {
    thread_local ::morph::exec::MainThreadExecutor owner;
    return owner;
}

/// @brief Runs @p task on this thread, pumping this thread's storage owner while it waits on storage there.
///
/// For a handler called directly that awaits storage this thread owns (a log's entries): the answer is delivered
/// through the owner's queue, which nothing else pumps in a test that calls the model itself.
/// @tparam T The task's result.
/// @param task The task, not yet started.
/// @return Its result; its exception is rethrown.
/// @throws std::logic_error if it still waits after the owner has nothing left to run.
template <typename T>
T runOnStorageOwner(::core::async::Task<T> task) {
    task.handle().resume();
    for (int round = 0; !task.done() && round < 64; ++round) {
        storageOwner().drain();
    }
    if (!task.done()) {
        // Its frame is left, not freed: whatever it waits on still points into it.
        std::ignore = task.release();
        throw std::logic_error{
            "runOnStorageOwner: the task waits on something this thread's storage owner never runs"};
    }
    return task.result();
}

}  // namespace morph::ladder::testkit
