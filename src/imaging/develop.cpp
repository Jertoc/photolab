#include "develop.h"

#include "calibration.h"
#include "curves.h"
#include "lens.h"
#include "lensblur.h"
#include "masks.h"
#include "retouch.h"
#include "pixels.h"

#include "editfields.h"

#include <atomic>
#include <QColor>
#include <QPainter>

#include <optional>
#include <QTransform>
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

PhotoWarp warpOf(const Adjustments &edits) {
    return {edits.straighten, edits.perspectiveVertical, edits.perspectiveHorizontal};
}

bool dngKeepsGeometry(const Adjustments &edits) {
    return warpOf(edits).isIdentity() && !lens::movesPixels(edits) && edits.lensProfile.isEmpty();
}

namespace {
// How far the strongest perspective tilts, as a coefficient over the half diagonal: at full strength
// on both axes the denominator stays above 1 - 0.6 * sqrt(2), about 0.15, over the whole canvas.
constexpr double perspectiveStrength = 0.6;

double halfDiagonal(QSizeF canvas) {
    return 0.5 * std::hypot(canvas.width(), canvas.height());
}
}  // namespace

std::pair<double, double> perspectiveTilt(QSizeF canvas, int vertical, int horizontal) {
    const double scale = perspectiveStrength / Adjustments::MaxPerspective / std::max(1e-9, halfDiagonal(canvas));
    return {-horizontal * scale, vertical * scale};
}

std::pair<int, int> turnPerspective(int vertical, int horizontal, bool clockwise) {
    // Turning the plane a quarter turns its tilt with it: what widened the top widens the right.
    return clockwise ? std::pair{-horizontal, vertical} : std::pair{horizontal, -vertical};
}

QTransform geometryTransform(QSizeF canvas, const Adjustments &edits) {
    const double cx = canvas.width() / 2, cy = canvas.height() / 2;
    const auto [a, b] = perspectiveTilt(canvas, edits.perspectiveVertical, edits.perspectiveHorizontal);
    // Applied left to right: to the center, flipped, turned, tilted, and back.
    return QTransform::fromTranslate(-cx, -cy) *
           QTransform::fromScale(edits.flipHorizontal ? -1 : 1, edits.flipVertical ? -1 : 1) *
           QTransform().rotate(edits.straighten / 10.0) * QTransform(1, 0, a, 0, 1, b, 0, 0, 1) *
           QTransform::fromTranslate(cx, cy);
}

QPointF warpPoint(QPointF point, QSizeF canvas, PhotoWarp warp) {
    const double cx = canvas.width() / 2, cy = canvas.height() / 2;
    const double angle = warp.straighten / 10.0 * M_PI / 180, c = std::cos(angle), s = std::sin(angle);
    const double dx = point.x() - cx, dy = point.y() - cy;
    const double x = c * dx - s * dy, y = s * dx + c * dy;
    const auto [a, b] = perspectiveTilt(canvas, warp.vertical, warp.horizontal);
    const double w = 1 + a * x + b * y;
    return {cx + x / w, cy + y / w};
}

std::optional<QPointF> unwarpPoint(QPointF shown, QSizeF canvas, PhotoWarp warp) {
    const double cx = canvas.width() / 2, cy = canvas.height() / 2;
    const auto [a, b] = perspectiveTilt(canvas, warp.vertical, warp.horizontal);
    const double sx = shown.x() - cx, sy = shown.y() - cy;
    // The tilt's inverse is the opposite tilt.
    const double w = 1 - a * sx - b * sy;
    if (w <= 1e-9)
        return std::nullopt;
    const double x = sx / w, y = sy / w;
    const double angle = warp.straighten / 10.0 * M_PI / 180, c = std::cos(angle), s = std::sin(angle);
    return QPointF(cx + c * x + s * y, cy - s * x + c * y);
}

