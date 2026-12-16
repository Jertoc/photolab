#pragma once

#include "adjustments.h"

#include <QImage>

// Lens blur (issue #25): blurs the developed, unturned photo by its depth map, so what lies at the
// focus depth stays sharp and the rest blurs the farther its depth is from the in-focus band. It runs
// after the masks and before the photo turns and crops (developUnturnedPhoto), so the map, which is
// in that frame as the automatic masks' maps are, stays on the photo, and the effects stay sharp.
namespace lensblur {

// The largest blur, at Amount 100, as a fraction of the photo's long edge: the radius of the blur's
// spread (close to a Gaussian of half that deviation), so the preview, the 1:1 view, and an export
// match closely. The box passes round the deviation to whole cells, so it runs from about 0.9 to
// 1.2 times that at different sizes (review of #227), and a level under about 2 px doesn't blur.
constexpr double MaxRadius = 0.03;

// How much of the blur a depth gets, from 0 (in focus) to 1: 0 within range / 200 of focus / 100,
// rising linearly over the next transition / 100 of depth (at least 0.01), all on the map's 0..1.
double strength(const Adjustments::LensBlur &blur, double depth);

// Blurs image (Format_ARGB32, RGBA64, or RGBX64) as blur says, in linear light, keeping alpha.
// Nothing happens without a map or at Amount 0. A sharp pixel doesn't spread into the blur around
// it: each blur level gathers only from pixels at least as blurred, so a subject in focus keeps its
// edge against a blurred background.
void apply(QImage &image, const Adjustments::LensBlur &blur);

}  // namespace lensblur
