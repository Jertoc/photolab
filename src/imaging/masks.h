#pragma once

#include "adjustments.h"

#include <QImage>
#include <QPointF>
#include <QRect>
#include <QTransform>

#include <optional>
#include <vector>

// Masks (issue #22). A mask's weight, from 0 to 1, is worked out at each pixel of the image being
// developed, from its geometry in fractions of the lens-corrected photo before the quarter turns and
// geometry, so a preview and an export of any size agree. Developing blends, mask by mask in order,
// the photo developed again with the mask's local adjustments through that weight, after the tone
// and before orientPhoto: each adds its change to the photo without masks, by its weight. Where
// every weight is 0 the pixels are exactly the photo without masks.
namespace masks {

// How far a local control at 100 moves the photo's own control: a whole EV of Exposure is 100 of
// its units, so a local Exposure of 100 adds 3 EV (300), the global range's reach; the others add
// one of the photo's units per local unit.
int localScale(Adjustments::Mask::Local local);
// The photo's edits with the mask's local adjustments added to its own controls, each clamped to
// the control's range.
Adjustments localEdits(const Adjustments &edits, const Adjustments::Mask &mask);

// The weight at a point given in pixels of an image of size (pixel centers at +0.5).
double weightAt(const Adjustments::Mask &mask, QSize size, QPointF pixel);
// The pixels of an image of size whose weight can be above 0, possibly more; empty for none.
QRect reach(const Adjustments::Mask &mask, QSize size);

// Adds the mask's change through its weight to image, over bounds: the difference between layer,
// the photo developed with the mask's local edits (its top left at image's pixel origin), and base,
// the photo developed without masks, image's size. Several masks add up, in order, each clamped.
// All have developing's format. Where the weight is 1 and no other mask reaches, image is layer.
void blend(QImage &image, const QImage &base, const QImage &layer, QPoint origin, QRect bounds,
           const Adjustments::Mask &mask);

// The overlay QML lays over the photo: red, at up to half opacity by the mask's weight, for an
// unturned image of size.
QImage overlay(const Adjustments::Mask &mask, QSize size);

// Where a point of the unturned photo, in its own pixels for a photo of size, is shown after the
// quarter turns and geometry (in the canvas's pixels, before the crop); and back, nothing for a
// point no point of the photo is shown at.
QTransform orientTransform(QSizeF size, const Adjustments &edits);
std::optional<QPointF> unorientPoint(QPointF shown, QSizeF size, const Adjustments &edits);

// The edits that decide a developed layer, for the cache: the masks, crop, rotation, geometry, and
// every control that doesn't rebuild the base cleared.
Adjustments developKey(Adjustments edits);

// A cache of mask layers developed at preview sizes (at most maxCachedPixels), keyed by the source
// image, depth, and developKey of the local edits, so moving a mask's geometry or another mask's
// controls doesn't develop the layer again. Thread-safe.
inline constexpr qint64 maxCachedPixels = 4'000'000;
std::optional<QImage> cachedLayer(qint64 sourceKey, QSize size, bool deep, const Adjustments &key);
void storeLayer(qint64 sourceKey, QSize size, bool deep, const Adjustments &key, const QImage &layer);
void clearCache();

}  // namespace masks
