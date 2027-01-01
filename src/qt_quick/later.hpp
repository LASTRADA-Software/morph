// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <QCoreApplication>
#include <QEvent>
#include <QObject>
#include <functional>
#include <utility>

namespace morph::qt_quick::detail {

/// Runs one piece of work at the next turn of the event loop after it is asked for, and not once this is destroyed.
/// GUI thread only.
class Later final : public QObject {
public:
    /// @param work What runs, once for every `ask()`.
    explicit Later(std::function<void()> work) : _work{std::move(work)} {}

    /// Asks for the work.
    void ask() {
        // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): the event queue owns what is posted to it.
        QCoreApplication::postEvent(this, new QEvent{QEvent::User});
    }

protected:
    void customEvent(QEvent* /*event*/) override { _work(); }

private:
    std::function<void()> _work;
};

}  // namespace morph::qt_quick::detail
