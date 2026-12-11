#include "develop.h"

#include "pixels.h"

#include <algorithm>
#include <cmath>
#include <vector>

QSize rotatedSize(QSize size, int rotation) {
    if (rotation % 2)
        size.transpose();
    return size;
}

QImage cropPhoto(const QImage &image, const QRect &crop, QSize fullSize) {
    if (crop.isEmpty() || image.isNull())
        return image;
    // Round each boundary separately so the preview covers the same area as the export.
    const double scaleX = double(image.width()) / fullSize.width();
    const double scaleY = double(image.height()) / fullSize.height();
    const int x = std::clamp(qRound(crop.x() * scaleX), 0, image.width() - 1);
    const int y = std::clamp(qRound(crop.y() * scaleY), 0, image.height() - 1);
    const int right = qRound((crop.x() + crop.width()) * scaleX);
    const int bottom = qRound((crop.y() + crop.height()) * scaleY);
    return image.copy(x, y, std::max(1, right - x), std::max(1, bottom - y));
}

namespace {
template <typename P>
void developPixels(QImage &image, const Adjustments &edits) {
    const auto &v = edits.values;
    const double exposure = std::exp2(v[Adjustments::Exposure] / 100.0);
    const double contrast = 1 + v[Adjustments::Contrast] / 125.0;
    const double saturation = 1 + v[Adjustments::Saturation] / 100.0;
    const double warmth = v[Adjustments::Warmth] / 450.0;
    std::vector<float> tone(P::max + 1);
    for (int i = 0; i <= P::max; ++i) {
        const double x = i / double(P::max);
        const double linear = x <= 0.04045 ? x / 12.92 : std::pow((x + 0.055) / 1.055, 2.4);
        const double lit = linear * exposure;
        const double srgb = lit <= 0.0031308 ? lit * 12.92 : 1.055 * std::pow(lit, 1 / 2.4) - 0.055;
        tone[i] = (srgb - 0.5) * contrast + 0.5;
    }
    auto channel = [](double value) { return qRound(std::clamp(value, 0.0, 1.0) * P::max); };
    for (int y = 0; y < image.height(); ++y) {
        auto *line = reinterpret_cast<typename P::Pixel *>(image.scanLine(y));
        for (int x = 0; x < image.width(); ++x) {
            const auto pixel = line[x];
            const double r = tone[P::red(pixel)], g = tone[P::green(pixel)], b = tone[P::blue(pixel)];
            const double luma = 0.2126 * r + 0.7152 * g + 0.0722 * b;
            const double t = std::clamp(luma, 0.0, 1.0);
            const double lift = t * (1 - t) * 0.012 *
                (v[Adjustments::Shadows] * (1 - t) + v[Adjustments::Highlights] * t);
            line[x] = P::make(channel(luma + (r - luma) * saturation + lift + warmth * t),
                              channel(luma + (g - luma) * saturation + lift),
                              channel(luma + (b - luma) * saturation + lift - warmth * t), P::alpha(pixel));
        }
    }
}
} // namespace

QImage developBasePhoto(const QImage &source, const Adjustments &edits, bool highBitDepth) {
    if (source.isNull())
        return {};
    // At 16 bits a photo without a transparent pixel, whatever its format, is developed in an opaque
    // format: Qt's smooth 64-bit scaling can leave alpha a level or two below opaque, and the export
    // would gain an alpha channel.
    QImage image = source.convertToFormat(!highBitDepth                ? Pixels8::format
                                          : hasTransparentPixel(source) ? Pixels16::format
                                                                        : Pixels16::opaqueFormat);
    if (image.isNull())
        return {};
    if (highBitDepth)
        developPixels<Pixels16>(image, edits);
    else
        developPixels<Pixels8>(image, edits);
    if (edits.rotation)
        image = image.transformed(QTransform().rotate(edits.rotation * 90));
    return image;
}

QImage developPhoto(const QImage &source, const Adjustments &edits, bool highBitDepth) {
    const auto image = developBasePhoto(source, edits, highBitDepth);
    return applyEffects(cropPhoto(image, edits.crop, rotatedSize(source.size(), edits.rotation)), edits);
}
