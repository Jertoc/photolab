// Lens corrections (issue #18): the manual ones of slice 1 and the profile of slice 3; see lens.h and
// docs/architecture.md.
#include "lens.h"

#include "bands.h"
#include "lensprofile.h"
#include "pixels.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <vector>

namespace lens {
namespace {
// At +-100: the distortion's cubic coefficient over the half diagonal (a corner moves 15% of the way
// to the center), a fringe channel's scale (0.4%, about 14 px at a 24 MP corner), and the falloff
// correction's gain at a corner, in stops.
constexpr double maxDistortion = 0.15;
constexpr double maxFringe = 0.004;
constexpr double maxVignettingStops = 2.0;
// Lens vignetting's midpoint 100 starts the correction this far out; 0 starts it at the center.
constexpr double maxVignettingStart = 0.75;

double linearFromEncoded(double x) {
    return x <= 0.04045 ? x / 12.92 : std::pow((x + 0.055) / 1.055, 2.4);
}

double encodedFromLinear(double x) {
    return x <= 0.0031308 ? x * 12.92 : 1.055 * std::pow(x, 1 / 2.4) - 0.055;
}

// The sRGB curve as tables, for the falloff correction: each stored level's linear light, and the
// encoded value of linear light from 0 to 1, interpolated between entries (within 1e-5 of the curve).
template <typename P>
struct Curves {
    std::vector<float> linear;
    std::vector<float> encoded;
    static constexpr int steps = 16384;
    Curves() : linear(P::max + 1), encoded(steps + 2) {
        for (int i = 0; i <= P::max; ++i)
            linear[i] = float(linearFromEncoded(i / double(P::max)));
        for (int i = 0; i <= steps; ++i)
            encoded[i] = float(encodedFromLinear(i / double(steps)));
        encoded[steps + 1] = encoded[steps];
    }
    // Linear light to a stored level, clipped to white.
    int store(double lit) const {
        const double at = std::clamp(lit, 0.0, 1.0) * steps;
        const int i = int(at);
        const double value = encoded[i] + (encoded[i + 1] - encoded[i]) * (at - i);
        return int(std::lround(value * P::max));
    }
};

// The largest scale, at most 1, at which every channel of every point on the frame's edge is taken
// from inside the photo once the profile's distortion and fringes follow the manual corrections. The
// edges are sampled at the same fractions of every size, and Lensfun measures in fractions of the
// image too, so a preview and an export find the same scale. Lensfun's own automatic scale is an
// estimate that its documentation says can leave corners empty, so it isn't used.
double filledScale(const Mapping &manual, const lensprofile::Correction &profile, QSize size) {
    const double width = size.width(), height = size.height();
    const double cx = width / 2, cy = height / 2, half = 0.5 * std::hypot(width, height);
    // A sixteenth of a pixel of slack at the edge, which the clamped bilinear sample can't show.
    const double slack = 1.0 / 16;
    const auto fits = [&](double scale) {
        constexpr int steps = 64;
        for (int i = 0; i <= steps; ++i) {
            const double t = double(i) / steps;
            for (const auto &[px, py] : {std::pair{t * width, 0.0}, {t * width, height}, {0.0, t * height}, {width, t * height}}) {
                const double dx = px - cx, dy = py - cy, r = std::hypot(dx, dy) / half;
                for (int c = 0; c < 3; ++c) {
                    const double factor = scale * manual.fringe[c] * (1 - manual.distortion * r * r);
                    // Pixel indices: a pixel's center is half a pixel in from its edge.
                    const auto from = profile.sources(cx + dx * factor - 0.5, cy + dy * factor - 0.5);
                    const double sx = from[2 * c] + 0.5, sy = from[2 * c + 1] + 0.5;
                    if (!(sx >= -slack && sx <= width + slack && sy >= -slack && sy <= height + slack))
                        return false;
                }
            }
        }
        return true;
    };
    if (fits(1))
        return 1;
    double low = 1;
    do
        low *= 0.9;
    while (low > 0.2 && !fits(low));
    double high = low / 0.9;
    for (int i = 0; i < 40; ++i) {
        const double middle = (low + high) / 2;
        (fits(middle) ? low : high) = middle;
    }
    return low;
}

template <typename P>
void correct(QImage &image, const Geometry &geometry) {
    const int width = image.width(), height = image.height();
    const bool moves = geometry.movesPixels();
    const bool vignetting = geometry.correctsVignetting();
    const std::optional<Curves<P>> curves = vignetting ? std::optional<Curves<P>>(std::in_place) : std::nullopt;
    // The source is read while bands write the output, so it is a separate copy when pixels move.
    const QImage source = moves ? image.copy() : QImage();
    // Detached before any band writes: scanLine() on a shared image detaches it, and bands doing that
    // at once lose writes.
    uchar *bits = image.bits();
    const qsizetype bytesPerLine = image.bytesPerLine();
    const auto sourceRow = [&](int y) {
        return reinterpret_cast<const typename P::Pixel *>(source.constScanLine(y));
    };
    const auto channelOf = [](typename P::Pixel p, int c) {
        return c == 0 ? P::red(p) : c == 1 ? P::green(p) : P::blue(p);
    };
    inBands(height, [&](int first, int last) {
        for (int y = first; y < last; ++y) {
            auto *line = reinterpret_cast<typename P::Pixel *>(bits + y * bytesPerLine);
            for (int x = 0; x < width; ++x) {
                const auto from = geometry.sources(x, y);
                const double gain = vignetting ? geometry.gain(x, y, from) : 1;
                if (!moves) {
                    const auto pixel = line[x];
                    line[x] = P::make(curves->store(curves->linear[P::red(pixel)] * gain),
                                      curves->store(curves->linear[P::green(pixel)] * gain),
                                      curves->store(curves->linear[P::blue(pixel)] * gain), P::alpha(pixel));
                    continue;
                }
                // Each channel from its own place, bilinear: in linear light when the falloff is
                // corrected too, else in the photo's encoded values, as the geometry's smoothing is.
                std::array<int, 3> out{};
                int alpha = P::max;
                for (int c = 0; c < 3; ++c) {
                    const double sx = std::clamp(from[2 * c], 0.0, width - 1.0);
                    const double sy = std::clamp(from[2 * c + 1], 0.0, height - 1.0);
                    const int x0 = int(sx), y0 = int(sy);
                    const int x1 = std::min(x0 + 1, width - 1), y1 = std::min(y0 + 1, height - 1);
                    const double fx = sx - x0, fy = sy - y0;
                    const auto *row0 = sourceRow(y0), *row1 = sourceRow(y1);
                    const auto value = [&](typename P::Pixel p) {
                        return vignetting ? double(curves->linear[channelOf(p, c)]) : double(channelOf(p, c));
                    };
                    const double top = value(row0[x0]) * (1 - fx) + value(row0[x1]) * fx;
                    const double bottom = value(row1[x0]) * (1 - fx) + value(row1[x1]) * fx;
                    const double sampled = top * (1 - fy) + bottom * fy;
                    out[c] = vignetting ? curves->store(sampled * gain)
                                        : std::clamp(int(std::lround(sampled)), 0, P::max);
                    if (c == 1) {
                        const double a0 = P::alpha(row0[x0]) * (1 - fx) + P::alpha(row0[x1]) * fx;
                        const double a1 = P::alpha(row1[x0]) * (1 - fx) + P::alpha(row1[x1]) * fx;
                        alpha = int(std::lround(a0 * (1 - fy) + a1 * fy));
                    }
                }
                line[x] = P::make(out[0], out[1], out[2], alpha);
            }
        }
    });
}
}  // namespace

Mapping mappingOf(const Adjustments &edits) {
    Mapping map;
    map.distortion = edits.values[Adjustments::LensDistortion] / 100.0 * maxDistortion;
    map.fringe[0] = 1 + edits.values[Adjustments::FringeRedCyan] / 100.0 * maxFringe;
    map.fringe[2] = 1 + edits.values[Adjustments::FringeBlueYellow] / 100.0 * maxFringe;
    // A point on the frame's edge is taken from its own direction at scale * fringe * (1 - a r^2)
    // times its distance, so it stays inside the photo while that factor is at most 1. Along the
    // edges r runs from half the shorter side (near 0 for a long panorama) to 1 at the corners, and
    // the factor is monotonic in r, so r = 0 and r = 1 bound it for every shape: the scale doesn't
    // depend on the photo's shape or size, and a corrected photo looks the same at every size.
    double largest = 1;
    for (const double fringe : map.fringe)
        for (const double r : {0.0, 1.0})
            largest = std::max(largest, fringe * (1 - map.distortion * r * r));
    map.scale = 1 / largest;
    return map;
}

double vignettingGain(const Adjustments &edits, double r) {
    const int amount = edits.values[Adjustments::LensVignetting];
    if (!amount)
        return 1;
    const double start = edits.values[Adjustments::LensVignettingMidpoint] / 100.0 * maxVignettingStart;
    const double t = std::clamp((r - start) / (1 - start), 0.0, 1.0);
    return std::exp2(amount / 100.0 * maxVignettingStops * t * t);
}

bool movesPixels(const Adjustments &edits) {
    return edits.values[Adjustments::LensDistortion] || edits.values[Adjustments::FringeRedCyan] ||
           edits.values[Adjustments::FringeBlueYellow];
}

bool hasCorrections(const Adjustments &edits) {
    return movesPixels(edits) || edits.values[Adjustments::LensVignetting];
}

Geometry::Geometry(const Adjustments &edits, QSize size)
    : m_edits(edits), m_size(size), m_map(mappingOf(edits)),
      // Built for this size, which Lensfun measures in; null without a profile it can find.
      m_profile(lensprofile::Correction::make(edits.lensProfile, size)) {
    m_cx = size.width() / 2.0;
    m_cy = size.height() / 2.0;
    m_half = std::max(1e-9, 0.5 * std::hypot(double(size.width()), double(size.height())));
    m_profileMoves = m_profile && m_profile->movesPixels();
    if (m_profileMoves)
        m_map.scale = filledScale(m_map, *m_profile, size);
    m_moves = lens::movesPixels(edits) || m_profileMoves;
    m_profileFalloff = m_profile && m_profile->correctsVignetting();
    m_vignetting = edits.values[Adjustments::LensVignetting] != 0 || m_profileFalloff;
    m_sameFringes = m_map.fringe[0] == m_map.fringe[1] && m_map.fringe[2] == m_map.fringe[1];
}

Geometry::~Geometry() = default;

std::array<double, 6> Geometry::sources(int x, int y) const {
    if (!m_moves)
        return {double(x), double(y), double(x), double(y), double(x), double(y)};
    const double dx = x + 0.5 - m_cx, dy = y + 0.5 - m_cy;
    const double r = std::hypot(dx, dy) / m_half;
    std::array<double, 6> from{};
    std::array<float, 6> profiled{};
    for (int c = 0; c < 3; ++c) {
        // The manual mapping's place, as a pixel index, then the profile's from there.
        const double factor = m_map.scale * m_map.fringe[c] * (1 - m_map.distortion * r * r);
        const double mx = m_cx + dx * factor - 0.5, my = m_cy + dy * factor - 0.5;
        if (!m_profileMoves) {
            from[2 * c] = mx;
            from[2 * c + 1] = my;
            continue;
        }
        // Without manual fringes the three channels start from one place.
        if (c == 0 || !m_sameFringes)
            profiled = m_profile->sources(mx, my);
        from[2 * c] = profiled[2 * c];
        from[2 * c + 1] = profiled[2 * c + 1];
    }
    return from;
}

double Geometry::gain(int x, int y, const std::array<double, 6> &from) const {
    if (!m_vignetting)
        return 1;
    // The light fell off where the lens drew the point: at green's place, which the fringes move by
    // well under a percent. The manual falloff is measured where the manual mapping takes green
    // from, the profile's where the photo has it.
    const double r = std::hypot(x + 0.5 - m_cx, y + 0.5 - m_cy) / m_half;
    double gain = vignettingGain(m_edits, m_map.sourceRadius(r, 1));
    if (m_profileFalloff)
        gain *= m_profile->gain(from[2], from[3]);
    return gain;
}

void apply(QImage &image, const Adjustments &edits) {
    if (image.isNull())
        return;
    const Geometry geometry(edits, image.size());
    if (!geometry.movesPixels() && !geometry.correctsVignetting())
        return;
    const auto format = image.format();
    if (format != QImage::Format_ARGB32 && format != QImage::Format_RGB32 && format != QImage::Format_RGBA64 &&
        format != QImage::Format_RGBX64)
        image = image.convertToFormat(image.depth() >= 64 ? QImage::Format_RGBA64 : QImage::Format_ARGB32);
    if (image.depth() >= 64)
        correct<Pixels16>(image, geometry);
    else
        correct<Pixels8>(image, geometry);
}

}  // namespace lens
