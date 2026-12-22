// SPDX-License-Identifier: Apache-2.0

#pragma once

/// @file
/// @brief Facts about a model type that its C++ type does not show.

namespace morph::model {

/// @brief Facts of a model type that its C++ type does not show. Specialise it for a model whose instances are
///        equivalent to one another.
///
/// The one declaration of the fact: a procedure reads it to decide whether `acquire` gives a temporary instance,
/// and the UI catalog's `morph::ui::author::ModelFacts` defaults to it.
/// @tparam Model The model type.
template <typename Model>
struct ModelFacts {
    /// @brief Whether the model keeps no state between calls, so any instance of it is equivalent to any other.
    static constexpr bool stateless = false;
};

}  // namespace morph::model