QImage applyGeometry(const QImage &turned, const Adjustments &edits) {
    if (turned.isNull() || !edits.hasGeometry())
        return turned;
    Qt::Orientations flips;
    if (edits.flipHorizontal)
        flips |= Qt::Horizontal;
    if (edits.flipVertical)
        flips |= Qt::Vertical;
    if (warpOf(edits).isIdentity())
        return turned.flipped(flips);
    QImage out(turned.size(), turned.format());
    out.setColorSpace(turned.colorSpace());
    out.setDevicePixelRatio(turned.devicePixelRatio());
    out.fill(out.hasAlphaChannel() ? QColor(Qt::transparent) : QColor(Qt::black));
    QPainter painter(&out);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    painter.setCompositionMode(QPainter::CompositionMode_Source);
    painter.setTransform(geometryTransform(QSizeF(turned.size()), edits));
    painter.drawImage(QPointF(0, 0), turned);
    painter.end();
    return out;
}

QImage orientPhoto(const QImage &image, const Adjustments &edits) {
    const QImage turned = edits.rotation ? image.transformed(QTransform().rotate(edits.rotation * 90)) : image;
    return applyGeometry(turned, edits);
}

namespace {
// The margin a crop keeps from the warped photo's edges, in the photo's own pixels: smoothing at a
// preview's scale blends a pixel or two across the edge. (Checked at full strength on every axis down
// to an eighth of the size.)
double warpMargin(QSize canvas, PhotoWarp) {
    return 1 + 0.002 * std::min(canvas.width(), canvas.height());
}

// Whether a corner of a crop, in the canvas, shows a point of the photo inside the margin.
bool cornerInside(QPointF corner, QSize canvas, PhotoWarp warp, double margin) {
    const auto source = unwarpPoint(corner, QSizeF(canvas), warp);
    return source && source->x() >= margin - 1e-9 && source->x() <= canvas.width() - margin + 1e-9 &&
           source->y() >= margin - 1e-9 && source->y() <= canvas.height() - margin + 1e-9;
}

bool rectInside(double left, double top, double right, double bottom, QSize canvas, PhotoWarp warp,
                double margin) {
    return cornerInside({left, top}, canvas, warp, margin) && cornerInside({right, top}, canvas, warp, margin) &&
           cornerInside({left, bottom}, canvas, warp, margin) && cornerInside({right, bottom}, canvas, warp, margin);
}
}  // namespace

bool cropInsidePhoto(const QRect &crop, QSize canvas, PhotoWarp warp) {
    if (crop.isEmpty() || canvas.isEmpty())
        return false;
    if (!QRect(QPoint(), canvas).contains(crop))
        return false;
    if (warp.isIdentity())
        return true;
    // The photo's outline is convex, so a crop is inside when its corners are.
    return rectInside(crop.x(), crop.y(), crop.x() + crop.width(), crop.y() + crop.height(), canvas, warp,
                      warpMargin(canvas, warp));
}

