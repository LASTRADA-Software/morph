// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

/// @file
/// The 96-well plate and its one template: which wells hold standards, controls and the blank, and which take a
/// sample. The model validates a saved layout against it and the screen draws it, so the two never disagree.

namespace lims::plate {

/// @brief The plate's rows, top to bottom.
inline constexpr std::string_view kRowNames = "ABCDEFGH";
/// @brief The plate's columns, numbered from 1.
inline constexpr std::size_t kColumns = 12;
/// @brief The plate's wells.
inline constexpr std::size_t kWellCount = kRowNames.size() * kColumns;
/// @brief The standards' concentrations in ng/mL, one per row of column 1.
inline constexpr std::array<std::string_view, kRowNames.size()> kStandards{"100",  "50",   "25",   "12.5",
                                                                           "6.25", "3.13", "1.56", "0.78"};

/// @brief What the template puts in a well.
enum class WellKind : std::uint8_t {
    Standard,     ///< A standard of a known concentration.
    LowControl,   ///< The low control.
    HighControl,  ///< The high control.
    Blank,        ///< The blank.
    Sample,       ///< Nothing: the well takes a sample.
};

/// @brief A well's place: its row and its column.
struct WellPosition {
    /// @brief The row, from 0.
    std::size_t row = 0;
    /// @brief The column, from 1.
    std::size_t column = 1;

    /// @brief The well's place in plate order, row by row.
    /// @return 0 to 95.
    [[nodiscard]] constexpr std::size_t index() const noexcept { return (row * kColumns) + column - 1; }

    /// @brief Whether two positions are the same well.
    /// @return Whether they are.
    [[nodiscard]] constexpr bool operator==(WellPosition const&) const noexcept = default;
};

/// @brief The well at a place in plate order.
/// @param index 0 to 95.
/// @return Its position.
[[nodiscard]] constexpr WellPosition positionAt(std::size_t index) noexcept {
    return {.row = index / kColumns, .column = (index % kColumns) + 1};
}

/// @brief A well's name, such as `B3`.
/// @param position The well.
/// @return Its row's letter and its column's number.
[[nodiscard]] inline std::string wellName(WellPosition position) {
    return std::string{kRowNames.at(position.row)} + std::to_string(position.column);
}

/// @brief Reads a well's name.
/// @param name The name.
/// @return Its position; nothing when @p name is no well of the plate as `wellName` writes it.
[[nodiscard]] constexpr std::optional<WellPosition> parseWell(std::string_view name) noexcept {
    if (name.size() < 2 || name.size() > 3 || name.substr(1).starts_with('0')) {
        return std::nullopt;
    }
    std::size_t const row = kRowNames.find(name.front());
    if (row == std::string_view::npos) {
        return std::nullopt;
    }
    std::size_t column = 0;
    for (char const digit : name.substr(1)) {
        if (digit < '0' || digit > '9') {
            return std::nullopt;
        }
        column = (column * 10) + static_cast<std::size_t>(digit - '0');
    }
    if (column > kColumns) {
        return std::nullopt;
    }
    return WellPosition{.row = row, .column = column};
}

/// @brief What the template puts in a well: standards down column 1, the controls in A2 and A9, the blank in B2.
/// @param position The well.
/// @return Its kind.
[[nodiscard]] constexpr WellKind kindOf(WellPosition position) noexcept {
    if (position.column == 1) {
        return WellKind::Standard;
    }
    if (position == WellPosition{.row = 0, .column = 2}) {
        return WellKind::LowControl;
    }
    if (position == WellPosition{.row = 0, .column = 9}) {
        return WellKind::HighControl;
    }
    if (position == WellPosition{.row = 1, .column = 2}) {
        return WellKind::Blank;
    }
    return WellKind::Sample;
}

/// @brief Whether the well named @p name takes a sample.
/// @param name The well's name.
/// @return `true` when it is a well of the plate that the template leaves for samples.
[[nodiscard]] constexpr bool takesSample(std::string_view name) noexcept {
    auto const position = parseWell(name);
    return position.has_value() && kindOf(*position) == WellKind::Sample;
}

static_assert(takesSample("A3") && takesSample("H12"));
static_assert(!takesSample("A1") && !takesSample("A2") && !takesSample("A9") && !takesSample("B2"));
static_assert(!takesSample("I3") && !takesSample("A13") && !takesSample("A03") && !takesSample("A") &&
              !takesSample("A1x"));

}  // namespace lims::plate
