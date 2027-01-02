// SPDX-License-Identifier: Apache-2.0

// How much stack a document nested to `kMaxJsonDepth` takes in each pass over it. The bound is checked before the
// parser runs so that no later pass, each of which calls itself once a level or more, overflows a thread's stack; the
// smallest stack a pass is made on is 1 MB, a Windows thread's. A server checks a stored page on such a thread.

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <format>
#include <functional>
#include <memory>
#include <morph/session/session.hpp>
#include <morph/ui/author.hpp>
#include <morph/ui/custom_screens.hpp>
#include <morph/ui/document.hpp>
#include <morph/ui/json_patch.hpp>
#include <morph/ui/json_source.hpp>
#include <morph/ui/value.hpp>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ui_custom_screens_support.hpp"
#include "ui_interpreter_support.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#else
#include <pthread.h>
#endif

namespace ui = morph::ui;

namespace {

constexpr std::size_t kStack = std::size_t{1} << 20U;
constexpr std::size_t kRoomy = std::size_t{16} << 20U;

// A sanitizer makes every stack frame larger, so the figure of an instrumented build is no delivered program's. There
// the passes only have to end within the roomy stack.
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
constexpr bool kInstrumented = true;
#elifdef __has_feature
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(undefined_behavior_sanitizer)
constexpr bool kInstrumented = true;
#else
constexpr bool kInstrumented = false;
#endif
#else
constexpr bool kInstrumented = false;
#endif
constexpr std::size_t kMost = kInstrumented ? kRoomy : kStack;

// Runs @p body on a thread with a stack of 16 MB and answers how many bytes of it were used: a pass that takes more
// than it may is reported, where a small stack would end the process.
std::size_t stackUsed(std::function<void()> const& body) {
    std::size_t used = 0;
#ifdef _WIN32
    struct Job {
        std::function<void()> const* body;
        std::size_t* used;
    } job{.body = &body, .used = &used};
    auto const run = [](void* given) -> DWORD {
        auto const& mine = *static_cast<Job*>(given);
        (*mine.body)();
        // A stack's pages are committed as they are first touched and stay so: the lowest one is how deep it went.
        ULONG_PTR low = 0;
        ULONG_PTR high = 0;
        GetCurrentThreadStackLimits(&low, &high);
        MEMORY_BASIC_INFORMATION page{};
        for (ULONG_PTR at = low; at < high; at += page.RegionSize) {
            // NOLINTNEXTLINE(performance-no-int-to-ptr,*-reinterpret-cast): the system names the stack's ends as numbers
            if (VirtualQuery(reinterpret_cast<void const*>(at), &page, sizeof(page)) == 0) {
                break;
            }
            if (page.State == MEM_COMMIT && (page.Protect & PAGE_GUARD) == 0) {
                *mine.used = static_cast<std::size_t>(high - at);
                break;
            }
        }
        return 0;
    };
    auto* const thread = CreateThread(nullptr, kRoomy, run, &job, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    REQUIRE(thread != nullptr);
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
#else
    constexpr unsigned char kPaint = 0xA5;
    constexpr std::size_t kPage = 65536;
    std::vector<unsigned char> memory(kRoomy + kPage, kPaint);
    void* base = memory.data();
    std::size_t space = memory.size();
    REQUIRE(std::align(kPage, kRoomy, base, space) != nullptr);
    pthread_attr_t attributes{};
    REQUIRE(pthread_attr_init(&attributes) == 0);
    REQUIRE(pthread_attr_setstack(&attributes, base, kRoomy) == 0);
    pthread_t thread{};
    auto const run = [](void* given) -> void* {
        (*static_cast<std::function<void()> const*>(given))();
        return nullptr;
    };
    REQUIRE(pthread_create(&thread, &attributes, run,
                           const_cast<void*>(static_cast<void const*>(&body))) == 0);  // NOLINT(*-const-cast)
    REQUIRE(pthread_join(thread, nullptr) == 0);
    pthread_attr_destroy(&attributes);
    std::span<unsigned char const> const stack{static_cast<unsigned char const*>(base), kRoomy};
    // Whole blocks at a time: byte by byte takes a good part of a second in a debug build.
    std::array<unsigned char, 4096> clean{};
    clean.fill(kPaint);
    std::size_t low = 0;
    while (low < stack.size() && std::memcmp(stack.subspan(low).data(), clean.data(), clean.size()) == 0) {
        low += clean.size();
    }
    used = stack.size() - low;
#endif
    return used;
}

// Something that nests: what stands before and after what it holds, how many levels it adds, and how many its other
// keys go deeper than what it holds.
struct Nest {
    std::string_view name;
    std::string_view before;
    std::string_view after;
    std::size_t levels = 2;
    std::size_t beside = 0;
};

// Every node kind that holds nodes, with what it needs to load and to show what it holds.
constexpr std::array kContainers = std::to_array<Nest>({
    {.name = "column", .before = R"({"kind":"column","children":[)", .after = "]}"},
    {.name = "row", .before = R"({"kind":"row","children":[)", .after = "]}"},
    {.name = "grid", .before = R"({"kind":"grid","columns":1,"children":[)", .after = "]}"},
    {.name = "group", .before = R"({"kind":"group","label":"g","children":[)", .after = "]}"},
    {.name = "panel", .before = R"({"kind":"panel","title":"p","children":[)", .after = "]}"},
    {.name = "scroll", .before = R"({"kind":"scroll","children":[)", .after = "]}"},
    {.name = "collapsible", .before = R"({"kind":"collapsible","title":"c","open":true,"children":[)", .after = "]}"},
    {.name = "splitter", .before = R"({"kind":"splitter","children":[{"kind":"spacer"},)", .after = "]}"},
    {.name = "dropZone", .before = R"({"kind":"dropZone","onDrop":[],"children":[)", .after = "]}"},
    {.name = "actionBar", .before = R"({"kind":"actionBar","children":[)", .after = "]}"},
    {.name = "localeScope", .before = R"({"kind":"localeScope","locale":"en","children":[)", .after = "]}"},
    {.name = "boundary", .before = R"({"kind":"boundary","children":[)", .after = "]}"},
    {.name = "dialog", .before = R"({"kind":"dialog","open":true,"title":"d","children":[)", .after = "]}"},
    {.name = "drawer", .before = R"({"kind":"drawer","open":true,"title":"d","children":[)", .after = "]}"},
    {.name = "forEach", .before = R"({"kind":"forEach","rows":{"lit":[1]},"children":[)", .after = "]}"},
    {.name = "tree",
     .before = R"({"kind":"tree","rows":{"ref":"one"},"key":{"row":"id"},"children":[)",
     .after = "]}"},
    {.name = "switch",
     .before = R"({"kind":"switch","on":1,"cases":[{"when":1,"children":[)",
     .after = "]}]}",
     .levels = 4},
    {.name = "switch default", .before = R"({"kind":"switch","on":1,"default":[)", .after = "]}"},
    {.name = "tabs",
     .before = R"({"kind":"tabs","tabs":[{"id":"t","label":"t","children":[)",
     .after = "]}]}",
     .levels = 4},
    {.name = "table",
     .before =
         R"({"kind":"table","rows":{"lit":[{"id":1}]},"key":{"row":"id"},"columns":[{"id":"c","label":"c","cell":[)",
     .after = "]}]}",
     .levels = 4},
});

// What nests inside an expression.
constexpr std::array kExpressions = std::to_array<Nest>({
    {.name = "if", .before = R"({"if":[true,)", .after = ",null]}"},
    {.name = "obj", .before = R"({"obj":{"a":)", .after = "}}"},
    {.name = "list", .before = R"({"list":[)", .after = "]}"},
    {.name = "fn", .before = R"({"fn":"coalesce","args":[)", .after = "]}"},
    {.name = "map", .before = R"({"map":{"ref":"one"},"as":"x","to":)", .after = "}", .levels = 1, .beside = 1},
});

// @p inside in as many of @p nest as fit when it stands at level @p level, and what is left in @p rest.
std::string nestedIn(Nest const& nest, Nest const& rest, std::string inside, std::size_t level) {
    for (; level + nest.levels <= ui::kMaxJsonDepth; level += nest.levels) {
        inside = std::format("{}{}{}", nest.before, inside, nest.after);
    }
    for (; level + rest.levels <= ui::kMaxJsonDepth; level += rest.levels) {
        inside = std::format("{}{}{}", rest.before, inside, rest.after);
    }
    return inside;
}

std::string screen(std::string_view more, std::string_view view) {
    return R"({"vocab":"ui/1","id":"custom:deep",)" + std::string{more} + R"("view":)" + std::string{view} + "}";
}

// A screen that nests to the bound through parts alone, each placing the next: @p view is a part's view, with the next
// part's name for `{}`, and @p levels what it and its place count. The text itself nests a few levels.
std::string deepParts(std::string_view view, std::size_t levels) {
    std::string parts;
    std::size_t count = 0;
    // The document, the screen's place and the text are four levels.
    for (std::size_t level = 4; level + levels <= ui::kMaxPlacedDepth; level += levels) {
        std::string const next = "p" + std::to_string(count + 1);
        parts += std::format(R"("p{}":{{"view":{}}},)", count, std::vformat(view, std::make_format_args(next)));
        ++count;
    }
    parts += std::format(R"("p{}":{{"view":{{"kind":"text","text":"deep"}}}})", count);
    return screen(R"("parts":{)" + parts + "},", R"({"kind":"place","part":"p0"})");
}

std::vector<std::pair<std::string, std::string>> deepDocuments() {
    std::vector<std::pair<std::string, std::string>> documents{
        {"parts", deepParts(R"({{"kind":"column","children":[{{"kind":"place","part":"{}"}}]}})", 4)},
        {"parts places", deepParts(R"({{"kind":"place","part":"{}"}})", 2)},
        {"parts columned", deepParts(R"({{"kind":"place","part":"{}","testId":"t"}})", 4)},
    };
    for (Nest const& nest : kContainers) {
        // The document's own object is a level, and so is the text.
        documents.emplace_back(nest.name,
                               screen(R"("state":{"one":{"init":{"lit":[{"id":1}]}}},)",
                                      nestedIn(nest, kContainers.front(), R"({"kind":"text","text":"deep"})", 2)));
    }
    for (Nest const& nest : kExpressions) {
        // The document and its `let` are two levels; a constant is none.
        documents.emplace_back(nest.name, screen(R"("state":{"one":{"init":{"lit":[1]}}},"let":{"deep":)" +
                                                     nestedIn(nest, kExpressions.at(1), "1", 2 + nest.beside) + "},",
                                                 R"({"kind":"text","text":"t","visible":
                                                     {"fn":"engaged","args":[{"ref":"deep"}]}})"));
    }
    Nest const command{.name = "commands", .before = R"({"if":[true,[)", .after = "]]}", .levels = 3};
    documents.emplace_back(command.name,
                           screen(R"("state":{"n":{"init":0}},)",
                                  R"({"kind":"button","label":"run","onClick":[)" +
                                      nestedIn(command, command, R"({"set":"n","value":{"lit":1}})", 5) + "]}"));
    Nest const entry{.name = "menu", .before = R"({"label":"m","items":[)", .after = "]}"};
    documents.emplace_back(
        entry.name,
        screen(R"("state":{"n":{"init":0}},)",
               R"({"kind":"menu","items":[)" +
                   nestedIn(entry, entry, R"({"label":"e","onClick":[{"set":"n","value":1}]})", 6) + "]}"));
    return documents;
}

}  // namespace

// Mutation: raise `kMaxJsonDepth` until a pass takes more than 1 MB (the figure is in the failure).
TEST_CASE("document depth: every pass over a document at the bound fits a stack of 1 MB", "[ui][depth]") {
    std::string table;
    std::size_t most = 0;
    for (auto const& [name, text] : deepDocuments()) {
        CAPTURE(name);
        bool const inParts = name.starts_with("parts");
        REQUIRE((inParts || ui::detail::nestingOf(text).deepest == ui::kMaxJsonDepth));
        auto const measure = [&](std::string_view pass, std::function<void()> const& body) {
            std::size_t const used = stackUsed(body);
            most = std::max(most, used);
            table += std::format("{} {} {} kB\n", name, pass, used / 1024);
        };
        measure("nothing", [] {});
        measure("parse, write, copy", [&] {
            auto parsed = ui::parseJson(text);
            if (parsed) {
                // NOLINTNEXTLINE(performance-unnecessary-copy-initialization): the copy is what is measured.
                ui::Json const copy = *parsed;
                static_cast<void>(glz::write_json(copy));
            }
        });
        measure("pretty", [&] { static_cast<void>(ui::prettyJson(text)); });
        measure("patch", [&] {
            auto parsed = ui::parseJson(text);
            auto const patch = ui::parseJson(R"([{"op":"copy","from":"/view","path":"/extra"}])");
            if (parsed && patch) {
                ui::Json const before = *parsed;
                if (auto const after = ui::applyJsonPatch(std::move(*parsed), *patch)) {
                    static_cast<void>(ui::diffJson(before, *after));
                }
            }
        });
        std::optional<std::string> refused;
        measure("load", [&] {
            auto const loaded = ui::loadDocumentText(text, ui::LoadOptions{});
            if (!loaded) {
                refused = loaded.error().message();
            }
        });
        INFO(refused.value_or(""));
        CHECK_FALSE(refused.has_value());
        measure("check as a stored page", [&] {
            auto const bundle = screens_test::bundle();
            uiservice::RuleAuthorizer const authorizer;
            morph::session::Context alice;
            alice.principal = "alice";
            static_cast<void>(ui::checkCustomScreen(*bundle, alice, authorizer, "lims.base", text, "custom:deep", {}));
        });
        measure("mount and unmount", [&] {
            ui::testing::Harness h;
            auto const loaded = ui::loadDocumentText(text, ui::LoadOptions{.catalog = h.catalog});
            if (loaded) {
                auto const screen = h.interpreter.mount(std::make_shared<ui::Document const>(*loaded), {}, h.backend);
                h.settle();
                for (int const button : h.backend.all("Button")) {
                    h.backend.click(button);
                    h.settle();
                }
            }
        });
    }
    INFO(table);
    CHECK(most <= kMost);
    // NOLINTNEXTLINE(concurrency-mt-unsafe): read once, on the test's own thread.
    if (std::getenv("MORPH_SHOW_DEPTH") != nullptr) {
        WARN(table);
    }
}
