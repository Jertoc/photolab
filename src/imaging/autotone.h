#pragma once

#include "adjustments.h"

#include <QImage>
#include <optional>

// Auto tone (issue #13, third slice): the Exposure, Highlights, Shadows, Whites, and Blacks that give
// the photo shown (rotated and cropped, before any adjustment) a balanced tonal range, keeping every
// other setting of edits. It develops a small copy through the real pipeline with those other
// settings (curves aside), and bisects each control, since develop is monotonic in each:
//  - Exposure so the median luminance is 46% (about 118 of 255), within the slider's +-3 EV, in
//    0.05 EV steps;
//  - Blacks down so the 0.5th percentile is at most 3%, then Whites up so the 99.5th is at least 97%:
//    it stretches the range, never lifting real blacks or dimming real whites;
//  - Highlights from the share above 90% beyond an even spread's 10%, down to -60, and Shadows from
//    the share below 12% beyond 12%, up to 50.
// Exposure and the others take turns, three rounds, since each moves what the other aims at.
// A flat photo (under 4% between those percentiles) gets exposure alone. Transparent pixels don't
// count. Nothing when no pixel counts.
std::optional<Adjustments> autoTone(const QImage &shown, const Adjustments &edits);

// The controls autoTone sets.
inline constexpr std::array<Adjustments::Control, 5> autoToneControls{
    Adjustments::Exposure, Adjustments::Highlights, Adjustments::Shadows, Adjustments::Whites, Adjustments::Blacks};
