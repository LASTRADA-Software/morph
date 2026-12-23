// SPDX-License-Identifier: Apache-2.0

// The protocol client both socket backends run, driven through a transport
// that records what it is asked to do. Each case names the rule of
// docs/spec/core/protocol_client.md it holds the client to.

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstdint>
#include <memory>
#include <morph/core/completion.hpp>
#include <morph/core/detail/protocol_client.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/wire.hpp>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using ::morph::backend::detail::FrameKind;
using ::morph::backend::detail::ProtocolClient;
using ::morph::backend::detail::ProtocolClientConfig;
using ModelId = ::morph::exec::detail::ModelId;

template <class T>
using StateOf = std::shared_ptr<::morph::async::detail::CompletionState<T>>;

template <class T>
StateOf<T> makeState() {
    return std::make_shared<::morph::async::detail::CompletionState<T>>();
}

struct Sent {  // NOLINT(bugprone-exception-escape): a test record; a throwing copy ends the test
    ::morph::wire::Envelope env;
    FrameKind kind;
};

struct FakeTransport final : ::morph::backend::detail::ITransport {
    void open() override { ++opens; }
    bool send(std::string frame, FrameKind kind) override {
        if (!accept) {
            return false;
        }
        sent.push_back({.env = ::morph::wire::decode(frame), .kind = kind});
        return true;
    }
    void armReconnect(std::chrono::milliseconds delay) override { armed.push_back(delay); }
    void wake() noexcept override { ++wakes; }
    void noteOwner(char const* /*site*/) const noexcept override {}

    [[nodiscard]] std::vector<std::string> kinds() const {
        std::vector<std::string> out;
        out.reserve(sent.size());
        for (auto const& entry : sent) {
            out.push_back(entry.env.kind);
        }
        return out;
    }

    int opens = 0;
    int wakes = 0;
    bool accept = true;
    std::vector<Sent> sent;
    std::vector<std::chrono::milliseconds> armed;
};

ProtocolClientConfig config(bool reconnect = true, bool retryFirst = false) {
    ProtocolClientConfig cfg;
    cfg.reconnectEnabled = reconnect;
    cfg.retryFirstConnect = retryFirst;
    cfg.logName = "test";
    return cfg;
}

struct Rig {
    explicit Rig(ProtocolClientConfig cfg = config()) : client{std::make_shared<ProtocolClient>(transport, cfg)} {
        client->start();
    }
    FakeTransport transport;
    std::shared_ptr<ProtocolClient> client;
};

void privateBind(ProtocolClient& client, StateOf<ModelId> const& state, std::string typeId = "M") {
    client.bind({.typeId = std::move(typeId), .factory = nullptr, .contextKey = {}, .primary = {}, .current = {}},
                state);
}

template <class Error, class T>
bool failedWith(StateOf<T> const& state) {
    if (!state->error) {
        return false;
    }
    try {
        std::rethrow_exception(state->error);
    } catch (const Error&) {
        return true;
    } catch (...) {
        return false;
    }
}

/// Exactly a DisconnectedError, not the after-send subtype.
template <class T>
bool unsent(StateOf<T> const& state) {
    return failedWith<::morph::backend::DisconnectedError>(state) &&
           !failedWith<::morph::backend::DisconnectedAfterSendError>(state);
}

std::string helloBody(std::vector<std::string_view> const& capabilities) {
    std::string body = R"({"min":1,"max":1,"capabilities":[)";
    for (std::size_t i = 0; i < capabilities.size(); ++i) {
        body += (i == 0 ? "\"" : ",\"") + std::string{capabilities[i]} + "\"";
    }
    return body + "]}";
}

void reply(ProtocolClient& client, ::morph::wire::Envelope const& env) {
    client.onMessage(::morph::wire::encode(env));
}

/// Answers the connect's hello, advertising @p capabilities.
void answerHello(ProtocolClient& client, FakeTransport const& transport,
                 std::vector<std::string_view> const& capabilities) {
    auto const hello = transport.sent.front().env;
    REQUIRE(hello.kind == "hello");
    reply(client, ::morph::wire::makeOk(hello.callId, helloBody(capabilities)));
}

