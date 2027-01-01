// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <cmath>
#include <iterator>
#include <morph/ui/image_regions.hpp>

namespace morph::ui {

namespace {

/// @brief The drawn region nearest to @p from above it, or below it.
[[nodiscard]] std::optional<std::size_t> nearestAlong(std::vector<ImageRegion> const& regions, std::size_t from,
                                                      bool above, std::optional<ImageCut> const& drawn) {
    ImageRegion const& origin = regions.at(from);
    std::optional<std::size_t> nearest;
    double least = 0;
    for (std::size_t index = 0; index < regions.size(); ++index) {
        ImageRegion const& region = regions.at(index);
        if (index == from || (drawn && !drawn->shows(region))) {
            continue;
        }
        double const across = (region.x + (region.width / 2)) - (origin.x + (origin.width / 2));
        double const down = (region.y + (region.height / 2)) - (origin.y + (origin.height / 2));
        double const ahead = above ? -down : down;
        bool const wholly = above ? region.y + region.height <= origin.y : region.y >= origin.y + origin.height;
        if (ahead <= 0 || (!wholly && std::abs(across) >= ahead)) {
            continue;
        }
        double const distance = std::hypot(across, down);
        if (!nearest || distance < least) {
            nearest = index;
            least = distance;
        }
    }
    return nearest;
}

}  // namespace

std::optional<std::size_t> imageRegionStep(std::vector<ImageRegion> const& regions, std::size_t current,
                                           ImageRegionKey key, std::optional<ImageCut> const& drawn) {
    if (current >= regions.size()) {
        return std::nullopt;
    }
    auto const shown = [&](std::size_t index) { return !drawn || drawn->shows(regions.at(index)); };
    auto const other = [current](std::optional<std::size_t> index) { return index == current ? std::nullopt : index; };
    auto const firstFrom = [&](std::size_t index) -> std::optional<std::size_t> {
        for (; index < regions.size(); ++index) {
            if (shown(index)) {
                return index;
            }
        }
        return std::nullopt;
    };
    auto const lastBefore = [&](std::size_t end) -> std::optional<std::size_t> {
        for (; end > 0; --end) {
            if (shown(end - 1)) {
                return end - 1;
            }
        }
        return std::nullopt;
    };
    switch (key) {
        case ImageRegionKey::Previous:
            return lastBefore(current);
        case ImageRegionKey::Next:
            return firstFrom(current + 1);
        case ImageRegionKey::Above:
            return nearestAlong(regions, current, true, drawn);
        case ImageRegionKey::Below:
            return nearestAlong(regions, current, false, drawn);
        case ImageRegionKey::First:
            return other(firstFrom(0));
        case ImageRegionKey::Last:
            return other(lastBefore(regions.size()));
        default:  // only for -Wswitch-default: every enumerator has its case
            break;
    }
    return std::nullopt;
}

void ImageRegionCursor::setRegions(std::vector<ImageRegion> regions) {
    // The place is the one the region had in the last list that held it.
    _regions = std::move(regions);
    if (auto const found = std::ranges::find(_regions, _current, &ImageRegion::id); found != _regions.end()) {
        _place = static_cast<std::size_t>(std::distance(_regions.begin(), found));
    }
}

void ImageRegionCursor::setReady(bool ready) {
    _ready = ready;
    if (!ready) {
        // Where the pointer was over the picture that went says nothing about the next one.
        _point.reset();
    }
}

void ImageRegionCursor::setFocused(bool focused) {
    // The pointer's region stays the near one: a press on it is what brings the focus.
    if (focused && !_focused && !pointed()) {
        _pointerLast = false;
    }
    _focused = focused;
}

void ImageRegionCursor::pointAt(std::optional<std::pair<double, double>> const& point) {
    std::optional<std::size_t> const before = pointed();
    _point = point;
    if (std::optional<std::size_t> const now = pointed(); now && now != before) {
        _pointerLast = true;
    }
}

void ImageRegionCursor::setCurrent(std::size_t index) {
    if (index < _regions.size()) {
        _current = _regions.at(index).id;
        _place = index;
    }
}

bool ImageRegionCursor::step(ImageRegionKey key) {
    std::optional<std::size_t> const from = current();
    std::optional<std::size_t> const next = from ? imageRegionStep(_regions, *from, key, _drawn) : std::nullopt;
    if (!next) {
        return false;
    }
    setCurrent(*next);
    _pointerLast = false;
    return true;
}

bool ImageRegionCursor::drawn(std::size_t index) const { return !_drawn || _drawn->shows(_regions.at(index)); }

std::optional<std::size_t> ImageRegionCursor::current() const {
    if (!_ready || _regions.empty()) {
        return std::nullopt;
    }
    auto const placeOf = [this](std::string const& regionId) -> std::optional<std::size_t> {
        auto const found = std::ranges::find(_regions, regionId, &ImageRegion::id);
        if (found == _regions.end()) {
            return std::nullopt;
        }
        auto const place = static_cast<std::size_t>(std::distance(_regions.begin(), found));
        return drawn(place) ? std::optional{place} : std::nullopt;
    };
    if (_current) {
        if (std::optional<std::size_t> const place = placeOf(*_current)) {
            return place;
        }
        if (std::size_t const place = std::min(_place, _regions.size() - 1); drawn(place)) {
            return place;
        }
    }
    if (std::optional<std::size_t> const place = placeOf(_selected); place && !_selected.empty()) {
        return place;
    }
    for (std::size_t index = 0; index < _regions.size(); ++index) {
        if (drawn(index)) {
            return index;
        }
    }
    return std::nullopt;
}

std::optional<std::size_t> ImageRegionCursor::pointed() const {
    return _ready && _point ? imageRegionAt(_regions, _point->first, _point->second) : std::nullopt;
}

std::optional<std::optional<std::string>> ImageRegionCursor::takeChange() {
    std::optional<std::size_t> const under = pointed();
    std::optional<std::size_t> const focused = _focused ? current() : std::nullopt;
    std::optional<std::size_t> const near = (_pointerLast && under) || !focused ? under : focused;
    std::optional<std::string> now = near ? std::optional{_regions.at(*near).id} : std::nullopt;
    if (now == _told) {
        return std::nullopt;
    }
    _told = now;
    return std::make_optional(std::move(now));
}

}  // namespace morph::ui
