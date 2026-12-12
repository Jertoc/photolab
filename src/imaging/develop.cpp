#include "develop.h"

#include "curves.h"
#include "pixels.h"

#include <QColor>
#include <QColorSpace>
#include <QColorTransform>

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
double linearFromSrgb(double x) {
    return x <= 0.04045 ? x / 12.92 : std::pow((x + 0.055) / 1.055, 2.4);
}

constexpr double temperatureStops = 1.0 / 100;
constexpr double tintStops = 0.7 / 100;

// The white balance gains in image's working space (issue #12): the sRGB gains neutralize a cast
// whose color is their inverse, so the gains here neutralize that same cast as this space holds it.
// Diagonal gains don't carry between primaries, so carrying the gains themselves would leave a
// picked neutral tinted in Display P3 or Adobe RGB. Every working space shares sRGB's white and curve.
std::array<double, 3> workingGains(const QImage &image, int temperature, int tint) {
    const auto gains = whiteBalanceGains(temperature, tint);
    const QColorSpace space = image.colorSpace();
    if ((!temperature && !tint) || !space.isValid() || space == QColorSpace(QColorSpace::SRgb))
        return gains;
    // The cast in sRGB, scaled into range, encoded, carried to the working space, and decoded.
    std::array<double, 3> cast{1 / gains[0], 1 / gains[1], 1 / gains[2]};
    const double largest = std::max({cast[0], cast[1], cast[2]});
    const auto encode = [](double lit) { return lit <= 0.0031308 ? lit * 12.92 : 1.055 * std::pow(lit, 1 / 2.4) - 0.055; };
    const QColor mapped = QColorSpace(QColorSpace::SRgb).transformationToColorSpace(space).map(
        QColor::fromRgbF(float(encode(cast[0] / largest)), float(encode(cast[1] / largest)),
                         float(encode(cast[2] / largest))));
    std::array<double, 3> result{1 / std::max(1e-6, linearFromSrgb(mapped.redF())),
                                 1 / std::max(1e-6, linearFromSrgb(mapped.greenF())),
                                 1 / std::max(1e-6, linearFromSrgb(mapped.blueF()))};
    const double luminance = 0.2126 * result[0] + 0.7152 * result[1] + 0.0722 * result[2];
    for (double &gain : result)
        gain /= luminance;
    return result;
}

// A curve sampled finely enough that linear interpolation between samples is within a
// hundred-thousandth of the curve, so 8- and 16-bit tables agree.
struct SampledCurve {
    std::vector<double> table;
    explicit SampledCurve(const std::vector<QPoint> &points) : table(curveTable(points, 4097)) {}
    double operator()(double x) const {
        const double at = std::clamp(x, 0.0, 1.0) * double(table.size() - 1);
        const std::size_t i = std::min(std::size_t(at), table.size() - 2);
        return table[i] + (table[i + 1] - table[i]) * (at - double(i));
    }
};

template <typename P>
void developPixels(QImage &image, const Adjustments &edits) {
    const auto &v = edits.values;
    const double exposure = std::exp2(v[Adjustments::Exposure] / 100.0);
    const double contrast = 1 + v[Adjustments::Contrast] / 125.0;
    const double saturation = 1 + v[Adjustments::Saturation] / 100.0;
    const double warmth = v[Adjustments::Warmth] / 450.0;
    const auto gains = workingGains(image, v[Adjustments::Temperature], v[Adjustments::Tint]);
    // The black and white points (issue #13), in display values after contrast: black and white move
    // by up to 15%, and the shift fades out toward the other end (as (1 - v)^2 or v^2, with v clamped
    // to 0..1), so Blacks barely touches the highlights and Whites the shadows. Outside 0..1, where
    // exposure and contrast push values, the shift is constant, so the mapping stays monotonic.
    const bool endpoints = v[Adjustments::Whites] || v[Adjustments::Blacks];
    const double blacks = v[Adjustments::Blacks] / 100.0 * 0.15;
    const double whites = v[Adjustments::Whites] / 100.0 * 0.15;
    // One table per channel, since white balance scales each differently; with every new control at
    // 0 each holds exactly what the single table did.
    std::array<std::vector<float>, 3> tone;
    // Point curves (issue #13) after the endpoints, in display values clamped to 0..1: each channel's
    // own curve of the RGB curve. With every curve the identity the tables are as before.
    const bool rgbCurve = !curveIsIdentity(edits.curves[Adjustments::RgbCurve]);
    const SampledCurve master(rgbCurve ? edits.curves[Adjustments::RgbCurve] : std::vector<QPoint>{});
    for (int c = 0; c < 3; ++c) {
        const auto &own = edits.curves[Adjustments::RedCurve + c];
        const bool channelCurve = !curveIsIdentity(own);
        const SampledCurve curve(channelCurve ? own : std::vector<QPoint>{});
        tone[c].resize(P::max + 1);
        for (int i = 0; i <= P::max; ++i) {
            const double x = i / double(P::max);
            const double lit = linearFromSrgb(x) * gains[c] * exposure;
            const double srgb = lit <= 0.0031308 ? lit * 12.92 : 1.055 * std::pow(lit, 1 / 2.4) - 0.055;
            const double toned = (srgb - 0.5) * contrast + 0.5;
            const double v = std::clamp(toned, 0.0, 1.0);
            const double ended = endpoints ? toned + blacks * (1 - v) * (1 - v) + whites * v * v : toned;
            if (!rgbCurve && !channelCurve) {
                tone[c][i] = ended;
                continue;
            }
            double curved = std::clamp(ended, 0.0, 1.0);
            if (rgbCurve)
                curved = master(curved);
            if (channelCurve)
                curved = curve(curved);
            tone[c][i] = curved;
        }
    }
    auto channel = [](double value) { return qRound(std::clamp(value, 0.0, 1.0) * P::max); };
    for (int y = 0; y < image.height(); ++y) {
        auto *line = reinterpret_cast<typename P::Pixel *>(image.scanLine(y));
        for (int x = 0; x < image.width(); ++x) {
            const auto pixel = line[x];
            const double r = tone[0][P::red(pixel)], g = tone[1][P::green(pixel)], b = tone[2][P::blue(pixel)];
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

std::array<double, 3> whiteBalanceGains(int temperature, int tint) {
    if (!temperature && !tint)
        return {1, 1, 1};
    std::array<double, 3> gains{std::exp2(temperature * temperatureStops), std::exp2(-tint * tintStops),
                                std::exp2(-temperature * temperatureStops)};
    const double luminance = 0.2126 * gains[0] + 0.7152 * gains[1] + 0.0722 * gains[2];
    for (double &gain : gains)
        gain /= luminance;
    return gains;
}

std::optional<WhiteBalance> neutralWhiteBalance(double red, double green, double blue) {
    const double r = linearFromSrgb(red), g = linearFromSrgb(green), b = linearFromSrgb(blue);
    // Below 0.2% of white in linear light (about 2.4% as encoded) a channel is mostly noise and rounding.
    constexpr double darkest = 0.002;
    if (!(r > darkest && g > darkest && b > darkest))
        return std::nullopt;
    // Red times 2^(T s) equals blue times 2^(-T s), and green times 2^(-tint u) equals that red.
    const int limit = 100;
    const int temperature = std::clamp(int(std::lround(std::log2(b / r) / (2 * temperatureStops))), -limit, limit);
    // Green is matched to the red the clamped temperature actually gives.
    const double tint = (std::log2(g / r) - temperature * temperatureStops) / tintStops;
    return WhiteBalance{temperature, std::clamp(int(std::lround(tint)), -limit, limit)};
}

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
