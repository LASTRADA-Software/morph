// SPDX-License-Identifier: Apache-2.0

// Rows picked, and actions run over the rows picked, in random order against a server that resolves each selection
// itself: it takes as many rows as the table said were selected, and the table ends with the server's rows.

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <format>
#include <glaze/glaze.hpp>
#include <map>
#include <memory>
#include <morph/core/action_refusal.hpp>
#include <morph/table/description.hpp>
#include <morph/table/query.hpp>
#include <morph/table/row_selection.hpp>
#include <morph/ui/mount.hpp>
#include <morph/ui/value.hpp>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ui_table_model_support.hpp"
#include "ui_table_support.hpp"

using namespace table_model_support;

namespace {

constexpr std::string_view kRecord = "Lims_SampleModel.samples";

// The table's rows by key, open or closed, and what each action does to them.
class Server {
public:
    explicit Server(TableHarness& h) : _h{&h} {
        for (std::int64_t key = 1; key <= 30; ++key) {
            _open.emplace(key, key % 3 != 0);
        }
    }

    [[nodiscard]] std::vector<std::size_t> waiting() const {
        std::vector<std::size_t> out;
        for (std::size_t index = 0; index < _h->dispatcher.calls.size(); ++index) {
            auto const& call = _h->dispatcher.calls[index];
            if (!call.answered && !call.options.stop.stop_requested()) {
                out.push_back(index);
            }
        }
        return out;
    }

    // Answers the call at @p index. An action on rows that changed since they were selected is refused; @p picked
    // is how many the table said were selected when it was sent.
    void answer(std::size_t index, std::map<std::size_t, std::int64_t> const& picked) {
        std::string const action{_h->dispatcher.calls.at(index).action};
        if (action == "Table.samples") {
            auto const page = table::detail::answerQuery(served(), morph::ui::testing::queryOf(*_h, index));
            REQUIRE(page.has_value());
            _h->reply(index, glz::write_json(*page).value_or(""));
            return;
        }
        auto const body = morph::ui::parseJson(_h->dispatcher.calls.at(index).body);
        REQUIRE(body.has_value());
        auto const sent = morph::ui::valueFromJson(*body);
        REQUIRE(sent.has_value());
        std::vector<table::RowId> keys;
        if (Value const* const one = sent->field("row"); one != nullptr) {
            keys.emplace_back(*one->asInt());
        } else {
            table::detail::PlainSelection const selection = selectionOf(*sent->field("rows"));
            auto const selected = table::detail::resolveSelection(served(), selection, table::SelectionPolicy::Exact,
                                                                  nullptr, std::string{kRecord});
            if (!selected) {
                REQUIRE(selected.error().code == table::TableErrorCode::ViewChanged);
                refuse(index, "morph.table.viewChanged");
                return;
            }
            keys = selected->keys;
            if (auto const said = picked.find(index); said != picked.end()) {
                // Picked one by one, a row may have a new key by now, and the old one names nothing.
                CHECK(std::ssize(selection.isView ? keys : selection.keys) == said->second);
            }
        }
        std::string rows;
        std::string failed;
        std::vector<std::int64_t> changed;
        for (table::RowId const& id : keys) {
            std::int64_t const key = std::get<std::int64_t>(id);
            auto const found = _open.find(key);
            if (found == _open.end() || key % 5 == 0) {
                failed += std::format(R"({}{{"key":{},"message":"held"}})", failed.empty() ? "" : ",", key);
                continue;
            }
            changed.push_back(key);
            if (action == "Lims_Rekey") {
                std::int64_t const next = ++_last;
                _open.emplace(next, found->second);
                _open.erase(found);
                rows += std::format(R"({}{{"key":{},"from":{}}})", rows.empty() ? "" : ",", next, key);
                changed.push_back(next);
            } else {
                found->second = !found->second;
                rows += std::format(R"({}{{"key":{}}})", rows.empty() ? "" : ",", key);
            }
        }
        _h->reply(index, R"({"rows":{"rows":[)" + rows + R"(],"failed":[)" + failed + "]}}");
        if (!changed.empty()) {
            morph::ui::testing::change(*_h, changed);
        }
    }

    void refuse(std::size_t index, std::string code) {
        auto& call = _h->dispatcher.calls.at(index);
        call.answered = true;
        call.promise.reject(std::make_exception_ptr(morph::model::ActionRefusal{std::move(code), {}, "refused"}));
        _h->settle();
    }

