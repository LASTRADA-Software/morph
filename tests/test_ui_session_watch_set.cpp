// SPDX-License-Identifier: Apache-2.0
// The session's watch set against a server that keeps one: however screens come and go, watches are taken and given
// up, requests fail and the connection is replaced, the server ends up holding exactly what the client still needs.

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <memory>
#include <morph/core/wire.hpp>
#include <morph/ui/interpreter.hpp>
#include <numeric>
#include <optional>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ui_interpreter_support.hpp"

namespace {

namespace ui = morph::ui;
namespace wire = morph::wire;

/// The rows of one record, the rows of another, and an instance's own reading: three topics.
constexpr std::array<std::string_view, 4> kScreens{
    R"({"vocab":"ui/1","id":"rows","models":{"sample":{"type":"Lims_SampleModel"}},
        "queries":{"rows":{"model":"sample","action":"Push_ListRows"}},
        "view":{"kind":"text","text":{"fn":"format","args":["{0}",{"query":"rows"}]}}})",
    R"({"vocab":"ui/1","id":"results","models":{"sample":{"type":"Lims_SampleModel"}},
        "queries":{"rows":{"model":"sample","action":"Lims_ListResults"},
                   "header":{"model":"sample","action":"Push_Header"}},
        "view":{"kind":"text","text":{"fn":"format","args":["{0}{1}",{"query":"rows"},{"query":"header"}]}}})",
    R"({"vocab":"ui/1","id":"first","models":{"sample":{"type":"Lims_SampleModel","instance":1}},
        "queries":{"state":{"model":"sample","action":"Lims_GetSample"}},
        "view":{"kind":"text","text":{"fn":"format","args":["{0}",{"query":"state"}]}}})",
    R"({"vocab":"ui/1","id":"second","models":{"sample":{"type":"Lims_SampleModel","instance":2}},
        "queries":{"state":{"model":"sample","action":"Lims_GetSample"}},
        "view":{"kind":"text","text":{"fn":"format","args":["{0}",{"query":"state"}]}}})"};

/// A session whose watch requests a server with a set of its own answers, when the test lets it.
class Rig {
public:
    explicit Rig(std::uint32_t seed) : _random{seed} { _screens.resize(kScreens.size()); }

    std::size_t below(std::size_t bound) { return _random() % bound; }

    /// One random thing the client, the network or the server does.
    void step() {
        std::string const& record = _records.at(below(_records.size()));
        switch (below(10)) {
            case 0:
            case 1: {
                auto& screen = _screens[below(_screens.size())];
                auto const place = static_cast<std::size_t>(&screen - _screens.data());
                if (screen) {
                    screen.reset();
                } else {
                    screen = mount(place);
                }
                break;
            }
            case 2:
                _session.watchRecord(record, [](morph::effects::RecordChange const&) {})
                    .then([this](ui::WatchHolder const& holder) { _holders.push_back(holder); });
                break;
            case 3:
                if (!_holders.empty()) {
                    _holders.erase(_holders.begin() + static_cast<std::ptrdiff_t>(below(_holders.size())));
                }
                break;
            case 4:
                _session.addExtraWatch(record, [this] { ++_told; });
                break;
            case 5:
                _session.removeExtraWatch(record);
                break;
            case 6:
                // The server on the other end of a new connection holds nothing.
                _held.clear();
                _session.reconnected();
                break;
            case 7:
                _scheduler.advance(std::chrono::minutes{below(7)});
                break;
            case 8:
                change(record);
                break;
            default:
                answerCalls();
        }
        answerWatches(below(3));
        _owner.runAll();
    }

    /// The network is well again: everything is answered, and one more read sends what waits.
    void recover() {
        _failing = false;
        answerWatches(_waiting.size());
        _owner.runAll();
        for (int round = 0; round < 2; ++round) {
            auto const probe = mount(0);
            answerCalls();
            answerWatches(_waiting.size());
            _owner.runAll();
        }
        _scheduler.advance(std::chrono::minutes{10});
        _owner.runAll();
        answerWatches(_waiting.size());
        _owner.runAll();
    }

    [[nodiscard]] std::set<std::string> held() const { return _held; }

    [[nodiscard]] std::set<std::string> wanted() const {
        std::set<std::string> topics = topicsOf(_session.watchSet());
        // A name past the server's bounds is one the client knows it cannot watch.
        std::erase_if(topics, [](std::string const& topic) { return topic.size() > wire::kMaxTopicNameBytes; });
        return topics;
    }

    /// Drops everything that needs a topic.
    void leave() {
        _screens.clear();
        _holders.clear();
        for (std::string const& record : _records) {
            _session.removeExtraWatch(record);
        }
        _screens.resize(kScreens.size());
    }

private:
    struct Waiting {
        morph::async::Completion<std::string>::Promise promise;
        bool failed = false;
    };