namespace {

// start shrunk inside the warped photo, or nothing when rounding to pixels leaves no crop inside it,
// as for a crop a pixel thick or a photo smaller than the margin.
std::optional<QRect> shrinkInside(const QRect &start, QSize canvas, PhotoWarp warp, QSize aspect) {
    const double margin = warpMargin(canvas, warp);
    double cx = start.x() + start.width() / 2.0, cy = start.y() + start.height() / 2.0;
    const double a = std::max(0.5, start.width() / 2.0), b = std::max(0.5, start.height() / 2.0);
    // The center stays where it is, unless it is outside the photo: then the canvas's, which every
    // warp keeps.
    if (!cornerInside({cx, cy}, canvas, warp, margin)) {
        cx = canvas.width() / 2.0;
        cy = canvas.height() / 2.0;
    }
    double scale = 1;
    if (!warp.vertical && !warp.horizontal) {
        // Turned only: each corner turned back is the center's offset plus the half sizes turned, so
        // the largest scale keeping every corner inside the photo's frame has a closed form.
        const double angle = warp.straighten / 10.0 * M_PI / 180, c = std::abs(std::cos(angle)),
                     s = std::abs(std::sin(angle));
        const double limitX = canvas.width() / 2.0 - margin, limitY = canvas.height() / 2.0 - margin;
        const double dx = cx - canvas.width() / 2.0, dy = cy - canvas.height() / 2.0;
        const double sa = std::sin(angle), ca = std::cos(angle);
        const double ux = ca * dx + sa * dy, uy = -sa * dx + ca * dy;
        scale = std::min({1.0, (limitX - std::abs(ux)) / (c * a + s * b), (limitY - std::abs(uy)) / (s * a + c * b)});
    } else if (!rectInside(cx - a, cy - b, cx + a, cy + b, canvas, warp, margin)) {
        // The photo's outline is convex and holds the center, so a box about it is inside up to one
        // scale and outside beyond it.
        double inside = 0, outside = 1;
        for (int step = 0; step < 60; ++step) {
            const double middle = (inside + outside) / 2;
            if (rectInside(cx - middle * a, cy - middle * b, cx + middle * a, cy + middle * b, canvas, warp, margin))
                inside = middle;
            else
                outside = middle;
        }
        scale = inside;
    }
    const double halfWidth = std::max(0.0, scale * a), halfHeight = std::max(0.0, scale * b);
    int left = int(std::ceil(cx - halfWidth - 1e-9)), top = int(std::ceil(cy - halfHeight - 1e-9));
    int right = int(std::floor(cx + halfWidth + 1e-9)), bottom = int(std::floor(cy + halfHeight + 1e-9));
    if (right <= left)
        right = left + 1;
    if (bottom <= top)
        bottom = top + 1;
    QRect result(left, top, right - left, bottom - top);
    // Rounded inward it is inside, but a corner a hair out on the margin is pulled in a pixel.
    while (!cropInsidePhoto(result, canvas, warp) && result.width() > 2 && result.height() > 2)
        result.adjust(1, 1, -1, -1);
    result = editfields::fitAspect(result, aspect, canvas);
    if (!cropInsidePhoto(result, canvas, warp))
        return std::nullopt;
    return result;
}

} // namespace

