// SPDX-License-Identifier: Apache-2.0

#include <catch2/catch_test_macros.hpp>
#include <expected>
#include <glaze/glaze.hpp>
#include <morph/ui/author.hpp>
#include <morph/ui/image_regions.hpp>
#include <morph/ui/interpreter.hpp>
#include <morph/ui/testing/recording_backend.hpp>
#include <morph/ui/view.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ui_interpreter_support.hpp"

namespace ui = morph::ui;
using ui::testing::Harness;
using ui::testing::readJson;

namespace {

/// A screen with one image per reference in @p refs, each with the same regions.
std::string screenOf(std::vector<std::string> const& refs, std::string_view extra = {}) {
    std::string nodes;
    for (std::size_t index = 0; index < refs.size(); ++index) {
        nodes += std::string{index == 0 ? "" : ","} + R"({"kind": "image", "testId": "page)" + std::to_string(index) +
                 R"(", "file": ")" + refs.at(index) + R"(", "alt": "Page )" + std::to_string(index) + R"(" )" +
                 std::string{extra} + "}";
    }
    return R"({"vocab": "ui/1", "id": "viewer", "state": { "seen": { "init": "none" }, "clicked": { "init": 0 } },
      "view": { "kind": "column", "children": [)" +
           nodes + R"(, { "kind": "text", "testId": "seen", "text": { "ref": "seen" } }] } })";
}

constexpr char const* kRegions =
    R"(, "regions": { "lit": [ { "id": "a", "x": 0, "y": 0, "width": 10, "height": 10, "label": "Alpha" },
                              { "id": "b", "x": 5, "y": 5, "width": 10, "height": 10 } ] },
        "selectedRegion": "b",
        "onRegion": [ { "set": "seen", "value": { "ref": "event" } } ],
        "onClick": [ { "set": "clicked", "value": 1 } ])";

void answer(Harness& h, std::size_t index, std::string bytes = "PNG", std::string type = "image/png") {
    h.host.fetches.at(index).second(
        ui::InlineFile{.name = "p", .mediaType = std::move(type), .bytes = std::move(bytes)});
    h.settle();
}

}  // namespace

TEST_CASE("image: a region is hit by the topmost one that holds the point, and an edge belongs to its start",
          "[ui][image]") {
    std::vector<ui::ImageRegion> const regions{
        {.id = "a", .x = 0, .y = 0, .width = 10, .height = 10},
        {.id = "b", .x = 5, .y = 5, .width = 10, .height = 10},
    };
    CHECK(ui::imageRegionAt(regions, 1, 1) == 0);
    CHECK(ui::imageRegionAt(regions, 7, 7) == 1);  // both hold it; the later one lies over
    CHECK(ui::imageRegionAt(regions, 12, 12) == 1);
    CHECK(ui::imageRegionAt(regions, 5, 5) == 1);
    CHECK(ui::imageRegionAt(regions, 0, 0) == 0);
    CHECK_FALSE(ui::imageRegionAt(regions, 10, 0).has_value());  // the right edge is out
    CHECK_FALSE(ui::imageRegionAt(regions, 0, 10).has_value());
    CHECK_FALSE(ui::imageRegionAt(regions, 20, 20).has_value());
    CHECK_FALSE(ui::imageRegionAt(regions, -1, 1).has_value());
    CHECK_FALSE(ui::imageRegionAt({}, 1, 1).has_value());
}

