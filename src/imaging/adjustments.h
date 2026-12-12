#pragma once

#include <QRect>
#include <QtGlobal>
#include <array>
#include <cstddef>
#include <vector>

struct Adjustments {
    // The pixel code indexes values by this enum. Its order must match `adjustmentTable` below.
    enum Control {
        Exposure, Contrast, Highlights, Shadows, Whites, Blacks, Saturation, Vibrance, Warmth, Temperature, Tint,
        // The color mixer (issue #14): each property for the ranges in mixerRanges order.
        RedHue, OrangeHue, YellowHue, GreenHue, AquaHue, BlueHue, PurpleHue, MagentaHue,
        RedSaturation, OrangeSaturation, YellowSaturation, GreenSaturation, AquaSaturation, BlueSaturation, PurpleSaturation, MagentaSaturation,
        RedLuminance, OrangeLuminance, YellowLuminance, GreenLuminance, AquaLuminance, BlueLuminance, PurpleLuminance, MagentaLuminance,
        Texture, Clarity, Dehaze, Vignette, Grain, Glow, Count
    };
    // The color mixer's ranges and properties, in enum order: control = first + property * ranges + range.
    static constexpr int MixerRanges = 8;
    enum MixerProperty { MixerHue, MixerSaturation, MixerLuminance, MixerProperties };
    static constexpr Control mixerControl(MixerProperty property, int range) {
        return Control(RedHue + property * MixerRanges + range);
    }
    static int minimum(Control control);
    static int maximum(Control control);
    std::array<int, Count> values{};
    // Point curves (issue #13), in display values 0..255: RGB, then Red, Green, and Blue. An empty
    // list is the identity. See curves.h.
    enum Curve { RgbCurve, RedCurve, GreenCurve, BlueCurve, CurveCount };
    std::array<std::vector<QPoint>, CurveCount> curves;
    int rotation = 0;
    QRect crop;  // Full-resolution pixels after rotation. An empty rectangle means the full photo.

    // A straight curve, empty or with every point on the diagonal from (0, 0) to (255, 255), changes
    // nothing, so it equals the empty identity: adding a point on the line isn't an edit.
    static bool straight(const std::vector<QPoint> &points) {
        for (const QPoint p : points)
            if (p.x() != p.y())
                return false;
        return points.empty() || (points.front() == QPoint(0, 0) && points.back() == QPoint(255, 255));
    }
    static bool sameCurve(const std::vector<QPoint> &a, const std::vector<QPoint> &b) {
        return a == b || (straight(a) && straight(b));
    }
    bool operator==(const Adjustments &other) const {
        for (int c = 0; c < CurveCount; ++c)
            if (!sameCurve(curves[c], other.curves[c]))
                return false;
        return values == other.values && rotation == other.rotation && crop == other.crop;
    }
};

// Develop and Color controls rebuild the base image; effects run on the developed, cropped image.
// Color holds the color mixer (issue #14), on its own tab.
enum class AdjustmentGroup { Develop, Color, Effects };

struct AdjustmentDescriptor {
    Adjustments::Control control;
    const char *key;      // Stored in catalogs. Never change an existing key.
    const char *flag;     // Command line option.
    const char *label;    // English slider label, translated through src/ui/i18n/.
    int minimum;          // Slider units.
    int maximum;
    int cliScale;         // Slider units per command line unit (100 turns EV into hundredths).
    const char *cliUnit;  // Placeholder shown in `photolab --help`.
    AdjustmentGroup group;
};