// Stable: what it returns is inside, so returned again; or, when not even the whole photo shrunk
// fits inside, no crop, which it returns again too.
QRect constrainCrop(const QRect &crop, QSize canvas, PhotoWarp warp, QSize aspect) {
    if (warp.isIdentity() || canvas.isEmpty())
        return crop;
    const QRect whole(QPoint(), canvas);
    const QRect start = crop.isEmpty() ? whole : (crop & whole);
    if (cropInsidePhoto(start, canvas, warp))
        return start;
    if (const auto shrunk = shrinkInside(start.isEmpty() ? whole : start, canvas, warp, aspect))
        return *shrunk;
    if (const auto shrunk = shrinkInside(whole, canvas, warp, aspect))
        return *shrunk;
    return {};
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

// The color mixer (issue #14). Each range is centred on an HSV hue; between two neighbouring
// centres a color takes a cosine blend of their amounts, so the weights sum to 1, change smoothly,
// and wrap from Magenta back to Red.
constexpr std::array<double, Adjustments::MixerRanges + 1> mixerCentres{0, 30, 60, 120, 180, 240, 270, 300, 360};
constexpr double mixerHueDegrees = 30;   // Hue at ±100 turns the color this far.
constexpr double mixerLuminance = 0.5;   // Luminance at ±100 scales the color by 1 ± this.
constexpr double mixerFullChroma = 0.2;  // Hue and Luminance fade in with chroma up to here.
constexpr double pi = 3.14159265358979323846;

// Sampled colors (issue #14): a range around a picked color fades to nothing at its width in hue,
// and at these distances in HSV saturation and value, so a neighbouring color stays put.
constexpr double sampledSaturationReach = 0.3;
constexpr double sampledValueReach = 0.4;

struct ColorMixer {
    // Amounts from -1 to 1, by property (Hue, Saturation, Luminance, Gray), then range.
    std::array<std::array<double, Adjustments::MixerRanges>, Adjustments::MixerProperties> amounts{};
    struct Sampled {
        double hue, saturation, value, width;
        std::array<double, 3> shifts;  // Hue, Saturation, Luminance, from -1 to 1.
    };
    std::vector<Sampled> sampled;
    bool active = false;      // Any Hue, Saturation, or Luminance to apply.
    bool monochrome = false;
    bool grayMix = false;     // Any range's gray level set.

    explicit ColorMixer(const Adjustments &edits) {
        for (int p = 0; p < Adjustments::MixerProperties; ++p)
            for (int r = 0; r < Adjustments::MixerRanges; ++r) {
                const int value = edits.values[Adjustments::mixerControl(Adjustments::MixerProperty(p), r)];
                amounts[p][r] = value / 100.0;
                (p == Adjustments::MixerGray ? grayMix : active) |= value != 0;
            }
        for (const auto &color : edits.sampledColors) {
            if (!color.hueShift && !color.saturationShift && !color.luminanceShift)
                continue;
            sampled.push_back({double(color.hue), color.saturation / 100.0, color.value / 100.0, double(color.width),
                               {color.hueShift / 100.0, color.saturationShift / 100.0, color.luminanceShift / 100.0}});
            active = true;
        }
        monochrome = edits.values[Adjustments::Monochrome] != 0;
    }
};

// The HSV hue in degrees, 0 to 360, and the chroma of a color clamped to 0..1; the hue is 0 for gray.
struct HueChroma {
    double hue;
    double chroma;
    double value;
};

HueChroma hueChroma(double r, double g, double b) {
    r = std::clamp(r, 0.0, 1.0), g = std::clamp(g, 0.0, 1.0), b = std::clamp(b, 0.0, 1.0);
    const double high = std::max({r, g, b}), low = std::min({r, g, b}), chroma = high - low;
    if (chroma <= 0)
        return {0, 0, high};
    double hue = high == r ? (g - b) / chroma : high == g ? 2 + (b - r) / chroma : 4 + (r - g) / chroma;
    hue *= 60;
    if (hue < 0)
        hue += 360;
    // A hue a hair below 0 can round up to exactly 360 when wrapped.
    if (hue >= 360)
        hue -= 360;
    return {hue, chroma, high};
}

double lumaOf(double r, double g, double b) { return 0.2126 * r + 0.7152 * g + 0.0722 * b; }

// The amount of one property for a hue: the cosine blend of the two ranges around it.
double bandAmount(const ColorMixer &mixer, int property, double hue) {
    std::size_t low = 0;
    while (hue >= mixerCentres[low + 1])
        ++low;
    const double t = (hue - mixerCentres[low]) / (mixerCentres[low + 1] - mixerCentres[low]);
    const double upperWeight = (1 - std::cos(t * pi)) / 2;
    const std::size_t high = (low + 1) % Adjustments::MixerRanges;
    return mixer.amounts[property][low] * (1 - upperWeight) + mixer.amounts[property][high] * upperWeight;
}

// A raised cosine: 1 at no distance, falling smoothly to 0 at reach and beyond.
double falloff(double distance, double reach) {
    if (distance >= reach)
        return 0;
    const double c = std::cos(distance / reach * pi / 2);
    return c * c;
}

// Near gray the hue is mostly noise, so Hue, Luminance, and the gray mix fade in with chroma.
double chromaFade(double chroma) {
    const double reach = std::min(1.0, chroma / mixerFullChroma);
    return reach * reach * (3 - 2 * reach);
}

void mixColor(double &r, double &g, double &b, const ColorMixer &mixer) {
    const auto [hue, chroma, value] = hueChroma(r, g, b);
    if (chroma <= 0)
        return;
    std::array<double, 3> amounts{bandAmount(mixer, Adjustments::MixerHue, hue),
                                  bandAmount(mixer, Adjustments::MixerSaturation, hue),
                                  bandAmount(mixer, Adjustments::MixerLuminance, hue)};
    // Each sampled range adds its shifts, weighted by how close the color is to its sample.
    const double saturationHere = chroma / value;
    for (const auto &range : mixer.sampled) {
        const double away = std::abs(hue - range.hue);
        const double weight = falloff(std::min(away, 360 - away), range.width) *
                              falloff(std::abs(saturationHere - range.saturation), sampledSaturationReach) *
                              falloff(std::abs(value - range.value), sampledValueReach);
        for (int p = 0; p < 3; ++p)
            amounts[p] += weight * range.shifts[p];
    }
    // Ranges together act at most as one at its limit: Saturation below -1 would invert the color.
    for (double &amount : amounts)
        amount = std::clamp(amount, -1.0, 1.0);
    const double fade = chromaFade(chroma);
    if (const double turn = amounts[Adjustments::MixerHue] * fade) {
        // Turn the color about the gray axis, positive toward the next hue (red toward orange), and
        // keep its luminance.
        const double before = lumaOf(r, g, b);
        const double mean = (r + g + b) / 3;
        const double dr = r - mean, dg = g - mean, db = b - mean;
        const double angle = turn * mixerHueDegrees * pi / 180;
        const double c = std::cos(angle), s = std::sin(angle) / std::sqrt(3.0);
        r = mean + dr * c + (db - dg) * s;
        g = mean + dg * c + (dr - db) * s;
        b = mean + db * c + (dg - dr) * s;
        const double shift = before - lumaOf(r, g, b);
        r += shift, g += shift, b += shift;
        // A turned color can leave the range: then it gives up just enough chroma to fit, so the
        // clip keeps its hue and luminance.
        if (before > 0 && before < 1) {
            double fit = 1;
            for (const double channel : {r, g, b}) {
                if (channel < 0)
                    fit = std::min(fit, before / (before - channel));
                else if (channel > 1)
                    fit = std::min(fit, (1 - before) / (channel - before));
            }
            r = before + (r - before) * fit;
            g = before + (g - before) * fit;
            b = before + (b - before) * fit;
        }
    }
    if (const double saturation = amounts[Adjustments::MixerSaturation]) {
        const double y = lumaOf(r, g, b);
        r = y + (r - y) * (1 + saturation);
        g = y + (g - y) * (1 + saturation);
        b = y + (b - y) * (1 + saturation);
    }
    if (const double lightness = amounts[Adjustments::MixerLuminance] * fade) {
        const double scale = 1 + lightness * mixerLuminance;
        r *= scale, g *= scale, b *= scale;
    }
}

// Black and white (issue #14): the color's luma, made lighter or darker by its range's gray level
// as Luminance does, fading in with chroma.
void toGray(double &r, double &g, double &b, const ColorMixer &mixer) {
    double gray = lumaOf(r, g, b);
    if (mixer.grayMix) {
        const auto [hue, chroma, value] = hueChroma(r, g, b);
        if (chroma > 0)
            gray *= 1 + bandAmount(mixer, Adjustments::MixerGray, hue) * chromaFade(chroma) * mixerLuminance;
    }
    r = g = b = gray;
}

// Vibrance (issue #14) scales a color's saturation: raised, muted colors gain most and skin hues,
// around 25 degrees, half as much; lowered, vivid colors keep more of theirs.
double vibranceScale(double r, double g, double b, double vibrance) {
    const auto [hue, chroma, value] = hueChroma(r, g, b);
    const double saturation = value > 0 ? chroma / value : 0;
    if (vibrance < 0)
        return 1 + vibrance * (1 - saturation / 2);
    // Distance around the hue circle, so reds just below 360 are as protected as those just above 0.
    const double away = std::abs(hue - 25);
    const double skin = std::max(0.0, 1 - std::min(away, 360 - away) / 35);
    return 1 + vibrance * (1 - saturation) * (1 - skin / 2);
}

// Color grading (issue #14): a tint and a lift for shadows, midtones, and highlights, by the
// pixel's final luma. Shadows fade out across p - 0.25 +- h, highlights in across p + 0.25 +- h, and
// midtones take the rest, so the three weights sum to 1. Balance moves the pivot p from 0.5 (positive
// gives the highlights more of the range) and Blending widens the fades: h is 0.125 at 0, from 0.0625
// to 0.25, where the fades meet at p and the midtones are only there.
constexpr double gradingTint = 0.25;      // Saturation 100 pushes this far toward the zone's hue.
constexpr double gradingLuminance = 0.2;  // Luminance at +-100 adds or takes this much.

double smoothstep(double low, double high, double x) {
    const double t = std::clamp((x - low) / (high - low), 0.0, 1.0);
    return t * t * (3 - 2 * t);
}

struct ColorGrade {
    // Per zone at full weight: the tint it adds to red, green, and blue, which has no luma, and its lift.
    std::array<std::array<double, 3>, Adjustments::GradingZones> tints{};
    std::array<double, Adjustments::GradingZones> lifts{};
    double pivot = 0.5, halfWidth = 0.125;
    bool active = false;

    explicit ColorGrade(const Adjustments &edits) {
        const auto &v = edits.values;
        for (int zone = 0; zone < Adjustments::GradingZones; ++zone) {
            const auto z = Adjustments::GradingZone(zone);
            const double saturation = v[Adjustments::gradingControl(z, 1)] / 100.0;
            const double lift = v[Adjustments::gradingControl(z, 2)] / 100.0 * gradingLuminance;
            active = active || saturation || lift;
            // The hue at full saturation, less its luma: a push toward the hue that keeps brightness.
            const QColor full = QColor::fromHsvF(v[Adjustments::gradingControl(z, 0)] / 360.0, 1, 1);
            const double rgb[3] = {full.redF(), full.greenF(), full.blueF()};
            const double y = 0.2126 * rgb[0] + 0.7152 * rgb[1] + 0.0722 * rgb[2];
            for (int c = 0; c < 3; ++c)
                tints[zone][c] = saturation * gradingTint * (rgb[c] - y);
            lifts[zone] = lift;
        }
        pivot = 0.5 - 0.3 * v[Adjustments::GradingBalance] / 100.0;
        halfWidth = 0.125 * std::exp2(v[Adjustments::GradingBlending] / 100.0);
    }

    // The zones' weights for a luma, shadows first; they sum to 1.
    std::array<double, 3> weights(double luma) const {
        const double t = std::clamp(luma, 0.0, 1.0);
        const double shadows = 1 - smoothstep(pivot - 0.25 - halfWidth, pivot - 0.25 + halfWidth, t);
        const double highlights = smoothstep(pivot + 0.25 - halfWidth, pivot + 0.25 + halfWidth, t);
        return {shadows, 1 - shadows - highlights, highlights};
    }

    void apply(double &r, double &g, double &b) const {
        const auto w = weights(0.2126 * r + 0.7152 * g + 0.0722 * b);
        double *channels[3] = {&r, &g, &b};
        const double lift = w[0] * lifts[0] + w[1] * lifts[1] + w[2] * lifts[2];
        std::array<double, 3> tint{};
        for (int c = 0; c < 3; ++c) {
            *channels[c] += lift;
            tint[c] = w[0] * tints[0][c] + w[1] * tints[1][c] + w[2] * tints[2][c];
        }
        // Near black or white a strong tint clips a channel, changing the brightness a little. Fitting
        // it into range instead would jump as a channel crosses white, which the preview, scaled
        // before developing, and the export would land on either side of.
        for (int c = 0; c < 3; ++c)
            *channels[c] += tint[c];
    }
};

template <typename P>
void developPixels(QImage &image, const Adjustments &edits) {
    const auto &v = edits.values;
    const double exposure = std::exp2(v[Adjustments::Exposure] / 100.0);
    const double contrast = 1 + v[Adjustments::Contrast] / 125.0;
    const double saturation = 1 + v[Adjustments::Saturation] / 100.0;
    const double warmth = v[Adjustments::Warmth] / 450.0;
    const double vibrance = v[Adjustments::Vibrance] / 100.0;
    // The color mixer, sampled colors, black and white, and Vibrance (issue #14) work in display
    // values after the tone tables, before Saturation; with every one at 0 a pixel takes exactly the
    // old path.
    const ColorMixer mixer(edits);
    // Color grading (issue #14) comes last, on the finished color.
    const ColorGrade grade(edits);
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
    // Each table entry evaluates the curves exactly, so the editor's graph draws what renders.
    const ToneCurve master(edits.curves[Adjustments::RgbCurve]);
    const bool rgbCurve = !master.identity();
    for (int c = 0; c < 3; ++c) {
        const ToneCurve curve(edits.curves[Adjustments::RedCurve + c]);
        const bool channelCurve = !curve.identity();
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
            double r = tone[0][P::red(pixel)], g = tone[1][P::green(pixel)], b = tone[2][P::blue(pixel)];
            if (mixer.active)
                mixColor(r, g, b, mixer);
            if (mixer.monochrome)
                toGray(r, g, b, mixer);
            const double luma = 0.2126 * r + 0.7152 * g + 0.0722 * b;
            const double t = std::clamp(luma, 0.0, 1.0);
            const double lift = t * (1 - t) * 0.012 *
                (v[Adjustments::Shadows] * (1 - t) + v[Adjustments::Highlights] * t);
            const double chroma = vibrance ? saturation * vibranceScale(r, g, b, vibrance) : saturation;
            if (!grade.active) {
                line[x] = P::make(channel(luma + (r - luma) * chroma + lift + warmth * t),
                                  channel(luma + (g - luma) * chroma + lift),
                                  channel(luma + (b - luma) * chroma + lift - warmth * t), P::alpha(pixel));
                continue;
            }
            double outR = luma + (r - luma) * chroma + lift + warmth * t, outG = luma + (g - luma) * chroma + lift,
                   outB = luma + (b - luma) * chroma + lift - warmth * t;
            grade.apply(outR, outG, outB);
            line[x] = P::make(channel(outR), channel(outG), channel(outB), P::alpha(pixel));
        }
    }
}
} // namespace

