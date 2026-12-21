// Masks (issue #22): the open photo's masks, their handles on the photo as shown, and their overlay.
#include "editsession.h"

#include "catalogsession.h"
#include "imaging/develop.h"
#include "imaging/lensblur.h"
#include "imaging/masks.h"
#include "lookstore.h"
#include "offlineoriginals.h"
#include "photolibrary.h"

#include <QPointF>
#include <QThread>
#include <QTransform>
#include <QtConcurrentRun>
#include <algorithm>
#include <array>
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
QPointF axis(const Mask::Component &mask, double half, bool second) {
    const double a = (mask.angle + (second ? 90 : 0)) * M_PI / 180;
    const double r = (second ? mask.radiusY : mask.radiusX) * half;
    return {r * std::cos(a), r * std::sin(a)};
}

QString kindName(const Mask::Component &component) {
    switch (component.kind) {
    case Mask::Linear:
        return "linear";
    case Mask::Radial:
        return "radial";
    case Mask::Brush:
        return "brush";
    case Mask::Luminance:
        return "luminance";
    case Mask::Color:
        return "color";
    case Mask::Auto:
        // The selection names it: "subject", "sky", "people" or "object" (issue #23).
        return component.select;
    }
    return {};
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

QString modeName(Mask::Mode mode) {
    return mode == Mask::Add ? "add" : mode == Mask::Subtract ? "subtract" : "intersect";
}

// The part of masks[index], or null when there is no such mask or part.
Mask::Component *componentOf(std::vector<Mask> &masks, int index, int part) {
    if (index < 0 || std::size_t(index) >= masks.size() || part < 0 || part >= masks[index].partCount())
        return nullptr;
    return &masks[index].component(part);
}

// A component's own settings, as masks() shows them.
QVariantMap componentMap(const Mask::Component &component) {
    // A color range's samples, with the sRGB color each shows as.
    QVariantList samples;
    for (const auto &sample : component.samples)
        samples.append(QVariantMap{{"l", sample.l}, {"a", sample.a}, {"b", sample.b},
                                   {"color", masks::colorOf(sample)}});
    return {{"kind", kindName(component)},
            {"feather", component.feather},
            {"strokes", int(component.strokes.size())},
            {"low", component.low},
            {"high", component.high},
            {"lowSmoothness", component.lowSmoothness},
            {"highSmoothness", component.highSmoothness},
            {"amount", component.amount},
            {"samples", samples},
            // An object's box (issue #23 slice 4), in fractions of the unturned photo; empty otherwise.
            {"box", component.box.isNull() ? QVariantList()
                                           : QVariantList{component.box.left(), component.box.top(),
                                                          component.box.right(), component.box.bottom()}}};
}

QVariantList pointList(const std::vector<std::optional<QPointF>> &points) {
    QVariantList list;
    for (const auto &p : points)
        if (p)
            list.append(*p);
    return list;
}
}  // namespace

int EditSession::maskGesture(int index, int field, int part) {
    // After the look's amount: sixteen fields a part, the local controls the first part's.
    return Adjustments::Count + Adjustments::CurveCount +
           Adjustments::MaxSampledColors * Adjustments::SampledColor::FieldCount + 1 +
           (index * Mask::MaxParts + part) * 16 + field;
}

bool EditSession::changeMasks(std::vector<Adjustments::Mask> masks, int gesture) {
    auto &photo = m_library.selectedPhoto();
    auto edits = photo.edits();
    // A newer Photo Lab's masks are kept as they are: this build can't edit them, nor add beside them.
    if (edits.hasUnknownMasks())
        return false;
    // Whatever left a mask one part, its invert is the mask's.
    for (auto &mask : masks)
        mask.foldSinglePart();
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
        QVariantList parts;
        for (int p = 0; p < mask.partCount(); ++p) {
            QVariantMap part = componentMap(mask.component(p));
            part.insert("mode", modeName(mask.partMode(p)));
            part.insert("invert", mask.partInverted(p));
            parts.append(part);
        }
        // The first part's settings, as the mask's own.
        QVariantMap map = componentMap(mask);
        map.insert({{"id", mask.id}, {"name", mask.name}, {"invert", mask.invert}, {"parts", parts}, {"local", local}});
        list.append(map);
    }
    return list;
}

bool EditSession::masksUnknown() const {
    return m_library.selected() >= 0 && m_library.selectedPhoto().edits().hasUnknownMasks();
}

