// SPDX-License-Identifier: Apache-2.0

#include "qt_quick/context.hpp"

#include <QMetaObject>
#include <QObject>
#include <QQmlContext>
#include <QQmlError>
#include <QUrl>
#include <QVariant>
#include <algorithm>
#include <functional>
#include <iostream>
#include <memory>
#include <morph/qt_quick/components.hpp>
#include <morph/ui/backend.hpp>
#include <morph/ui/theme.hpp>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "qt_quick/keys.hpp"
#include "qt_quick/module_types.hpp"
#include "qt_quick/pointer_watch.hpp"
#include "qt_quick/relay.hpp"
#include "qt_quick/settler.hpp"
#include "qt_quick/table_accessible.hpp"
#include "qt_quick/text_measure.hpp"
#include "qt_quick/widget.hpp"

namespace morph::qt_quick::detail {

namespace {

std::vector<Context*>& contexts() {
    static std::vector<Context*> live;
    return live;
}

/// The `Theme` singleton's object property @p name in @p engine, or null.
QObject* themeObjectOf(QQmlEngine& engine, char const* name) {
    QObject const* const theme =
        engine.singletonInstance<QObject*>(QStringLiteral("MorphUi"), QStringLiteral("Theme"));
    return theme != nullptr ? theme->property(name).value<QObject*>() : nullptr;
}

/// The backend's roots, top to bottom in the column the `MorphRoots` item holds.
class Roots final : public ContainerCore {
public:
    explicit Roots(QQuickItem* column) : _column{column} {}

protected:
    QQuickItem* contentFor(ItemBase& child) override {
        static_cast<void>(child);
        return _column;
    }
    // The roots draw with the theme's own scheme.
    [[nodiscard]] QObject* scheme() const override {
        QQmlEngine* const engine = _column != nullptr ? qmlEngine(_column) : nullptr;
        return engine != nullptr ? themeObjectOf(*engine, "themeScheme") : nullptr;
    }

private:
    QPointer<QQuickItem> _column;
};

QString errorsOf(QQmlComponent const& component) {
    QString text;
    for (QQmlError const& error : component.errors()) {
        text += error.toString() + QLatin1Char('\n');
    }
    return text;
}

}  // namespace

std::vector<Context*> const& Context::all() noexcept { return contexts(); }

void WidgetIndex::add(ItemBase& widget) { _widgets.push_back(&widget); }

void WidgetIndex::remove(ItemBase const& widget) {
    std::erase(_widgets, &widget);
    if (_tags.erase(&widget) != 0) {
        changed();
    }
}

void WidgetIndex::retag(ItemBase const& widget, QString const& testId) {
    _tags.insert_or_assign(&widget, testId);
    changed();
}

std::vector<ItemBase*> WidgetIndex::carrying(QString const& testId) const {
    std::vector<ItemBase*> out;
    // NOLINTNEXTLINE(misc-const-correctness): the item goes into a vector of non-const items, so its pointee stays non-const.
    for (ItemBase* const widget : _widgets) {
        if (auto const found = _tags.find(widget); found != _tags.end() && found->second == testId) {
            out.push_back(widget);
        }
    }
    return out;
}

int WidgetIndex::listen(std::function<void()> listener) {
    int const key = ++_nextListener;
    _listeners.insert_or_assign(key, std::move(listener));
    return key;
}

void WidgetIndex::changed() {
    if (_telling) {
        _again = true;
        return;
    }
    _telling = true;
    _again = true;
    while (_again) {
        _again = false;
        std::vector<int> keys;
        for (auto const& [key, listener] : _listeners) {
            static_cast<void>(listener);
            keys.push_back(key);
        }
        for (int const key : keys) {
            if (auto const found = _listeners.find(key); found != _listeners.end()) {
                auto const listener = found->second;
                listener();
            }
        }
    }
    _telling = false;
}

Context::Context(QQmlEngine& engine, QQuickItem& host, BackendOptions options)
    : _engine{&engine}, _options{std::move(options)} {
    keepModuleTypes();
    // Before any item exists: Qt keeps the first interface made for an object, and a table's must be the factory's.
    installTableAccessibility();
    QQmlComponent& roots = component(QStringLiteral("MorphRoots"));
    auto relay = std::make_unique<Relay>();
    std::unique_ptr<QObject> made{
        roots.createWithInitialProperties({{QStringLiteral("host"), QVariant::fromValue<QObject*>(relay.get())}})};
    auto* const holder = qobject_cast<QQuickItem*>(made.get());
    if (holder == nullptr) {
        throw std::runtime_error{"morph::qt_quick: the MorphRoots component did not make an item"};
    }
    // The context deletes the holder; until then the host item is its QObject parent too.
    _holder = qobject_cast<QQuickItem*>(made.release());
    QQmlEngine::setObjectOwnership(_holder, QQmlEngine::CppOwnership);
    _holder->setParentItem(&host);
    _holder->setParent(&host);
    // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): its parent, the holder, deletes it.
    _settler = new Settler{_holder};
    // The theme names a fixed-pitch family only when it sets `font.mono`; until then a mono text draws in the
    // platform's.
    if (auto* const theme = _engine->singletonInstance<QObject*>(QStringLiteral("MorphUi"), QStringLiteral("Theme"))) {
        static_cast<void>(writePlatformMonoFamily(*theme));
        static_cast<void>(writeIconGlyphs(*theme));
        // A text that wraps and a key-value's value are never laid out narrower than their widest unbreakable
        // segment, which only C++ can measure; until the measure is there they keep no minimum.
        _textMeasure = std::make_unique<TextMeasure>();
        if (!theme->setProperty("textMeasure", QVariant::fromValue<QObject*>(_textMeasure.get()))) {
            report("Theme", "textMeasure is not declared: a wrapping text keeps no minimum width");
        }
    }
    _roots = std::make_unique<Roots>(qobject_cast<QQuickItem*>(_holder->property("content").value<QObject*>()));
    // The roots item reports its width in units, which follows both the host's width and the theme's font.
    relay->setParent(_holder);
    _rootsRelay = relay.release();
    _rootsRelay->on(QStringLiteral("overflow"), &reportOverflow);
    _rootsRelay->on(QStringLiteral("widthUnits"), [this](QVariant const& units) { widthChanged(units.toDouble()); });
    widthChanged(_holder->property("widthUnits").toDouble());
    _rootsRelay->on(QStringLiteral("heightUnits"), [this](QVariant const&) {
        QMetaObject::invokeMethod(_holder.data(), [this] { readHeight(); }, Qt::QueuedConnection);
    });
    heightChanged(_holder->property("heightUnits").toDouble());
    _pointer = std::make_unique<PointerWatch>(
        *_holder, [this] { surfaceChanged(); },
        [](QQuickWindow& window) { keepFocusedEdit(window.activeFocusItem()); });
    contexts().push_back(this);
}

Context::~Context() {
    std::erase(contexts(), this);
    // The theme belongs to the engine and may outlive this context: it must not keep a measure that is gone.
    if (auto* const theme = _engine->singletonInstance<QObject*>(QStringLiteral("MorphUi"), QStringLiteral("Theme"))) {
        if (theme->property("textMeasure").value<QObject*>() == _textMeasure.get()) {
            // Every context of the engine measures alike, so one that lives on lends the theme its own.
            auto const other =
                std::ranges::find_if(contexts(), [this](Context const* live) { return live->_engine == _engine; });
            // NOLINTNEXTLINE(misc-const-correctness): the property holds a QObject*
            QObject* const measure = other != contexts().end() ? (*other)->_textMeasure.get() : nullptr;
            theme->setProperty("textMeasure", QVariant::fromValue<QObject*>(measure));
        }
    }
    if (_rootsRelay != nullptr) {
        _rootsRelay->kill();
    }
    _pointer.reset();
    _roots.reset();
    // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): the holder is the context's, made in its constructor.
    delete _holder.data();
}

QObject* Context::themeObject(char const* name) const { return themeObjectOf(*_engine, name); }

void Context::setOverlayOpen(ContainerCore const& overlay, bool open) {
    std::erase(_overlays, &overlay);
    if (open) {
        _overlays.push_back(&overlay);
    }
}

bool Context::behindOverlay(ItemBase const& widget) const {
    auto const shown = [](ContainerCore const* overlay) {
        auto const* const base = dynamic_cast<ItemBase const*>(overlay);
        return base != nullptr && base->read("shown").toBool();
    };
    auto const top = std::ranges::find_last_if(_overlays, shown);
    if (top.empty()) {
        return false;
    }
    for (ItemBase const* at = &widget; at != nullptr;) {
        ContainerCore const* const around = at->container();
        if (around == top.front() || dynamic_cast<ContainerCore const*>(at) == top.front()) {
            return false;
        }
        at = dynamic_cast<ItemBase const*>(around);
    }
    return true;
}

void Context::widthChanged(double units) {
    std::string next = ui::widthClassOf(units);
    if (next == _widthClass) {
        return;
    }
    _widthClass = std::move(next);
    // Controls are touch targets while the window is compact. The theme is one per engine, so the last class
    // written holds for every backend in it.
    if (auto* const theme = _engine->singletonInstance<QObject*>(QStringLiteral("MorphUi"), QStringLiteral("Theme"))) {
        theme->setProperty("touchTargets", _widthClass == "compact");
    }
    if (_onWidthClass) {
        // A copy: the listener re-renders, which may replace it.
        auto const listener = _onWidthClass;
        listener(_widthClass);
    }
}

void Context::readHeight() {
    if (!_holder->property("keyboardShown").toBool()) {
        heightChanged(_holder->property("heightUnits").toDouble());
    }
}

void Context::heightChanged(double units) {
    std::string next = ui::heightClassOf(units);
    if (next != _heightClass) {
        _heightClass = std::move(next);
        surfaceChanged();
    }
}

void Context::surfaceChanged() const {
    // A copy: the listener re-renders, which may replace it.
    if (auto const listener = _onSurface) {
        listener();
    }
}

std::string Context::pointer() const { return _pointer->pointer(); }

QQmlComponent& Context::component(QString const& type) {
    auto const found = _components.find(type);
    if (found != _components.end()) {
        return *found->second;
    }
    std::unique_ptr<QQmlComponent> made;
    if (_options.components != nullptr) {
        made = _options.components->restyled(*_engine, toUtf8(type));
    }
    if (made == nullptr) {
        made = std::make_unique<QQmlComponent>(_engine);
        made->loadFromModule(QStringLiteral("MorphUi"), type, QQmlComponent::PreferSynchronous);
    }
    if (made->isError()) {
        throw std::runtime_error{"morph::qt_quick: " + toUtf8(type) + " does not compile:\n" +
                                 toUtf8(errorsOf(*made))};
    }
    return *_components.emplace(type, std::move(made)).first->second;
}

void Context::undeclared(QObject const& item, char const* name) {
    // A QML type's class name carries the engine's suffix (`MorphButton_QMLTYPE_3`); the type is what precedes it.
    std::string type = item.metaObject()->className();
    if (auto const suffix = type.find("_QML"); suffix != std::string::npos) {
        type.resize(suffix);
    }
    if (!_undeclared.emplace(type, name).second) {
        return;
    }
    report(type, type + " does not declare the property `" + name + "`; the write is refused");
}

void Context::checkIcon(std::string_view icon) {
    // A framework name is drawn from the set when it names it and by the control's own glyph or chevron otherwise, so
    // only another name the set lacks is reported.
    if (icon.empty() || _missingIcons.contains(icon) || std::ranges::contains(ui::kFrameworkIcons, icon)) {
        return;
    }
    QObject const* const theme =
        _engine->singletonInstance<QObject*>(QStringLiteral("MorphUi"), QStringLiteral("Theme"));
    if (theme == nullptr || !theme->property("iconSet").toBool() ||
        theme->property("icons").toMap().contains(toQString(icon))) {
        return;
    }
    _missingIcons.emplace(icon);
    report(std::string{icon}, "icon " + std::string{icon} + " is not in the theme's icon set");
}

void Context::report(std::string name, std::string reason) const {
    if (_options.components != nullptr) {
        _options.components->report(ComponentFailure{.name = std::move(name), .reason = std::move(reason)});
        return;
    }
    std::cerr << "morph::qt_quick: " << reason << '\n';
}

Context::Made Context::make(QString const& type, QVariantMap initial) {
    QQmlComponent& made = component(type);
    auto relay = std::make_unique<Relay>();
    initial.insert(QStringLiteral("host"), QVariant::fromValue<QObject*>(relay.get()));
    std::unique_ptr<QObject> object{made.createWithInitialProperties(initial)};
    auto* const item = qobject_cast<QQuickItem*>(object.get());
    if (item == nullptr) {
        throw std::runtime_error{"morph::qt_quick: " + toUtf8(type) + " did not make an item:\n" +
                                 toUtf8(errorsOf(made))};
    }
    // From here Qt's parents own both: the relay is the item's child, the item the holder's until its widget
    // deletes it.
    relay->setParent(item);
    item->setParent(_holder);
    QQmlEngine::setObjectOwnership(object.release(), QQmlEngine::CppOwnership);
    return Made{.item = item, .relay = relay.release()};
}

}  // namespace morph::qt_quick::detail