std::optional<Adjustments::SampledColor> sampledColor(double red, double green, double blue) {
    const auto [hue, chroma, value] = hueChroma(red, green, blue);
    const double saturation = value > 0 ? chroma / value : 0;
    // Below 8% saturation the hue is too uncertain to choose colors by.
    if (saturation < 0.08)
        return std::nullopt;
    Adjustments::SampledColor color;
    color.hue = int(std::lround(hue)) % 360;
    color.saturation = int(std::lround(saturation * 100));
    color.value = int(std::lround(value * 100));
    return color;
}

QImage mixerInput(const QImage &image, Adjustments edits) {
    // Everything from the mixer on is at the end of the pixel loop, so zeroing it leaves the colors
    // the mixer would see.
    for (const auto control : {Adjustments::Saturation, Adjustments::Vibrance, Adjustments::Warmth,
                               Adjustments::Shadows, Adjustments::Highlights, Adjustments::Monochrome})
        edits.values[control] = 0;
    for (int c = Adjustments::RedHue; c <= Adjustments::GradingBalance; ++c)
        edits.values[c] = 0;
    edits.sampledColors.clear();
    edits.rotation = 0;
    edits.clearGeometry();
    edits.clearLens();
    // The shown photo has no masks (issue #22): the mixer reads the photo's own color. Its spots
    // (issue #24) are applied already, and their places are in the unturned frame, not the shown one.
    edits.masks.clear();
    edits.spots.clear();
    edits.unknownRetouch.clear();
    // Lens blur (issue #25) moves colors, as the masks would, and its map is unturned.
    edits.lensBlur = {};
    return developBasePhoto(image, edits);
}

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

