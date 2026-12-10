#include "develop.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace {
QImage blurredLuminance(const QImage &luminance, double radius) {
    if (luminance.isNull())
        return {};
    const QSize reduced(std::max(1, qRound(luminance.width() / radius)),
                        std::max(1, qRound(luminance.height() / radius)));
    return luminance.scaled(reduced, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
        .scaled(luminance.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
        .convertToFormat(QImage::Format_Grayscale8);
}

QImage luminanceMap(const QImage &image, bool brightPass) {
    QImage map(image.size(), QImage::Format_Grayscale8);
    if (map.isNull())
        return {};
    for (int y = 0; y < image.height(); ++y) {
        const auto *input = reinterpret_cast<const QRgb *>(image.constScanLine(y));
        auto *output = map.scanLine(y);
        for (int x = 0; x < image.width(); ++x) {
            const int gray = qGray(input[x]);
            output[x] = brightPass ? (std::max(0, gray - 128) * qAlpha(input[x])) / 255 : gray;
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
}

QImage applyEffects(QImage image, const Adjustments &edits) {
    const auto &v = edits.values;
    if (image.isNull() || std::all_of(v.begin() + firstEffectControl(), v.end(), [](int value) { return value == 0; }))
        return image;

    image.convertTo(QImage::Format_ARGB32);
    if (image.isNull())
        return {};
    const double scale = std::max(image.width(), image.height()) / 1000.0;
    const QImage luma = v[Adjustments::Texture] || v[Adjustments::Clarity] ? luminanceMap(image, false) : QImage();
    const QImage fine = v[Adjustments::Texture] ? blurredLuminance(luma, std::max(2.0, 4 * scale)) : QImage();
    const QImage broad = v[Adjustments::Clarity] ? blurredLuminance(luma, std::max(4.0, 28 * scale)) : QImage();
    const QImage light = v[Adjustments::Glow]
        ? blurredLuminance(luminanceMap(image, true), std::max(5.0, 42 * scale)) : QImage();

    const double texture = v[Adjustments::Texture] * 0.009;
    const double clarity = v[Adjustments::Clarity] * 0.012;
    const double dehaze = v[Adjustments::Dehaze] / 100.0;
    const double vignette = v[Adjustments::Vignette] * 0.008;
    const double grain = v[Adjustments::Grain] * 0.52;
    const double glow = v[Adjustments::Glow] * 0.009;
    const double grainScale = 1250.0 / std::max(image.width(), image.height());
    for (int y = 0; y < image.height(); ++y) {
        auto *pixels = reinterpret_cast<QRgb *>(image.scanLine(y));
        const auto *fineRow = fine.isNull() ? nullptr : fine.constScanLine(y);
        const auto *broadRow = broad.isNull() ? nullptr : broad.constScanLine(y);
        const auto *lightRow = light.isNull() ? nullptr : light.constScanLine(y);
        for (int x = 0; x < image.width(); ++x) {
            const QRgb pixel = pixels[x];
            const int gray = qGray(pixel);
            const double midtones = 1 - std::abs(gray - 127.5) / 127.5;
            const double detail = (fineRow ? texture * (gray - fineRow[x]) : 0)
                + (broadRow ? clarity * (gray - broadRow[x]) * midtones : 0);
            const double haze = dehaze * (255 - gray) * 0.23;
            const double halo = lightRow ? glow * lightRow[x] / 127.0 : 0;
            const double edge = vignette ? vignette * vignetteWeight(x, y, image.width(), image.height()) : 0;
            const double noise = grain ? grain * grainNoise(uint32_t(x * grainScale), uint32_t(y * grainScale))
                * (0.35 + 0.65 * midtones) : 0;

            auto channel = [&](int input) {
                double value = input + detail - haze + dehaze * (input - gray) * 0.22;
                value += (255 - value) * halo;
                value += edge < 0 ? value * edge : (255 - value) * edge;
                return std::clamp(qRound(value + noise), 0, 255);
            };
            pixels[x] = qRgba(channel(qRed(pixel)), channel(qGreen(pixel)), channel(qBlue(pixel)), qAlpha(pixel));
        }
    }
    return image;
}
