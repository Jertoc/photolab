#include "develop.h"

#include <algorithm>
#include <cmath>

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

QImage developBasePhoto(const QImage &source, const Adjustments &edits) {
    if (source.isNull())
        return {};
    QImage image = source.convertToFormat(QImage::Format_ARGB32);
    if (image.isNull())
        return {};
    const auto &v = edits.values;
    const double exposure = std::exp2(v[Adjustments::Exposure] / 100.0);
    const double contrast = 1 + v[Adjustments::Contrast] / 125.0;
    const double saturation = 1 + v[Adjustments::Saturation] / 100.0;
    const double warmth = v[Adjustments::Warmth] / 450.0;
    float tone[256];
    for (int i = 0; i < 256; ++i) {
        const double x = i / 255.0;
        const double linear = x <= 0.04045 ? x / 12.92 : std::pow((x + 0.055) / 1.055, 2.4);
        const double lit = linear * exposure;
        const double srgb = lit <= 0.0031308 ? lit * 12.92 : 1.055 * std::pow(lit, 1 / 2.4) - 0.055;
        tone[i] = (srgb - 0.5) * contrast + 0.5;
    }
    auto channel = [](double value) { return qRound(std::clamp(value, 0.0, 1.0) * 255); };
    for (int y = 0; y < image.height(); ++y) {
        auto *line = reinterpret_cast<QRgb *>(image.scanLine(y));
        for (int x = 0; x < image.width(); ++x) {
            const QRgb pixel = line[x];
            const double r = tone[qRed(pixel)], g = tone[qGreen(pixel)], b = tone[qBlue(pixel)];
            const double luma = 0.2126 * r + 0.7152 * g + 0.0722 * b;
            const double t = std::clamp(luma, 0.0, 1.0);
            const double lift = t * (1 - t) * 0.012 *
                (v[Adjustments::Shadows] * (1 - t) + v[Adjustments::Highlights] * t);
            line[x] = qRgba(channel(luma + (r - luma) * saturation + lift + warmth * t),
                            channel(luma + (g - luma) * saturation + lift),
                            channel(luma + (b - luma) * saturation + lift - warmth * t), qAlpha(pixel));
        }
    }
    if (edits.rotation)
        image = image.transformed(QTransform().rotate(edits.rotation * 90));
    return image;
}

int Adjustments::minimum(Control control) {
    if (control == Exposure)
        return -300;
    return control == Grain || control == Glow ? 0 : -100;
}

int Adjustments::maximum(Control control) {
    return control == Exposure ? 300 : 100;
}

QImage developPhoto(const QImage &source, const Adjustments &edits) {
    const auto image = developBasePhoto(source, edits);
    return applyEffects(cropPhoto(image, edits.crop, rotatedSize(source.size(), edits.rotation)), edits);
}
