#include "scopes.h"

#include <algorithm>
#include <cmath>

namespace {
// The vectorscope's middle cell, where neutral colors land.
constexpr int half = ScopeReading::ScopeSide / 2;

// Each pixel's channels in 8-bit units, its luma (qGray's weights), and whether it clips.
struct Sample {
    int red, green, blue, luma;
    bool highlight, shadow, visible;
};

template <typename Visit>
void forEachPixel(const QImage &image, const Visit &visit) {
    const bool deep = image.depth() >= 64;
    const QImage pixels = image.convertToFormat(deep ? QImage::Format_RGBA64 : QImage::Format_ARGB32);
    for (int y = 0; y < pixels.height(); ++y) {
        if (deep) {
            const auto *row = reinterpret_cast<const QRgba64 *>(pixels.constScanLine(y));
            for (int x = 0; x < pixels.width(); ++x) {
                const QRgba64 p = row[x];
                const int r = p.red(), g = p.green(), b = p.blue();
                visit(x, y, Sample{r / 257, g / 257, b / 257, (r * 11 + g * 16 + b * 5) / 32 / 257,
                                   r == 65535 || g == 65535 || b == 65535, r == 0 || g == 0 || b == 0,
                                   p.alpha() > 0});
            }
        } else {
            const auto *row = reinterpret_cast<const QRgb *>(pixels.constScanLine(y));
            for (int x = 0; x < pixels.width(); ++x) {
                const QRgb p = row[x];
                const int r = qRed(p), g = qGreen(p), b = qBlue(p);
                visit(x, y, Sample{r, g, b, qGray(p), r == 255 || g == 255 || b == 255, r == 0 || g == 0 || b == 0,
                                   qAlpha(p) > 0});
            }
        }
    }
}
}  // namespace

ScopeReading readScopes(const QImage &image, int maxSamples) {
    ScopeReading reading;
    if (image.isNull())
        return reading;
    // Every stride-th pixel along each axis is sampled for the histograms and the vectorscope.
    const double area = double(image.width()) * image.height();
    const int stride = std::max(1, int(std::ceil(std::sqrt(area / std::max(1, maxSamples)))));
    forEachPixel(image, [&](int x, int y, const Sample &s) {
        if (!s.visible)
            return;
        ++reading.pixels;
        reading.clippedHighlights += s.highlight;
        reading.clippedShadows += s.shadow;
        if (x % stride || y % stride)
            return;
        ++reading.luminance[s.luma * ScopeReading::Bins / 256];
        ++reading.red[s.red * ScopeReading::Bins / 256];
        ++reading.green[s.green * ScopeReading::Bins / 256];
        ++reading.blue[s.blue * ScopeReading::Bins / 256];
        // -255..255 differences, scaled so ±128 reaches the edge; stronger colors stay on it.
        const auto cell = [](int difference) {
            return std::clamp(int(std::lround(difference * half / 128.0)), -half, half);
        };
        const int column = half + cell(s.blue - s.luma);
        const int row = half - cell(s.red - s.luma);
        ++reading.vectorscope[row * ScopeReading::ScopeSide + column];
    });
    return reading;
}

QImage clippingOverlay(const QImage &image) {
    QImage overlay(image.size(), QImage::Format_ARGB32_Premultiplied);
    if (overlay.isNull())
        return overlay;
    overlay.fill(Qt::transparent);
    forEachPixel(image, [&](int x, int y, const Sample &s) {
        if (!s.visible || !(s.highlight || s.shadow))
            return;
        const QRgb color = s.highlight && s.shadow ? qRgb(170, 60, 220) : s.highlight ? qRgb(255, 40, 40) : qRgb(40, 110, 255);
        reinterpret_cast<QRgb *>(overlay.scanLine(y))[x] = color;
    });
    return overlay;
}
