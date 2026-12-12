#pragma once

#include "adjustments.h"

#include <QImage>
#include <array>
#include <optional>

QSize rotatedSize(QSize size, int rotation);
QImage cropPhoto(const QImage &image, const QRect &crop, QSize fullSize);

// Geometry (issue #17). The canvas is the photo after its quarter turns; straighten and flip keep
// its size and turn about its center.
// Where a point of the turned photo is shown, for a canvas of that size at any scale.
QTransform geometryTransform(QSizeF canvas, const Adjustments &edits);
// The turned photo flipped and straightened, the same size; what falls outside is transparent, or
// black in an opaque format, and always outside the crop.
QImage applyGeometry(const QImage &turned, const Adjustments &edits);
// The quarter turns, then the geometry: the photo as the crop is measured on it.
QImage orientPhoto(const QImage &image, const Adjustments &edits);
// Whether a crop of the canvas lies inside the straightened photo, a small margin in from its edges.
bool cropInsidePhoto(const QRect &crop, QSize canvas, int straighten);
// The crop shrunk about its center (the canvas's, if its own is outside) until it lies inside the
// straightened photo, then to the aspect if one is locked. An empty crop is the whole canvas; a
// crop already inside is kept. Without straighten, the crop as it is.
QRect constrainCrop(const QRect &crop, QSize canvas, int straighten, QSize aspect = {});
// With highBitDepth the result is 16-bit RGBA64 (issue #12), for a 16-bit export; else 8-bit ARGB32,
// as the editor's preview and an 8-bit export use. Effects keep the depth they're given.
QImage developBasePhoto(const QImage &source, const Adjustments &edits, bool highBitDepth = false);
QImage applyEffects(QImage image, const Adjustments &edits);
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
// Vibrance, Shadows, Highlights, Warmth, and color grading, and unrotated.
QImage mixerInput(const QImage &image, Adjustments edits);
