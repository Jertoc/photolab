#include "defringe.h"
#include "detail.h"
#include "develop.h"
#include "pixels.h"

#include <algorithm>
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
    const QImage light = v[Adjustments::Glow]
        ? blurredLuminance<P>(luminanceMap<P>(image, true), std::max(5.0, 42 * scale)) : QImage();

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
        for (int x = 0; x < image.width(); ++x) {
            const auto pixel = pixels[x];
            // In 8-bit units; exact integers at 8 bits.
            const double gray = P::gray(pixel) / P::unit;
            const double midtones = 1 - std::abs(gray - 127.5) / 127.5;
            const double detail = (fineRow ? texture * (gray - fineRow[x] / P::unit) : 0)
                + (broadRow ? clarity * (gray - broadRow[x] / P::unit) * midtones : 0);
            const double haze = dehaze * (255 - gray) * 0.23;
            const double halo = lightRow ? glow * (lightRow[x] / P::unit) / 127.0 : 0;
            const double edge = vignette ? vignette * vignetteWeight(x, y, image.width(), image.height()) : 0;
            const double noise = grain ? grain * grainNoise(uint32_t(x * grainScale), uint32_t(y * grainScale))
                * (0.35 + 0.65 * midtones) : 0;

            auto channel = [&](int stored) {
                const double input = stored / P::unit;
                double value = input + detail - haze + dehaze * (input - gray) * 0.22;
                value += (255 - value) * halo;
                value += edge < 0 ? value * edge : (255 - value) * edge;
                return std::clamp(qRound((value + noise) * P::unit), 0, P::max);
            };
            pixels[x] = P::make(channel(P::red(pixel)), channel(P::green(pixel)), channel(P::blue(pixel)),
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
    if (image.isNull() || std::all_of(v.begin() + firstEffectControl(), v.begin() + firstDetailControl(),
                                      [](int value) { return value == 0; }))
        return image;
    return isHighBitDepth(image) ? effectPixels<Pixels16>(std::move(image), edits)
                                 : effectPixels<Pixels8>(std::move(image), edits);
}