std::shared_ptr<void> throwingDeserialize(std::string_view /*body*/) { throw std::invalid_argument{"bad body"}; }

::morph::wire::Envelope executeEnvelope() {
    ::morph::wire::Envelope env;
    env.kind = "execute";
    return env;
}

// A completion's owner that runs each task where it is posted, as the inline executor does, but is serial, as an
// owner must be: every settle and attach in these tests happens on the one test thread, so a continuation runs inside
// the call that settled it.
class SerialInlineExecutor final : public ::morph::exec::IExecutor {
public:
    void post(std::function<void()> task) override { task(); }
};

}  // namespace
TEST_CASE(
    "ProtocolClient: with reconnect off, a private bind or request after an established connection drops "
    "settles with DisconnectedError",
    "[protocol_client][states]") {
    Rig const rig{config(/*reconnect=*/false)};
    rig.client->onOpened();
    rig.client->onClosed();
    CHECK(rig.client->state() == ProtocolClient::State::Over);

    auto bind = makeState<ModelId>();
    privateBind(*rig.client, bind);
    auto request = makeState<::morph::wire::Envelope>();
    rig.client->request(::morph::wire::makeHello(), request);
    CHECK(unsent(bind));
    CHECK(unsent(request));
    CHECK(rig.transport.armed.empty());
}

TEST_CASE("ProtocolClient: a first open refused without retryFirstConnect is final, and what was held for it rejects",
          "[protocol_client][states]") {
    Rig const rig;
    auto held = makeState<ModelId>();
    privateBind(*rig.client, held);
    REQUIRE_FALSE(held->settled.load());
    rig.client->onClosed();
    CHECK(rig.client->state() == ProtocolClient::State::Over);
    CHECK(unsent(held));
    CHECK(rig.transport.armed.empty());
}

TEST_CASE(
    "ProtocolClient: with retryFirstConnect, the calls held across a failed first attempt are sent after the "
    "hello once one succeeds, in the order made",
    "[protocol_client][states]") {
    Rig rig{config(true, /*retryFirst=*/true)};
    auto first = makeState<ModelId>();
    auto second = makeState<ModelId>();
    privateBind(*rig.client, first, "First");
    rig.client->onClosed();
    CHECK(rig.client->state() == ProtocolClient::State::Waiting);
    REQUIRE(rig.transport.armed.size() == 1U);
    privateBind(*rig.client, second, "Second");
    CHECK_FALSE(first->settled.load());

    rig.client->onReconnectDue();
    CHECK(rig.transport.opens == 2);
    rig.client->onOpened();
    REQUIRE(rig.transport.kinds() == std::vector<std::string>{"hello", "register", "register"});
    CHECK(rig.transport.sent[1].env.typeId == "First");
    CHECK(rig.transport.sent[2].env.typeId == "Second");
}

TEST_CASE(
    "ProtocolClient: while waiting to reconnect, a keyed bind, a promote, a listing and a negotiation reject "
    "with DisconnectedError, and a private bind is held",
    "[protocol_client][states]") {
    Rig rig;
    rig.client->onOpened();
    rig.client->onClosed();
    REQUIRE(rig.client->state() == ProtocolClient::State::Waiting);
    rig.transport.sent.clear();

    auto keyed = makeState<ModelId>();
    rig.client->bind({.typeId = "M", .factory = nullptr, .contextKey = {}, .primary = "k", .current = {}}, keyed);
    auto promote = makeState<ModelId>();
    rig.client->promote({.mid = ModelId{7}, .typeId = "M", .primary = "k"}, promote);
    auto listing = makeState<std::vector<std::string>>();
    rig.client->instances("M", listing);
    auto negotiation = makeState<::morph::wire::ProtocolNegotiationResult>();
    rig.client->negotiate(negotiation);
    auto held = makeState<ModelId>();
    privateBind(*rig.client, held);

    CHECK(unsent(keyed));
    CHECK(unsent(promote));
    CHECK(unsent(listing));
    CHECK(unsent(negotiation));
    CHECK_FALSE(held->settled.load());
    CHECK(rig.transport.sent.empty());
}