int EditSession::addMask(int kind) {
    if (!editable() || kind < Mask::Linear || kind > Mask::Color)
        return -1;
    const auto &photo = m_library.selectedPhoto();
    auto masks = photo.edits().masks;
    if (masks.size() >= std::size_t(Adjustments::MaxMasks) || photo.edits().hasUnknownMasks())
        return -1;
    Mask mask;
    static_cast<Mask::Component &>(mask) = newComponent(kind);
    // The next id after every numbered one, so an id is never reused while the photo holds it.
    int next = 1;
    for (const auto &other : masks)
        next = std::max(next, other.id.toInt() + 1);
    mask.id = QString::number(next);
    const QString stem = kind == Mask::Linear      ? tr("Linear %1")
                         : kind == Mask::Radial    ? tr("Radial %1")
                         : kind == Mask::Brush     ? tr("Brush %1")
                         : kind == Mask::Luminance ? tr("Luminance %1")
                                                   : tr("Color %1");
    for (int n = 1;; ++n) {
        const QString name = stem.arg(n);
        if (std::none_of(masks.begin(), masks.end(), [&](const Mask &m) { return m.name == name; })) {
            mask.name = name;
            break;
        }
    }
    if (!mask.valid())
        return -1;
    masks.push_back(mask);
    changeMasks(masks);
    return int(masks.size()) - 1;
}

QRectF EditSession::objectBox(double left, double top, double right, double bottom) const {
    if (m_library.selected() < 0 || !(left < right) || !(top < bottom))
        return {};
    const ShownPhoto shown(m_library.selectedPhoto());
    // Its corners and edges' middles, through the turns, geometry, and crop: the box around them.
    double x0 = 1e9, y0 = 1e9, x1 = -1e9, y1 = -1e9;
    for (const double x : {left, (left + right) / 2, right})
        for (const double y : {top, (top + bottom) / 2, bottom}) {
            const auto point = shown.unturned(x, y);
            if (!point)
                return {};
            const QPointF f = shown.fraction(*point);
            x0 = std::min(x0, f.x());
            y0 = std::min(y0, f.y());
            x1 = std::max(x1, f.x());
            y1 = std::max(y1, f.y());
        }
    const auto within = [](double v) { return rounded(std::clamp(v, 0.0, 1.0)); };
    const QRectF box(QPointF(within(x0), within(y0)), QPointF(within(x1), within(y1)));
    return Mask::validBox(box) ? box : QRectF();
}

int EditSession::addAutoMask(int index, int mode, const QImage &coverage, const QString &select, bool invert,
                             const QString &model, const QString &modelSha256, const QRectF &box) {
    if (!editable() || mode < Mask::Add || mode > Mask::Intersect)
        return -1;
    const auto &photo = m_library.selectedPhoto();
    if (photo.edits().hasUnknownMasks())
        return -1;
    auto masks = photo.edits().masks;
    Mask::Component component;
    component.kind = Mask::Auto;
    component.select = select;
    component.coverage = coverage.convertToFormat(QImage::Format_Grayscale8);
    component.model = model;
    component.modelSha256 = modelSha256;
    component.box = box;
    if (!component.valid())
        return -1;
    if (index < 0) {
        if (masks.size() >= std::size_t(Adjustments::MaxMasks))
            return -1;
        Mask mask;
        static_cast<Mask::Component &>(mask) = component;
        // A mask of one part keeps its invert as the mask's own (foldSinglePart), so it stays version 1.
        mask.invert = invert;
        int next = 1;
        for (const auto &other : masks)
            next = std::max(next, other.id.toInt() + 1);
        mask.id = QString::number(next);
        for (int n = 1;; ++n) {
            const QString name = select == QLatin1String("sky")      ? tr("Sky %1").arg(n)
                                 : select == QLatin1String("people") ? tr("People %1").arg(n)
                                 : select == QLatin1String("object") ? tr("Object %1").arg(n)
                                 : invert                            ? tr("Background %1").arg(n)
                                                                     : tr("Subject %1").arg(n);
            if (std::none_of(masks.begin(), masks.end(), [&](const Mask &m) { return m.name == name; })) {
                mask.name = name;
                break;
            }
        }
        masks.push_back(mask);
        index = int(masks.size()) - 1;
    } else {
        if (std::size_t(index) >= masks.size() || masks[index].partCount() >= Mask::MaxParts)
            return -1;
        Mask::Part part;
        part.mode = Mask::Mode(mode);
        part.invert = invert;
        part.component = component;
        masks[index].moreParts.push_back(part);
    }
    Adjustments edits;
    edits.masks = masks;
    // At most Mask::MaxAutoParts maps on the photo.
    if (!masks[index].valid() || !edits.brushWithinLimits() || !changeMasks(masks))
        return -1;
    return index;
}

QImage EditSession::autoMaskInput() const {
    return maskBase();
}