    // Another person's change of a row.
    void elsewhere(std::int64_t key) {
        if (auto const found = _open.find(key); found != _open.end()) {
            found->second = !found->second;
            morph::ui::testing::change(*_h, {key});
        }
    }

    [[nodiscard]] std::vector<std::string> openKeys() const {
        std::vector<std::string> out;
        for (auto const& [key, open] : _open) {
            if (open) {
                out.push_back(std::to_string(key));
            }
        }
        return out;
    }

private:
    [[nodiscard]] table::ServedTable served() const {
        table::ServedTable out;
        out.description = selectionDescription();
        std::vector<table::ColumnInfo> infos;
        infos.reserve(out.description.columns.size());
        for (table::TableColumn const& column : out.description.columns) {
            infos.push_back(column.info);
        }
        auto source = std::make_shared<table::VectorSource>(infos);
        std::vector<table::RowId> keys;
        std::vector<std::vector<table::Cell>> cells;
        for (auto const& [key, open] : _open) {
            keys.emplace_back(key);
            cells.push_back(
                {table::Cell{key}, table::Cell{std::string{open ? "open" : "closed"}}, table::Cell{std::string{}}});
        }
        source->setRows(std::move(keys), std::move(cells));
        out.source = std::move(source);
        return out;
    }

    static std::vector<table::RowId> idsOf(Value const* list) {
        std::vector<table::RowId> out;
        if (list != nullptr) {
            for (Value const& key : *list->asList()) {
                out.emplace_back(*key.asInt());
            }
        }
        return out;
    }

    static table::detail::PlainSelection selectionOf(Value const& sent) {
        table::detail::PlainSelection out;
        out.keys = idsOf(sent.field("keys"));
        out.except = idsOf(sent.field("except"));
        if (Value const* const view = sent.field("view"); view != nullptr && !view->isNull()) {
            out.isView = true;
            out.retained = idsOf(view->field("retained"));
            out.revision = *view->field("revision")->asString();
            REQUIRE_FALSE(glz::read_json(out.filters, morph::ui::detail::canonicalJson(*view->field("filters"))));
        }
        return out;
    }

