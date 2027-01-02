// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <string_view>

/// @file
/// The specific refusal codes lab throws, which the lab catalogue words. Lab's other refusals are worded by their
/// class.

namespace lims {

/// @brief A site already has an instrument with that code; argument `code`.
inline constexpr std::string_view kInstrumentCodeTaken = "lims.instrument.codeTaken";
/// @brief Another booking covers part of the requested time; arguments `bookedBy` and `purpose`.
inline constexpr std::string_view kInstrumentBooked = "lims.instrument.booked";
/// @brief The instrument is out of service; argument `reason`.
inline constexpr std::string_view kInstrumentOutOfService = "lims.instrument.outOfService";
/// @brief The booking would run past the instant the instrument's calibration falls due.
inline constexpr std::string_view kInstrumentCalibrationDue = "lims.instrument.calibrationDue";
/// @brief Someone saved the plate after the version the save was made from; argument `savedBy`.
inline constexpr std::string_view kPlateChanged = "lims.plate.changed";
/// @brief A sample newly placed on a plate is not in progress at the plate's site; argument `well`.
inline constexpr std::string_view kPlateSampleUnavailable = "lims.plate.sampleUnavailable";
/// @brief A study's pulls need more containers than are set aside; arguments `needed` and `setAside`.
inline constexpr std::string_view kStabilityContainers = "lims.stability.containers";

/// @brief Every specific code lab throws.
inline constexpr std::array<std::string_view, 7> kLabRefusalCodes{
    kInstrumentCodeTaken, kInstrumentBooked,       kInstrumentOutOfService, kInstrumentCalibrationDue,
    kPlateChanged,        kPlateSampleUnavailable, kStabilityContainers};

}  // namespace lims
