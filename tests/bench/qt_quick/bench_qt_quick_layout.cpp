// SPDX-License-Identifier: Apache-2.0
//
// Layout on the Qt Quick backend, by the number of children. Hidden; run by tag on a Release build, in the offscreen
// window and the software scene graph the binary selects itself:
//
//   morph_bench_qt_quick_layout "[.benchmark]"
//
// The cases:
//
//   L1  a column of 50 to 400 texts: the mount to the first frame, one child hidden and shown again, and the
//       window narrowed and widened. A stack lays its children out through bindings that each read every sibling.
//   L2  the same in a grid of four columns, which also counts the queued calls its `place` receives.
//   L3  1,000 texts in 50 columns of 20, short ones and ones that wrap: the mount to the first frame, which shapes
//       every text. No column holds more than a few children, so the layout of a stack does not dominate.
//
// A time is the work from the change to the end of the frame that follows it: CPU time on
// one machine, comparable between commits on that machine. Counts are what a run reproduces exactly and what gates.

#include <QEvent>
#include <QObject>
#include <QQuickItem>
#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <format>
#include <memory>
#include <print>
#include <string>
#include <string_view>
#include <vector>

#include "bench/bench_harness.hpp"
#include "bench_qt_quick_harness.hpp"

namespace {

using bench::qt_quick::Clock;
using bench::qt_quick::Harness;
using bench::qt_quick::millisSince;

constexpr char const* kSuite = "qt-quick";
// The child counts. A mount takes time that grows faster than the square of the children, so 800 would take minutes
// for each of the few mounts timed.
constexpr std::array<std::size_t, 4> kChildren{50, 100, 200, 400};

// Counts the calls queued to an item: the grid's `place` is invoked from the cells' signals through queued
// connections, and each one arrives here as a meta-call event. The calls QML makes directly are not seen.
class QueuedCalls final : public QObject {
public:
    [[nodiscard]] int count() const noexcept { return _count; }
    void reset() noexcept { _count = 0; }

    bool eventFilter(QObject* watched, QEvent* event) override {
        if (event->type() == QEvent::MetaCall) {
            ++_count;
        }
        return QObject::eventFilter(watched, event);
    }

private:
    int _count = 0;
};

// A document with one container, @p kind, over @p children texts. The first child shows while state `show` is true,
// and a button flips it.
std::string layoutDocument(std::string_view container, std::size_t children) {
    std::string items;
    for (std::size_t child = 0; child < children; ++child) {
        items += std::format(R"({}{{ "kind": "text", "text": "item {}"{} }})", child == 0 ? "" : ",", child,
                             child == 0 ? R"(, "visible": { "ref": "show" })" : "");
    }
    return std::format(R"({{
  "vocab": "ui/1", "id": "layoutBench",
  "state": {{ "show": {{ "init": true }} }},
  "view": {{ "kind": "column", "children": [
    {{ "kind": "button", "testId": "toggle", "label": "toggle",
       "onClick": {{ "set": "show", "value": {{ "fn": "not", "args": [ {{ "ref": "show" }} ] }} }} }},
    {{ "kind": "{}", "testId": "container"{}, "children": [{}] }} ] }} }})",
                       container, container == "grid" ? R"(, "columns": 4)" : "", items);
}

// One mount of @p document in a fresh window: the time to the first frame, the queued calls the container received
// while the mount settled when it is watched, and the widgets alive.
struct Mount {
    double millis = 0;
    int queued = 0;
    std::size_t widgets = 0;
};

Mount mountOnce(std::string const& document, bool watch) {
    Harness harness;
    QueuedCalls calls;
    auto const began = Clock::now();
    auto const screen = harness.mount(document, [&] {
        if (watch) {
            Harness::itemOf(QStringLiteral("container"))->installEventFilter(&calls);
        }
    });
    Mount out;
    out.millis = millisSince(began);
    out.queued = calls.count();
    out.widgets = morph::qt_quick::detail::liveWidgets().size();
    return out;
}

