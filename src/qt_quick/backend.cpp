// SPDX-License-Identifier: Apache-2.0

#include <QClipboard>
#include <QGuiApplication>
#include <QQmlEngine>
#include <QQuickItem>
#include <morph/qt_quick/backend.hpp>
#include <morph/qt_quick/components.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "qt_quick/context.hpp"
#include "qt_quick/contrast.hpp"
#include "qt_quick/kinds.hpp"
#include "qt_quick/relay.hpp"

namespace morph::qt_quick {

Backend::Backend(QQmlEngine& engine, QQuickItem& host, BackendOptions options)
    : _context{std::make_unique<detail::Context>(engine, host, options)} {
    detail::followContrast(engine);
}

std::string Backend::widthClass() const { return _context->widthClass(); }

void Backend::setOnWidthClass(std::function<void(std::string const&)> onWidthClass) {
    _context->setOnWidthClass(std::move(onWidthClass));
}

std::string Backend::heightClass() const { return _context->heightClass(); }

std::string Backend::pointer() const { return _context->pointer(); }

void Backend::setOnSurface(std::function<void()> onSurface) { _context->setOnSurface(std::move(onSurface)); }

void Backend::setBrowserFilePicker(std::function<void(std::function<void(std::vector<std::string>)> done)> picker) {
    _context->setBrowserFilePicker(std::move(picker));
}

void Backend::setBrowserFileReleaser(std::function<void(std::string const&)> releaser) {
    _context->setBrowserFileReleaser(std::move(releaser));
}

bool Backend::copyText(std::string_view text) {
    QClipboard* const clipboard = QGuiApplication::clipboard();
    if (clipboard == nullptr) {
        return false;
    }
    clipboard->setText(detail::toQString(text));
    return true;
}

std::string Backend::chordText(std::string_view chord) const { return detail::toUtf8(detail::chordText(chord)); }

std::optional<std::string> Backend::pasteText() {
    QClipboard const* const clipboard = QGuiApplication::clipboard();
    if (clipboard == nullptr) {
        return std::nullopt;
    }
    QString const text = clipboard->text();
    if (text.isEmpty()) {
        return std::nullopt;
    }
    return text.toStdString();
}

Backend::~Backend() = default;

QQuickItem* Backend::itemOf(ui::Widget const& widget) noexcept {
    detail::ItemBase const* const base = detail::baseOf(widget);
    return base != nullptr ? base->item() : nullptr;
}

std::unique_ptr<CustomWidget> Backend::createCustom(ui::ContainerWidget* parent, CustomRequest const& request) {
    Components* const components = _context->components();
    if (components == nullptr) {
        return nullptr;
    }
    auto loaded = components->load(_context->engine(), request.name, request.minVersion);
    if (!loaded) {
        return nullptr;
    }
    std::unique_ptr<QObject> object{(*loaded)->create()};
    auto* const item = qobject_cast<QQuickItem*>(object.get());
    if (item == nullptr) {
        components->report(
            ComponentFailure{.name = request.name, .reason = "component " + request.name + " does not make an item"});
        return nullptr;
    }
    for (std::string const& prop : request.props) {
        if (item->metaObject()->indexOfProperty(prop.c_str()) < 0) {
            components->report(ComponentFailure{
                .name = request.name, .reason = "component " + request.name + " does not declare prop " + prop});
            return nullptr;
        }
    }
    // From here the item belongs to its widget, and Qt's parents hold it until the widget deletes it.
    QQmlEngine::setObjectOwnership(object.release(), QQmlEngine::CppOwnership);
    detail::Context::Made made{.item = item, .relay = nullptr};
    if (request.sized && item->metaObject()->indexOfProperty("widthKind") < 0) {
        // A plain item declares no sizing, so a box that does holds it.
        made = _context->make(QStringLiteral("MorphCustom"),
                              {{QStringLiteral("component"), QVariant::fromValue<QQuickItem*>(item)}});
        item->setParent(made.item);
    } else {
        // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): the item is the relay's QObject parent and deletes it.
        made.relay = new detail::Relay{item};
        item->setParent(_context->owner());
    }
    if (item->metaObject()->indexOfProperty("host") >= 0) {
        item->setProperty("host", QVariant::fromValue<QObject*>(made.relay));
    }
    return std::make_unique<detail::CustomImpl>(*_context, made, *item, parent);
}

std::unique_ptr<ui::TextWidget> Backend::createText(ui::ContainerWidget* parent) {
    return std::make_unique<detail::TextImpl>(*_context, parent);
}

std::unique_ptr<ui::ButtonWidget> Backend::createButton(ui::ContainerWidget* parent) {
    return std::make_unique<detail::ButtonImpl>(*_context, parent);
}

std::unique_ptr<ui::TextInputWidget> Backend::createTextInput(ui::ContainerWidget* parent, ui::TextInputMode mode) {
    return std::make_unique<detail::TextInputImpl>(*_context, parent, mode);
}

std::unique_ptr<ui::CheckboxWidget> Backend::createCheckbox(ui::ContainerWidget* parent) {
    return std::make_unique<detail::CheckboxImpl>(*_context, parent);
}

std::unique_ptr<ui::SelectWidget> Backend::createSelect(ui::ContainerWidget* parent, ui::SelectStyle style) {
    return std::make_unique<detail::SelectImpl>(*_context, parent, style);
}

std::unique_ptr<ui::MenuWidget> Backend::createMenu(ui::ContainerWidget* parent, ui::MenuStyle style) {
    return std::make_unique<detail::MenuImpl>(*_context, parent, style);
}

std::unique_ptr<ui::StackWidget> Backend::createStack(ui::ContainerWidget* parent, ui::Axis axis) {
    // A horizontal stack the mount makes inside a table is one of its rows.
    if (auto* const table = dynamic_cast<detail::TableImpl*>(parent);
        table != nullptr && axis == ui::Axis::Horizontal) {
        return std::make_unique<detail::TableRowImpl>(*_context, parent, *table);
    }
    return std::make_unique<detail::StackImpl>(*_context, parent, axis);
}

std::unique_ptr<ui::GridWidget> Backend::createGrid(ui::ContainerWidget* parent) {
    return std::make_unique<detail::GridImpl>(*_context, parent);
}

std::unique_ptr<ui::SpacerWidget> Backend::createSpacer(ui::ContainerWidget* parent) {
    return std::make_unique<detail::SpacerImpl>(*_context, parent);
}

std::unique_ptr<ui::PanelWidget> Backend::createPanel(ui::ContainerWidget* parent) {
    return std::make_unique<detail::PanelImpl>(*_context, parent);
}

std::unique_ptr<ui::ScrollWidget> Backend::createScroll(ui::ContainerWidget* parent, ui::Axis axis) {
    return std::make_unique<detail::ScrollImpl>(*_context, parent, axis);
}

std::unique_ptr<ui::SlotWidget> Backend::createSlot(ui::ContainerWidget* parent) {
    return std::make_unique<detail::SlotImpl>(*_context, parent);
}

std::unique_ptr<ui::TabsWidget> Backend::createTabs(ui::ContainerWidget* parent) {
    return std::make_unique<detail::TabsImpl>(*_context, parent);
}

std::unique_ptr<ui::DialogWidget> Backend::createDialog(ui::ContainerWidget* parent) {
    return std::make_unique<detail::DialogImpl>(*_context, QStringLiteral("MorphDialog"), parent);
}

std::unique_ptr<ui::PopoverWidget> Backend::createPopover(ui::ContainerWidget* parent) {
    return std::make_unique<detail::PopoverImpl>(*_context, parent);
}

std::unique_ptr<ui::SpotlightWidget> Backend::createSpotlight(ui::ContainerWidget* parent) {
    return std::make_unique<detail::SpotlightImpl>(*_context, parent);
}

std::unique_ptr<ui::ToastWidget> Backend::createToast(ui::ContainerWidget* parent) {
    return std::make_unique<detail::ToastImpl>(*_context, parent);
}

std::unique_ptr<ui::BusyWidget> Backend::createBusy(ui::ContainerWidget* parent) {
    return std::make_unique<detail::BusyImpl>(*_context, parent);
}

std::unique_ptr<ui::TableWidget> Backend::createTable(ui::ContainerWidget* parent) {
    return std::make_unique<detail::TableImpl>(*_context, parent);
}

std::unique_ptr<ui::DateTimeInputWidget> Backend::createDateTimeInput(ui::ContainerWidget* parent, ui::DateMode mode,
                                                                      int offsetMinutes) {
    return std::make_unique<detail::DateTimeImpl>(*_context, parent, mode, offsetMinutes);
}

std::unique_ptr<ui::SliderWidget> Backend::createSlider(ui::ContainerWidget* parent) {
    return std::make_unique<detail::SliderImpl>(*_context, parent);
}

std::unique_ptr<ui::TreeWidget> Backend::createTree(ui::ContainerWidget* parent) {
    return std::make_unique<detail::TreeImpl>(*_context, parent);
}

std::unique_ptr<ui::ImageWidget> Backend::createImage(ui::ContainerWidget* parent) {
    return std::make_unique<detail::ImageImpl>(*_context, parent);
}

std::unique_ptr<ui::ColorInputWidget> Backend::createColorInput(ui::ContainerWidget* parent) {
    return std::make_unique<detail::ColorInputImpl>(*_context, parent);
}

std::unique_ptr<ui::FilePickerWidget> Backend::createFilePicker(ui::ContainerWidget* parent, ui::FilePickerMode mode) {
    return std::make_unique<detail::FilePickerImpl>(*_context, parent, mode);
}

std::unique_ptr<ui::BannerWidget> Backend::createBanner(ui::ContainerWidget* parent) {
    return std::make_unique<detail::BannerImpl>(*_context, parent);
}

std::unique_ptr<ui::BadgeWidget> Backend::createBadge(ui::ContainerWidget* parent) {
    return std::make_unique<detail::BadgeImpl>(*_context, parent);
}

std::unique_ptr<ui::ProgressWidget> Backend::createProgress(ui::ContainerWidget* parent) {
    return std::make_unique<detail::ProgressImpl>(*_context, parent);
}

std::unique_ptr<ui::StepsWidget> Backend::createSteps(ui::ContainerWidget* parent) {
    return std::make_unique<detail::StepsImpl>(*_context, parent);
}

std::unique_ptr<ui::KeyValueWidget> Backend::createKeyValue(ui::ContainerWidget* parent) {
    return std::make_unique<detail::KeyValueImpl>(*_context, parent);
}

std::unique_ptr<ui::EmptyStateWidget> Backend::createEmptyState(ui::ContainerWidget* parent) {
    return std::make_unique<detail::EmptyStateImpl>(*_context, parent);
}

std::unique_ptr<ui::ChartWidget> Backend::createChart(ui::ContainerWidget* parent) {
    return std::make_unique<detail::ChartImpl>(*_context, parent);
}

std::unique_ptr<ui::DrawerWidget> Backend::createDrawer(ui::ContainerWidget* parent, ui::Side side) {
    return std::make_unique<detail::DrawerImpl>(*_context, QStringLiteral("MorphDrawer"), parent,
                                                QVariantMap{{QStringLiteral("side"), side == ui::Side::End ? 1 : 0}});
}

std::unique_ptr<ui::SplitterWidget> Backend::createSplitter(ui::ContainerWidget* parent, ui::Axis axis) {
    return std::make_unique<detail::SplitterImpl>(*_context, parent, axis);
}

std::unique_ptr<ui::CollapsibleWidget> Backend::createCollapsible(ui::ContainerWidget* parent) {
    return std::make_unique<detail::CollapsibleImpl>(*_context, parent);
}

std::unique_ptr<ui::PageWidget> Backend::createPage(ui::ContainerWidget* parent, ui::PageGeometry const& geometry) {
    return std::make_unique<detail::PageImpl>(*_context, parent, geometry);
}

std::unique_ptr<ui::PageRegionWidget> Backend::createPageRegion(ui::ContainerWidget* parent,
                                                                ui::RegionGeometry const& geometry) {
    return std::make_unique<detail::PageRegionImpl>(*_context, parent, geometry);
}

std::unique_ptr<ui::DropZoneWidget> Backend::createDropZone(ui::ContainerWidget* parent) {
    return std::make_unique<detail::DropZoneImpl>(*_context, parent);
}

}  // namespace morph::qt_quick
