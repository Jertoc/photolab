// Retouching (issue #24): the open photo's heal, clone, red eye, and pet eye spots, and their circles
// on the photo as shown.
#include "editsession.h"

#include "imaging/develop.h"
#include "imaging/masks.h"
#include "imaging/retouch.h"
#include "lookstore.h"
#include "offlineoriginals.h"
#include "photolibrary.h"

#include <QPointF>
#include <QTransform>
#include <algorithm>
#include <cmath>

namespace {
using Spot = Adjustments::Spot;

// Where a point of the unturned photo, in its full-size pixels, is shown, as fractions of the turned,
// warped, and cropped photo; and back. As the masks' handles (maskedit.cpp).
struct Shown {
    QSizeF size;
    QRectF crop;
    QTransform forward;
    const Adjustments &edits;

    explicit Shown(const PhotoLibrary::Photo &photo) : size(photo.size), edits(photo.edits()) {
        forward = masks::orientTransform(size, edits);
        const QSize canvas = rotatedSize(photo.size, edits.rotation);
        crop = edits.crop.isEmpty() ? QRectF(QPointF(0, 0), QSizeF(canvas)) : QRectF(edits.crop);
    }
    double halfDiagonal() const { return 0.5 * std::hypot(size.width(), size.height()); }
    QPointF fraction(QPointF pixels) const { return {pixels.x() / size.width(), pixels.y() / size.height()}; }
    std::optional<QPointF> shown(QPointF pixel) const {
        const double denominator = forward.m13() * pixel.x() + forward.m23() * pixel.y() + forward.m33();
        if (!(denominator > 1e-9))
            return std::nullopt;
        const QPointF p = forward.map(pixel) - crop.topLeft();
        return QPointF(p.x() / crop.width(), p.y() / crop.height());
    }
    std::optional<QPointF> unturned(double x, double y) const {
        if (!std::isfinite(x) || !std::isfinite(y))
            return std::nullopt;
        return masks::unorientPoint(crop.topLeft() + QPointF(x * crop.width(), y * crop.height()), size, edits);
    }
    QVariant point(QPointF pixel) const {
        const auto p = shown(pixel);
        return p ? QVariant(*p) : QVariant();
    }
    // A circle in the unturned photo, as shown: through the turns, flips, straighten, perspective,
    // and crop, so it may show as an ellipse.
    QVariantList circle(QPointF center, double radius) const {
        QVariantList points;
        for (int i = 0; i <= 32; ++i) {
            const double t = i / 32.0 * 2 * M_PI;
            if (const auto p = shown(center + QPointF(radius * std::cos(t), radius * std::sin(t))))
                points.append(*p);
        }
        return points;
    }
};

// On the photo, to a millionth, so a recipe stays short and reads back exactly.
QPointF onPhoto(QPointF p) {
    return {std::round(std::clamp(p.x(), 0.0, 1.0) * 1e6) / 1e6, std::round(std::clamp(p.y(), 0.0, 1.0) * 1e6) / 1e6};
}

double spotSize(double size) {
    return std::round(std::clamp(size, Spot::MinSize, Spot::MaxSize) * 1e6) / 1e6;
}
}  // namespace

int EditSession::retouchGesture(int index, int field) {
    // After every mask's fields: eight fields a spot.
    return maskGesture(Adjustments::MaxMasks, 0) + index * 8 + field;
}

