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

// Editable text, in UTF-16 code units after trimming: one line for a title, creator, or copyright,
// several for a caption (the IPTC caption limit), and one line for a keyword.
inline constexpr int maxLineLength = 256;
inline constexpr int maxCaptionLength = 2000;
inline constexpr int maxKeywordLength = 256;
// The most levels readSidecar takes in one lr:hierarchicalSubject entry. Matching a filter costs the square
// of a keyword's depth, so a damaged file could otherwise stall the library; real trees are a few levels deep.
inline constexpr int maxKeywordDepth = 64;

// The largest sidecar readSidecar reads; a larger file is refused unread. Real sidecars are a few
// kilobytes, and Lightroom's with a full develop history stay well under a megabyte.
inline constexpr long long maxSidecarBytes = 8LL * 1024 * 1024;

} // namespace MetadataLimits
