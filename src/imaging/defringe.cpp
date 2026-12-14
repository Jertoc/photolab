// Defringe (issue #18, slice 2); see defringe.h and docs/architecture.md.
#include "defringe.h"

#include "bands.h"
#include "pixels.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace defringe {
namespace {
constexpr double pi = 3.14159265358979323846;
// A hue fades out of a range over this many degrees from its center.
constexpr double hueReach = 45;
// The edge test: the luma range within the reach, as a fraction of white, from no pull to full.
constexpr double edgeLow = 0.08, edgeHigh = 0.24;
// Colors under this HSV saturation are near enough gray to leave alone.
constexpr double saturationLow = 0.04, saturationHigh = 0.15;
// The reach in full-resolution pixels.
constexpr double reachPixels = 2;

double smoothstep(double low, double high, double x) {
    const double t = std::clamp((x - low) / (high - low), 0.0, 1.0);
    return t * t * (3 - 2 * t);
}

double hueDistance(double a, double b) {
    const double d = std::fmod(std::abs(a - b), 360.0);
    return std::min(d, 360 - d);
}

struct Range {
    double amount = 0;  // 0 to 1.
    double center = 0;
    double weight(double hue) const {
        if (amount <= 0)
            return 0;
        const double d = hueDistance(hue, center);
        return d >= hueReach ? 0 : amount * 0.5 * (1 + std::cos(pi * d / hueReach));
    }
};

// The largest minus the smallest of values within radius along rows, then columns: the luma range
// over a square around each pixel. Separable, as max and min are.
std::vector<float> localRange(const std::vector<float> &luma, int width, int height, int radius) {
    std::vector<float> high(luma.size()), low(luma.size());
    inBands(height, [&](int first, int last) {
        for (int y = first; y < last; ++y) {
            const float *row = luma.data() + qsizetype(y) * width;
            for (int x = 0; x < width; ++x) {
                float h = row[x], l = row[x];
                for (int i = std::max(0, x - radius); i <= std::min(width - 1, x + radius); ++i) {
                    h = std::max(h, row[i]);
                    l = std::min(l, row[i]);
                }
                high[qsizetype(y) * width + x] = h;
                low[qsizetype(y) * width + x] = l;
            }
        }
    });
    std::vector<float> range(luma.size());
    inBands(height, [&](int first, int last) {
        for (int y = first; y < last; ++y)
            for (int x = 0; x < width; ++x) {
                float h = high[qsizetype(y) * width + x], l = low[qsizetype(y) * width + x];
                for (int j = std::max(0, y - radius); j <= std::min(height - 1, y + radius); ++j) {
                    h = std::max(h, high[qsizetype(j) * width + x]);
                    l = std::min(l, low[qsizetype(j) * width + x]);
                }
                range[qsizetype(y) * width + x] = h - l;
            }
    });
    return range;
}

template <typename P>
QImage defringePixels(QImage image, const Adjustments &edits, double scale) {
    const auto &v = edits.values;
    const Range purple{v[Adjustments::DefringePurple] / 100.0,
                       purpleCenter + v[Adjustments::DefringePurpleHue] / 100.0 * maxHueShift};
    const Range green{v[Adjustments::DefringeGreen] / 100.0,
                      greenCenter + v[Adjustments::DefringeGreenHue] / 100.0 * maxHueShift};
    const int width = image.width(), height = image.height();
    const int radius = std::max(1, int(std::lround(reachPixels * scale)));
    // Detached before any band writes: scanLine() on a shared image detaches it.
    uchar *bits = image.bits();
    const qsizetype bytesPerLine = image.bytesPerLine();
    const auto row = [&](int y) { return reinterpret_cast<typename P::Pixel *>(bits + y * bytesPerLine); };
    std::vector<float> luma(qsizetype(width) * height);
    inBands(height, [&](int first, int last) {
        for (int y = first; y < last; ++y) {
            const auto *line = row(y);
            for (int x = 0; x < width; ++x)
                luma[qsizetype(y) * width + x] =
                    float((0.2126 * P::red(line[x]) + 0.7152 * P::green(line[x]) + 0.0722 * P::blue(line[x])) / P::max);
        }
    });
    const std::vector<float> range = localRange(luma, width, height, radius);
    // Each pixel reads only itself and the planes, so bands write independently.
    inBands(height, [&](int first, int last) {
        for (int y = first; y < last; ++y) {
            auto *line = row(y);
            for (int x = 0; x < width; ++x) {
                const double edge = smoothstep(edgeLow, edgeHigh, range[qsizetype(y) * width + x]);
                if (edge <= 0)
                    continue;
                const auto pixel = line[x];
                const double r = P::red(pixel) / double(P::max), g = P::green(pixel) / double(P::max),
                             b = P::blue(pixel) / double(P::max);
                const double high = std::max({r, g, b}), low = std::min({r, g, b}), chroma = high - low;
                if (high <= 0 || chroma <= 0)
                    continue;
                const double saturation = smoothstep(saturationLow, saturationHigh, chroma / high);
                if (saturation <= 0)
                    continue;
                double hue = high == r ? (g - b) / chroma : high == g ? 2 + (b - r) / chroma : 4 + (r - g) / chroma;
                hue = std::fmod(hue * 60 + 360, 360.0);
                const double pull =
                    std::min(1.0, std::max(purple.weight(hue), green.weight(hue)) * edge * saturation);
                if (pull <= 0)
                    continue;
                const double y709 = 0.2126 * r + 0.7152 * g + 0.0722 * b;
                const auto channel = [&](double c) {
                    return std::clamp(int(std::lround((y709 + (c - y709) * (1 - pull)) * P::max)), 0, P::max);
                };
                line[x] = P::make(channel(r), channel(g), channel(b), P::alpha(pixel));
            }
        }
    });
    return image;
}
}  // namespace

bool hasDefringe(const Adjustments &edits) {
    return edits.values[Adjustments::DefringePurple] || edits.values[Adjustments::DefringeGreen];
}

QImage apply(QImage image, const Adjustments &edits, double scale) {
    if (image.isNull() || !hasDefringe(edits) || !(scale > 0))
        return image;
    const auto format = image.format();
    if (format != QImage::Format_ARGB32 && format != QImage::Format_RGB32 && format != QImage::Format_RGBA64 &&
        format != QImage::Format_RGBX64)
        image = image.convertToFormat(image.depth() >= 64 ? QImage::Format_RGBA64 : QImage::Format_ARGB32);
    return image.depth() >= 64 ? defringePixels<Pixels16>(std::move(image), edits, scale)
                               : defringePixels<Pixels8>(std::move(image), edits, scale);
}

}  // namespace defringe
