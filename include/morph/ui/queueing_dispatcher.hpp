// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "../attributes.hpp"
#include "../core/action_refusal.hpp"
#include "../core/backend.hpp"
#include "../core/completion.hpp"
#include "../core/host_call.hpp"
#include "../core/logger.hpp"
#include "interpreter.hpp"

/// @file
/// The client's offline queue for a document's mutations (spec 5 §5, `"offline": "queue"`): a `Dispatcher` that holds
/// a call that cannot reach the server and settles it when its replay does.

namespace morph::ui {

/// @brief A `Dispatcher` that holds a queued call the server cannot be reached for, and replays it on reconnect.
///
/// A call made with `CallOptions::queueOffline` goes through the wrapped dispatcher. When it fails with
/// `backend::DisconnectedError` it is held, and the completion the caller has stays pending: the mutation stays
/// `pending` and its elements `stale`. Once anything is held, a later queued call joins the back of the queue without
/// being tried, so the server sees the calls in the order they were made. `replay` re-sends the held calls, oldest
/// first and one at a time, and settles each caller's completion with the replay's reply or failure; a replay that
/// cannot reach the server either stops the replay and stays held for the next one. A call without `queueOffline`, and
/// an evaluation, are never held: offline, they fail at once.
///
/// Only a call that was never sent is held. `backend::DisconnectedAfterSendError` says the call reached the transport
/// before it dropped, so the server may have applied it: the caller's completion rejects with it, on the first send
/// and on a replay alike, and a replay goes on with the calls behind it. Sending it again could apply it twice.
///
/// A wrapped channel that throws from `execute` has failed the call, as one whose completion rejects has: a queued
/// call's caller is told through its completion, `backend::DisconnectedError` holds the call, and during a replay the
/// calls behind it go on.
///
/// A held call belongs to the principal who made it, and a replay goes out under whoever is signed in then. So
/// `principalChanged` rejects every held call instead of keeping it for the next principal, and a call on its way at
/// that moment is rejected, not held, when it turns out not to have reached the server.
///
/// Single-threaded: every call, and `replay`, runs on the owner the replies are delivered on. Held calls keep their
/// channel, and with it the model binding, until they settle.
class QueueingDispatcher final : public Dispatcher {
public:
    /// @brief Queues around @p inner, delivering on @p owner.
    /// @param inner The dispatcher calls go through. Borrowed: it must outlive this one and every channel it bound.
    /// @param owner The executor replies are delivered on: the runtime's owner. Borrowed.
    QueueingDispatcher(Dispatcher& inner MORPH_LIFETIMEBOUND, exec::IExecutor* owner MORPH_LIFETIMEBOUND)
        : _inner{&inner}, _state{std::make_shared<State>(owner)} {}

    /// @brief Binds through the wrapped dispatcher.
    /// @param typeId      The model's registered type id.
    /// @param sharing     Private, or shared.
    /// @param instanceKey For a shared binding, the instance key; empty for the model's shared singleton.
    /// @return A channel whose queued calls are held while the server cannot be reached.
    [[nodiscard]] std::shared_ptr<ModelChannel> bind(std::string const& typeId, bridge::BindSharing sharing,
                                                     std::string const& instanceKey) override {
        return std::make_shared<Channel>(_inner->bind(typeId, sharing, instanceKey), _state);
    }

    /// @brief Re-sends the held calls, oldest first, one at a time; each caller's completion settles with its replay.
    ///        A call that still cannot reach the server stops the replay and stays held, with every call after it.
    ///        Nothing happens while a replay is already running.
    void replay() { State::next(_state); }

    /// @brief The code of the refusal a held call is rejected with once another principal is signed in.
    static constexpr std::string_view kPrincipalChangedCode = "morph.offline.principalChanged";

    /// @brief Rejects every held call with a `model::ActionRefusal` of `kPrincipalChangedCode`: another principal is
    ///        signed in, or none, and must not send what this one made. Call it before the new session is installed.
    ///
    /// A call whose replay is under way was sent for the principal who made it, and settles with its reply.
    void principalChanged() { State::principalChanged(_state); }

    /// @brief How many calls are held.
    /// @return The count.
    [[nodiscard]] std::size_t held() const noexcept { return _state->held.size(); }

    /// @brief Called with the held count whenever it changes, such as for a "waiting to send" indicator.
    /// @param observer The observer; empty for none. What it throws is logged: the queue goes on.
    void setOnHeld(std::function<void(std::size_t)> observer) { _state->observer = std::move(observer); }

private:
    struct Held {
        std::shared_ptr<ModelChannel> channel;
        std::string actionId;
        std::string bodyJson;
        async::Completion<std::string>::Promise promise;
        std::uint64_t era = 0;  // `State::era` when the call was made.
    };

    struct State {
        explicit State(exec::IExecutor* executor) : owner{executor} {}

        exec::IExecutor* owner;
        std::deque<Held> held;
        bool replaying = false;
        std::uint64_t era = 0;  // Moves on with every change of the principal.
        std::function<void(std::size_t)> observer;

        // Holds @p call at the back of the queue.
        void hold(Held call) {
            held.push_back(std::move(call));
            changed();
        }

