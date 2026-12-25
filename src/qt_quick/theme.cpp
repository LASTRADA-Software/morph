// SPDX-License-Identifier: Apache-2.0

#include <QByteArray>
#include <QColor>
#include <QEvent>
#include <QFont>
#include <QFontDatabase>
#include <QFontInfo>
#include <QGuiApplication>
#include <QList>
#include <QMetaObject>
#include <QObject>
#include <QPalette>
#include <QQmlEngine>
#include <QString>
#include <QStringList>
#include <QStyleHints>
#include <QVariant>
#include <QVariantMap>
#include <QtVersionChecks>
#include <algorithm>
#include <array>
#include <functional>
#include <map>
#include <morph/qt_quick/theme.hpp>
#include <morph/ui/theme.hpp>
#include <morph/ui/view.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qt_quick/context.hpp"
#include "qt_quick/contrast.hpp"
#include "qt_quick/module_types.hpp"

#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
#include <QAccessibilityHints>
#endif

namespace morph::qt_quick {

namespace {

/// What a colour token of the set reaches: the `Theme` property it sets, whether a surface's scheme has the same
/// role, and for a token with no default the flag that tells whether the theme sets it.
struct ColorRole {
    std::string_view token;         ///< The token's path.
    char const* property;           ///< The `Theme` property, and the scheme role when `scheme`.
    bool scheme = true;             ///< Whether a surface's scheme has the role.
    char const* setFlag = nullptr;  ///< The flag telling whether the theme sets a token with no default.
};

/// Every colour token but `color.background`, which `applyTheme` sets on its own.
constexpr auto kColorRoles = std::to_array<ColorRole>({
    {.token = "color.text", .property = "text"},
    {.token = "color.muted", .property = "muted"},
    {.token = "color.err", .property = "error"},
    {.token = "color.ok", .property = "success"},
    {.token = "color.info", .property = "info"},
    {.token = "color.warn", .property = "warn"},
    {.token = "color.neutral", .property = "neutral"},
    {.token = "color.neutral.bg", .property = "neutralBg"},
    {.token = "color.neutral.border", .property = "neutralBorder"},
    {.token = "color.neutral.dot", .property = "neutralDot"},
    {.token = "color.hover", .property = "hover"},
    {.token = "color.track", .property = "track"},
    {.token = "color.controlSurface", .property = "controlSurface"},
    {.token = "color.controlBorder", .property = "controlBorder"},
    {.token = "color.divider", .property = "divider"},
    {.token = "color.surface", .property = "surface"},
    {.token = "color.border", .property = "border"},
    {.token = "color.selection", .property = "selection"},
    {.token = "color.accent", .property = "accent"},
    {.token = "color.focus", .property = "focus"},
    {.token = "color.ok.bg", .property = "successBg"},
    {.token = "color.ok.border", .property = "successBorder"},
    {.token = "color.ok.dot", .property = "successDot"},
    {.token = "color.warn.bg", .property = "warnBg"},
    {.token = "color.warn.border", .property = "warnBorder"},
    {.token = "color.warn.dot", .property = "warnDot"},
    {.token = "color.err.bg", .property = "errorBg"},
    {.token = "color.err.border", .property = "errorBorder"},
    {.token = "color.err.dot", .property = "errorDot"},
    {.token = "color.info.bg", .property = "infoBg"},
    {.token = "color.info.border", .property = "infoBorder"},
    {.token = "color.info.dot", .property = "infoDot"},
    {.token = "color.table.header", .property = "tableHeader"},
    {.token = "color.table.headerRule", .property = "tableHeaderRule"},
    {.token = "color.table.busy", .property = "tableBusy", .scheme = false},
    {.token = "color.table.locked", .property = "tableLocked", .scheme = false},
    {.token = "color.table.summary", .property = "tableSummary", .scheme = false},
    {.token = "color.chart.1", .property = "chart1"},
    {.token = "color.chart.2", .property = "chart2"},
    {.token = "color.chart.3", .property = "chart3"},
    {.token = "color.chart.4", .property = "chart4"},
    {.token = "color.selectionText", .property = "selectionText", .setFlag = "hasSelectionText"},
    {.token = "color.scrim", .property = "scrim", .scheme = false},
    {.token = "color.dialogRule", .property = "dialogRule", .scheme = false, .setFlag = "hasDialogRule"},
    {.token = "color.placeholder", .property = "placeholder", .setFlag = "hasPlaceholder"},
    {.token = "color.disabled.text", .property = "disabledText", .scheme = false},
    {.token = "color.disabled.bg", .property = "disabledFill", .scheme = false},
    {.token = "color.disabled.border", .property = "disabledBorder", .scheme = false},
});

/// How many colour tokens the theme defines.
/// @return The count.
[[nodiscard]] consteval std::size_t colorTokenCount() {
    std::size_t count = 0;
    for (ui::ThemeTokenSpec const& token : ui::kThemeTokens) {
        count += token.kind == ui::ThemeTokenKind::Color ? 1 : 0;
    }
    return count;
}

// Every colour token reaches a `Theme` property: all but `color.background`, which `applyTheme` sets on its own.
static_assert(kColorRoles.size() + 1 == colorTokenCount(),
              "a colour token is missing from kColorRoles, or one is listed that the theme does not define");

/// The `Theme` property each opacity token sets.
constexpr std::array<std::pair<std::string_view, char const*>, 2> kOpacityProperties = {{
    {"opacity.stale", "staleOpacity"},
    {"opacity.muted", "mutedOpacity"},
}};

/// The `Theme` property each dimension token of the set sets, besides the spacing scale.
constexpr std::array<std::pair<std::string_view, char const*>, 22> kDimensionProperties = {{
    {"radius.control", "radiusControl"},
    {"radius.card", "radiusCard"},
    {"radius.badge", "radiusBadge"},
    {"control.height", "controlHeight"},
    {"control.touchHeight", "touchHeight"},
    {"control.touchTextSize", "touchTextSize"},
    {"button.smallHeight", "smallHeight"},
    {"button.smallTouchHeight", "smallTouchHeight"},
    {"font.size.body", "bodySize"},
    {"font.size.heading", "headingSize"},
    {"font.size.small", "smallSize"},
    {"font.size.caption", "captionSize"},
    {"font.size.mono", "monoSize"},
    {"font.size.display", "displaySize"},
    {"font.size.headline", "headlineSize"},
    {"table.cellPaddingX", "tableCellPaddingX"},
    {"table.cellPaddingY", "tableCellPaddingY"},
    {"input.paddingX", "inputPaddingX"},
    {"head.paddingY", "headPaddingY"},
    {"actions.gap", "actionsGap"},
    {"tabs.paddingX", "tabPaddingX"},
    {"tabs.gap", "tabGap"},
}};

// Whether a surface's outlines are stroked in dashes: `border.style`.
bool dashed(ui::ThemeValues const& values) {
    auto const found = values.strokes.find("border.style");
    return found != values.strokes.end() && found->second == "dashed";
}

// Whether the keyword at @p path names @p name.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the keyword's path, then a name; swapped, no keyword is found.
bool keywordIs(ui::ThemeValues const& values, std::string_view path, std::string_view name) {
    auto const found = values.keywords.find(path);
    return found != values.keywords.end() && found->second == name;
}

// Values by the name of the `Theme` property each is for.
using Properties = std::map<std::string, QVariant, std::less<>>;

// What high contrast replaces: the colours, whether each colour with no default is set, and the stale and muted
// opacities.
Properties lookOf(ui::ThemeValues const& values) {
    Properties look;
    for (ColorRole const& role : kColorRoles) {
        if (auto const found = values.colors.find(role.token); found != values.colors.end()) {
            ui::Rgba const& color = found->second;
            look.insert_or_assign(role.property, QColor{color.r, color.g, color.b, color.a});
        }
        if (role.setFlag != nullptr) {
            look.insert_or_assign(role.setFlag, values.colors.contains(role.token));
        }
    }
    if (auto const background = values.colors.find("color.background"); background != values.colors.end()) {
        ui::Rgba const& color = background->second;
        look.insert_or_assign("background", QColor{color.r, color.g, color.b, color.a});
    }

    for (auto const& [path, property] : kOpacityProperties) {
        if (auto const found = values.numbers.find(path); found != values.numbers.end()) {
            look.insert_or_assign(property, found->second);
        }
    }
    return look;
}

// @p properties onto @p theme; each that would not take its value is added to @p unset.
void writeProperties(QObject& theme, Properties const& properties, std::vector<std::string>& unset) {
    for (auto const& [name, value] : properties) {
        if (!theme.setProperty(name.c_str(), value)) {
            unset.push_back(name);
        }
    }
}

// The keywords, the weights and the dimensions; each property that would not take its value is added to @p unset.
// NOLINTNEXTLINE(readability-function-cognitive-complexity): applies each token group to its property and collects the ones the property refused; the groups share the `unset` list
void setPlainTokens(QObject& theme, ui::ThemeValues const& values, std::vector<std::string>& unset) {
    if (!theme.setProperty("borderDashed", dashed(values))) {
        unset.emplace_back("borderDashed");
    }
    if (!theme.setProperty("iconOnlySquare", keywordIs(values, "shape.iconOnly", "square"))) {
        unset.emplace_back("iconOnlySquare");
    }
    if (!theme.setProperty("collapsibleMarker", !keywordIs(values, "collapsible.marker", "none"))) {
        unset.emplace_back("collapsibleMarker");
    }
    if (!theme.setProperty("listSelectionFill", keywordIs(values, "list.selection", "fill"))) {
        unset.emplace_back("listSelectionFill");
    }
    if (!theme.setProperty("overlineCaps", keywordIs(values, "font.overline.case", "uppercase"))) {
        unset.emplace_back("overlineCaps");
    }
    if (!theme.setProperty("fieldCaptionCaps", keywordIs(values, "field.caption.case", "uppercase"))) {
        unset.emplace_back("fieldCaptionCaps");
    }
    if (auto const weight = values.numbers.find("font.weight.strong");
        weight != values.numbers.end() && !theme.setProperty("strongWeight", static_cast<int>(weight->second))) {
        unset.emplace_back("strongWeight");
    }
    if (auto const weight = values.numbers.find("font.weight.button");
        weight != values.numbers.end() && !theme.setProperty("buttonWeight", static_cast<int>(weight->second))) {
        unset.emplace_back("buttonWeight");
    }
    for (auto const& [path, property] : kDimensionProperties) {
        auto const found = values.dimensions.find(path);
        if (found != values.dimensions.end() && !theme.setProperty(property, found->second)) {
            unset.emplace_back(property);
        }
    }
}

// The families of a family token (`font.family`, `font.mono`) onto @p property; one Qt resolves to none of them falls
// back to Qt's own substitute and is reported, so a theme naming a font the machine lacks says so rather than drawing
// in another.
void setFamilies(QObject& theme, ui::ThemeValues const& values, std::string_view path, char const* property,
                 std::vector<std::string>& unset) {
    auto const found = values.families.find(path);
    if (found == values.families.end()) {
        return;
    }
    QStringList names;
    std::string listed;
    for (std::string const& name : found->second) {
        names.append(QString::fromStdString(name));
        listed += (listed.empty() ? "" : ", ") + name;
    }
    if (!theme.setProperty(property, QVariant::fromValue(names))) {
        unset.emplace_back(property);
        return;
    }
    if (names.isEmpty()) {
        return;
    }
    QFont font;
    font.setFamilies(names);
    if (!names.contains(QFontInfo{font}.family(), Qt::CaseInsensitive)) {
        unset.push_back(std::string{path} + ": none of " + listed + " is installed");
    }
}

// A shadow token onto the five `Theme` properties that begin with @p prefix.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the token's path, then the property prefix; swapped, no token is found.
void setShadow(QObject& theme, ui::ThemeValues const& values, std::string_view path, std::string_view prefix,
               std::vector<std::string>& unset) {
    auto const found = values.shadows.find(path);
    if (found == values.shadows.end()) {
        return;
    }
    ui::ThemeShadow const& shadow = found->second;
    std::array<std::pair<char const*, QVariant>, 5> const parts{{
        {"ShadowColor", QColor{shadow.color.r, shadow.color.g, shadow.color.b, shadow.color.a}},
        {"ShadowOffsetX", shadow.offsetX},
        {"ShadowOffsetY", shadow.offsetY},
        {"ShadowBlur", shadow.blur},
        {"ShadowSpread", shadow.spread},
    }};
    for (auto const& [suffix, value] : parts) {
        std::string const property = std::string{prefix} + suffix;
        if (!theme.setProperty(property.c_str(), value)) {
            unset.push_back(property);
        }
    }
}

// The card's, the dialog's and the popup's shadows and the spacing steps, which only a complete set of steps replaces.
void setShadowAndSpace(QObject& theme, ui::ThemeValues const& values, std::vector<std::string>& unset) {
    setShadow(theme, values, "elevation.card", "card", unset);
    setShadow(theme, values, "elevation.popup", "popup", unset);
    setShadow(theme, values, "elevation.dialog", "dialog", unset);
    if (!theme.setProperty("hasDialogShadow", values.shadows.contains("elevation.dialog"))) {
        unset.emplace_back("hasDialogShadow");
    }
    QList<qreal> space;
    for (int step = 0; step <= ui::kMaxSpacingStep; ++step) {
        auto const found = values.dimensions.find("space." + std::to_string(step));
        if (found == values.dimensions.end()) {
            break;
        }
        space.push_back(found->second);
    }
    if (space.size() == ui::kMaxSpacingStep + 1 && !theme.setProperty("space", QVariant::fromValue(space))) {
        unset.emplace_back("space");
    }
}

// Each surface's colours, and how it strokes an outline, onto the scheme the theme keeps for it. A surface not in
// @p surfaces is drawn as when no theme styles it.
// NOLINTNEXTLINE(readability-function-cognitive-complexity): each surface's scheme, then what the engine still lacks
void setSurfaces(QObject& theme, std::map<std::string, ui::ThemeValues, std::less<>> const& surfaces,
                 std::vector<std::string>& unset) {
    // What the theme before this one styled goes back first: this one may name fewer surfaces, or fewer roles of one.
    for (QString const& name : theme.property("styledSurfaces").toStringList()) {
        QMetaObject::invokeMethod(&theme, "restoreSurface", Qt::DirectConnection, QVariant{name});
    }
    QStringList styled;
    for (auto const& [name, surface] : surfaces) {
        styled.append(QString::fromStdString(name));
    }
    if (!theme.setProperty("styledSurfaces", styled)) {
        unset.emplace_back("styledSurfaces");
    }
    for (auto const& [name, surface] : surfaces) {
        QVariant made;
        QMetaObject::invokeMethod(&theme, "schemeObject", Qt::DirectConnection, qReturnArg(made),
                                  QVariant{QString::fromStdString(name)});
        auto* const scheme = made.value<QObject*>();
        if (scheme == nullptr) {
            unset.push_back(name);
            continue;
        }
        for (ColorRole const& role : kColorRoles) {
            if (!role.scheme) {
                continue;
            }
            if (auto const found = surface.colors.find(role.token); found != surface.colors.end()) {
                ui::Rgba const& color = found->second;
                if (!scheme->setProperty(role.property, QColor{color.r, color.g, color.b, color.a})) {
                    unset.push_back(name + "." + role.property);
                }
            }
            if (role.setFlag != nullptr && !scheme->setProperty(role.setFlag, surface.colors.contains(role.token))) {
                unset.push_back(name + "." + role.setFlag);
            }
        }
        if (!scheme->setProperty("borderDashed", dashed(surface))) {
            unset.push_back(name + ".borderDashed");
        }
        if (!scheme->setProperty("listSelectionFill", keywordIs(surface, "list.selection", "fill"))) {
            unset.push_back(name + ".listSelectionFill");
        }
    }
}

// The families a family token names, else the platform's.
QStringList familiesOf(ui::ThemeValues const& values, std::string_view path, QString const& platform) {
    QStringList names;
    if (auto const found = values.families.find(path); found != values.families.end()) {
        for (std::string const& name : found->second) {
            names.append(QString::fromStdString(name));
        }
    }
    if (names.isEmpty()) {
        names.append(platform);
    }
    return names;
}

// A weight table: each weight a font may be asked for (the hundreds and the theme's two weight tokens) onto the
// nearest weight of @p available.
QVariantMap weightTable(std::vector<int> const& available, ui::ThemeValues const& values) {
    std::vector<int> wanted{100, 200, 300, 400, 500, 600, 700, 800, 900};
    for (std::string_view const path : {"font.weight.strong", "font.weight.button"}) {
        if (auto const found = values.numbers.find(path); found != values.numbers.end()) {
            wanted.push_back(static_cast<int>(found->second));
        }
    }
    QVariantMap table;
    for (int const weight : wanted) {
        table.insert(QString::number(weight), detail::uprightWeight(available, weight));
    }
    return table;
}

// `textWeights` and `monoWeights`: for each weight a font is asked for, the weight of the nearest upright face of the
// text families and of the mono families. Qt matches a weight a family lacks across its styles as well, and can take
// an italic face for it, so a font's weight is first moved to an upright one.
void setWeights(QObject& theme, ui::ThemeValues const& values, std::vector<std::string>& unset) {
    QStringList const text =
        familiesOf(values, "font.family", QFontDatabase::systemFont(QFontDatabase::GeneralFont).family());
    QStringList const mono =
        familiesOf(values, "font.mono", QFontDatabase::systemFont(QFontDatabase::FixedFont).family());
    if (!theme.setProperty("textWeights", weightTable(detail::uprightWeightsOf(text), values))) {
        unset.emplace_back("textWeights");
    }
    if (!theme.setProperty("monoWeights", weightTable(detail::uprightWeightsOf(mono), values))) {
        unset.emplace_back("monoWeights");
    }
}

// How every engine in the process reads the platform.
detail::PlatformLookReader& lookReader() {
    static detail::PlatformLookReader reader{&detail::platformLook};
    return reader;
}

// The high-contrast theme @p look asks for, or none.
std::optional<ui::HighContrast> contrastWanted(detail::PlatformLook const& look) {
    if (!look.highContrast) {
        return std::nullopt;
    }
    // Qt reports no scheme on Windows while a contrast theme is on, but puts the contrast theme's colours in the
    // palette.
    bool const dark = look.scheme == Qt::ColorScheme::Unknown ? look.palette.color(QPalette::WindowText).lightness() >
                                                                    look.palette.color(QPalette::Window).lightness()
                                                              : look.scheme == Qt::ColorScheme::Dark;
    return dark ? ui::HighContrast::Dark : ui::HighContrast::Light;
}

constexpr char const* kContrastFollowerName = "morph.contrastFollower";

/// Draws one engine's `Theme` in a high-contrast theme while the platform asks for it, and keeps the host's colours
/// meanwhile. The engine owns it.
class ContrastFollower final : public QObject {
public:
    explicit ContrastFollower(QQmlEngine& engine) : QObject{&engine}, _engine{&engine} {
        setObjectName(QLatin1StringView{kContrastFollowerName});
        QStyleHints const* const hints = QGuiApplication::styleHints();
        connect(hints, &QStyleHints::colorSchemeChanged, this, [this] { refresh(); });
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
        connect(hints->accessibility(), &QAccessibilityHints::contrastPreferenceChanged, this, [this] { refresh(); });
#endif
    }

