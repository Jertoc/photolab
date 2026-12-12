#pragma once

#include "adjustments.h"

#include <QImage>
#include <optional>
#include <vector>

// Auto tone (issue #13, third slice): the Exposure, Highlights, Shadows, Whites, and Blacks that give
// the photo shown (rotated and cropped, before any adjustment) a fuller tonal range while keeping its
// key, and every other setting of edits. It develops a sample of the photo's pixels (256 on the long
// edge, picked rather than averaged so thin highlights count) through the real pipeline with those
// other settings (curves aside), and finds each control by bisection, since develop is monotonic in
// each, in one ordered pass. Black pixels (at most 2%: a mat, letterbox bars, a night sky) are left
// out of the median and of the Highlights and Shadows shares.
//  1. Exposure moves the median of the non-black pixels halfway to 46%, in 0.05 EV steps, bounded by
//     the photo's own range: darkening never pulls the 99.5th percentile below where it was (95% at
//     most, unless over 5% of the photo is blown, which then stays white). Exposure that barely
//     moves the median (pure primaries) does nothing, and so does a photo over 98% black. So a snow
//     scene stays bright, a night scene dark, and a photo three stops under is still lifted.
//  2. Blacks, only down, brings a 0.5th percentile above 3% to about 3%; Whites, only up, a 99.5th
//     below 97% toward 97%. They stretch the range without lifting blacks or dimming whites.
//  3. Highlights opens tones crowded between 90% and white (blown pixels can't be recovered) beyond
//     an even spread's 10%, down to -60, and Shadows tones below 12% beyond 12%, up to 50, measured
//     once after the endpoints.
// Exposure, Blacks, Whites, and Shadows share a clipping budget (a saturated color reaches white long
// before its luminance does): together they put at most 1% more of the sample's pixels at white than
// it started with, and visibly change the color of at most 1% of it where a channel already at white
// can't rise with the others (a sunset sky turning yellow; near-white turning white doesn't count).
// A flat photo (under 4% between those percentiles) gets exposure alone. Transparent pixels don't
// count. The controls in fixed keep their values from edits and the others are found around them
// (the CLI's explicit tone flags). Nothing when no pixel counts.
std::optional<Adjustments> autoTone(const QImage &shown, const Adjustments &edits,
                                    const std::vector<Adjustments::Control> &fixed = {});

// The controls autoTone sets.
inline constexpr std::array<Adjustments::Control, 5> autoToneControls{
    Adjustments::Exposure, Adjustments::Highlights, Adjustments::Shadows, Adjustments::Whites, Adjustments::Blacks};
