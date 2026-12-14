// Masks (issue #22): the open photo's masks, their handles on the photo as shown, and their overlay.
#include "editsession.h"

#include "catalogsession.h"
#include "imaging/develop.h"
#include "imaging/masks.h"
#include "offlineoriginals.h"
#include "photolibrary.h"

#include <QPointF>
#include <QTransform>
#include <algorithm>
#include <cmath>

namespace {
using Mask = Adjustments::Mask;

// The photo as shown: where a point of the unturned photo, as fractions of it, lands, as fractions
// of the turned, warped, and cropped photo; and back. Points are in the photo's full-size pixels
// between the two, where a radius in half diagonals and an angle mean what develop takes them to.
struct ShownPhoto {
    QSizeF size;
    QRectF crop;
    QTransform forward;
    const Adjustments &edits;

    ShownPhoto(const PhotoLibrary::Photo &photo)
        : size(photo.size), edits(photo.edits()) {
        forward = masks::orientTransform(size, edits);
        const QSize canvas = rotatedSize(photo.size, edits.rotation);
        crop = edits.crop.isEmpty() ? QRectF(QPointF(0, 0), QSizeF(canvas)) : QRectF(edits.crop);
    }
    double halfDiagonal() const { return 0.5 * std::hypot(size.width(), size.height()); }
    QPointF pixels(QPointF fraction) const { return {fraction.x() * size.width(), fraction.y() * size.height()}; }
    QPointF fraction(QPointF pixels) const { return {pixels.x() / size.width(), pixels.y() / size.height()}; }
    std::optional<QPointF> shown(QPointF pixel) const {
        const double denominator = forward.m13() * pixel.x() + forward.m23() * pixel.y() + forward.m33();
        if (!(denominator > 1e-9))
            return std::nullopt;
        const QPointF p = forward.map(pixel) - crop.topLeft();
        return QPointF(p.x() / crop.width(), p.y() / crop.height());
    }
    // A point shown at (x, y), as fractions of the photo as shown, in the unturned photo's pixels.
    std::optional<QPointF> unturned(double x, double y) const {
        if (!std::isfinite(x) || !std::isfinite(y))
            return std::nullopt;
        return masks::unorientPoint(crop.topLeft() + QPointF(x * crop.width(), y * crop.height()), size, edits);
    }
};

QPointF clampedFraction(QPointF p) {
    return {std::clamp(p.x(), Mask::MinCoordinate, Mask::MaxCoordinate),
            std::clamp(p.y(), Mask::MinCoordinate, Mask::MaxCoordinate)};
}

// Stored to a millionth, so a recipe stays short and reads back exactly.
double rounded(double v) {
    return std::round(v * 1e6) / 1e6;
}
QPointF rounded(QPointF p) {
    return {rounded(p.x()), rounded(p.y())};
}

double angleOf(QPointF v) {
    double degrees = std::atan2(v.y(), v.x()) * 180 / M_PI;
    if (degrees > 180)
        degrees -= 360;
    return rounded(std::clamp(degrees, -180.0, 180.0));
}

double radiusOf(QPointF v, double half) {
    return rounded(std::clamp(std::hypot(v.x(), v.y()) / half, Mask::MinRadius, Mask::MaxRadius));
}

// The radial mask's axes in the unturned photo's pixels: its first radius along angle, the second a
// quarter turn clockwise from it.
QPointF axis(const Mask &mask, double half, bool second) {
    const double a = (mask.angle + (second ? 90 : 0)) * M_PI / 180;
    const double r = (second ? mask.radiusY : mask.radiusX) * half;
    return {r * std::cos(a), r * std::sin(a)};
}

QString kindName(Mask::Kind kind) {
    return kind == Mask::Linear ? "linear" : kind == Mask::Radial ? "radial" : "brush";
}

// Brush points are kept to a hundred thousandth of the photo, so a long stroke stays short to store.
QPointF brushPoint(QPointF p) {
    return {std::round(p.x() * 1e5) / 1e5, std::round(p.y() * 1e5) / 1e5};
}

bool withinBrushLimits(const std::vector<Mask> &masks) {
    Adjustments edits;
    edits.masks = masks;
    return edits.brushWithinLimits();
}

QVariantList pointList(const std::vector<std::optional<QPointF>> &points) {
    QVariantList list;
    for (const auto &p : points)
        if (p)
            list.append(*p);
    return list;
}
}  // namespace

