// SPDX-License-Identifier: Apache-2.0

// What a query may name and how much of it, each bound judged at its edge, and the cell texts a generic page's reader
// takes for a number, an amount or a plain text.

#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <functional>
#include <morph/table/description.hpp>
#include <morph/table/query.hpp>
#include <morph/table/sort.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

using namespace morph::table;

namespace {

// The Text columns `a` and `b`, `secret`, and the Custom column `chip`.
std::vector<ColumnInfo> columns() {
    std::vector<ColumnInfo> made;
    for (char const* const id : {"a", "b", "secret"}) {
        made.push_back(ColumnInfo{.id = id, .kind = ColumnKind::Text});
    }
    made.push_back(ColumnInfo{.id = "chip", .kind = ColumnKind::Custom});
    return made;
}

// Two of everything a query may count, texts of four bytes, and nobody reads `secret`.
std::optional<TableError> refusal(TableQuery query) {
    QueryLimits limits;
    limits.maxTextLength = 4;
    limits.maxOffset = 100;
    limits.maxSortKeys = 2;
    limits.maxFilterColumns = 2;
    limits.maxEntries = 2;
    limits.maxGroups = 2;
    limits.maxGroupColumns = 2;
    limits.maxColumns = 2;
    limits.maxKeys = 2;
    limits.maxRetained = 2;
    limits.maxSetValues = 2;
    limits.maxQuerySetValues = 3;
    limits.maxQuerySetBytes = 8;
    std::vector<ColumnGroupInfo> const groups{{.id = "ab", .label = "AB", .columns = {"a", "b"}},
                                              {.id = "none", .label = "None", .columns = {}},
                                              {.id = "hidden", .label = "Hidden", .columns = {"secret"}},
                                              {.id = "chips", .label = "Chips", .columns = {"chip"}}};
    auto const checked =
        validate(std::move(query), columns(), limits, [](std::string_view id) { return id != "secret"; }, groups);
    return checked ? std::nullopt : std::optional{checked.error()};
}

struct Case {
    std::string_view name;
    std::function<void(TableQuery&)> make;
    std::string_view refused;  // what the refusal says; empty for a query that stands
};

void check(std::vector<Case> const& cases) {
    for (Case const& one : cases) {
        INFO(one.name);
        TableQuery query;
        one.make(query);
        std::optional<TableError> const error = refusal(std::move(query));
        CHECK(error.has_value() == !one.refused.empty());
        if (error) {
            CHECK(error->message.contains(one.refused));
        }
    }
}

ColumnFilter including(std::vector<FilterEntry> entries) {
    ColumnFilter filter;
    filter.include = std::move(entries);
    return filter;
}

}  // namespace

// NOLINTBEGIN(modernize-use-designated-initializers): tables of cases, one per line.