    void setFollowing(bool following) {
        _following = following;
        refresh();
    }

    /// Draws what the platform asks for now.
    void refresh() {
        std::optional<ui::HighContrast> const wanted = _following ? contrastWanted(lookReader()()) : std::nullopt;
        if (wanted == _shown) {
            return;
        }
        auto* const theme = _engine->singletonInstance<QObject*>(QStringLiteral("MorphUi"), QStringLiteral("Theme"));
        if (theme == nullptr) {
            return;
        }
        std::vector<std::string> unset;
        if (wanted) {
            Properties const look = lookOf(ui::highContrastTheme(*wanted));
            if (!_shown) {
                for (auto const& [name, value] : look) {
                    _host.insert_or_assign(name, theme->property(name.c_str()));
                }
                // A change of one contrast theme for another is announced as a theme change alone, and the palette is
                // new only after the preference was signalled. A filter on the application sees every event, so it
                // is there only while it is needed.
                QCoreApplication::instance()->installEventFilter(this);
            }
            writeProperties(*theme, look, unset);
        } else {
            QCoreApplication::instance()->removeEventFilter(this);
            writeProperties(*theme, _host, unset);
            _host.clear();
        }
        _shown = wanted;
        theme->setProperty("highContrast", _shown.has_value());
    }

    /// The host's colours: drawn, or kept while high contrast is.
    void setHostLook(QObject& theme, Properties const& look, std::vector<std::string>& unset) {
        if (!_shown) {
            writeProperties(theme, look, unset);
            return;
        }
        for (auto const& [name, value] : look) {
            _host.insert_or_assign(name, value);
        }
    }

