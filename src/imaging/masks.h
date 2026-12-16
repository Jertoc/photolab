#pragma once

#include "adjustments.h"
#include "cubelut.h"

#include <QColor>
#include <QImage>
#include <QPointF>
#include <QRect>
#include <QTransform>

#include <functional>
#include <memory>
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

// The weight at a point given in pixels of an image of size (pixel centers at +0.5). A range mask
// (slice 3) weighs the pixel's color in base, the photo developed without masks at that size
// (developUnturnedPhoto with the masks cleared), and nothing without it.
double weightAt(const Adjustments::Mask &mask, QSize size, QPointF pixel, const QImage &base = {});
// Range masks' color space: CIE Lab (D65) of an sRGB color, its channels from 0 to 1 as encoded;
// and back, to sRGB clipped to its gamut, for showing a sample.
Adjustments::Mask::LabColor labOf(double red, double green, double blue);
QColor colorOf(const Adjustments::Mask::LabColor &lab);
// The Lab of the pixels of base within radius of pixel (a square), averaged in linear light; none
// for a pixel off base.
std::optional<Adjustments::Mask::LabColor> sampleColor(const QImage &base, QPointF pixel, int radius);
// The pixels of an image of size whose weight can be above 0, possibly more; empty for none.
QRect reach(const Adjustments::Mask &mask, QSize size);

// Adds the mask's change through its weight to image, over bounds: the difference between layer,
// the photo developed with the mask's local edits (its top left at image's pixel origin), and base,
// the photo developed without masks, image's size, which a range mask weighs. Several masks add up,
// in order, each clamped.
// All have developing's format. Where the weight is 1 and no other mask reaches, image is layer.
void blend(QImage &image, const QImage &base, const QImage &layer, QPoint origin, QRect bounds,
           const Adjustments::Mask &mask);

// The overlay QML lays over the photo: red, at up to half opacity by the mask's weight, for an
// unturned image of size; a range mask's from base, as for weightAt.
QImage overlay(const Adjustments::Mask &mask, QSize size, const QImage &base = {});

// Where a point of the unturned photo, in its own pixels for a photo of size, is shown after the
// quarter turns and geometry (in the canvas's pixels, before the crop); and back, nothing for a
// point no point of the photo is shown at.
QTransform orientTransform(QSizeF size, const Adjustments &edits);
std::optional<QPointF> unorientPoint(QPointF shown, QSizeF size, const Adjustments &edits);

// The edits that decide a developed layer, for the cache: the masks, crop, rotation, geometry, and
// every control that doesn't rebuild the base cleared.
Adjustments developKey(Adjustments edits);

// What a developed layer was developed from: the source image, its size and depth, developKey of the
// local edits, and the look as applied. The look is the table the resolver returned, kept alive so
// its identity can't be reused; a look the recipe names but that wasn't applied (not read yet, or
// missing) is null, with edits.look cleared, so a layer without it never stands in for one with it.
struct LayerKey {
    qint64 source = 0;
    QSize size;
    bool deep = false;
    Adjustments edits;
    std::shared_ptr<const CubeLut> look;
    bool operator==(const LayerKey &other) const {
        return source == other.source && size == other.size && deep == other.deep && look == other.look &&
               edits == other.edits;
    }
};

// A cache of mask layers developed at preview sizes (at most maxCachedPixels), so moving a mask's
// geometry or another mask's controls doesn't develop the layer again. Thread-safe. Only develops
// under a CacheLayers on their thread use it (the editor's preview), so exports, thumbnails, and
// stored previews don't push the preview's layers out.
inline constexpr qint64 maxCachedPixels = 4'000'000;
std::optional<QImage> cachedLayer(const LayerKey &key);
void storeLayer(const LayerKey &key, const QImage &layer);
void clearCache();
int cachedLayerCount();
// A brush component's weight at each pixel of an image of size, 0 to 1, as a brush mask's part
// before any invert: lens blur's brushes (issue #25 slice 2). The editor's preview keeps the map, as
// a brush mask's, so painting a stroke paints only it.
std::function<float(int, int)> brushWeights(const Adjustments::MaskComponent &brush, QSize size);
// The brush maps the preview keeps (see weightAt): a brush mask's painted weight at one size.
int cachedBrushMapCount();
// How many brush maps the preview painted from no cached map since clearCache.
int fullBrushPaints();

// While one exists, developBasePhoto on its thread caches mask layers.
class CacheLayers {
public:
    CacheLayers();
    ~CacheLayers();
    CacheLayers(const CacheLayers &) = delete;
    CacheLayers &operator=(const CacheLayers &) = delete;
    static bool active();

private:
    bool m_previous;
};

}  // namespace masks
