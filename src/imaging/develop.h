#pragma once

#include "adjustments.h"

#include <QImage>
#include <array>
#include <optional>

QSize rotatedSize(QSize size, int rotation);
QImage cropPhoto(const QImage &image, const QRect &crop, QSize fullSize);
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
