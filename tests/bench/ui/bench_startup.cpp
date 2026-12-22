// SPDX-License-Identifier: Apache-2.0
//
// What a client does before its first frame, with a local source and the recording backend: the screens are written
// with the builders and registered, the registry builds the bundle, the source opens it and the shell mounts the
// first screen. Hidden, so ctest never runs it; run it by tag on a Release build:
//
//   morph_bench_startup "[.benchmark]"
//
// Document loading (the JSON parse, the document parser and the validator, `loadDocumentText`) is counted from
// outside the library: the link wraps that one symbol (`-Wl,--wrap`, set in tests/bench/CMakeLists.txt), so every
// call from the library and from this file is counted, per phase, and nothing in the library is instrumented. The
// loads this file times on its own call the real function and are not counted. The counts are exact; the share of
// the first frame that loading takes is derived from them and from a timed load of every screen.

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <expected>
#include <memory>
#include <morph/client/shell.hpp>
#include <morph/client/source.hpp>
#include <morph/ui/author.hpp>
#include <morph/ui/bundle.hpp>
#include <morph/ui/document.hpp>
#include <morph/ui/service.hpp>
#include <morph/ui/testing/recording_backend.hpp>
#include <optional>
#include <print>
#include <string>
#include <string_view>
#include <testkit/fake_app_context.hpp>
#include <testkit/wait.hpp>
#include <utility>
#include <vector>

#include "bench/bench_harness.hpp"

namespace ui = morph::ui;
namespace author = morph::ui::author;
namespace client = morph::client;
using morph::examples::testing::FakeAppContext;
using morph::examples::testing::PumpMode;
using morph::examples::testing::pumpUntil;

// `-Wl,--wrap=<loadDocumentText>` sends every reference to the library's loader to the first function and gives
// the loader itself the name of the second.
using LoadResult = std::expected<ui::Document, ui::Refusal>;
// NOLINTBEGIN(bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp): the linker's own names for a wrapped symbol.
LoadResult wrappedLoad(std::string_view text, ui::LoadOptions const& options) asm(
    "__wrap__ZN5morph2ui16loadDocumentTextESt17basic_string_viewIcSt11char_traitsIcEERKNS0_11LoadOptionsE");
LoadResult realLoad(std::string_view text, ui::LoadOptions const& options) asm(
    "__real__ZN5morph2ui16loadDocumentTextESt17basic_string_viewIcSt11char_traitsIcEERKNS0_11LoadOptionsE");
// NOLINTEND(bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp)

namespace {

// What the wrapped loader counts. The wrapper is a free function the linker calls, so its tallies are file state.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables)
std::size_t gLoads = 0;
std::size_t gLoadedBytes = 0;
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

}  // namespace

LoadResult wrappedLoad(std::string_view text, ui::LoadOptions const& options) {
    ++gLoads;
    gLoadedBytes += text.size();
    return realLoad(text, options);
}

namespace {

using Clock = std::chrono::steady_clock;

double millisSince(Clock::time_point began) {
    return std::chrono::duration<double, std::milli>(Clock::now() - began).count();
}

constexpr std::size_t kBodyRows = 12;

// A screen of a counter, `kBodyRows` rows of a text that reads it and a button that changes it, and a title. Every
// id and test id carries the index, so no two screens share one.
author::Screen benchScreen(std::size_t index) {
    return author::screen("bench.s" + std::to_string(index), [index](author::Scope& screen) {
        auto const count = screen.state("count", std::int64_t{0});
        std::vector<author::Node> rows;
        rows.push_back(
            author::text({.text = "Screen " + std::to_string(index)}).testId("title" + std::to_string(index)));
        for (std::size_t row = 0; row < kBodyRows; ++row) {
            rows.push_back(author::text({.text = author::format("row " + std::to_string(row) + ": {0}", {count})}));
            rows.push_back(author::button(
                {.label = "add " + std::to_string(row), .onClick = {author::set(count, count + std::int64_t{1})}}));
        }
        return author::column(rows);
    });
}

struct Startup {
    std::size_t screens = 0;
    // Loads and bytes loaded, by the phase that made them.
    std::size_t authorLoads = 0;
    std::size_t registryLoads = 0;
    std::size_t openLoads = 0;
    std::size_t mountLoads = 0;
    std::size_t bundleBytes = 0;
    std::size_t loadedBytes = 0;
    double authorMs = 0;
    double registryMs = 0;
    double openMs = 0;
    double mountMs = 0;
    double loadAllMs = 0;  // one load of every screen's text, timed on its own
    std::size_t widgets = 0;
};

Startup startup(std::size_t screens) {
    Startup out;
    out.screens = screens;

    auto began = Clock::now();
    auto loadsBefore = gLoads;
    auto const bytesBefore = gLoadedBytes;
    author::ScreenRegistry registered;
    for (std::size_t i = 0; i < screens; ++i) {
        auto const added = registered.add(benchScreen(i));
        REQUIRE(added.has_value());
    }
    out.authorMs = millisSince(began);
    out.authorLoads = gLoads - loadsBefore;

    began = Clock::now();
    loadsBefore = gLoads;
    ui::UiRegistry served{ui::ApplicationInfo{.id = "bench", .version = "1"}, registered.catalog()};
    std::vector<std::string> texts;
    for (std::size_t i = 0; i < screens; ++i) {
        auto const* const screen = registered.find("bench.s" + std::to_string(i));
        REQUIRE(screen != nullptr);
        ui::CatalogEntry entry;
        entry.id = screen->id;
        entry.title = screen->id;
        texts.push_back(screen->text);
        out.bundleBytes += screen->text.size();
        // The registration's own load is taken, so the registry loads nothing when its catalog answers the same.
        auto const added = served.addScreen(std::move(entry), screen->text, screen->document, *screen->record);
        REQUIRE(added.has_value());
    }
    auto bundle = served.build();
    REQUIRE(bundle.has_value());
    out.registryMs = millisSince(began);
    out.registryLoads = gLoads - loadsBefore;

    FakeAppContext context;
    ui::testing::RecordingBackend backend;
    client::LocalSource source{client::LocalApp{.name = "bench", .bundle = [&bundle] { return bundle; }},
                               client::LocalSetup{}};
    std::optional<std::expected<ui::Bundle, ui::ConnectError>> opened;
    began = Clock::now();
    loadsBefore = gLoads;
    source.open(context,
                [&opened](std::expected<ui::Bundle, ui::ConnectError> result) { opened = std::move(result); });
    REQUIRE(pumpUntil(context.owner(), PumpMode::Precise, [&opened] { return opened.has_value(); }));
    REQUIRE(opened->has_value());
    out.openMs = millisSince(began);
    out.openLoads = gLoads - loadsBefore;

    bool mounted = false;
    began = Clock::now();
    loadsBefore = gLoads;
    {
        auto const shell =
            client::mountShell(context, backend, std::move(*opened), source,
                               client::ShellOptions{.startScreen = "bench.s0",
                                                    .onMounted = [&mounted](std::string const&) { mounted = true; }});
        REQUIRE(pumpUntil(context.owner(), PumpMode::Precise,
                          [&] { return mounted && backend.find("Text", "testId", "title0").has_value(); }));
        out.mountMs = millisSince(began);
        out.mountLoads = gLoads - loadsBefore;
        out.widgets = backend.all("Text").size() + backend.all("Button").size();
        out.loadedBytes = gLoadedBytes - bytesBefore;
    }
    source.close();

    // One load of every screen's text against the bundle's catalog, as the shell does, through the loader itself.
    ui::Catalog const catalog = source.catalog();
    began = Clock::now();
    for (auto const& text : texts) {
        auto const loaded = realLoad(text, ui::LoadOptions{.catalog = catalog});
        REQUIRE(loaded.has_value());
    }
    out.loadAllMs = millisSince(began);
    return out;
}

constexpr std::array<std::size_t, 3> kScreens{1, 10, 40};

}  // namespace

