#pragma once

#include <QImage>
#include <QPointF>
#include <QRect>
#include <QString>
#include <QtGlobal>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <utility>
#include <vector>

struct Adjustments {
    // The pixel code indexes values by this enum. Its order must match `adjustmentTable` below.
    enum Control {
        Exposure, Contrast, Highlights, Shadows, Whites, Blacks, Saturation, Vibrance, Warmth, Temperature, Tint,
        // The color mixer (issue #14): each property for the ranges in mixerRanges order.
        RedHue, OrangeHue, YellowHue, GreenHue, AquaHue, BlueHue, PurpleHue, MagentaHue,
        RedSaturation, OrangeSaturation, YellowSaturation, GreenSaturation, AquaSaturation, BlueSaturation, PurpleSaturation, MagentaSaturation,
        RedLuminance, OrangeLuminance, YellowLuminance, GreenLuminance, AquaLuminance, BlueLuminance, PurpleLuminance, MagentaLuminance,
        // Black and white (issue #14): each range's gray level, then whether the photo is monochrome.
        RedGray, OrangeGray, YellowGray, GreenGray, AquaGray, BlueGray, PurpleGray, MagentaGray, Monochrome,
        // Color grading (issue #14): each zone's hue, saturation, and luminance, then how the zones blend.
        ShadowHue, ShadowSaturation, ShadowLuminance, MidtoneHue, MidtoneSaturation, MidtoneLuminance,
        HighlightHue, HighlightSaturation, HighlightLuminance, GradingBlending, GradingBalance,
        Texture, Clarity, Dehaze, Vignette, Grain, Glow,
        // Glow's style, spread, and warmth (issue #21), which do nothing while Glow is 0: see effects.cpp.
        GlowStyle, GlowSpread, GlowWarmth,
        // Grain's size and roughness and Vignette's midpoint, roundness, and feather (issue #21 slice 2),
        // which do nothing while Grain or Vignette is 0. The panel shows them under Grain and Vignette.
        GrainSize, GrainRoughness, VignetteMidpoint, VignetteRoundness, VignetteFeather,
        // Detail (issue #19), in full-resolution pixels, before the effects: see detail.cpp.
        SharpenAmount, SharpenRadius, SharpenMasking, NoiseReduction, ColorNoiseReduction,
        // Lens corrections (issue #18), on the whole unturned photo before the tone: see lens.h.
        LensDistortion, LensVignetting, LensVignettingMidpoint, FringeRedCyan, FringeBlueYellow,
        // Defringe (issue #18, slice 2), with the effects on the cropped frame: see defringe.h.
        DefringePurple, DefringePurpleHue, DefringeGreen, DefringeGreenHue,
        // Calibration (issue #237), on the working space's linear primaries before the tone: see
        // calibration.h. Each primary's hue, then its saturation, for red, green, and blue.
        ShadowTint, RedPrimaryHue, RedPrimarySaturation, GreenPrimaryHue, GreenPrimarySaturation, BluePrimaryHue,
        BluePrimarySaturation, Count
    };
    // Sharpening's radius in full-resolution pixels. It is stored in tenths of a pixel from 1.0 px, so
    // 0, the neutral value every control has, is the usual 1.0 px.
    static constexpr double sharpenRadiusPixels(int stored) { return 1.0 + stored / 10.0; }
    // Glow's styles (issue #21), the GlowStyle values: Glow, as it always was, is 0.
    enum GlowStyleValue { GlowStyleGlow, GlowStyleBloom, GlowStyleHalation, GlowStyleDiffusion, GlowStyles };
    // The command line's names for them, in that order.
    static constexpr std::array<const char *, GlowStyles> glowStyleNames{"glow", "bloom", "halation", "diffusion"};
    // The color mixer's ranges and properties, in enum order: control = first + property * ranges + range.
    static constexpr int MixerRanges = 8;
    enum MixerProperty { MixerHue, MixerSaturation, MixerLuminance, MixerGray, MixerProperties };
    static constexpr Control mixerControl(MixerProperty property, int range) {
        return Control(RedHue + property * MixerRanges + range);
    }
    // Color grading's zones, in enum order: control = ShadowHue + zone * 3 + property (0 hue,
    // 1 saturation, 2 luminance).
    enum GradingZone { ShadowZone, MidtoneZone, HighlightZone, GradingZones };
    static constexpr Control gradingControl(GradingZone zone, int property) {
        return Control(ShadowHue + zone * 3 + property);
    }
    // Calibration's primaries (issue #237), in enum order: control = RedPrimaryHue + primary * 2 +
    // (0 hue, 1 saturation), for red, green, and blue.
    static constexpr int Primaries = 3;
    static constexpr Control primaryControl(int primary, bool saturation) {
        return Control(RedPrimaryHue + primary * 2 + (saturation ? 1 : 0));
    }
    static int minimum(Control control);
    static int maximum(Control control);
    std::array<int, Count> values{};
    // Point curves (issue #13), in display values 0..255: RGB, then Red, Green, and Blue. An empty
    // list is the identity. See curves.h.
    enum Curve { RgbCurve, RedCurve, GreenCurve, BlueCurve, CurveCount };
    std::array<std::vector<QPoint>, CurveCount> curves;
    // Sampled colors (issue #14): up to MaxSampledColors narrow ranges, each around a color picked
    // in the photo. See the limits below and develop.cpp.
    struct SampledColor {
        int hue = 0;         // The sample's HSV hue in degrees, 0..359.
        int saturation = 0; // Its HSV saturation and value, 0..100.
        int value = 0;
        int width = 10;      // Hue distance in degrees where the range fades to nothing, 5..60.
        int hueShift = 0;    // The adjustments, -100..100, as the mixer's.
        int saturationShift = 0;
        int luminanceShift = 0;
        // The fields in this order, as recipes, the command line, and the DNG's XMP list them.
        static constexpr int FieldCount = 7;
        static constexpr std::array<const char *, FieldCount> keys{
            "hue", "saturation", "value", "width", "hueShift", "saturationShift", "luminanceShift"};
        std::array<int, FieldCount> fields() const {
            return {hue, saturation, value, width, hueShift, saturationShift, luminanceShift};
        }
        static SampledColor fromFields(const std::array<int, FieldCount> &f) {
            return {f[0], f[1], f[2], f[3], f[4], f[5], f[6]};
        }
        bool operator==(const SampledColor &other) const { return fields() == other.fields(); }
        bool operator!=(const SampledColor &other) const { return !(*this == other); }
        bool valid() const {
            const auto shift = [](int v) { return v >= -100 && v <= 100; };
            return hue >= 0 && hue < 360 && saturation >= 0 && saturation <= 100 && value >= 0 && value <= 100 &&
                   width >= 5 && width <= 60 && shift(hueShift) && shift(saturationShift) && shift(luminanceShift);
        }
    };
    static constexpr int MaxSampledColors = 4;
    std::vector<SampledColor> sampledColors;
    int rotation = 0;
    // Geometry (issue #17), after the quarter turns, about the photo's center, in this order: flipped
    // across the shown photo's axes, turned by straighten tenths of a degree (clockwise when
    // positive), then tilted by the perspective below. The canvas keeps its size; the crop always lies
    // inside the warped photo.
    static constexpr int MaxStraighten = 450;
    int straighten = 0;
    bool flipHorizontal = false;
    bool flipVertical = false;
    // Perspective (issue #17 slice 3), after straighten: a tilt of the photo's plane about its
    // center. Positive vertical widens the top, positive horizontal heightens the right side.
    static constexpr int MaxPerspective = 100;
    int perspectiveVertical = 0;
    int perspectiveHorizontal = 0;
    bool hasGeometry() const {
        return straighten || flipHorizontal || flipVertical || perspectiveVertical || perspectiveHorizontal;
    }
    // The Lensfun lens profile (issue #18, slice 3), corrected before the manual lens controls: the
    // database entry's maker, model, and calibration crop factor, which name it, then what the
    // correction is evaluated at, taken from the photo's EXIF when the profile was applied: the
    // camera's crop factor, the focal length in mm, and the f-number (0 when the photo doesn't record
    // it, which leaves out the vignetting). An empty model is no profile.
    //
    // The profile's numbers at that setting are stored too (maintainer decision, December 14, 2026),
    // so rendering never reads the database and an update to it never changes an existing edit:
    // re-applying the profile takes the database's current numbers.
    struct LensCalibration {
        // Lensfun's projection for the lens: rectilinear, fisheye, panoramic, equirectangular,
        // orthographic, stereographic, equisolid, thoby, or unknown.
        QString lensType;
        // The calibration sensor's aspect ratio, which with its crop factor sets Lensfun's scale.
        double aspectRatio = 0;
        // Each model with its terms, as Lensfun interpolates them at the focal length (and, for the
        // vignetting, the f-number at a far focus): an empty model is none, with no terms.
        // Distortion poly3 (k1), poly5 (k1, k2), or ptlens (a, b, c); TCA linear (kr, kb) or poly3
        // (vr, vb, cr, cb, br, bb); vignetting pa (k1, k2, k3).
        QString distortionModel;
        std::vector<double> distortion;
        QString tcaModel;
        std::vector<double> tca;
        QString vignettingModel;
        std::vector<double> vignetting;
        static constexpr double MaxTerm = 1e6;
        static int termCount(const QString &kind, const QString &model) {
            if (model.isEmpty())
                return 0;
            if (kind == "distortion")
                return model == "poly3" ? 1 : model == "poly5" ? 2 : model == "ptlens" ? 3 : -1;
            if (kind == "tca")
                return model == "linear" ? 2 : model == "poly3" ? 6 : -1;
            if (kind == "vignetting")
                return model == "pa" ? 3 : -1;
            return -1;
        }
        static bool knownLensType(const QString &type) {
            for (const char *known : {"unknown", "rectilinear", "fisheye", "panoramic", "equirectangular", "orthographic",
                                      "stereographic", "equisolid", "thoby"})
                if (type == QLatin1String(known))
                    return true;
            return false;
        }
        // At least one model, each with its terms, all finite and bounded.
        bool valid() const {
            const auto terms = [](const QString &kind, const QString &model, const std::vector<double> &values) {
                if (termCount(kind, model) != int(values.size()))
                    return false;
                for (const double v : values)
                    if (!(v >= -MaxTerm && v <= MaxTerm))
                        return false;
                return true;
            };
            return knownLensType(lensType) && aspectRatio >= 0.1 && aspectRatio <= 10 &&
                   terms("distortion", distortionModel, distortion) && terms("tca", tcaModel, tca) &&
                   terms("vignetting", vignettingModel, vignetting) &&
                   !(distortionModel.isEmpty() && tcaModel.isEmpty() && vignettingModel.isEmpty());
        }
        bool operator==(const LensCalibration &other) const {
            return lensType == other.lensType && aspectRatio == other.aspectRatio &&
                   distortionModel == other.distortionModel && distortion == other.distortion &&
                   tcaModel == other.tcaModel && tca == other.tca && vignettingModel == other.vignettingModel &&
                   vignetting == other.vignetting;
        }
    };
    struct LensProfileChoice {
        QString maker;
        QString model;
        double cropFactor = 0;
        double cameraCropFactor = 0;
        double focalLength = 0;
        double aperture = 0;
        LensCalibration calibration;
        static constexpr int MaxName = 200;
        bool isEmpty() const { return model.isEmpty(); }
        // Every field is checked as decodeRecipe checks it, so a recipe holding it always reads back.
        // Vignetting needs the f-number it was evaluated at.
        bool valid() const {
            const auto within = [](double v, double low, double high) { return v >= low && v <= high; };
            return !model.isEmpty() && model.size() <= MaxName && maker.size() <= MaxName &&
                   within(cropFactor, 0.01, 100) && within(cameraCropFactor, 0.01, 100) &&
                   within(focalLength, 0.01, 10000) && (aperture == 0 || within(aperture, 0.1, 1000)) &&
                   calibration.valid() && (aperture > 0 || calibration.vignettingModel.isEmpty());
        }
        bool operator==(const LensProfileChoice &other) const {
            return maker == other.maker && model == other.model && cropFactor == other.cropFactor &&
                   cameraCropFactor == other.cameraCropFactor && focalLength == other.focalLength &&
                   aperture == other.aperture && calibration == other.calibration;
        }
    };
    LensProfileChoice lensProfile;
    // No lens corrections (issue #18), the profile's or the sliders': for work on a photo already
    // shown with them. Defringe isn't one: it runs with the effects, which the shown photo never has.
    void clearLens() {
        for (const Control c : {LensDistortion, LensVignetting, LensVignettingMidpoint, FringeRedCyan, FringeBlueYellow})
            values[c] = 0;
        lensProfile = {};
    }
    // No straighten, flip, or perspective: for work on a photo already shown with them.
    void clearGeometry() {
        straighten = 0;
        flipHorizontal = flipVertical = false;
        perspectiveVertical = perspectiveHorizontal = 0;
    }
    QRect crop;  // Full-resolution pixels after rotation. An empty rectangle means the full photo.
    // The crop's locked aspect (issue #17), width to height after rotation, in lowest terms; empty
    // for a free crop. Kept with the crop so the tool reopens with it, and turned with the photo.
    QSize cropAspect;
    // The camera profile a RAW is developed through (issue #144), from the profile store: its id,
    // "<sha256>.dcp" or "<sha256>.icc" from the file's contents, and its name, kept so a profile
    // that has gone missing can still be named. An empty id develops through LibRaw's own matrix.
    struct CameraProfileChoice {
        QString id;
        QString name;
        bool isEmpty() const { return id.isEmpty(); }
        // The name follows from the id.
        bool operator==(const CameraProfileChoice &other) const { return id == other.id; }
    };
    CameraProfileChoice cameraProfile;
    // The creative look (issue #144, slice 4), a .cube table from the look store applied before the
    // adjustments: its id, "<sha256>.cube" from the file's contents, its name, kept so a missing
    // look can still be named, and how much of it, 1 to 100. An empty id is no look.
    struct LookChoice {
        QString id;
        QString name;
        int amount = 100;
        static constexpr int MinAmount = 1;
        static constexpr int MaxAmount = 100;
        bool isEmpty() const { return id.isEmpty(); }
        // The name follows from the id.
        bool operator==(const LookChoice &other) const {
            return id == other.id && (id.isEmpty() || amount == other.amount);
        }
    };
    LookChoice look;
    // Masks (issue #22): local adjustments through a gradient's weight, applied in order. Their
    // geometry is in the lens-corrected photo before its quarter turns, flips, straighten,
    // perspective, and crop, as fractions of its width and height, so a mask turns, flips, and crops
    // with the pixels and fits a photo of any size. See masks.h.
    // A mask's types and limits (issue #22), shared by its components and the mask.
    struct MaskBasics {
        enum Kind { Linear, Radial, Brush, Luminance, Color, Auto };
        // The local controls, each -100 to 100, added to the photo's own control (see masks.h).
        enum Local { LocalExposure, LocalContrast, LocalHighlights, LocalShadows, LocalTemperature, LocalTint,
                     LocalSaturation, LocalCount };
        static constexpr std::array<Control, LocalCount> localControls{Exposure, Contrast, Highlights, Shadows,
                                                                      Temperature, Tint, Saturation};
        static constexpr int MinLocal = -100;
        static constexpr int MaxLocal = 100;
        static constexpr int MaxName = 64;
        static constexpr int MaxId = 64;
        // Points may lie off the photo, up to a photo's width or height beyond each edge.
        static constexpr double MinCoordinate = -1;
        static constexpr double MaxCoordinate = 2;
        // Radii in half diagonals.
        static constexpr double MinRadius = 0.001;
        static constexpr double MaxRadius = 4;
        static constexpr int MaxFeather = 100;
        // Brush (slice 2): a stroke's radius in half diagonals, its flow, and the most points a
        // photo's strokes hold together, across all its masks, since every history step and snapshot
        // stores them all.
        static constexpr double MinBrushSize = 0.001;
        // Brush points are stored on this grid (fractions of the photo), see catalog.cpp.
        static constexpr double PointGrid = 1e5;
        static constexpr double MaxBrushSize = 1;
        static constexpr int MinFlow = 1;
        static constexpr int MaxFlow = 100;
        static constexpr int MaxBrushPoints = 20000;
        // Rendering splits a stroke's path into pieces no longer than its radius, each costing about
        // (3 radii)² pixels, so a photo's strokes are held to at most MaxBrushPieces pieces and
        // MaxBrushCoverage pieces times the size squared, whatever their points (review of #213).
        // Painting keeps points half a radius apart, about a piece each: the pieces limit leaves
        // 20,000 points of any brush ten times over for fast drags, and the coverage limit lets the
        // largest brush (0.25) paint 4,800 pieces, some 600 half diagonals of path, while holding
        // the work to about that of 20,000 points at 0.12. A hand-made recipe of long jumps at a
        // tiny brush, or of thousands of points under a huge one, is refused.
        static constexpr double MaxBrushPieces = 200000;
        static constexpr double MaxBrushCoverage = 300;
        // Range masks (slice 3) weigh each pixel by its own value in the photo developed without
        // masks (masks.h): Luminance by its CIE lightness L* (0 to 100), Color by its distance in
        // CIE Lab from the nearest sample. Smoothness and amount are 0 to 100.
        static constexpr int MaxRange = 100;
        static constexpr int MaxColorSamples = 5;
        // Lab bounds a sample may have: sRGB's colors lie well within them.
        static constexpr double MaxLabLightness = 100;
        static constexpr double MaxLabChroma = 128;
        // Automatic selections (issue #23): what a model found, kept as a coverage map of the
        // lens-corrected, unturned photo (8-bit, its long edge at most MaxCoverageEdge, the photo's
        // shape), so the mask renders, turns, and crops without the model, and the model that made it
        // (its id and the SHA-256 of its file, 64 lowercase hex digits). Every history step and
        // snapshot holds the maps, so a photo holds at most MaxAutoParts of them across its masks.
        static constexpr int MaxCoverageEdge = 512;
        static constexpr int MaxAutoParts = 4;
        static constexpr int MaxModelId = 64;
        // What a model selected: the subject (slice 1), the sky (slice 2), people (slice 3), or the
        // object in a box (slice 4). Any other is a later Photo Lab's.
        static bool validSelection(const QString &select) {
            return select == QLatin1String("subject") || select == QLatin1String("sky")
                   || select == QLatin1String("people") || select == QLatin1String("object");
        }
        // An object's box: left, top, right, bottom as fractions of the unturned photo, not empty.
        static bool validBox(const QRectF &box) {
            return std::isfinite(box.left()) && std::isfinite(box.top()) && std::isfinite(box.right()) &&
                   std::isfinite(box.bottom()) && box.left() >= 0 && box.top() >= 0 && box.right() <= 1 &&
                   box.bottom() <= 1 && box.left() < box.right() && box.top() < box.bottom();
        }
        static bool validModelId(const QString &id) {
            if (id.isEmpty() || id.size() > MaxModelId)
                return false;
            for (const QChar c : id)
                if (!(c.isLetterOrNumber() && c.unicode() < 128) && c != '-' && c != '_' && c != '.')
                    return false;
            return true;
        }
        static bool validSha256(const QString &hex) {
            if (hex.size() != 64)
                return false;
            for (const QChar c : hex)
                if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
                    return false;
            return true;
        }
        // The size of a coverage map for a photo of size: its shape, the long edge at most
        // MaxCoverageEdge and never more than the photo's, each side at least 1.
        static QSize coverageSize(QSize photo) {
            if (photo.isEmpty())
                return {};
            const int edge = std::max(photo.width(), photo.height());
            if (edge <= MaxCoverageEdge)
                return photo;
            const double scale = double(MaxCoverageEdge) / edge;
            return {std::max(1, int(std::lround(photo.width() * scale))),
                    std::max(1, int(std::lround(photo.height() * scale)))};
        }
        struct LabColor {
            double l = 50, a = 0, b = 0;
            bool valid() const {
                return l >= 0 && l <= MaxLabLightness && a >= -MaxLabChroma && a <= MaxLabChroma &&
                       b >= -MaxLabChroma && b <= MaxLabChroma;
            }
            bool operator==(const LabColor &other) const { return l == other.l && a == other.a && b == other.b; }
            bool operator!=(const LabColor &other) const { return !(*this == other); }
        };
        // A brush stroke: a path through points (as fractions of the photo, as the gradients'), the
        // brush's radius in half diagonals, its feather (0 a hard edge, 100 fading from the path), its
        // flow, and whether it paints or erases. Painting raises the weight toward 1 by the flow where
        // the brush covers; erasing lowers it toward 0.
        struct Stroke {
            std::vector<QPointF> points;
            double size = 0.05;
            int feather = 50;
            int flow = 100;
            bool erase = false;
            bool valid() const {
                if (points.empty() || points.size() > std::size_t(MaxBrushPoints) || !(size >= MinBrushSize) ||
                    !(size <= MaxBrushSize) || feather < 0 || feather > MaxFeather || flow < MinFlow ||
                    flow > MaxFlow)
                    return false;
                for (const QPointF p : points)
                    if (!(p.x() >= MinCoordinate && p.x() <= MaxCoordinate && p.y() >= MinCoordinate &&
                          p.y() <= MaxCoordinate))
                        return false;
                return true;
            }
            // The pieces rendering splits the path into, at most, for a photo of any shape: a step
            // of dx and dy (fractions of the photo) is at most 2 max(|dx|, |dy|) half diagonals.
            // Measured on the grid the catalog stores points on, so a photo within the limits in
            // memory is within them as stored and read back (review of #213).
            static double onGrid(double v) { return double(std::llround(v * PointGrid)) / PointGrid; }
            double pieces() const {
                double count = points.size() == 1 ? 1 : 0;
                for (std::size_t i = 1; i < points.size(); ++i) {
                    const double step = 2 * std::max(std::abs(onGrid(points[i].x()) - onGrid(points[i - 1].x())),
                                                     std::abs(onGrid(points[i].y()) - onGrid(points[i - 1].y())));
                    count += std::max(1.0, std::ceil(step / size));
                }
                return count;
            }
            bool operator==(const Stroke &other) const {
                return points == other.points && size == other.size && feather == other.feather &&
                       flow == other.flow && erase == other.erase;
            }
            bool operator!=(const Stroke &other) const { return !(*this == other); }
        };
    };
    // What a part of a mask selects: a linear or radial gradient, brush strokes, or a luminance or
    // color range, with its kind's own settings.
    struct MaskComponent : MaskBasics {
        Kind kind = Linear;
        // Linear: full effect up to the line through start, none past the line through end, both
        // across the direction from start to end, with a smooth fade between.
        QPointF start{0.5, 0.25};
        QPointF end{0.5, 0.75};
        // Radial: an ellipse about center, its radii in half diagonals of the photo, turned clockwise
        // by angle degrees (-180 to 180). Feather 0 is a hard edge; 100 fades from the center.
        QPointF center{0.5, 0.5};
        double radiusX = 0.4;
        double radiusY = 0.3;
        double angle = 0;
        int feather = 50;
        // Brush: its strokes in the order painted; none paints nothing.
        std::vector<Stroke> strokes;
        // Luminance: full weight for L* from low to high, falling smoothly to 0 over lowSmoothness
        // below low and highSmoothness above high (0 a hard edge).
        int low = 50;
        int high = 100;
        int lowSmoothness = 25;
        int highSmoothness = 25;
        // Color: the sampled colors (none selects nothing), and how far around them it reaches.
        std::vector<LabColor> samples;
        int amount = 50;
        // Auto: what was selected ("subject", "sky", "people" or "object"), the map, Format_Grayscale8
        // with 255 full weight, and the model's id and file hash (for an object, MobileSAM's encoder's);
        // an object's box, as the user drew it (validBox), and no box for the others.
        QString select = QStringLiteral("subject");
        QImage coverage;
        QString model;
        QString modelSha256;
        QRectF box;
        int brushPoints() const {
            int count = 0;
            for (const auto &stroke : strokes)
                count += int(stroke.points.size());
            return count;
        }
        // The rendering work its strokes take: pieces, and pieces times the radius squared.
        std::pair<double, double> brushWork() const {
            double pieces = 0, coverage = 0;
            for (const auto &stroke : strokes) {
                const double n = stroke.pieces();
                pieces += n;
                coverage += n * stroke.size * stroke.size;
            }
            return {pieces, coverage};
        }
        bool valid() const {
            const auto within = [](double v, double from, double to) { return v >= from && v <= to; };
            const auto point = [&](QPointF p) {
                return within(p.x(), MinCoordinate, MaxCoordinate) && within(p.y(), MinCoordinate, MaxCoordinate);
            };
            if (kind == Linear)
                return point(start) && point(end) && std::hypot(end.x() - start.x(), end.y() - start.y()) >= 1e-4;
            if (kind == Luminance)
                return within(low, 0, MaxRange) && within(high, low, MaxRange) &&
                       within(lowSmoothness, 0, MaxRange) && within(highSmoothness, 0, MaxRange);
            if (kind == Color) {
                if (samples.size() > std::size_t(MaxColorSamples) || !within(amount, 0, MaxRange))
                    return false;
                return std::all_of(samples.begin(), samples.end(), [](const LabColor &c) { return c.valid(); });
            }
            if (kind == Auto)
                return validSelection(select) && validModelId(model) && validSha256(modelSha256) &&
                       (select == QLatin1String("object") ? validBox(box) : box.isNull()) &&
                       coverage.format() == QImage::Format_Grayscale8 && !coverage.isNull() &&
                       std::max(coverage.width(), coverage.height()) <= MaxCoverageEdge;
            if (kind == Brush) {
                for (const auto &stroke : strokes)
                    if (!stroke.valid())
                        return false;
                const auto [pieces, coverage] = brushWork();
                return brushPoints() <= MaxBrushPoints && pieces <= MaxBrushPieces && coverage <= MaxBrushCoverage;
            }
            return kind == Radial && point(center) && within(radiusX, MinRadius, MaxRadius) &&
                   within(radiusY, MinRadius, MaxRadius) && within(angle, -180, 180) && feather >= 0 &&
                   feather <= MaxFeather;
        }
        // Only the kind's own settings count.
        bool operator==(const MaskComponent &other) const {
            if (kind != other.kind)
                return false;
            if (kind == Brush)
                return strokes == other.strokes;
            if (kind == Luminance)
                return low == other.low && high == other.high && lowSmoothness == other.lowSmoothness &&
                       highSmoothness == other.highSmoothness;
            if (kind == Color)
                return samples == other.samples && amount == other.amount;
            if (kind == Auto)
                return select == other.select && model == other.model && modelSha256 == other.modelSha256 &&
                       box == other.box && coverage == other.coverage;
            return kind == Linear ? start == other.start && end == other.end
                                  : center == other.center && radiusX == other.radiusX && radiusY == other.radiusY &&
                                        angle == other.angle && feather == other.feather;
        }
        bool operator!=(const MaskComponent &other) const { return !(*this == other); }
    };
    // A mask: its parts combined in order (slice 4), then inverted if invert, carrying local
    // adjustments. Its first part is the mask's own component (the fields it inherits), with
    // partInvert; the rest are moreParts, each added (a + b - ab), subtracted (a(1 - b)), or
    // intersected (ab), with its own invert before combining.
    struct Mask : MaskComponent {
        using Component = MaskComponent;
        enum Mode { Add, Subtract, Intersect };
        static constexpr int MaxParts = 8;
        struct Part {
            Mode mode = Add;
            bool invert = false;
            Component component;
            bool operator==(const Part &other) const {
                return mode == other.mode && invert == other.invert && component == other.component;
            }
            bool operator!=(const Part &other) const { return !(*this == other); }
        };
        QString id;    // Unique within the photo's masks: letters, digits, '-' and '_'.
        QString name;  // Shown in the list: trimmed, 1 to MaxName characters, no control characters.
        bool invert = false;
        // The first part's own invert, before combining; the mask's invert applies after.
        bool partInvert = false;
        // The parts after the first, in order.
        std::vector<Part> moreParts;
        int partCount() const { return 1 + int(moreParts.size()); }
        const Component &component(int part) const { return part == 0 ? *this : moreParts[std::size_t(part - 1)].component; }
        Component &component(int part) { return part == 0 ? *this : moreParts[std::size_t(part - 1)].component; }
        bool partInverted(int part) const { return part == 0 ? partInvert : moreParts[std::size_t(part - 1)].invert; }
        Mode partMode(int part) const { return part == 0 ? Add : moreParts[std::size_t(part - 1)].mode; }
        // Whether it needs mask version 2 to store: more than one part, or a part inverted.
        bool combined() const { return !moreParts.empty() || partInvert; }
        // A mask down to one part takes that part's invert as its own (review of #215): the same
        // weight, and nothing left that only version 2 can store or the Masks tab can't show.
        void foldSinglePart() {
            if (moreParts.empty() && partInvert) {
                invert = !invert;
                partInvert = false;
            }
        }
        // Its parts that are automatic selections (coverage maps).
        int autoParts() const {
            int count = 0;
            for (int p = 0; p < partCount(); ++p)
                count += component(p).kind == Auto;
            return count;
        }
        // Every part's brush points and work together.
        int brushPoints() const {
            int count = 0;
            for (int p = 0; p < partCount(); ++p)
                count += component(p).brushPoints();
            return count;
        }
        std::pair<double, double> brushWork() const {
            double pieces = 0, coverage = 0;
            for (int p = 0; p < partCount(); ++p) {
                const auto [n, c] = component(p).brushWork();
                pieces += n;
                coverage += c;
            }
            return {pieces, coverage};
        }
        std::array<int, LocalCount> local{};
        bool hasLocal() const {
            for (const int v : local)
                if (v)
                    return true;
            return false;
        }
        static bool validId(const QString &id) {
            if (id.isEmpty() || id.size() > MaxId)
                return false;
            for (const QChar c : id)
                if (!(c.isLetterOrNumber() && c.unicode() < 128) && c != '-' && c != '_')
                    return false;
            return true;
        }
        static bool validName(const QString &name) {
            if (name.isEmpty() || name.size() > MaxName || name != name.trimmed())
                return false;
            for (const QChar c : name)
                if (c.category() == QChar::Other_Control)
                    return false;
            return true;
        }
        bool valid() const {
            for (const int v : local)
                if (v < MinLocal || v > MaxLocal)
                    return false;
            if (!validId(id) || !validName(name) || partCount() > MaxParts)
                return false;
            for (int p = 0; p < partCount(); ++p)
                if (!component(p).valid())
                    return false;
            const auto [pieces, coverage] = brushWork();
            return brushPoints() <= MaxBrushPoints && pieces <= MaxBrushPieces && coverage <= MaxBrushCoverage;
        }
        bool operator==(const Mask &other) const {
            return id == other.id && name == other.name && invert == other.invert && local == other.local &&
                   partInvert == other.partInvert && moreParts == other.moreParts &&
                   static_cast<const Component &>(*this) == static_cast<const Component &>(other);
        }
        bool operator!=(const Mask &other) const { return !(*this == other); }
    };
    static constexpr int MaxMasks = 16;
    std::vector<Mask> masks;
    // The brush points of every mask together, at most Mask::MaxBrushPoints, and their work, within
    // Mask::MaxBrushPieces and Mask::MaxBrushCoverage.
    int brushPoints() const {
        int count = 0;
        for (const auto &mask : masks)
            count += mask.brushPoints();
        return count;
    }
    bool brushWithinLimits() const {
        double pieces = 0, coverage = 0;
        for (const auto &mask : masks) {
            const auto [p, c] = mask.brushWork();
            pieces += p;
            coverage += c;
        }
        return brushPoints() <= Mask::MaxBrushPoints && pieces <= Mask::MaxBrushPieces &&
               coverage <= Mask::MaxBrushCoverage && autoParts() <= Mask::MaxAutoParts;
    }
    // The coverage maps of every mask together, at most Mask::MaxAutoParts (checked with the brush's
    // limits, as both bound what every history step stores).
    int autoParts() const {
        int count = 0;
        for (const auto &mask : masks)
            count += mask.autoParts();
        return count;
    }
    // Masks from a newer Photo Lab (a newer version or an unknown component): the recipe's "masks"
    // value as compact JSON, kept and written back as it was, never rendered or edited; masks is
    // then empty. Empty when the recipe has none or this build reads them.
    QString unknownMasks;
    bool hasUnknownMasks() const { return !unknownMasks.isEmpty(); }

