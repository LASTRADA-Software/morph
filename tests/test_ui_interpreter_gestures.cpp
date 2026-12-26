// SPDX-License-Identifier: Apache-2.0

// Presses, typed texts, passing time and answers in random order on a screen that lists, writes and refetches rows of
// a small server: what is pending is what is unanswered, and once all is answered the screen shows the server's rows.

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
#include <map>
#include <morph/reactive/runtime.hpp>
#include <morph/testing/owner_probe_recorder.hpp>
#include <morph/ui/interpreter.hpp>
#include <morph/ui/value.hpp>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include "ui_interpreter_support.hpp"

namespace {

using morph::ui::testing::Harness;
using morph::ui::testing::readJson;

constexpr std::string_view kScreen = R"({
  "vocab": "ui/1", "id": "s",
  "models": { "sample": { "type": "Lims_SampleModel" }, "own": { "type": "Lims_SampleModel", "instance": "private" } },
  "state": { "draft": { "init": "" }, "on": { "type": "bool", "init": true }, "picked": { "type": "int?" },
             "seen": { "type": "int", "init": 0 }, "log": { "init": "" } },
  "let": { "shown": { "filter": { "query": "rows" }, "as": "r",
                      "where": { "fn": "or", "args": [ { "fn": "eq", "args": [ { "ref": "draft" }, "" ] },
                                                       { "fn": "eq", "args": [ { "ref": "r.name" }, { "ref": "draft" } ] } ] } } },
  "queries": {
    "rows": { "model": "sample", "action": "Lims_Rows", "when": { "ref": "on" } },
    "facts": { "model": "own", "action": "Lims_Facts", "body": { "obj": { "of": { "ref": "picked" }, "draft": { "ref": "draft" } } },
               "when": { "fn": "engaged", "args": [ { "ref": "picked" } ] }, "debounce": 200, "refreshEvery": 5000 } },
  "mutations": {
    "edit": { "model": "sample", "action": "Lims_Edit", "concurrency": "parallel",
              "optimistic": { "query": "rows", "key": { "ref": "body.id" }, "with": { "obj": { "name": { "ref": "body.name" } } } },
              "onError": { "set": "log", "value": { "error": "edit" } } },
    "rename": { "model": "sample", "action": "Lims_Edit", "concurrency": "serial",
                "optimistic": { "query": "rows", "key": { "ref": "body.id" }, "with": { "obj": { "name": { "ref": "body.name" } } } } },
    "add": { "model": "sample", "action": "Lims_Add", "concurrency": "exclusive", "onSuccess": { "refetch": "rows" } },
    "drop": { "model": "sample", "action": "Lims_Drop", "concurrency": "latest", "onSuccess": { "refetch": "rows" } } },
  "watch": [ { "on": { "ref": "picked" }, "source": "user", "do": { "set": "seen", "value": { "fn": "add", "args": [ { "ref": "seen" }, 1 ] } } } ],
  "view": { "kind": "column", "children": [
    { "kind": "textInput", "testId": "draft", "commitOn": "change", "value": { "ref": "draft" },
      "onChange": { "set": "draft", "value": { "ref": "event" } } },
    { "kind": "button", "label": "refetch", "onClick": { "refetch": "rows" } },
    { "kind": "button", "label": "toggle", "onClick": { "set": "on", "value": { "fn": "not", "args": [ { "ref": "on" } ] } } },
    { "kind": "button", "label": "none", "onClick": { "set": "picked", "value": null } },
    { "kind": "button", "label": "add", "enabled": { "fn": "not", "args": [ { "pending": "add" } ] }, "onClick": { "run": "add", "body": { "obj": { "name": { "ref": "draft" } } } } },
    { "kind": "button", "label": "ask", "onClick": { "open": "sure" } },
    { "kind": "dialog", "id": "sure", "title": "Sure?", "onDismiss": { "set": "log", "value": "dismissed" },
      "children": [ { "kind": "button", "label": "drop first", "onClick": [ { "run": "drop", "body": { "obj": { "id": 1 } } }, { "close": "sure" } ] },
                    { "kind": "button", "label": "keep", "onClick": { "close": "sure" } } ] },
    { "kind": "boundary", "loading": [ { "kind": "busy", "active": true } ],
      "error": [ { "kind": "button", "label": "retry", "onClick": [ { "retry": true } ] } ],
      "children": [ { "kind": "forEach", "rows": { "ref": "shown" }, "key": { "row": "id" }, "children": [
        { "kind": "row", "children": [
          { "kind": "button", "label": "edit", "onClick": { "run": "edit", "body": { "obj": { "id": { "row": "id" }, "name": { "ref": "draft" } } } } },
          { "kind": "button", "label": "rename", "onClick": { "run": "rename", "body": { "obj": { "id": { "row": "id" }, "name": "x" } } } },
          { "kind": "button", "label": "pick", "onClick": { "set": "picked", "value": { "row": "id" } } } ] } ] } ] },
    { "kind": "text", "text": { "query": "facts" }, "visible": { "fn": "engaged", "args": [ { "ref": "picked" } ] } }
  ] } })";