TEST_CASE(
    "ProtocolClient: a connect sends the hello, then the held calls, then runs the connect handler, then posts "
    "the reconnect handler",
    "[protocol_client][order]") {
    Rig rig;
    rig.client->onOpened();
    rig.client->onClosed();
    auto held = makeState<ModelId>();
    privateBind(*rig.client, held);
    rig.transport.sent.clear();

    std::vector<std::string> seenByConnectHandler;
    rig.client->setConnectHandler([&] { seenByConnectHandler = rig.transport.kinds(); });
    ::morph::exec::MainThreadExecutor exec;
    bool reconnected = false;
    rig.client->setReconnectHandler([&] { reconnected = true; }, &exec);
    rig.client->onReconnectDue();
    rig.client->onOpened();
    CHECK(seenByConnectHandler == std::vector<std::string>{"hello", "register"});
    CHECK_FALSE(reconnected);
    exec.drain();
    CHECK(reconnected);
}

TEST_CASE(
    "ProtocolClient: the disconnect handler runs once when an established connection drops, never for a "
    "failed attempt",
    "[protocol_client][handlers]") {
    Rig const rig;
    int drops = 0;
    rig.client->setDisconnectHandler([&] { ++drops; });
    rig.client->onClosed();  // a first attempt that failed: Over, no handler
    CHECK(drops == 0);

    Rig const retried{config(true, true)};
    retried.client->setDisconnectHandler([&] { ++drops; });
    retried.client->onClosed();
    retried.client->onReconnectDue();
    retried.client->onOpened();
    retried.client->onClosed();
    CHECK(drops == 1);
    retried.client->onReconnectDue();
    retried.client->onClosed();  // the retry failed
    CHECK(drops == 1);
}

TEST_CASE("ProtocolClient: a connect or disconnect handler that throws is logged, and the client carries on",
          "[protocol_client][handlers]") {
    Rig const rig;
    rig.client->setConnectHandler([] { throw std::runtime_error{"connect boom"}; });
    rig.client->setDisconnectHandler([] { throw std::runtime_error{"disconnect boom"}; });
    REQUIRE_NOTHROW(rig.client->onOpened());
    CHECK(rig.client->state() == ProtocolClient::State::Connected);
    REQUIRE_NOTHROW(rig.client->onClosed());
    CHECK(rig.client->state() == ProtocolClient::State::Waiting);
    CHECK(rig.transport.armed.size() == 1U);
}

TEST_CASE(
    "ProtocolClient: a drop fails a sent execute with DisconnectedAfterSendError and a control call with "
    "DisconnectedError",
    "[protocol_client][drop]") {
    Rig const rig;
    rig.client->onOpened();
    auto exec = makeState<std::shared_ptr<void>>();
    ::morph::wire::Envelope env;
    env.kind = "execute";
    rig.client->execute(env, exec, nullptr, nullptr);
    auto bind = makeState<ModelId>();
    privateBind(*rig.client, bind);
    rig.client->onClosed();
    CHECK(failedWith<::morph::backend::DisconnectedAfterSendError>(exec));
    CHECK(unsent(bind));
}

TEST_CASE("ProtocolClient: an execute the transport refuses to write settles as unsent and is not filed",
          "[protocol_client][drop]") {
    Rig rig;
    rig.client->onOpened();
    rig.transport.accept = false;
    auto exec = makeState<std::shared_ptr<void>>();
    ::morph::wire::Envelope env;
    env.kind = "execute";
    rig.client->execute(env, exec, nullptr, nullptr);
    CHECK(unsent(exec));
}