// Mutations: any one of `validate`'s bounds left out, or read one too few or one too many.
TEST_CASE("query bounds: a page, a sort, columns, keys and retained rows are each held to their bound",
          "[table][query][bounds]") {
    using Texts = std::vector<std::string>;
    using Keys = std::vector<RowId>;
    check({
        {"a plain query", [](TableQuery&) {}, ""},
        {"the last offset", [](TableQuery& q) { q.page.offset = 100; }, ""},
        {"an offset past it", [](TableQuery& q) { q.page.offset = 101; }, "page.offset"},
        {"an offset below 0", [](TableQuery& q) { q.page.offset = -1; }, "page.offset"},
        {"a limit below 0", [](TableQuery& q) { q.page.limit = -1; }, "page.limit"},
        {"two sort keys", [](TableQuery& q) { q.sort = {{.column = "a"}, {.column = "b"}}; }, ""},
        {"three sort keys", [](TableQuery& q) { q.sort = {{.column = "a"}, {.column = "b"}, {.column = "a"}}; },
         "too many sort keys"},
        {"a sort by no column", [](TableQuery& q) { q.sort = {{.column = "nosuch"}}; }, "nosuch"},
        {"a sort by a column nobody reads", [](TableQuery& q) { q.sort = {{.column = "secret"}}; }, "secret"},
        {"two columns", [](TableQuery& q) { q.columns = Texts{"b", "a"}; }, ""},
        {"three columns", [](TableQuery& q) { q.columns = Texts{"a", "b", "a"}; }, "too many columns"},
        {"a column nobody reads", [](TableQuery& q) { q.columns = Texts{"secret"}; }, "secret"},
        {"two keys", [](TableQuery& q) { q.keys = Keys{std::int64_t{1}, std::string{"four"}}; }, ""},
        {"three keys", [](TableQuery& q) { q.keys = Keys{std::int64_t{1}, std::int64_t{2}, std::int64_t{3}}; },
         "too many keys"},
        {"a long key", [](TableQuery& q) { q.keys = Keys{std::string{"fives"}}; }, "key too long"},
        {"keys and an offset",
         [](TableQuery& q) {
             q.keys = Keys{std::int64_t{1}};
             q.page.offset = 1;
         },
         "a keyed query has no page"},
        {"two retained rows", [](TableQuery& q) { q.retain = Keys{std::int64_t{1}, std::string{"four"}}; }, ""},
        {"three retained rows",
         [](TableQuery& q) { q.retain = Keys{std::int64_t{1}, std::int64_t{2}, std::int64_t{3}}; },
         "too many retained rows"},
        {"a long retained key", [](TableQuery& q) { q.retain = Keys{std::string{"fives"}}; }, "retained key too long"},
    });
}