TEST_CASE("image: the loader refuses what has no picture to show or no meaning", "[ui][image]") {
    auto const load = [](std::string_view keys) {
        return ui::loadDocumentText(R"({"vocab": "ui/1", "id": "t", "view": {"kind": "image", )" + std::string{keys} +
                                    "}}");
    };
    CHECK(load(R"("file": "file:1", "alt": "x")").has_value());
    CHECK(load(R"("file": "file:1", "alt": "")").has_value());  // decorative
    CHECK(load(R"("file": "file:1", "alt": "x", "fit": "width", "scale": {"lit": {"num": 3, "den": 2, "dp": 1}})")
              .has_value());
    // A computed scale beside a fit that gives it no size is judged when it is lowered.
    CHECK(load(R"("file": "file:1", "alt": "x", "scale": {"if": [true, 2, 3]})").has_value());

    auto const noFile = load(R"("alt": "x")");
    REQUIRE_FALSE(noFile.has_value());
    CHECK(noFile.error().reason.contains("file"));
    auto const noAlt = load(R"("file": "file:1")");
    REQUIRE_FALSE(noAlt.has_value());
    CHECK(noAlt.error().reason.contains("alt"));

    CHECK(load(R"("file": "f", "alt": "x", "fit": "stretch")").error().path == "/view/fit");
    CHECK(load(R"("file": "f", "alt": "x", "from": "inline")").error().path == "/view/from");
    CHECK(load(R"("file": "f", "alt": "x", "type": "image/png")").error().path == "/view/type");
    CHECK(load(R"("file": "f", "alt": "x", "from": "bytes", "type": "image/png")").has_value());

    // A scale multiplies the size `width` or `none` gives, so beside `contain`, `cover` or no fit it means nothing.
    CHECK(load(R"("file": "f", "alt": "x", "scale": 2)").error().path == "/view/scale");
    CHECK(load(R"("file": "f", "alt": "x", "fit": "contain", "scale": 2)").error().path == "/view/scale");
    CHECK(load(R"("file": "f", "alt": "x", "fit": "cover", "scale": 2)").error().path == "/view/scale");
    CHECK(load(R"("file": "f", "alt": "x", "fit": "none", "scale": 0)").error().path == "/view/scale");
    CHECK(load(R"("file": "f", "alt": "x", "fit": "none", "scale": "big")").error().path == "/view/scale");

    std::string const region = R"("file": "f", "alt": "x", "regions": {"lit": [{"id": "a", "x": 0, "y": 0, )";
    CHECK(load(region + R"("width": 4, "height": 4}]})").has_value());
    CHECK(load(region + R"("width": 0, "height": 4}]})").error().path == "/view/regions");
    CHECK(load(region + R"("width": 4, "height": -1}]})").error().path == "/view/regions");
    CHECK(load(region + R"("width": 4}]})").error().path == "/view/regions");
    CHECK(load(R"("file": "f", "alt": "x", "regions": {"lit": [{"x": 0, "y": 0, "width": 4, "height": 4}]})")
              .error()
              .path == "/view/regions");
    CHECK(load(R"("file": "f", "alt": "x", "regions": {"lit": 4})").error().path == "/view/regions");
}

TEST_CASE("image: a reference is fetched through the host once, shown loading, then ready", "[ui][image]") {
    Harness h;
    auto const screen = h.mount(screenOf({"file:aaa"}));
    int const page = h.byTestId("Image", "page0");
    CHECK(h.backend.prop(page, "alt") == "Page 0");
    CHECK(h.backend.prop(page, "source") == "Loading");
    REQUIRE(h.host.fetches.size() == 1);
    CHECK(h.host.fetches.front().first == "file:aaa");
    answer(h, 0, "0123456789");
    CHECK(h.backend.prop(page, "source") == "Ready:image/png:10");
    CHECK(h.host.fetches.size() == 1);
    CHECK(h.diagnostics.empty());
}

TEST_CASE("image: two images of one reference share one fetch, and a reference is kept for the screen",
          "[ui][image]") {
    Harness h;
    auto const screen = h.mount(screenOf({"file:aaa", "file:aaa", "file:bbb"}));
    REQUIRE(h.host.fetches.size() == 2);
    answer(h, 0);
    CHECK(h.backend.prop(h.byTestId("Image", "page0"), "source") == "Ready:image/png:3");
    CHECK(h.backend.prop(h.byTestId("Image", "page1"), "source") == "Ready:image/png:3");
    CHECK(h.backend.prop(h.byTestId("Image", "page2"), "source") == "Loading");
}

TEST_CASE("image: at most four fetches run at once and the rest follow in document order", "[ui][image]") {
    Harness h;
    std::vector<std::string> refs;
    refs.reserve(7);
    for (int index = 0; index < 7; ++index) {
        refs.push_back("file:" + std::to_string(index));
    }
    auto const screen = h.mount(screenOf(refs));
    REQUIRE(h.host.fetches.size() == 4);
    for (std::size_t index = 0; index < 4; ++index) {
        CHECK(h.host.fetches.at(index).first == refs.at(index));
    }
    answer(h, 2);
    REQUIRE(h.host.fetches.size() == 5);
    CHECK(h.host.fetches.at(4).first == "file:4");
    answer(h, 0);
    answer(h, 1);
    REQUIRE(h.host.fetches.size() == 7);
    CHECK(h.host.fetches.at(5).first == "file:5");
    CHECK(h.host.fetches.at(6).first == "file:6");
    CHECK(h.backend.prop(h.byTestId("Image", "page6"), "source") == "Loading");
}

