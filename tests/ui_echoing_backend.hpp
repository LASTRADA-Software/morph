// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <functional>
#include <memory>
#include <morph/ui/backend.hpp>
#include <morph/ui/testing/recording_backend.hpp>
#include <morph/ui/view.hpp>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace morph::testing {

/// A Select that, like a toolkit combo box being repopulated, reports the option it now marks when its options are
/// replaced. The contract allows this: only `setSelected` promises never to call `onSelect`.
class EchoingSelect final : public ::morph::ui::SelectWidget {
public:
    explicit EchoingSelect(std::unique_ptr<::morph::ui::SelectWidget> inner) : _inner{std::move(inner)} {}
    void setVisible(bool visible) override { _inner->setVisible(visible); }
    void setEnabled(bool enabled) override { _inner->setEnabled(enabled); }
    void setLayout(::morph::ui::LayoutHints const& hints) override { _inner->setLayout(hints); }
    void setDragKey(std::optional<::morph::ui::Key> const& key) override { _inner->setDragKey(key); }
    void setDropTarget(std::function<bool(::morph::ui::Key const&)> accepts,
                       std::function<void(::morph::ui::Key, ::morph::ui::DropPosition)> onDrop,
                       ::morph::ui::DropPositions const& positions) override {
        _inner->setDropTarget(std::move(accepts), std::move(onDrop), positions);
    }
    void setAccessibleName(std::string_view name) override { _inner->setAccessibleName(name); }
    void setAccessibleRole(std::string_view role) override { _inner->setAccessibleRole(role); }
    void setTestId(std::string_view testId) override { _inner->setTestId(testId); }
    void setTooltip(std::string_view text) override { _inner->setTooltip(text); }
    void setSurface(std::string_view surface) override { _inner->setSurface(surface); }
    void setKeys(std::vector<std::string> const& chords, std::function<void(std::string)> onChord) override {
        _inner->setKeys(chords, std::move(onChord));
    }
    void focus() override { _inner->focus(); }
    void setReadOnly(bool readonly) override { _inner->setReadOnly(readonly); }
    void setRequired(bool required) override { _inner->setRequired(required); }
    void setErrors(std::vector<std::string> const& errors) override { _inner->setErrors(errors); }
    void setStale(bool stale) override { _inner->setStale(stale); }
    void setDescription(std::string_view description) override { _inner->setDescription(description); }
    void setCaptionHint(std::string_view hint) override { _inner->setCaptionHint(hint); }
    void setTone(::morph::ui::Tone tone) override { _inner->setTone(tone); }
    void setOptions(std::vector<::morph::ui::SelectOption> const& options) override {
        _inner->setOptions(options);
        if (auto const echo = _onSelect; echo && !options.empty()) {
            echo(options.front().key);
        }
    }
    void setSelected(std::optional<::morph::ui::Key> const& key) override { _inner->setSelected(key); }
    void setOnSelect(std::function<void(::morph::ui::Key)> onSelect) override {
        _onSelect = onSelect;
        _inner->setOnSelect(std::move(onSelect));
    }
    void setCaption(std::string_view label, bool shown) override { _inner->setCaption(label, shown); }

private:
    std::unique_ptr<::morph::ui::SelectWidget> _inner;
    std::function<void(::morph::ui::Key)> _onSelect;
};

/// A `RecordingBackend` whose Selects echo (see `EchoingSelect`), and whose factories first run `onCreate`, as a
/// backend that reads state while it builds a widget would.
class EchoingBackend final : public ::morph::ui::IViewBackend {
public:
    [[nodiscard]] ::morph::ui::testing::RecordingBackend& recording() noexcept { return _recording; }
    void setOnCreate(std::function<void()> onCreate) { _onCreate = std::move(onCreate); }

