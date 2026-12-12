#pragma once

#include "adjustments.h"

#include <QImage>
#include <optional>
#include <vector>

// Auto tone (issue #13, third slice): the Exposure, Highlights, Shadows, Whites, and Blacks that give
// the photo shown (rotated and cropped, before any adjustment) a fuller tonal range while keeping its
// key, and every other setting of edits. It develops a small copy through the real pipeline with
// those other settings (curves aside), and finds each control by bisection, since develop is
// monotonic in each, in one ordered pass:
//  1. Exposure moves the median of the non-black pixels halfway to 46%, in 0.05 EV steps, bounded by
//     the photo's own range: darkening never pulls the 99.5th percentile below where it was (95% at
//     most, unless over 5% of the photo is blown, which then stays white), and brightening never
//     clips more than 1% more of the photo. A target out of reach
//     moves nothing. So a snow scene stays bright and a night scene dark.
//  2. Blacks, only down, brings a 0.5th percentile above 3% to about 3%; Whites, only up, a 99.5th
//     below 97% toward 97%, within the same clipping budget. They stretch the range without lifting
//     blacks, dimming whites, or flattening saturated highlights.
//  3. Highlights opens tones crowded between 90% and white (blown pixels can't be recovered) beyond
//     an even spread's 10%, down to -60, and Shadows tones below 12% beyond 12%, up to 50, measured
//     once after the endpoints. Shadows too stays within the clipping budget, which Exposure,
//     Whites, and Shadows share: together they never clip more than 1% more of the photo.
// A flat photo (under 4% between those percentiles) gets exposure alone. Transparent pixels don't
// count. The controls in fixed keep their values from edits and the others are found around them
// (the CLI's explicit tone flags). Nothing when no pixel counts.
std::optional<Adjustments> autoTone(const QImage &shown, const Adjustments &edits,
                                    const std::vector<Adjustments::Control> &fixed = {});

// The controls autoTone sets.
inline constexpr std::array<Adjustments::Control, 5> autoToneControls{
    Adjustments::Exposure, Adjustments::Highlights, Adjustments::Shadows, Adjustments::Whites, Adjustments::Blacks};