TEST_CASE("image: a failed fetch is shown failed and reported once", "[ui][image]") {
    Harness h;
    auto const screen = h.mount(screenOf({"file:aaa", "file:aaa"}));
    REQUIRE(h.host.fetches.size() == 1);
    h.host.fetches.front().second(std::unexpected(std::string{"not found"}));
    h.settle();
    CHECK(h.backend.prop(h.byTestId("Image", "page0"), "source") == "Failed:not found");
    CHECK(h.backend.prop(h.byTestId("Image", "page1"), "source") == "Failed:not found");
    REQUIRE(h.diagnostics.size() == 1);
    CHECK(h.diagnostics.front().reason == "image: not found");
}

TEST_CASE("image: a host that cannot fetch files fails the image", "[ui][image]") {
    Harness h;
    h.host.refuseTransfers = true;
    auto const screen = h.mount(screenOf({"file:aaa"}));
    CHECK(h.backend.prop(h.byTestId("Image", "page0"), "source") == "Failed:this client cannot fetch files");
    CHECK(h.diagnostics.size() == 1);
}

TEST_CASE("image: inline bytes are decoded under the cap and never fetched", "[ui][image]") {
    Harness h;
    auto const screen = h.mount(R"({"vocab": "ui/1", "id": "inline", "view": {"kind": "column", "children": [
      {"kind": "image", "testId": "b64", "from": "bytes", "type": "image/png", "alt": "a", "file": "AQID"},
      {"kind": "image", "testId": "list", "from": "bytes", "alt": "b", "file": {"lit": [1, 2, 3, 4]}},
      {"kind": "image", "testId": "bad", "from": "bytes", "alt": "c", "file": "!!!"},
      {"kind": "image", "testId": "wide", "from": "bytes", "alt": "d", "file": {"lit": [1, 256]}},
      {"kind": "image", "testId": "none", "file": null, "alt": "e"}] } })");
    CHECK(h.host.fetches.empty());
    CHECK(h.backend.prop(h.byTestId("Image", "b64"), "source") == "Ready:image/png:3");
    CHECK(h.backend.prop(h.byTestId("Image", "list"), "source") == "Ready::4");
    CHECK(h.backend.prop(h.byTestId("Image", "bad"), "source").starts_with("Failed:"));
    CHECK(h.backend.prop(h.byTestId("Image", "wide"), "source").starts_with("Failed:"));
    // A file that has not arrived is a picture still loading.
    CHECK(h.backend.prop(h.byTestId("Image", "none"), "source") == "Loading");
    CHECK(h.diagnostics.size() == 2);
}

