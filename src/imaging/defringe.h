#pragma once

#include "adjustments.h"

#include <QImage>

// Defringe (issue #18, slice 2): purple and green fringes along high-contrast edges, the
// longitudinal chromatic aberration no radial scale can move, pulled toward their own luma.
namespace defringe {

// The center hues, in HSV degrees, at a hue control's 0, and how far a hue control moves them.
constexpr double purpleCenter = 285;
constexpr double greenCenter = 100;
constexpr double maxHueShift = 40;

bool hasDefringe(const Adjustments &edits);
// The image defringed, in place where its format allows. scale is the image's pixels per
// full-resolution pixel, so the edge test's reach, 2 full-resolution pixels, shrinks with it.
QImage apply(QImage image, const Adjustments &edits, double scale);

}  // namespace defringe
