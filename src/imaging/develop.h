#pragma once

#include "adjustments.h"
#include "cubelut.h"

#include <memory>
#include <QImage>
#include <array>
#include <optional>

QSize rotatedSize(QSize size, int rotation);
QImage cropPhoto(const QImage &image, const QRect &crop, QSize fullSize);

// Geometry (issue #17). The canvas is the photo after its quarter turns; flip, straighten, and
// perspective, in that order, keep its size and its center.
// Where a point of the turned photo is shown, for a canvas of that size at any scale.
QTransform geometryTransform(QSizeF canvas, const Adjustments &edits);

// The part of the geometry that moves the photo's edges: straighten (tenths of a degree), then
// perspective. A flip maps the canvas onto itself, so the photo's outline doesn't depend on it.
struct PhotoWarp {
    PhotoWarp(int straighten = 0, int vertical = 0, int horizontal = 0)
        : straighten(straighten), vertical(vertical), horizontal(horizontal) {}
    int straighten;
    int vertical;
    int horizontal;
    bool isIdentity() const { return !straighten && !vertical && !horizontal; }
    bool operator==(const PhotoWarp &other) const {
        return straighten == other.straighten && vertical == other.vertical && horizontal == other.horizontal;
    }
};
PhotoWarp warpOf(const Adjustments &edits);
// Whether a RAW-preserving DNG can hold the photo's geometry: its orientation holds the quarter turns
// and flips, but nothing straightens, tilts, or undistorts its sensor data, or moves a fringe (issue
// #18), or applies a lens profile (slice 3). Lens vignetting is only recorded in its XMP, like the
// other adjustments.
bool dngKeepsGeometry(const Adjustments &edits);
// A point of the canvas, after any flip, where the warp shows it; and back. Back is nothing for a
// point no point of the plane is shown at.
QPointF warpPoint(QPointF point, QSizeF canvas, PhotoWarp warp);
std::optional<QPointF> unwarpPoint(QPointF shown, QSizeF canvas, PhotoWarp warp);
// The perspective's tilt as the homogeneous coefficients of x and y in the canvas's centered
// pixels: a point p is shown at p / (1 + a.x + b.y).
std::pair<double, double> perspectiveTilt(QSizeF canvas, int vertical, int horizontal);
// What a quarter turn clockwise (or not) makes of the perspective, as seen on the turned photo.
std::pair<int, int> turnPerspective(int vertical, int horizontal, bool clockwise);
// The turned photo flipped and straightened, the same size; what falls outside is transparent, or
// black in an opaque format, and always outside the crop.
QImage applyGeometry(const QImage &turned, const Adjustments &edits);
// The quarter turns, then the geometry: the photo as the crop is measured on it.
QImage orientPhoto(const QImage &image, const Adjustments &edits);
// Whether a crop of the canvas lies inside the warped photo, a small margin in from its edges.
bool cropInsidePhoto(const QRect &crop, QSize canvas, PhotoWarp warp);
// The crop shrunk about its center (the canvas's, if its own is outside) until it lies inside the
// warped photo, then to the aspect if one is locked. An empty crop is the whole canvas; a crop
// already inside is kept; when none fits, no crop. Without a warp, the crop as it is.
QRect constrainCrop(const QRect &crop, QSize canvas, PhotoWarp warp, QSize aspect = {});
// With highBitDepth the result is 16-bit RGBA64 (issue #12), for a 16-bit export; else 8-bit ARGB32,
// as the editor's preview and an 8-bit export use. Effects keep the depth they're given.
QImage developBasePhoto(const QImage &source, const Adjustments &edits, bool highBitDepth = false);
// developBasePhoto before orientPhoto: the unturned photo, the masks applied. With the masks cleared,
// the photo a range mask (issue #22) weighs. Heal and clone spots (issue #24, retouch.h) apply after
// the lens corrections and before the tone, so that photo is retouched too.
QImage developUnturnedPhoto(const QImage &source, const Adjustments &edits, bool highBitDepth = false);

// source in the format developing works in, through look by amount (1 to 100) when there is one:
// where developBasePhoto starts. A caller holding the table already (an export that checked it, the
// command line's --look) develops this with the recipe's look cleared, so it is read once.
QImage developInput(const QImage &source, bool highBitDepth, const CubeLut *look = nullptr, int amount = 100);

// How a recipe's look (issue #144, slice 4) becomes the table to apply: installed by the look store,
// which imaging doesn't know. Null, or a resolver returning null (no look, or a missing one),
// develops without one. Called from any thread.
using LookResolver = std::shared_ptr<const CubeLut> (*)(const Adjustments::LookChoice &);
void setLookResolver(LookResolver resolver);
// Defringe (issue #18, see defringe.h), detail (issue #19, see detail.h), then the effects. scale is the image's pixels per full-resolution
// pixel: 1 for an export or the 1:1 view, less for a preview.
QImage applyEffects(QImage image, const Adjustments &edits, double scale = 1.0);
QImage developPhoto(const QImage &source, const Adjustments &edits, bool highBitDepth = false);

// White balance (issue #13): the linear-light gains Temperature and Tint give red, green, and blue,
// normalized so a gray keeps its luminance. Temperature is a stop of red against blue at +-100 (positive
// warmer); Tint about 0.7 stop of green (positive toward magenta). Both 0 is exactly {1, 1, 1}.
std::array<double, 3> whiteBalanceGains(int temperature, int tint);
// The Temperature and Tint that make an sRGB sample neutral, clamped to their ranges; nullopt when
// a channel is too dark to judge.
struct WhiteBalance {
    int temperature = 0;
    int tint = 0;
};
std::optional<WhiteBalance> neutralWhiteBalance(double red, double green, double blue);

// Sampled colors (issue #14): the range a picked color starts, at the default width with no shifts;
// nullopt when it is too gray (under 8% HSV saturation) to choose colors by hue. The channels are
// display values from 0 to 1, as the mixer sees them (see mixerInput).
std::optional<Adjustments::SampledColor> sampledColor(double red, double green, double blue);
// The image as the color mixer sees it: developed through the tone tables (white balance, exposure,
// contrast, endpoints, curves), before the mixer, sampled colors, black and white, Saturation,
// Vibrance, Shadows, Highlights, Warmth, and color grading, and without the lens corrections and the
// geometry, since image is the photo as shown, which has them.
QImage mixerInput(const QImage &image, Adjustments edits);