TEST_CASE("image: bytes over the session's inline cap are refused without decoding", "[ui][image]") {
    Harness h;
    auto const screen = h.mount(R"({"vocab": "ui/1", "id": "cap", "view": {"kind": "image", "testId": "big",
      "from": "bytes", "alt": "a", "file": {"lit": [)" +
                                [] {
                                    std::string list;
                                    for (int index = 0; index < (1024 * 1024) + 1; ++index) {
                                        list += (index == 0 ? "1" : ",1");
                                    }
                                    return list;
                                }() +
                                R"(]}} })");
    CHECK(h.backend.prop(h.byTestId("Image", "big"), "source").contains("inline cap"));
}

TEST_CASE("image: a press reports the region it hits, else the click; a selected region and a scale are shown",
          "[ui][image]") {
    Harness h;
    auto const screen = h.mount(screenOf(
        {"file:aaa"}, std::string{R"(, "fit": "width", "scale": {"lit": {"num": 3, "den": 2, "dp": 1}})"} + kRegions));
    int const page = h.byTestId("Image", "page0");
    CHECK(h.backend.prop(page, "fit") == "Width");
    CHECK(h.backend.prop(page, "scale") == "1.5");
    CHECK(h.backend.prop(page, "selected") == "b");
    CHECK(h.backend.prop(page, "regions") == "[a@0,0,10,10:Alpha,b@5,5,10,10]");

    // Nothing is pressed until the picture has arrived.
    CHECK_FALSE(h.backend.pressImage(page, 1, 1).has_value());
    CHECK(h.text("seen") == "none");
    answer(h, 0);

    CHECK(h.backend.pressImage(page, 1, 1) == "a");
    h.settle();
    CHECK(h.text("seen") == "a");
    CHECK(h.backend.pressImage(page, 7, 7) == "b");
    h.settle();
    CHECK(h.text("seen") == "b");
    CHECK(readJson(*screen, R"({"ref": "clicked"})") == "0");
    CHECK_FALSE(h.backend.pressImage(page, 50, 50).has_value());
    h.settle();
    CHECK(readJson(*screen, R"({"ref": "clicked"})") == "1");

    h.backend.activateRegion(page, "a");
    h.settle();
    CHECK(h.text("seen") == "a");
    CHECK_THROWS_AS(h.backend.activateRegion(page, "zzz"), std::logic_error);
}

TEST_CASE("image: a computed scale or region that is not valid is reported once and left out", "[ui][image]") {
    Harness h;
    auto const screen = h.mount(R"({"vocab": "ui/1", "id": "bad", "state": { "s": { "init": 0 } },
      "view": {"kind": "column", "children": [
        {"kind": "image", "testId": "p", "file": "file:1", "alt": "p", "fit": "width", "scale": { "ref": "s" },
         "regions": { "list": [ { "obj": { "id": "a", "x": 0, "y": 0, "width": 4, "height": 4 } },
                                { "obj": { "id": "", "x": 0, "y": 0, "width": 4, "height": 4 } },
                                { "obj": { "id": "z", "x": 0, "y": 0, "width": 0, "height": 4 } } ] } } ] } })");
    int const page = h.byTestId("Image", "p");
    CHECK(h.backend.prop(page, "regions") == "[a@0,0,4,4]");
    std::size_t onScale = 0;
    std::size_t onRegions = 0;
    for (ui::Refusal const& refusal : h.diagnostics) {
        onScale += refusal.path.ends_with("/scale") ? 1U : 0U;
        onRegions += refusal.path.ends_with("/regions") ? 1U : 0U;
    }
    CHECK(onScale == 1);
    CHECK(onRegions == 1);
}

TEST_CASE("image: the author API writes an image node the loader accepts", "[ui][image]") {
    morph::ui::author::ImageOptions const options{.file = "file:1", .alt = "Page", .fit = "width", .scale = 2};
    auto const node = morph::ui::author::image(options);
    auto const written = glz::write_json(node.json());
    REQUIRE(written.has_value());
    auto const loaded = ui::loadDocumentText(R"({"vocab": "ui/1", "id": "a", "view": )" + *written + "}");
    CHECK(loaded.has_value());
}

TEST_CASE("image: a host that answers twice, or answers and then refuses, settles each fetch once", "[ui][image]") {
    std::vector<std::string> refs;
    refs.reserve(6);
    for (int index = 0; index < 6; ++index) {
        refs.push_back("file:" + std::to_string(index));
    }
    {
        Harness h;
        auto const screen = h.mount(screenOf(refs));
        REQUIRE(h.host.fetches.size() == 4);
        // The first fetch answers twice: the second answer frees no second slot, so the queue starts one more fetch
        // and not two. A counter that wrapped would start them all.
        answer(h, 0);
        answer(h, 0);
        CHECK(h.host.fetches.size() == 5);
        CHECK(h.backend.prop(h.byTestId("Image", "page0"), "source") == "Ready:image/png:3");
        answer(h, 1, "second");
        CHECK(h.host.fetches.size() == 6);
        CHECK(h.diagnostics.empty());
    }
    {
        Harness h;
        h.host.answerThenRefuse = true;
        auto const screen = h.mount(screenOf(refs));
        // Each fetch was answered before it said it could not: the answer stands, and nothing is reported.
        for (std::size_t index = 0; index < refs.size(); ++index) {
            CHECK(h.backend.prop(h.byTestId("Image", "page" + std::to_string(index)), "source") ==
                  "Ready:image/png:3");
        }
        CHECK(h.diagnostics.empty());
    }
}