    static std::set<std::string> topicsOf(wire::WatchBody const& body) {
        std::set<std::string> topics{body.records.begin(), body.records.end()};
        for (wire::InstanceTopic const& topic : body.instances) {
            topics.insert(topic.modelType + "/" + topic.primary);
        }
        return topics;
    }

    /// The server's side: a request it takes changes its set at once and is answered later; one that fails leaves
    /// the set without its topics.
    morph::async::Completion<std::string> watch(std::string const& kind, std::string const& text) {
        auto const body = wire::readWatchBody(text);
        REQUIRE(body.has_value());
        bool const watching = kind == wire::kWatchKind;
        bool const failed = _failing && watching && below(4) == 0;
        std::set<std::string> const topics = topicsOf(*body);
        if (!failed) {
            if (body->replace) {
                _held.clear();
            }
            for (std::string const& topic : topics) {
                watching ? static_cast<void>(_held.insert(topic)) : static_cast<void>(_held.erase(topic));
            }
        }
        auto [completion, promise] = morph::async::Completion<std::string>::makeSettleable(&_owner);
        _waiting.push_back(Waiting{.promise = std::move(promise), .failed = failed});
        return std::move(completion);
    }

    void answerWatches(std::size_t count) {
        for (; count > 0 && !_waiting.empty(); --count) {
            Waiting next = std::move(_waiting.front());
            _waiting.erase(_waiting.begin());
            if (next.failed) {
                next.promise.reject(std::make_exception_ptr(std::runtime_error{"the network failed"}));
            } else {
                next.promise.resolve(std::string{R"({"refusedRecords":[],"refusedInstances":[]})"});
            }
            _owner.runAll();
        }
    }

    void answerCalls() {
        for (std::size_t index = 0; index < _dispatcher.calls.size(); ++index) {
            if (!_dispatcher.calls[index].answered) {
                _dispatcher.reply(index, "[]");
            }
        }
        _owner.runAll();
    }

    void change(std::string const& record) {
        wire::ChangesBody changes;
        changes.records.push_back(morph::effects::RecordChange{.record = record, .keys = std::nullopt});
        changes.instances.push_back(
            wire::InstanceTopic{.modelType = "Lims_SampleModel", .primary = std::to_string(below(3)), .instance = 0});
        _session.applyChanges(changes);
    }

    std::unique_ptr<ui::Screen> mount(std::size_t place) {
        auto screen = _interpreter.mount(ui::testing::loadOrFail(kScreens.at(place)), {}, _backend, {});
        REQUIRE(screen.has_value());
        _owner.runAll();
        return std::move(*screen);
    }

    std::array<std::string, 5> const _records{"T_Row", "Lims_Result", "T_Note", "T_Other",
                                              std::string(wire::kMaxTopicNameBytes + 1, 'n')};

    std::mt19937 _random;
    bool _failing = true;
    std::size_t _told = 0;
    std::set<std::string> _held;
    std::vector<Waiting> _waiting;
    morph::testing::StepExecutor _owner;
    morph::reactive::Runtime _runtime{_owner};
    morph::reactive::testing::ManualScheduler _scheduler;
    ui::Session _session{_runtime,
                         ui::SessionOptions{.scheduler = &_scheduler,
                                            .clock = [this] { return _scheduler.now(); },
                                            .keepUnused = std::chrono::minutes{5},
                                            .catalog = ui::testing::corpusCatalog(),
                                            .watcher = [this](std::string const& kind,
                                                              std::string const& body) { return watch(kind, body); }}};
    ui::testing::ScriptedDispatcher _dispatcher{_owner};
    ui::testing::RecordingHost _host;
    ui::testing::RecordingBackend _backend;
    ui::Interpreter _interpreter{_session, _dispatcher, ui::InterpreterOptions{.host = &_host}};
    std::vector<std::unique_ptr<ui::Screen>> _screens;
    std::vector<ui::WatchHolder> _holders;
};

}  // namespace

// Mutations: `removeExtraWatch` leaves a failed watch queued -> the server is asked to hold it for nobody; a watch
// that failed taken for one the server holds, where a queued unwatch cancels its repeat, where the last query on an
// extra-watched record goes, or where the unwatch was queued before the failure came (seed 4880) -> its events are
// lost.
TEST_CASE("ui watch set: the server ends up holding what the client still needs", "[ui][interpreter][cache]") {
    std::vector<std::uint32_t> seeds(300);
    std::iota(seeds.begin(), seeds.end(), 1U);
    seeds.insert(seeds.end(), {905U, 3751U, 4880U});
    for (std::uint32_t const seed : seeds) {
        CAPTURE(seed);
        Rig rig{seed};
        for (int step = 0; step < 40; ++step) {
            rig.step();
        }
        rig.recover();
        CHECK(rig.held() == rig.wanted());
        rig.leave();
        rig.recover();
        CHECK(rig.wanted().empty());
        CHECK(rig.held().empty());
    }
}
