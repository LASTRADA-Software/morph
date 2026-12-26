// SPDX-License-Identifier: Apache-2.0
//
// The client's side of a chat under any order of what can happen to it: replies late, wrong or lost, events, lost
// connections, sign-outs. Whatever the order, each dictation is answered once and nothing is running once forgotten.

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <morph/core/wire.hpp>
#include <morph/session/session.hpp>
#include <morph/ui/chat/client.hpp>
#include <morph/ui/chat/protocol.hpp>
#include <morph/ui/service_client.hpp>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace ui = morph::ui;
namespace chat = morph::ui::chat;
namespace wire = morph::wire;

struct Sent {
    wire::Envelope request;
    std::function<void(ui::ExchangeReply)> done;
};

class Steps {
public:
    // Every other seed drives a client given none of the callbacks a host may leave out.
    explicit Steps(std::uint32_t seed) : _random{seed}, _bare{seed % 2 == 0} {
        ui::Exchange exchange = [this](wire::Envelope request, std::function<void(ui::ExchangeReply)> done) {
            if (below(20) == 0) {
                throw std::runtime_error{"no transport"};
            }
            _sent.push_back({.request = std::move(request), .done = std::move(done)});
        };
        _client = _bare ? std::make_unique<chat::ChatClient>(std::move(exchange), nullptr, nullptr)
                        : std::make_unique<chat::ChatClient>(
                              std::move(exchange), [] { return morph::session::Context{}; }, [this] { ++changes; });
        if (!_bare) {
            _client->onUndelivered([] { return std::string{"not delivered"}; });
            _client->onConnection([this] { return _connection; });
            _client->onDraft([this](chat::ChatClient::DraftProposal const& proposal) {
                CHECK(proposal.screenId == "s");
                CHECK(proposal.document == "draft");
                CHECK(++drafts[proposal.origin] == 1);
            });
        }
    }

    chat::ChatClient& client() { return *_client; }

    // One thing that can happen; the client's state is read where it says what must follow.
    void step() {
        switch (below(12)) {
            case 0:
                startTurn();
                break;
            case 1:
                dictate();
                break;
            case 2:
                _connection += below(2);
                _client->reconnected();
                break;
            case 3:
                _client->deliverEvent({.topic = std::string{below(3) == 0 ? "other" : wire::kResyncTopic},
                                       .payload = glz::raw_json{"{}"}});
                break;
            case 4:
                _client->deliverEvent({.topic = std::string{chat::kChatTopic}, .payload = glz::raw_json{turnEvent()}});
                break;
            case 5:
                _client->deliverEvent(
                    {.topic = std::string{chat::kChatTopic}, .payload = glz::raw_json{transcriptionEvent()}});
                break;
            case 6:
                other();
                break;
            default:
                answerOne();
                break;
        }
    }

    // Ends everything: what is still out is lost, and the client is told to forget.
    void finish() {
        _client->forget();
        CHECK_FALSE(_client->running());
        CHECK(_client->entries().empty());
        CHECK(open == 0);
        while (!_sent.empty()) {
            answer(std::unexpected(std::string{"gone"}));
        }
        CHECK(open == 0);
        CHECK_FALSE(_client->running());
    }

    // NOLINTBEGIN(cppcoreguidelines-non-private-member-variables-in-classes): counts the test reads at the end.
    int changes = 0;
    // The dictations not answered yet, and how often each turn's draft was handed on.
    int open = 0;
    std::map<std::uint64_t, int> drafts;
    // NOLINTEND(cppcoreguidelines-non-private-member-variables-in-classes)

private:
    std::size_t below(std::size_t count) { return _random() % count; }

    void startTurn() {
        chat::TurnRequest request;
        request.screenId = "s";
        request.identity = below(2) == 0 ? "1" : "2";
        request.text = "hello";
        bool const ran = _client->running();
        std::size_t const before = _sent.size();
        _client->send(request, ++_origin);
        // A second turn is not even sent.
        CHECK((!ran || _sent.size() == before));
    }

    void dictate() {
        ++open;
        auto once = std::make_shared<bool>(false);
        _client->transcribe("wav", std::nullopt, [this, once](std::expected<std::string, std::string> const&) {
            CHECK_FALSE(std::exchange(*once, true));
            --open;
        });
        CHECK(open <= 1);
    }

    void other() {
        switch (below(8)) {
            case 0:
                _client->cancel();
                break;
            case 1:
                _client->note("a note");
                CHECK(_client->entries().back().text == "a note");
                break;
            case 2:
                _client->selectConversation("s", below(2) == 0 ? "1" : "2");
                break;
            case 3:
                _client->probe();
                break;
            case 4:
                _client->end(below(2) == 0 ? std::function<void()>{} : std::function<void()>{[] {}});
                CHECK_FALSE(_client->running());
                break;
            case 5:
                _client->handOver();
                CHECK((!_client->running() && open == 0));
                break;
            default:
                break;
        }
    }