Mask::Component EditSession::newComponent(int kind) const {
    Mask::Component component;
    component.kind = Mask::Kind(kind);
    // Placed on the photo as shown: a linear gradient from near the top to the middle, a radial one
    // in the middle, a quarter of the shown width and height across, level on screen.
    const ShownPhoto shown(m_library.selectedPhoto());
    if (kind == Mask::Linear) {
        const auto start = shown.unturned(0.5, 0.2), end = shown.unturned(0.5, 0.55);
        if (start && end) {
            component.start = rounded(clampedFraction(shown.fraction(*start)));
            component.end = rounded(clampedFraction(shown.fraction(*end)));
        }
    } else if (kind == Mask::Radial) {
        const auto center = shown.unturned(0.5, 0.5), across = shown.unturned(0.75, 0.5),
                   down = shown.unturned(0.5, 0.75);
        if (center && across && down) {
            component.center = rounded(clampedFraction(shown.fraction(*center)));
            component.radiusX = radiusOf(*across - *center, shown.halfDiagonal());
            component.radiusY = radiusOf(*down - *center, shown.halfDiagonal());
            component.angle = angleOf(*across - *center);
        }
    }
    return component;
}

int EditSession::addMaskPart(int index, int kind, int mode) {
    if (!editable() || kind < Mask::Linear || kind > Mask::Color || mode < Mask::Add || mode > Mask::Intersect)
        return -1;
    auto masks = m_library.selectedPhoto().edits().masks;
    if (index < 0 || std::size_t(index) >= masks.size() || masks[index].partCount() >= Mask::MaxParts)
        return -1;
    Mask::Part part;
    part.mode = Mask::Mode(mode);
    part.component = newComponent(kind);
    masks[index].moreParts.push_back(part);
    if (!masks[index].valid() || !changeMasks(masks))
        return -1;
    return masks[index].partCount() - 1;
}

bool EditSession::removeMaskPart(int index, int part) {
    if (!editable())
        return false;
    auto masks = m_library.selectedPhoto().edits().masks;
    // The last part stays: removing it is removing the mask.
    if (!componentOf(masks, index, part) || masks[index].partCount() < 2)
        return false;
    Mask &mask = masks[index];
    if (part == 0) {
        // The second part becomes the first, added to nothing, so its mode is add.
        static_cast<Mask::Component &>(mask) = mask.moreParts.front().component;
        mask.partInvert = mask.moreParts.front().invert;
        mask.moreParts.erase(mask.moreParts.begin());
    } else {
        mask.moreParts.erase(mask.moreParts.begin() + (part - 1));
    }
    return changeMasks(masks);
}

