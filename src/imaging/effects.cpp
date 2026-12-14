#include "defringe.h"
#include "detail.h"
#include "develop.h"
#include "pixels.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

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

double grainNoise(uint32_t x, uint32_t y) {
    // Anchor the pattern to the cropped frame so refreshes and repeated exports agree.
    uint32_t bits = (x * 0x9e3779b1u) ^ (y * 0x85ebca77u) ^ 0x632be59bu;
    bits ^= bits >> 16;
    bits *= 0x7feb352du;
    bits ^= bits >> 15;
    return (bits & 0xffffu) / 65535.0 - 0.5;
}

double vignetteWeight(int x, int y, int width, int height) {
    const double dx = (2.0 * x + 1) / width - 1;
    const double dy = (2.0 * y + 1) / height - 1;
    const double edge = std::clamp((dx * dx + dy * dy - 0.20) / 1.55, 0.0, 1.0);
    return edge * edge * (3 - 2 * edge);
}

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
    const double grainScale = 1250.0 / std::max(image.width(), image.height());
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
            const double edge = vignette ? vignette * vignetteWeight(x, y, image.width(), image.height()) : 0;
            const double noise = grain ? grain * grainNoise(uint32_t(x * grainScale), uint32_t(y * grainScale))
                * (0.35 + 0.65 * midtones) : 0;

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
    // Glow's style, spread, and warmth (issue #21) do nothing without Glow, so they aren't counted.
    if (image.isNull() || std::all_of(v.begin() + firstEffectControl(), v.begin() + Adjustments::GlowStyle,
                                      [](int value) { return value == 0; }))
        return image;
    return isHighBitDepth(image) ? effectPixels<Pixels16>(std::move(image), edits)
                                 : effectPixels<Pixels8>(std::move(image), edits);
}
