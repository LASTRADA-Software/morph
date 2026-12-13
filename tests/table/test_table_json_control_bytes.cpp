// SPDX-License-Identifier: Apache-2.0
//
// Every JSON the table writes escapes an ASCII control byte inside a string, so a value holding one reads back
// unchanged: a stored state, a views document and its operations, a selection of a filtered view, and the keys of a
// change event. Each writer is crossed with every byte from U+0000 to U+001F, alone and after a quote, the case in
// which glaze's unescaped writer rewrites the byte rather than only leaving it raw.

#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <glaze/glaze.hpp>
#include <morph/table/filter.hpp>
#include <morph/table/query.hpp>
#include <morph/table/row_selection.hpp>
#include <morph/table/state_store.hpp>
#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>

using namespace morph::table;

namespace {

/// Texts holding each control byte, between letters and after a quote and a backslash.
std::vector<std::string> controlTexts() {
    std::vector<std::string> texts;
    for (int byte = 0x00; byte <= 0x1F; ++byte) {
        char const control = static_cast<char>(byte);
        texts.push_back(std::string{"a"} + control + "b");
        texts.push_back(std::string{"say \"hi\\"} + control + "there");
    }
    return texts;
}

/// A filter on column `name` equal to @p text.
FilterSpec equalTo(std::string const& text) {
    FilterSpec filters;
    FilterEntry entry;
    entry.eq = text;
    filters.columns["name"].include.push_back(entry);
    return filters;
}

/// The `eq` of the filter on column `name`, or a marker for none.
std::string equalityOf(FilterSpec const& filters) {
    auto const column = filters.columns.find("name");
    if (column == filters.columns.end() || column->second.include.empty()) {
        return "<no filter>";
    }
    return column->second.include.front().eq.value_or("<no eq>");
}

}  // namespace

// Mutation: write the state with glz::write_json in `writeState` (the state does not read back).
TEST_CASE("table json: a stored state keeps a control byte in a filter and in the view's name",
          "[table][state][json]") {
    for (std::string const& text : controlTexts()) {
        INFO("text of " << text.size() << " bytes");
        StateDocument document;
        document.filters = equalTo(text);
        document.view = text;
        auto const read = readState(writeState(document));
        REQUIRE(read.has_value());
        REQUIRE(read->filters.has_value());
        CHECK(equalityOf(*read->filters) == text);
        CHECK(read->view == text);
    }
}

// Mutation: write views with glz::write_json in `detail::viewsJson` (the document and the operation do not read back).
TEST_CASE("table json: a views document and a view operation keep a control byte in a name", "[table][state][json]") {
    for (std::string const& text : controlTexts()) {
        INFO("text of " << text.size() << " bytes");
        ViewsDocument document;
        document.defaultView = text;
        document.views.push_back(SavedView{.name = text, .layout = {}, .sort = {}, .filters = equalTo(text)});
        for (ViewsPart const part : {ViewsPart::Own, ViewsPart::Shared}) {
            auto const read = readViews(writeViews(document, part));
            REQUIRE(read.has_value());
            REQUIRE(read->views.size() == 1);
            CHECK(read->views.front().name == text);
            CHECK(equalityOf(read->views.front().filters) == text);
            if (part == ViewsPart::Own) {
                CHECK(read->defaultView == text);
            }
        }
        auto const operation = readViewOperation(writeViewOperation(RenameView{.from = text, .to = text + "!"}));
        REQUIRE(operation.has_value());
        auto const* const rename = std::get_if<RenameView>(&*operation);
        REQUIRE(rename != nullptr);
        CHECK(rename->from == text);
        CHECK(rename->to == text + "!");
    }
}

// Mutation: write the filter with glz::write_json in `detail::compactFilterJson` (it reads back as no filter), or
// return "{}" when the written filter does not read (the selection is of every row).
TEST_CASE("table json: a selection of a filtered view keeps a control byte in its filter, keys and revision",
          "[table][selection][json]") {
    for (std::string const& text : controlTexts()) {
        INFO("text of " << text.size() << " bytes");
        FilterSpec const filters = equalTo(text);
        std::string const compact = detail::compactFilterJson(filters);
        FilterSpec readFilter;
        REQUIRE_FALSE(glz::read_json(readFilter, compact));
        CHECK(equalityOf(readFilter) == text);

        std::vector<RowId> const keys{RowId{text}, RowId{std::int64_t{7}}};
        detail::SelectionWire wire;
        REQUIRE_FALSE(glz::read_json(wire, detail::selectionJson({}, &filters, keys, text, keys)));
        REQUIRE(wire.view.has_value());
        CHECK(equalityOf(wire.view->filters) == text);
        CHECK(wire.view->retained == keys);
        CHECK(wire.view->revision == text);
        CHECK(wire.except == keys);

        // What `compactFilterJson` writes for a filter that does not write: the reader refuses it, never takes it as
        // no filter.
        detail::SelectionWire unwritten;
        CHECK(glz::read_json(unwritten, R"({"view":{"filters":null,"retained":[],"revision":""},"except":[]})"));

        detail::SelectionWire byKeys;
        REQUIRE_FALSE(glz::read_json(byKeys, detail::selectionJson(keys, nullptr, {}, {}, {})));
        CHECK(byKeys.keys == keys);
    }
}

// Mutation: write a text key with glz::write_json in `changeKeys` (the key reads back as nothing).
TEST_CASE("table json: a change event's text key keeps a control byte", "[table][json]") {
    for (std::string const& text : controlTexts()) {
        INFO("text of " << text.size() << " bytes");
        std::vector<RowId> const keys{RowId{text}};
        auto const written = changeKeys(keys);
        REQUIRE(written.size() == 1);
        // As a change event carries it: inside a JSON array, read back by a reader that refuses raw control bytes.
        std::vector<glz::raw_json> read;
        REQUIRE_FALSE(glz::read_json(read, "[" + written.front().str + "]"));
        REQUIRE(read.size() == 1);
        CHECK(rowIdOf(read.front()) == std::optional<RowId>{RowId{text}});
    }
}