TEST_CASE("image: a fetch is capped, and what no image shows any more is dropped", "[ui][image]") {
    Harness h;
    auto const screen = h.mount(R"({"vocab": "ui/1", "id": "swap", "state": { "which": { "init": "file:a" } },
      "view": { "kind": "column", "children": [
        { "kind": "image", "testId": "p", "file": { "ref": "which" }, "alt": "p" },
        { "kind": "button", "testId": "toB", "label": "b", "onClick": [ { "set": "which", "value": "file:b" } ] },
        { "kind": "button", "testId": "toA", "label": "a", "onClick": [ { "set": "which", "value": "file:a" } ] }] } })");
    REQUIRE(h.host.fetches.size() == 1);
    CHECK(h.host.fetchCaps.front() == ui::kMaxImageFileBytes);
    answer(h, 0);
    h.backend.click(h.byTestId("Button", "toB"));
    h.settle();
    REQUIRE(h.host.fetches.size() == 2);
    CHECK(h.host.fetches.back().first == "file:b");
    answer(h, 1, "bbbb");
    CHECK(h.backend.prop(h.byTestId("Image", "p"), "source") == "Ready:image/png:4");
    // Going back to the first reference fetches it again: nothing kept it once the image stopped showing it.
    h.backend.click(h.byTestId("Button", "toA"));
    h.settle();
    REQUIRE(h.host.fetches.size() == 3);
    CHECK(h.host.fetches.back().first == "file:a");
}

TEST_CASE("image: a source with no bytes has no size", "[ui][image]") {
    ui::ImageSource source;
    CHECK(source.size() == 0);
    source.bytes = std::make_shared<std::string const>("abcd");
    CHECK(source.size() == 4);
}

TEST_CASE("image: a fit other than contain is shown, with the scale a fit that multiplies is given", "[ui][image]") {
    Harness h;
    auto const screen = h.mount(R"({"vocab": "ui/1", "id": "fits", "view": {"kind": "column", "children": [
      {"kind": "image", "testId": "default", "file": "file:1", "alt": "a"},
      {"kind": "image", "testId": "contain", "file": "file:1", "alt": "a", "fit": "contain"},
      {"kind": "image", "testId": "cover", "file": "file:1", "alt": "a", "fit": "cover"},
      {"kind": "image", "testId": "width", "file": "file:1", "alt": "a", "fit": "width", "scale": 2},
      {"kind": "image", "testId": "none", "file": "file:1", "alt": "a", "fit": "none", "scale": 3}]}})");
    CHECK(h.backend.prop(h.byTestId("Image", "cover"), "fit") == "Cover");
    CHECK(h.backend.prop(h.byTestId("Image", "width"), "fit") == "Width");
    CHECK(h.backend.prop(h.byTestId("Image", "none"), "fit") == "None");
    CHECK(h.backend.prop(h.byTestId("Image", "none"), "scale") == "3");
    CHECK(h.diagnostics.empty());
}

TEST_CASE("image: a computed scale that is no number, or that its fit ignores, is reported and taken as 1",
          "[ui][image]") {
    Harness h;
    auto const screen = h.mount(R"({"vocab": "ui/1", "id": "scales", "state": {"text": {"init": "big"},
        "negative": {"init": -2}, "two": {"init": 2}}, "view": {"kind": "column", "children": [
      {"kind": "image", "testId": "text", "file": "file:1", "alt": "a", "fit": "none", "scale": {"ref": "text"}},
      {"kind": "image", "testId": "negative", "file": "file:1", "alt": "a", "fit": "width", "scale": {"ref": "negative"}},
      {"kind": "image", "testId": "ignored", "file": "file:1", "alt": "a", "fit": "cover", "scale": {"ref": "two"}},
      {"kind": "image", "testId": "fine", "file": "file:1", "alt": "a", "fit": "none", "scale": {"ref": "two"}}]}})");
    CHECK(h.backend.prop(h.byTestId("Image", "text"), "scale") == "1");
    CHECK(h.backend.prop(h.byTestId("Image", "negative"), "scale") == "1");
    CHECK(h.backend.prop(h.byTestId("Image", "ignored"), "scale") == "1");
    CHECK(h.backend.prop(h.byTestId("Image", "fine"), "scale") == "2");
    std::vector<std::string> reasons;
    for (ui::Refusal const& refusal : h.diagnostics) {
        if (refusal.path.ends_with("/scale")) {
            reasons.push_back(refusal.path + " " + refusal.reason);
        }
    }
    REQUIRE(reasons.size() == 3);
    CHECK(reasons.at(0) == "/view/children/0/scale an image's `scale` is a number above 0");
    CHECK(reasons.at(1) == "/view/children/1/scale an image's `scale` is a number above 0");
    CHECK(reasons.at(2).contains("multiplies the size"));
}

