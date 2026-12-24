// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <algorithm>
#include <any>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <memory>
#include <mutex>
#include <typeindex>
#include <utility>
#include <vector>

#include "../executor.hpp"
#include "../strand.hpp"

/// @file
/// @brief A `Bridge`'s instance subscriptions: at most one callback per
///        (binding, result type), matched at publish time on the binding's
///        *current* instance, so a re-pointed handler's subscriptions follow
///        it; entries whose binding is gone are pruned.
///
/// Templated on the binding type so this header does not depend on
/// `bridge.hpp`, which defines `HandlerBinding` inline: the body touches the
/// binding's `currentId` only inside member functions, instantiated once the
/// type is complete.

namespace morph::bridge::detail {

/// @brief An instance id in a cell that can outlive the binding it belongs to.
///
/// A backend's thread matching a result against the subscriptions reads each
/// subscriber's current id. Locking the `weak_ptr` to the binding for that
/// could make that thread the binding's last owner, and the binding's
/// destructor runs host closures, which belong to the bridge's owner. So the id
/// lives in its own shared cell and the registry keeps the cell.
class InstanceCell {
public:
    /// @brief The current id, readable from any thread.
    /// @return The id; 0 while unbound.
    [[nodiscard]] std::uint64_t load() const noexcept { return _cell->load(); }

    /// @brief Publishes a new id.
    /// @param newId The id; 0 for unbound.
    void store(std::uint64_t newId) noexcept { _cell->store(newId); }

    /// @brief Publishes a new id and returns the one it replaces.
    /// @param newId The id; 0 for unbound.
    /// @return The previous id.
    std::uint64_t exchange(std::uint64_t newId) noexcept { return _cell->exchange(newId); }

    /// @brief The cell itself, for a reader that may outlive the binding.
    /// @return The shared cell; never null.
    [[nodiscard]] std::shared_ptr<const std::atomic<std::uint64_t>> share() const noexcept { return _cell; }

private:
    std::shared_ptr<std::atomic<std::uint64_t>> _cell{std::make_shared<std::atomic<std::uint64_t>>(0U)};
};

/// @brief Tracks, per `Binding`, at most one callback per result type, and
///        delivers matching results to every subscriber attached to the
///        instance a result was produced on.
///
/// Belongs to its `Bridge`'s owner, which alone changes the subscriptions. A
/// backend's thread asks one thing of it, through `queueForOwner`: whether a
/// result it settled has to go through the owner. The mutex is for that
/// question. It covers the list's shape and the queue counts, and no host code
/// — no sink, no sink's destructor — runs while it is held. `hasSubscribers()`
/// reads an atomic and may be asked from any thread.
///
/// @tparam Binding The handler-binding type subscriptions are held against.
///                 Must expose an `InstanceCell currentId` -- the instance id
///                 a result is matched on. `Bridge` instantiates this with
///                 `morph::bridge::detail::HandlerBinding`.
template <typename Binding>
class SubscriptionRegistry {
public:
    /// @brief Registers a result-type subscription for @p binding.
    ///
    /// The subscription is stored against the *binding*, not against a fixed
    /// instance id, and is matched at publish time by comparing the binding's
    /// current instance. Re-pointing a handler therefore moves its
    /// subscriptions with it, which is what makes "tell me about the account
    /// I am looking at" keep working when the user switches accounts.
    ///
    /// @param binding Handler binding that owns the subscription.
    /// @param type    Result type being subscribed to.
    /// @param sink    Type-erased delivery callback; receives the boxed result.
    /// @param exec    Executor the callback is delivered on.
    void addSubscription(const std::shared_ptr<Binding>& binding, std::type_index type,
                         std::function<void(const std::any&)> sink, ::morph::exec::IExecutor* exec) {
        for (auto& entry : _subscriptions) {
            if (entry.belongsTo(binding) && entry.type == type) {
                // One callback per (handler, result type). The old sink goes
                // out with the parameter, once the entry is whole again: its
                // destructor is host code and may come back here.
                entry.sink.swap(sink);
                entry.exec = exec;
                return;
            }
        }
        std::scoped_lock const lock{_mutex};
        _subscriptions.emplace_back(binding, type, std::move(sink), exec);
        _count.store(_subscriptions.size(), std::memory_order_relaxed);
    }

