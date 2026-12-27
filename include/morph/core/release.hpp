// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <algorithm>
#include <array>
#include <charconv>
#include <compare>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <morph/core/action_refusal.hpp>
#include <morph/core/logger.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

/// @file
/// Which release of the application a client and a server are, and which releases of the other each accepts. The two
/// state them to each other in `"hello"` and `ui-hello`, beside the protocol version. See
/// `docs/spec/core/release.md`.

namespace morph::release {

/// @brief One build of an application.
struct Release {
    /// @brief The application's id, the same in its client and its server, such as `lims`.
    std::string application;
    /// @brief The build's version, such as `4.2.0`; `Policy::sameMinor` and `Policy::atLeast` read it as
    ///        `parseVersion` does.
    std::string version;

    /// @brief Memberwise equality.
    /// @return Whether both are the same build of the same application.
    bool operator==(Release const&) const = default;
};

/// @brief A version's numbers and its pre-release tag, in the order releases come out.
struct Version {
    /// @brief Major, minor and patch; a number not written is 0.
    std::array<std::uint64_t, 3> numbers{};
    /// @brief The pre-release tag after `-`, such as `rc.1`; empty for a release.
    std::string prerelease;

    /// @brief Whether the two rank the same.
    /// @return Memberwise equality.
    bool operator==(Version const&) const = default;
};

namespace detail {

/// @brief A whole decimal number, or `nullopt` for anything else.
/// @param text The digits.
/// @return The number.
[[nodiscard]] inline std::optional<std::uint64_t> wholeNumber(std::string_view text) {
    std::uint64_t number = 0;
    char const* const last = std::to_address(text.end());
    auto const [end, error] = std::from_chars(std::to_address(text.begin()), last, number);
    if (error != std::errc{} || end != last || text.empty()) {
        return std::nullopt;
    }
    return number;
}

/// @brief Cuts the part before @p mark off @p rest.
/// @param rest What is left; empty once the last part was cut.
/// @param mark The separator.
/// @return The part.
inline std::string_view cutPart(std::string_view& rest, char mark) {
    std::size_t const end = std::min(rest.find(mark), rest.size());
    std::string_view const part = rest.substr(0, end);
    rest.remove_prefix(std::min(end + 1, rest.size()));
    return part;
}

/// @brief Orders two pre-release tags part by part: numbers by value and before words, words by their bytes, and the
///        shorter first where one begins the other.
/// @param left  A tag, not empty.
/// @param right Another.
/// @return Their order.
[[nodiscard]] inline std::strong_ordering comparePrerelease(std::string_view left, std::string_view right) {
    while (!left.empty() && !right.empty()) {
        std::string_view const one = cutPart(left, '.');
        std::string_view const other = cutPart(right, '.');
        auto const number = wholeNumber(one);
        auto const otherNumber = wholeNumber(other);
        std::strong_ordering order = std::strong_ordering::equal;
        if (number && otherNumber) {
            order = *number <=> *otherNumber;
        } else if (number.has_value() != otherNumber.has_value()) {
            order = number ? std::strong_ordering::less : std::strong_ordering::greater;
        } else {
            order = one <=> other;
        }
        if (order != std::strong_ordering::equal) {
            return order;
        }
    }
    return left.size() <=> right.size();  // One of the two is empty.
}

}  // namespace detail

/// @brief Reads a version: one to three numbers joined by points, then an optional `-` and pre-release tag, then an
///        optional `+` and build tag, which is ignored.
/// @param text The version, such as `4.2`, `4.2.0-rc.1` or `4.2.0+7a1c`.
/// @return It, or `nullopt` when @p text is not one.
[[nodiscard]] inline std::optional<Version> parseVersion(std::string_view text) {
    text = text.substr(0, text.find('+'));
    Version version;
    if (std::size_t const dash = text.find('-'); dash != std::string_view::npos) {
        version.prerelease = text.substr(dash + 1);
        text = text.substr(0, dash);
        if (version.prerelease.empty()) {
            return std::nullopt;
        }
    }
    if (text.empty() || text.back() == '.') {
        return std::nullopt;
    }
    for (std::uint64_t& number : version.numbers) {
        auto const read = detail::wholeNumber(detail::cutPart(text, '.'));
        if (!read) {
            return std::nullopt;
        }
        number = *read;
        if (text.empty()) {
            return version;
        }
    }
    return std::nullopt;
}

/// @brief Orders two versions: by their numbers, then a pre-release before its release.
/// @param left  A version.
/// @param right Another.
/// @return Their order.
[[nodiscard]] inline std::strong_ordering compareVersions(Version const& left, Version const& right) {
    if (auto const order = left.numbers <=> right.numbers; order != std::strong_ordering::equal) {
        return order;
    }
    if (left.prerelease.empty() || right.prerelease.empty()) {
        return static_cast<int>(left.prerelease.empty()) <=> static_cast<int>(right.prerelease.empty());
    }
    return detail::comparePrerelease(left.prerelease, right.prerelease);
}

/// @brief Which side of a connection a policy judges.
enum class Side : std::uint8_t {
    Client,  ///< The server judges the client that says `"hello"`.
    Server,  ///< The client judges the server that answers.
};

/// @brief What a policy is asked about.
struct Peer {
    /// @brief The side the peer is on.
    Side side = Side::Client;
    /// @brief The release it stated; empty when it stated none, as a build older than the statement does.
    std::optional<Release> release;
    /// @brief Whether the client shows the screens the server sends, so that they are of the server's release
    ///        whatever the client's is. For a client judging its server, whether it asks for them.
    bool serverScreens = false;
};

/// @name The codes of a refused release
/// @brief What an `ActionRefusal` about a release carries as its code. Its arguments are `client` and `server`, the
///        two versions (empty for one not stated); for a version, `required`, the version the rule asks for, and
///        `rule` (`exact`, `sameMinor` or `minimum`); and for another application, the ids as `client` and `server`.
///@{
/// The client's version is one the server does not accept.
inline constexpr std::string_view kClientVersion = "morph.release.clientVersion";
/// The server's version is one the client does not accept.
inline constexpr std::string_view kServerVersion = "morph.release.serverVersion";
/// The client and the server are of different applications.
inline constexpr std::string_view kApplication = "morph.release.application";
/// The peer stated no release.
inline constexpr std::string_view kUnstated = "morph.release.unstated";
/// The application's own rule failed to answer.
inline constexpr std::string_view kUnchecked = "morph.release.unchecked";
///@}

/// @brief Which releases of the other side are accepted. Default-constructed it accepts every one.
///
/// Every rule but `any` also refuses a peer of another application, and one that states no release unless
/// `acceptUnstated` was called.
class Policy {
public:
    /// @brief The policy `any` gives.
    Policy() = default;