TEST_CASE("image: a region that lacks a part, or has one of the wrong kind, is left out and reported once",
          "[ui][image]") {
    Harness h;
    auto const screen = h.mount(R"({"vocab": "ui/1", "id": "regions", "view": {"kind": "column", "children": [
      {"kind": "image", "testId": "p", "file": "file:1", "alt": "p", "regions": {"list": [
        {"obj": {"id": "ok", "x": 1, "y": 2, "width": 3, "height": 4, "label": "Okay"}},
        {"obj": {"id": "half", "x": {"lit": {"num": 3, "den": 2, "dp": 1}}, "y": 0, "width": 2, "height": 2}},
        {"obj": {"x": 0, "y": 0, "width": 4, "height": 4}},
        {"obj": {"id": "id", "y": 0, "width": 4, "height": 4}},
        {"obj": {"id": "noY", "x": 0, "width": 4, "height": 4}},
        {"obj": {"id": "noWidth", "x": 0, "y": 0, "height": 4}},
        {"obj": {"id": "noHeight", "x": 0, "y": 0, "width": 4}},
        {"obj": {"id": "flat", "x": 0, "y": 0, "width": 4, "height": 0}},
        {"obj": {"id": "text", "x": "0", "y": 0, "width": 4, "height": 4}},
        7 ]}}]}})");
    CHECK(h.backend.prop(h.byTestId("Image", "p"), "regions") == "[ok@1,2,3,4:Okay,half@1.5,0,2,2]");
    std::size_t reported = 0;
    for (ui::Refusal const& refusal : h.diagnostics) {
        reported += refusal.path == "/view/children/0/regions" ? 1U : 0U;
    }
    CHECK(reported == 1);
}

TEST_CASE("image: regions that are no list are reported, and none gives the image no regions", "[ui][image]") {
    Harness h;
    auto const screen = h.mount(R"({"vocab": "ui/1", "id": "norg", "state": {"n": {"init": 3}, "none": {"init": null}},
      "view": {"kind": "column", "children": [
      {"kind": "image", "testId": "number", "file": "file:1", "alt": "p", "regions": {"ref": "n"}},
      {"kind": "image", "testId": "nothing", "file": "file:1", "alt": "p", "regions": {"ref": "none"}}]}})");
    CHECK(h.backend.prop(h.byTestId("Image", "number"), "regions") == "[]");
    CHECK(h.backend.prop(h.byTestId("Image", "nothing"), "regions") == "[]");
    REQUIRE(h.diagnostics.size() == 1);
    CHECK(h.diagnostics.front().path == "/view/children/0/regions");
    CHECK(h.diagnostics.front().reason.contains("list of `{id, x, y, width, height, label}` records"));
}

TEST_CASE("image: a file that is not text, or not bytes, fails the picture", "[ui][image]") {
    Harness h;
    auto const screen = h.mount(R"({"vocab": "ui/1", "id": "kinds", "view": {"kind": "column", "children": [
      {"kind": "image", "testId": "number", "file": 5, "alt": "a"},
      {"kind": "image", "testId": "bytes", "from": "bytes", "file": 5, "alt": "a"}]}})");
    CHECK(h.backend.prop(h.byTestId("Image", "number"), "source").contains("text of a file reference"));
    CHECK(h.backend.prop(h.byTestId("Image", "bytes"), "source").starts_with("Failed:"));
    CHECK(h.host.fetches.empty());
    CHECK(h.diagnostics.size() == 2);
}

TEST_CASE("image: an interpreter with no host fails a file reference as one a client cannot fetch", "[ui][image]") {
    Harness h;
    std::vector<ui::Refusal> reported;
    ui::Interpreter bare{h.session, h.dispatcher,
                         ui::InterpreterOptions{
                             .diagnostics = [&reported](ui::Refusal const& refusal) { reported.push_back(refusal); }}};
    auto screen = bare.mount(ui::testing::loadOrFail(screenOf({"file:aaa"}), h.catalog), {}, h.backend, {});
    REQUIRE(screen.has_value());
    h.settle();
    CHECK(h.backend.prop(h.byTestId("Image", "page0"), "source") == "Failed:this client cannot fetch files");
    CHECK(reported.size() == 1);
}