    /// @brief Removes @p binding's subscription for @p type, if any.
    /// @param binding Handler binding that owns the subscription.
    /// @param type    Result type to stop hearing about.
    void removeSubscription(const std::shared_ptr<Binding>& binding, std::type_index type) {
        drop([&](const Entry& entry) {
            return entry.binding.expired() || (entry.belongsTo(binding) && entry.type == type);
        });
    }

    /// @brief Removes every subscription of @p binding, when its handler goes.
    /// @param binding Handler binding that is being deregistered.
    void removeBinding(const std::shared_ptr<Binding>& binding) {
        if (!hasSubscribers()) {
            return;
        }
        drop([&](const Entry& entry) { return entry.binding.expired() || entry.belongsTo(binding); });
    }

    /// @brief Whether any subscription is currently registered.
    ///
    /// A single relaxed atomic load. Says nothing about which results the
    /// subscriptions match; `wants` does.
    /// @return `true` if at least one subscription exists.
    [[nodiscard]] bool hasSubscribers() const noexcept { return _count.load(std::memory_order_relaxed) != 0U; }

    /// @brief Whether a result of @p type produced on @p mid has a subscriber
    ///        now. Safe from any thread.
    /// @param mid  Instance the result was produced on.
    /// @param type Result type produced.
    /// @return `true` if a subscription to @p type is attached to @p mid.
    [[nodiscard]] bool wants(::morph::exec::detail::ModelId mid, std::type_index type) const {
        if (!hasSubscribers()) {
            return false;
        }
        std::scoped_lock const lock{_mutex};
        return matches(mid, type);
    }