    bool eventFilter(QObject* watched, QEvent* event) override {
        if (event->type() == QEvent::ThemeChange && watched == QCoreApplication::instance()) {
            refresh();
        }
        return QObject::eventFilter(watched, event);
    }

private:
    QQmlEngine* _engine;
    bool _following = true;
    // The high-contrast theme that is drawn; none while the host's colours are.
    std::optional<ui::HighContrast> _shown;
    // The host's colours, while a high-contrast theme is drawn.
    Properties _host;
};

// The engine's follower, made the first time it is asked for.
ContrastFollower& contrastOf(QQmlEngine& engine) {
    detail::keepModuleTypes();
    auto* found = engine.findChild<QObject*>(QLatin1StringView{kContrastFollowerName}, Qt::FindDirectChildrenOnly);
    if (found == nullptr) {
        // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): the engine is its QObject parent and deletes it.
        found = new ContrastFollower{engine};
    }
    return static_cast<ContrastFollower&>(*found);  // NOLINT(cppcoreguidelines-pro-type-static-cast-downcast)
}

}  // namespace

namespace detail {

PlatformLook platformLook() {
    PlatformLook look{.highContrast = false,
                      .scheme = QGuiApplication::styleHints()->colorScheme(),
                      .palette = QGuiApplication::palette()};
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
    look.highContrast =
        QGuiApplication::styleHints()->accessibility()->contrastPreference() == Qt::ContrastPreference::HighContrast;
#endif
    return look;
}

PlatformLookReader setPlatformLookReader(PlatformLookReader reader) {
    return std::exchange(lookReader(), reader ? std::move(reader) : PlatformLookReader{&platformLook});
}

void followContrast(QQmlEngine& engine) { contrastOf(engine).refresh(); }

bool writePlatformMonoFamily(QObject& theme) {
    return theme.setProperty("platformMonoFamily", QFontDatabase::systemFont(QFontDatabase::FixedFont).family());
}

int uprightWeight(std::vector<int> const& available, int wanted) {
    if (available.empty() || std::ranges::find(available, wanted) != available.end()) {
        return wanted;
    }
    constexpr int kUnbounded = 1000;
    // The nearest available weight above @p below and up to @p upTo (the lightest one), or in the same bounds the
    // heaviest one when @p heaviestFirst is false.
    auto const pick = [&available](int below, int upTo, bool lightest) -> std::optional<int> {
        std::optional<int> best;
        for (int const weight : available) {
            bool const inside = weight > below && weight <= upTo;
            bool const nearer = !best || (lightest ? weight < *best : weight > *best);
            if (inside && nearer) {
                best = weight;
            }
        }
        return best;
    };
    // The order the CSS font-matching algorithm tries the weights in: a request under 400 looks lighter first, one
    // over 500 heavier first, and one from 400 to 500 up to 500 first, then lighter, then heavier.
    std::optional<int> choice;
    if (wanted < 400) {
        choice = pick(0, wanted, false);
        choice = choice ? choice : pick(wanted, kUnbounded, true);
    } else if (wanted > 500) {
        choice = pick(wanted, kUnbounded, true);
        choice = choice ? choice : pick(0, wanted, false);
    } else {
        choice = pick(wanted, 500, true);
        choice = choice ? choice : pick(0, wanted, false);
        choice = choice ? choice : pick(500, kUnbounded, true);
    }
    return choice.value_or(wanted);
}

std::vector<int> uprightWeightsOf(QStringList const& families) {
    if (families.isEmpty()) {
        return {};
    }
    QFont font;
    font.setFamilies(families);
    QString const family = QFontInfo{font}.family();
    std::vector<int> weights;
    for (QString const& style : QFontDatabase::styles(family)) {
        if (!QFontDatabase::italic(family, style)) {
            weights.push_back(QFontDatabase::weight(family, style));
        }
    }
    return weights;
}

bool writeIconGlyphs(QObject& theme) {
    QVariantMap glyphs;
    for (std::string_view const name : ui::kFrameworkIcons) {
        std::string_view const glyph = ui::iconGlyph(name);
        if (!glyph.empty()) {
            glyphs.insert(QString::fromUtf8(name.data(), static_cast<qsizetype>(name.size())),
                          QString::fromUtf8(glyph.data(), static_cast<qsizetype>(glyph.size())));
        }
    }
    return theme.setProperty("iconGlyphs", QVariant::fromValue(glyphs));
}

}  // namespace detail

std::vector<std::string> applyTheme(QQmlEngine& engine, ui::ThemeValues const& values,
                                    std::map<std::string, ui::ThemeValues, std::less<>> const& surfaces) {
    std::vector<std::string> unset;
    auto* const theme = engine.singletonInstance<QObject*>(QStringLiteral("MorphUi"), QStringLiteral("Theme"));
    if (theme == nullptr) {
        unset.emplace_back("Theme");
        return unset;
    }
    contrastOf(engine).setHostLook(*theme, lookOf(values), unset);
    setPlainTokens(*theme, values, unset);
    setFamilies(*theme, values, "font.family", "fontFamilies", unset);
    setFamilies(*theme, values, "font.mono", "monoFontFamilies", unset);
    setWeights(*theme, values, unset);
    if (!detail::writePlatformMonoFamily(*theme)) {
        unset.emplace_back("platformMonoFamily");
    }
    setShadowAndSpace(*theme, values, unset);
    setSurfaces(*theme, surfaces, unset);
    detail::followContrast(engine);
    return unset;
}

void setPlatformContrast(QQmlEngine& engine, PlatformContrast preference) {
    contrastOf(engine).setFollowing(preference == PlatformContrast::Follow);
}

namespace {

// The bundle's icon set on `Theme.icons`, each icon a `data:` URL of its SVG, and whether there is one.
std::vector<std::string> setIcons(QQmlEngine& engine, std::map<std::string, std::string, std::less<>> const& icons) {
    auto* const theme = engine.singletonInstance<QObject*>(QStringLiteral("MorphUi"), QStringLiteral("Theme"));
    if (theme == nullptr) {
        return {"Theme"};
    }
    QVariantMap urls;
    QVariantMap texts;
    for (auto const& [name, svg] : icons) {
        urls.insert(QString::fromStdString(name), QStringLiteral("data:image/svg+xml;base64,") +
                                                      QString::fromLatin1(QByteArray::fromStdString(svg).toBase64()));
        texts.insert(QString::fromStdString(name), QString::fromStdString(svg));
    }
    std::vector<std::string> unset;
    if (!detail::writeIconGlyphs(*theme)) {
        unset.emplace_back("iconGlyphs");
    }
    if (!theme->setProperty("icons", QVariant::fromValue(urls))) {
        unset.emplace_back("icons");
    }
    if (!theme->setProperty("iconSvgs", QVariant::fromValue(texts))) {
        unset.emplace_back("iconSvgs");
    }
    if (!theme->setProperty("iconSet", !icons.empty())) {
        unset.emplace_back("iconSet");
    }
    return unset;
}

// The theme index's base and surfaces, or the defaults without an index.
std::vector<std::string> applyIndex(QQmlEngine& engine,
                                    std::map<std::string, std::string, std::less<>> const& themes) {
    std::optional<ui::ThemeIndex> index;
    std::map<std::string, ui::TokenSet, std::less<>> files;
    for (auto const& [fileId, text] : themes) {
        if (ui::isThemeIndex(text)) {
            if (auto parsed = ui::parseThemeIndex(text)) {
                index = std::move(*parsed);
            } else {
                return {"theme index " + fileId + ": " + parsed.error()};
            }
        } else if (auto tokens = ui::parseTokens(text)) {
            files.insert_or_assign(fileId, std::move(*tokens));
        } else {
            return {"theme file " + fileId + ": " + tokens.error()};
        }
    }
    if (!index) {
        return applyTheme(engine, ui::themeValues());
    }
    ui::TokenFileLookup const lookup = [&files](std::string_view fileId) -> ui::TokenSet const* {
        auto const found = files.find(fileId);
        return found == files.end() ? nullptr : &found->second;
    };
    auto const base = ui::resolveTheme(*index, lookup, {}, {}, {});
    if (!base) {
        return {"theme: " + base.error()};
    }
    std::map<std::string, ui::ThemeValues, std::less<>> surfaces;
    for (auto const& [name, file] : index->surfaces) {
        static_cast<void>(file);
        auto const layered = ui::resolveTheme(*index, lookup, {}, {}, name);
        if (!layered) {
            return {"theme surface " + name + ": " + layered.error()};
        }
        surfaces.insert_or_assign(name, ui::themeValues(*layered));
    }
    std::vector<std::string> problems = applyTheme(engine, ui::themeValues(*base), surfaces);
    for (std::string const& problem : ui::themeProblems(*index, lookup)) {
        problems.push_back("theme: " + problem);
    }
    return problems;
}

}  // namespace

std::vector<std::string> applyBundleTheme(
    QQmlEngine& engine,
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the bundle's two maps, in its order.
    std::map<std::string, std::string, std::less<>> const& themes,
    std::map<std::string, std::string, std::less<>> const& icons) {
    std::vector<std::string> problems = setIcons(engine, icons);
    auto applied = applyIndex(engine, themes);
    problems.insert(problems.end(), applied.begin(), applied.end());
    return problems;
}

}  // namespace morph::qt_quick
