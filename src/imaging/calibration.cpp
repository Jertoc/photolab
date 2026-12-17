#include "calibration.h"

#include "bands.h"
#include "pixels.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace calibration {
namespace {
bool primariesSet(const Adjustments &edits) {
    for (int c = Adjustments::RedPrimaryHue; c <= Adjustments::BluePrimarySaturation; ++c)
        if (edits.values[c])
            return true;
    return false;
}

double linearFromEncoded(double x) {
    return x <= 0.04045 ? x / 12.92 : std::pow((x + 0.055) / 1.055, 2.4);
}

double encodedFromLinear(double x) {
    return x <= 0.0031308 ? x * 12.92 : 1.055 * std::pow(x, 1 / 2.4) - 0.055;
}

// sRGB's curve from linear 0..1, sampled finely enough that interpolating it is within a hundredth
// of a 16-bit level everywhere, so neither depth pays a pow per channel.
constexpr int encodeSteps = 1 << 16;
const std::vector<float> &encodeTable() {
    static const std::vector<float> table = [] {
        std::vector<float> values(encodeSteps + 1);
        for (int i = 0; i <= encodeSteps; ++i)
            values[std::size_t(i)] = float(encodedFromLinear(double(i) / encodeSteps));
        return values;
    }();
    return table;
}

double encode(const std::vector<float> &table, double linear) {
    const double x = std::clamp(linear, 0.0, 1.0) * encodeSteps;
    const int i = std::min(int(x), encodeSteps - 1);
    const double t = x - i;
    return table[std::size_t(i)] + (table[std::size_t(i) + 1] - table[std::size_t(i)]) * t;
}

// Inverts a 3 x 3 matrix's action on a vector: the solution of m x = b, by Cramer's rule.
std::array<double, 3> solve(const std::array<double, 9> &m, const std::array<double, 3> &b) {
    const auto det = [](double a, double b2, double c, double d, double e, double f, double g, double h, double i) {
        return a * (e * i - f * h) - b2 * (d * i - f * g) + c * (d * h - e * g);
    };
    const double d = det(m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8]);
    return {det(b[0], m[1], m[2], b[1], m[4], m[5], b[2], m[7], m[8]) / d,
            det(m[0], b[0], m[2], m[3], b[1], m[5], m[6], b[2], m[8]) / d,
            det(m[0], m[1], b[0], m[3], m[4], b[1], m[6], m[7], b[2]) / d};
}

struct Calibration {
    bool matrix = false;
    std::array<double, 9> m{1, 0, 0, 0, 1, 0, 0, 0, 1};
    double tint = 0;  // Shadows tint, -1 to 1.

    explicit Calibration(const Adjustments &edits)
        : matrix(primariesSet(edits)), m(primariesMatrix(edits)),
          tint(edits.values[Adjustments::ShadowTint] / 100.0) {}

    // The green gain against red and blue for a shadow weight, keeping the luminance.
    void shadowTint(double &r, double &g, double &b, double weight) const {
        const double green = std::exp2(-tint * weight * shadowTintStops);
        const double norm = 0.2126 + 0.7152 * green + 0.0722;
        r /= norm, b /= norm;
        g *= green / norm;
    }

    template <typename Encode>
    void calibrate(double &r, double &g, double &b, Encode encodeLuma) const {
        if (matrix) {
            const double r0 = r, g0 = g, b0 = b;
            r = m[0] * r0 + m[1] * g0 + m[2] * b0;
            g = m[3] * r0 + m[4] * g0 + m[5] * b0;
            b = m[6] * r0 + m[7] * g0 + m[8] * b0;
        }
        if (tint) {
            const double t = std::clamp(encodeLuma(0.2126 * r + 0.7152 * g + 0.0722 * b), 0.0, 1.0);
            shadowTint(r, g, b, (1 - t) * (1 - t));
        }
    }
};

