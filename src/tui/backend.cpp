// SPDX-License-Identifier: Apache-2.0

#include <core/tui/Screen.hpp>
#include <core/tui/ScreenSurface.hpp>
#include <core/tui/TerminalOutput.hpp>
#include <functional>
#include <memory>
#include <morph/tui/backend.hpp>
#include <string>
#include <string_view>
#include <utility>

#include "tui/container_widgets.hpp"
#include "tui/context.hpp"
#include "tui/display_widgets.hpp"
#include "tui/drag.hpp"
#include "tui/field_widgets.hpp"
#include "tui/leaf_widgets.hpp"
#include "tui/list_widgets.hpp"
#include "tui/region_widgets.hpp"
#include "tui/table_widget.hpp"
#include "tui/widget.hpp"

namespace morph::tui {

struct Backend::Impl {
    Impl(::core::tui::Screen& screen, Clock now) : context{screen} {
        if (now) {
            context.now = std::move(now);
        }
    }
    detail::Context context;
    std::function<void(std::string const&)> onWidthClass;
    // The class last reported, or current when the listener was registered.
    std::string reported;
    std::function<void()> onSurface;
    // The height class last reported, as `reported`.
    std::string reportedHeight;
};

namespace {

template <class WidgetType, class... Args>
std::unique_ptr<WidgetType> make(detail::Context& context, ui::ContainerWidget* parent, Args&&... args) {
    auto widget = std::make_unique<WidgetType>(context, std::forward<Args>(args)...);
    detail::attach(context, parent, *widget);
    return widget;
}

}  // namespace

Backend::Backend(::core::tui::Screen& screen, Clock now) : _impl{std::make_unique<Impl>(screen, std::move(now))} {}

Backend::~Backend() = default;

std::unique_ptr<ui::TextWidget> Backend::createText(ui::ContainerWidget* parent) {
    return make<detail::TextImpl>(_impl->context, parent);
}

std::unique_ptr<ui::ButtonWidget> Backend::createButton(ui::ContainerWidget* parent) {
    return make<detail::ButtonImpl>(_impl->context, parent);
}

std::unique_ptr<ui::TextInputWidget> Backend::createTextInput(ui::ContainerWidget* parent, ui::TextInputMode mode) {
    return make<detail::TextInputImpl>(_impl->context, parent, mode);
}

std::unique_ptr<ui::CheckboxWidget> Backend::createCheckbox(ui::ContainerWidget* parent) {
    return make<detail::CheckboxImpl>(_impl->context, parent);
}

std::unique_ptr<ui::SelectWidget> Backend::createSelect(ui::ContainerWidget* parent, ui::SelectStyle style) {
    if (style == ui::SelectStyle::Radio) {
        return make<detail::RadioSelectImpl>(_impl->context, parent);
    }
    if (style == ui::SelectStyle::Segmented) {
        return make<detail::SegmentedSelectImpl>(_impl->context, parent);
    }
    return make<detail::DropdownSelectImpl>(_impl->context, parent);
}

std::unique_ptr<ui::MenuWidget> Backend::createMenu(ui::ContainerWidget* parent, ui::MenuStyle style) {
    if (style == ui::MenuStyle::Button) {
        return make<detail::MenuButtonImpl>(_impl->context, parent);
    }
    return make<detail::MenuImpl>(_impl->context, parent);
}

std::unique_ptr<ui::StackWidget> Backend::createStack(ui::ContainerWidget* parent, ui::Axis axis) {
    return make<detail::StackImpl>(_impl->context, parent, axis);
}

std::unique_ptr<ui::GridWidget> Backend::createGrid(ui::ContainerWidget* parent) {
    return make<detail::GridImpl>(_impl->context, parent);
}

std::unique_ptr<ui::SpacerWidget> Backend::createSpacer(ui::ContainerWidget* parent) {
    return make<detail::SpacerImpl>(_impl->context, parent);
}

std::unique_ptr<ui::PanelWidget> Backend::createPanel(ui::ContainerWidget* parent) {
    return make<detail::PanelImpl>(_impl->context, parent);
}

std::unique_ptr<ui::ScrollWidget> Backend::createScroll(ui::ContainerWidget* parent, ui::Axis axis) {
    return make<detail::ScrollImpl>(_impl->context, parent, axis);
}

std::unique_ptr<ui::SlotWidget> Backend::createSlot(ui::ContainerWidget* parent) {
    return make<detail::SlotImpl>(_impl->context, parent);
}

std::unique_ptr<ui::TabsWidget> Backend::createTabs(ui::ContainerWidget* parent) {
    return make<detail::TabsImpl>(_impl->context, parent);
}

std::unique_ptr<ui::DialogWidget> Backend::createDialog(ui::ContainerWidget* parent) {
    return make<detail::DialogImpl>(_impl->context, parent);
}

std::unique_ptr<ui::PopoverWidget> Backend::createPopover(ui::ContainerWidget* parent) {
    return make<detail::PopoverImpl>(_impl->context, parent);
}

std::unique_ptr<ui::SpotlightWidget> Backend::createSpotlight(ui::ContainerWidget* parent) {
    return make<detail::SpotlightImpl>(_impl->context, parent);
}

std::unique_ptr<ui::ToastWidget> Backend::createToast(ui::ContainerWidget* parent) {
    return make<detail::ToastImpl>(_impl->context, parent);
}

std::unique_ptr<ui::BusyWidget> Backend::createBusy(ui::ContainerWidget* parent) {
    return make<detail::BusyImpl>(_impl->context, parent);
}

std::unique_ptr<ui::TableWidget> Backend::createTable(ui::ContainerWidget* parent) {
    return make<detail::TableImpl>(_impl->context, parent);
}

std::unique_ptr<ui::DateTimeInputWidget> Backend::createDateTimeInput(ui::ContainerWidget* parent, ui::DateMode mode,
                                                                      int offsetMinutes) {
    return make<detail::DateTimeInputImpl>(_impl->context, parent, mode, offsetMinutes);
}

std::unique_ptr<ui::SliderWidget> Backend::createSlider(ui::ContainerWidget* parent) {
    return make<detail::SliderImpl>(_impl->context, parent);
}

std::unique_ptr<ui::FilePickerWidget> Backend::createFilePicker(ui::ContainerWidget* parent, ui::FilePickerMode mode) {
    return make<detail::FilePickerImpl>(_impl->context, parent, mode);
}

std::unique_ptr<ui::TreeWidget> Backend::createTree(ui::ContainerWidget* parent) {
    return make<detail::TreeImpl>(_impl->context, parent);
}

std::unique_ptr<ui::ImageWidget> Backend::createImage(ui::ContainerWidget* parent) {
    return make<detail::ImageImpl>(_impl->context, parent);
}

std::unique_ptr<ui::ColorInputWidget> Backend::createColorInput(ui::ContainerWidget* parent) {
    return make<detail::ColorInputImpl>(_impl->context, parent);
}

std::unique_ptr<ui::BannerWidget> Backend::createBanner(ui::ContainerWidget* parent) {
    return make<detail::BannerImpl>(_impl->context, parent);
}

std::unique_ptr<ui::BadgeWidget> Backend::createBadge(ui::ContainerWidget* parent) {
    return make<detail::BadgeImpl>(_impl->context, parent);
}

std::unique_ptr<ui::ProgressWidget> Backend::createProgress(ui::ContainerWidget* parent) {
    return make<detail::ProgressImpl>(_impl->context, parent);
}

std::unique_ptr<ui::StepsWidget> Backend::createSteps(ui::ContainerWidget* parent) {
    return make<detail::StepsImpl>(_impl->context, parent);
}

std::unique_ptr<ui::KeyValueWidget> Backend::createKeyValue(ui::ContainerWidget* parent) {
    return make<detail::KeyValueImpl>(_impl->context, parent);
}

std::unique_ptr<ui::EmptyStateWidget> Backend::createEmptyState(ui::ContainerWidget* parent) {
    return make<detail::EmptyStateImpl>(_impl->context, parent);
}

std::unique_ptr<ui::ChartWidget> Backend::createChart(ui::ContainerWidget* parent) {
    return make<detail::ChartImpl>(_impl->context, parent);
}

std::unique_ptr<ui::DrawerWidget> Backend::createDrawer(ui::ContainerWidget* parent, ui::Side side) {
    return make<detail::DrawerImpl>(_impl->context, parent, side);
}

std::unique_ptr<ui::SplitterWidget> Backend::createSplitter(ui::ContainerWidget* parent, ui::Axis axis) {
    return make<detail::SplitterImpl>(_impl->context, parent, axis);
}

std::unique_ptr<ui::CollapsibleWidget> Backend::createCollapsible(ui::ContainerWidget* parent) {
    return make<detail::CollapsibleImpl>(_impl->context, parent);
}

std::unique_ptr<ui::DropZoneWidget> Backend::createDropZone(ui::ContainerWidget* parent) {
    return make<detail::DropZoneImpl>(_impl->context, parent);
}

std::unique_ptr<ui::PageWidget> Backend::createPage(ui::ContainerWidget* parent, ui::PageGeometry const& geometry) {
    return make<detail::PageImpl>(_impl->context, parent, geometry);
}

std::unique_ptr<ui::PageRegionWidget> Backend::createPageRegion(ui::ContainerWidget* parent,
                                                                ui::RegionGeometry const& geometry) {
    return make<detail::PageRegionImpl>(_impl->context, parent, geometry);
}

void Backend::fit() { detail::fit(_impl->context); }

bool Backend::spotlightMisplaced() const { return _impl->context.spotlightMisplaced(); }

std::string Backend::widthClass() const { return ui::widthClassOf(_impl->context.screen->viewportArea().width); }

bool Backend::copyText(std::string_view text) {
    _impl->context.screen->surface().output().copyToClipboard(text);
    return true;
}

void Backend::setOnWidthClass(std::function<void(std::string const&)> onWidthClass) {
    _impl->onWidthClass = std::move(onWidthClass);
    _impl->reported = widthClass();
}

std::string Backend::heightClass() const {
    return ui::heightClassOf(2.0 * _impl->context.screen->viewportArea().height);
}

void Backend::setOnSurface(std::function<void()> onSurface) {
    _impl->onSurface = std::move(onSurface);
    _impl->reportedHeight = heightClass();
}

void Backend::refreshWidthClass() {
    if (std::string height = heightClass(); height != _impl->reportedHeight) {
        _impl->reportedHeight = std::move(height);
        // A copy, as below.
        if (auto const listener = _impl->onSurface) {
            listener();
        }
    }
    std::string current = widthClass();
    if (current == _impl->reported) {
        return;
    }
    _impl->reported = std::move(current);
    if (_impl->onWidthClass) {
        // A copy: the listener re-renders, which may replace it.
        auto const listener = _impl->onWidthClass;
        listener(_impl->reported);
    }
}

void Backend::focusNext() {
    _impl->context.userActs();
    detail::moveFocus(_impl->context, detail::Direction::Forward);
}

void Backend::focusPrev() {
    _impl->context.userActs();
    detail::moveFocus(_impl->context, detail::Direction::Backward);
}

// Also when the focus is on an open dialog's frame: a dialog that held nothing focusable when it opened (a Switch
// inside it showing no case, say) could focus nothing but its frame, and focusable content has arrived since.
void Backend::focusFirst() {
    auto const& context = _impl->context;
    auto const* const focused = context.screen->focusedComponent();
    auto* const dialog = detail::activeDialog(context);
    bool const onFrame = dialog != nullptr && focused == &dialog->host();
    // A widget that no longer takes the focus (a slot whose content fits, a strip of tabs that was hidden) gives it to
    // the first widget in it that does, else to the next one.
    auto const refused = [&context] {
        auto* const holder = context.ownerOf(context.screen->focusedComponent());
        return holder != nullptr && holder->actionable() && !holder->wantsFocus() ? holder : nullptr;
    };
    if (auto* const holder = refused()) {
        holder->takeFocus();
    }
    if (focused == nullptr || onFrame || refused() != nullptr) {
        focusNext();
    }
}

bool Backend::endDrag() { return detail::endDrag(_impl->context); }

bool Backend::animating() const noexcept { return _impl->context.activeBusy > 0; }

void Backend::advanceAnimation() noexcept { ++_impl->context.animationFrame; }

}  // namespace morph::tui
