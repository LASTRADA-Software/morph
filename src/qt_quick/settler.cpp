// SPDX-License-Identifier: Apache-2.0

#include "qt_quick/settler.hpp"

#include <QCoreApplication>
#include <QMetaObject>
#include <algorithm>
#include <exception>
#include <morph/core/logger.hpp>
#include <string>
#include <utility>

namespace morph::qt_quick::detail {

namespace {

// How many stages one run works through. Laying a container out can change its own size, which its parent asks for in
// turn, so a run goes on until nothing is asked, as deep as containers nest. Two containers that never agree are cut
// off here and go on at the next event, so a frame always ends.
constexpr int kMostStages = 64;
// How many polishes of one event loop turn the settler joins, for the same reason.
constexpr std::size_t kMostPolishes = 64;

}  // namespace

Settler::Settler(QQuickItem* parent) : QQuickItem{parent} { setVisible(false); }

void Settler::post() {
    if (!_posted) {
        _posted = true;
        // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): the event queue owns what is posted to it.
        QCoreApplication::postEvent(this, new QEvent{QEvent::User});
    }
}

void Settler::ask(QObject& owner, Stage stage, std::function<void()> settle) {
    Pending& pending = _pending.at(std::to_underlying(stage));
    auto const found = pending.work.find(&owner);
    if (found == pending.work.end()) {
        pending.work.emplace(&owner, Asked{.owner = &owner, .settle = std::move(settle)});
        pending.order.push_back(&owner);
    } else if (found->second.owner.isNull()) {
        // Another object at the address of one that was destroyed with its work pending.
        found->second = Asked{.owner = &owner, .settle = std::move(settle)};
    }
    post();
    // A run that is under way takes the new work itself.
    if (!_running && _polishes < kMostPolishes) {
        polish();
    }
}

void Settler::forget(QObject const& owner) noexcept {
    for (Pending& pending : _pending) {
        if (pending.work.erase(&owner) != 0) {
            std::erase(pending.order, &owner);
        }
    }
}

void Settler::watch(QObject& container) {
    QMetaObject const& type = *container.metaObject();
    int const signal = type.indexOfSignal("unsettled()");
    int const slot = metaObject()->indexOfMethod("settleSender()");
    if (signal < 0 || type.indexOfMethod("settleNow()") < 0) {
        return;
    }
    QObject::connect(&container, type.method(signal), this, metaObject()->method(slot));
    container.setProperty("watched", true);
    askLayout(container);
}

void Settler::settleSender() {
    if (QObject* const container = sender()) {
        askLayout(*container);
    }
}

void Settler::askLayout(QObject& container) {
    ask(container, Stage::Layouts, [&container] { QMetaObject::invokeMethod(&container, "settleNow"); });
}

bool Settler::idle() const noexcept {
    return std::ranges::all_of(_pending, [](Pending const& pending) { return pending.order.empty(); });
}

bool Settler::runStage() {
    Pending* stage = nullptr;
    for (Pending& pending : _pending) {
        if (!pending.order.empty()) {
            stage = &pending;
            break;
        }
    }
    if (stage == nullptr) {
        return false;
    }
    std::vector<QObject const*> const order = std::exchange(stage->order, {});
    for (QObject const* const owner : order) {
        // Looked up, not taken out with the order: work that runs may destroy the owner of work still to come.
        auto const found = stage->work.find(owner);
        if (found == stage->work.end()) {
            continue;
        }
        Asked const asked = std::move(found->second);
        stage->work.erase(found);
        if (asked.owner.isNull()) {
            continue;
        }
        try {
            asked.settle();
        } catch (std::exception const& error) {
            // Qt calls from here, and an exception never unwinds through it.
            morph::log::logError(std::string{"morph::qt_quick: laying out a container threw: "} + error.what());
        } catch (...) {
            morph::log::logError("morph::qt_quick: laying out a container threw");
        }
    }
    return true;
}

void Settler::settleNow() {
    if (_running) {
        return;
    }
    _running = true;
    int stages = 0;
    while (stages < kMostStages && runStage()) {
        ++stages;
    }
    _running = false;
    if (!idle()) {
        post();
    }
}

void Settler::updatePolish() {
    ++_polishes;
    settleNow();
}

bool Settler::event(QEvent* event) {
    if (event->type() != QEvent::User) {
        return QQuickItem::event(event);
    }
    _posted = false;
    _polishes = 0;
    settleNow();
    return true;
}

}  // namespace morph::qt_quick::detail