TEST_CASE("ProtocolClient: an err reply to a control call rejects with \"<what> failed: <message>\"",
          "[protocol_client][replies]") {
    Rig rig;
    rig.client->onOpened();
    auto bind = makeState<ModelId>();
    rig.client->bind({.typeId = "M", .factory = nullptr, .contextKey = {}, .primary = "k", .current = ModelId{3}},
                     bind);
    auto const& sent = rig.transport.sent.back().env;
    REQUIRE(sent.kind == "attach");
    reply(*rig.client, ::morph::wire::makeErr("no such key", sent.callId));
    REQUIRE(bind->error);
    try {
        std::rethrow_exception(bind->error);
    } catch (const std::runtime_error& exc) {
        CHECK(std::string{exc.what()} == "attach failed: no such key");
    }
}

TEST_CASE(
    "ProtocolClient: once the hello reply names binaryFrames, calls go out as binary messages, and a drop "
    "returns them to text",
    "[protocol_client][frames]") {
    Rig rig;
    rig.client->onOpened();
    REQUIRE(rig.transport.sent.size() == 1U);
    auto const hello = rig.transport.sent.front().env;
    REQUIRE(hello.kind == "hello");
    reply(*rig.client, ::morph::wire::makeOk(hello.callId, helloBody({::morph::wire::kCapabilityBinaryFrames})));
    auto listing = makeState<std::vector<std::string>>();
    rig.client->instances("M", listing);
    CHECK(rig.transport.sent.back().kind == FrameKind::Binary);

    rig.client->onClosed();
    rig.client->onReconnectDue();
    rig.client->onOpened();
    CHECK(rig.transport.sent.back().env.kind == "hello");
    CHECK(rig.transport.sent.back().kind == FrameKind::Text);
}

TEST_CASE("ProtocolClient: a requested stop sends a cancel only when the server advertised it",
          "[protocol_client][cancel]") {
    for (bool const advertised : {false, true}) {
        Rig rig;
        rig.client->onOpened();
        auto const hello = rig.transport.sent.front().env;
        reply(*rig.client,
              ::morph::wire::makeOk(
                  hello.callId, helloBody(advertised ? std::vector<std::string_view>{::morph::wire::kCapabilityCancel}
                                                     : std::vector<std::string_view>{})));
        auto stop = std::make_shared<::core::async::StopSource>();
        auto exec = makeState<std::shared_ptr<void>>();
        ::morph::wire::Envelope env;
        env.kind = "execute";
        rig.client->execute(env, exec, nullptr, stop);
        auto const executeId = rig.transport.sent.back().env.callId;
        stop->request_stop();
        CHECK(rig.transport.wakes == 1);
        rig.client->drainStops();
        bool const cancelled = rig.transport.sent.back().env.kind == "cancel";
        CHECK(cancelled == advertised);
        if (cancelled) {
            CHECK(rig.transport.sent.back().env.cancelCallId == executeId);
        }
    }
}

TEST_CASE("ProtocolClient: close settles every call, and every entry point after it does nothing",
          "[protocol_client][close]") {
    Rig const rig;
    rig.client->onOpened();
    auto exec = makeState<std::shared_ptr<void>>();
    ::morph::wire::Envelope env;
    env.kind = "execute";
    rig.client->execute(env, exec, nullptr, nullptr);
    rig.client->close();
    CHECK(failedWith<::morph::backend::DisconnectedAfterSendError>(exec));
    CHECK(rig.client->state() == ProtocolClient::State::Closed);
    auto const sentBefore = rig.transport.sent.size();
    rig.client->onOpened();
    rig.client->onClosed();
    rig.client->onReconnectDue();
    auto late = makeState<ModelId>();
    privateBind(*rig.client, late);
    CHECK(unsent(late));
    CHECK(rig.transport.sent.size() == sentBefore);
    CHECK(rig.transport.armed.empty());
    CHECK(rig.transport.opens == 1);
}

