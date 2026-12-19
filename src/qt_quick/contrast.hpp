// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <QPalette>
#include <Qt>
#include <functional>

class QQmlEngine;

/// @file
/// @brief What the platform asks of an application's colours, and the place a test stands in for the platform.

namespace morph::qt_quick::detail {

/// What the platform reports about the colours its user wants.
struct PlatformLook {
    /// Whether the user asks for more contrast.
    bool highContrast = false;
    /// The colour scheme; `Unknown` on Windows while a contrast theme is on.
    Qt::ColorScheme scheme = Qt::ColorScheme::Unknown;
    /// The application's palette, which tells a light contrast theme from a dark one while the scheme is unknown.
    QPalette palette;
};

/// Reads what the platform reports.
using PlatformLookReader = std::function<PlatformLook()>;

/// What Qt reports now. Qt has no contrast preference before 6.10: there `highContrast` is false.
/// @return It.
[[nodiscard]] PlatformLook platformLook();

/// Replaces how every engine in the process reads the platform, so a test can set a preference without touching the
/// machine's. It announces nothing: an engine reads again when Qt signals a change or the next time it is told to
/// follow. GUI thread only.
/// @param reader The reader; empty is `platformLook`.
/// @return The reader it replaces.
PlatformLookReader setPlatformLookReader(PlatformLookReader reader);

/// Starts following the platform's contrast preference in @p engine, unless the host told it to ignore it, and draws
/// what the platform reports now.
/// @param engine The engine.
void followContrast(QQmlEngine& engine);

}  // namespace morph::qt_quick::detail