// Mutations: any operand left out of `entryTooLong`; a set's values or bytes not summed over the query; a group's
// bounds or its declared columns not checked.
TEST_CASE("query bounds: a filter's operands, sets and groups are each held to their bound",
          "[table][query][bounds]") {
    auto const entry = [](auto const& fill) {
        return [fill](TableQuery& q) {
            FilterEntry one;
            fill(one);
            q.filters.columns.emplace("a", including({one}));
        };
    };
    auto const group = [](auto const& fill) {
        return [fill](TableQuery& q) {
            GroupFilter one;
            fill(one);
            q.filters.groups.push_back(one);
        };
    };
    FilterEntry const plain{.eq = "x"};
    check({
        {"four bytes", entry([](FilterEntry& e) { e.lt = "four"; }), ""},
        {"lt", entry([](FilterEntry& e) { e.lt = "fives"; }), "filter value too long"},
        {"le", entry([](FilterEntry& e) { e.le = "fives"; }), "filter value too long"},
        {"gt", entry([](FilterEntry& e) { e.gt = "fives"; }), "filter value too long"},
        {"ge", entry([](FilterEntry& e) { e.ge = "fives"; }), "filter value too long"},
        {"contains", entry([](FilterEntry& e) { e.contains = "fives"; }), "filter value too long"},
        {"startsWith", entry([](FilterEntry& e) { e.startsWith = "fives"; }), "filter value too long"},
        {"endsWith", entry([](FilterEntry& e) { e.endsWith = "fives"; }), "filter value too long"},
        {"between, first", entry([](FilterEntry& e) { e.between = {"fives", "b"}; }), "filter value too long"},
        {"between, second", entry([](FilterEntry& e) { e.between = {"b", "fives"}; }), "filter value too long"},
        {"a cell's own text", entry([](FilterEntry& e) { e.eq = "eight ch"; }), ""},
        {"eq", entry([](FilterEntry& e) { e.eq = "nine char"; }), "filter value too long"},
        {"ne", entry([](FilterEntry& e) { e.ne = "nine char"; }), "filter value too long"},
        {"two values", entry([](FilterEntry& e) { e.oneOf = {"a", "b"}; }), ""},
        {"three values", entry([](FilterEntry& e) { e.oneOf = {"a", "b", "c"}; }), "values"},
        {"nine bytes of values", entry([](FilterEntry& e) { e.oneOf = {"abcde", "fghi"}; }), "too long"},
        {"four values over two columns",
         [](TableQuery& q) {
             q.filters.columns.emplace("a", including({FilterEntry{.oneOf = {{"1", "2"}}}}));
             q.filters.columns.emplace("b", including({FilterEntry{.oneOf = {{"3", "4"}}}}));
         },
         "too many set values in one query"},
        {"three entries",
         [plain](TableQuery& q) {
             ColumnFilter both = including({plain, plain});
             both.exclude = {plain};
             q.filters.columns.emplace("a", both);
         },
         "too many filter entries"},
        {"a long excluded text",
         [](TableQuery& q) {
             ColumnFilter out;
             out.exclude = {FilterEntry{.contains = "fives"}};
             q.filters.columns.emplace("a", out);
         },
         "filter value too long"},
        {"a filter of no column", [plain](TableQuery& q) { q.filters.columns.emplace("nosuch", including({plain})); },
         "nosuch"},
        {"three filtered columns",
         [plain](TableQuery& q) {
             for (char const* const id : {"a", "b", "chip"}) {
                 q.filters.columns.emplace(id, including({plain}));
             }
         },
         "too many filtered columns"},
        {"a group by its columns", group([plain](GroupFilter& g) {
             g.columns = {"a", "b"};
             g.include = {plain};
         }),
         ""},
        {"a declared group", group([plain](GroupFilter& g) {
             g.group = "ab";
             g.include = {plain};
         }),
         ""},
        {"a group nobody declared", group([](GroupFilter& g) { g.group = "nosuch"; }), "no column group nosuch"},
        {"a declared group nobody reads", group([](GroupFilter& g) { g.group = "hidden"; }), "secret"},
        {"a group of three", group([](GroupFilter& g) { g.columns = {"a", "b", "a"}; }), "filter group too large"},
        {"a group of three entries", group([plain](GroupFilter& g) {
             g.columns = {"a"};
             g.include = {plain, plain};
             g.exclude = {plain};
         }),
         "filter group too large"},
        {"a group with a long text", group([](GroupFilter& g) {
             g.columns = {"a"};
             g.include = {FilterEntry{.contains = "fives"}};
         }),
         "filter value too long"},
        {"a group with a long excluded text", group([](GroupFilter& g) {
             g.columns = {"a"};
             g.exclude = {FilterEntry{.contains = "fives"}};
         }),
         "filter value too long"},
        {"three groups",
         [](TableQuery& q) {
             GroupFilter one;
             one.columns = {"a"};
             q.filters.groups = {one, one, one};
         },
         "too many filter groups"},
    });
}

