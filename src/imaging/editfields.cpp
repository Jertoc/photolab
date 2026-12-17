#include "editfields.h"

#include "develop.h"

#include <QtGlobal>
#include <algorithm>
#include <cmath>
#include <tuple>

namespace editfields {
namespace {
QStringList keysWhere(bool (*keep)(const AdjustmentDescriptor &)) {
    QStringList keys;
    for (const auto &row : adjustmentTable)
        if (keep(row))
            keys << QLatin1String(row.key);
    return keys;
}

QStringList controlKeys(std::initializer_list<Adjustments::Control> controls) {
    QStringList keys;
    for (const auto control : controls)
        keys << QLatin1String(adjustmentTable[control].key);
    return keys;
}

QStringList controlRange(Adjustments::Control first, Adjustments::Control last) {
    QStringList keys;
    for (int c = first; c <= last; ++c)
        keys << QLatin1String(adjustmentTable[c].key);
    return keys;
}

// The crop turned a quarter turn clockwise with the photo, in the turned photo's pixels, as Rotate does.
QRect turnedClockwise(const QRect &crop, QSize rotated) {
    return QRect(rotated.height() - crop.y() - crop.height(), crop.x(), crop.height(), crop.width());
}
}  // namespace

QRect fitAspect(const QRect &crop, QSize aspect, QSize bounds) {
    const QRect inside = crop.intersected(QRect(QPoint(0, 0), bounds));
    if (aspect.isEmpty() || inside.isEmpty())
        return crop;
    // Whole pixels can only come near a ratio: a crop whose one side is the other's at the ratio,
    // rounded, already has it and is kept. A fitted crop always is, so fitting twice changes nothing.
    const qint64 aw = aspect.width(), ah = aspect.height();
    // In 64 bits throughout: a side times a term of up to 100000 passes 2^31.
    const auto nearest = [](qint64 numerator, qint64 denominator) {
        return (2 * numerator + denominator) / (2 * denominator);
    };
    const qint64 w = inside.width(), h = inside.height();
    if (nearest(w * ah, aw) == h || nearest(h * aw, ah) == w)
        return inside;
    // Otherwise the largest rectangle of the aspect inside it, centered; each side is at most the
    // crop's, so it fits an int again.
    int width = inside.width(), height = inside.height();
    if (w * ah > h * aw)
        width = int(std::max<qint64>(1, nearest(h * aw, ah)));
    else
        height = int(std::max<qint64>(1, nearest(w * ah, aw)));
    return QRect(inside.x() + (inside.width() - width) / 2, inside.y() + (inside.height() - height) / 2, width, height);
}

QStringList all() {
    QStringList fields = keysWhere([](const AdjustmentDescriptor &) { return true; });
    fields << "curves" << "sampledColors" << "rotation" << "straighten" << "flipHorizontal" << "flipVertical"
           << "perspectiveVertical" << "perspectiveHorizontal" << "crop"
           << "cropAspect" << "cameraProfile" << "look" << "lensProfile" << "masks" << "retouch";
    return fields;
}

const QList<Group> &groups() {
    static const QList<Group> list{
        {"tone", QT_TR_NOOP("Tone"),
         controlKeys({Adjustments::Exposure, Adjustments::Contrast, Adjustments::Highlights, Adjustments::Shadows,
                      Adjustments::Whites, Adjustments::Blacks})},
        {"curves", QT_TR_NOOP("Curves"), {"curves"}},
        {"whiteBalance", QT_TR_NOOP("White balance"), controlKeys({Adjustments::Temperature, Adjustments::Tint})},
        {"color", QT_TR_NOOP("Color"), controlKeys({Adjustments::Saturation, Adjustments::Vibrance, Adjustments::Warmth})},
        {"colorMixer", QT_TR_NOOP("Color mixer"), controlRange(Adjustments::RedHue, Adjustments::MagentaLuminance)},
        {"sampledColors", QT_TR_NOOP("Sampled colors"), {"sampledColors"}},
        {"blackAndWhite", QT_TR_NOOP("Black and white"), controlRange(Adjustments::RedGray, Adjustments::Monochrome)},
        {"colorGrading", QT_TR_NOOP("Color grading"), controlRange(Adjustments::ShadowHue, Adjustments::GradingBalance)},
        // Calibration (issue #237): its own group, in presets (maintainer decision). Its keys are stored
        // only when set, so a preset without it is one an older Photo Lab reads.
        {"calibration", QT_TR_NOOP("Calibration"), keysWhere([](const AdjustmentDescriptor &row) {
             return row.group == AdjustmentGroup::Calibration;
         })},
        {"effects", QT_TR_NOOP("Effects"), keysWhere([](const AdjustmentDescriptor &row) {
             return row.group == AdjustmentGroup::Effects;
         })},
        // Out of presets for now (issue #19): an older Photo Lab refuses a preset with a key outside
        // its groups, or a group it doesn't know.
        {"detail", QT_TR_NOOP("Detail"), keysWhere([](const AdjustmentDescriptor &row) {
             return row.group == AdjustmentGroup::Detail;
         }), false},
        // Out of presets for the same reason as Detail (issue #18). The lens profile (slice 3) is
        // copied as is here; the editor's paste evaluates it for each photo's own lens instead (see
        // EditSession::applySettings).
        {"lens", QT_TR_NOOP("Lens corrections"), keysWhere([](const AdjustmentDescriptor &row) {
             return row.group == AdjustmentGroup::Lens;
         }) << "lensProfile", false},
        {"rotation", QT_TR_NOOP("Rotation"), {"rotation"}},
        {"geometry", QT_TR_NOOP("Geometry"), {"straighten", "flipHorizontal", "flipVertical", "perspectiveVertical", "perspectiveHorizontal"}},
        {"crop", QT_TR_NOOP("Crop"), {"crop", "cropAspect"}},
        {"cameraProfile", QT_TR_NOOP("Camera profile"), {"cameraProfile"}, false},
        // Out of presets for the same reason as the camera profile: an older Photo Lab refuses a
        // presets file naming a group it doesn't know.
        {"look", QT_TR_NOOP("Look"), {"look"}, false},
        // Masks (issue #22): out of presets, since a mask's place belongs to one photo. Pasted as
        // fractions of the photo before its turns, so they land on the same part of a photo framed
        // the same way.
        {"masks", QT_TR_NOOP("Masks"), {"masks"}, false},
        // Heal and clone spots (issue #24): out of presets and pasted as the masks are, for the same
        // reasons.
        {"retouch", QT_TR_NOOP("Retouch"), {"retouch"}, false},
    };
    return list;
}

QSet<QString> fieldsOf(const QStringList &groupKeys) {
    QSet<QString> fields;
    for (const auto &group : groups())
        if (groupKeys.contains(QLatin1String(group.key)))
            for (const auto &field : group.fields)
                fields.insert(field);
    return fields;
}

Adjustments apply(const Adjustments &target, QSize targetSize, const Adjustments &source, QSize sourceSize,
                  const QSet<QString> &fields) {
    Adjustments result = target;
    for (const auto &row : adjustmentTable)
        if (fields.contains(QLatin1String(row.key)))
            result.values[row.control] = source.values[row.control];
    if (fields.contains("curves"))
        result.curves = source.curves;
    if (fields.contains("sampledColors"))
        result.sampledColors = source.sampledColors;
    if (fields.contains("cameraProfile"))
        result.cameraProfile = source.cameraProfile;
    if (fields.contains("look"))
        result.look = source.look;
    if (fields.contains("lensProfile"))
        result.lensProfile = source.lensProfile;
    if (fields.contains("masks"))
        result.masks = source.masks, result.unknownMasks = source.unknownMasks;
    if (fields.contains("retouch"))
        result.spots = source.spots, result.unknownRetouch = source.unknownRetouch;
    if (fields.contains("rotation") && result.rotation != source.rotation) {
        // The target's own crop and its locked aspect turn with it, a quarter turn clockwise at a time
        // (three land where one counterclockwise would), unless the crop is copied too.
        // Its own flips and perspective turn too: a quarter turn makes a horizontal flip a vertical
        // one, and a tilt widening the top one widening the right.
        while (result.rotation != source.rotation) {
            if (!fields.contains("crop")) {
                if (!result.crop.isEmpty())
                    result.crop = turnedClockwise(result.crop, rotatedSize(targetSize, result.rotation));
                result.cropAspect.transpose();
            }
            if (!fields.contains("straighten")) {
                std::swap(result.flipHorizontal, result.flipVertical);
                std::tie(result.perspectiveVertical, result.perspectiveHorizontal) =
                    turnPerspective(result.perspectiveVertical, result.perspectiveHorizontal, true);
            }
            result.rotation = (result.rotation + 1) % 4;
        }
        result.rotation = source.rotation;
    }
    if (fields.contains("straighten")) {
        result.straighten = source.straighten;
        result.flipHorizontal = source.flipHorizontal;
        result.flipVertical = source.flipVertical;
        result.perspectiveVertical = source.perspectiveVertical;
        result.perspectiveHorizontal = source.perspectiveHorizontal;
    }
    if (fields.contains("cropAspect")) {
        result.cropAspect = source.cropAspect;
        // Without a crop, a lock of the source's own aspect is Original: each photo's own, so a
        // portrait isn't cut to a landscape band.
        const QSize from = rotatedSize(sourceSize, source.rotation), to = rotatedSize(targetSize, result.rotation);
        if (source.crop.isEmpty() && !source.cropAspect.isEmpty() &&
            source.cropAspect == Adjustments::reducedAspect(from.width(), from.height())) {
            const QSize own = Adjustments::reducedAspect(to.width(), to.height());
            result.cropAspect = Adjustments::validAspect(own) ? own : QSize();
        }
    }
    if (fields.contains("crop")) {
        const QSize to = rotatedSize(targetSize, result.rotation);
        if (source.crop.isEmpty()) {
            result.crop = QRect();
        } else {
            // The same place as fractions of each photo after its rotation.
            const QSize from = rotatedSize(sourceSize, source.rotation);
            const double sx = double(to.width()) / from.width(), sy = double(to.height()) / from.height();
            const int x = std::clamp(int(std::lround(source.crop.x() * sx)), 0, to.width() - 1);
            const int y = std::clamp(int(std::lround(source.crop.y() * sy)), 0, to.height() - 1);
            const int right = std::clamp(int(std::lround((source.crop.x() + source.crop.width()) * sx)), x + 1, to.width());
            const int bottom = std::clamp(int(std::lround((source.crop.y() + source.crop.height()) * sy)), y + 1, to.height());
            result.crop = QRect(x, y, right - x, bottom - y);
        }
        // A photo of another shape would stretch a locked aspect: keep the aspect instead, and a lock
        // without a crop on a photo of another aspect becomes the largest crop of it, centered.
        if (fields.contains("cropAspect") && !result.cropAspect.isEmpty())
            result.crop = fitAspect(result.crop.isEmpty() ? QRect(QPoint(0, 0), to) : result.crop, result.cropAspect, to);
        // A crop covering the whole photo is no crop.
        if (result.crop == QRect(QPoint(0, 0), to))
            result.crop = QRect();
    }
    // A warped photo's crop lies inside it, whatever was pasted: shrunk when it doesn't.
    result.crop = constrainCrop(result.crop, rotatedSize(targetSize, result.rotation), warpOf(result), result.cropAspect);
    return result;
}

}  // namespace editfields
