// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <QPointer>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QString>
#include <QVariantMap>
#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <morph/qt_quick/backend.hpp>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qt_quick/later.hpp"

namespace morph::qt_quick::detail {

class ContainerCore;
class ItemBase;
class PointerWatch;
class Relay;
class Settler;
class TextMeasure;

/// Writes the family of the platform's fixed-pitch font as @p theme's `platformMonoFamily`, which QML cannot ask the
/// font database for; whether the property took it.
bool writePlatformMonoFamily(QObject& theme);

/// The weight to ask Qt for when a face of weight @p wanted is wanted and the family has upright faces of the weights
/// @p available. A weight the family has is kept. Otherwise it follows the CSS font-matching order, so a request never
/// lands on a face of another style: a weight under 400 looks lighter first, then heavier; one over 500 looks heavier
/// first, then lighter; one from 400 to 500 looks up to 500, then lighter, then heavier. @p wanted comes back
/// unchanged when @p available is empty, which is a family Qt does not know and matches by its own substitution.
int uprightWeight(std::vector<int> const& available, int wanted);

/// The weights of the upright faces of the family Qt resolves @p families to (the first it has).
std::vector<int> uprightWeightsOf(QStringList const& families);

/// Writes the text glyph of each framework icon name that has one as @p theme's `iconGlyphs`, the glyphs the terminal
/// draws; whether the property took them.
bool writeIconGlyphs(QObject& theme);

/// The live widgets of one context, in creation order, by test id, and what wants to hear when that changes. A
/// spotlight finds its target here, so a widget of another window (the inspector's) is never one.
class WidgetIndex {
public:
    /// Adds a widget just made.
    void add(ItemBase& widget);
    /// Forgets a widget being destroyed, and tells the listeners.
    void remove(ItemBase const& widget);
    /// Files a widget under its new test id, and tells the listeners.
    void retag(ItemBase const& widget, QString const& testId);
    /// The live widgets that carry @p testId, in creation order.
    [[nodiscard]] std::vector<ItemBase*> carrying(QString const& testId) const;
    /// Every live widget, in creation order.
    [[nodiscard]] std::vector<ItemBase*> const& all() const noexcept { return _widgets; }
    /// Registers a listener told after each retag and removal; returns its key.
    int listen(std::function<void()> listener);
    /// Stops telling a listener.
    void unlisten(int key) noexcept { _listeners.erase(key); }

private:
    // Tells every listener once; a change a listener makes is told after the round, never inside it.
    void changed();

    std::vector<ItemBase*> _widgets;
    std::map<ItemBase const*, QString> _tags;
    std::map<int, std::function<void()>> _listeners;
    int _nextListener = 0;
    bool _telling = false;
    bool _again = false;
};

/// What every widget of one backend shares: the engine, the compiled components, the column the roots go in, and
/// the restyle map.
class Context {
public:
    Context(QQmlEngine& engine, QQuickItem& host, BackendOptions options);
    ~Context();
    Context(Context const&) = delete;
    Context& operator=(Context const&) = delete;
    Context(Context&&) = delete;
    Context& operator=(Context&&) = delete;

    /// The item a widget made by `make` shows, and the relay its QML reports through.
    struct Made {
        QQuickItem* item = nullptr;
        Relay* relay = nullptr;
    };

    /// Makes an item of the `MorphUi` type @p type (`"MorphButton"`), or of the component the restyle map names for
    /// it, with @p initial set before its bindings first run and `host` set to a new relay. It is shown in no
    /// container yet. Throws `std::runtime_error` when the component does not compile.
    [[nodiscard]] Made make(QString const& type, QVariantMap initial = {});

    /// The container backend roots are appended to.
    [[nodiscard]] ContainerCore& roots() const noexcept { return *_roots; }

    /// The engine.
    [[nodiscard]] QQmlEngine& engine() const noexcept { return *_engine; }

    /// The engine's `Theme` singleton's object property @p name (`"cardScheme"`), or null when there is none.
    [[nodiscard]] QObject* themeObject(char const* name) const;

    /// The components and the restyle map, or null.
    [[nodiscard]] Components* components() const noexcept { return _options.components; }

    /// The item every widget's item is owned by, as a QObject, until the widget deletes it.
    [[nodiscard]] QObject* owner() const noexcept { return _holder; }

    /// The component of the `MorphUi` type @p type, or of the restyle the map names for it, compiled once per
    /// context: what `make` instantiates, and what a container is given for a part it instantiates itself (a table
    /// row's background). Throws `std::runtime_error` when it does not compile.
    [[nodiscard]] QQmlComponent& component(QString const& type);

    /// Reports, once per QML type and property, that C++ wrote @p name to @p item, which does not declare it: through
    /// the components' failure callback, or on `std::cerr` without components. Not thrown: a write runs from Qt
    /// signal handlers and from a table's restriping while a row is destroyed, where an exception cannot pass.
    void undeclared(QObject const& item, char const* name);

