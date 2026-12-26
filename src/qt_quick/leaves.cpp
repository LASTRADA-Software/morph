// SPDX-License-Identifier: Apache-2.0

#include <QBuffer>
#include <QByteArray>
#include <QImageReader>
#include <QJSValue>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QSize>
#include <QUrl>
#include <QVariantList>
#include <QVariantMap>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <morph/ui/theme.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qt_quick/kinds.hpp"

namespace morph::qt_quick::detail {

namespace {

/// A relay handler that calls @p action.
std::function<void(QVariant const&)> actionHandler(ui::Action action) {
    return [action = std::move(action)](QVariant const&) {
        if (action) {
            action();
        }
    };
}

// MorphButton's `emphasis`: 0 normal, 1 primary, 2 danger, 3 ghost, 4 danger outlined.
int emphasisIndex(ui::ButtonEmphasis emphasis) {
    switch (emphasis) {
        case ui::ButtonEmphasis::Normal:
            return 0;
        case ui::ButtonEmphasis::Primary:
            return 1;
        case ui::ButtonEmphasis::Danger:
            return 2;
        case ui::ButtonEmphasis::Ghost:
            return 3;
        case ui::ButtonEmphasis::DangerOutline:
            return 4;
        default:
            // `default:` only for -Wswitch-default; every enumerator is listed, so -Wswitch-enum still names this
            // switch when one is added.
            return 0;
    }
}

// A list entry's content: a slot that never scrolls, since the entry grows with what it holds.
class EntryContent final : public ContainerItemWidget<ui::SlotWidget> {
public:
    using ContainerItemWidget<ui::SlotWidget>::ContainerItemWidget;
    void setScrollable(bool scrollable) override { static_cast<void>(scrollable); }
};

}  // namespace

// NOLINTBEGIN(misc-no-recursion): a menu is a tree of entries.
QVariantList menuEntries(std::vector<ui::MenuEntry> const& entries) {
    QVariantList list;
    list.reserve(static_cast<qsizetype>(entries.size()));
    for (ui::MenuEntry const& entry : entries) {
        // A null `checked` is an entry that is not checkable.
        QVariant checked = QVariant::fromValue(nullptr);
        if (entry.checked) {
            checked = *entry.checked;
        }
        list.append(QVariantMap{
            {QStringLiteral("label"), toQString(entry.label)},
            {QStringLiteral("icon"), toQString(entry.icon)},
            {QStringLiteral("keys"), chordText(entry.keys)},
            {QStringLiteral("checked"), checked},
            {QStringLiteral("enabled"), entry.enabled},
            {QStringLiteral("items"), menuEntries(entry.items)},
            {QStringLiteral("separator"), entry.separator},
            {QStringLiteral("description"), toQString(entry.description)},
            {QStringLiteral("heading"), entry.heading},
        });
    }
    return list;
}
// NOLINTEND(misc-no-recursion)

// ── Button ────────────────────────────────────────────────────────────────

ButtonImpl::ButtonImpl(Context& context, ui::ContainerWidget* parent)
    : ItemWidget{context, QStringLiteral("MorphButton"), parent} {}

ButtonImpl::~ButtonImpl() { _content.reset(); }

ui::ContainerWidget& ButtonImpl::content() {
    if (_content == nullptr) {
        write("hasContent", true);
        _content =
            std::make_unique<EntryContent>(context(), QStringLiteral("MorphSlot"), static_cast<ContainerCore&>(*this));
    }
    return *_content;
}

QQuickItem* ButtonImpl::contentFor(ItemBase& child) {
    static_cast<void>(child);
    return qobject_cast<QQuickItem*>(part("content"));
}

void ButtonImpl::setLabel(std::string_view label) { write("label", toQString(label)); }

void ButtonImpl::setIcon(std::string_view icon) {
    context().checkIcon(icon);
    write("icon", toQString(icon));
}

void ButtonImpl::setEmphasis(ui::ButtonEmphasis emphasis) { write("emphasis", emphasisIndex(emphasis)); }

// MorphButton's `style`: 0 push, 1 item.
void ButtonImpl::setStyle(ui::ButtonStyle style) { write("style", style == ui::ButtonStyle::Item ? 1 : 0); }

// MorphButton's `round` and `square`.
void ButtonImpl::setShape(ui::ControlShape shape) {
    write("round", shape == ui::ControlShape::Round);
    write("square", shape == ui::ControlShape::Square);
}

// MorphButton's `small`.
void ButtonImpl::setSize(ui::ButtonSize size) { write("small", size == ui::ButtonSize::Small); }

void ButtonImpl::setMono(bool mono) { write("mono", mono); }

// MorphButton's `captionWeight`.
void ButtonImpl::setWeight(int weight) { write("captionWeight", weight); }

void ButtonImpl::setSelected(bool selected) {
    write("selectable", true);
    write("selected", selected);
}

void ButtonImpl::setOnClick(ui::Action onClick) {
    relay().on(QStringLiteral("click"), actionHandler(std::move(onClick)));
}

std::string ButtonImpl::shownText() const { return toUtf8(read("label").toString()); }

// ── Menu ──────────────────────────────────────────────────────────────────

bool choosable(std::vector<ui::MenuEntry> const& entries, std::vector<std::size_t> const& path) {
    std::vector<ui::MenuEntry> const* level = &entries;
    for (std::size_t depth = 0; depth < path.size(); ++depth) {
        std::size_t const index = path.at(depth);
        if (index >= level->size() || !level->at(index).enabled || level->at(index).separator ||
            level->at(index).heading) {
            return false;
        }
        ui::MenuEntry const& entry = level->at(index);
        if (depth + 1 == path.size()) {
            return entry.items.empty();
        }
        level = &entry.items;
    }
    return false;
}

MenuImpl::MenuImpl(Context& context, ui::ContainerWidget* parent, ui::MenuStyle style)
    : ItemWidget{context, QStringLiteral("MorphMenu"), parent} {
    if (style == ui::MenuStyle::Button) {
        write("buttonStyle", true);
    }
}

void MenuImpl::setTrigger(ui::MenuTrigger const& trigger) {
    context().checkIcon(trigger.icon);
    write("triggerLabel", toQString(trigger.label));
    write("triggerDetail", toQString(trigger.detail));
    write("triggerIcon", toQString(trigger.icon));
    write("triggerAvatar", toQString(trigger.avatar));
    // MorphMenu's `triggerCaret`: 0 none, 1 down, 2 up and down.
    write("triggerCaret", trigger.caret == ui::MenuCaret::Down ? 1 : trigger.caret == ui::MenuCaret::UpDown ? 2 : 0);
    // MorphMenu's `triggerEmphasis` counts as MorphButton's `emphasis` up to 3, ghost; it has no outlined trigger, so
    // a danger-outlined one draws as normal.
    write("triggerEmphasis",
          trigger.emphasis == ui::ButtonEmphasis::DangerOutline ? 0 : emphasisIndex(trigger.emphasis));
}

std::string MenuImpl::shownText() const {
    return read("buttonStyle").toBool() ? toUtf8(read("triggerLabel").toString()) : std::string{};
}

void MenuImpl::setItems(std::vector<ui::MenuEntry> const& entries) {
    if (entries == _entries) {
        return;
    }
    _entries = entries;
    checkIcons(entries);
    write("entries", menuEntries(entries));
}

// NOLINTNEXTLINE(misc-no-recursion): a submenu's entries are checked as its parent's are.
void MenuImpl::checkIcons(std::vector<ui::MenuEntry> const& entries) const {
    for (ui::MenuEntry const& entry : entries) {
        context().checkIcon(entry.icon);
        checkIcons(entry.items);
    }
}

void MenuImpl::setOnActivate(std::function<void(std::vector<std::size_t>)> onActivate) {
    relay().on(QStringLiteral("activate"), [this, onActivate = std::move(onActivate)](QVariant const& payload) {
        QVariantList const indices = payload.toList();
        std::vector<std::size_t> path;
        path.reserve(static_cast<std::size_t>(indices.size()));
        for (QVariant const& index : indices) {
            int const value = index.toInt();
            if (value < 0) {
                return;
            }
            path.push_back(static_cast<std::size_t>(value));
        }
        if (reachable() && choosable(_entries, path) && onActivate) {
            onActivate(std::move(path));
        }
    });
}

void MenuImpl::choose(std::vector<std::size_t> const& path) const {
    QVariantList list;
    for (std::size_t const index : path) {
        list.append(static_cast<int>(index));
    }
    call("choose", QVariant{list});
}

// ── Spacer, Busy ──────────────────────────────────────────────────────────

SpacerImpl::SpacerImpl(Context& context, ui::ContainerWidget* parent)
    : ItemWidget{context, QStringLiteral("MorphSpacer"), parent} {}

BusyImpl::BusyImpl(Context& context, ui::ContainerWidget* parent)
    : ItemWidget{context, QStringLiteral("MorphBusy"), parent} {}

void BusyImpl::setActive(bool active) { write("active", active); }

void BusyImpl::setLabel(std::string_view label) { write("label", toQString(label)); }

ToastImpl::ToastImpl(Context& context, ui::ContainerWidget* parent)
    : ItemWidget{context, QStringLiteral("MorphToast"), parent} {}

// A QML function call, not property writes: write() skips a value equal to the item's current one, which would
// leave the dismiss timer untouched on a second show() with the same text and tone.
void ToastImpl::show(std::string_view text, ui::Tone tone) { call("show", toQString(text), static_cast<int>(tone)); }

// ── Banner ────────────────────────────────────────────────────────────────

BannerImpl::BannerImpl(Context& context, ui::ContainerWidget* parent)
    : ItemWidget{context, QStringLiteral("MorphBanner"), parent} {}

void BannerImpl::setTone(ui::Tone tone) { write("tone", static_cast<int>(tone)); }

void BannerImpl::setText(std::string_view text) {
    write("runs", QVariantList{});
    write("text", toQString(text));
}

void BannerImpl::setSpans(std::vector<ui::TextSpan> const& spans) {
    write("text", toQString(ui::spansText(spans)));
    write("runs", runsOf(spans));
}

void BannerImpl::setActionLabel(std::string_view label) { write("actionLabel", toQString(label)); }

void BannerImpl::setOnAction(ui::Action onAction) {
    relay().on(QStringLiteral("action"), actionHandler(std::move(onAction)));
}

void BannerImpl::setDismissible(bool dismissible) { write("dismissible", dismissible); }

void BannerImpl::setOnDismiss(ui::Action onDismiss) {
    relay().on(QStringLiteral("dismiss"), actionHandler(std::move(onDismiss)));
}

void BannerImpl::setActionStyle(ui::BannerActionStyle style, bool stretch) {
    write("actionStyle", static_cast<int>(style));
    write("actionStretch", stretch);
}

std::string BannerImpl::shownText() const { return toUtf8(read("text").toString()); }

// ── Badge, Progress, Steps, KeyValue ──────────────────────────────────────

BadgeImpl::BadgeImpl(Context& context, ui::ContainerWidget* parent)
    : ItemWidget{context, QStringLiteral("MorphBadge"), parent} {}

void BadgeImpl::setTone(ui::Tone tone) { write("tone", static_cast<int>(tone)); }

void BadgeImpl::setText(std::string_view text) { write("text", toQString(text)); }

void BadgeImpl::setIcon(std::string_view icon) {
    context().checkIcon(icon);
    write("icon", toQString(icon));
}

void BadgeImpl::setOnRemove(ui::Action onRemove, std::string_view label) {
    write("removable", true);
    write("removeLabel", toQString(label));
    relay().on(QStringLiteral("remove"), actionHandler(std::move(onRemove)));
}

void BadgeImpl::setStyle(ui::BadgeStyle style) {
    write("outline", style != ui::BadgeStyle::Filled);
    write("quiet", style == ui::BadgeStyle::Quiet);
}

// MorphBadge's `round`.
void BadgeImpl::setShape(ui::ControlShape shape) { write("round", shape == ui::ControlShape::Round); }

void BadgeImpl::setMono(bool mono) { write("mono", mono); }

std::string BadgeImpl::shownText() const { return toUtf8(read("text").toString()); }

ProgressImpl::ProgressImpl(Context& context, ui::ContainerWidget* parent)
    : ItemWidget{context, QStringLiteral("MorphProgress"), parent} {}

void ProgressImpl::setValue(std::optional<double> value) {
    // -1 stands for no value, so a value is held to the bar's range; one that is no number shows an empty bar.
    double shown = -1.0;
    if (value) {
        shown = std::isnan(*value) ? 0.0 : std::clamp(*value, 0.0, 1.0);
    }
    write("value", shown);
}

void ProgressImpl::setLabel(std::string_view label) { write("label", toQString(label)); }

ImageImpl::ImageImpl(Context& context, ui::ContainerWidget* parent)
    : ItemWidget{context, QStringLiteral("MorphImage"), parent} {
    relay().on(QStringLiteral("click"), [this](QVariant const&) {
        // A copy: the handler may destroy this widget, and with it the stored handler.
        if (auto const onClick = _onClick) {
            onClick();
        }
    });
    relay().on(QStringLiteral("press"), [this](QVariant const& point) { pressed(point); });
    relay().on(QStringLiteral("region"), [this](QVariant const& regionId) {
        // A copy: the handler may destroy this widget, and with it the stored handler.
        if (auto const onRegion = _onRegion) {
            onRegion(toUtf8(regionId.toString()));
        }
    });
}

void ImageImpl::setSource(ui::ImageSource const& source) {
    using State = ui::ImageSource::State;
    if (source.state == State::Loading) {
        write("failure", QString{});
        write("sourceUrl", QUrl{});
        write("phase", QStringLiteral("loading"));
        return;
    }
    if (source.state == State::Failed) {
        write("failure", toQString(source.reason));
        write("sourceUrl", QUrl{});
        write("phase", QStringLiteral("failed"));
        return;
    }
    auto const failure = [this](QString const& reason) {
        write("failure", reason);
        write("sourceUrl", QUrl{});
        write("phase", QStringLiteral("failed"));
    };
    if (!source.bytes || source.bytes->empty()) {
        failure(QStringLiteral("the picture has no bytes"));
        return;
    }
    QByteArray const bytes =
        QByteArray::fromRawData(source.bytes->data(), static_cast<qsizetype>(source.bytes->size()));
    // The decoder refuses what needs more memory than the limit: 64 megapixels at four bytes each is 256 MiB, so the
    // limit is lowered to that where it is higher or off. It is the toolkit's one global limit, which the picture the
    // Image item decodes is held to as well.
    constexpr int kLimitMiB = 256;
    if (int const limit = QImageReader::allocationLimit(); limit == 0 || limit > kLimitMiB) {
        QImageReader::setAllocationLimit(kLimitMiB);
    }
    // The size is read from the header, so a picture too large to decode is refused before any pixel is, and one
    // whose header cannot be read is refused too: nothing says how large it is.
    QBuffer buffer;
    buffer.setData(bytes);
    buffer.open(QIODevice::ReadOnly);
    QSize const size = QImageReader{&buffer}.size();
    if (!size.isValid()) {
        failure(QStringLiteral("the picture is not an image the toolkit can read"));
        return;
    }
    if (static_cast<std::uint64_t>(size.width()) * static_cast<std::uint64_t>(size.height()) > ui::kMaxImagePixels) {
        failure(
            QStringLiteral("the picture is %1 x %2 pixels, over 64 megapixels").arg(size.width()).arg(size.height()));
        return;
    }
    QString const type =
        source.mediaType.empty() ? QStringLiteral("application/octet-stream") : toQString(source.mediaType);
    write("failure", QString{});
    write("sourceUrl", QUrl{QStringLiteral("data:%1;base64,%2").arg(type, QString::fromLatin1(bytes.toBase64()))});
    write("phase", QStringLiteral("ready"));
}

void ImageImpl::setAlt(std::string_view alt) { write("alt", toQString(alt)); }

void ImageImpl::setFit(ui::ImageFit fit) { write("fit", static_cast<int>(fit)); }

void ImageImpl::setScale(double scale) { write("zoom", scale); }

void ImageImpl::setRegions(std::vector<ui::ImageRegion> const& regions) {
    _regions = regions;
    QVariantList list;
    list.reserve(static_cast<qsizetype>(regions.size()));
    for (ui::ImageRegion const& region : regions) {
        QVariantMap entry;
        entry.insert(QStringLiteral("id"), toQString(region.id));
        entry.insert(QStringLiteral("x"), region.x);
        entry.insert(QStringLiteral("y"), region.y);
        entry.insert(QStringLiteral("width"), region.width);
        entry.insert(QStringLiteral("height"), region.height);
        entry.insert(QStringLiteral("label"), toQString(region.label));
        list.append(entry);
    }
    write("regions", list);
}

void ImageImpl::setSelectedRegion(std::string_view regionId) { write("selectedRegion", toQString(regionId)); }

void ImageImpl::setOnRegion(std::function<void(std::string)> onRegion) {
    _onRegion = std::move(onRegion);
    write("regionsPressable", static_cast<bool>(_onRegion));
}

void ImageImpl::setOnClick(ui::Action onClick) {
    _onClick = std::move(onClick);
    write("clickable", static_cast<bool>(_onClick));
}

std::string ImageImpl::shownText() const { return toUtf8(read("alt").toString()); }

// The change handler may destroy the widget, so nothing is touched after a handler runs.
void ImageImpl::pressed(QVariant const& point) {
    QVariantList const place = point.toList();
    if (place.size() != 2) {
        return;
    }
    std::optional<std::size_t> const hit = ui::imageRegionAt(_regions, place.at(0).toDouble(), place.at(1).toDouble());
    if (hit) {
        if (auto const onRegion = _onRegion) {
            onRegion(_regions.at(*hit).id);
        }
    } else if (auto const onClick = _onClick) {
        onClick();
    }
}

StepsImpl::StepsImpl(Context& context, ui::ContainerWidget* parent)
    : ItemWidget{context, QStringLiteral("MorphSteps"), parent} {}

void StepsImpl::setSteps(std::vector<ui::Step> const& steps) {
    QVariantList list;
    for (ui::Step const& step : steps) {
        list.append(QVariantMap{{QStringLiteral("label"), toQString(step.label)},
                                {QStringLiteral("detail"), toQString(step.detail)},
                                {QStringLiteral("state"), static_cast<int>(step.state)}});
    }
    write("steps", list);
}

void StepsImpl::setCurrent(std::optional<std::size_t> index) {
    write("current", index ? static_cast<int>(*index) : -1);
}

void StepsImpl::setLabelled(bool labelled) { write("labelled", labelled); }

std::string StepsImpl::shownText() const { return toUtf8(read("currentLabel").toString()); }

ChartImpl::ChartImpl(Context& context, ui::ContainerWidget* parent)
    : ItemWidget{context, QStringLiteral("MorphChart"), parent} {}

// The chart as one map of numbers and strings, which the item paints in one pass: a tone or a clip as its
// enumerator's index, -1 for no tone, and a gap as `gap` rather than a missing value.
void ChartImpl::setData(ui::ChartData const& data) {
    auto const ticksOf = [](std::vector<ui::ChartTick> const& from) {
        QVariantList ticks;
        for (ui::ChartTick const& tick : from) {
            ticks.append(
                QVariantMap{{QStringLiteral("value"), tick.value}, {QStringLiteral("text"), toQString(tick.text)}});
        }
        return ticks;
    };
    auto const linesOf = [](std::vector<ui::ChartLine> const& from) {
        QVariantList lines;
        for (ui::ChartLine const& line : from) {
            lines.append(QVariantMap{{QStringLiteral("value"), line.value},
                                     {QStringLiteral("label"), toQString(line.label)},
                                     {QStringLiteral("tone"), static_cast<int>(line.tone)},
                                     {QStringLiteral("style"), static_cast<int>(line.style)}});
        }
        return lines;
    };
    QVariantList bands;
    for (ui::ChartBand const& band : data.bands) {
        bands.append(QVariantMap{{QStringLiteral("from"), band.from},
                                 {QStringLiteral("to"), band.to},
                                 {QStringLiteral("label"), toQString(band.label)},
                                 {QStringLiteral("tone"), static_cast<int>(band.tone)}});
    }
    QVariantList series;
    for (ui::ChartSeries const& one : data.series) {
        QVariantList points;
        for (ui::ChartPoint const& point : one.points) {
            QVariantMap item{{QStringLiteral("x"), point.x},
                             {QStringLiteral("y"), point.y.value_or(0.0)},
                             {QStringLiteral("gap"), !point.y.has_value()},
                             {QStringLiteral("clip"), static_cast<int>(point.clip)},
                             {QStringLiteral("xLabel"), toQString(point.xLabel)},
                             {QStringLiteral("tone"), point.tone ? static_cast<int>(*point.tone) : -1},
                             {QStringLiteral("note"), toQString(point.note)}};
            // Present only where they apply, so the item tells a bin, a stacked bar and a box by their keys.
            if (point.xTo) {
                item.insert(QStringLiteral("xTo"), *point.xTo);
            }
            if (point.base) {
                item.insert(QStringLiteral("base"), *point.base);
            }
            if (point.box) {
                item.insert(QStringLiteral("box"), QVariantMap{{QStringLiteral("low"), point.box->low},
                                                               {QStringLiteral("q1"), point.box->q1},
                                                               {QStringLiteral("q3"), point.box->q3},
                                                               {QStringLiteral("high"), point.box->high}});
            }
            points.append(item);
        }
        series.append(QVariantMap{{QStringLiteral("label"), toQString(one.label)},
                                  {QStringLiteral("joined"), one.joined},
                                  {QStringLiteral("style"), static_cast<int>(one.style)},
                                  {QStringLiteral("points"), points}});
    }
    write("summary", toQString(data.summary));
    write("chart", QVariantMap{{QStringLiteral("xMin"), data.xMin},
                               {QStringLiteral("xMax"), data.xMax},
                               {QStringLiteral("yMin"), data.yMin},
                               {QStringLiteral("yMax"), data.yMax},
                               {QStringLiteral("barSlot"), data.barSlot},
                               {QStringLiteral("stacked"), data.stacked},
                               {QStringLiteral("yLabel"), toQString(data.yLabel)},
                               {QStringLiteral("ticks"), ticksOf(data.yTicks)},
                               {QStringLiteral("xTicks"), ticksOf(data.xTicks)},
                               {QStringLiteral("lines"), linesOf(data.lines)},
                               {QStringLiteral("xLines"), linesOf(data.xLines)},
                               {QStringLiteral("bands"), bands},
                               {QStringLiteral("series"), series}});
}

std::string ChartImpl::shownText() const { return toUtf8(read("summary").toString()); }

KeyValueImpl::KeyValueImpl(Context& context, ui::ContainerWidget* parent)
    : ItemWidget{context, QStringLiteral("MorphKeyValue"), parent} {}

// `value` is the characters shown, which the pair's accessible name reads; `runs` the runs of a value with spans.
void KeyValueImpl::setItems(std::vector<ui::KeyValueItem> const& items) {
    QVariantList list;
    for (ui::KeyValueItem const& item : items) {
        bool const runs = !item.spans.empty();
        list.append(QVariantMap{{QStringLiteral("label"), toQString(item.label)},
                                {QStringLiteral("value"), toQString(runs ? ui::spansText(item.spans) : item.value)},
                                {QStringLiteral("runs"), runs ? runsOf(item.spans) : QVariantList{}},
                                {QStringLiteral("tone"), static_cast<int>(item.tone)}});
    }
    write("items", list);
}

void KeyValueImpl::setCaptionPlacement(ui::CaptionPlacement placement) {
    write("captionsAbove", placement == ui::CaptionPlacement::Above);
}

void KeyValueImpl::setCaptionWidth(int units) { write("captionUnits", units); }

// ── EmptyState ────────────────────────────────────────────────────────────

EmptyStateImpl::EmptyStateImpl(Context& context, ui::ContainerWidget* parent)
    : ItemWidget{context, QStringLiteral("MorphEmptyState"), parent} {}

void EmptyStateImpl::setTitle(std::string_view title) { write("title", toQString(title)); }

void EmptyStateImpl::setText(std::string_view text) { write("text", toQString(text)); }

void EmptyStateImpl::setIcon(std::string_view icon) {
    context().checkIcon(icon);
    write("icon", toQString(icon));
}

void EmptyStateImpl::setActionLabel(std::string_view label) { write("actionLabel", toQString(label)); }

void EmptyStateImpl::setOnAction(ui::Action onAction) {
    relay().on(QStringLiteral("action"), actionHandler(std::move(onAction)));
}

std::string EmptyStateImpl::shownText() const { return toUtf8(read("title").toString()); }

// ── Custom ────────────────────────────────────────────────────────────────

CustomImpl::CustomImpl(Context& context, Context::Made made, ui::ContainerWidget* parent)
    : ItemWidget{context, made, parent} {}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the signature of CustomWidget::setTextProp, overridden.
void CustomImpl::setTextProp(std::string_view name, std::string_view value) {
    std::string const property{name};
    write(property.c_str(), toQString(value));
}

void CustomImpl::setBoolProp(std::string_view name, bool value) {
    std::string const property{name};
    write(property.c_str(), value);
}

void CustomImpl::setNumberProp(std::string_view name, double value) {
    std::string const property{name};
    write(property.c_str(), value);
}

void CustomImpl::setOnEvent(std::function<void(std::string event, std::string payload)> onEvent) {
    relay().onAny([onEvent = std::move(onEvent)](QString const& event, QVariant const& payload) {
        if (!onEvent) {
            return;
        }
        // A JavaScript array or object arrives wrapped as a QJSValue.
        QVariant const value =
            payload.metaType() == QMetaType::fromType<QJSValue>() ? payload.value<QJSValue>().toVariant() : payload;
        std::string text;
        QJsonValue const json = QJsonValue::fromVariant(value);
        if (json.isObject()) {
            text = QJsonDocument{json.toObject()}.toJson(QJsonDocument::Compact).toStdString();
        } else if (json.isArray()) {
            text = QJsonDocument{json.toArray()}.toJson(QJsonDocument::Compact).toStdString();
        } else if (value.isValid() && !value.isNull()) {
            text = toUtf8(value.toString());
        }
        onEvent(toUtf8(event), std::move(text));
    });
}

}  // namespace morph::qt_quick::detail
