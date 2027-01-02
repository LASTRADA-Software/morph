// SPDX-License-Identifier: Apache-2.0
#pragma once

// Same include as bookmarks::db::ImportedOpRecord and ledger's own entity
// header: the narrower Field.hpp/BelongsTo.hpp pair does not transitively
// provide Light::SqlAnsiString/SqlRealName/PrimaryKey.
#include <Lightweight/DataMapper/DataMapper.hpp>
#include <cstdint>
#include <optional>
#include <string_view>

namespace lims::db {

/// @brief One ignition test. The columns are named for the masses because `before` and `after` are SQL keywords.
struct IgnitionTestRecord {
    static constexpr std::string_view TableName = "lims_ignition_tests";
    Light::Field<std::uint64_t, Light::PrimaryKey::ServerSideAutoIncrement, Light::SqlRealName{"id"}> id;  // 0
    Light::Field<std::optional<double>, Light::SqlRealName{"mass_container"}> container;                   // 1
    Light::Field<std::optional<double>, Light::SqlRealName{"mass_before"}> before;                         // 2
    Light::Field<std::optional<double>, Light::SqlRealName{"mass_after"}> after;                           // 3
};

struct ClientRecord {
    static constexpr std::string_view TableName = "lims_clients";
    Light::Field<std::uint64_t, Light::PrimaryKey::ServerSideAutoIncrement, Light::SqlRealName{"id"}> id;  // 0
    Light::Field<Light::SqlAnsiString<128>, Light::SqlRealName{"name"}> name;                              // 1
};

/// @brief An analysis definition's *identity*, stable across versions.
///
/// Deliberately holds no schema fields. Everything a version can change
/// (unit, precision, spec range, detection limits) lives on
/// `AnalysisVersionRecord`, so an old result can keep pointing at the exact
/// version it was captured under — the ODK form-version model the README
/// asks for.
struct AnalysisRecord {
    static constexpr std::string_view TableName = "lims_analyses";
    Light::Field<std::uint64_t, Light::PrimaryKey::ServerSideAutoIncrement, Light::SqlRealName{"id"}> id;  // 0
    Light::Field<Light::SqlAnsiString<128>, Light::SqlRealName{"name"}> name;                              // 1
};

/// @brief One immutable version of an analysis definition.
///
/// Rows are never updated after insert: editing an analysis appends version
/// N+1. That is what makes "old results stay bound to their version"
/// mechanically true rather than a convention.
struct AnalysisVersionRecord {
    static constexpr std::string_view TableName = "lims_analysis_versions";
    Light::Field<std::uint64_t, Light::PrimaryKey::ServerSideAutoIncrement, Light::SqlRealName{"id"}> id;  // 0
    Light::BelongsTo<&AnalysisRecord::id, Light::SqlRealName{"analysis_id"}> analysis;                     // 1
    Light::Field<std::int32_t, Light::SqlRealName{"version"}> version{1};                                  // 2
    /// @brief `UnitMeta::id` of the canonical unit results are stored in.
    Light::Field<Light::SqlAnsiString<32>, Light::SqlRealName{"canonical_unit"}> canonicalUnit;  // 3
    Light::Field<int, Light::SqlRealName{"decimal_places"}> decimalPlaces{3};                    // 4
    /// @brief Specification range, as exact rationals. Nullable: not every
    ///        analysis has a spec.
    Light::Field<std::optional<std::int64_t>, Light::SqlRealName{"spec_low_num"}> specLowNum;    // 5
    Light::Field<std::optional<std::int64_t>, Light::SqlRealName{"spec_low_den"}> specLowDen;    // 6
    Light::Field<std::optional<std::int64_t>, Light::SqlRealName{"spec_high_num"}> specHighNum;  // 7
    Light::Field<std::optional<std::int64_t>, Light::SqlRealName{"spec_high_den"}> specHighDen;  // 8
    /// @brief Limit of detection / upper detection limit, as exact rationals.
    Light::Field<std::optional<std::int64_t>, Light::SqlRealName{"lod_num"}> lodNum;  // 9
    Light::Field<std::optional<std::int64_t>, Light::SqlRealName{"lod_den"}> lodDen;  // 10
    Light::Field<std::optional<std::int64_t>, Light::SqlRealName{"udl_num"}> udlNum;  // 11
    Light::Field<std::optional<std::int64_t>, Light::SqlRealName{"udl_den"}> udlDen;  // 12
    /// @brief Epoch millis this version was created, for the audit trail.
    Light::Field<std::int64_t, Light::SqlRealName{"created_at"}> createdAt{0};  // 13
};

struct SampleRecord {
    static constexpr std::string_view TableName = "lims_samples";
    Light::Field<std::uint64_t, Light::PrimaryKey::ServerSideAutoIncrement, Light::SqlRealName{"id"}> id;  // 0
    Light::BelongsTo<&ClientRecord::id, Light::SqlRealName{"client_id"}> client;                           // 1
    Light::Field<Light::SqlAnsiString<64>, Light::SqlRealName{"reference"}> reference;                     // 2
    /// @brief `SampleState` as its underlying integer.
    Light::Field<int, Light::SqlRealName{"state"}> state{0};  // 3
    /// @brief Monotonic base version, bumped on every mutating transition.
    ///
    /// This is what an offline update carries and what replay compares
    /// against to detect a stale base (README build order §7).
    Light::Field<std::int32_t, Light::SqlRealName{"version"}> version{1};             // 4
    Light::Field<std::int64_t, Light::SqlRealName{"registered_at"}> registeredAt{0};  // 5
    /// @brief The `org_sites` row the sample is at. Nullable in the schema only because the column was added to a
    ///        table with rows; the migration that added it set every row, and every write sets it.
    Light::Field<std::optional<std::int64_t>, Light::SqlRealName{"site_id"}> siteId;  // 6
};

/// @brief A sample's entry data: the header, sampling, optional measurements and project the sample-entry screen
///        edits, stored as the working copy's JSON when it is saved. One row per sample.
struct SampleEntryRecord {
    static constexpr std::string_view TableName = "lims_sample_entries";
    Light::Field<std::uint64_t, Light::PrimaryKey::ServerSideAutoIncrement, Light::SqlRealName{"id"}> id;  // 0
    Light::Field<std::int64_t, Light::SqlRealName{"sample_id"}> sampleId{0};                               // 1
    Light::Field<Light::SqlDynamicAnsiString<4096>, Light::SqlRealName{"payload"}> payload;                // 2
};

/// @brief An analysis assigned to a sample, and the result captured for it.
struct ResultRecord {
    static constexpr std::string_view TableName = "lims_results";
    Light::Field<std::uint64_t, Light::PrimaryKey::ServerSideAutoIncrement, Light::SqlRealName{"id"}> id;  // 0
    Light::BelongsTo<&SampleRecord::id, Light::SqlRealName{"sample_id"}> sample;                           // 1
    /// @brief The exact analysis *version* this result was captured under.
    ///        Never the analysis identity: that is the whole point.
    Light::BelongsTo<&AnalysisVersionRecord::id, Light::SqlRealName{"analysis_version_id"}> analysisVersion;  // 2
    /// @brief `ResultQualifier` as its underlying integer. Distinguishes the
    ///        three "no number" meanings the README requires to stay
    ///        distinguishable through wire, journal and offline payloads.
    Light::Field<int, Light::SqlRealName{"qualifier"}> qualifier{0};  // 3
    /// @brief The reading, in the version's canonical unit, as an exact
    ///        rational. Null for every qualifier except `Measured`.
    Light::Field<std::optional<std::int64_t>, Light::SqlRealName{"value_num"}> valueNum;  // 4
    Light::Field<std::optional<std::int64_t>, Light::SqlRealName{"value_den"}> valueDen;  // 5
    Light::Field<int, Light::SqlRealName{"value_dp"}> valueDp{0};                         // 6
    /// @brief Whether the reading fell outside the specification range its
    ///        analysis version declared *at capture time*.
    ///
    /// Stored rather than recomputed on read: the flag is a statement about
    /// the definition the result was captured under, and recomputing it later
    /// would silently re-judge old results against a revised range.
    Light::Field<int, Light::SqlRealName{"out_of_spec"}> outOfSpec{0};                     // 7
    Light::Field<Light::SqlAnsiString<64>, Light::SqlRealName{"captured_by"}> capturedBy;  // 8
    Light::Field<std::int64_t, Light::SqlRealName{"captured_at"}> capturedAt{0};           // 9
};

/// @brief A four-eyes verification of one result.
///
/// Separate row rather than a flag on `ResultRecord` so the verifier and the
/// capturer are both first-class, and so a verification cannot be silently
/// overwritten by a later result edit.
struct VerificationRecord {
    static constexpr std::string_view TableName = "lims_verifications";
    Light::Field<std::uint64_t, Light::PrimaryKey::ServerSideAutoIncrement, Light::SqlRealName{"id"}> id;  // 0
    Light::BelongsTo<&ResultRecord::id, Light::SqlRealName{"result_id"}> result;                           // 1
    Light::Field<Light::SqlAnsiString<64>, Light::SqlRealName{"verified_by"}> verifiedBy;                  // 2
    Light::Field<std::int64_t, Light::SqlRealName{"verified_at"}> verifiedAt{0};                           // 3
};

/// @brief A queued field update replay could not apply, held for a human.
///
/// The README's ODK answer: a stale-base update is **flagged**, never silently
/// merged and never silently dropped. The row keeps the queued payload
/// verbatim so the resolver can see exactly what the field client meant, and
/// both versions so they can see exactly how far it had drifted.
struct OfflineConflictRecord {
    static constexpr std::string_view TableName = "lims_offline_conflicts";
    Light::Field<std::uint64_t, Light::PrimaryKey::ServerSideAutoIncrement, Light::SqlRealName{"id"}> id;  // 0
    Light::BelongsTo<&SampleRecord::id, Light::SqlRealName{"sample_id"}> sample;                           // 1
    /// @brief The sample version the queued update was prepared against.
    Light::Field<std::int32_t, Light::SqlRealName{"base_version"}> baseVersion{0};  // 2
    /// @brief The sample version the server actually held at replay time.
    Light::Field<std::int32_t, Light::SqlRealName{"server_version"}> serverVersion{0};  // 3
    /// @brief `ConflictReason` as its underlying integer.
    Light::Field<int, Light::SqlRealName{"reason"}> reason{0};  // 4
    /// @brief `ConflictStatus` as its underlying integer.
    Light::Field<int, Light::SqlRealName{"status"}> status{0};  // 5
    /// @brief The queued payload, verbatim, as the field client serialised it.
    ///
    /// Deliberately stored as text rather than re-encoded from a decoded
    /// struct: re-encoding would silently normalise away anything the current
    /// action struct no longer understands, which is the exact journal-payload
    /// evolution failure the rung README warns about.
    Light::Field<Light::SqlDynamicAnsiString<4096>, Light::SqlRealName{"payload"}> payload;  // 6
    Light::Field<Light::SqlAnsiString<64>, Light::SqlRealName{"detected_by"}> detectedBy;    // 7
    Light::Field<std::int64_t, Light::SqlRealName{"detected_at"}> detectedAt{0};             // 8
    /// @brief Who resolved it, empty while the conflict is still open.
    Light::Field<Light::SqlAnsiString<64>, Light::SqlRealName{"resolved_by"}> resolvedBy;  // 9
    Light::Field<std::int64_t, Light::SqlRealName{"resolved_at"}> resolvedAt{0};           // 10
    /// @brief The resolver's stated rationale, empty while still open.
    Light::Field<Light::SqlAnsiString<255>, Light::SqlRealName{"resolution_note"}> resolutionNote;  // 11
};

/// @brief One queued operation this server has already *decided*.
///
/// `docs/spec/offline/offline.md` puts idempotency-key enforcement on the
/// **replay consumer**, not on the queue ("The queue stores the key verbatim
/// and never interprets, requires, or enforces uniqueness on it"). This table
/// is that enforcement, made durable: a second delivery of the same logical
/// field update is skipped rather than acted on again — which matters because
/// the shipped queues disagree about whether they dedup at enqueue time.
///
/// A row is written once the operation reaches a *terminal* decision, which is
/// applied **or** flagged as a conflict — not only applied. A flagged item is
/// owned by its conflict row from then on, so redelivering it must not raise a
/// second conflict about the same edit.
struct ReplayedOpRecord {
    static constexpr std::string_view TableName = "lims_replayed_ops";
    Light::Field<std::uint64_t, Light::PrimaryKey::ServerSideAutoIncrement, Light::SqlRealName{"id"}> id;  // 0
    /// @brief The queued item's `idempotencyKey`, verbatim. Unique.
    Light::Field<Light::SqlAnsiString<128>, Light::SqlRealName{"op_key"}> opKey;  // 1
    Light::Field<std::int64_t, Light::SqlRealName{"decided_at"}> decidedAt{0};    // 2
};

/// @brief One event lab committed and has not yet seen relayed: written in the transaction of the fact it reports,
///        deleted once the relay has delivered it.
struct LabOutboxRecord {
    static constexpr std::string_view TableName = "lims_outbox";
    Light::Field<std::uint64_t, Light::PrimaryKey::ServerSideAutoIncrement, Light::SqlRealName{"id"}> id;  // 0
    /// @brief `<module>.<event>:<aggregate id>:<aggregate version>`; the same for a redelivery.
    Light::Field<Light::SqlAnsiString<128>, Light::SqlRealName{"event_id"}> eventId;         // 1
    Light::Field<Light::SqlAnsiString<64>, Light::SqlRealName{"event_type"}> eventType;      // 2
    Light::Field<Light::SqlAnsiString<64>, Light::SqlRealName{"entity_key"}> entityKey;      // 3
    Light::Field<Light::SqlDynamicAnsiString<4096>, Light::SqlRealName{"payload"}> payload;  // 4
    Light::Field<Light::SqlAnsiString<64>, Light::SqlRealName{"principal"}> principal;       // 5
    Light::Field<std::int64_t, Light::SqlRealName{"recorded_at"}> recordedAt{0};             // 6
};

/// @brief One instrument of a site.
struct InstrumentRecord {
    static constexpr std::string_view TableName = "lims_instruments";
    Light::Field<std::uint64_t, Light::PrimaryKey::ServerSideAutoIncrement, Light::SqlRealName{"id"}> id;
    Light::Field<std::int64_t, Light::SqlRealName{"site_id"}> siteId{0};
    Light::Field<Light::SqlAnsiString<32>, Light::SqlRealName{"code"}> code;
    Light::Field<Light::SqlAnsiString<128>, Light::SqlRealName{"name"}> name;
    Light::Field<Light::SqlAnsiString<128>, Light::SqlRealName{"location"}> location;
    Light::Field<Light::SqlAnsiString<64>, Light::SqlRealName{"serial_number"}> serialNumber;
    /// @brief `InstrumentState` as its underlying integer.
    Light::Field<int, Light::SqlRealName{"state"}> state{0};
    /// @brief Why it is out of service; empty while it is in service.
    Light::Field<Light::SqlAnsiString<255>, Light::SqlRealName{"state_reason"}> stateReason;
    Light::Field<std::int64_t, Light::SqlRealName{"calibration_due_at"}> calibrationDueAt{0};
    Light::Field<int, Light::SqlRealName{"calibration_interval_days"}> calibrationIntervalDays{0};
    /// @brief Counts the writes on the instrument. Every write moves it first, so writes on one instrument run one
    /// after
    ///        another.
    Light::Field<std::int64_t, Light::SqlRealName{"revision"}> revision{0};
};

/// @brief One entry of an instrument's log. Never updated.
struct InstrumentEventRecord {
    static constexpr std::string_view TableName = "lims_instrument_events";
    Light::Field<std::uint64_t, Light::PrimaryKey::ServerSideAutoIncrement, Light::SqlRealName{"id"}> id;
    Light::Field<std::int64_t, Light::SqlRealName{"instrument_id"}> instrumentId{0};
    /// @brief `InstrumentEventKind` as its underlying integer.
    Light::Field<int, Light::SqlRealName{"kind"}> kind{0};
    Light::Field<Light::SqlAnsiString<255>, Light::SqlRealName{"note"}> note;
    Light::Field<Light::SqlAnsiString<64>, Light::SqlRealName{"recorded_by"}> recordedBy;
    Light::Field<std::int64_t, Light::SqlRealName{"recorded_at"}> recordedAt{0};
};

/// @brief One booking of an instrument, from `startsAt` up to and not including `endsAt`.
struct InstrumentBookingRecord {
    static constexpr std::string_view TableName = "lims_instrument_bookings";
    Light::Field<std::uint64_t, Light::PrimaryKey::ServerSideAutoIncrement, Light::SqlRealName{"id"}> id;
    Light::Field<std::int64_t, Light::SqlRealName{"instrument_id"}> instrumentId{0};
    Light::Field<Light::SqlAnsiString<128>, Light::SqlRealName{"purpose"}> purpose;
    Light::Field<Light::SqlAnsiString<64>, Light::SqlRealName{"booked_by"}> bookedBy;
    Light::Field<std::int64_t, Light::SqlRealName{"starts_at"}> startsAt{0};
    Light::Field<std::int64_t, Light::SqlRealName{"ends_at"}> endsAt{0};
};

/// @brief One 96-well plate. Its samples are `PlateWellRecord` rows.
struct PlateRecord {
    static constexpr std::string_view TableName = "lims_plates";
    Light::Field<std::uint64_t, Light::PrimaryKey::ServerSideAutoIncrement, Light::SqlRealName{"id"}> id;
    Light::Field<std::int64_t, Light::SqlRealName{"site_id"}> siteId{0};
    Light::Field<Light::SqlAnsiString<128>, Light::SqlRealName{"assay"}> assay;
    /// @brief Moved by every save of the layout; a save names the version it was made from.
    Light::Field<std::int64_t, Light::SqlRealName{"version"}> version{0};
    Light::Field<Light::SqlAnsiString<64>, Light::SqlRealName{"saved_by"}> savedBy;
    Light::Field<std::int64_t, Light::SqlRealName{"saved_at"}> savedAt{0};
};

/// @brief One sample in one well of a plate.
struct PlateWellRecord {
    static constexpr std::string_view TableName = "lims_plate_wells";
    Light::Field<std::uint64_t, Light::PrimaryKey::ServerSideAutoIncrement, Light::SqlRealName{"id"}> id;
    Light::Field<std::int64_t, Light::SqlRealName{"plate_id"}> plateId{0};
    /// @brief The well's name, such as `B3`.
    Light::Field<Light::SqlAnsiString<4>, Light::SqlRealName{"well"}> well;
    Light::Field<std::int64_t, Light::SqlRealName{"sample_id"}> sampleId{0};
};

/// @brief One stability study.
struct StabilityStudyRecord {
    static constexpr std::string_view TableName = "lims_stability_studies";
    Light::Field<std::uint64_t, Light::PrimaryKey::ServerSideAutoIncrement, Light::SqlRealName{"id"}> id;
    Light::Field<std::int64_t, Light::SqlRealName{"site_id"}> siteId{0};
    Light::Field<Light::SqlAnsiString<128>, Light::SqlRealName{"product"}> product;
    Light::Field<Light::SqlAnsiString<64>, Light::SqlRealName{"lot"}> lot;
    Light::Field<std::int64_t, Light::SqlRealName{"starts_on"}> startsOn{0};
    Light::Field<int, Light::SqlRealName{"containers_set_aside"}> containersSetAside{0};
    Light::Field<int, Light::SqlRealName{"containers_per_pull"}> containersPerPull{0};
    Light::Field<Light::SqlAnsiString<64>, Light::SqlRealName{"created_by"}> createdBy;
    Light::Field<std::int64_t, Light::SqlRealName{"created_at"}> createdAt{0};
};

/// @brief One planned pull of a study.
struct StabilityPullRecord {
    static constexpr std::string_view TableName = "lims_stability_pulls";
    Light::Field<std::uint64_t, Light::PrimaryKey::ServerSideAutoIncrement, Light::SqlRealName{"id"}> id;
    Light::Field<std::int64_t, Light::SqlRealName{"study_id"}> studyId{0};
    /// @brief `StorageCondition` as its underlying integer.
    Light::Field<int, Light::SqlRealName{"storage_condition"}> condition{0};
    /// @brief Months after the study's start.
    Light::Field<int, Light::SqlRealName{"month"}> month{0};
    Light::Field<std::int64_t, Light::SqlRealName{"due_at"}> dueAt{0};
    /// @brief Who took it; empty while it is still to be taken.
    Light::Field<Light::SqlAnsiString<64>, Light::SqlRealName{"taken_by"}> takenBy;
    /// @brief When it was taken; 0 while it is still to be taken.
    Light::Field<std::int64_t, Light::SqlRealName{"taken_at"}> takenAt{0};
};

/// @brief One analysis a study runs.
struct StabilityTestRecord {
    static constexpr std::string_view TableName = "lims_stability_tests";
    Light::Field<std::uint64_t, Light::PrimaryKey::ServerSideAutoIncrement, Light::SqlRealName{"id"}> id;
    Light::Field<std::int64_t, Light::SqlRealName{"study_id"}> studyId{0};
    Light::Field<std::int64_t, Light::SqlRealName{"analysis_id"}> analysisId{0};
    /// @brief `StabilityTestTiming` as its underlying integer.
    Light::Field<int, Light::SqlRealName{"timing"}> timing{0};
};

}  // namespace lims::db
