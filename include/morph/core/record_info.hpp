// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <morph/export.hpp>
#include <optional>
#include <string>
#include <typeindex>
#include <vector>

/// @file
/// What a record registration declares, and the process-level list it is appended to.
///
/// Its own header, free of the action registry, so the schema generator in `forms/forms.hpp` (which the registry
/// includes) can read a record's key without a cycle. `core/records.hpp` adds the registration macro and options.

namespace morph::record {

/// @brief What one `BRIDGE_REGISTER_RECORD` declared.
struct RecordInfo {
    /// The wire name of the record type.
    std::string name;
    /// The record's C++ type; records and effects are matched by this identity.
    std::type_index type;
    /// The glaze JSON name of the key member; empty for a keyless record or one without an `id` member.
    std::optional<std::string> keyField;
    /// The glaze JSON name of the member holding the key a record had before an action changed it, collected beside
    /// `keyField` at the same paths; empty for a record whose key does not change. `"from"` on a table's record.
    std::optional<std::string> previousKeyField;
    /// The source types this record is derived from.
    std::vector<std::type_index> derivedFrom;
    /// True when the record's keys must not reach other principals.
    bool privateKeys = false;
    /// True when the key's raw type is `std::string`; false when it is integral or there is no key.
    bool keyIsString = false;
    /// The key member's type as declared (a strong id, or the raw integer or string); empty for a keyless record, one
    /// without an `id` member, and a table's record. A schema names this record from a member of the same type.
    std::optional<std::type_index> keyType;
    /// True for a table's record, registered by `BRIDGE_REGISTER_TABLE`: keyed by `key`, and keyed even when it is
    /// derived from other records, since a source's change reaches it as a whole-record change.
    bool table = false;
};

namespace detail {

/// @brief The process-level record list, appended to by static registrars.
/// @return The mutable list.
MORPH_API std::vector<RecordInfo>& mutableRecordRegistry();

/// @brief The records declared so far, raw and unvalidated.
/// @return The entries in registration order.
inline std::vector<RecordInfo> const& recordRegistry() { return mutableRecordRegistry(); }

}  // namespace detail
}  // namespace morph::record