    // Retouching (issue #24): heal and clone spots, applied in order after the lens corrections and
    // before the tone (see retouch.h). A spot covers a circle about target and takes its pixels from
    // the circle as far about source, both fractions of the lens-corrected photo before the quarter
    // turns and geometry, as the masks' points; its size is the circle's radius in half diagonals, as
    // the brush's. Clone copies the source with a feathered edge; heal copies its texture and corrects
    // its color and brightness to the target's surroundings at the edge. Feather 0 is a hard edge,
    // 100 fading from the center; opacity 0 to 100.
    struct Spot {
        // Heal and clone (slice 1) take a source; red eye and pet eye (slice 3) correct the pupil
        // within their circle and have none.
        enum Type { Heal, Clone, RedEye, PetEye };
        Type type = Heal;
        QPointF target{0.5, 0.5};
        // Heal and clone only.
        QPointF source{0.5, 0.5};
        double size = 0.02;
        int feather = 50;
        int opacity = 100;
        // Red and pet eye: the pupil's radius, a percentage of the circle's.
        int pupil = 80;
        // Red eye: how dark the pupil becomes, 0 (its own green and blue) to 100.
        int darken = 50;
        // Pet eye: a small highlight added in the pupil.
        bool catchlight = false;
        // Rendering costs a spot's area: the largest spot covers about 1.2% of a 3:2 photo.
        static constexpr double MinSize = 0.001;
        static constexpr double MaxSize = 0.1;
        static constexpr int MaxFeather = 100;
        static constexpr int MaxOpacity = 100;
        static constexpr int MinPupil = 10;
        static constexpr int MaxPupil = 100;
        static constexpr int MaxDarken = 100;
        static bool onPhoto(QPointF p) { return p.x() >= 0 && p.x() <= 1 && p.y() >= 0 && p.y() <= 1; }
        bool hasSource() const { return type == Heal || type == Clone; }
        bool isEye() const { return type == RedEye || type == PetEye; }
        bool valid() const {
            if (!onPhoto(target) || !(size >= MinSize) || !(size <= MaxSize))
                return false;
            if (hasSource())
                return onPhoto(source) && feather >= 0 && feather <= MaxFeather && opacity >= 0 &&
                       opacity <= MaxOpacity;
            if (type == RedEye)
                return pupil >= MinPupil && pupil <= MaxPupil && darken >= 0 && darken <= MaxDarken;
            return type == PetEye && pupil >= MinPupil && pupil <= MaxPupil;
        }
        // Only the fields the type uses, which are all a recipe stores of it.
        bool operator==(const Spot &other) const {
            if (type != other.type || target != other.target || size != other.size)
                return false;
            switch (type) {
            case Heal:
            case Clone:
                return source == other.source && feather == other.feather && opacity == other.opacity;
            case RedEye:
                return pupil == other.pupil && darken == other.darken;
            case PetEye:
                return pupil == other.pupil && catchlight == other.catchlight;
            }
            return false;
        }
        bool operator!=(const Spot &other) const { return !(*this == other); }
    };
    // Every history step and snapshot stores them all.
    static constexpr int MaxSpots = 500;
    std::vector<Spot> spots;
    // Retouching from a newer Photo Lab (a newer version or a spot type this build doesn't know): the
    // recipe's "retouch" value as compact JSON, kept and written back as it was, never rendered or
    // edited; spots is then empty. As unknownMasks.
    QString unknownRetouch;
    bool hasUnknownRetouch() const { return !unknownRetouch.isEmpty(); }