TEST_CASE("ProtocolClient: a stop requested from a settled execute's continuation reaches no wake",
          "[protocol_client][cancel][lifetime]") {
    for (bool const viaDrop : {false, true}) {
        INFO("settled by " << (viaDrop ? "a drop" : "its reply"));
        Rig const rig;
        rig.client->onOpened();
        auto stop = std::make_shared<::core::async::StopSource>();
        auto state = makeState<std::shared_ptr<void>>();
        int wakesSeen = -1;
        // The continuation stands for one that destroys the backend: after the settle, a stop must not reach the
        // transport through a stop callback still registered.
        auto const observe = [&] {
            stop->request_stop();
            wakesSeen = rig.transport.wakes;
        };
        SerialInlineExecutor owner;
        ::morph::async::Completion<std::shared_ptr<void>> completion{state, &owner};
        completion.then([&](const std::shared_ptr<void>&) { observe(); }).onError([&](const std::exception_ptr&) {
            observe();
        });
        rig.client->execute(executeEnvelope(), state, nullptr, stop);
        if (viaDrop) {
            rig.client->onClosed();
        } else {
            reply(*rig.client, ::morph::wire::makeOk(rig.transport.sent.back().env.callId, "{}"));
        }
        CHECK(wakesSeen == 0);
    }
}

TEST_CASE("ProtocolClient: a stop requested before the hello reply sends its cancel once the reply advertises it",
          "[protocol_client][cancel]") {
    Rig const rig;
    rig.client->onOpened();
    auto stop = std::make_shared<::core::async::StopSource>();
    auto exec = makeState<std::shared_ptr<void>>();
    rig.client->execute(executeEnvelope(), exec, nullptr, stop);
    auto const executeId = rig.transport.sent.back().env.callId;
    stop->request_stop();
    rig.client->drainStops();
    REQUIRE(rig.transport.sent.back().env.kind == "execute");

    answerHello(*rig.client, rig.transport, {::morph::wire::kCapabilityCancel});
    REQUIRE(rig.transport.sent.back().env.kind == "cancel");
    CHECK(rig.transport.sent.back().env.cancelCallId == executeId);
}

TEST_CASE(
    "ProtocolClient: an undecodable message cancels each execute on the server and rejects every call with a "
    "protocol error",
    "[protocol_client][replies]") {
    Rig const rig;
    rig.client->onOpened();
    answerHello(*rig.client, rig.transport, {::morph::wire::kCapabilityCancel});
    auto exec = makeState<std::shared_ptr<void>>();
    rig.client->execute(executeEnvelope(), exec, nullptr, nullptr);
    auto const executeId = rig.transport.sent.back().env.callId;
    auto bind = makeState<ModelId>();
    privateBind(*rig.client, bind);

    rig.client->onMessage("this is not an envelope");
    REQUIRE(rig.transport.sent.back().env.kind == "cancel");
    CHECK(rig.transport.sent.back().env.cancelCallId == executeId);
    for (auto const& error : {exec->error, bind->error}) {
        REQUIRE(error);
        try {
            std::rethrow_exception(error);
        } catch (const std::runtime_error& exc) {
            CHECK(std::string{exc.what()} == "protocol error: server sent a message that is not a valid envelope");
        }
    }
    CHECK(rig.client->state() == ProtocolClient::State::Connected);
}

TEST_CASE(
    "ProtocolClient: cancelPending cancels each execute on the server and rejects pending and held calls with "
    "its exception",
    "[protocol_client][cancel]") {
    Rig const rig;
    rig.client->onOpened();
    answerHello(*rig.client, rig.transport, {::morph::wire::kCapabilityCancel});
    auto exec = makeState<std::shared_ptr<void>>();
    rig.client->execute(executeEnvelope(), exec, nullptr, nullptr);
    auto const executeId = rig.transport.sent.back().env.callId;
    auto bind = makeState<ModelId>();
    privateBind(*rig.client, bind);
    rig.client->cancelPending(std::make_exception_ptr(std::logic_error{"switched"}));
    REQUIRE(rig.transport.sent.back().env.kind == "cancel");
    CHECK(rig.transport.sent.back().env.cancelCallId == executeId);
    CHECK(failedWith<std::logic_error>(exec));
    CHECK(failedWith<std::logic_error>(bind));

    Rig const down;
    auto held = makeState<ModelId>();
    privateBind(*down.client, held);
    down.client->cancelPending(std::make_exception_ptr(std::logic_error{"switched"}));
    CHECK(failedWith<std::logic_error>(held));
    down.client->onOpened();
    CHECK(down.transport.kinds() == std::vector<std::string>{"hello"});
}