int EditSession::maskGesture(int index, int field) {
    // After the look's amount: sixteen fields a mask.
    return Adjustments::Count + Adjustments::CurveCount +
           Adjustments::MaxSampledColors * Adjustments::SampledColor::FieldCount + 1 + index * 16 + field;
}

bool EditSession::changeMasks(const std::vector<Adjustments::Mask> &masks, int gesture) {
    auto &photo = m_library.selectedPhoto();
    auto edits = photo.edits();
    // A newer Photo Lab's masks are kept as they are: this build can't edit them, nor add beside them.
    if (edits.hasUnknownMasks())
        return false;
    if (edits.masks == masks)
        return true;
    edits.masks = masks;
    if (gesture >= 0 && m_activeControl == gesture) {
        photo.history[photo.step] = edits;
        refresh(true);
        return true;
    }
    finishAdjustment();
    if (gesture >= 0) {
        m_activeControl = gesture;
        emit activeControlChanged();
    }
    push(edits, true);
    return true;
}

QVariantList EditSession::masks() const {
    QVariantList list;
    if (m_library.selected() < 0)
        return list;
    for (const auto &mask : m_library.selectedPhoto().edits().masks) {
        QVariantList local;
        for (const int v : mask.local)
            local.append(v);
        list.append(QVariantMap{{"id", mask.id},
                                {"name", mask.name},
                                {"kind", kindName(mask.kind)},
                                {"invert", mask.invert},
                                {"feather", mask.feather},
                                {"strokes", int(mask.strokes.size())},
                                {"local", local}});
    }
    return list;
}

bool EditSession::masksUnknown() const {
    return m_library.selected() >= 0 && m_library.selectedPhoto().edits().hasUnknownMasks();
}

int EditSession::addMask(int kind) {
    if (!editable() || (kind != Mask::Linear && kind != Mask::Radial && kind != Mask::Brush))
        return -1;
    const auto &photo = m_library.selectedPhoto();
    auto masks = photo.edits().masks;
    if (masks.size() >= std::size_t(Adjustments::MaxMasks) || photo.edits().hasUnknownMasks())
        return -1;
    Mask mask;
    mask.kind = Mask::Kind(kind);
    // The next id after every numbered one, so an id is never reused while the photo holds it.
    int next = 1;
    for (const auto &other : masks)
        next = std::max(next, other.id.toInt() + 1);
    mask.id = QString::number(next);
    const QString stem = kind == Mask::Linear ? tr("Linear %1") : kind == Mask::Radial ? tr("Radial %1") : tr("Brush %1");
    for (int n = 1;; ++n) {
        const QString name = stem.arg(n);
        if (std::none_of(masks.begin(), masks.end(), [&](const Mask &m) { return m.name == name; })) {
            mask.name = name;
            break;
        }
    }
    // Placed on the photo as shown: a linear mask from near the top to the middle, a radial one in the
    // middle, a quarter of the shown width and height across, level on screen.
    const ShownPhoto shown(photo);
    if (kind == Mask::Linear) {
        const auto start = shown.unturned(0.5, 0.2), end = shown.unturned(0.5, 0.55);
        if (start && end) {
            mask.start = rounded(clampedFraction(shown.fraction(*start)));
            mask.end = rounded(clampedFraction(shown.fraction(*end)));
        }
    } else if (kind == Mask::Radial) {
        const auto center = shown.unturned(0.5, 0.5), across = shown.unturned(0.75, 0.5),
                   down = shown.unturned(0.5, 0.75);
        if (center && across && down) {
            mask.center = rounded(clampedFraction(shown.fraction(*center)));
            mask.radiusX = radiusOf(*across - *center, shown.halfDiagonal());
            mask.radiusY = radiusOf(*down - *center, shown.halfDiagonal());
            mask.angle = angleOf(*across - *center);
        }
    }
    if (!mask.valid())
        return -1;
    masks.push_back(mask);
    changeMasks(masks);
    return int(masks.size()) - 1;
}

