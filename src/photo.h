#pragma once

#include <QImage>
#include <QString>
#include <QRect>
#include <array>

struct Adjustments {
    enum Control {
        Exposure, Contrast, Highlights, Shadows, Saturation, Warmth,
        Texture, Clarity, Dehaze, Vignette, Grain, Glow, Count
    };
    static int minimum(Control control);
    static int maximum(Control control);
    std::array<int, Count> values{};
    int rotation = 0;
    QRect crop;  // Full-resolution pixels after rotation. An empty rectangle means the full photo.

    bool operator==(const Adjustments &other) const {
        return values == other.values && rotation == other.rotation && crop == other.crop;
    }
};

QImage readPhoto(const QString &path);
QSize rotatedSize(QSize size, int rotation);
QImage cropPhoto(const QImage &image, const QRect &crop, QSize fullSize);
QImage developBasePhoto(const QImage &source, const Adjustments &edits);
QImage applyEffects(QImage image, const Adjustments &edits);
QImage developPhoto(const QImage &source, const Adjustments &edits);
bool writePhoto(const QImage &image, const QString &path);
bool sameFile(const QString &first, const QString &second);
