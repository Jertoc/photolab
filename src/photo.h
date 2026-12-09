#pragma once

#include <QImage>
#include <QString>
#include <array>

struct Adjustments {
    enum Control { Exposure, Contrast, Highlights, Shadows, Saturation, Warmth, Count };
    std::array<int, Count> values{};
    int rotation = 0;

    bool operator==(const Adjustments &other) const {
        return values == other.values && rotation == other.rotation;
    }
};

QImage readPhoto(const QString &path);
QImage developPhoto(const QImage &source, const Adjustments &edits);
bool writePhoto(const QImage &image, const QString &path);
bool sameFile(const QString &first, const QString &second);