// Mutations: any one of `checkDistinct`'s rules left out.
TEST_CASE("query bounds: a request for a column's values is held to its bounds", "[table][query][bounds]") {
    auto const distinct = [](auto const& fill) {
        return [fill](TableQuery& q) {
            DistinctRequest one;
            fill(one);
            q.distinct = one;
        };
    };
    check({
        {"a column", distinct([](DistinctRequest& d) { d.column = "a"; }), ""},
        {"a group", distinct([](DistinctRequest& d) { d.group = "ab"; }), ""},
        {"neither", distinct([](DistinctRequest&) {}), "names a column or a group"},
        {"both", distinct([](DistinctRequest& d) {
             d.column = "a";
             d.group = "ab";
         }),
         "names a column or a group"},
        {"a group nobody declared", distinct([](DistinctRequest& d) { d.group = "nosuch"; }), "nosuch"},
        {"a group of nothing", distinct([](DistinctRequest& d) { d.group = "none"; }), "has no columns"},
        {"a group nobody reads", distinct([](DistinctRequest& d) { d.group = "hidden"; }), "secret"},
        {"a custom column", distinct([](DistinctRequest& d) { d.column = "chip"; }), "has no values to list"},
        {"a group of custom columns", distinct([](DistinctRequest& d) { d.group = "chips"; }),
         "has no values to list"},
        {"a long search", distinct([](DistinctRequest& d) {
             d.column = "a";
             d.search = "fives";
         }),
         "search too long"},
        {"two more operands", distinct([](DistinctRequest& d) {
             d.column = "a";
             d.also = {{"1", "four"}};
         }),
         ""},
        {"three more operands", distinct([](DistinctRequest& d) {
             d.column = "a";
             d.also = {{"1", "2", "3"}};
         }),
         "names too many values"},
        {"a long operand", distinct([](DistinctRequest& d) {
             d.column = "a";
             d.also = {{"fives"}};
         }),
         "names too many values"},
        {"a day west", distinct([](DistinctRequest& d) {
             d.column = "a";
             d.utcOffsetMinutes = -1440;
         }),
         ""},
        {"past a day west", distinct([](DistinctRequest& d) {
             d.column = "a";
             d.utcOffsetMinutes = -1441;
         }),
         "zone out of range"},
        {"past a day east", distinct([](DistinctRequest& d) {
             d.column = "a";
             d.utcOffsetMinutes = 1441;
         }),
         "zone out of range"},
        {"an offset below 0", distinct([](DistinctRequest& d) {
             d.column = "a";
             d.offset = -1;
         }),
         "offset out of range"},
        {"an offset past the last", distinct([](DistinctRequest& d) {
             d.column = "a";
             d.offset = 101;
         }),
         "offset out of range"},
        {"a limit below 0", distinct([](DistinctRequest& d) {
             d.column = "a";
             d.limit = -1;
         }),
         "limit is negative"},
        {"values of a keyed query",
         [](TableQuery& q) {
             q.keys = std::vector<RowId>{std::int64_t{1}};
             q.distinct = DistinctRequest{.column = "a"};
         },
         "keyed or distinct"},
    });
}

// Mutations: `readExactCell` taking a pair cut short, a denominator of 0 or below, or anything after the last bracket;
// a whole number past 64 bits wrapped rather than read as a double.
TEST_CASE("page cells: an amount is taken only when it is written whole, and other text is kept as it stands",
          "[table][description][bounds]") {
    TableDescription description;
    description.id = "t";
    description.key = "id";
    description.columns = {TableColumn{.info = {.id = "id", .kind = ColumnKind::Integer}, .label = "Id"},
                           TableColumn{.info = {.id = "v", .kind = ColumnKind::Decimal}, .label = "V"}};
    description = describe(std::move(description));
    auto const read = [&description](std::string_view cell) {
        auto const page =
            readGenericPage(R"({"columns":["v"],"keys":[1],"rows":[[)" + std::string{cell} + "]]}", description);
        REQUIRE(page.has_value());
        return page->rows.at(0).at(0);
    };
    CHECK(std::holds_alternative<morph::math::Rational>(read("[3,10]")));
    CHECK(std::holds_alternative<morph::math::Rational>(read(" [ 3 , 10 ] ")));
    CHECK(std::holds_alternative<QuantityCell>(read("[3,10,[1,1000]]")));
    for (std::string_view const kept :
         {"[3]", "[3,0]", "[3,-1]", "[3.5,10]", "[3,1.5]", "[\"3\",10]", "[]", "[3,10,1]", "[3,10,[1]]",
          "[3,10,[1,0]]", "[3,10,[1,1000],2]", "[3,10,[1,1000,5]]", "[99999999999999999999,10]", "{}"}) {
        CAPTURE(kept);
        Cell const cell = read(kept);
        REQUIRE(std::holds_alternative<std::string>(cell));
        CHECK(std::get<std::string>(cell) == kept);
    }
    CHECK(read("7") == Cell{std::int64_t{7}});
    CHECK(read("-7") == Cell{std::int64_t{-7}});
    CHECK(std::holds_alternative<double>(read("7.5")));
    CHECK(std::holds_alternative<double>(read("99999999999999999999")));
    CHECK(read("null") == Cell{});
    CHECK(read("true") == Cell{true});
    CHECK(read("false") == Cell{false});
}

// NOLINTEND(modernize-use-designated-initializers)
