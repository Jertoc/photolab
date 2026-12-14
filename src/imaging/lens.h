#pragma once

#include "adjustments.h"

#include <QImage>

// Manual lens corrections (issue #18, slice 1): distortion, lateral chromatic aberration (the red/cyan
// and blue/yellow fringes), and light falloff, measured on the whole unturned photo about its center
// in units of its half diagonal, so a preview and an export of any size agree. They run in one pass
// before the tone, so the tone works on the corrected light, and before the quarter turns, flips, and
// straighten, with which they commute: every correction is symmetric about the center.
namespace lens {

// Where an output pixel at radius r (0 at the center, 1 at a corner) takes its light from, as a
// fraction of r, for one channel: the distortion's cubic, times the auto scale that keeps the frame
// filled, times the channel's fringe scale. 0 is red, 1 green, 2 blue.
struct Mapping {
    double distortion = 0;         // a in r (1 - a r^2): positive corrects barrel, negative pincushion.
    double scale = 1;              // At most 1: what keeps every channel's corners inside the photo.
    std::array<double, 3> fringe{1, 1, 1};
    double sourceRadius(double r, int channel) const { return scale * fringe[channel] * r * (1 - distortion * r * r); }
};
Mapping mappingOf(const Adjustments &edits);

// The falloff correction's gain in linear light at radius r: 1 at the center and everywhere when
// Lens vignetting is 0.
double vignettingGain(const Adjustments &edits, double r);

bool hasCorrections(const Adjustments &edits);
bool movesPixels(const Adjustments &edits);

// image corrected in place. A format other than 8-bit ARGB32 or RGB32 or 16-bit RGBA64 or RGBX64 is
// converted to ARGB32 or RGBA64 first.
void apply(QImage &image, const Adjustments &edits);

}  // namespace lens