bool EditSession::changeSpots(std::vector<Adjustments::Spot> spots, int gesture) {
    auto &photo = m_library.selectedPhoto();
    auto edits = photo.edits();
    // A newer Photo Lab's spots are kept as they are: this build can't edit them, nor add beside them.
    if (edits.hasUnknownRetouch())
        return false;
    if (edits.spots == spots)
        return true;
    edits.spots = std::move(spots);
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

QVariantList EditSession::spots() const {
    QVariantList list;
    if (m_library.selected() < 0)
        return list;
    for (const auto &spot : m_library.selectedPhoto().edits().spots) {
        switch (spot.type) {
        case Spot::Heal:
        case Spot::Clone:
            list.append(QVariantMap{{"type", spot.type == Spot::Heal ? "heal" : "clone"},
                                    {"size", spot.size},
                                    {"feather", spot.feather},
                                    {"opacity", spot.opacity}});
            break;
        case Spot::RedEye:
            list.append(QVariantMap{{"type", "redeye"}, {"size", spot.size}, {"pupil", spot.pupil}, {"darken", spot.darken}});
            break;
        case Spot::PetEye:
            list.append(QVariantMap{{"type", "peteye"}, {"size", spot.size}, {"pupil", spot.pupil},
                                    {"catchlight", spot.catchlight}});
            break;
        }
    }
    return list;
}

bool EditSession::retouchUnknown() const {
    return m_library.selected() >= 0 && m_library.selectedPhoto().edits().hasUnknownRetouch();
}

QVariantList EditSession::spotShapes() const {
    QVariantList list;
    if (m_library.selected() < 0)
        return list;
    const auto &photo = m_library.selectedPhoto();
    if (photo.size.isEmpty())
        return list;
    const Shown shown(photo);
    for (const auto &spot : photo.edits().spots) {
        // The source where develop takes it from, moved into the photo.
        const retouch::Placement place = retouch::placement(spot, photo.size);
        static const char *const types[] = {"heal", "clone", "redeye", "peteye"};
        QVariantMap shape{{"type", types[spot.type]},
                          {"target", shown.point(place.target)},
                          {"outline", shown.circle(place.target, place.radius)}};
        if (spot.hasSource()) {
            shape.insert("source", shown.point(place.source));
            shape.insert("sourceOutline", shown.circle(place.source, place.radius));
        } else {
            shape.insert("pupilOutline", shown.circle(place.target, place.radius * spot.pupil / Spot::MaxPupil));
        }
        list.append(shape);
    }
    return list;
}

QImage EditSession::retouchBase() const {
    if (m_library.selected() < 0)
        return {};
    Adjustments without = m_library.selectedPhoto().edits();
    without.spots.clear();
    without.masks.clear();
    without.lensBlur = {};
    without.clearGeometry();
    // As the preview develops it: a look not read yet is left out there too.
    const DeferLookReads deferred;
    return developUnturnedPhoto(m_originals.developedPreview(), without);
}

int EditSession::addSpot(double x, double y, double size, int type, int feather, int opacity, int pupil, int darken,
                         bool catchlight) {
    finishAdjustment();
    if (!editable() || type < Spot::Heal || type > Spot::PetEye || !(size >= Spot::MinSize) ||
        !(size <= Spot::MaxSize) || feather < 0 || feather > Spot::MaxFeather || opacity < 0 ||
        opacity > Spot::MaxOpacity || pupil < Spot::MinPupil || pupil > Spot::MaxPupil || darken < 0 ||
        darken > Spot::MaxDarken)
        return -1;
    const auto &photo = m_library.selectedPhoto();
    if (photo.edits().hasUnknownRetouch() || photo.size.isEmpty())
        return -1;
    auto spots = photo.edits().spots;
    if (spots.size() >= std::size_t(Adjustments::MaxSpots)) {
        emit statusChanged(32);
        return -1;
    }
    const Shown shown(photo);
    const auto point = shown.unturned(x, y);
    if (!point)
        return -1;
    Spot spot;
    spot.type = Spot::Type(type);
    spot.target = onPhoto(shown.fraction(*point));
    spot.size = spotSize(size);
    spot.feather = feather;
    spot.opacity = opacity;
    spot.pupil = pupil;
    spot.darken = darken;
    spot.catchlight = catchlight;
    if (spot.isEye()) {
        // No source to look for.
        spot.source = spot.target;
        spots.push_back(spot);
        if (!spot.valid() || !changeSpots(spots))
            return -1;
        return int(spots.size()) - 1;
    }
    // The source: the best match nearby on the photo developed without retouching, at the preview's
    // size, so placing a spot takes the time of a preview, not an export.
    const QImage base = retouchBase();
    if (base.isNull())
        return -1;
    const QPointF at(spot.target.x() * base.width(), spot.target.y() * base.height());
    const QPointF found = retouch::findSource(base, at, spot.size * 0.5 * std::hypot(base.width(), base.height()));
    spot.source = onPhoto(QPointF(found.x() / base.width(), found.y() / base.height()));
    if (!spot.valid())
        return -1;
    spots.push_back(spot);
    if (!changeSpots(spots))
        return -1;
    return int(spots.size()) - 1;
}

bool EditSession::removeSpot(int index) {
    if (!editable())
        return false;
    auto spots = m_library.selectedPhoto().edits().spots;
    if (index < 0 || std::size_t(index) >= spots.size())
        return false;
    spots.erase(spots.begin() + index);
    return changeSpots(spots);
}

bool EditSession::moveSpot(int index, bool source, double x, double y) {
    if (!editable())
        return false;
    const auto &photo = m_library.selectedPhoto();
    auto spots = photo.edits().spots;
    if (index < 0 || std::size_t(index) >= spots.size() || photo.size.isEmpty() ||
        (source && !spots[index].hasSource()))
        return false;
    const Shown shown(photo);
    const auto point = shown.unturned(x, y);
    if (!point)
        return false;
    (source ? spots[index].source : spots[index].target) = onPhoto(shown.fraction(*point));
    if (!spots[index].hasSource())
        spots[index].source = spots[index].target;
    return changeSpots(spots, retouchGesture(index, source ? 1 : 0));
}

bool EditSession::setSpotSize(int index, double size) {
    if (!editable() || !(size >= Spot::MinSize) || !(size <= Spot::MaxSize))
        return false;
    auto spots = m_library.selectedPhoto().edits().spots;
    if (index < 0 || std::size_t(index) >= spots.size())
        return false;
    spots[index].size = spotSize(size);
    return changeSpots(spots, retouchGesture(index, 2));
}

bool EditSession::setSpotFeather(int index, int feather) {
    if (!editable() || feather < 0 || feather > Spot::MaxFeather)
        return false;
    auto spots = m_library.selectedPhoto().edits().spots;
    if (index < 0 || std::size_t(index) >= spots.size() || !spots[index].hasSource())
        return false;
    spots[index].feather = feather;
    return changeSpots(spots, retouchGesture(index, 3));
}

bool EditSession::setSpotOpacity(int index, int opacity) {
    if (!editable() || opacity < 0 || opacity > Spot::MaxOpacity)
        return false;
    auto spots = m_library.selectedPhoto().edits().spots;
    if (index < 0 || std::size_t(index) >= spots.size() || !spots[index].hasSource())
        return false;
    spots[index].opacity = opacity;
    return changeSpots(spots, retouchGesture(index, 4));
}

bool EditSession::setSpotType(int index, int type) {
    if (!editable() || type < Spot::Heal || type > Spot::PetEye)
        return false;
    auto spots = m_library.selectedPhoto().edits().spots;
    if (index < 0 || std::size_t(index) >= spots.size())
        return false;
    // Within its family: an eye spot has no source to become a heal, nor a heal a pupil.
    Spot changed = spots[index];
    changed.type = Spot::Type(type);
    if (changed.hasSource() != spots[index].hasSource())
        return false;
    spots[index] = changed;
    return changeSpots(spots);
}

bool EditSession::setSpotPupil(int index, int pupil) {
    if (!editable() || pupil < Spot::MinPupil || pupil > Spot::MaxPupil)
        return false;
    auto spots = m_library.selectedPhoto().edits().spots;
    if (index < 0 || std::size_t(index) >= spots.size() || !spots[index].isEye())
        return false;
    spots[index].pupil = pupil;
    return changeSpots(spots, retouchGesture(index, 5));
}

bool EditSession::setSpotDarken(int index, int darken) {
    if (!editable() || darken < 0 || darken > Spot::MaxDarken)
        return false;
    auto spots = m_library.selectedPhoto().edits().spots;
    if (index < 0 || std::size_t(index) >= spots.size() || spots[index].type != Spot::RedEye)
        return false;
    spots[index].darken = darken;
    return changeSpots(spots, retouchGesture(index, 6));
}

bool EditSession::setSpotCatchlight(int index, bool catchlight) {
    if (!editable())
        return false;
    auto spots = m_library.selectedPhoto().edits().spots;
    if (index < 0 || std::size_t(index) >= spots.size() || spots[index].type != Spot::PetEye)
        return false;
    spots[index].catchlight = catchlight;
    return changeSpots(spots);
}
