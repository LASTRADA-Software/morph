// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <QEvent>
#include <QObject>
#include <QPointer>
#include <QQuickItem>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <unordered_map>
#include <vector>

namespace morph::qt_quick::detail {

/// Runs the work a burst of changes leaves to do once, before anything is drawn: a container asks to be laid out
/// again for every change of a child, and is laid out once for all of them.
///
/// What was asked runs at the next event the loop delivers or at the polish that precedes a frame, whichever comes
/// first, so a frame never shows what is still unsettled, a window grabbed without a turn of the event loop included.
/// It never runs inside the call that asks: a child's size change is reported from the middle of the child's
/// bindings, and a size written to it there leaves them at stale values.
///
/// The item draws nothing; it is an item because only an item is polished. GUI thread only.
class Settler final : public QQuickItem {
    Q_OBJECT

public:
    /// The order the asked work runs in: all of a stage, and what it asks for in turn, before the next stage.
    enum class Stage : std::uint8_t {
        Tables,   ///< What a table derives from its rows: their stripes, their spans, their columns' widths.
        Layouts,  ///< Where a container puts its children.
    };

    /// A settler in @p parent, whose window's frames it settles before.
    explicit Settler(QQuickItem* parent);

    /// Asks for @p settle to run once for @p owner in @p stage. A second ask for the same owner and stage before the
    /// first has run is the same ask. Nothing runs for an owner that is destroyed first.
    void ask(QObject& owner, Stage stage, std::function<void()> settle);

    /// Drops what was asked for @p owner.
    void forget(QObject const& owner) noexcept;

    /// Has @p container's `settleNow()` run whenever the container emits `unsettled()`, and once for what changed
    /// before this call. A component without the two, such as a host's own in place of a MorphUi one, is left alone.
    void watch(QObject& container);

    /// Runs everything asked so far. Does nothing while it is already running.
    void settleNow();

protected:
    void updatePolish() override;
    bool event(QEvent* event) override;

private:
    // `unsettled()` of a watched container, which is the sender. Invokable, so a signal found by name connects to it.
    Q_INVOKABLE void settleSender();

    struct Asked {
        QPointer<QObject> owner;
        std::function<void()> settle;
    };
    // The asked work of one stage: the owners in the order they asked, and what each asked for.
    struct Pending {
        std::vector<QObject const*> order;
        std::unordered_map<QObject const*, Asked> work;
    };

    void askLayout(QObject& container);
    void post();
    // Runs the first stage that has work; whether there was one.
    bool runStage();
    [[nodiscard]] bool idle() const noexcept;

    std::array<Pending, 2> _pending;
    bool _running = false;
    bool _posted = false;
    std::size_t _polishes = 0;
};

}  // namespace morph::qt_quick::detail