    /// @brief The application's own rule: nothing to accept the peer, or the refusal.
    using Rule = std::function<std::optional<::morph::model::ActionRefusal>(Peer const& peer, Release const& own)>;

    /// @brief Accepts every peer, whatever it states.
    /// @return The policy.
    [[nodiscard]] static Policy any() { return {}; }

    /// @brief Accepts the same version, byte for byte.
    /// @return The policy.
    [[nodiscard]] static Policy exact() { return Policy{Kind::Exact}; }

    /// @brief Accepts a version with the same major and minor number.
    /// @return The policy.
    [[nodiscard]] static Policy sameMinor() { return Policy{Kind::SameMinor}; }

    /// @brief Accepts @p version and every later one.
    /// @param version The oldest version accepted.
    /// @return The policy.
    /// @throws std::invalid_argument if `parseVersion` does not read @p version.
    [[nodiscard]] static Policy atLeast(std::string version) {
        if (!parseVersion(version)) {
            throw std::invalid_argument{"release::Policy::atLeast: `" + version + "` is not a version"};
        }
        Policy policy{Kind::AtLeast};
        policy._version = std::move(version);
        return policy;
    }

    /// @brief Asks the application, about every peer, one that states no release or another application included.
    ///
    /// A rule that throws refuses the peer with `kUnchecked`. A server calls it on its strand, a client on its
    /// transport's thread, so it must not block.
    /// @param rule The rule.
    /// @return The policy.
    /// @throws std::invalid_argument if @p rule is empty.
    [[nodiscard]] static Policy custom(Rule rule) {
        if (!rule) {
            throw std::invalid_argument{"release::Policy::custom: no rule"};
        }
        Policy policy{Kind::Custom};
        policy._rule = std::move(rule);
        return policy;
    }

    /// @brief Accepts a peer that states no release too, for as long as builds older than the statement are in use.
    /// @return The policy, changed.
    [[nodiscard]] Policy acceptUnstated() && {
        _unstated = true;
        return std::move(*this);
    }