namespace {

constexpr char const* kSwapScreen = R"({"vocab": "ui/1", "id": "swap", "state": { "which": { "init": "file:a" } },
  "view": { "kind": "column", "children": [
    { "kind": "image", "testId": "p", "file": { "ref": "which" }, "alt": "p" },
    { "kind": "button", "testId": "toB", "label": "b", "onClick": [ { "set": "which", "value": "file:b" } ] },
    { "kind": "button", "testId": "toA", "label": "a", "onClick": [ { "set": "which", "value": "file:a" } ] }] } })";

}  // namespace

TEST_CASE("image: a reference that waits in the queue and is given up is never fetched", "[ui][image]") {
    Harness h;
    auto const screen = h.mount(R"({"vocab": "ui/1", "id": "queue", "state": { "last": { "init": "file:4" } },
      "view": { "kind": "column", "children": [
        { "kind": "image", "testId": "p0", "file": "file:0", "alt": "p" },
        { "kind": "image", "testId": "p1", "file": "file:1", "alt": "p" },
        { "kind": "image", "testId": "p2", "file": "file:2", "alt": "p" },
        { "kind": "image", "testId": "p3", "file": "file:3", "alt": "p" },
        { "kind": "image", "testId": "p4", "file": { "ref": "last" }, "alt": "p" },
        { "kind": "button", "testId": "swap", "label": "s", "onClick": [ { "set": "last", "value": "file:x" } ] }] } })");
    REQUIRE(h.host.fetches.size() == 4);
    h.backend.click(h.byTestId("Button", "swap"));
    h.settle();
    answer(h, 0);
    REQUIRE(h.host.fetches.size() == 5);
    CHECK(h.host.fetches.back().first == "file:x");
    CHECK(h.diagnostics.empty());
}

TEST_CASE("image: a screen closed before the owner runs fetches nothing, and a late answer is ignored",
          "[ui][image]") {
    {
        Harness h;
        auto screen =
            h.interpreter.mount(ui::testing::loadOrFail(screenOf({"file:aaa"}), h.catalog), {}, h.backend, {});
        REQUIRE(screen.has_value());
        screen->reset();
        h.settle();
        CHECK(h.host.fetches.empty());
    }
    {
        Harness h;
        auto screen = h.mount(screenOf({"file:aaa"}));
        REQUIRE(h.host.fetches.size() == 1);
        screen.reset();
        h.host.fetches.front().second(ui::InlineFile{.name = "p", .mediaType = "image/png", .bytes = "PNG"});
        h.settle();
        CHECK(h.diagnostics.empty());
    }
    {
        Harness h;
        auto screen = h.mount(kSwapScreen);
        answer(h, 0);
        h.backend.click(h.byTestId("Button", "toB"));
        screen.reset();
        h.settle();
        CHECK(h.diagnostics.empty());
    }
}

TEST_CASE("image: pressing or activating a region of a hidden image does nothing", "[ui][image]") {
    Harness h;
    auto const screen = h.mount(screenOf({"file:aaa"}, std::string{R"(, "visible": false)"} + kRegions));
    int const page = h.byTestId("Image", "page0");
    answer(h, 0);
    CHECK_FALSE(h.backend.pressImage(page, 1, 1).has_value());
    h.backend.activateRegion(page, "a");
    h.settle();
    CHECK(h.text("seen") == "none");
    CHECK(readJson(*screen, R"({"ref": "clicked"})") == "0");
}

TEST_CASE("image: the keys go through the regions in list order, and up and down by where they lie",
          "[ui][image][regions]") {
    using Key = ui::ImageRegionKey;
    auto const at = [](std::string id, double x, double y, double width = 10, double height = 10) {
        return ui::ImageRegion{.id = std::move(id), .x = x, .y = y, .width = width, .height = height};
    };
    // Two rows of two, the right column 2 px lower than the left one, as boxes found in a scan are.
    std::vector<ui::ImageRegion> const plate{at("a", 0, 0), at("b", 20, 2), at("c", 0, 20), at("d", 20, 22)};
    auto const from = [&plate](std::size_t index, Key key) { return ui::imageRegionStep(plate, index, key); };
    CHECK(from(0, Key::Next) == 1);
    CHECK(from(3, Key::Previous) == 2);
    CHECK_FALSE(from(3, Key::Next).has_value());
    CHECK_FALSE(from(0, Key::Previous).has_value());
    CHECK(from(0, Key::Below) == 2);  // not b, which is only a little lower
    CHECK(from(1, Key::Below) == 3);
    CHECK(from(3, Key::Above) == 1);
    CHECK_FALSE(from(1, Key::Above).has_value());
    CHECK_FALSE(from(2, Key::Below).has_value());
    CHECK(from(2, Key::First) == 0);
    CHECK(from(0, Key::Last) == 3);
    CHECK_FALSE(from(0, Key::First).has_value());
    CHECK_FALSE(from(9, Key::Next).has_value());

    // Regions one over the other: the centre decides.
    std::vector<ui::ImageRegion> const over{at("page", 0, 0, 100, 100), at("line", 45, 70)};
    CHECK(ui::imageRegionStep(over, 0, Key::Below) == 1);
    CHECK(ui::imageRegionStep(over, 1, Key::Above) == 0);

    // What the fit cuts off is passed over.
    ui::ImageCut const left{.x = 0, .y = 0, .width = 15, .height = 40};
    CHECK(ui::imageRegionStep(plate, 0, Key::Next, left) == 2);
    CHECK(ui::imageRegionStep(plate, 0, Key::Last, left) == 2);
}