bool EditSession::setMaskPartInvert(int index, int part, bool invert) {
    if (!editable())
        return false;
    auto masks = m_library.selectedPhoto().edits().masks;
    if (!componentOf(masks, index, part))
        return false;
    (part == 0 ? masks[index].partInvert : masks[index].moreParts[std::size_t(part - 1)].invert) = invert;
    return changeMasks(masks);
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

bool EditSession::setMaskFeather(int index, int feather, int part) {
    if (!editable() || feather < 0 || feather > Mask::MaxFeather)
        return false;
    auto masks = m_library.selectedPhoto().edits().masks;
    Mask::Component *component = componentOf(masks, index, part);
    if (!component || component->kind != Mask::Radial)
        return false;
    component->feather = feather;
    return changeMasks(masks, maskGesture(index, Mask::LocalCount, part));
}

QVariantMap EditSession::maskShape(int index, int part) const {
    if (m_library.selected() < 0)
        return {};
    const auto &photo = m_library.selectedPhoto();
    auto masks = photo.edits().masks;
    const Mask::Component *component = componentOf(masks, index, part);
    if (!component || photo.size.isEmpty())
        return {};
    const Mask::Component &mask = *component;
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
    return {{"handles", handleList}, {"outlines", outlines}, {"kind", kindName(mask)}};
}

bool EditSession::moveMaskHandle(int index, int handle, double x, double y, int part) {
    if (!editable() || handle < 0 || handle > 2)
        return false;
    const auto &photo = m_library.selectedPhoto();
    auto masks = photo.edits().masks;
    Mask::Component *component = componentOf(masks, index, part);
    if (!component || (component->kind != Mask::Linear && component->kind != Mask::Radial))
        return false;
    const ShownPhoto shown(photo);
    const auto point = shown.unturned(x, y);
    if (!point)
        return false;
    Mask::Component &mask = *component;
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
    if (!masks[index].valid())
        return false;
    return changeMasks(masks, maskGesture(index, Mask::LocalCount + 1 + handle, part));
}

QImage EditSession::maskOverlay(int index) const {
    // Kept per render, so a render under way is waited for (outside the views' NoWait scope).
    settle();
    if (m_maskOverlayRevision == m_revision && m_maskOverlayIndex == index)
        return m_maskOverlay;
    const auto keep = [this, index](const QImage &overlay, const MaskOverlayPlace &place) {
        m_maskOverlayRevision = m_revision;
        m_maskOverlayIndex = index;
        m_maskOverlayPlace = place;
        m_maskOverlay = overlay;
        return m_maskOverlay;
    };
    if (m_library.selected() < 0)
        return keep({}, {});
    const auto &photo = m_library.selectedPhoto();
    const auto &edits = photo.edits();
    const QImage developed = m_originals.developedPreview();
    if (index < 0 || std::size_t(index) >= edits.masks.size() || developed.isNull())
        return keep({}, {});
    // Made at the preview's own size, as develop weighs the mask there, then turned and cropped as it is;
    // a brush's map is the preview's own, and a range mask weighs the photo developed without masks.
    const masks::CacheLayers caching;
    const auto &mask = edits.masks[index];
    bool range = false;
    for (int p = 0; p < mask.partCount(); ++p)
        range = range || mask.component(p).kind == Mask::Luminance || mask.component(p).kind == Mask::Color;
    const MaskOverlayPlace place{photo.key(), index, frameOf(edits)};
    // The views ask within NoWait (issue #273): a range mask's maskBase, a develop, is made on a
    // worker, and the overlay follows from it here once it is kept (overlayChanged); meanwhile the
    // overlay held stays if it lies in the same place, and nothing shows otherwise. The rest of the
    // overlay is quick. Code reading it directly gets it at once, as before.
    if (range && m_noWait > 0 && QThread::currentThread() == thread() && !maskBaseReady()) {
        startMaskBase();
        m_maskOverlayWaiting = true;
        // Not recorded as this revision's and index's overlay (m_maskOverlayRevision and
        // m_maskOverlayIndex stay as they were), so the next ask comes back here until the base is
        // kept. What those record was made for them, so the check above never returns a held overlay.
        // Any place but the held one's (another photo, mask, or frame) shows nothing.
        return place == m_maskOverlayPlace ? m_maskOverlay : QImage();
    }
    const QImage base = range ? maskBase() : QImage();
    return keep(cropPhoto(orientPhoto(masks::overlay(mask, developed.size(), base), edits), edits.crop,
                          rotatedSize(photo.size, edits.rotation)),
                place);
}

EditSession::MaskBaseInput EditSession::maskBaseInput() const {
    if (m_library.selected() < 0)
        return {};
    Adjustments without = m_library.selectedPhoto().edits();
    without.masks.clear();
    // The photo as it is, unblurred (issue #25): the selections, the range masks, and the depth model
    // see its own detail.
    without.lensBlur = {};
    without.clearGeometry();
    return {m_originals.developedPreview(), without, m_storeGeneration};
}

EditSession::MaskBase EditSession::developMaskBase(const MaskBaseInput &input) {
    edit_session_testing::overlayStarts("maskBase");
    MaskBase base;
    base.source = input.developed.cacheKey();
    base.without = input.without;
    base.generation = input.generation;
    // As the preview develops it: a look not read yet is left out there too.
    const DeferLookReads deferred;
    base.image = developUnturnedPhoto(input.developed, input.without);
    base.lookDeferred = deferred.skipped();
    return base;
}

bool EditSession::maskBaseCurrent(const MaskBase &base, const MaskBaseInput &input) const {
    // Made from this decoded preview with these edits, since the stores last changed; without a look
    // not read yet, only until the render after the one it was asked for in, which follows the look's
    // read.
    return maskBaseMadeFrom(base, input) && (base.deferredAt < 0 || base.deferredAt == m_revision);
}

bool EditSession::maskBaseReady() const {
    return maskBaseCurrent(m_maskBase, maskBaseInput());
}

bool EditSession::keepMaskBase(MaskBase base, int startedAt) const {
    base.deferredAt = base.lookDeferred ? startedAt : -1;
    const MaskBaseInput input = maskBaseInput();
    // A base for another photo, edits, or preview never replaces the one kept; nor does one equal to it.
    if (!maskBaseCurrent(base, input) || maskBaseCurrent(m_maskBase, input))
        return false;
    m_maskBase = std::move(base);
    return true;
}

void EditSession::prepareMaskBase() {
    startMaskBase();
}

void EditSession::startMaskBase() const {
    MaskBaseInput input = maskBaseInput();
    if (input.developed.isNull() || maskBaseCurrent(m_maskBase, input))
        return;
    if (m_maskBaseWorker) {
        // One at a time: the photo as it is then is made after the one under way.
        if (!sameMaskBaseInput(m_maskBaseRunning, input))
            m_maskBaseWanted = true;
        return;
    }
    m_maskBaseWanted = false;
    m_maskBaseRunning = input;
    m_maskBaseStartedAt = m_revision;
    auto *self = const_cast<EditSession *>(this);
    auto *watcher = new QFutureWatcher<MaskBase>(self);
    m_maskBaseWorker = watcher;
    // The watcher is the session's child: destroyed with it, it never calls back. maskBase() may take
    // its result first, and then disconnects it.
    connect(watcher, &QFutureWatcherBase::finished, self, [self, watcher, startedAt = m_revision] {
        watcher->deleteLater();
        self->m_maskBaseWorker = nullptr;
        self->m_maskBaseRunning = {};
        const MaskBase base = watcher->result();
        const MaskBaseInput now = self->maskBaseInput();
        if (self->keepMaskBase(base, startedAt)) {
            self->m_maskOverlayWaiting = false;
            ++self->m_overlayRevision;
            emit self->overlayChanged();
        } else if (maskBaseMadeFrom(base, now) && !self->maskBaseReady()) {
            // Made for the photo as it is, but without a look read since, at a revision shown before
            // the look's: still wanted, it is made again, and a view waiting for it is told then.
            self->m_maskBaseWanted = true;
        } else if (base.image.isNull() && !now.developed.isNull() && base.source == now.developed.cacheKey() &&
                   base.without == now.without && base.generation == now.generation) {
            // Made for the photo as it is, but nothing came of it (develop failed): made again it
            // would fail again, so what waits for it is dropped rather than retried without end.
            self->m_maskOverlayWaiting = false;
            self->m_pendingMaskSample.reset();
        }
        if (std::exchange(self->m_maskBaseWanted, false))
            self->startMaskBase();
        self->takePendingMaskSample();
    });
    // Only copies cross to the worker: the decoded preview, which nothing writes to, and the edits.
    watcher->setFuture(QtConcurrent::run([input = std::move(input)] { return developMaskBase(input); }));
}

QImage EditSession::maskBase() const {
    if (m_library.selected() < 0)
        return {};
    const MaskBaseInput input = maskBaseInput();
    if (maskBaseCurrent(m_maskBase, input))
        return m_maskBase.image;
    MaskBase base;
    int startedAt = m_revision;
    bool wanted = false;
    if (m_maskBaseWorker && sameMaskBaseInput(m_maskBaseRunning, input)) {
        // The worker under way makes this one: only its wait is here.
        QFutureWatcher<MaskBase> *watcher = std::exchange(m_maskBaseWorker, nullptr);
        watcher->disconnect(this);
        watcher->waitForFinished();
        base = watcher->result();
        watcher->deleteLater();
        startedAt = std::exchange(m_maskBaseStartedAt, -1);
        m_maskBaseRunning = {};
        wanted = std::exchange(m_maskBaseWanted, false);
    } else {
        // None makes it (none runs, or one runs for an older photo or edits, which keepMaskBase won't
        // keep over this one): developed here, as before.
        base = developMaskBase(input);
    }
    QImage image = base.image;
    bool kept = keepMaskBase(std::move(base), startedAt);
    if (!kept && maskBaseCurrent(m_maskBase, input)) {
        image = m_maskBase.image;
    } else if (!kept && !input.developed.isNull()) {
        // The worker taken over went without a look read since, at a revision shown before the look's:
        // what it made isn't the photo as it is now, so it is developed here, as when none runs.
        MaskBase again = developMaskBase(input);
        image = again.image;
        kept = keepMaskBase(std::move(again), m_revision);
    }
    // A range overlay the views asked for may wait for this base, and no worker will tell them: the
    // one taken over here is disconnected, and one making an older base keeps nothing. Nor will one
    // tell a color sample waiting for it (pickMaskColor). Told after this read returns, as it may run
    // within one (a view's, maskOverlay's, or a sample's).
    if (kept && (m_maskOverlayWaiting || m_pendingMaskSample)) {
        auto *self = const_cast<EditSession *>(this);
        const bool waiting = std::exchange(m_maskOverlayWaiting, false);
        QMetaObject::invokeMethod(
            self,
            [self, waiting] {
                if (waiting) {
                    ++self->m_overlayRevision;
                    emit self->overlayChanged();
                }
                self->takePendingMaskSample();
            },
            Qt::QueuedConnection);
    }
    // After keeping it, so that a base wanted while the worker ran isn't made again for this photo
    // as it is now.
    if (wanted)
        startMaskBase();
    return image;
}

bool EditSession::setMaskRange(int index, int field, int value, int part) {
    if (!editable() || field < 0 || field > 3)
        return false;
    auto masks = m_library.selectedPhoto().edits().masks;
    Mask::Component *component = componentOf(masks, index, part);
    if (!component || component->kind != Mask::Luminance)
        return false;
    Mask::Component &mask = *component;
    (field == 0 ? mask.low : field == 1 ? mask.high : field == 2 ? mask.lowSmoothness : mask.highSmoothness) = value;
    // Low above high, or a value off 0 to 100, is refused.
    if (!mask.valid())
        return false;
    return changeMasks(masks, maskGesture(index, Mask::LocalCount + 5 + field, part));
}

bool EditSession::setMaskAmount(int index, int amount, int part) {
    if (!editable())
        return false;
    auto masks = m_library.selectedPhoto().edits().masks;
    Mask::Component *component = componentOf(masks, index, part);
    if (!component || component->kind != Mask::Color)
        return false;
    component->amount = amount;
    if (!component->valid())
        return false;
    return changeMasks(masks, maskGesture(index, Mask::LocalCount + 5, part));
}

int EditSession::sampleMaskColor(int index, double x, double y, bool add, int part) {
    return takeMaskColor(index, x, y, add, part, true);
}

int EditSession::pickMaskColor(int index, double x, double y, bool add, int part) {
    return takeMaskColor(index, x, y, add, part, false);
}

void EditSession::storeChanged() {
    ++m_storeGeneration;
    // A worker under way makes the base in the old generation, which is never kept, and an unrelated
    // change refreshes nothing: what waits for the base has a new one made after it.
    if (m_maskOverlayWaiting || m_pendingMaskSample)
        startMaskBase();
}

void EditSession::dropStaleMaskSample() {
    // Taken on another photo, or before an edit: what was clicked may no longer be there.
    if (m_pendingMaskSample &&
        (m_library.selected() < 0 || m_library.selectedPhoto().key() != m_pendingMaskSample->photo ||
         !(m_library.selectedPhoto().edits() == m_pendingMaskSample->edits)))
        m_pendingMaskSample.reset();
}

void EditSession::takePendingMaskSample() {
    dropStaleMaskSample();
    if (!m_pendingMaskSample)
        return;
    // The base for the photo as it is is still being made (or, its decoded preview replaced, is
    // to be): taken when it is kept.
    if (!maskBaseReady()) {
        startMaskBase();
        return;
    }
    const PendingMaskSample sample = *std::exchange(m_pendingMaskSample, std::nullopt);
    takeMaskColor(sample.index, sample.x, sample.y, sample.add, sample.part, true);
}

int EditSession::takeMaskColor(int index, double x, double y, bool add, int part, bool wait) {
    finishAdjustment();
    // A click replaces one waiting, whether or not it samples.
    if (!wait)
        m_pendingMaskSample.reset();
    if (!editable())
        return -1;
    const auto &photo = m_library.selectedPhoto();
    auto masks = photo.edits().masks;
    Mask::Component *component = componentOf(masks, index, part);
    if (!component || component->kind != Mask::Color || photo.size.isEmpty())
        return -1;
    if (add && component->samples.size() >= std::size_t(Mask::MaxColorSamples))
        return 1;
    const ShownPhoto shown(photo);
    const auto point = shown.unturned(x, y);
    if (!point || m_originals.developedPreview().isNull())
        return -1;
    // A click (issue #273) never develops or waits on the GUI thread: the base is made on a worker,
    // and the sample taken from it once it is kept, here, as below.
    if (!wait && !maskBaseReady()) {
        m_pendingMaskSample = PendingMaskSample{photo.key(), photo.edits(), index, x, y, add, part};
        startMaskBase();
        return 2;
    }
    const QImage base = maskBase();
    if (base.isNull())
        return -1;
    // The photo as develop weighs it, at the preview's size: a 5-pixel square there.
    const QPointF at = shown.fraction(*point);
    const auto lab = masks::sampleColor(base, QPointF(at.x() * base.width(), at.y() * base.height()), 2);
    if (!lab)
        return -1;
    // To a hundredth, so a recipe stays short and reads back exactly.
    const auto hundredth = [](double v) { return std::round(v * 100) / 100; };
    const Mask::LabColor sample{std::clamp(hundredth(lab->l), 0.0, Mask::MaxLabLightness),
                                std::clamp(hundredth(lab->a), -Mask::MaxLabChroma, Mask::MaxLabChroma),
                                std::clamp(hundredth(lab->b), -Mask::MaxLabChroma, Mask::MaxLabChroma)};
    if (!add)
        component->samples.clear();
    component->samples.push_back(sample);
    if (!masks[index].valid() || !changeMasks(masks))
        return -1;
    return 0;
}

bool EditSession::removeMaskSample(int index, int sample, int part) {
    if (!editable())
        return false;
    auto masks = m_library.selectedPhoto().edits().masks;
    Mask::Component *component = componentOf(masks, index, part);
    if (!component || component->kind != Mask::Color || sample < 0 ||
        std::size_t(sample) >= component->samples.size())
        return false;
    component->samples.erase(component->samples.begin() + sample);
    return changeMasks(masks);
}

int EditSession::beginBrushStroke(int index, double x, double y, double size, int feather, int flow, bool erase,
                                  int part) {
    finishAdjustment();
    if (!editable() || !(size >= Mask::MinBrushSize && size <= Mask::MaxBrushSize) || feather < 0 ||
        feather > Mask::MaxFeather || flow < Mask::MinFlow || flow > Mask::MaxFlow)
        return -1;
    const auto &photo = m_library.selectedPhoto();
    auto masks = photo.edits().masks;
    Mask::Component *component = componentOf(masks, index, part);
    if (!component || component->kind != Mask::Brush)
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
    component->strokes.push_back(stroke);
    // A photo's strokes, in every part of every mask, hold at most Mask::MaxBrushPoints points, and
    // only so much rendering work.
    if (!withinBrushLimits(masks)) {
        emit statusChanged(29);
        return 1;
    }
    if (!masks[index].valid() || !changeMasks(masks, maskGesture(index, Mask::LocalCount + 4, part)))
        return -1;
    m_brushMask = index;
    m_brushPart = part;
    return 0;
}

int EditSession::extendBrushStroke(double x, double y) {
    const int index = m_brushMask, part = m_brushPart;
    if (index < 0 || m_activeControl != maskGesture(index, Mask::LocalCount + 4, part) || !editable())
        return -1;
    const auto &photo = m_library.selectedPhoto();
    auto masks = photo.edits().masks;
    Mask::Component *component = componentOf(masks, index, part);
    if (!component || component->kind != Mask::Brush || component->strokes.empty())
        return -1;
    const ShownPhoto shown(photo);
    const auto point = shown.unturned(x, y);
    // A point no point of the photo is shown at is passed over.
    if (!point)
        return 0;
    auto &stroke = component->strokes.back();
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
    if (!masks[index].valid() || !changeMasks(masks, maskGesture(index, Mask::LocalCount + 4, part)))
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

QVariantMap EditSession::lensBlur() const {
    const Adjustments::LensBlur blur =
        m_library.selected() >= 0 ? m_library.selectedPhoto().edits().lensBlur : Adjustments::LensBlur{};
    return {{"present", blur.present()},
            {"focusStrokes", int(blur.focusBrush.strokes.size())},
            {"blurStrokes", int(blur.blurBrush.strokes.size())},
            {"amount", blur.amount},
            {"focus", blur.focus},
            {"range", blur.range},
            {"transition", blur.transition}};
}

bool EditSession::changeLensBlur(const Adjustments::LensBlur &blur, int gesture) {
    if (!editable() || !blur.valid())
        return false;
    auto &photo = m_library.selectedPhoto();
    auto edits = photo.edits();
    if (edits.lensBlur == blur)
        return true;
    edits.lensBlur = blur;
    // Lens blur is part of the base preview, under the effects, so every change develops it again.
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

bool EditSession::setLensBlurMap(const QImage &map, const QString &model, const QString &modelSha256) {
    if (!editable() || map.isNull())
        return false;
    Adjustments::LensBlur blur = m_library.selectedPhoto().edits().lensBlur;
    blur.map = map.convertToFormat(QImage::Format_Grayscale8);
    blur.model = model;
    blur.modelSha256 = modelSha256;
    // The brushes were painted over the old map, so a new map starts without them.
    blur.focusBrush = blur.blurBrush = Adjustments::LensBlur::brush();
    return changeLensBlur(blur);
}

bool EditSession::setLensBlur(int field, int value) {
    if (!editable() || field < 0 || field > 3 || value < 0 || value > Adjustments::LensBlur::MaxValue)
        return false;
    Adjustments::LensBlur blur = m_library.selectedPhoto().edits().lensBlur;
    if (!blur.present())
        return false;
    int *const fields[] = {&blur.amount, &blur.focus, &blur.range, &blur.transition};
    *fields[field] = value;
    // After every spot's fields.
    return changeLensBlur(blur, retouchGesture(Adjustments::MaxSpots, 0) + field);
}

int EditSession::depthAt(double x, double y) const {
    if (m_library.selected() < 0)
        return -1;
    const auto &photo = m_library.selectedPhoto();
    const QImage &map = photo.edits().lensBlur.map;
    if (map.isNull() || !(x >= 0 && x <= 1 && y >= 0 && y <= 1))
        return -1;
    const auto point = ShownPhoto(photo).unturned(x, y);
    if (!point)
        return -1;
    // The map covers the unturned photo; its pixel under the point, as Focus counts (100 nearest).
    const int mx = std::clamp(int(point->x() / photo.size.width() * map.width()), 0, map.width() - 1);
    const int my = std::clamp(int(point->y() / photo.size.height() * map.height()), 0, map.height() - 1);
    return int(std::lround(map.constScanLine(my)[mx] * 100.0 / 255.0));
}

bool EditSession::focusAt(double x, double y) {
    const int depth = depthAt(x, y);
    if (depth < 0 || !editable())
        return false;
    Adjustments::LensBlur blur = m_library.selectedPhoto().edits().lensBlur;
    blur.focus = depth;
    return changeLensBlur(blur);
}

bool EditSession::removeLensBlur() {
    if (!editable() || !m_library.selectedPhoto().edits().lensBlur.present())
        return false;
    return changeLensBlur({});
}

QImage EditSession::depthView() const {
    settle();
    if (m_depthViewRevision == m_revision)
        return m_depthView;
    m_depthViewRevision = m_revision;
    m_depthView = {};
    if (m_library.selected() < 0)
        return m_depthView;
    const auto &photo = m_library.selectedPhoto();
    const auto &edits = photo.edits();
    const QImage developed = m_originals.developedPreview();
    if (!edits.lensBlur.present() || developed.isNull())
        return m_depthView;
    // At the preview's size, unturned as the map is, then turned and cropped as the photo is.
    const QImage depth = edits.lensBlur.map.scaled(developed.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                             .convertToFormat(QImage::Format_Grayscale8);
    QImage view(depth.size(), QImage::Format_RGB32);
    std::array<QRgb, 256> colors{};
    for (int v = 0; v < 256; ++v) {
        const bool sharp = lensblur::strength(edits.lensBlur, v / 255.0) <= 0;
        colors[std::size_t(v)] = sharp ? qRgb(v / 2, 128 + v / 2, v / 2) : qRgb(v, v, v);
    }
    // With brushes (slice 2), a pixel is green where the brushed strength is 0: painted Focus at full,
    // or sharp by depth with no Blur painted; painted Blur shows gray even in the sharp band.
    const bool brushed = edits.lensBlur.brushed();
    const auto focused = brushed ? masks::brushWeights(edits.lensBlur.focusBrush, depth.size()) : nullptr;
    const auto blurred = brushed ? masks::brushWeights(edits.lensBlur.blurBrush, depth.size()) : nullptr;
    for (int y = 0; y < depth.height(); ++y) {
        const uchar *in = depth.constScanLine(y);
        auto *out = reinterpret_cast<QRgb *>(view.scanLine(y));
        for (int x = 0; x < depth.width(); ++x) {
            const int v = in[x];
            if (!brushed) {
                out[x] = colors[v];
                continue;
            }
            const double s = lensblur::strength(edits.lensBlur, v / 255.0);
            const double b = blurred(x, y), f = focused(x, y);
            const bool sharp = (s + (1 - s) * b) * (1 - f) <= 0;
            out[x] = sharp ? qRgb(v / 2, 128 + v / 2, v / 2) : qRgb(v, v, v);
        }
    }
    m_depthView = cropPhoto(orientPhoto(view, edits), edits.crop, rotatedSize(photo.size, edits.rotation));
    return m_depthView;
}

int EditSession::beginDepthStroke(int brush, double x, double y, double size, int feather, int flow, bool erase) {
    finishAdjustment();
    if (!editable() || brush < 0 || brush > 1 || !(size >= Mask::MinBrushSize && size <= Mask::MaxBrushSize) ||
        feather < 0 || feather > Mask::MaxFeather || flow < Mask::MinFlow || flow > Mask::MaxFlow)
        return -1;
    auto &photo = m_library.selectedPhoto();
    auto edits = photo.edits();
    if (!edits.lensBlur.present())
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
    (brush == 0 ? edits.lensBlur.focusBrush : edits.lensBlur.blurBrush).strokes.push_back(stroke);
    if (!edits.lensBlur.valid()) {
        emit statusChanged(34);
        return 1;
    }
    // One step, kept in place as the stroke grows, and developed when it ends.
    photo.pushEdits(edits);
    m_activeControl = retouchGesture(Adjustments::MaxSpots, 0) + 4 + brush;
    m_depthStroke = brush;
    emit activeControlChanged();
    return 0;
}

int EditSession::extendDepthStroke(double x, double y) {
    const int brush = m_depthStroke;
    if (brush < 0 || m_activeControl != retouchGesture(Adjustments::MaxSpots, 0) + 4 + brush || !editable())
        return -1;
    auto &photo = m_library.selectedPhoto();
    auto edits = photo.edits();
    auto &strokes = (brush == 0 ? edits.lensBlur.focusBrush : edits.lensBlur.blurBrush).strokes;
    if (strokes.empty())
        return -1;
    const ShownPhoto shown(photo);
    const auto point = shown.unturned(x, y);
    // A point no point of the photo is shown at is passed over.
    if (!point)
        return 2;
    auto &stroke = strokes.back();
    const QPointF at = brushPoint(clampedFraction(shown.fraction(*point)));
    const QPointF step = shown.pixels(at) - shown.pixels(stroke.points.back());
    if (std::hypot(step.x(), step.y()) < stroke.size * shown.halfDiagonal() / 2)
        return 2;
    stroke.points.push_back(at);
    if (!edits.lensBlur.valid()) {
        // The stroke ends here, kept as it was: the rest of the drag adds nothing.
        emit statusChanged(34);
        finishAdjustment();
        return 1;
    }
    photo.history[photo.step] = edits;
    return 0;
}
