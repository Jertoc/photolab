#include "scopes.h"

#include <algorithm>
#include <cmath>

namespace {
// Each pixel's channels in 8-bit units, its luma (qGray's weights), its color differences, and
// whether it clips.
struct Sample {
    int red, green, blue, luma;
    double cb, cr;
    bool highlight, shadow, visible;
};

// BT.601's Cb and Cr of 8-bit channels (or 16-bit ones divided by 257), each within ±128.
void colorDifferences(double r, double g, double b, double &cb, double &cr) {
    const double y = 0.299 * r + 0.587 * g + 0.114 * b;
    cb = 0.564 * (b - y);
    cr = 0.713 * (r - y);
}

template <typename Visit>
void forEachPixel(const QImage &image, const Visit &visit) {
    const bool deep = image.depth() >= 64 || image.format() == QImage::Format_Grayscale16;
    // RGB32 and ARGB32 are read as they are; every other format is converted to one with straight
    // alpha.
    const bool native = image.format() == QImage::Format_RGB32 || image.format() == QImage::Format_ARGB32;
    const QImage pixels = native ? image : image.convertToFormat(deep ? QImage::Format_RGBA64 : QImage::Format_ARGB32);
    const bool opaque = pixels.format() == QImage::Format_RGB32;
    for (int y = 0; y < pixels.height(); ++y) {
        if (deep) {
            const auto *row = reinterpret_cast<const QRgba64 *>(pixels.constScanLine(y));
            for (int x = 0; x < pixels.width(); ++x) {
                const QRgba64 p = row[x];
                const int r = p.red(), g = p.green(), b = p.blue();
                Sample s{r / 257, g / 257, b / 257, (r * 11 + g * 16 + b * 5) / 32 / 257, 0, 0,
                         r == 65535 || g == 65535 || b == 65535, r == 0 || g == 0 || b == 0, p.alpha() > 0};
                colorDifferences(r / 257.0, g / 257.0, b / 257.0, s.cb, s.cr);
                visit(x, y, s);
            }
        } else {
            const auto *row = reinterpret_cast<const QRgb *>(pixels.constScanLine(y));
            for (int x = 0; x < pixels.width(); ++x) {
                const QRgb p = row[x];
                const int r = qRed(p), g = qGreen(p), b = qBlue(p);
                // RGB32 is opaque whatever its unused byte holds.
                const bool visible = opaque || qAlpha(p) > 0;
                Sample s{r, g, b, qGray(p), 0, 0, r == 255 || g == 255 || b == 255, r == 0 || g == 0 || b == 0,
                         visible};
                colorDifferences(r, g, b, s.cb, s.cr);
                visit(x, y, s);
            }
        }
    }
}

// The vectorscope cell, 0 to ScopeSide - 1, of a color difference from -128 to 128: each cell takes an
// equal share, and 0 falls in the middle one.
int scopeCell(double difference) {
    constexpr int side = ScopeReading::ScopeSide;
    return std::clamp(int(std::floor((difference + 128.0) * side / 256.0)), 0, side - 1);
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
        const int column = scopeCell(s.cb);
        const int row = ScopeReading::ScopeSide - 1 - scopeCell(s.cr);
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