TEST_CASE("image: the current region stays by its id, and the near one is told once per change",
          "[ui][image][regions]") {
    auto const at = [](std::string id, double y) {
        return ui::ImageRegion{.id = std::move(id), .x = 0, .y = y, .width = 10, .height = 10};
    };
    using Near = std::optional<std::string>;
    ui::ImageRegionCursor cursor;
    cursor.setRegions({at("a", 0), at("b", 10), at("c", 20)});
    cursor.setSelected("b");
    cursor.setFocused(true);
    CHECK_FALSE(cursor.current().has_value());  // no picture yet
    CHECK_FALSE(cursor.takeChange().has_value());
    cursor.setReady(true);
    CHECK(cursor.current() == 1);
    CHECK(cursor.takeChange() == Near{"b"});
    CHECK_FALSE(cursor.takeChange().has_value());
    REQUIRE(cursor.step(ui::ImageRegionKey::Next));
    CHECK(cursor.takeChange() == Near{"c"});
    cursor.setSelected("a");
    CHECK(cursor.current() == 2);  // the user moved, so the selection no longer leads

    cursor.setRegions({at("c", 0), at("d", 10)});
    CHECK(cursor.current() == 0);
    cursor.setRegions({at("x", 0), at("y", 10)});
    CHECK(cursor.current() == 0);  // its id is gone: the region in its place
    CHECK(cursor.takeChange() == Near{"x"});
    cursor.setRegions({at("x", 0), at("c", 10)});
    CHECK(cursor.current() == 1);
    CHECK(cursor.takeChange() == Near{"c"});

    // The pointer's region is the near one until the keyboard moves again.
    cursor.pointAt(std::pair{5.0, 5.0});
    CHECK(cursor.takeChange() == Near{"x"});
    cursor.pointAt(std::pair{6.0, 6.0});
    CHECK_FALSE(cursor.takeChange().has_value());
    cursor.pointAt(std::nullopt);
    CHECK(cursor.takeChange() == Near{"c"});
    cursor.setFocused(false);
    CHECK(cursor.takeChange() == std::make_optional(Near{}));
    cursor.pointAt(std::pair{5.0, 5.0});
    CHECK(cursor.takeChange() == Near{"x"});
    cursor.setReady(false);  // another picture: where the pointer was says nothing about it
    CHECK(cursor.takeChange() == std::make_optional(Near{}));
    cursor.setReady(true);
    CHECK_FALSE(cursor.takeChange().has_value());
}

TEST_CASE("image: a document hears which region the pointer or the keyboard is on, and when none is",
          "[ui][image][regions]") {
    Harness h;
    auto const screen = h.mount(
        screenOf({"file:aaa"},
                 std::string{kRegions} + R"(, "onRegionHover": [ { "set": "seen", "value": { "ref": "event" } } ])"));
    int const page = h.byTestId("Image", "page0");
    h.backend.hoverImage(page, std::pair{1.0, 1.0});
    h.settle();
    CHECK(h.text("seen") == "none");  // nothing is drawn yet
    answer(h, 0);
    h.backend.hoverImage(page, std::pair{1.0, 1.0});
    h.settle();
    CHECK(h.text("seen") == "a");
    h.backend.hoverImage(page, std::pair{7.0, 7.0});
    h.settle();
    CHECK(h.text("seen") == "b");
    h.backend.hoverImage(page, std::nullopt);
    h.settle();
    CHECK(readJson(*screen, R"({"ref": "seen"})") == "null");
}