bool EditSession::removeMask(int index) {
    if (!editable())
        return false;
    auto masks = m_library.selectedPhoto().edits().masks;
    if (index < 0 || std::size_t(index) >= masks.size())
        return false;
    masks.erase(masks.begin() + index);
    return changeMasks(masks);
}

bool EditSession::renameMask(int index, const QString &name) {
    if (!editable())
        return false;
    auto masks = m_library.selectedPhoto().edits().masks;
    const QString trimmed = name.trimmed();
    if (index < 0 || std::size_t(index) >= masks.size() || !Mask::validName(trimmed))
        return false;
    masks[index].name = trimmed;
    return changeMasks(masks);
}

bool EditSession::setMaskInvert(int index, bool invert) {
    if (!editable())
        return false;
    auto masks = m_library.selectedPhoto().edits().masks;
    if (index < 0 || std::size_t(index) >= masks.size())
        return false;
    masks[index].invert = invert;
    return changeMasks(masks);
}

bool EditSession::resetMask(int index) {
    if (!editable())
        return false;
    auto masks = m_library.selectedPhoto().edits().masks;
    if (index < 0 || std::size_t(index) >= masks.size())
        return false;
    masks[index].local = {};
    return changeMasks(masks);
}

bool EditSession::setMaskLocal(int index, int local, int value) {
    if (!editable() || local < 0 || local >= Mask::LocalCount || value < Mask::MinLocal || value > Mask::MaxLocal)
        return false;
    auto masks = m_library.selectedPhoto().edits().masks;
    if (index < 0 || std::size_t(index) >= masks.size())
        return false;
    masks[index].local[local] = value;
    return changeMasks(masks, maskGesture(index, local));
}

bool EditSession::setMaskFeather(int index, int feather) {
    if (!editable() || feather < 0 || feather > Mask::MaxFeather)
        return false;
    auto masks = m_library.selectedPhoto().edits().masks;
    if (index < 0 || std::size_t(index) >= masks.size() || masks[index].kind != Mask::Radial)
        return false;
    masks[index].feather = feather;
    return changeMasks(masks, maskGesture(index, Mask::LocalCount));
}

QVariantMap EditSession::maskShape(int index) const {
    if (m_library.selected() < 0)
        return {};
    const auto &photo = m_library.selectedPhoto();
    const auto &masks = photo.edits().masks;
    if (index < 0 || std::size_t(index) >= masks.size() || photo.size.isEmpty())
        return {};
    const Mask &mask = masks[index];
    const ShownPhoto shown(photo);
    const double half = shown.halfDiagonal();
    std::vector<std::optional<QPointF>> handles;
    QVariantList outlines;
    if (mask.kind == Mask::Linear) {
        const QPointF start = shown.pixels(mask.start), end = shown.pixels(mask.end);
        handles = {shown.shown(start), shown.shown(end), shown.shown((start + end) / 2)};
        // The lines across the direction through start and end, a whole diagonal each way.
        const QPointF along = end - start;
        const double length = std::max(1e-9, std::hypot(along.x(), along.y()));
        const QPointF across(-along.y() / length * 2 * half, along.x() / length * 2 * half);
        for (const QPointF through : {start, end}) {
            std::vector<std::optional<QPointF>> line;
            for (int i = -32; i <= 32; ++i)
                line.push_back(shown.shown(through + across * (i / 32.0)));
            outlines.append(QVariant(pointList(line)));
        }
    } else if (mask.kind == Mask::Radial) {
        const QPointF center = shown.pixels(mask.center);
        handles = {shown.shown(center), shown.shown(center + axis(mask, half, false)),
                   shown.shown(center + axis(mask, half, true))};
        const auto ellipse = [&](double scale) {
            std::vector<std::optional<QPointF>> points;
            for (int i = 0; i <= 72; ++i) {
                const double t = i / 72.0 * 2 * M_PI;
                points.push_back(shown.shown(center + axis(mask, half, false) * (scale * std::cos(t)) +
                                             axis(mask, half, true) * (scale * std::sin(t))));
            }
            outlines.append(QVariant(pointList(points)));
        };
        ellipse(1);
        // Where the fade starts.
        if (mask.feather > 0 && mask.feather < Mask::MaxFeather)
            ellipse(1 - mask.feather / double(Mask::MaxFeather));
    }
    QVariantList handleList;
    for (const auto &h : handles)
        handleList.append(h ? QVariant(*h) : QVariant());
    return {{"handles", handleList}, {"outlines", outlines}, {"kind", kindName(mask.kind)}};
}