// The rows, and what each action does to them when it is answered.
class Server {
public:
    std::string answer(std::string_view action, std::string const& body) {
        auto const parsed = morph::ui::parseJson(body.empty() ? "{}" : body);
        REQUIRE(parsed.has_value());
        auto const sent = morph::ui::valueFromJson(*parsed);
        REQUIRE(sent.has_value());
        morph::ui::Value const* const named = sent->field("name");
        std::string const name = named != nullptr && named->asString() != nullptr ? *named->asString() : "";
        if (action == "Lims_Edit") {
            if (auto const found = _rows.find(*sent->field("id")->asInt()); found != _rows.end()) {
                found->second = name;
            }
        } else if (action == "Lims_Add") {
            _rows.emplace(++_last, name);
        } else if (action == "Lims_Drop") {
            if (!_rows.empty()) {
                _rows.erase(_rows.begin());
            }
        } else if (action == "Lims_Rows") {
            return rows();
        } else {
            return R"({"facts":)" + body + "}";
        }
        return "null";
    }

    [[nodiscard]] std::string rows() const {
        std::string out = "[";
        for (auto const& [id, name] : _rows) {
            out += std::format(R"({}{{"id":{},"name":"{}"}})", out.size() == 1 ? "" : ",", id, name);
        }
        return out + "]";
    }

private:
    std::map<std::int64_t, std::string> _rows{{1, "a"}, {2, "b"}, {3, "x"}};
    std::int64_t _last = 3;
};

std::vector<std::size_t> open(Harness const& h) {
    std::vector<std::size_t> out;
    for (std::size_t at = 0; at < h.dispatcher.calls.size(); ++at) {
        if (!h.dispatcher.calls.at(at).answered) {
            out.push_back(at);
        }
    }
    return out;
}

std::vector<int> buttons(Harness const& h) {
    std::vector<int> out;
    std::ranges::copy_if(h.backend.all("Button"), std::back_inserter(out), [&](int widget) {
        return h.backend.prop(widget, "visible") != "false" && h.backend.prop(widget, "enabled") != "false";
    });
    return out;
}

}  // namespace