namespace {
std::atomic<LookResolver> lookResolver{nullptr};
}

void setLookResolver(LookResolver resolver) {
    lookResolver.store(resolver);
}

QImage developInput(const QImage &source, bool highBitDepth, const CubeLut *look, int amount) {
    if (source.isNull())
        return {};
    // At 16 bits a photo without a transparent pixel, whatever its format, is developed in an opaque
    // format: Qt's smooth 64-bit scaling can leave alpha a level or two below opaque, and the export
    // would gain an alpha channel.
    QImage image = source.convertToFormat(!highBitDepth                ? Pixels8::format
                                          : hasTransparentPixel(source) ? Pixels16::format
                                                                        : Pixels16::opaqueFormat);
    // A look comes first, so the adjustments work on the graded image as they would on a photo
    // shot that way.
    if (!image.isNull() && look)
        applyLook(image, *look, amount);
    return image;
}

namespace {
// Whether two edits develop the same pixels before the geometry.
bool developKeyEqual(const Adjustments &a, const Adjustments &b) {
    return masks::developKey(a) == masks::developKey(b);
}
}  // namespace

QImage developBasePhoto(const QImage &source, const Adjustments &edits, bool highBitDepth) {
    const QImage image = developUnturnedPhoto(source, edits, highBitDepth);
    return image.isNull() ? image : orientPhoto(image, edits);
}