    std::unique_ptr<::morph::ui::TextWidget> createText(::morph::ui::ContainerWidget* parent) override {
        created();
        return _recording.createText(parent);
    }
    std::unique_ptr<::morph::ui::ButtonWidget> createButton(::morph::ui::ContainerWidget* parent) override {
        created();
        return _recording.createButton(parent);
    }
    std::unique_ptr<::morph::ui::TextInputWidget> createTextInput(::morph::ui::ContainerWidget* parent,
                                                                  ::morph::ui::TextInputMode mode) override {
        created();
        return _recording.createTextInput(parent, mode);
    }
    std::unique_ptr<::morph::ui::CheckboxWidget> createCheckbox(::morph::ui::ContainerWidget* parent) override {
        created();
        return _recording.createCheckbox(parent);
    }
    std::unique_ptr<::morph::ui::SelectWidget> createSelect(::morph::ui::ContainerWidget* parent,
                                                            ::morph::ui::SelectStyle style) override {
        created();
        return std::make_unique<EchoingSelect>(_recording.createSelect(parent, style));
    }
    std::unique_ptr<::morph::ui::MenuWidget> createMenu(::morph::ui::ContainerWidget* parent,
                                                        ::morph::ui::MenuStyle style) override {
        created();
        return _recording.createMenu(parent, style);
    }
    std::unique_ptr<::morph::ui::StackWidget> createStack(::morph::ui::ContainerWidget* parent,
                                                          ::morph::ui::Axis axis) override {
        created();
        return _recording.createStack(parent, axis);
    }
    std::unique_ptr<::morph::ui::GridWidget> createGrid(::morph::ui::ContainerWidget* parent) override {
        created();
        return _recording.createGrid(parent);
    }
    std::unique_ptr<::morph::ui::SpacerWidget> createSpacer(::morph::ui::ContainerWidget* parent) override {
        created();
        return _recording.createSpacer(parent);
    }
    std::unique_ptr<::morph::ui::PanelWidget> createPanel(::morph::ui::ContainerWidget* parent) override {
        created();
        return _recording.createPanel(parent);
    }
    std::unique_ptr<::morph::ui::ScrollWidget> createScroll(::morph::ui::ContainerWidget* parent,
                                                            ::morph::ui::Axis axis) override {
        created();
        return _recording.createScroll(parent, axis);
    }
    std::unique_ptr<::morph::ui::SlotWidget> createSlot(::morph::ui::ContainerWidget* parent) override {
        created();
        return _recording.createSlot(parent);
    }
    std::unique_ptr<::morph::ui::TabsWidget> createTabs(::morph::ui::ContainerWidget* parent) override {
        created();
        return _recording.createTabs(parent);
    }
    std::unique_ptr<::morph::ui::DialogWidget> createDialog(::morph::ui::ContainerWidget* parent) override {
        created();
        return _recording.createDialog(parent);
    }
    std::unique_ptr<::morph::ui::ToastWidget> createToast(::morph::ui::ContainerWidget* parent) override {
        created();
        return _recording.createToast(parent);
    }
    std::unique_ptr<::morph::ui::PopoverWidget> createPopover(::morph::ui::ContainerWidget* parent) override {
        created();
        return _recording.createPopover(parent);
    }
    std::unique_ptr<::morph::ui::SpotlightWidget> createSpotlight(::morph::ui::ContainerWidget* parent) override {
        created();
        return _recording.createSpotlight(parent);
    }
    std::unique_ptr<::morph::ui::BusyWidget> createBusy(::morph::ui::ContainerWidget* parent) override {
        created();
        return _recording.createBusy(parent);
    }
    std::unique_ptr<::morph::ui::TableWidget> createTable(::morph::ui::ContainerWidget* parent) override {
        created();
        return _recording.createTable(parent);
    }
    std::unique_ptr<::morph::ui::DateTimeInputWidget> createDateTimeInput(::morph::ui::ContainerWidget* parent,
                                                                          ::morph::ui::DateMode mode,
                                                                          int offsetMinutes) override {
        created();
        return _recording.createDateTimeInput(parent, mode, offsetMinutes);
    }
    std::unique_ptr<::morph::ui::SliderWidget> createSlider(::morph::ui::ContainerWidget* parent) override {
        created();
        return _recording.createSlider(parent);
    }
    std::unique_ptr<::morph::ui::FilePickerWidget> createFilePicker(::morph::ui::ContainerWidget* parent,
                                                                    ::morph::ui::FilePickerMode mode) override {
        created();
        return _recording.createFilePicker(parent, mode);
    }
    std::unique_ptr<::morph::ui::ImageWidget> createImage(::morph::ui::ContainerWidget* parent) override {
        created();
        return _recording.createImage(parent);
    }
    std::unique_ptr<::morph::ui::TreeWidget> createTree(::morph::ui::ContainerWidget* parent) override {
        created();
        return _recording.createTree(parent);
    }
    std::unique_ptr<::morph::ui::ColorInputWidget> createColorInput(::morph::ui::ContainerWidget* parent) override {
        created();
        return _recording.createColorInput(parent);
    }
    std::unique_ptr<::morph::ui::BannerWidget> createBanner(::morph::ui::ContainerWidget* parent) override {
        created();
        return _recording.createBanner(parent);
    }
    std::unique_ptr<::morph::ui::BadgeWidget> createBadge(::morph::ui::ContainerWidget* parent) override {
        created();
        return _recording.createBadge(parent);
    }
    std::unique_ptr<::morph::ui::ProgressWidget> createProgress(::morph::ui::ContainerWidget* parent) override {
        created();
        return _recording.createProgress(parent);
    }
    std::unique_ptr<::morph::ui::StepsWidget> createSteps(::morph::ui::ContainerWidget* parent) override {
        created();
        return _recording.createSteps(parent);
    }
    std::unique_ptr<::morph::ui::KeyValueWidget> createKeyValue(::morph::ui::ContainerWidget* parent) override {
        created();
        return _recording.createKeyValue(parent);
    }
    std::unique_ptr<::morph::ui::EmptyStateWidget> createEmptyState(::morph::ui::ContainerWidget* parent) override {
        created();
        return _recording.createEmptyState(parent);
    }
    std::unique_ptr<::morph::ui::ChartWidget> createChart(::morph::ui::ContainerWidget* parent) override {
        created();
        return _recording.createChart(parent);
    }
    std::unique_ptr<::morph::ui::CollapsibleWidget> createCollapsible(::morph::ui::ContainerWidget* parent) override {
        created();
        return _recording.createCollapsible(parent);
    }
    std::unique_ptr<::morph::ui::DropZoneWidget> createDropZone(::morph::ui::ContainerWidget* parent) override {
        created();
        return _recording.createDropZone(parent);
    }
    std::unique_ptr<::morph::ui::PageWidget> createPage(::morph::ui::ContainerWidget* parent,
                                                        ::morph::ui::PageGeometry const& geometry) override {
        created();
        return _recording.createPage(parent, geometry);
    }
    std::unique_ptr<::morph::ui::PageRegionWidget> createPageRegion(
        ::morph::ui::ContainerWidget* parent, ::morph::ui::RegionGeometry const& geometry) override {
        created();
        return _recording.createPageRegion(parent, geometry);
    }
    std::unique_ptr<::morph::ui::DrawerWidget> createDrawer(::morph::ui::ContainerWidget* parent,
                                                            ::morph::ui::Side side) override {
        created();
        return _recording.createDrawer(parent, side);
    }
    std::unique_ptr<::morph::ui::SplitterWidget> createSplitter(::morph::ui::ContainerWidget* parent,
                                                                ::morph::ui::Axis axis) override {
        created();
        return _recording.createSplitter(parent, axis);
    }
    [[nodiscard]] std::string widthClass() const override { return _recording.widthClass(); }
    void setOnWidthClass(std::function<void(std::string const&)> onWidthClass) override {
        _recording.setOnWidthClass(std::move(onWidthClass));
    }
    [[nodiscard]] std::string heightClass() const override { return _recording.heightClass(); }
    [[nodiscard]] std::string pointer() const override { return _recording.pointer(); }
    void setOnSurface(std::function<void()> onSurface) override { _recording.setOnSurface(std::move(onSurface)); }

private:
    void created() const {
        if (_onCreate) {
            _onCreate();
        }
    }

    ::morph::ui::testing::RecordingBackend _recording;
    std::function<void()> _onCreate;
};

}  // namespace morph::testing
