#pragma once

#include "adjustments.h"

#include <QImage>

// Whether the edits sharpen or reduce noise (issue #19); the radius and masking alone change nothing.
bool hasDetail(const Adjustments &edits);
// The image with color noise reduced, then luminance noise, then sharpened, as edits ask. scale is the
// image's pixels per full-resolution pixel (1 for the original's size, less for a preview), so the
// radii, measured at full resolution, shrink with it. 8-bit becomes ARGB32, as the effects make it.
QImage applyDetail(QImage image, const Adjustments &edits, double scale);