template <typename P>
void calibratePixels(QImage &image, const Calibration &calibration) {
    std::vector<float> decode(P::max + 1);
    for (int i = 0; i <= P::max; ++i)
        decode[std::size_t(i)] = float(linearFromEncoded(double(i) / P::max));
    const auto &table = encodeTable();
    const auto encodeLuma = [&table](double linear) { return encode(table, linear); };
    // Detached once, before any band writes: scanLine() on a shared image detaches it.
    uchar *const bits = image.bits();
    const qsizetype stride = image.bytesPerLine();
    const int width = image.width();
    inBands(image.height(), [&](int first, int last) {
        for (int y = first; y < last; ++y) {
            auto *line = reinterpret_cast<typename P::Pixel *>(bits + y * stride);
            for (int x = 0; x < width; ++x) {
                const auto pixel = line[x];
                double r = decode[std::size_t(P::red(pixel))], g = decode[std::size_t(P::green(pixel))],
                       b = decode[std::size_t(P::blue(pixel))];
                calibration.calibrate(r, g, b, encodeLuma);
                const auto channel = [&](double linear) { return int(std::lround(encode(table, linear) * P::max)); };
                line[x] = P::make(channel(r), channel(g), channel(b), P::alpha(pixel));
            }
        }
    });
}
}  // namespace

bool active(const Adjustments &edits) {
    for (int c = firstCalibrationControl(); c < Adjustments::Count; ++c)
        if (edits.values[c])
            return true;
    return false;
}

std::array<double, 9> primariesMatrix(const Adjustments &edits) {
    if (!primariesSet(edits))
        return {1, 0, 0, 0, 1, 0, 0, 0, 1};
    // Each primary's image, a column: mixed toward its neighbour by Hue, then its distance from its
    // own mean scaled by Saturation.
    std::array<double, 9> columns{};
    for (int p = 0; p < Adjustments::Primaries; ++p) {
        std::array<double, 3> v{};
        v[std::size_t(p)] = 1;
        const double hue = edits.values[Adjustments::primaryControl(p, false)] / 100.0 * primaryHueMix;
        v[std::size_t(hue > 0 ? (p + 1) % 3 : (p + 2) % 3)] += std::abs(hue);
        const double scale = 1 + edits.values[Adjustments::primaryControl(p, true)] / 100.0 * primarySaturation;
        const double mean = (v[0] + v[1] + v[2]) / 3;
        for (int c = 0; c < 3; ++c)
            columns[std::size_t(c * 3 + p)] = mean + (v[std::size_t(c)] - mean) * scale;
    }
    // Each column scaled so the three add up to white: then every row sums to 1.
    const auto k = solve(columns, {1, 1, 1});
    std::array<double, 9> m{};
    for (int row = 0; row < 3; ++row)
        for (int column = 0; column < 3; ++column)
            m[std::size_t(row * 3 + column)] = columns[std::size_t(row * 3 + column)] * k[std::size_t(column)];
    return m;
}

std::array<double, 3> calibrateLinear(std::array<double, 3> rgb, const Adjustments &edits) {
    if (!active(edits))
        return rgb;
    const Calibration calibration(edits);
    const auto &table = encodeTable();
    calibration.calibrate(rgb[0], rgb[1], rgb[2], [&table](double linear) { return encode(table, linear); });
    return rgb;
}

void apply(QImage &image, const Adjustments &edits) {
    if (image.isNull() || !active(edits))
        return;
    const auto format = image.format();
    if (format != QImage::Format_ARGB32 && format != QImage::Format_RGB32 && format != QImage::Format_RGBA64 &&
        format != QImage::Format_RGBX64)
        image = image.convertToFormat(image.depth() >= 64 ? QImage::Format_RGBA64 : QImage::Format_ARGB32);
    const Calibration calibration(edits);
    if (image.depth() >= 64)
        calibratePixels<Pixels16>(image, calibration);
    else
        calibratePixels<Pixels8>(image, calibration);
}

}  // namespace calibration