    TableHarness* _h;
    std::map<std::int64_t, bool> _open;
    std::int64_t _last = 100;
};

// One run of random presses and answers, over a session whose catalog leaves @p gaps.
// NOLINTNEXTLINE(readability-function-cognitive-complexity): one case for each thing that can happen.
void pressAtRandom(std::uint32_t seed, bool retains, morph::ui::testing::CatalogGaps const& gaps) {
    TableHarness h{nullptr, gaps};
    morph::ui::testing::addAction(h, "Lims_Toggle", std::string{kSelectionSchema}, samplesAction());
    morph::ui::testing::addAction(h, "Lims_Rekey", std::string{kSelectionSchema}, samplesAction());
    morph::ui::testing::addAction(h, "Lims_ToggleOne", std::string{kRowSchema}, samplesAction());
    Server server{h};
    auto const screen = h.mount(selectionDoc(
        std::string{R"({"kind":"table","id":"t","testId":"t","model":"sample","table":"samples","retainChanged":)"} +
            (retains ? "true" : "false") +
            R"(,"selectionMode":"multiple","filters":{"columns":{"status":{"include":[{"eq":"open"}]}}},
              "onActivate":[{"run":"one","body":{"obj":{"row":{"row":"id"}}}}]})",
        R"({"toggle":{"model":"sample","action":"Lims_Toggle","concurrency":"parallel",
                      "body":{"obj":{"rows":{"ref":"t.selectionSet"}}}},
            "rekey":{"model":"sample","action":"Lims_Rekey","concurrency":"serial",
                     "body":{"obj":{"rows":{"ref":"t.selectionSet"}}}},
            "one":{"model":"sample","action":"Lims_ToggleOne","concurrency":"parallel"}})",
        h));
    morph::ui::testing::replyDescribe(h, morph::ui::testing::describeJson(selectionDescription()));
    int const table = h.byTestId("Table", "t");
    std::map<std::size_t, std::int64_t> picked;
    auto const settleAll = [&] {
        for (int round = 0; round < 300 && !server.waiting().empty(); ++round) {
            server.answer(server.waiting().front(), picked);
        }
        REQUIRE(server.waiting().empty());
    };
    settleAll();
    h.backend.scrollTable(table, 0, 60);
    h.settle();
    // NOLINTNEXTLINE(cert-msc32-c,cert-msc51-cpp,bugprone-random-generator-seed): the same presses on every run.
    std::mt19937 random{seed};
    auto const below = [&random](std::size_t count) { return random() % count; };
    std::string done;
    for (int step = 0; step < 160; ++step) {
        std::vector<std::string> const rows = morph::ui::testing::rowKeys(h, table);
        std::vector<std::size_t> const waiting = server.waiting();
        std::optional<Key> row;
        if (!rows.empty()) {
            row = Key{static_cast<std::int64_t>(std::stoll(rows.at(below(rows.size()))))};
        }
        switch (std::size_t const what = below(14); what) {
            case 0:
            case 1:
            case 2:
                if (row) {
                    auto const click =
                        std::array{morph::ui::RowClick::Only, morph::ui::RowClick::Toggle, morph::ui::RowClick::Range}
                            .at(what);
                    done += std::format("click {} {}\n", std::get<std::int64_t>(*row), what);
                    h.backend.clickRow(table, *row, click);
                }
                break;
            case 3:
                done += "select all\n";
                h.backend.selectAll(table);
                break;
            case 4:
                if (row) {
                    done += std::format("activate {}\n", std::get<std::int64_t>(*row));
                    h.backend.activateRow(table, *row);
                }
                break;
            case 5:
            case 6: {
                std::string const name{what == 5 ? "toggle" : "rekey"};
                std::size_t const before = h.dispatcher.calls.size();
                Value const count = morph::ui::testing::elementValue(h, "t", "selectedCount");
                Value const kind = morph::ui::testing::elementValue(h, "t", "selectedCountKind");
                done += name + "\n";
                runMutation(h, name);
                if (h.dispatcher.calls.size() > before && h.dispatcher.calls.at(before).action != "Table.samples" &&
                    kind == Value{std::string{"exact"}}) {
                    picked.insert_or_assign(before, *count.asInt());
                }
                break;
            }
            case 7: {
                auto const key = 1 + static_cast<std::int64_t>(below(30));
                done += std::format("elsewhere {}\n", key);
                server.elsewhere(key);
                break;
            }
            case 8: {
                auto const status = morph::ui::testing::statusOf(h, table);
                if (!status.entries.empty()) {
                    done += "choose " + status.entries.front().label + "\n";
                    h.backend.chooseStatusEntry(table, status.entries.front().id);
                }
                break;
            }
            case 9:
                if (!waiting.empty()) {
                    std::size_t const index = waiting.at(below(waiting.size()));
                    if (h.dispatcher.calls.at(index).action != "Table.samples") {
                        done += "deny " + h.dispatcher.calls.at(index).action + "\n";
                        server.refuse(index, "lims.no");
                    }
                }
                break;
            default:
                if (!waiting.empty()) {
                    std::size_t const index = waiting.at(below(waiting.size()));
                    done += "answer " + h.dispatcher.calls.at(index).action + "\n";
                    INFO(done);
                    server.answer(index, picked);
                }
                break;
        }
        h.settle();
        INFO(done);
        REQUIRE(h.probe.count(morph::reactive::detail::site::kEffectThrew) == 0);
    }
    INFO(done);
    settleAll();
    for (auto const& entry : morph::ui::testing::statusOf(h, table).standingEntries) {
        h.backend.chooseStatusEntry(table, entry.id);
        h.settle();
    }
    settleAll();
    h.backend.scrollTable(table, 0, 60);
    h.settle();
    settleAll();
    CHECK(morph::ui::testing::rowKeys(h, table) == server.openKeys());
}

}  // namespace

// Mutation: take the view's revision from every keyed reply, whether or not the table shows what it tells of.
TEST_CASE("bulk actions: the server takes the rows the table said were selected, and the table ends with its rows",
          "[ui][table][selection][gestures]") {
    std::uint32_t const seed = GENERATE(1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U);
    bool const retains = GENERATE(false, true);
    CAPTURE(seed, retains);
    pressAtRandom(seed, retains, {});
}

// Mutation: when a run starts, read the effects of an action the catalog does not know.
TEST_CASE("bulk actions: a catalog that knows only part of the application changes nothing of what is run",
          "[ui][table][selection][gestures]") {
    std::uint32_t const seed = GENERATE(1U, 2U);
    int const gap = GENERATE(0, 1, 2, 3);
    CAPTURE(seed, gap);
    pressAtRandom(seed, seed == 1, {.model = gap == 0, .action = gap == 1, .schema = gap == 2, .view = gap == 3});
}