// The one place that lists the adjustments. Add a row here, in enum order,
// then its pixel math in develop.cpp (Develop) or effects.cpp (Effects).
inline constexpr std::array<AdjustmentDescriptor, Adjustments::Count> adjustmentTable{{
    {Adjustments::Exposure, "exposure", "--exposure", QT_TR_NOOP("Exposure"), -300, 300, 100, "EV", AdjustmentGroup::Develop},
    {Adjustments::Contrast, "contrast", "--contrast", QT_TR_NOOP("Contrast"), -100, 100, 1, "N", AdjustmentGroup::Develop},
    {Adjustments::Highlights, "highlights", "--highlights", QT_TR_NOOP("Highlights"), -100, 100, 1, "N", AdjustmentGroup::Develop},
    {Adjustments::Shadows, "shadows", "--shadows", QT_TR_NOOP("Shadows"), -100, 100, 1, "N", AdjustmentGroup::Develop},
    {Adjustments::Whites, "whites", "--whites", QT_TR_NOOP("Whites"), -100, 100, 1, "N", AdjustmentGroup::Develop},
    {Adjustments::Blacks, "blacks", "--blacks", QT_TR_NOOP("Blacks"), -100, 100, 1, "N", AdjustmentGroup::Develop},
    {Adjustments::Saturation, "saturation", "--saturation", QT_TR_NOOP("Saturation"), -100, 100, 1, "N", AdjustmentGroup::Develop},
    {Adjustments::Vibrance, "vibrance", "--vibrance", QT_TR_NOOP("Vibrance"), -100, 100, 1, "N", AdjustmentGroup::Develop},
    {Adjustments::Warmth, "warmth", "--warmth", QT_TR_NOOP("Warmth"), -100, 100, 1, "N", AdjustmentGroup::Develop},
    {Adjustments::Temperature, "temperature", "--temperature", QT_TR_NOOP("Temperature"), -100, 100, 1, "N",
     AdjustmentGroup::Develop},
    {Adjustments::Tint, "tint", "--tint", QT_TR_NOOP("Tint"), -100, 100, 1, "N", AdjustmentGroup::Develop},
    {Adjustments::RedHue, "redHue", "--red-hue", QT_TR_NOOP("Red hue"), -100, 100, 1, "N",
     AdjustmentGroup::Color},
    {Adjustments::OrangeHue, "orangeHue", "--orange-hue", QT_TR_NOOP("Orange hue"), -100, 100, 1, "N",
     AdjustmentGroup::Color},
    {Adjustments::YellowHue, "yellowHue", "--yellow-hue", QT_TR_NOOP("Yellow hue"), -100, 100, 1, "N",
     AdjustmentGroup::Color},
    {Adjustments::GreenHue, "greenHue", "--green-hue", QT_TR_NOOP("Green hue"), -100, 100, 1, "N",
     AdjustmentGroup::Color},
    {Adjustments::AquaHue, "aquaHue", "--aqua-hue", QT_TR_NOOP("Aqua hue"), -100, 100, 1, "N",
     AdjustmentGroup::Color},
    {Adjustments::BlueHue, "blueHue", "--blue-hue", QT_TR_NOOP("Blue hue"), -100, 100, 1, "N",
     AdjustmentGroup::Color},
    {Adjustments::PurpleHue, "purpleHue", "--purple-hue", QT_TR_NOOP("Purple hue"), -100, 100, 1, "N",
     AdjustmentGroup::Color},
    {Adjustments::MagentaHue, "magentaHue", "--magenta-hue", QT_TR_NOOP("Magenta hue"), -100, 100, 1, "N",
     AdjustmentGroup::Color},
    {Adjustments::RedSaturation, "redSaturation", "--red-saturation", QT_TR_NOOP("Red saturation"), -100, 100, 1, "N",
     AdjustmentGroup::Color},
    {Adjustments::OrangeSaturation, "orangeSaturation", "--orange-saturation", QT_TR_NOOP("Orange saturation"), -100, 100, 1, "N",
     AdjustmentGroup::Color},
    {Adjustments::YellowSaturation, "yellowSaturation", "--yellow-saturation", QT_TR_NOOP("Yellow saturation"), -100, 100, 1, "N",
     AdjustmentGroup::Color},
    {Adjustments::GreenSaturation, "greenSaturation", "--green-saturation", QT_TR_NOOP("Green saturation"), -100, 100, 1, "N",
     AdjustmentGroup::Color},
    {Adjustments::AquaSaturation, "aquaSaturation", "--aqua-saturation", QT_TR_NOOP("Aqua saturation"), -100, 100, 1, "N",
     AdjustmentGroup::Color},
    {Adjustments::BlueSaturation, "blueSaturation", "--blue-saturation", QT_TR_NOOP("Blue saturation"), -100, 100, 1, "N",
     AdjustmentGroup::Color},
    {Adjustments::PurpleSaturation, "purpleSaturation", "--purple-saturation", QT_TR_NOOP("Purple saturation"), -100, 100, 1, "N",
     AdjustmentGroup::Color},
    {Adjustments::MagentaSaturation, "magentaSaturation", "--magenta-saturation", QT_TR_NOOP("Magenta saturation"), -100, 100, 1, "N",
     AdjustmentGroup::Color},
    {Adjustments::RedLuminance, "redLuminance", "--red-luminance", QT_TR_NOOP("Red luminance"), -100, 100, 1, "N",
     AdjustmentGroup::Color},
    {Adjustments::OrangeLuminance, "orangeLuminance", "--orange-luminance", QT_TR_NOOP("Orange luminance"), -100, 100, 1, "N",
     AdjustmentGroup::Color},
    {Adjustments::YellowLuminance, "yellowLuminance", "--yellow-luminance", QT_TR_NOOP("Yellow luminance"), -100, 100, 1, "N",
     AdjustmentGroup::Color},
    {Adjustments::GreenLuminance, "greenLuminance", "--green-luminance", QT_TR_NOOP("Green luminance"), -100, 100, 1, "N",
     AdjustmentGroup::Color},
    {Adjustments::AquaLuminance, "aquaLuminance", "--aqua-luminance", QT_TR_NOOP("Aqua luminance"), -100, 100, 1, "N",
     AdjustmentGroup::Color},
    {Adjustments::BlueLuminance, "blueLuminance", "--blue-luminance", QT_TR_NOOP("Blue luminance"), -100, 100, 1, "N",
     AdjustmentGroup::Color},
    {Adjustments::PurpleLuminance, "purpleLuminance", "--purple-luminance", QT_TR_NOOP("Purple luminance"), -100, 100, 1, "N",
     AdjustmentGroup::Color},
    {Adjustments::MagentaLuminance, "magentaLuminance", "--magenta-luminance", QT_TR_NOOP("Magenta luminance"), -100, 100, 1, "N",
     AdjustmentGroup::Color},
    {Adjustments::Texture, "texture", "--texture", QT_TR_NOOP("Texture"), -100, 100, 1, "N", AdjustmentGroup::Effects},
    {Adjustments::Clarity, "clarity", "--clarity", QT_TR_NOOP("Clarity"), -100, 100, 1, "N", AdjustmentGroup::Effects},
    {Adjustments::Dehaze, "dehaze", "--dehaze", QT_TR_NOOP("Dehaze"), -100, 100, 1, "N", AdjustmentGroup::Effects},
    {Adjustments::Vignette, "vignette", "--vignette", QT_TR_NOOP("Vignette"), -100, 100, 1, "N", AdjustmentGroup::Effects},
    {Adjustments::Grain, "grain", "--grain", QT_TR_NOOP("Grain"), 0, 100, 1, "N", AdjustmentGroup::Effects},
    {Adjustments::Glow, "glow", "--glow", QT_TR_NOOP("Glow"), 0, 100, 1, "N", AdjustmentGroup::Effects},
}};

