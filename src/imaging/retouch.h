#pragma once

#include "adjustments.h"

#include <QImage>
#include <QTransform>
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
//
// Red eye and pet eye (slice 3) have no source. Within the pupil, a disk of pupil% of the circle's
// radius at full strength to 80% of it and fading to its edge, red eye corrects only red pixels: a
// soft test of how far red stands above both green and blue (nothing where it doesn't; relative to
// red, times how near green and blue are to each other, so a red or orange-red pupil scores and brown,
// skin, green, blue, purple, or gray doesn't; from 0.3, where nothing changes,
// to 0.45, fully), replacing the pixel by a neutral of its own green and blue, darkened to
// 1 - 0.8 * darken / 100 of it, so skin, eyelid, and iris keep their color. Pet eye fills the pupil
// with a dark neutral (5% of white plus a tenth of the pixel's luminance, so a little texture stays,
// never above the pixel's own luminance, so an already dark pupil isn't lifted),
// whatever the eyeshine's color, with an optional catchlight: a soft highlight a fifth of the pupil
// wide, up and to the left of its middle as the photo is shown (turned, flipped, and straightened;
// a perspective's tilt is ignored). Feather and opacity are heal and clone's only.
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

// The turn of directions from the unturned photo to the photo as shown: the quarter turns, flips,
// and straighten (the perspective's tilt is left out; it bends a direction little at a pupil's size).
QTransform shownTurn(const Adjustments &edits);
// Applies spots in order to image, ARGB32 or RGBA64. Its alpha is left as it is. shown is the turn
// of the photo as shown (shownTurn), which places pet eye's catchlight up and to the left as seen.
void apply(QImage &image, const std::vector<Adjustments::Spot> &spots, const QTransform &shown = {});
// The edits' spots, with the edits' turn.
void apply(QImage &image, const Adjustments &edits);

// A source for a spot of radius pixels at target (pixels of image): the center, at least the spot's
// width from target and within a few widths of it, whose ring of surroundings best matches the
// target's, the circle and ring inside image. Deterministic: the same image and spot find the same
// source. When the image has no room for one, a point beside target moved into the image.
QPointF findSource(const QImage &image, QPointF target, double radius);

}  // namespace retouch