    /// The host item's width class: its width in `Theme.unitWidth`s, classed by `ui::widthClassOf`.
    [[nodiscard]] std::string const& widthClass() const noexcept { return _widthClass; }

    /// The host item's height class: its height in `Theme.unitWidth`s, classed by `ui::heightClassOf`.
    [[nodiscard]] std::string const& heightClass() const noexcept { return _heightClass; }

    /// What the last press was made with: `fine` or `coarse`.
    [[nodiscard]] std::string pointer() const;

    /// Registers the one listener told of each later change of `heightClass()` or `pointer()`; empty clears it.
    void setOnSurface(std::function<void()> onSurface) { _onSurface = std::move(onSurface); }

    /// What opens the browser's file chooser and gives back a token for each file picked.
    using BrowserFilePicker = std::function<void(std::function<void(std::vector<std::string>)>)>;

    /// What opens the browser's file chooser; empty when the embedder gave none.
    [[nodiscard]] BrowserFilePicker const& browserFilePicker() const noexcept { return _browserFilePicker; }
    void setBrowserFilePicker(BrowserFilePicker picker) { _browserFilePicker = std::move(picker); }

    /// What a file picker tells that a path it showed is gone: it changed to another value, or the picker was
    /// destroyed.
    using BrowserFileReleaser = std::function<void(std::string const&)>;
    [[nodiscard]] BrowserFileReleaser const& browserFileReleaser() const noexcept { return _browserFileReleaser; }
    void setBrowserFileReleaser(BrowserFileReleaser releaser) { _browserFileReleaser = std::move(releaser); }

    /// Registers the one listener told of each later change of `widthClass()`; empty clears it.
    void setOnWidthClass(std::function<void(std::string const&)> onWidthClass) {
        _onWidthClass = std::move(onWidthClass);
    }

    /// Reports, once per name, a node's icon that the bundle's declared icon set does not name; it is drawn as text.
    /// Without a declared set nothing is reported: every icon is drawn as text or as MorphUi's own.
    void checkIcon(std::string_view icon);

    /// The live widgets of this context, by test id.
    [[nodiscard]] WidgetIndex& widgets() noexcept { return _widgets; }

    /// Notes that @p overlay, a modal dialog or drawer, opened (then it is the top one) or closed.
    void setOverlayOpen(ContainerCore const& overlay, bool open);

    /// Whether @p widget lies behind the modal dialog or drawer on top: one shown that it is not declared in.
    [[nodiscard]] bool behindOverlay(ItemBase const& widget) const;

    /// Runs once, before the next frame, what a burst of changes asks of a container or a table.
    [[nodiscard]] Settler& settler() const noexcept { return *_settler; }

    /// What C++ did to the context's items since it was made, for the tests that hold the cost of a change.
    struct Counts {
        std::size_t writes = 0;  ///< Properties written: a value the item already held is none.
    };
    /// The counts.
    [[nodiscard]] Counts& counts() noexcept { return _counts; }

    /// Every live context, in creation order: what a test's `findWidget` reads.
    [[nodiscard]] static std::vector<Context*> const& all() noexcept;

private:
    // The host's width in units changed: re-classes it, and tells the listener of a new class.
    void widthChanged(double units);
    // The same for its height.
    void heightChanged(double units);
    // Takes the host's height as it is now, unless an on-screen keyboard is shown.
    void readHeight();
    // Tells the listener of a new height class or pointer.
    void surfaceChanged() const;
    // A problem of a widget: through the components' failure callback, or on `std::cerr` without components.
    void report(std::string name, std::string reason) const;

    QQmlEngine* _engine;
    Counts _counts;
    BackendOptions _options;
    // Declared before the roots, whose widgets leave the index as they go: the roots are destroyed first.
    WidgetIndex _widgets;
    QPointer<QQuickItem> _holder;
    // An item of the holder, which deletes it.
    Settler* _settler = nullptr;
    // The open dialogs and drawers, the one opened last at the end.
    std::vector<ContainerCore const*> _overlays;
    std::unique_ptr<ContainerCore> _roots;
    // What `Theme.textMeasure` is told to measure the pieces of a wrapping text with.
    std::unique_ptr<TextMeasure> _textMeasure;
    std::map<QString, std::unique_ptr<QQmlComponent>> _components;
    std::string _widthClass;
    std::function<void(std::string const&)> _onWidthClass;
    std::string _heightClass;
    std::function<void()> _onSurface;
    std::unique_ptr<PointerWatch> _pointer;
    Later _readHeight{[this] { readHeight(); }};
    BrowserFilePicker _browserFilePicker;
    BrowserFileReleaser _browserFileReleaser;
    // What the roots item reports its width in units through.
    Relay* _rootsRelay = nullptr;
    std::set<std::pair<std::string, std::string>> _undeclared;
    std::set<std::string, std::less<>> _missingIcons;
};

}  // namespace morph::qt_quick::detail
