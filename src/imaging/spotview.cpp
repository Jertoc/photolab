#include "spotview.h"

#include "bands.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace spotview {

int radius(QSize size) {
    return std::max(2, int(std::lround(std::max(size.width(), size.height()) / 128.0)));
}

QImage visualize(const QImage &image, int threshold) {
    if (image.isNull())
        return {};
    const QImage source = image.convertToFormat(QImage::Format_ARGB32);
    const int width = source.width(), height = source.height(), r = radius(source.size());
    // Luminance (Rec. 601 weights) in 1/16 levels, then each row's sum over the box's width.
    std::vector<std::uint16_t> luma(std::size_t(width) * height);
    std::vector<std::uint32_t> across(std::size_t(width) * height);
    inBands(height, [&](int first, int last) {
        for (int y = first; y < last; ++y) {
            const auto *line = reinterpret_cast<const QRgb *>(source.constScanLine(y));
            std::uint16_t *row = luma.data() + std::size_t(y) * width;
            for (int x = 0; x < width; ++x)
                row[x] = std::uint16_t((qRed(line[x]) * 77 + qGreen(line[x]) * 150 + qBlue(line[x]) * 29) >> 4);
            std::uint32_t *sums = across.data() + std::size_t(y) * width;
            std::uint32_t sum = 0;
            for (int i = -r; i <= r; ++i)
                sum += row[std::clamp(i, 0, width - 1)];
            for (int x = 0; x < width; ++x) {
                sums[x] = sum;
                sum += row[std::min(x + r + 1, width - 1)];
                sum -= row[std::max(x - r, 0)];
            }
        }
    });
    const double count = double(2 * r + 1) * (2 * r + 1);
    const double levels = std::clamp(threshold, 0, MaxThreshold) * MaxThresholdLevels / MaxThreshold;
    QImage out(width, height, QImage::Format_ARGB32);
    inBands(height, [&](int first, int last) {
        // The box's column sums, slid down the band one row at a time.
        std::vector<std::uint64_t> box(std::size_t(width), 0);
        for (int i = first - r; i <= first + r; ++i) {
            const std::uint32_t *sums = across.data() + std::size_t(std::clamp(i, 0, height - 1)) * width;
            for (int x = 0; x < width; ++x)
                box[x] += sums[x];
        }
        for (int y = first; y < last; ++y) {
            const auto *line = reinterpret_cast<const QRgb *>(source.constScanLine(y));
            const std::uint16_t *row = luma.data() + std::size_t(y) * width;
            auto *to = reinterpret_cast<QRgb *>(out.scanLine(y));
            for (int x = 0; x < width; ++x) {
                // Luminance is in 1/16 levels of 256 * 256: a level is 256 / 16 = 16 units.
                const double away = std::abs(row[x] - box[x] / count) / 16.0;
                const int gray = away <= levels ? 128 : std::min(255, int(128 + Gain * (away - levels)));
                to[x] = qRgba(gray, gray, gray, qAlpha(line[x]));
            }
            const std::uint32_t *add = across.data() + std::size_t(std::min(y + r + 1, height - 1)) * width;
            const std::uint32_t *drop = across.data() + std::size_t(std::max(y - r, 0)) * width;
            for (int x = 0; x < width; ++x)
                box[x] += add[x], box[x] -= drop[x];
        }
    });
    return out;
}

}  // namespace spotview
