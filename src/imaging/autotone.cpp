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

struct Tones {
    std::vector<double> sorted;  // The counted pixels' luminances, 0..1.
    double clipped = 0;          // The share of counted pixels with a channel at white.
    // The share of counted pixels that had a channel at white and a clear color in the reference, and
    // whose color has visibly changed: the channel at white can't rise with the others, so the hue
    // shifts and the color fades (a sunset sky with its red at white turns flat yellow without a
    // single pixel more clipped). Near-white pixels turning white don't count.
    double shifted = 0;
    double at(double p) const { return sorted[std::min(sorted.size() - 1, std::size_t(p * double(sorted.size() - 1) + 0.5))]; }
};

QImage develop(const QImage &small, const Adjustments &edits) {
    return developBasePhoto(small, edits).convertToFormat(QImage::Format_ARGB32);
}

// A pixel's saturation (max - min) / max, and its hue as where the middle channel sits between them.
struct Color {
    double saturation = 0, hue = 0;
    explicit Color(const int c[3]) {
        const int high = std::max({c[0], c[1], c[2]}), low = std::min({c[0], c[1], c[2]});
        const int middle = c[0] + c[1] + c[2] - high - low;
        saturation = high > 0 ? double(high - low) / high : 0;
        hue = high > low ? double(middle - low) / (high - low) : 0;
    }
};

// A pixel at white in a channel shifts when it had a clear color (saturation from 15%) and its hue
// moves by over a tenth of the way between its channels or it loses over a quarter of its saturation.
bool shiftedColor(const int was[3], const int now[3]) {
    if (std::max({was[0], was[1], was[2]}) < 255)
        return false;
    const Color before(was), after(now);
    return before.saturation >= 0.15 &&
           (std::abs(after.hue - before.hue) > 0.1 || after.saturation < 0.75 * before.saturation);
}

Tones measure(const QImage &small, const Adjustments &edits, const QImage &reference = {}) {
    const QImage developed = develop(small, edits);
    Tones tones;
    tones.sorted.reserve(std::size_t(developed.width()) * std::size_t(developed.height()));
    int clipped = 0, shifted = 0;
    for (int y = 0; y < developed.height(); ++y) {
        const auto *line = reinterpret_cast<const QRgb *>(developed.constScanLine(y));
        const auto *before = reference.isNull() ? nullptr : reinterpret_cast<const QRgb *>(reference.constScanLine(y));
        for (int x = 0; x < developed.width(); ++x) {
            const QRgb p = line[x];
            if (qAlpha(p) < 128)
                continue;
            tones.sorted.push_back((0.2126 * qRed(p) + 0.7152 * qGreen(p) + 0.0722 * qBlue(p)) / 255);
            clipped += std::max({qRed(p), qGreen(p), qBlue(p)}) >= 255;
            if (before) {
                const QRgb b = before[x];
                const int was[3] = {qRed(b), qGreen(b), qBlue(b)}, now[3] = {qRed(p), qGreen(p), qBlue(p)};
                shifted += shiftedColor(was, now);
            }
        }
    }
    std::sort(tones.sorted.begin(), tones.sorted.end());
    if (!tones.sorted.empty()) {
        tones.clipped = double(clipped) / double(tones.sorted.size());
        tones.shifted = double(shifted) / double(tones.sorted.size());
    }
    return tones;
}

// The smallest value in low..high whose measure reaches target, the measure rising with the value;
// low or high when it never crosses. Always ends, in about log2(high - low) steps, even where the
// measure isn't strictly rising (Saturation above 0 can make a channel dip as exposure rises).
int lowestReaching(int low, int high, double target, const std::function<double(int)> &rising) {
    if (rising(low) >= target)
        return low;
    if (rising(high) < target)
        return high;
    while (high - low > 1) {
        const int middle = low + (high - low) / 2;
        (rising(middle) >= target ? high : low) = middle;
    }
    return high;
}