bool EditSession::moveMaskHandle(int index, int handle, double x, double y) {
    if (!editable() || handle < 0 || handle > 2)
        return false;
    const auto &photo = m_library.selectedPhoto();
    auto masks = photo.edits().masks;
    if (index < 0 || std::size_t(index) >= masks.size() || masks[index].kind == Mask::Brush)
        return false;
    const ShownPhoto shown(photo);
    const auto point = shown.unturned(x, y);
    if (!point)
        return false;
    Mask &mask = masks[index];
    const QPointF at = rounded(clampedFraction(shown.fraction(*point)));
    if (mask.kind == Mask::Linear) {
        if (handle == 0) {
            mask.start = at;
        } else if (handle == 1) {
            mask.end = at;
        } else {
            // The middle moves the whole gradient, kept within the bounds a point may lie in.
            QPointF shift = at - (mask.start + mask.end) / 2;
            for (const QPointF p : {mask.start, mask.end}) {
                shift.setX(std::clamp(p.x() + shift.x(), Mask::MinCoordinate, Mask::MaxCoordinate) - p.x());
                shift.setY(std::clamp(p.y() + shift.y(), Mask::MinCoordinate, Mask::MaxCoordinate) - p.y());
            }
            mask.start = rounded(mask.start + shift);
            mask.end = rounded(mask.end + shift);
        }
    } else {
        const QPointF center = shown.pixels(mask.center);
        const QPointF toward = *point - center;
        if (handle == 0) {
            mask.center = at;
        } else if (handle == 1) {
            mask.radiusX = radiusOf(toward, shown.halfDiagonal());
            mask.angle = angleOf(toward);
        } else {
            // The second radius is a quarter turn clockwise from the first: turning it turns both.
            mask.radiusY = radiusOf(toward, shown.halfDiagonal());
            double degrees = angleOf(toward) - 90;
            if (degrees < -180)
                degrees += 360;
            mask.angle = rounded(degrees);
        }
    }
    if (!mask.valid())
        return false;
    return changeMasks(masks, maskGesture(index, Mask::LocalCount + 1 + handle));
}

QImage EditSession::maskOverlay(int index) const {
    if (m_maskOverlayRevision == m_revision && m_maskOverlayIndex == index)
        return m_maskOverlay;
    m_maskOverlayRevision = m_revision;
    m_maskOverlayIndex = index;
    m_maskOverlay = {};
    if (m_library.selected() < 0)
        return m_maskOverlay;
    const auto &photo = m_library.selectedPhoto();
    const auto &edits = photo.edits();
    const QImage developed = m_originals.developedPreview();
    if (index < 0 || std::size_t(index) >= edits.masks.size() || developed.isNull())
        return m_maskOverlay;
    // Made at the preview's own size, as develop weighs the mask there, then turned and cropped as it is;
    // a brush's map is the preview's own.
    const masks::CacheLayers caching;
    m_maskOverlay = cropPhoto(orientPhoto(masks::overlay(edits.masks[index], developed.size()), edits), edits.crop,
                              rotatedSize(photo.size, edits.rotation));
    return m_maskOverlay;
}