    /// @brief Judges a peer.
    /// @param peer What it stated.
    /// @param own  The release judging it.
    /// @return Nothing when it is accepted, else the refusal; its message reads as an English sentence for a log.
    [[nodiscard]] std::optional<::morph::model::ActionRefusal> check(Peer const& peer, Release const& own) const {
        if (_kind == Kind::Any) {
            return std::nullopt;
        }
        if (_kind == Kind::Custom) {
            return ask(peer, own);
        }
        if (!peer.release) {
            return _unstated ? std::nullopt : std::optional{refusal(kUnstated, peer, own, own.version, "")};
        }
        if (peer.release->application != own.application) {
            return refusal(kApplication, peer, own, {}, "");
        }
        auto const code = peer.side == Side::Client ? kClientVersion : kServerVersion;
        switch (_kind) {
            case Kind::Exact:
                if (peer.release->version != own.version) {
                    return refusal(code, peer, own, own.version, "exact");
                }
                break;
            case Kind::SameMinor: {
                auto const theirs = parseVersion(peer.release->version);
                auto const ours = parseVersion(own.version);
                if (!theirs || !ours || theirs->numbers.at(0) != ours->numbers.at(0) ||
                    theirs->numbers.at(1) != ours->numbers.at(1)) {
                    return refusal(code, peer, own, own.version, "sameMinor");
                }
                break;
            }
            case Kind::AtLeast: {
                auto const theirs = parseVersion(peer.release->version);
                auto const least = parseVersion(_version);
                if (!theirs || !least || std::is_lt(compareVersions(*theirs, *least))) {
                    return refusal(code, peer, own, _version, "minimum");
                }
                break;
            }
            case Kind::Any:
            case Kind::Custom:
            default:  // For -Wswitch-default alone: every kind is listed.
                break;
        }
        return std::nullopt;
    }

private:
    enum class Kind : std::uint8_t { Any, Exact, SameMinor, AtLeast, Custom };

    explicit Policy(Kind kind) : _kind{kind} {}

    [[nodiscard]] std::optional<::morph::model::ActionRefusal> ask(Peer const& peer, Release const& own) const {
        std::string why = "a non-standard exception";
        try {
            return _rule(peer, own);
        } catch (std::exception const& error) {
            why = error.what();
        } catch (...) {  // NOLINT(bugprone-empty-catch): reported below, with the text set above
        }
        ::morph::log::logError("[release] the application's rule threw, so the peer is refused: {}", why);
        return refusal(kUnchecked, peer, own, {}, "");
    }

    [[nodiscard]] static ::morph::model::ActionRefusal refusal(std::string_view code, Peer const& peer,
                                                               Release const& own, std::string required,
                                                               std::string rule) {
        Release const theirs = peer.release.value_or(Release{});
        bool const client = peer.side == Side::Client;
        Release const& clientIs = client ? theirs : own;
        Release const& serverIs = client ? own : theirs;
        if (code == kApplication) {
            return {
                std::string{code},
                {{.name = "client", .value = clientIs.application}, {.name = "server", .value = serverIs.application}},
                "a client of `" + clientIs.application + "` cannot use a server of `" + serverIs.application + "`"};
        }
        std::vector<::morph::model::RefusalArg> args{{.name = "client", .value = clientIs.version},
                                                     {.name = "server", .value = serverIs.version}};
        std::string message = std::string{"this "} + (client ? "client" : "server");
        if (code == kUnstated) {
            message += " does not say which release it is";
        } else if (code == kUnchecked) {
            message += " could not be checked";
        } else {
            std::string_view needs = "it must be ";
            if (rule == "minimum") {
                needs = "the oldest supported is ";
            } else if (rule == "sameMinor") {
                needs = "it must have the major and minor number of ";
            }
            message += " is release " + theirs.version + ", and " + std::string{needs} + required;
        }
        if (!required.empty()) {
            args.push_back({.name = "required", .value = std::move(required)});
        }
        if (!rule.empty()) {
            args.push_back({.name = "rule", .value = std::move(rule)});
        }
        return {std::string{code}, std::move(args), std::move(message)};
    }

    Kind _kind = Kind::Any;
    bool _unstated = false;
    std::string _version;
    Rule _rule;
};

/// @brief What one side states of itself and accepts of the other.
struct Agreement {
    /// @brief The release this side is.
    Release own;
    /// @brief The releases of the other side it accepts.
    Policy accepts = Policy::any();
    /// @brief A client's: whether it shows the screens its server sends (`Peer::serverScreens`). A server leaves it.
    bool serverScreens = false;
};

}  // namespace morph::release