// The largest value in low..high whose measure stays at most limit, the measure rising.
int highestWithin(int low, int high, double limit, const std::function<double(int)> &rising) {
    if (rising(high) <= limit)
        return high;
    if (rising(low) > limit)
        return low;
    while (high - low > 1) {
        const int middle = low + (high - low) / 2;
        (rising(middle) <= limit ? low : high) = middle;
    }
    return low;
}

bool isFixed(const std::vector<Adjustments::Control> &fixed, Adjustments::Control control) {
    return std::find(fixed.begin(), fixed.end(), control) != fixed.end();
}
} // namespace

std::optional<Adjustments> autoTone(const QImage &shown, const Adjustments &edits,
                                    const std::vector<Adjustments::Control> &fixed) {
    if (shown.isNull())
        return std::nullopt;
    const int longEdge = std::max(shown.width(), shown.height());
    // A sample of the photo's own pixels, not an average: smoothing would blur away thin highlights
    // and saturated edges, so the clipping and percentiles measured would understate the full size.
    const QImage small = longEdge > 256 ? shown.scaled(QSize(256, 256), Qt::KeepAspectRatio, Qt::FastTransformation)
                                        : shown;
    // The analysis develops the shown photo as is: no lens correction, rotation, or crop again, no curves, and each
    // tone control it sets from 0 (a fixed one as given).
    Adjustments trial = edits;
    trial.rotation = 0;
    trial.clearGeometry();
    trial.clearLens();
    // Masks (issue #22) are local: Auto tone judges the photo as a whole. Spots (issue #24) are
    // already in the shown photo (EditSession::shownOriginal), and their places are in the unturned
    // photo's frame, not this turned and cropped one.
    trial.masks.clear();
    trial.spots.clear();
    trial.unknownRetouch.clear();
    // Lens blur (issue #25) is local, as the masks are, and its map unturned.
    trial.lensBlur = {};
    trial.crop = {};
    trial.curves = {};
    for (const auto control : autoToneControls)
        if (!isFixed(fixed, control))
            trial.values[control] = 0;
    const QImage reference = develop(small, trial);
    const Tones original = measure(small, trial);
    if (original.sorted.empty())
        return std::nullopt;
    auto &v = trial.values;
    // Every step that can push a channel to white (a saturated color gets there long before its
    // luminance does) stays within this: at most 1% more of the photo's pixels at white than it
    // started with, and at most 1% of it shifted in hue around a channel already at white. The cost
    // rises with each of those steps.
    constexpr double budget = 0.01;
    const auto cost = [&](const Tones &tones) { return std::max(tones.clipped - original.clipped, tones.shifted); };
    const auto clippedWith = [&](Adjustments::Control control, int value) {
        v[control] = value;
        return cost(measure(small, trial, reference));
    };
    // The black (a mat, letterbox bars, a night sky) decides neither how bright the subject is nor
    // how crowded its shadows are. The tone controls keep the order of the pixels near enough, so
    // the black stay the lowest share of them whatever the settings.
    const double blackShare = double(std::count_if(original.sorted.begin(), original.sorted.end(),
                                                   [](double l) { return l <= 0.02; })) /
                              double(original.sorted.size());

    // 1. Exposure, in hundredths of a stop, then to the slider's 0.05 EV steps. The median of the
    // photo apart from its black moves halfway from where it is to 46%, so a high-key or low-key
    // photo keeps its key, and the photo's own range bounds it: darkening never pulls the 99.5th
    // percentile below where it was (95% at most), and brightening stays within the budget.
    // A photo that is nothing but black (over 98% of it) has no subject to expose: lifting it only
    // shows its noise.
    if (!isFixed(fixed, Adjustments::Exposure) && blackShare <= 0.98) {
        const auto with = [&](int exposure) {
            v[Adjustments::Exposure] = exposure;
            return measure(small, trial);
        };
        const double middle = blackShare + (1 - blackShare) / 2;
        const double median = original.at(middle);
        const double target = median + (targetMedian - median) / 2;
        // Exposure that barely moves the median (pure primaries, nothing but black) does nothing;
        // otherwise a target out of reach goes as far as the bounds below allow.
        int exposure = lowestReaching(-300, 300, target, [&](int e) { return with(e).at(middle); });
        if ((exposure == 300 && with(300).at(middle) - median < 0.02) ||
            (exposure == -300 && median - with(-300).at(middle) < 0.02))
            exposure = 0;
        // A photo more than 5% blown keeps its white point: darkening can't bring back a blown
        // area's detail, only turn it gray (a product on white, an overexposed sky).
        const double keepWhite = original.clipped > 0.05 ? original.at(highPercentile)
                                                         : std::min(original.at(highPercentile), 0.95);
        const int darkest = lowestReaching(-300, 0, keepWhite, [&](int e) { return with(e).at(highPercentile); });
        const int brightest = highestWithin(0, 300, budget, [&](int e) { return clippedWith(Adjustments::Exposure, e); });
        exposure = std::clamp(exposure, std::min(darkest, 0), std::max(brightest, 0));
        // Rounded toward 0, so the steps stay inside the bounds.
        v[Adjustments::Exposure] = exposure / 5 * 5;
    }

    const Tones exposed = measure(small, trial);
    if (exposed.at(highPercentile) - exposed.at(lowPercentile) >= 0.04) {
        // 2. Stretching only: Blacks deepens a black point above 3% to about 3%, and Whites brightens
        // a white point below 97% toward 97%, but neither lifts real blacks nor dims real whites.
        // Both stay within the budget: Whites clips saturated highlights, and Blacks can clip a
        // saturated color too when Saturation is up.
        if (!isFixed(fixed, Adjustments::Blacks)) {
            const int reach = lowestReaching(-100, 0, targetBlack, [&](int b) {
                v[Adjustments::Blacks] = b;
                return measure(small, trial).at(lowPercentile);
            });
            // The deepest Blacks within the budget: clipping rises as Blacks goes down.
            v[Adjustments::Blacks] =
                -highestWithin(0, -reach, budget, [&](int depth) { return clippedWith(Adjustments::Blacks, -depth); });
        }
        if (!isFixed(fixed, Adjustments::Whites)) {
            const int reach = lowestReaching(0, 100, targetWhite, [&](int w) {
                v[Adjustments::Whites] = w;
                return measure(small, trial).at(highPercentile);
            });
            v[Adjustments::Whites] =
                highestWithin(0, reach, budget, [&](int w) { return clippedWith(Adjustments::Whites, w); });
        }
        // 3. Highlights and Shadows, measured once in this single pass (so they can't feed back on
        // themselves), only for tones crowded beyond an even spread's 10% above 90% and 12% below 12%,
        // as shares of the photo apart from its black.
        const Tones toned = measure(small, trial);
        const auto subject = toned.sorted.begin() + std::ptrdiff_t(blackShare * double(toned.sorted.size()));
        const auto share = [&](auto inside) {
            return subject == toned.sorted.end()
                       ? 0.0
                       : double(std::count_if(subject, toned.sorted.end(), inside)) / double(toned.sorted.end() - subject);
        };
        // Blown pixels (at white) aren't counted as highlights: no setting brings back their detail.
        if (!isFixed(fixed, Adjustments::Highlights))
            v[Adjustments::Highlights] = -int(std::lround(
                std::clamp((share([](double l) { return l > 0.9 && l < 0.995; }) - 0.10) * 300, 0.0, 60.0)));
        // Shadows lifts by luminance, so a saturated dark color (a deep blue with one bright channel)
        // can reach white: it stays within the budget too.
        if (!isFixed(fixed, Adjustments::Shadows)) {
            const int wanted =
                int(std::lround(std::clamp((share([](double l) { return l < 0.12; }) - 0.12) * 250, 0.0, 50.0)));
            v[Adjustments::Shadows] =
                highestWithin(0, wanted, budget, [&](int s) { return clippedWith(Adjustments::Shadows, s); });
        }
    }

    Adjustments result = edits;
    for (const auto control : autoToneControls)
        result.values[control] = trial.values[control];
    return result;
}