        void changed() const {
            if (!observer) {
                return;
            }
            // Called between taking a call off the queue and settling it, so a throw let out here would lose the
            // call's outcome and stop the replay.
            try {
                observer(held.size());
            } catch (std::exception const& error) {
                log::logError("offline queue: the held-count observer threw: {}", error.what());
            } catch (...) {
                log::logError("offline queue: the held-count observer threw");
            }
        }

        [[nodiscard]] static std::exception_ptr notSent() {
            return std::make_exception_ptr(
                model::ActionRefusal{std::string{kPrincipalChangedCode},
                                     {},
                                     "This change was made offline by another user, and was not sent."});
        }

        static void principalChanged(std::shared_ptr<State> const& state) {
            ++state->era;
            // The first call stays while its replay is under way: its reply settles it.
            std::deque<Held> dropped;
            while (state->held.size() > (state->replaying ? 1U : 0U)) {
                dropped.push_front(std::move(state->held.back()));
                state->held.pop_back();
            }
            if (dropped.empty()) {
                return;
            }
            state->changed();
            for (Held& call : dropped) {
                call.promise.reject(notSent());
            }
        }

        // Sends the oldest held call; on its reply settles its caller and sends the next.
        static void next(std::shared_ptr<State> const& state) {
            if (state->replaying || state->held.empty()) {
                return;
            }
            state->replaying = true;
            Held const& front = state->held.front();
            std::weak_ptr<State> const weak = state;
            auto sent = async::callHost(*state->owner, [&front] {
                return front.channel->execute(front.actionId, front.bodyJson, CallOptions{});
            });
            sent.then([weak](std::string const& reply) {
                    if (auto const held = weak.lock()) {
                        settle(held, [&reply](Held& call) { call.promise.resolve(reply); });
                    }
                })
                .onError([weak](std::exception_ptr const& error) {
                    auto const held = weak.lock();
                    if (!held) {
                        return;
                    }
                    if (isOffline(error) && held->held.front().era != held->era) {
                        settle(held, [](Held& call) { call.promise.reject(notSent()); });
                        return;
                    }
                    if (isOffline(error)) {
                        // Still unreachable: it stays first, and the next replay starts with it.
                        held->replaying = false;
                        return;
                    }
                    settle(held, [&error](Held& call) { call.promise.reject(error); });
                });
        }

        // Settles the oldest held call, drops it and replays the next.
        static void settle(std::shared_ptr<State> const& state, std::function<void(Held&)> const& outcome) {
            Held call = std::move(state->held.front());
            state->held.pop_front();
            state->replaying = false;
            state->changed();
            outcome(call);
            next(state);
        }
    };

    class Channel final : public ModelChannel {
    public:
        Channel(std::shared_ptr<ModelChannel> inner, std::shared_ptr<State> state)
            : _inner{std::move(inner)}, _state{std::move(state)} {}

        [[nodiscard]] ChannelFacts facts() const override { return _inner->facts(); }

        [[nodiscard]] async::Completion<std::string> execute(std::string const& actionId, std::string const& bodyJson,
                                                             CallOptions options) override {
            if (!options.queueOffline || options.evaluate) {
                return _inner->execute(actionId, bodyJson, options);
            }
            auto [held, promise] = async::Completion<std::string>::makeSettleable(_state->owner);
            if (!_state->held.empty()) {
                // Behind calls already waiting: sending it now would overtake them.
                _state->hold(Held{.channel = _inner,
                                  .actionId = actionId,
                                  .bodyJson = bodyJson,
                                  .promise = std::move(promise),
                                  .era = _state->era});
                return std::move(held);
            }
            auto const settle = std::make_shared<async::Completion<std::string>::Promise>(std::move(promise));
            std::weak_ptr<State> const weak = _state;
            auto sent = async::callHost(*_state->owner, [&] { return _inner->execute(actionId, bodyJson, options); });
            sent.then([settle](std::string const& reply) { settle->resolve(reply); })
                .onError([inner = _inner, weak, settle, actionId, bodyJson,
                          era = _state->era](std::exception_ptr const& error) {
                    auto const state = weak.lock();
                    if (state && isOffline(error)) {
                        if (era != state->era) {
                            settle->reject(State::notSent());
                            return;
                        }
                        state->hold(Held{.channel = inner,
                                         .actionId = actionId,
                                         .bodyJson = bodyJson,
                                         .promise = std::move(*settle),
                                         .era = era});
                        return;
                    }
                    settle->reject(error);
                });
            return std::move(held);
        }

    private:
        std::shared_ptr<ModelChannel> _inner;
        std::shared_ptr<State> _state;
    };

    [[nodiscard]] static bool isOffline(std::exception_ptr const& error) {
        try {
            std::rethrow_exception(error);
        } catch (backend::DisconnectedAfterSendError const&) {
            // The server may have applied it: sending it again could apply it twice.
            return false;
        } catch (backend::DisconnectedError const&) {
            return true;
        } catch (wire::NotRunError const&) {
            // The server was reached and ran nothing: it is as good as unreachable for this call.
            return true;
        } catch (...) {
            return false;
        }
    }

    Dispatcher* _inner;
    std::shared_ptr<State> _state;
};

}  // namespace morph::ui
