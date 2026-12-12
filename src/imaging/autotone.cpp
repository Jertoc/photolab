#include "autotone.h"

#include "develop.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <vector>

namespace {
constexpr double targetMedian = 0.46;
constexpr double targetBlack = 0.03;
constexpr double targetWhite = 0.97;
constexpr double lowPercentile = 0.005;
constexpr double highPercentile = 0.995;

// The developed luminances of the counted pixels, sorted, in 0..1.
std::vector<double> luminances(const QImage &small, const Adjustments &edits) {
    const QImage developed = developBasePhoto(small, edits).convertToFormat(QImage::Format_ARGB32);
    std::vector<double> values;
    values.reserve(std::size_t(developed.width()) * std::size_t(developed.height()));
    for (int y = 0; y < developed.height(); ++y) {
        const auto *line = reinterpret_cast<const QRgb *>(developed.constScanLine(y));
        for (int x = 0; x < developed.width(); ++x)
            if (qAlpha(line[x]) >= 128)
                values.push_back((0.2126 * qRed(line[x]) + 0.7152 * qGreen(line[x]) + 0.0722 * qBlue(line[x])) / 255);
    }
    std::sort(values.begin(), values.end());
    return values;
}

double percentile(const std::vector<double> &sorted, double p) {
    return sorted[std::min(sorted.size() - 1, std::size_t(p * double(sorted.size() - 1) + 0.5))];
}

// The smallest value in low..high at which measure reaches target, measure rising with the value;
// low or high when it never crosses.
int bisect(int low, int high, double target, const std::function<double(int)> &measure) {
    if (measure(low) >= target)
        return low;
    if (measure(high) < target)
        return high;
    while (high - low > 1) {
        const int middle = low + (high - low) / 2;
        (measure(middle) >= target ? high : low) = middle;
    }
    return high;
}
} // namespace

std::optional<Adjustments> autoTone(const QImage &shown, const Adjustments &edits) {
    if (shown.isNull())
        return std::nullopt;
    const int longEdge = std::max(shown.width(), shown.height());
    const QImage small = longEdge > 256 ? shown.scaled(QSize(256, 256), Qt::KeepAspectRatio, Qt::SmoothTransformation)
                                        : shown;
    // The analysis develops the shown photo as is: no rotation or crop again, no curves, and each
    // tone control from 0.
    Adjustments trial = edits;
    trial.rotation = 0;
    trial.crop = {};
    trial.curves = {};
    for (const auto control : autoToneControls)
        trial.values[control] = 0;
    if (luminances(small, trial).empty())
        return std::nullopt;

    // Exposure in hundredths of a stop, then to the slider's 0.05 EV steps.
    auto &exposure = trial.values[Adjustments::Exposure];
    const auto setExposure = [&] {
        const int found = bisect(-300, 300, targetMedian, [&](int value) {
            exposure = value;
            return percentile(luminances(small, trial), 0.5);
        });
        exposure = int(std::lround(found / 5.0)) * 5;
    };
    // Exposure and the endpoints pull on each other (Whites and the lift move the midtones, exposure
    // moves the ends), so they take turns until both hold; three rounds settle every photo tried.
    for (int round = 0; round < 3; ++round) {
        setExposure();
        const auto spread = luminances(small, trial);
        if (percentile(spread, highPercentile) - percentile(spread, lowPercentile) < 0.04)
            break;
        // Stretching only: Blacks deepens a black point above 3% and Whites brightens a white point
        // below 97%, but neither lifts real blacks nor dims real whites.
        auto &blacks = trial.values[Adjustments::Blacks];
        blacks = bisect(-100, 0, targetBlack, [&](int value) {
            blacks = value;
            return percentile(luminances(small, trial), lowPercentile);
        });
        auto &whites = trial.values[Adjustments::Whites];
        whites = bisect(0, 100, targetWhite, [&](int value) {
            whites = value;
            return percentile(luminances(small, trial), highPercentile);
        });
        const auto toned = luminances(small, trial);
        const auto share = [&](auto inside) {
            return double(std::count_if(toned.begin(), toned.end(), inside)) / double(toned.size());
        };
        const double bright = share([](double v) { return v > 0.9; });
        const double dark = share([](double v) { return v < 0.12; });
        // Only beyond what an even spread of tones holds there (10% and 12%): a photo crowded into
        // its highlights or shadows gets them opened, an evenly toned one is left alone.
        trial.values[Adjustments::Highlights] = -int(std::lround(std::clamp((bright - 0.10) * 300, 0.0, 60.0)));
        trial.values[Adjustments::Shadows] = int(std::lround(std::clamp((dark - 0.12) * 250, 0.0, 50.0)));
    }

    Adjustments result = edits;
    for (const auto control : autoToneControls)
        result.values[control] = trial.values[control];
    return result;
}