QImage developUnturnedPhoto(const QImage &source, const Adjustments &edits, bool highBitDepth) {
    std::shared_ptr<const CubeLut> look;
    if (!edits.look.isEmpty())
        if (const LookResolver resolve = lookResolver.load())
            look = resolve(edits.look);
    QImage image = developInput(source, highBitDepth, look.get(), edits.look.amount);
    if (image.isNull())
        return {};
    // Lens corrections (issue #18) on the whole unturned photo, before the tone and the geometry.
    lens::apply(image, edits);
    // Heal and clone spots (issue #24) on the corrected photo, before the tone, so the tone, effects,
    // and masks all work on the retouched photo.
    retouch::apply(image, edits.spots);
    // Calibration (issue #237) on the working space's linear primaries, after everything that makes
    // the photo's own color (camera profile, look) and its corrections, before the tone. Skipped at 0,
    // so a photo without it develops exactly as before. Masks develop this calibrated photo again.
    calibration::apply(image, edits);
    const auto develop = [highBitDepth](QImage &pixels, const Adjustments &with) {
        if (highBitDepth)
            developPixels<Pixels16>(pixels, with);
        else
            developPixels<Pixels8>(pixels, with);
    };
    // Masks (issue #22) develop the corrected photo again with their local adjustments, and add the
    // change through their weight, before the geometry, so they turn and crop with the photo.
    const QImage corrected = edits.masks.empty() ? QImage() : image;
    develop(image, edits);
    const QImage base = image;
    for (const auto &mask : edits.masks) {
        const QRect bounds = masks::reach(mask, corrected.size());
        if (bounds.isEmpty() || !mask.hasLocal())
            continue;
        const Adjustments local = masks::localEdits(edits, mask);
        if (developKeyEqual(local, edits))
            continue;
        // The editor's preview develops a layer whole and caches it, so moving the mask reuses it;
        // anything else develops only the mask's reach.
        const bool cacheable = masks::CacheLayers::active() &&
                               qint64(corrected.width()) * corrected.height() <= masks::maxCachedPixels;
        if (cacheable) {
            // Keyed on the look as applied: one not read yet develops a layer without it.
            masks::LayerKey key{source.cacheKey(), corrected.size(), highBitDepth, masks::developKey(local), look};
            if (!look)
                key.edits.look = {};
            auto layer = masks::cachedLayer(key);
            if (!layer) {
                QImage developed = corrected.copy();
                develop(developed, local);
                masks::storeLayer(key, developed);
                layer = developed;
            }
            masks::blend(image, base, *layer, QPoint(0, 0), bounds, mask);
        } else {
            QImage layer = corrected.copy(bounds);
            develop(layer, local);
            masks::blend(image, base, layer, bounds.topLeft(), bounds, mask);
        }
    }
    // Lens blur (issue #25) on the developed photo with its masks, before the geometry, so its depth
    // map turns and crops with the photo and the effects aren't blurred.
    lensblur::apply(image, edits.lensBlur);
    return image;
}

QImage developPhoto(const QImage &source, const Adjustments &edits, bool highBitDepth) {
    const auto image = developBasePhoto(source, edits, highBitDepth);
    return applyEffects(cropPhoto(image, edits.crop, rotatedSize(source.size(), edits.rotation)), edits);
}