    std::string turnEvent() {
        static constexpr std::array<std::string_view, 6> kKinds{"text", "text", "tool", "draft", "done", "failed"};
        chat::TurnEvent event;
        event.turnId = below(8) == 0 ? 99 : _turn;
        event.seq = below(3) == 0 ? _seq : ++_seq;
        event.kind = kKinds.at(below(kKinds.size()));
        event.text = event.kind == "draft" ? "draft" : "t";
        event.newRound = below(3) == 0;
        return below(10) == 0 ? "3" : chat::writeMessage(event);
    }

    std::string transcriptionEvent() {
        chat::TranscriptionEvent event;
        event.state.id = below(4) == 0 ? 99 : _transcription;
        return chat::writeMessage(event);
    }

    std::string state() {
        chat::TurnState state;
        state.turnId = below(10) == 0 ? 99 : _turn;
        state.seq = below(3) == 0 ? 0 : _seq;
        state.status = below(3) == 0 ? chat::TurnStatus::Done : chat::TurnStatus::Running;
        state.text = below(2) == 0 ? "" : "text";
        if (below(2) == 0) {
            state.steps.push_back({.name = "tool", .ok = true, .message = {}, .arguments = "{}"});
        }
        if (below(2) == 0) {
            state.parts.push_back({.kind = "text", .text = below(2) == 0 ? "" : "part", .step = {}});
        }
        if (below(3) == 0) {
            state.draft = "draft";
        }
        if (below(2) == 0) {
            state.dictation = chat::DictationOffer{.maxSeconds = below(2), .maxBytes = below(2)};
        }
        if (below(2) == 0) {
            state.maxDraftBytes = 5;
        }
        return chat::writeMessage(state);
    }

    std::string transcriptionState() {
        chat::TranscriptionState state;
        state.id = _transcription;
        state.status = std::array{chat::TranscriptionStatus::Running, chat::TranscriptionStatus::Done,
                                  chat::TranscriptionStatus::Failed}
                           .at(below(3));
        if (below(2) == 0) {
            state.text = "said";
            state.error = "failed";
        }
        return chat::writeMessage(state);
    }

    // What a server could answer @p kind with.
    std::string bodyFor(std::string_view kind) {
        if (kind == chat::kTurnKind) {
            _seq = 0;
            ++_turn;
            return chat::writeMessage(chat::TurnAccepted{.turnId = below(6) == 0 ? 0 : _turn});
        }
        if (kind == chat::kStateKind) {
            return state();
        }
        if (kind == chat::kTranscribeKind) {
            return chat::writeMessage(chat::TranscribeAccepted{.id = below(6) == 0 ? 0 : ++_transcription});
        }
        return kind == chat::kTranscriptionKind ? transcriptionState() : std::string{};
    }

    void answer(ui::ExchangeReply const& reply) {
        std::size_t const at = below(std::min<std::size_t>(_sent.size(), 3));
        Sent const one = std::move(_sent.at(at));
        _sent.erase(_sent.begin() + static_cast<std::ptrdiff_t>(at));
        one.done(reply);
    }

    void answerOne() {
        if (_sent.empty()) {
            return;
        }
        switch (below(8)) {
            case 0:
                answer(std::unexpected(std::string{"lost"}));
                break;
            case 1:
                answer(wire::makeErr("refused", 0));
                break;
            case 2:
                answer(wire::makeOk(0, "not json"));
                break;
            default: {
                // Replies come in the order the requests went, so the body suits the request it answers.
                Sent const one = std::move(_sent.front());
                _sent.erase(_sent.begin());
                one.done(wire::makeOk(0, bodyFor(one.request.kind)));
                break;
            }
        }
    }

    std::mt19937 _random;
    bool _bare;
    std::vector<Sent> _sent;
    std::uint64_t _connection = 1;
    std::uint64_t _origin = 0;
    std::uint64_t _turn = 0;
    std::uint64_t _seq = 0;
    std::uint64_t _transcription = 0;
    std::unique_ptr<chat::ChatClient> _client;
};

}  // namespace

// Mutations: in `ChatClient::forget`, leave the dictation waiting (it is never answered); in `settle`, hand the draft
// on before the turn is let go and again after.
TEST_CASE("chat client: whatever happens in whatever order, each dictation is answered once", "[ui][chat][client]") {
    std::uint32_t const seed = GENERATE(range(1U, 41U));
    CAPTURE(seed);
    Steps steps{seed};
    for (int step = 0; step < 250; ++step) {
        steps.step();
    }
    steps.finish();
}