TEST_CASE("ProtocolClient: a call a rejected continuation files during a drop is held for the next connect",
          "[protocol_client][states]") {
    Rig rig;
    rig.client->onOpened();
    auto first = makeState<ModelId>();
    auto again = makeState<ModelId>();
    SerialInlineExecutor owner;
    ::morph::async::Completion<ModelId> completion{first, &owner};
    // As a Bridge re-binds from a failed bind's continuation: the new bind meets the state the drop set.
    completion.then([](const ModelId&) {}).onError([&](const std::exception_ptr&) {
        privateBind(*rig.client, again, "Again");
    });
    privateBind(*rig.client, first);
    rig.client->onClosed();
    REQUIRE(unsent(first));
    CHECK_FALSE(again->settled.load());

    rig.transport.sent.clear();
    rig.client->onReconnectDue();
    rig.client->onOpened();
    REQUIRE(rig.transport.kinds() == std::vector<std::string>{"hello", "register"});
    CHECK(rig.transport.sent.back().env.typeId == "Again");
}

TEST_CASE("ProtocolClient: the reconnect delay grows by the multiplier to its cap and resets on a connect",
          "[protocol_client][backoff]") {
    auto cfg = config();
    cfg.initialReconnectDelay = std::chrono::milliseconds{100};
    cfg.maxReconnectDelay = std::chrono::milliseconds{300};
    cfg.backoffMultiplier = 2.0;
    Rig const rig{cfg};
    rig.client->onOpened();
    rig.client->onClosed();
    for (int attempt = 0; attempt < 3; ++attempt) {
        rig.client->onReconnectDue();
        rig.client->onClosed();
    }
    rig.client->onReconnectDue();
    rig.client->onOpened();
    rig.client->onClosed();
    using std::chrono::milliseconds;
    CHECK(rig.transport.armed == std::vector<milliseconds>{milliseconds{100}, milliseconds{200}, milliseconds{300},
                                                           milliseconds{300}, milliseconds{100}});
}

TEST_CASE("ProtocolClient: a deserializer that throws settles the execute with what it threw",
          "[protocol_client][replies]") {
    Rig const rig;
    rig.client->onOpened();
    auto exec = makeState<std::shared_ptr<void>>();
    rig.client->execute(executeEnvelope(), exec, &throwingDeserialize, nullptr);
    reply(*rig.client, ::morph::wire::makeOk(rig.transport.sent.back().env.callId, "{}"));
    CHECK(failedWith<std::invalid_argument>(exec));
}

TEST_CASE(
    "ProtocolClient: a drop while a negotiation's hello is in flight rejects it, and the next connect sends "
    "the hello again",
    "[protocol_client][hello]") {
    auto cfg = config();
    cfg.helloOnConnect = false;
    Rig rig{cfg};
    rig.client->onOpened();
    auto negotiation = makeState<::morph::wire::ProtocolNegotiationResult>();
    rig.client->negotiate(negotiation);
    REQUIRE(rig.transport.kinds() == std::vector<std::string>{"hello"});
    rig.client->onClosed();
    CHECK(unsent(negotiation));

    rig.transport.sent.clear();
    rig.client->onReconnectDue();
    rig.client->onOpened();
    CHECK(rig.transport.kinds() == std::vector<std::string>{"hello"});
}

TEST_CASE("ProtocolClient: a negotiation refused while down does not ask for a hello on later connects",
          "[protocol_client][hello]") {
    auto cfg = config();
    cfg.helloOnConnect = false;
    Rig const rig{cfg};
    auto negotiation = makeState<::morph::wire::ProtocolNegotiationResult>();
    rig.client->negotiate(negotiation);
    CHECK(unsent(negotiation));
    rig.client->onOpened();
    CHECK(rig.transport.sent.empty());
}