int EditSession::beginBrushStroke(int index, double x, double y, double size, int feather, int flow, bool erase) {
    finishAdjustment();
    if (!editable() || !(size >= Mask::MinBrushSize && size <= Mask::MaxBrushSize) || feather < 0 ||
        feather > Mask::MaxFeather || flow < Mask::MinFlow || flow > Mask::MaxFlow)
        return -1;
    const auto &photo = m_library.selectedPhoto();
    auto masks = photo.edits().masks;
    if (index < 0 || std::size_t(index) >= masks.size() || masks[index].kind != Mask::Brush)
        return -1;
    const ShownPhoto shown(photo);
    const auto point = shown.unturned(x, y);
    if (!point)
        return -1;
    Mask::Stroke stroke;
    stroke.points = {brushPoint(clampedFraction(shown.fraction(*point)))};
    stroke.size = rounded(size);
    stroke.feather = feather;
    stroke.flow = flow;
    stroke.erase = erase;
    masks[index].strokes.push_back(stroke);
    // A photo's strokes hold at most Mask::MaxBrushPoints points, and only so much rendering work.
    if (!withinBrushLimits(masks)) {
        emit statusChanged(29);
        return 1;
    }
    if (!masks[index].valid() || !changeMasks(masks, maskGesture(index, Mask::LocalCount + 4)))
        return -1;
    m_brushMask = index;
    return 0;
}

int EditSession::extendBrushStroke(double x, double y) {
    const int index = m_brushMask;
    if (index < 0 || m_activeControl != maskGesture(index, Mask::LocalCount + 4) || !editable())
        return -1;
    const auto &photo = m_library.selectedPhoto();
    auto masks = photo.edits().masks;
    if (std::size_t(index) >= masks.size() || masks[index].strokes.empty())
        return -1;
    const ShownPhoto shown(photo);
    const auto point = shown.unturned(x, y);
    // A point no point of the photo is shown at is passed over.
    if (!point)
        return 0;
    auto &stroke = masks[index].strokes.back();
    const QPointF at = brushPoint(clampedFraction(shown.fraction(*point)));
    // A point a quarter of the brush's width (half its radius) from the last, at least.
    const QPointF step = shown.pixels(at) - shown.pixels(stroke.points.back());
    if (std::hypot(step.x(), step.y()) < stroke.size * shown.halfDiagonal() / 2)
        return 0;
    stroke.points.push_back(at);
    if (!withinBrushLimits(masks)) {
        // The stroke ends here: the rest of the drag adds nothing.
        m_brushMask = -1;
        emit statusChanged(29);
        return 1;
    }
    if (!masks[index].valid() || !changeMasks(masks, maskGesture(index, Mask::LocalCount + 4)))
        return -1;
    return 0;
}

QVariantList EditSession::brushOutline(double x, double y, double size) const {
    if (m_library.selected() < 0 || !(size > 0) || !(size <= Mask::MaxBrushSize))
        return {};
    const auto &photo = m_library.selectedPhoto();
    if (photo.size.isEmpty())
        return {};
    const ShownPhoto shown(photo);
    const auto center = shown.unturned(x, y);
    if (!center)
        return {};
    const double r = size * shown.halfDiagonal();
    std::vector<std::optional<QPointF>> points;
    for (int i = 0; i <= 48; ++i) {
        const double t = i / 48.0 * 2 * M_PI;
        points.push_back(shown.shown(*center + QPointF(r * std::cos(t), r * std::sin(t))));
    }
    return pointList(points);
}