    // Lens blur (issue #25): a depth map a model made of the lens-corrected, unturned photo (8-bit,
    // the nearest 255, its long edge at most Mask::MaxCoverageEdge, the photo's shape) and the model
    // that made it, and how to blur by it (lensblur.h): Amount, the Focus depth (0 farthest, 100
    // nearest), the in-focus Range around it, and the Transition over which the blur grows. Present
    // only once a map is made; one photo's map, so never in presets or pasted.
    struct LensBlur {
        static constexpr int MaxValue = 100;
        int amount = 50;
        int focus = 100;
        int range = 10;
        int transition = 30;
        QImage map;
        QString model;
        QString modelSha256;
        // The brushes that refine it (slice 2), brush components in the masks' coordinates: Focus keeps
        // what it paints sharp, Blur blurs it fully (lensblur.h). Their points and work together are
        // within the brush masks' limits.
        static MaskComponent brush() {
            MaskComponent component;
            component.kind = Mask::Brush;
            return component;
        }
        MaskComponent focusBrush = brush();
        MaskComponent blurBrush = brush();
        bool brushed() const { return !focusBrush.strokes.empty() || !blurBrush.strokes.empty(); }
        bool present() const { return !map.isNull(); }
        bool active() const { return present() && amount > 0; }
        bool valid() const {
            const auto within = [](int v) { return v >= 0 && v <= MaxValue; };
            if (!present())
                return *this == LensBlur{};
            if (focusBrush.kind != Mask::Brush || blurBrush.kind != Mask::Brush || !focusBrush.valid() ||
                !blurBrush.valid())
                return false;
            const auto [focusPieces, focusCoverage] = focusBrush.brushWork();
            const auto [blurPieces, blurCoverage] = blurBrush.brushWork();
            if (focusBrush.brushPoints() + blurBrush.brushPoints() > Mask::MaxBrushPoints ||
                focusPieces + blurPieces > Mask::MaxBrushPieces || focusCoverage + blurCoverage > Mask::MaxBrushCoverage)
                return false;
            return within(amount) && within(focus) && within(range) && within(transition) &&
                   map.format() == QImage::Format_Grayscale8 &&
                   std::max(map.width(), map.height()) <= Mask::MaxCoverageEdge && Mask::validModelId(model) &&
                   Mask::validSha256(modelSha256);
        }
        bool operator==(const LensBlur &other) const {
            return amount == other.amount && focus == other.focus && range == other.range &&
                   transition == other.transition && map == other.map && model == other.model &&
                   modelSha256 == other.modelSha256 && focusBrush.strokes == other.focusBrush.strokes &&
                   blurBrush.strokes == other.blurBrush.strokes;
        }
        bool operator!=(const LensBlur &other) const { return !(*this == other); }
    };
    LensBlur lensBlur;
    static constexpr int MaxAspectTerm = 100000;
    static bool validAspect(QSize aspect) {
        return aspect.isEmpty() ? aspect == QSize() || aspect == QSize(0, 0)
                                : aspect.width() <= MaxAspectTerm && aspect.height() <= MaxAspectTerm;
    }
    // An aspect in lowest terms, or empty for anything not positive.
    static QSize reducedAspect(int width, int height) {
        if (width <= 0 || height <= 0)
            return {};
        int a = width, b = height;
        while (b) {
            const int t = a % b;
            a = b;
            b = t;
        }
        return {width / a, height / a};
    }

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
        return values == other.values && sampledColors == other.sampledColors && rotation == other.rotation &&
               straighten == other.straighten && flipHorizontal == other.flipHorizontal &&
               flipVertical == other.flipVertical && perspectiveVertical == other.perspectiveVertical &&
               perspectiveHorizontal == other.perspectiveHorizontal &&
               crop == other.crop && (cropAspect.isEmpty() ? other.cropAspect.isEmpty() : cropAspect == other.cropAspect) &&
               cameraProfile == other.cameraProfile && look == other.look && lensProfile == other.lensProfile &&
               masks == other.masks && unknownMasks == other.unknownMasks && spots == other.spots &&
               unknownRetouch == other.unknownRetouch && lensBlur == other.lensBlur;
    }
};

