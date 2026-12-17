// SPDX-License-Identifier: Apache-2.0
//
// `async::callHost` and `async::settleWith`: what a host's callable does wrong arrives as a rejection, so a producer
// that owes someone an answer pays it on every exit.

#include <catch2/catch_test_macros.hpp>
#include <exception>
#include <morph/core/completion.hpp>
#include <morph/core/host_call.hpp>
#include <morph/testing/step_executor.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

namespace {

using IntCompletion = morph::async::Completion<int>;

/// What a completion settled with.
struct Settled {
    std::optional<int> value;
    std::string failure;
};

std::string textOf(std::exception_ptr const& error) {
    try {
        std::rethrow_exception(error);
    } catch (std::exception const& caught) {
        return caught.what();
    } catch (...) {
        return "not a std::exception";
    }
}

void watch(IntCompletion completion, Settled& into) {
    completion.then([&into](int value) { into.value = value; }).onError([&into](std::exception_ptr const& error) {
        into.failure = textOf(error);
    });
}

}  // namespace

TEST_CASE("callHost returns what the call returned", "[completion][host-call]") {
    morph::testing::StepExecutor owner;
    auto [made, promise] = IntCompletion::makeSettleable(&owner);
    auto const* const state = made.state().get();
    IntCompletion returned = morph::async::callHost(owner, [&made] { return std::move(made); });
    CHECK(returned.state().get() == state);
    Settled settled;
    watch(std::move(returned), settled);
    promise.resolve(4);
    owner.runAll();
    CHECK(settled.value == 4);
}

TEST_CASE("callHost turns a throw into a rejection, delivered on the owner and not inside the call",
          "[completion][host-call]") {
    morph::testing::StepExecutor owner;
    Settled settled;
    SECTION("a std::exception") {
        watch(morph::async::callHost(owner, []() -> IntCompletion { throw std::runtime_error{"refused"}; }), settled);
        CHECK(settled.failure.empty());
        owner.runAll();
        CHECK(settled.failure == "refused");
    }
    SECTION("anything else") {
        watch(morph::async::callHost(owner, []() -> IntCompletion { throw 7; }), settled);
        owner.runAll();
        CHECK(settled.failure == "not a std::exception");
    }
    CHECK_FALSE(settled.value.has_value());
}

TEST_CASE("callHost rejects an empty completion, which would never settle", "[completion][host-call]") {
    morph::testing::StepExecutor owner;
    Settled settled;
    watch(morph::async::callHost(owner, [] { return IntCompletion{}; }), settled);
    owner.runAll();
    CHECK(settled.failure == "a host's call returned an empty Completion");
}

TEST_CASE("settleWith settles with the value, or with what computing it threw", "[completion][host-call]") {
    morph::testing::StepExecutor owner;
    Settled good;
    Settled bad;
    auto [first, promise] = IntCompletion::makeSettleable(&owner);
    auto [second, other] = IntCompletion::makeSettleable(&owner);
    watch(std::move(first), good);
    watch(std::move(second), bad);
    morph::async::settleWith(promise, [] { return 3; });
    morph::async::settleWith(other, []() -> int { throw std::runtime_error{"no value"}; });
    owner.runAll();
    CHECK(good.value == 3);
    CHECK(good.failure.empty());
    CHECK_FALSE(bad.value.has_value());
    CHECK(bad.failure == "no value");
}
