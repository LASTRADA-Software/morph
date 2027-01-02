// SPDX-License-Identifier: Apache-2.0

#include "tui/context.hpp"

#include <algorithm>
#include <memory>
#include <utility>
#include <vector>

#include "tui/drag.hpp"
#include "tui/table_widget.hpp"
#include "tui/widget.hpp"

namespace morph::tui::detail {

Context::Context(::core::tui::Screen& target) : screen{&target}, drag{std::make_unique<DragController>(*this)} {}

Context::~Context() = default;

WidgetBase* Context::ownerOf(::core::tui::Component const* view) const {
    auto const found = owners.find(view);
    return found == owners.end() ? nullptr : found->second;
}

void Context::forget(WidgetBase& widget) {
    std::erase(roots, &widget);
    if (ignoredPress.widget == &widget) {
        ignoredPress = {};
    }
    std::erase(popups, &widget);
    std::erase(spotlights, &widget);
    if (spotlit == &widget) {
        spotlit = nullptr;
    }
    std::erase_if(spanTables,
                  [&widget](TableImpl const* table) { return static_cast<WidgetBase const*>(table) == &widget; });
    std::erase_if(windowTables,
                  [&widget](TableImpl const* table) { return static_cast<WidgetBase const*>(table) == &widget; });
    std::erase_if(focusedTables,
                  [&widget](TableImpl const* table) { return static_cast<WidgetBase const*>(table) == &widget; });
    std::erase(endedPresses, &widget);
    if (givenUp == &widget.view()) {
        givenUp = nullptr;
    }
    if (pressed == &widget) {
        pressed = nullptr;
    }
    for (auto** const watch : watches) {
        if (*watch == &widget) {
            *watch = nullptr;
        }
    }
    drag->forget(widget);
    targetsChanged();
}

bool Context::spotlightMisplaced() const {
    return std::ranges::any_of(spotlights, [](WidgetBase const* spotlight) { return spotlight->placementStale(); });
}

void Context::targetsChanged() const {
    for (WidgetBase* const spotlight : std::vector<WidgetBase*>{spotlights}) {
        spotlight->targetsChanged();
    }
}

void Context::endPress() {
    drag->cancel();
    if (auto* const widget = std::exchange(pressed, nullptr)) {
        endedPresses.push_back(widget);
        screen->invalidate();
    }
}

void Context::reportEndedPresses() {
    std::vector<WidgetBase*> ended = std::exchange(endedPresses, {});
    for (auto& widget : ended) {
        watches.push_back(&widget);
    }
    // By place, not by reference: a handler may destroy a widget still to come, which leaves null in its slot.
    try {
        // NOLINTNEXTLINE(modernize-loop-convert): by place, as said above
        for (std::size_t at = 0; at < ended.size(); ++at) {
            if (auto* const widget = ended.at(at); widget != nullptr && widget != pressed) {
                static_cast<void>(widget->pressEnded());
            }
        }
    } catch (...) {
        for (auto& widget : ended) {
            std::erase(watches, &widget);
        }
        throw;
    }
    for (auto& widget : ended) {
        std::erase(watches, &widget);
    }
}

}  // namespace morph::tui::detail
