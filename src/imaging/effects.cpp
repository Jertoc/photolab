#include "defringe.h"
#include "detail.h"
#include "develop.h"
#include "pixels.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace {
template <typename P>
QImage blurredLuminance(const QImage &luminance, double radius) {
    if (luminance.isNull())
        return {};
    const QSize reduced(std::max(1, qRound(luminance.width() / radius)),
                        std::max(1, qRound(luminance.height() / radius)));
    return luminance.scaled(reduced, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
        .scaled(luminance.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
        .convertToFormat(P::grayFormat);
}

template <typename P>
QImage luminanceMap(const QImage &image, bool brightPass) {
    QImage map(image.size(), P::grayFormat);
    if (map.isNull())
        return {};
    for (int y = 0; y < image.height(); ++y) {
        const auto *input = reinterpret_cast<const typename P::Pixel *>(image.constScanLine(y));
        auto *output = reinterpret_cast<typename P::Gray *>(map.scanLine(y));
        for (int x = 0; x < image.width(); ++x) {
            const int gray = P::gray(input[x]);
            if constexpr (P::max == 255)
                output[x] = brightPass ? (std::max(0, gray - 128) * P::alpha(input[x])) / 255 : gray;
            else
                output[x] = brightPass ? typename P::Gray(qRound(std::max(0.0, gray - 128 * P::unit) *
                                                                P::alpha(input[x]) / P::max))
                                       : typename P::Gray(gray);
        }
    }
    return map;
}

// Glow's styles (issue #21) below, each from the effects' own scale, so a preview and an export of the
// same frame agree. Glow, style 0, is blurredLuminance of luminanceMap's bright pass, as always.

QSize reducedSize(QSize size, double radius) {
    return {std::max(1, qRound(size.width() / radius)), std::max(1, qRound(size.height() / radius))};
}

// The light above threshold (in 8-bit units), stretched so white is 127 as in luminanceMap's bright
// pass, and faded by alpha.
template <typename P>
QImage brightPass(const QImage &image, int threshold) {
    QImage map(image.size(), P::grayFormat);
    if (map.isNull())
        return {};
    const double stretch = 127.0 / (255 - threshold);
    for (int y = 0; y < image.height(); ++y) {
        const auto *input = reinterpret_cast<const typename P::Pixel *>(image.constScanLine(y));
        auto *output = reinterpret_cast<typename P::Gray *>(map.scanLine(y));
        for (int x = 0; x < image.width(); ++x)
            output[x] = typename P::Gray(qRound(std::max(0.0, P::gray(input[x]) - threshold * P::unit) * stretch *
                                                P::alpha(input[x]) / P::max));
    }
    return map;
}

// Bloom: the bright pass blurred at radius, 2.5 times it, and 6 times it, summed at the smallest
// blur's size and enlarged once, so the halo is broad and soft without three full-size passes.
template <typename P>
QImage bloomLight(const QImage &bright, double radius) {
    if (bright.isNull())
        return {};
    QImage near = bright.scaled(reducedSize(bright.size(), radius), Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                      .convertToFormat(P::grayFormat);
    const auto wider = [&](double factor) {
        return near.scaled(reducedSize(bright.size(), radius * factor), Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
            .scaled(near.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
            .convertToFormat(P::grayFormat);
    };
    const QImage mid = wider(2.5), far = wider(6);
    using Gray = typename P::Gray;
    for (int y = 0; y < near.height(); ++y) {
        auto *row = reinterpret_cast<Gray *>(near.scanLine(y));
        const auto *midRow = reinterpret_cast<const Gray *>(mid.constScanLine(y));
        const auto *farRow = reinterpret_cast<const Gray *>(far.constScanLine(y));
        for (int x = 0; x < near.width(); ++x)
            row[x] = Gray(qRound(0.4 * row[x] + 0.35 * midRow[x] + 0.25 * farRow[x]));
    }
    return near.scaled(bright.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(P::grayFormat);
}

// Diffusion: the whole photo blurred at radius, opaque.
template <typename P>
QImage blurredColor(const QImage &image, double radius) {
    const QImage opaque = image.convertToFormat(P::opaqueFormat);
    if (opaque.isNull())
        return {};
    return opaque.scaled(reducedSize(opaque.size(), radius), Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
        .scaled(opaque.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
        .convertToFormat(P::opaqueFormat);
}

double grainNoise(uint32_t x, uint32_t y, uint32_t seed = 0x632be59bu) {
    // Anchor the pattern to the cropped frame so refreshes and repeated exports agree.
    uint32_t bits = (x * 0x9e3779b1u) ^ (y * 0x85ebca77u) ^ seed;
    bits ^= bits >> 16;
    bits *= 0x7feb352du;
    bits ^= bits >> 15;
    return (bits & 0xffffu) / 65535.0 - 0.5;
}

// Grain (issue #21 slice 2): a cell of the pattern per 1/1,250 of the frame's long edge, times
// 2^(size / 50) (¼ to 4 times), so a preview and an export of the frame sample the same cells. At
// roughness 0 each pixel takes its cell's value, as Grain always has. Rougher mixes in a layer of cells
// a quarter the size, three quarters of the variance at 100, keeping the strength; smoother blends
// toward the cells' values interpolated between their centers (about as strong on average), so the
// grain clumps softly.
class GrainPattern {
public:
    GrainPattern(QSize frame, int size, int roughness)
        : m_cell(1250.0 / std::max(frame.width(), frame.height()) / std::exp2(size / 50.0)),
          m_roughness(roughness / 100.0),
          m_fine(std::sin(m_roughness * M_PI / 3)), m_base(std::cos(m_roughness * M_PI / 3)) {
        if (m_roughness >= 0)
            return;
        // Smoother: each column's and row's cell between centers and eased position, computed once.
        const auto between = [&](int count, std::vector<uint32_t> &cells, std::vector<double> &eased) {
            cells.resize(count);
            eased.resize(count);
            for (int i = 0; i < count; ++i) {
                const double centered = i * m_cell - 0.5, first = std::floor(centered), t = centered - first;
                cells[i] = uint32_t(int64_t(first));
                eased[i] = t * t * (3 - 2 * t);
            }
        };
        between(frame.width(), m_columnCells, m_columnEased);
        between(frame.height(), m_rowCells, m_rowEased);
    }

    // Called along each row in turn: the four cells around a pixel are kept for its neighbors.
    double at(int x, int y) {
        const double u = x * m_cell, v = y * m_cell;
        const double cell = grainNoise(uint32_t(u), uint32_t(v));
        if (m_roughness == 0)
            return cell;
        if (m_roughness > 0)
            return m_base * cell + m_fine * grainNoise(uint32_t(4 * u), uint32_t(4 * v), 0x1b873593u);
        // Between the four nearest cells' centers, eased so the cells don't show as a grid.
        const uint32_t i = m_columnCells[x], j = m_rowCells[y];
        if (!m_cached || i != m_i || j != m_j) {
            m_corners = {grainNoise(i, j), grainNoise(i + 1, j), grainNoise(i, j + 1), grainNoise(i + 1, j + 1)};
            m_i = i;
            m_j = j;
            m_cached = true;
        }
        const double tx = m_columnEased[x], ty = m_rowEased[y];
        const double upper = m_corners[0] + (m_corners[1] - m_corners[0]) * tx;
        const double lower = m_corners[2] + (m_corners[3] - m_corners[2]) * tx;
        // Interpolating keeps on average 0.552 of the variance (0.743 per axis with this easing).
        const double smooth = (upper + (lower - upper) * ty) * 1.346;
        return cell + (smooth - cell) * -m_roughness;
    }

private:
    double m_cell;  // Cells per pixel.
    double m_roughness, m_fine, m_base;
    std::vector<uint32_t> m_columnCells, m_rowCells;
    std::vector<double> m_columnEased, m_rowEased;
    bool m_cached = false;
    uint32_t m_i = 0, m_j = 0;
    std::array<double, 4> m_corners{};
};

// Vignette's weight, 0 to 1: a smoothstep across the frame's ellipse, so it follows the cropped frame
// (issue #21 slice 2). In squared half-widths from the center (1 at an edge's middle, 2 at a corner),
// it rises from 0.20 to 1.75. Midpoint moves the middle of that rise out (positive) or in, by up to
// half a unit; feather widens it up to twice or narrows it to a quarter; roundness goes from the frame's
// ellipse toward a circle (positive) or a rounded rectangle along the frame (negative), keeping the
// corners where they were. At 0 each is exactly the curve Vignette always had.
class VignetteShape {
public:
    VignetteShape(QSize frame, int midpoint, int roundness, int feather) {
        const double width = frame.width(), height = frame.height();
        const double round = std::max(0, roundness) / 100.0;
        // A circle through the corners: each axis scaled to the half diagonal.
        const double diagonal = std::sqrt((width * width + height * height) / 2);
        const double acrossScale = 1 + round * (width / diagonal - 1), downScale = 1 + round * (height / diagonal - 1);
        const auto terms = [&](int count, double scale) {
            std::vector<double> squares(count);
            for (int i = 0; i < count; ++i) {
                double d = (2.0 * i + 1) / count - 1;
                if (round)
                    d *= scale;
                squares[i] = d * d;
            }
            return squares;
        };
        m_across = terms(frame.width(), acrossScale);
        m_down = terms(frame.height(), downScale);
        m_square = std::max(0, -roundness) / 100.0;
        m_width = 1.55 * std::exp2(feather / (feather < 0 ? 50.0 : 100.0));
        m_start = 0.20 + 0.5 * midpoint / 100.0 - (m_width - 1.55) / 2;
    }

    double at(int x, int y) const {
        double r2 = m_across[x] + m_down[y];
        // Toward twice the larger axis: the same at the corners, the same along every edge.
        if (m_square)
            r2 += m_square * (2 * std::max(m_across[x], m_down[y]) - r2);
        const double edge = std::clamp((r2 - m_start) / m_width, 0.0, 1.0);
        return edge * edge * (3 - 2 * edge);
    }

private:
    std::vector<double> m_across, m_down;
    double m_square = 0, m_width = 1.55, m_start = 0.20;
};

// The effects in 8-bit units: at 16 bits every value is divided by 257 going in and multiplied coming
// out, so both depths look the same and the 8-bit arithmetic is what it always was.
template <typename P>
QImage effectPixels(QImage image, const Adjustments &edits) {
    const auto &v = edits.values;
    // 8-bit is always ARGB32, as before; 16-bit keeps an opaque photo opaque (see developBasePhoto).
    image.convertTo(P::max == 255 || image.hasAlphaChannel() ? P::format : P::opaqueFormat);
    if (image.isNull())
        return {};
    const double scale = std::max(image.width(), image.height()) / 1000.0;
    const QImage luma = v[Adjustments::Texture] || v[Adjustments::Clarity] ? luminanceMap<P>(image, false) : QImage();
    const QImage fine = v[Adjustments::Texture] ? blurredLuminance<P>(luma, std::max(2.0, 4 * scale)) : QImage();
    const QImage broad = v[Adjustments::Clarity] ? blurredLuminance<P>(luma, std::max(4.0, 28 * scale)) : QImage();
    // Glow's style (issue #21), its radius times 2^(spread / 50), exactly 1 at 0, and its tint. The
    // light is in 8-bit units from 0 to 127; Diffusion blurs the whole photo instead. Each radius's
    // floor holds after the spread, so a small photo's halo never shrinks below it; at spread 0 the
    // factor is exactly 1, so Glow's radius is what it always was.
    const int style = v[Adjustments::Glow] ? v[Adjustments::GlowStyle] : Adjustments::GlowStyleGlow;
    const double spread = std::exp2(v[Adjustments::GlowSpread] / 50.0);
    QImage light, diffused;
    if (v[Adjustments::Glow]) {
        switch (style) {
        case Adjustments::GlowStyleBloom:
            // A lower threshold than Glow's, so more of the bright areas bloom.
            light = bloomLight<P>(brightPass<P>(image, 80), std::max(5.0, 42 * scale * spread));
            break;
        case Adjustments::GlowStyleHalation:
            // Only strong highlights, in a narrow fringe.
            light = blurredLuminance<P>(brightPass<P>(image, 190), std::max(2.0, 14 * scale * spread));
            break;
        case Adjustments::GlowStyleDiffusion:
            diffused = blurredColor<P>(image, std::max(3.0, 20 * scale * spread));
            break;
        default:
            light = blurredLuminance<P>(luminanceMap<P>(image, true), std::max(5.0, 42 * scale * spread));
        }
    }
    // Warmth turns the glow's light warmer (red up, blue down) or cooler, keeping about its luma;
    // Halation's light is red-orange, like film's.
    const double warmth = v[Adjustments::GlowWarmth] / 100.0;
    std::array<double, 3> tint{1 + 0.25 * warmth, 1.0, 1 - 0.55 * warmth};
    if (style == Adjustments::GlowStyleHalation)
        tint = {1.6 * tint[0], 0.6 * tint[1], 0.18 * tint[2]};
    else if (style == Adjustments::GlowStyleBloom)
        tint = {1.2 * tint[0], 1.2 * tint[1], 1.2 * tint[2]};
    const bool tinted = tint != std::array<double, 3>{1, 1, 1};

    const double texture = v[Adjustments::Texture] * 0.009;
    const double clarity = v[Adjustments::Clarity] * 0.012;
    const double dehaze = v[Adjustments::Dehaze] / 100.0;
    const double vignette = v[Adjustments::Vignette] * 0.008;
    const double grain = v[Adjustments::Grain] * 0.52;
    const double glow = v[Adjustments::Glow] * 0.009;
    GrainPattern grainPattern(image.size(), v[Adjustments::GrainSize], v[Adjustments::GrainRoughness]);
    const VignetteShape vignetteShape(vignette ? image.size() : QSize(0, 0), v[Adjustments::VignetteMidpoint],
                                      v[Adjustments::VignetteRoundness], v[Adjustments::VignetteFeather]);
    using Gray = typename P::Gray;
    for (int y = 0; y < image.height(); ++y) {
        auto *pixels = reinterpret_cast<typename P::Pixel *>(image.scanLine(y));
        const auto *fineRow = fine.isNull() ? nullptr : reinterpret_cast<const Gray *>(fine.constScanLine(y));
        const auto *broadRow = broad.isNull() ? nullptr : reinterpret_cast<const Gray *>(broad.constScanLine(y));
        const auto *lightRow = light.isNull() ? nullptr : reinterpret_cast<const Gray *>(light.constScanLine(y));
        const auto *diffusedRow =
            diffused.isNull() ? nullptr : reinterpret_cast<const typename P::Pixel *>(diffused.constScanLine(y));
        for (int x = 0; x < image.width(); ++x) {
            const auto pixel = pixels[x];
            // In 8-bit units; exact integers at 8 bits.
            const double gray = P::gray(pixel) / P::unit;
            const double midtones = 1 - std::abs(gray - 127.5) / 127.5;
            const double detail = (fineRow ? texture * (gray - fineRow[x] / P::unit) : 0)
                + (broadRow ? clarity * (gray - broadRow[x] / P::unit) * midtones : 0);
            const double haze = dehaze * (255 - gray) * 0.23;
            double halo = lightRow ? glow * (lightRow[x] / P::unit) / 127.0 : 0;
            // Halation shows mostly on the dark side of an edge: a bright pixel takes little of it.
            if (style == Adjustments::GlowStyleHalation)
                halo *= 1 - gray / 255;
            std::array<double, 3> halos{halo, halo, halo};
            if (tinted)
                for (int c = 0; c < 3; ++c)
                    halos[c] = std::clamp(halo * tint[c], 0.0, 1.0);
            const double edge = vignette ? vignette * vignetteShape.at(x, y) : 0;
            const double noise = grain ? grain * grainPattern.at(x, y) * (0.35 + 0.65 * midtones) : 0;

            auto channel = [&](int stored, int c) {
                const double input = stored / P::unit;
                double value = input + detail - haze + dehaze * (input - gray) * 0.22;
                if (diffusedRow) {
                    // Pro-Mist: toward the blur, softening edges, plus the blur's light and a faint
                    // veil screened in, which lift the shadows more than the highlights.
                    const auto blurred = diffusedRow[x];
                    const double b = (c == 0 ? P::red(blurred) : c == 1 ? P::green(blurred) : P::blue(blurred)) / P::unit;
                    value += glow * 0.85 * ((b - value) * 0.45 + (255 - value) * (b / 255 * 0.3 + 0.06) * tint[c]);
                } else {
                    value += (255 - value) * halos[c];
                }
                value += edge < 0 ? value * edge : (255 - value) * edge;
                return std::clamp(qRound((value + noise) * P::unit), 0, P::max);
            };
            pixels[x] = P::make(channel(P::red(pixel), 0), channel(P::green(pixel), 1), channel(P::blue(pixel), 2),
                                P::alpha(pixel));
        }
    }
    return image;
}
}

QImage applyEffects(QImage image, const Adjustments &edits, double scale) {
    const auto &v = edits.values;
    // Defringe first (issue #18), before noise reduction smooths fringes into their surroundings; then
    // detail, so grain isn't smoothed or sharpened.
    image = defringe::apply(std::move(image), edits, scale);
    image = applyDetail(std::move(image), edits, scale);
    // Issue #21's refinements, Glow's style, spread, and warmth and Grain's and Vignette's, do nothing
    // without their control, so they aren't counted.
    if (image.isNull() || std::all_of(v.begin() + firstEffectControl(), v.begin() + Adjustments::GlowStyle,
                                      [](int value) { return value == 0; }))
        return image;
    return isHighBitDepth(image) ? effectPixels<Pixels16>(std::move(image), edits)
                                 : effectPixels<Pixels8>(std::move(image), edits);
}
