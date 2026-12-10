#pragma once

// Plausible ranges for source metadata. readSourceMetadata treats a value
// outside them as missing, and the catalog refuses to store one, so anything
// the reader returns can always be saved. Change them here only, for both.
// Header-only with no dependencies, so the catalog can use it without Exiv2.

namespace MetadataLimits {

// UTC offsets run from -12:00 to +14:00 in practice; allow ±14:00 either way.
inline constexpr int maxUtcOffsetMinutes = 14 * 60;
// Positive values up to these bounds; larger ones are corrupt or placeholder data.
inline constexpr double maxFocalLengthMm = 10000;
inline constexpr double maxFNumber = 1000;
inline constexpr double maxExposureSeconds = 1e6;
inline constexpr int maxIso = 10'000'000;
// Decimal degrees, inclusive.
inline constexpr double maxLatitude = 90;
inline constexpr double maxLongitude = 180;

} // namespace MetadataLimits
