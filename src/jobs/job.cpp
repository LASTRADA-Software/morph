// SPDX-License-Identifier: Apache-2.0

#include "morph/jobs/job.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "morph/jobs/schedule.hpp"
#include "morph/util/json_write.hpp"

namespace morph::jobs::detail {

namespace {

/// @brief A new job id: `job:` and 32 hex digits, read straight from the operating system's entropy.
/// @return The id.
std::string newJobId() {
    static constexpr std::string_view kHex = "0123456789abcdef";
    std::random_device entropy;
    std::string text{"job:"};
    for (int word = 0; word < 4; ++word) {
        std::uint32_t value = entropy();
        for (int nibble = 0; nibble < 8; ++nibble) {
            text += kHex.at(value & 0xFU);
            value >>= 4U;
        }
    }
    return text;
}

/// @brief @p parts as one text that no other parts give, whatever they contain.
/// @tparam N The number of parts.
/// @param kind  What the lane is one of.
/// @param parts The names the lane is made of.
/// @return The lane's name.
template <std::size_t N>
std::string laneName(std::string_view kind, std::array<std::string_view, N> const& parts) {
    auto text = ::morph::json::write(parts);
    if (!text) {
        throw std::invalid_argument{"morph::jobs: the lane's name cannot be written as JSON"};
    }
    return std::string{kind} + *text;
}

std::string laneOf(PreparedAction const& action, std::string_view principal) {
    switch (action.lane) {
        case Lane::PerPrincipal:
            return laneName<3>("principal:", {action.modelType, action.actionType, principal});
        case Lane::PerAction:
            return laneName<2>("action:", {action.modelType, action.actionType});
        case Lane::Free:
        default:  // only for -Wswitch-default: BRIDGE_REGISTER_JOB refuses any other value
            return {};
    }
}

}  // namespace

void Registry::add(Registration entry) {
    if (Registration const* known = find(entry.modelType, entry.actionType)) {
        if (known->options != entry.options) {
            throw std::logic_error{"morph: the action `" + entry.actionType + "` of the model `" + entry.modelType +
                                   "` is registered as a job with two different JobOptions"};
        }
        return;
    }
    _entries.push_back(std::move(entry));
}

Registration const* Registry::find(std::string_view modelType, std::string_view actionType) const {
    auto const found = std::ranges::find_if(_entries, [&](Registration const& entry) {
        return entry.modelType == modelType && entry.actionType == actionType;
    });
    return found == _entries.end() ? nullptr : &*found;
}

Registry& registry() {
    static Registry instance;
    return instance;
}

ActionIds judgedAs(std::string_view modelType, std::string_view actionType) {
    if (isStart(modelType, actionType)) {
        for (auto const& entry : registry().all()) {
            if (entry.options.startable && entry.actionType == actionType.substr(kStartPrefix.size())) {
                return {.modelType = entry.modelType, .actionType = entry.actionType};
            }
        }
    }
    return {.modelType = modelType, .actionType = actionType};
}

JobRecord prepareRow(PreparedAction action, PrepareOptions options) {
    if (options.principal.empty() && !options.anonymous) {
        throw std::invalid_argument{"morph::jobs::prepare: the principal is empty and `anonymous` is not set"};
    }
    if (options.dedupKey.size() > kMaxDedupKeyBytes) {
        throw std::invalid_argument{"morph::jobs::prepare: the dedupKey is longer than 256 bytes"};
    }
    if (options.dedupKey.starts_with("schedule:")) {
        throw std::invalid_argument{"morph::jobs::prepare: a dedupKey beginning with `schedule:` is the framework's"};
    }
    auto const now = ::morph::time::Timestamp::now();
    JobRecord job;
    job.id = newJobId();
    job.lane = laneOf(action, options.principal);
    job.principal = std::move(options.principal);
    job.dedupKey = std::move(options.dedupKey);
    job.createdAt = now;
    job.readyAt = options.readyAt.hasValue() ? options.readyAt : now;
    job.modelType = action.modelType;
    job.actionType = action.actionType;
    job.payload = std::move(action.payload);
    job.schema = std::move(action.schema);
    job.locale = std::move(options.locale);
    return job;
}

JobRecord scheduledRow(Schedule const& schedule, ::morph::time::DateTime now) {
    JobRecord job = prepareRow({.modelType = schedule.modelType,
                                .actionType = schedule.actionType,
                                .payload = schedule.payload,
                                .schema = schedule.schema},
                               {.principal = schedule.principal, .readyAt = now});
    job.createdAt = now;
    job.schedule = schedule.id;
    job.lane = laneName<1>("schedule:", {schedule.id});
    return job;
}

}  // namespace morph::jobs::detail
