#pragma once

#include "adjustments.h"

#include <QImage>
#include <QPointF>
#include <QRect>
#include <QSize>

#include <vector>

// Retouching (issue #24): heal and clone spots. Develop applies them to the lens-corrected photo
// before the quarter turns, geometry, and tone (developUnturnedPhoto), so the tone, effects, and
// masks, range masks included, all work on the retouched photo, and a spot turns and crops with it.
// Their geometry is in fractions of that photo and half diagonals, so a preview and an export of
// any size agree.
//
// Spots apply in order, each on what the ones before it left: a later spot's source or surroundings
// can be an earlier spot's result, and where two spots overlap, the later one is on top.
//
// A spot's circle has radius size half diagonals about its target. Its weight is 1 out to
// (1 - feather / 100) of the radius and fades smoothly to 0 at the edge, times opacity / 100, so
// every pixel outside the circle is left exactly as it was. Clone puts the pixels from the same
// place about the source through that weight. Heal puts the source's pixels plus a smooth
// correction: the difference between the target's surroundings and the source's, measured on a ring
// just outside the circle, carried inward as a membrane (the harmonic function with those values on
// the ring, from its first harmonics), so the patch takes the target's color and brightness at its
// edge and the source's texture inside. The source is offset by whole pixels, so its texture isn't
// softened, and its center is moved into the photo far enough that its circle lies within it where
// the photo is large enough; a pixel off the photo still reads the nearest edge pixel.
// The cost of a spot is a few operations per pixel of its circle.
namespace retouch {

// The spot's circle in an image of size: its center and radius in pixels (pixel centers at +0.5), the
// center the source is taken from after moving it into the photo, and the pixels it can change.
struct Placement {
    QPointF target;
    QPointF source;
    double radius = 0;
    QRect bounds;
};
Placement placement(const Adjustments::Spot &spot, QSize size);

// The spot's weight at a pixel center at distance from the target's center, before its opacity.
double weight(const Adjustments::Spot &spot, double radius, double distance);

// Applies spots in order to image, ARGB32 or RGBA64. Its alpha is left as it is.
void apply(QImage &image, const std::vector<Adjustments::Spot> &spots);

// A source for a spot of radius pixels at target (pixels of image): the center, at least the spot's
// width from target and within a few widths of it, whose ring of surroundings best matches the
// target's, the circle and ring inside image. Deterministic: the same image and spot find the same
// source. When the image has no room for one, a point beside target moved into the image.
QPointF findSource(const QImage &image, QPointF target, double radius);

}  // namespace retouch