// Develop and Color controls rebuild the base image; effects and detail run on the developed, cropped
// image. Color holds the color mixer (issue #14), on its own tab; Detail (issue #19) is on its own too.
// Lens (issue #18) is last in the table and shows under the Develop tab. Its corrections rebuild the
// base like Develop; its defringe controls run with the effects, so they don't. Calibration (issue
// #237) comes after it, so no earlier control's number moves; it shows under the Develop tab and
// rebuilds the base.
enum class AdjustmentGroup { Develop, Color, Effects, Detail, Lens, Calibration };

struct AdjustmentDescriptor {
    Adjustments::Control control;
    const char *key;      // Stored in catalogs. Never change an existing key.
    const char *flag;     // Command line option.
    const char *label;    // English slider label, shown as is.
    int minimum;          // Slider units.
    int maximum;
    int cliScale;         // Slider units per command line unit (100 turns EV into hundredths).
    const char *cliUnit;  // Placeholder shown in `photolab --help`.
    AdjustmentGroup group;
    double cliOffset = 0;  // The command line value at slider 0: slider = (value - cliOffset) * cliScale.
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
    {Adjustments::RedGray, "redGray", "--red-gray", QT_TR_NOOP("Red gray"), -100, 100, 1, "N",
     AdjustmentGroup::Color},
    {Adjustments::OrangeGray, "orangeGray", "--orange-gray", QT_TR_NOOP("Orange gray"), -100, 100, 1, "N",
     AdjustmentGroup::Color},
    {Adjustments::YellowGray, "yellowGray", "--yellow-gray", QT_TR_NOOP("Yellow gray"), -100, 100, 1, "N",
     AdjustmentGroup::Color},
    {Adjustments::GreenGray, "greenGray", "--green-gray", QT_TR_NOOP("Green gray"), -100, 100, 1, "N",
     AdjustmentGroup::Color},
    {Adjustments::AquaGray, "aquaGray", "--aqua-gray", QT_TR_NOOP("Aqua gray"), -100, 100, 1, "N",
     AdjustmentGroup::Color},
    {Adjustments::BlueGray, "blueGray", "--blue-gray", QT_TR_NOOP("Blue gray"), -100, 100, 1, "N",
     AdjustmentGroup::Color},
    {Adjustments::PurpleGray, "purpleGray", "--purple-gray", QT_TR_NOOP("Purple gray"), -100, 100, 1, "N",
     AdjustmentGroup::Color},
    {Adjustments::MagentaGray, "magentaGray", "--magenta-gray", QT_TR_NOOP("Magenta gray"), -100, 100, 1, "N",
     AdjustmentGroup::Color},
    {Adjustments::Monochrome, "monochrome", "--monochrome", QT_TR_NOOP("Black and white"), 0, 1, 1, "0|1",
     AdjustmentGroup::Color},
    {Adjustments::ShadowHue, "shadowHue", "--shadow-hue", QT_TR_NOOP("Shadows hue"), 0, 359, 1, "DEGREES",
     AdjustmentGroup::Color},
    {Adjustments::ShadowSaturation, "shadowSaturation", "--shadow-saturation", QT_TR_NOOP("Shadows saturation"), 0, 100, 1,
     "N", AdjustmentGroup::Color},
    {Adjustments::ShadowLuminance, "shadowLuminance", "--shadow-luminance", QT_TR_NOOP("Shadows luminance"), -100, 100, 1,
     "N", AdjustmentGroup::Color},
    {Adjustments::MidtoneHue, "midtoneHue", "--midtone-hue", QT_TR_NOOP("Midtones hue"), 0, 359, 1, "DEGREES",
     AdjustmentGroup::Color},
    {Adjustments::MidtoneSaturation, "midtoneSaturation", "--midtone-saturation", QT_TR_NOOP("Midtones saturation"), 0, 100, 1,
     "N", AdjustmentGroup::Color},
    {Adjustments::MidtoneLuminance, "midtoneLuminance", "--midtone-luminance", QT_TR_NOOP("Midtones luminance"), -100, 100, 1,
     "N", AdjustmentGroup::Color},
    {Adjustments::HighlightHue, "highlightHue", "--highlight-hue", QT_TR_NOOP("Highlights hue"), 0, 359, 1, "DEGREES",
     AdjustmentGroup::Color},
    {Adjustments::HighlightSaturation, "highlightSaturation", "--highlight-saturation", QT_TR_NOOP("Highlights saturation"), 0, 100, 1,
     "N", AdjustmentGroup::Color},
    {Adjustments::HighlightLuminance, "highlightLuminance", "--highlight-luminance", QT_TR_NOOP("Highlights luminance"), -100, 100, 1,
     "N", AdjustmentGroup::Color},
    {Adjustments::GradingBlending, "gradingBlending", "--grading-blending", QT_TR_NOOP("Blending"), -100, 100, 1, "N",
     AdjustmentGroup::Color},
    {Adjustments::GradingBalance, "gradingBalance", "--grading-balance", QT_TR_NOOP("Balance"), -100, 100, 1, "N",
     AdjustmentGroup::Color},
    {Adjustments::Texture, "texture", "--texture", QT_TR_NOOP("Texture"), -100, 100, 1, "N", AdjustmentGroup::Effects},
    {Adjustments::Clarity, "clarity", "--clarity", QT_TR_NOOP("Clarity"), -100, 100, 1, "N", AdjustmentGroup::Effects},
    {Adjustments::Dehaze, "dehaze", "--dehaze", QT_TR_NOOP("Dehaze"), -100, 100, 1, "N", AdjustmentGroup::Effects},
    {Adjustments::Vignette, "vignette", "--vignette", QT_TR_NOOP("Vignette"), -100, 100, 1, "N", AdjustmentGroup::Effects},
    {Adjustments::Grain, "grain", "--grain", QT_TR_NOOP("Grain"), 0, 100, 1, "N", AdjustmentGroup::Effects},
    {Adjustments::Glow, "glow", "--glow", QT_TR_NOOP("Glow"), 0, 100, 1, "N", AdjustmentGroup::Effects},
    // A menu, not a slider; the command line takes the style's name (see glowStyleNames).
    {Adjustments::GlowStyle, "glowStyle", "--glow-style", QT_TR_NOOP("Glow style"), 0, Adjustments::GlowStyles - 1, 1,
     "glow|bloom|halation|diffusion", AdjustmentGroup::Effects},
    {Adjustments::GlowSpread, "glowSpread", "--glow-spread", QT_TR_NOOP("Glow spread"), -100, 100, 1, "N",
     AdjustmentGroup::Effects},
    {Adjustments::GlowWarmth, "glowWarmth", "--glow-warmth", QT_TR_NOOP("Glow warmth"), -100, 100, 1, "N",
     AdjustmentGroup::Effects},
    {Adjustments::GrainSize, "grainSize", "--grain-size", QT_TR_NOOP("Grain size"), -100, 100, 1, "N",
     AdjustmentGroup::Effects},
    {Adjustments::GrainRoughness, "grainRoughness", "--grain-roughness", QT_TR_NOOP("Grain roughness"), -100, 100, 1, "N",
     AdjustmentGroup::Effects},
    {Adjustments::VignetteMidpoint, "vignetteMidpoint", "--vignette-midpoint", QT_TR_NOOP("Vignette midpoint"), -100, 100,
     1, "N", AdjustmentGroup::Effects},
    {Adjustments::VignetteRoundness, "vignetteRoundness", "--vignette-roundness", QT_TR_NOOP("Vignette roundness"), -100,
     100, 1, "N", AdjustmentGroup::Effects},
    {Adjustments::VignetteFeather, "vignetteFeather", "--vignette-feather", QT_TR_NOOP("Vignette feather"), -100, 100, 1,
     "N", AdjustmentGroup::Effects},
    {Adjustments::SharpenAmount, "sharpenAmount", "--sharpen-amount", QT_TR_NOOP("Sharpening"), 0, 150, 1, "N",
     AdjustmentGroup::Detail},
    // 0.5 to 3.0 px, stored as tenths from 1.0 px (see sharpenRadiusPixels).
    {Adjustments::SharpenRadius, "sharpenRadius", "--sharpen-radius", QT_TR_NOOP("Radius"), -5, 20, 10, "PIXELS",
     AdjustmentGroup::Detail, 1.0},
    {Adjustments::SharpenMasking, "sharpenMasking", "--sharpen-masking", QT_TR_NOOP("Masking"), 0, 100, 1, "N",
     AdjustmentGroup::Detail},
    {Adjustments::NoiseReduction, "noiseReduction", "--noise-reduction", QT_TR_NOOP("Noise reduction"), 0, 100, 1, "N",
     AdjustmentGroup::Detail},
    {Adjustments::ColorNoiseReduction, "colorNoiseReduction", "--color-noise-reduction",
     QT_TR_NOOP("Color noise reduction"), 0, 100, 1, "N", AdjustmentGroup::Detail},
    {Adjustments::LensDistortion, "lensDistortion", "--lens-distortion", QT_TR_NOOP("Distortion"), -100, 100, 1, "N",
     AdjustmentGroup::Lens},
    {Adjustments::LensVignetting, "lensVignetting", "--lens-vignetting", QT_TR_NOOP("Lens vignetting"), -100, 100, 1,
     "N", AdjustmentGroup::Lens},
    {Adjustments::LensVignettingMidpoint, "lensVignettingMidpoint", "--lens-vignetting-midpoint",
     QT_TR_NOOP("Vignetting midpoint"), 0, 100, 1, "N", AdjustmentGroup::Lens},
    {Adjustments::FringeRedCyan, "fringeRedCyan", "--fringe-red-cyan", QT_TR_NOOP("Red/cyan fringe"), -100, 100, 1,
     "N", AdjustmentGroup::Lens},
    {Adjustments::FringeBlueYellow, "fringeBlueYellow", "--fringe-blue-yellow", QT_TR_NOOP("Blue/yellow fringe"), -100,
     100, 1, "N", AdjustmentGroup::Lens},
    {Adjustments::DefringePurple, "defringePurple", "--defringe-purple", QT_TR_NOOP("Defringe purple"), 0, 100, 1, "N",
     AdjustmentGroup::Lens},
    {Adjustments::DefringePurpleHue, "defringePurpleHue", "--defringe-purple-hue", QT_TR_NOOP("Purple fringe hue"), -100,
     100, 1, "N", AdjustmentGroup::Lens},
    {Adjustments::DefringeGreen, "defringeGreen", "--defringe-green", QT_TR_NOOP("Defringe green"), 0, 100, 1, "N",
     AdjustmentGroup::Lens},
    {Adjustments::DefringeGreenHue, "defringeGreenHue", "--defringe-green-hue", QT_TR_NOOP("Green fringe hue"), -100, 100,
     1, "N", AdjustmentGroup::Lens},
    {Adjustments::ShadowTint, "shadowTint", "--shadow-tint", QT_TR_NOOP("Shadows tint"), -100, 100, 1, "N",
     AdjustmentGroup::Calibration},
    {Adjustments::RedPrimaryHue, "redPrimaryHue", "--red-primary-hue", QT_TR_NOOP("Red primary hue"), -100, 100, 1, "N",
     AdjustmentGroup::Calibration},
    {Adjustments::RedPrimarySaturation, "redPrimarySaturation", "--red-primary-saturation",
     QT_TR_NOOP("Red primary saturation"), -100, 100, 1, "N", AdjustmentGroup::Calibration},
    {Adjustments::GreenPrimaryHue, "greenPrimaryHue", "--green-primary-hue", QT_TR_NOOP("Green primary hue"), -100, 100,
     1, "N", AdjustmentGroup::Calibration},
    {Adjustments::GreenPrimarySaturation, "greenPrimarySaturation", "--green-primary-saturation",
     QT_TR_NOOP("Green primary saturation"), -100, 100, 1, "N", AdjustmentGroup::Calibration},
    {Adjustments::BluePrimaryHue, "bluePrimaryHue", "--blue-primary-hue", QT_TR_NOOP("Blue primary hue"), -100, 100, 1,
     "N", AdjustmentGroup::Calibration},
    {Adjustments::BluePrimarySaturation, "bluePrimarySaturation", "--blue-primary-saturation",
     QT_TR_NOOP("Blue primary saturation"), -100, 100, 1, "N", AdjustmentGroup::Calibration},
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
constexpr int firstDetailControl() { return firstControl(AdjustmentGroup::Detail); }
constexpr int firstLensControl() { return firstControl(AdjustmentGroup::Lens); }
constexpr int firstCalibrationControl() { return firstControl(AdjustmentGroup::Calibration); }

namespace adjustment_detail {
constexpr bool tableMatchesEnum() {
    for (std::size_t i = 0; i < adjustmentTable.size(); ++i) {
        const auto &row = adjustmentTable[i];
        if (row.control != Adjustments::Control(i) || row.minimum > 0 || row.maximum <= 0 ||
            row.minimum >= row.maximum || row.cliScale <= 0)
            return false;
        // Develop controls come first, then Color, the effects, Detail, Lens, and Calibration, so each
        // group is one run.
        if (i > 0 && row.group < adjustmentTable[i - 1].group)
            return false;
    }
    return true;
}
}  // namespace adjustment_detail

static_assert(Adjustments::mixerControl(Adjustments::MixerGray, Adjustments::MixerRanges - 1) ==
                  Adjustments::MagentaGray,
              "The mixer controls run property by property, range by range");
static_assert(Adjustments::gradingControl(Adjustments::HighlightZone, 2) == Adjustments::HighlightLuminance,
              "The grading controls run zone by zone");
static_assert(Adjustments::Monochrome == Adjustments::MagentaGray + 1, "The editor finds the gray levels before Black and white");
static_assert(Adjustments::GlowStyle == Adjustments::Glow + 1 && Adjustments::GrainSize == Adjustments::GlowWarmth + 1,
              "Glow's style, spread, and warmth follow Glow, then the grain's and vignette's refinements");
static_assert(Adjustments::VignetteFeather + 1 == firstDetailControl(), "The vignette's refinements are the last effects");
static_assert(Adjustments::ShadowTint == firstCalibrationControl() &&
                  Adjustments::primaryControl(Adjustments::Primaries - 1, true) == Adjustments::BluePrimarySaturation &&
                  Adjustments::BluePrimarySaturation + 1 == Adjustments::Count,
              "Calibration is last: Shadows tint, then each primary's hue and saturation");
// The Effects tab's controls in the panel's order: each refinement right under the control it refines
// (issue #21). The command line, catalog, and paste keep the table's order.
inline constexpr std::array<Adjustments::Control, Adjustments::VignetteFeather + 1 - Adjustments::Texture> effectPanelOrder{
    Adjustments::Texture, Adjustments::Clarity, Adjustments::Dehaze,
    Adjustments::Vignette, Adjustments::VignetteMidpoint, Adjustments::VignetteRoundness, Adjustments::VignetteFeather,
    Adjustments::Grain, Adjustments::GrainSize, Adjustments::GrainRoughness,
    Adjustments::Glow, Adjustments::GlowStyle, Adjustments::GlowSpread, Adjustments::GlowWarmth};
namespace adjustment_detail {
constexpr bool panelOrderHasEachEffectOnce() {
    for (int control = firstEffectControl(); control < firstDetailControl(); ++control) {
        int found = 0;
        for (const auto listed : effectPanelOrder)
            found += listed == control;
        if (found != 1)
            return false;
    }
    return int(effectPanelOrder.size()) == firstDetailControl() - firstEffectControl();
}
}  // namespace adjustment_detail
static_assert(adjustment_detail::panelOrderHasEachEffectOnce(), "effectPanelOrder lists every effect once");
static_assert(adjustment_detail::tableMatchesEnum(),
              "adjustmentTable rows must follow Adjustments::Control, with valid ranges, develop, color, then effects");

inline int Adjustments::minimum(Control control) { return adjustmentTable[control].minimum; }
// Whether a change to the control develops the base image again, or only the effects on it.
constexpr bool rebuildsBase(Adjustments::Control control) {
    const auto group = adjustmentTable[control].group;
    return group < AdjustmentGroup::Effects || (group == AdjustmentGroup::Lens && control < Adjustments::DefringePurple) ||
           group == AdjustmentGroup::Calibration;
}
inline int Adjustments::maximum(Control control) { return adjustmentTable[control].maximum; }