// The layout of one container kind over each child count: mount, one child hidden and shown, and the window narrowed
// and widened.
void layoutCases(std::string_view container, char const* label, bool watchQueued) {
    std::println(
        "\n{}: {} children, change to the end of the frame\n\n| children | mount ms | toggle ms | resize ms "
        "|{}\n|---:|---:|---:|---:|{}",
        label, container, watchQueued ? " queued calls at mount | at toggle |" : "", watchQueued ? "---:|---:|" : "");
    for (std::size_t const children : kChildren) {
        std::string const document = layoutDocument(container, children);
        std::vector<double> mounts;
        std::size_t widgets = 0;
        int queuedAtMount = 0;
        for (int run = -1; run < 3; ++run) {
            Mount const mounted = mountOnce(document, watchQueued);
            if (run >= 0) {
                mounts.push_back(mounted.millis);
            }
            widgets = mounted.widgets;
            queuedAtMount = mounted.queued;
        }
        // One mounted container: a child hidden and shown, and the window's width changed and restored.
        Harness harness;
        QueuedCalls calls;
        auto const screen = harness.mount(document, [&] {
            if (watchQueued) {
                Harness::itemOf(QStringLiteral("container"))->installEventFilter(&calls);
            }
        });
        calls.reset();
        REQUIRE(morph::qt_quick::detail::liveWidgets().size() > children);
        std::vector<double> toggles;
        std::vector<double> resizes;
        int queuedAtToggle = 0;
        for (int run = -2; run < 8; ++run) {
            calls.reset();
            double const toggled = harness.clickTimed(QStringLiteral("toggle"));
            queuedAtToggle = calls.count();
            auto const began = Clock::now();
            harness.scene.window().resize(run % 2 == 0 ? 1200 : 1280, 800);
            harness.scene.settle();
            static_cast<void>(harness.frame());
            double const resized = millisSince(began);
            if (run >= 0) {
                toggles.push_back(toggled);
                resizes.push_back(resized);
            }
        }
        std::println("| {} | {:.1f} | {:.1f} | {:.1f} |{}", children, morph::bench::summarize(mounts).median,
                     morph::bench::summarize(toggles).median, morph::bench::summarize(resizes).median,
                     watchQueued ? std::format(" {} | {} |", queuedAtMount, queuedAtToggle) : std::string{});
        morph::bench::Case mount{kSuite, std::format("L {}: mount", label)};
        mount.param("container", container).param("children", static_cast<double>(children));
        mount.time("frame", mounts);
        mount.count("widgets alive", static_cast<double>(widgets));
        if (watchQueued) {
            mount.count("queued place calls", queuedAtMount);
        }
        morph::bench::Case toggle{kSuite, std::format("L {}: one child hidden and shown", label)};
        toggle.param("container", container).param("children", static_cast<double>(children));
        toggle.time("frame", toggles);
        if (watchQueued) {
            toggle.count("queued place calls", queuedAtToggle);
        }
        morph::bench::Case resize{kSuite, std::format("L {}: window narrowed and widened", label)};
        resize.param("container", container).param("children", static_cast<double>(children));
        resize.time("frame", resizes);
    }
}

}  // namespace

TEST_CASE("qt quick layout: L1 a stack by its children", "[.benchmark][layout]") {
    layoutCases("column", "L1 stack", false);
}

TEST_CASE("qt quick layout: L2 a grid by its children", "[.benchmark][layout]") {
    layoutCases("grid", "L2 grid", true);
}

namespace {

// @p count texts in columns of 20 under one column: short ones, or ones that wrap in the window's width.
std::string textsDocument(std::size_t count, bool wrapping) {
    constexpr std::size_t kPerColumn = 20;
    std::string columns;
    for (std::size_t first = 0; first < count; first += kPerColumn) {
        std::string items;
        for (std::size_t index = first; index < std::min(count, first + kPerColumn); ++index) {
            std::string text = std::format("item {}", index);
            if (wrapping) {
                for (int word = 0; word < 40; ++word) {
                    text += std::format(" word{}", ((index * 31) + (static_cast<std::size_t>(word) * 17)) % 997);
                }
            }
            items += std::format(R"({}{{ "kind": "text", "text": "{}" }})", index == first ? "" : ",", text);
        }
        columns += std::format(R"({}{{ "kind": "column", "children": [{}] }})", first == 0 ? "" : ",", items);
    }
    return std::format(R"({{
  "vocab": "ui/1", "id": "textBench",
  "view": {{ "kind": "column", "testId": "container", "children": [{}] }} }})",
                       columns);
}

}  // namespace

TEST_CASE("qt quick layout: L3 the mount of 1,000 texts", "[.benchmark][layout]") {
    constexpr std::size_t kTexts = 1'000;
    std::println(
        "\nL3: {} texts, mount to the end of the first frame\n\n| texts | mount ms | widgets alive |\n|---|---:|---:|",
        kTexts);
    for (bool const wrapping : {false, true}) {
        std::string const document = textsDocument(kTexts, wrapping);
        std::vector<double> mounts;
        std::size_t widgets = 0;
        for (int run = 0; run < 3; ++run) {
            Mount const mounted = mountOnce(document, false);
            mounts.push_back(mounted.millis);
            widgets = mounted.widgets;
        }
        char const* const kind = wrapping ? "wrapping" : "short";
        std::println("| {} | {:.1f} | {} |", kind, morph::bench::summarize(mounts).median, widgets);
        morph::bench::Case mount{kSuite, "L3 texts: mount"};
        mount.param("texts", static_cast<double>(kTexts)).param("kind", kind);
        mount.time("frame", mounts);
        mount.count("widgets alive", static_cast<double>(widgets));
    }
}
