#pragma once

#include <QRect>
#include <QtGlobal>
#include <array>
#include <cstddef>
#include <vector>

struct Adjustments {
    // The pixel code indexes values by this enum. Its order must match `adjustmentTable` below.
    enum Control {
        Exposure, Contrast, Highlights, Shadows, Whites, Blacks, Saturation, Warmth, Temperature, Tint,
        Texture, Clarity, Dehaze, Vignette, Grain, Glow, Count
    };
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

// Develop controls rebuild the base image; effects run on the developed, cropped image.
enum class AdjustmentGroup { Develop, Effects };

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
    {Adjustments::Warmth, "warmth", "--warmth", QT_TR_NOOP("Warmth"), -100, 100, 1, "N", AdjustmentGroup::Develop},
    {Adjustments::Temperature, "temperature", "--temperature", QT_TR_NOOP("Temperature"), -100, 100, 1, "N",
     AdjustmentGroup::Develop},
    {Adjustments::Tint, "tint", "--tint", QT_TR_NOOP("Tint"), -100, 100, 1, "N", AdjustmentGroup::Develop},
    {Adjustments::Texture, "texture", "--texture", QT_TR_NOOP("Texture"), -100, 100, 1, "N", AdjustmentGroup::Effects},
    {Adjustments::Clarity, "clarity", "--clarity", QT_TR_NOOP("Clarity"), -100, 100, 1, "N", AdjustmentGroup::Effects},
    {Adjustments::Dehaze, "dehaze", "--dehaze", QT_TR_NOOP("Dehaze"), -100, 100, 1, "N", AdjustmentGroup::Effects},
    {Adjustments::Vignette, "vignette", "--vignette", QT_TR_NOOP("Vignette"), -100, 100, 1, "N", AdjustmentGroup::Effects},
    {Adjustments::Grain, "grain", "--grain", QT_TR_NOOP("Grain"), 0, 100, 1, "N", AdjustmentGroup::Effects},
    {Adjustments::Glow, "glow", "--glow", QT_TR_NOOP("Glow"), 0, 100, 1, "N", AdjustmentGroup::Effects},
}};

// The first effects control: the editor's second tab starts here.
constexpr int firstEffectControl() {
    for (std::size_t i = 0; i < adjustmentTable.size(); ++i)
        if (adjustmentTable[i].group == AdjustmentGroup::Effects)
            return int(i);
    return int(adjustmentTable.size());
}

namespace adjustment_detail {
constexpr bool tableMatchesEnum() {
    for (std::size_t i = 0; i < adjustmentTable.size(); ++i) {
        const auto &row = adjustmentTable[i];
        if (row.control != Adjustments::Control(i) || row.minimum > 0 || row.maximum <= 0 ||
            row.minimum >= row.maximum || row.cliScale <= 0)
            return false;
        // Develop controls all come before the effects, so each tab is one run.
        if (row.group != (int(i) < firstEffectControl() ? AdjustmentGroup::Develop : AdjustmentGroup::Effects))
            return false;
    }
    return true;
}
}  // namespace adjustment_detail

static_assert(adjustment_detail::tableMatchesEnum(),
              "adjustmentTable rows must follow Adjustments::Control, with valid ranges, develop before effects");

inline int Adjustments::minimum(Control control) { return adjustmentTable[control].minimum; }
inline int Adjustments::maximum(Control control) { return adjustmentTable[control].maximum; }
