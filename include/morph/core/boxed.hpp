// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <memory>
#include <optional>
#include <utility>

/// @file
/// @brief `morph::Boxed`: an optional value that takes one pointer of room while it is absent.

namespace morph {

/// @brief An optional value kept on the heap: a member of a struct that is copied and queued on every call, for a
/// value
///        few calls have. Copying copies the value; glaze reads and writes it as it does a `std::optional`.
/// @tparam T The value's type.
template <typename T>
class Boxed {
public:
    /// @brief The value's type.
    using value_type = T;

    /// @brief No value.
    constexpr Boxed() noexcept = default;
    /// @brief No value.
    // NOLINTNEXTLINE(google-explicit-constructor,hicpp-explicit-conversions): assigned `std::nullopt` as an optional.
    constexpr Boxed(std::nullopt_t /*none*/) noexcept {}
    /// @brief Holds @p value.
    /// @param value The value.
    // NOLINTNEXTLINE(google-explicit-constructor,hicpp-explicit-conversions): assigned a value as an optional is.
    Boxed(T value) : _value{std::make_unique<T>(std::move(value))} {}

    /// @brief Copies the value of @p other, if any.
    /// @param other The source.
    Boxed(Boxed const& other) : _value{other._value ? std::make_unique<T>(*other._value) : nullptr} {}
    /// @brief Takes the value of @p other, which is left with none.
    /// @param other The source.
    Boxed(Boxed&& other) noexcept = default;
    /// @brief Copies the value of @p other, if any.
    /// @param other The source.
    /// @return This.
    Boxed& operator=(Boxed const& other) {
        if (this != &other) {
            _value = other._value ? std::make_unique<T>(*other._value) : nullptr;
        }
        return *this;
    }
    /// @brief Takes the value of @p other, which is left with none.
    /// @param other The source.
    /// @return This.
    Boxed& operator=(Boxed&& other) noexcept = default;
    ~Boxed() = default;

    /// @brief Whether there is a value.
    /// @return It.
    // NOLINTNEXTLINE(readability-identifier-naming): the name glaze looks for, as `std::optional` has it.
    [[nodiscard]] bool has_value() const noexcept { return _value != nullptr; }
    /// @brief Whether there is a value.
    [[nodiscard]] explicit operator bool() const noexcept { return has_value(); }

    /// @brief The value.
    /// @return It.
    /// @throws std::bad_optional_access when there is none.
    [[nodiscard]] T& value() {
        if (!_value) {
            throw std::bad_optional_access{};
        }
        return *_value;
    }

    /// @brief The value, which there must be.
    /// @return It.
    [[nodiscard]] T& operator*() noexcept { return *_value; }
    /// @brief The value, which there must be.
    /// @return It.
    [[nodiscard]] T const& operator*() const noexcept { return *_value; }
    /// @brief The value, which there must be.
    /// @return Its address.
    [[nodiscard]] T* operator->() noexcept { return _value.get(); }
    /// @brief The value, which there must be.
    /// @return Its address.
    [[nodiscard]] T const* operator->() const noexcept { return _value.get(); }

    /// @brief Replaces the value with a default one.
    /// @return It.
    T& emplace() {
        _value = std::make_unique<T>();
        return *_value;
    }
    /// @brief Drops the value.
    void reset() noexcept { _value.reset(); }

private:
    std::unique_ptr<T> _value;
};

}  // namespace morph