// Mutation: settle a refused write as a taken one, and the row keeps the name the server refused.
TEST_CASE(
    "interpreter gestures: whatever is pressed, typed and answered in between, the rows end as the server has them",
    "[ui][interpreter][gestures]") {
    std::uint32_t const seed = GENERATE(Catch::Generators::range(1U, 25U));
    CAPTURE(seed);
    Harness h;
    morph::testing::OwnerProbeRecorder const probe{h.owner.coreExecutor()};
    Server server;
    auto const screen = h.mount(kScreen);
    // NOLINTNEXTLINE(cert-msc32-c,cert-msc51-cpp,bugprone-random-generator-seed): the same presses on every run.
    std::mt19937 random{seed};
    auto const below = [&random](std::size_t count) { return random() % count; };
    // What the server made of a call, which may be on its way for a while: other calls are served in between.
    std::map<std::size_t, std::string> made;
    auto const serve = [&](std::size_t index) {
        auto const& call = h.dispatcher.calls.at(index);
        if (!made.contains(index)) {
            made.emplace(index, server.answer(call.action, call.body));
        }
    };
    auto const answer = [&](std::size_t index) {
        serve(index);
        h.reply(index, made.at(index));
    };
    auto const answerAll = [&] {
        for (int round = 0; round < 200 && !open(h).empty(); ++round) {
            answer(open(h).front());
        }
        REQUIRE(open(h).empty());
    };
    std::string done;
    for (int step = 0; step < 120; ++step) {
        std::size_t const what = below(10);
        std::vector<std::size_t> const waiting = open(h);
        if (what < 4) {
            std::vector<int> const offered = buttons(h);
            int const button = offered.at(below(offered.size()));
            done += "press " + h.backend.prop(button, "label") + "\n";
            h.backend.click(button);
        } else if (what < 7 && !waiting.empty()) {
            std::size_t const index = waiting.at(below(waiting.size()));
            done += "answer " + h.dispatcher.calls.at(index).action + "\n";
            answer(index);
        } else if (what == 7 && !waiting.empty()) {
            std::size_t const index = waiting.at(below(waiting.size()));
            if (made.contains(index) || below(2) == 0) {
                done += "serve " + h.dispatcher.calls.at(index).action + "\n";
                serve(index);
            } else {
                done += "fail " + h.dispatcher.calls.at(index).action + "\n";
                h.fail(index);
            }
        } else if (what == 8) {
            constexpr std::array<std::string_view, 4> kTexts{"", "a", "x", "new"};
            std::string const text{kTexts.at(below(kTexts.size()))};
            done += "type " + text + "\n";
            h.backend.edit(h.byTestId("TextInput", "draft"), text);
        } else {
            auto const time = std::chrono::milliseconds{100 * (1 + below(20))};
            done += std::format("wait {}\n", time);
            h.advance(time);
        }
        h.settle();
        INFO(done);
        REQUIRE(probe.count(morph::reactive::detail::site::kEffectThrew) == 0);
        bool const edits = std::ranges::any_of(
            open(h), [&](std::size_t index) { return h.dispatcher.calls.at(index).action == "Lims_Edit"; });
        REQUIRE((readJson(*screen, R"({"fn":"or","args":[{"pending":"edit"},{"pending":"rename"}]})") == "true") ==
                edits);
        if (step % 8 == 7) {
            done += "answer all\n";
            answerAll();
            INFO(done);
            // With nothing on its way, what is shown is what the server has, unless the last question failed or is
            // off.
            if (readJson(*screen, R"({"error":"rows"})") == "null" && readJson(*screen, R"({"ref":"on"})") == "true") {
                REQUIRE(readJson(*screen, R"({"query":"rows"})") == server.rows());
            }
        }
    }
    INFO(done);
    if (readJson(*screen, R"({"ref":"on"})") == "false") {
        h.backend.click(h.find("Button", "label", "toggle"));
        h.settle();
    }
    h.backend.click(h.find("Button", "label", "none"));
    h.settle();
    answerAll();
    if (readJson(*screen, R"({"error":"rows"})") != "null") {
        // The latest question about the rows failed, and is asked again only when the user asks.
        h.backend.click(h.find("Button", "label", "refetch"));
        h.settle();
        answerAll();
    }
    CHECK(readJson(*screen, R"({"query":"rows"})") == server.rows());
    for (std::string_view const mutation : {"edit", "rename", "add", "drop"}) {
        CHECK(readJson(*screen, R"({"pending":")" + std::string{mutation} + "\"}") == "false");
    }
}