// The first control of a group: each of the editor's tabs is one run of the table.
constexpr int firstControl(AdjustmentGroup group) {
    for (std::size_t i = 0; i < adjustmentTable.size(); ++i)
        if (adjustmentTable[i].group >= group)
            return int(i);
    return int(adjustmentTable.size());
}
constexpr int firstColorControl() { return firstControl(AdjustmentGroup::Color); }
constexpr int firstEffectControl() { return firstControl(AdjustmentGroup::Effects); }

namespace adjustment_detail {
constexpr bool tableMatchesEnum() {
    for (std::size_t i = 0; i < adjustmentTable.size(); ++i) {
        const auto &row = adjustmentTable[i];
        if (row.control != Adjustments::Control(i) || row.minimum > 0 || row.maximum <= 0 ||
            row.minimum >= row.maximum || row.cliScale <= 0)
            return false;
        // Develop controls come first, then Color, then the effects, so each tab is one run.
        if (i > 0 && row.group < adjustmentTable[i - 1].group)
            return false;
    }
    return true;
}
}  // namespace adjustment_detail

static_assert(Adjustments::mixerControl(Adjustments::MixerLuminance, Adjustments::MixerRanges - 1) ==
                  Adjustments::MagentaLuminance,
              "The mixer controls run property by property, range by range");
static_assert(adjustment_detail::tableMatchesEnum(),
              "adjustmentTable rows must follow Adjustments::Control, with valid ranges, develop, color, then effects");

inline int Adjustments::minimum(Control control) { return adjustmentTable[control].minimum; }
inline int Adjustments::maximum(Control control) { return adjustmentTable[control].maximum; }