    /// @brief Decides, on the thread that settled a result, whether the result
    ///        goes through the owner, and counts it queued when it does.
    ///
    /// It does when the owner has work for it: @p ownerWork, or a subscriber.
    /// It also does while an earlier result of the same instance is still
    /// queued for the owner: delivered directly, it would reach the caller
    /// before that one. Otherwise the answer is `false`, and reaching it costs
    /// two atomic loads on a bridge with no subscription.
    /// @param mid       Instance the result was produced on.
    /// @param type      Result type produced, or null for a result no
    ///                  subscriber is offered.
    /// @param ownerWork Whether the owner has other work for the result.
    /// @return `true` if the caller must post the result to the owner, and then
    ///         call `delivered` there.
    [[nodiscard]] bool queueForOwner(::morph::exec::detail::ModelId mid, const std::type_index* type, bool ownerWork) {
        if (!ownerWork && !hasSubscribers() && _queuedTotal.load(std::memory_order_relaxed) == 0U) {
            return false;
        }
        std::scoped_lock const lock{_mutex};
        auto const found = std::ranges::find(_queued, mid.v, &Queued::instance);
        if (found != _queued.end()) {
            ++found->results;
        } else if (ownerWork || (type != nullptr && matches(mid, *type))) {
            _queued.push_back({.instance = mid.v, .results = 1});
        } else {
            return false;
        }
        _queuedTotal.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    /// @brief Takes back one `queueForOwner`, on the owner, once the result it
    ///        counted has been handed to its caller.
    /// @param mid Instance the result was produced on.
    void delivered(::morph::exec::detail::ModelId mid) {
        std::scoped_lock const lock{_mutex};
        auto const found = std::ranges::find(_queued, mid.v, &Queued::instance);
        if (found == _queued.end()) {
            return;
        }
        if (--found->results == 0U) {
            *found = _queued.back();
            _queued.pop_back();
        }
        _queuedTotal.fetch_sub(1, std::memory_order_relaxed);
    }

    /// @brief Delivers @p value to every subscriber attached to instance @p mid.
    ///
    /// Called for a successful action result that has one. Subscribers are matched on
    /// *the instance the result was produced on*, so a handler hears about
    /// work another handler -- or, with a shared instance, another screen
    /// entirely -- did on the model it is attached to.
    ///
    /// The producing handler is notified too: suppressing the echo would force
    /// every subscriber to special-case "was this mine", which is exactly the
    /// bookkeeping the feature exists to remove.
    ///
    /// The matching sinks are copied out before any is invoked: a sink
    /// delivered through a null executor runs here, and may subscribe or
    /// unsubscribe, which would otherwise change the list under the loop.
    /// They share one boxed copy of the result.
    /// @param mid   Instance the result was produced on.
    /// @param type  Result type produced.
    /// @param value Boxed result.
    void publishResult(::morph::exec::detail::ModelId mid, std::type_index type, std::any value) {
        publishWhere([mid](const Entry& entry) { return entry.instance->load() == mid.v; }, type, std::move(value));
    }

    /// @brief Delivers @p value to the subscribers of the one binding whose
    ///        instance cell is @p cell, whatever instance it holds now.
    ///
    /// For a result produced on an instance the bridge no longer uses (a
    /// backend switch came between the result and its delivery): instance ids
    /// restart on each backend, so matching it by id could reach another
    /// handler's subscribers. The producing handler still hears of it.
    /// @param cell  The producing binding's instance cell (`InstanceCell::share`).
    /// @param type  Result type produced.
    /// @param value Boxed result.
    void publishToBinding(const std::shared_ptr<const std::atomic<std::uint64_t>>& cell, std::type_index type,
                          std::any value) {
        publishWhere([&cell](const Entry& entry) { return entry.instance == cell; }, type, std::move(value));
    }

    /// @brief Number of registered subscriptions, dead ones not yet pruned included.
    /// @return Size of the subscription list.
    [[nodiscard]] std::size_t size() const { return _subscriptions.size(); }

private:
    /// `publishResult`'s body: delivers @p value to the subscriptions to @p type that @p attached names.
    template <typename Attached>
    void publishWhere(Attached attached, std::type_index type, std::any value) {
        drop([](const Entry& entry) { return entry.binding.expired(); });
        std::vector<std::pair<std::function<void(const std::any&)>, ::morph::exec::IExecutor*>> targets;
        for (const auto& entry : _subscriptions) {
            if (attached(entry) && entry.type == type && entry.sink) {
                targets.emplace_back(entry.sink, entry.exec);
            }
        }
        if (targets.empty()) {
            return;
        }
        auto const shared = std::make_shared<const std::any>(std::move(value));
        for (auto& [sink, exec] : targets) {
            if (exec != nullptr) {
                exec->post([deliver = std::move(sink), shared] { deliver(*shared); });
            } else {
                sink(*shared);
            }
        }
    }

    struct Entry {
        Entry(const std::shared_ptr<Binding>& bindingIn, std::type_index typeIn,
              std::function<void(const std::any&)> sinkIn, ::morph::exec::IExecutor* execIn)
            : binding{bindingIn},
              instance{bindingIn->currentId.share()},
              type{typeIn},
              sink{std::move(sinkIn)},
              exec{execIn} {}

        /// Asked without locking the pointer: the lock could become the
        /// binding's last owner, and its destructor runs host closures.
        [[nodiscard]] bool belongsTo(const std::shared_ptr<Binding>& other) const noexcept {
            return !binding.owner_before(other) && !other.owner_before(binding);
        }

        std::weak_ptr<Binding> binding;
        std::shared_ptr<const std::atomic<std::uint64_t>> instance;
        std::type_index type;
        std::function<void(const std::any&)> sink;
        ::morph::exec::IExecutor* exec = nullptr;
    };

    /// Results of one instance posted to the owner and not delivered yet.
    struct Queued {
        std::uint64_t instance = 0;
        std::size_t results = 0;
    };

    /// Whether a subscription to @p type is attached to @p mid. Called with
    /// `_mutex` held. The id is compared first: an integer, against a type
    /// comparison that is a string comparison on some platforms.
    [[nodiscard]] bool matches(::morph::exec::detail::ModelId mid, std::type_index type) const {
        return std::ranges::any_of(
            _subscriptions, [&](const Entry& entry) { return entry.instance->load() == mid.v && entry.type == type; });
    }

    /// Erases the entries @p gone names. They are destroyed after the lock is
    /// released: a sink owns what the host captured, and that destructor may
    /// come back here.
    template <typename Predicate>
    void drop(Predicate gone) {
        std::vector<Entry> dropped;
        std::scoped_lock const lock{_mutex};
        auto const tail =
            std::ranges::stable_partition(_subscriptions, [&](const Entry& entry) { return !gone(entry); });
        dropped.assign(std::make_move_iterator(tail.begin()), std::make_move_iterator(tail.end()));
        _subscriptions.erase(tail.begin(), tail.end());
        _count.store(_subscriptions.size(), std::memory_order_relaxed);
    }

    mutable std::mutex _mutex;
    std::vector<Entry> _subscriptions;
    std::atomic<std::size_t> _count{0};
    std::vector<Queued> _queued;
    std::atomic<std::size_t> _queuedTotal{0};
};

}  // namespace morph::bridge::detail
