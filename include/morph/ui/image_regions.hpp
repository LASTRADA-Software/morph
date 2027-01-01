// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstddef>
#include <cstdint>
#include <morph/export.hpp>
#include <morph/ui/view.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace morph::ui {

/// @brief A key that moves through a picture's regions; each frontend maps its own key events onto these.
enum class ImageRegionKey : std::uint8_t {
    Previous,  ///< The region before, in list order.
    Next,      ///< The region after, in list order.
    Above,     ///< The nearest region above.
    Below,     ///< The nearest region below.
    First,     ///< The first region.
    Last,      ///< The last region.
};

/// @brief The part of a picture that is drawn, in the picture's pixels: a fit that cuts the picture draws less than
/// all
///        of it.
struct ImageCut {
    /// @brief The left edge.
    double x = 0;
    /// @brief The top edge.
    double y = 0;
    /// @brief The width.
    double width = 0;
    /// @brief The height.
    double height = 0;

    /// @brief Whether any of a region is drawn.
    /// @param region The region.
    /// @return It.
    [[nodiscard]] bool shows(ImageRegion const& region) const noexcept {
        return region.x + region.width > x && region.x < x + width && region.y + region.height > y &&
               region.y < y + height;
    }

    /// @brief Memberwise equality.
    /// @param other The part to compare with.
    /// @return Whether both are the same part.
    [[nodiscard]] bool operator==(ImageCut const& other) const = default;
};

/// @brief The region a key goes to.
///
/// Above and below are judged by the regions' centres: a region counts when it lies wholly on that side, or when its
/// centre is further along that way than it is aside, so a neighbour a little higher in the same row does not. Of
/// those the nearest centre wins, the first in the list among equals.
/// @param regions The regions, in list order.
/// @param current The region the key is pressed on.
/// @param key     The key.
/// @param drawn   The part of the picture that is drawn; a region wholly outside it is passed over. None draws all.
/// @return The region's index, or nothing when the key has nowhere to go and is the container's.
[[nodiscard]] MORPH_API std::optional<std::size_t> imageRegionStep(
    std::vector<ImageRegion> const& regions, std::size_t current, ImageRegionKey key,
    std::optional<ImageCut> const& drawn = std::nullopt);

/// @brief Which region of an image the keyboard is on, which the pointer is over, and what `onRegionHover` has been
/// told:
///        the state every backend's `ImageWidget` keeps, so that all of them answer alike.
///
/// A backend tells it what happened and then calls `takeChange`.
class ImageRegionCursor {
public:
    /// @brief Replaces the regions. The current one stays current by its id; once it is gone, the region in its place
    ///        in the list is current until its id is back.
    /// @param regions The regions, in list order.
    MORPH_API void setRegions(std::vector<ImageRegion> regions);

    /// @brief Sets the selected region, which is current until the user moves to another.
    /// @param regionId The region's id; empty for none.
    void setSelected(std::string_view regionId) { _selected = regionId; }

    /// @brief Sets whether the picture is drawn. No region is current or under the pointer while it is not.
    /// @param ready Whether it is.
    MORPH_API void setReady(bool ready);

    /// @brief Sets the part of the picture that is drawn.
    /// @param drawn The part; none draws all.
    void setDrawn(std::optional<ImageCut> const& drawn) { _drawn = drawn; }

    /// @brief Sets whether the image has the keyboard focus.
    /// @param focused Whether it has.
    MORPH_API void setFocused(bool focused);

    /// @brief Moves the pointer over the picture, or off it.
    /// @param point The point, across and down in the picture's pixels; none when the pointer is elsewhere.
    MORPH_API void pointAt(std::optional<std::pair<double, double>> const& point);

    /// @brief Makes a region the current one, as a press on it does.
    /// @param index The region; past the end does nothing.
    MORPH_API void setCurrent(std::size_t index);

    /// @brief Goes where a key goes.
    /// @param key The key.
    /// @return Whether it went anywhere; otherwise the key is the container's.
    MORPH_API bool step(ImageRegionKey key);

    /// @brief The regions.
    /// @return Them, in list order.
    [[nodiscard]] std::vector<ImageRegion> const& regions() const noexcept { return _regions; }

    /// @brief The region the keyboard is on, or comes to with Tab: the last current one, else the selected one, else
    /// the
    ///        first that is drawn.
    /// @return Its index, or nothing while no region is drawn.
    [[nodiscard]] MORPH_API std::optional<std::size_t> current() const;

    /// @brief The topmost region under the pointer.
    /// @return Its index, or nothing.
    [[nodiscard]] MORPH_API std::optional<std::size_t> pointed() const;

    /// @brief What `onRegionHover` is to be told now.
    /// @return The id of the region the pointer or the keyboard came to last, or an empty inner value once neither is
    /// on
    ///         one; nothing when that is what it was told before.
    [[nodiscard]] MORPH_API std::optional<std::optional<std::string>> takeChange();

private:
    [[nodiscard]] bool drawn(std::size_t index) const;

    std::vector<ImageRegion> _regions;
    std::optional<ImageCut> _drawn;
    std::optional<std::pair<double, double>> _point;
    // The region the user last went to: its id, and its place for when the id is gone.
    std::optional<std::string> _current;
    std::size_t _place = 0;
    std::string _selected;
    std::optional<std::string> _told;
    bool _ready = false;
    bool _focused = false;
    // Whether the pointer came to a region after the keyboard last moved.
    bool _pointerLast = false;
};

}  // namespace morph::ui
