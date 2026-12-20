// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <QCoreApplication>
#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QThread>
#include <core/async/ExecutorContext.hpp>
#include <functional>
#include <morph/attributes.hpp>
#include <morph/core/executor.hpp>
#include <utility>

namespace morph::qt {

/// @brief `IExecutor` implementation that posts tasks to a Qt event loop.
///
/// Uses `QMetaObject::invokeMethod` with `Qt::QueuedConnection` so the callable
/// always runs on the thread that owns the configured context object — by
/// default `QCoreApplication::instance()`, i.e. the GUI thread.
///
/// Thread-safe: `post()` may be called from any thread. No `QObject` subclass is
/// required by the caller.
///
/// Each delivered task runs inside a `core::async::ExecutorScope` naming this
/// executor, so `morph::exec::runningOn(*this)` is true inside it.
///
/// **A task still queued when this executor is destroyed is dropped, not run,
/// and its captures are released by the destruction itself.** Tasks are posted
/// to a receiver `QObject` this executor owns, and the destructor deletes it;
/// Qt removes and destroys the events still queued for a `QObject` when it is
/// deleted. So nothing a task captured outlives the executor: a host may reuse
/// it at once (remove a file a log's queued append kept open, say) without
/// pumping the event loop first. The destructor runs those captures'
/// destructors on its own thread, after the receiver is gone, so a destructor
/// that posts to this executor reaches no queue and its task is dropped.
///
/// Dropping is the correct outcome rather than a lesser evil: a completion
/// chain being torn down has nobody left to observe its result, and
/// `Completion`'s orphan logging already covers a completion that never
/// resolves.
///
/// The receiver is a child of the context when this executor is constructed
/// on the context's thread, so it follows the context to another thread; made
/// on any other thread, it is placed on the context's thread at construction
/// and stays there.
///
/// **Boundary of the guarantee.** This executor is destroyed on the thread
/// that runs its context's event loop, which holds for every owner in this
/// repository; it may be destroyed inside one of its own tasks. Destroying one
/// from another thread while its loop is mid-delivery needs external
/// synchronisation, as deleting any `QObject` from a foreign thread does.
class QtExecutor : public ::morph::exec::IExecutor {
public:
    /// @brief Constructs an executor that posts tasks to @p context's thread.
    ///
    /// @param context `QObject` whose owning thread's event loop runs posted
    /// tasks. Defaults to `QCoreApplication::instance()`, i.e. the GUI thread.
    /// Constructed on @p context's thread, tasks follow @p context when it is
    /// moved to another thread; constructed on another thread, they run on the
    /// thread @p context had at construction.
    /// Passing `nullptr` (e.g. when constructed
    /// before `QCoreApplication` exists) makes `post()` a no-op. Borrowed,
    /// not owned: a non-null @p context must outlive this executor.
    explicit QtExecutor(QObject* context MORPH_LIFETIMEBOUND = QCoreApplication::instance())
        : _receiver{makeReceiver(context)} {}

    QtExecutor(const QtExecutor&) = delete;
    QtExecutor& operator=(const QtExecutor&) = delete;
    QtExecutor(QtExecutor&&) = delete;
    QtExecutor& operator=(QtExecutor&&) = delete;

    /// @brief Deletes the receiver, which drops every still-queued task and
    ///        destroys its captures before returning.
    ~QtExecutor() override {
        // Null when the context was null, or when the context was destroyed first and took its child with it.
        delete _receiver.data();  // NOLINT(cppcoreguidelines-owning-memory): this executor owns the receiver.
    }

    /// @brief Posts @p fn to the Qt event loop for execution on the context's thread.
    ///
    /// Returns immediately. @p fn is invoked asynchronously once the event loop
    /// processes the queued event, unless this executor is destroyed first;
    /// see the class docstring.
    ///
    /// @param fn Callable to execute on the context object's thread.
    void post(std::function<void()> fn) override {
        QObject* const receiver = _receiver.data();
        if (receiver == nullptr) {
            return;
        }
        QMetaObject::invokeMethod(
            receiver,
            [this, fn = std::move(fn)] {
                // The event is delivered only while the receiver exists, and the receiver ends with this executor,
                // on the thread that delivers: `this` is alive here.
                ::core::async::ExecutorScope const scope{coreExecutor()};
                fn();
            },
            Qt::QueuedConnection);
    }

private:
    static QObject* makeReceiver(QObject* context) {
        if (context == nullptr) {
            return nullptr;
        }
        if (context->thread() == QThread::currentThread()) {
            // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): owned by this executor; the context deletes it too.
            return new QObject{context};
        }
        // A child must be made on its parent's thread, so this one is made here and moved to the context's.
        auto* const receiver = new QObject;  // NOLINT(cppcoreguidelines-owning-memory): owned by this executor.
        receiver->moveToThread(context->thread());
        return receiver;
    }

    // The object queued tasks are delivered to. A `QPointer`, since a context destroyed before this executor deletes
    // its child receiver with it.
    QPointer<QObject> _receiver;
};

}  // namespace morph::qt