TEST_CASE("startup benchmark: documents loaded before the first frame", "[.benchmark][startup]") {
    std::println(
        "\nA local source and the recording backend: build the screens, register them, open the bundle, mount the "
        "first screen\n\n"
        "| screens | loads | loads per screen | first frame ms | one load of every screen ms | loading share |\n"
        "|---:|---:|---:|---:|---:|---:|");
    for (std::size_t const screens : kScreens) {
        static_cast<void>(startup(screens));  // warm-up: code, allocator and caches
        std::vector<double> authors;
        std::vector<double> registries;
        std::vector<double> opens;
        std::vector<double> mounts;
        std::vector<double> totals;
        std::vector<double> loadAlls;
        std::vector<double> shares;
        Startup last;
        int const runs = screens >= 40 ? 7 : 15;
        for (int run = 0; run < runs; ++run) {
            last = startup(screens);
            authors.push_back(last.authorMs);
            registries.push_back(last.registryMs);
            opens.push_back(last.openMs);
            mounts.push_back(last.mountMs);
            double const total = last.authorMs + last.registryMs + last.openMs + last.mountMs;
            totals.push_back(total);
            loadAlls.push_back(last.loadAllMs);
            auto const loads =
                static_cast<double>(last.authorLoads + last.registryLoads + last.openLoads + last.mountLoads);
            shares.push_back(loads / static_cast<double>(screens) * last.loadAllMs / total);
        }
        auto const loads = last.authorLoads + last.registryLoads + last.openLoads + last.mountLoads;
        // Registration loads every screen once; the mount may load none, taking the registry's loads. A count of zero
        // at registration means the wrap did not take (a call resolved inside the defining object, or a changed
        // signature), and every count below would be silently low; a low count reads as an improvement, so it must
        // stop the run instead.
        REQUIRE(last.authorLoads >= screens);
        std::println("| {} | {} | {:.2f} | {:.2f} | {:.2f} | {:.1f}% |", screens, loads,
                     static_cast<double>(loads) / static_cast<double>(screens), morph::bench::summarize(totals).median,
                     morph::bench::summarize(loadAlls).median, morph::bench::summarize(shares).median * 100);
        std::println("  by phase: author {}, registry {}, open {}, mount {}", last.authorLoads, last.registryLoads,
                     last.openLoads, last.mountLoads);
        static_cast<void>(std::fflush(stdout));

        morph::bench::Case bench{"startup", "a local source to the first frame"};
        bench.param("screens", screens);
        bench.count("document loads before the first frame", static_cast<double>(loads));
        bench.count("document loads when building the screens", static_cast<double>(last.authorLoads));
        bench.count("document loads when registering the screens", static_cast<double>(last.registryLoads));
        bench.count("document loads when opening the source", static_cast<double>(last.openLoads));
        bench.count("document loads when mounting the shell", static_cast<double>(last.mountLoads));
        bench.size("bundle text", static_cast<double>(last.bundleBytes));
        bench.size("text loaded before the first frame", static_cast<double>(last.loadedBytes));
        bench.count("widgets on the first screen", static_cast<double>(last.widgets));
        bench.time("first frame", totals);
        bench.time("build the screens", authors);
        bench.time("register the screens", registries);
        bench.time("open the source", opens);
        bench.time("mount the shell", mounts);
        bench.time("one load of every screen", loadAlls);
        bench.time("loading share of the first frame", shares, "ratio");
    }
}
