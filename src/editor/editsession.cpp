#include "editsession.h"

#include "lookstore.h"

#include "imaging/editfields.h"

#include <QDateTime>
#include <QEventLoopLocker>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QMutex>
#include <QThread>
#include <QTransform>
#include <QUuid>
#include <QtConcurrentRun>
#include <algorithm>
#include <cmath>
#include <array>
#include <functional>
#include <memory>
#include <tuple>

#include "catalogsession.h"
#include "exportfile.h"
#include "filepicker.h"
#include "imaging/autotone.h"
#include "imaging/calibration.h"
#include "imaging/curves.h"
#include "imaging/develop.h"
#include "imaging/masks.h"
#include "imaging/lens.h"
#include "imaging/lensprofile.h"
#include "imaging/photo_io.h"
#include "imaging/retouch.h"
#include "imaging/spotview.h"
#include "importcopy.h"
#include "metadatacontroller.h"
#include "offlineoriginals.h"
#include "offlinepreview.h"
#include "profilestore.h"
#include "originalcheck.h"
#include "photolibrary.h"
#include "storedpreview.h"

EditSession::EditSession(PhotoLibrary &library, CatalogSession &catalog, const OfflineOriginals &originals)
    : m_library(library), m_catalog(catalog), m_originals(originals) {}

QSize EditSession::dimensions() const {
    if (m_library.selected() < 0)
        return {};
    const auto &photo = m_library.selectedPhoto();
    return photo.edits().crop.isEmpty() ? rotatedSize(photo.size, photo.edits().rotation) : photo.edits().crop.size();
}

QSize EditSession::uncroppedSize() const {
    if (m_library.selected() < 0)
        return {};
    const auto &photo = m_library.selectedPhoto();
    return rotatedSize(photo.size, photo.edits().rotation);
}

int EditSession::straighten() const {
    return m_library.selected() < 0 ? 0 : m_library.selectedPhoto().edits().straighten;
}

bool EditSession::flipHorizontal() const {
    return m_library.selected() >= 0 && m_library.selectedPhoto().edits().flipHorizontal;
}

bool EditSession::flipVertical() const {
    return m_library.selected() >= 0 && m_library.selectedPhoto().edits().flipVertical;
}

int EditSession::perspectiveVertical() const {
    return m_library.selected() < 0 ? 0 : m_library.selectedPhoto().edits().perspectiveVertical;
}

int EditSession::perspectiveHorizontal() const {
    return m_library.selected() < 0 ? 0 : m_library.selectedPhoto().edits().perspectiveHorizontal;
}

namespace {
PhotoWarp clampedWarp(PhotoWarp warp) {
    return {std::clamp(warp.straighten, -Adjustments::MaxStraighten, Adjustments::MaxStraighten),
            std::clamp(warp.vertical, -Adjustments::MaxPerspective, Adjustments::MaxPerspective),
            std::clamp(warp.horizontal, -Adjustments::MaxPerspective, Adjustments::MaxPerspective)};
}

void setGeometry(Adjustments &edits, const EditSession::Geometry &geometry) {
    const PhotoWarp warp = clampedWarp({geometry.straighten, geometry.perspectiveVertical, geometry.perspectiveHorizontal});
    edits.straighten = warp.straighten;
    edits.perspectiveVertical = warp.vertical;
    edits.perspectiveHorizontal = warp.horizontal;
    edits.flipHorizontal = geometry.flipHorizontal;
    edits.flipVertical = geometry.flipVertical;
}
}  // namespace

void EditSession::previewGeometry(const Geometry &geometry) {
    if (m_library.selected() < 0)
        return;
    m_pendingGeometry = geometry;
    m_pendingFor = m_library.selectedPhoto().key();
    updatePendingPreview();
}

void EditSession::clearPreviewGeometry() {
    if (!m_pendingGeometry)
        return;
    m_pendingGeometry.reset();
    m_pendingPreview = {};
    ++m_cropRevision;
    emit cropPreviewChanged();
}

void EditSession::updatePendingPreview() {
    // Tried on one photo only: another photo opening ends it.
    if (m_library.selected() < 0 || m_library.selectedPhoto().key() != m_pendingFor) {
        m_pendingGeometry.reset();
        m_pendingPreview = {};
    } else {
        Adjustments tried = m_library.selectedPhoto().edits();
        setGeometry(tried, *m_pendingGeometry);
        m_pendingPreview = applyGeometry(m_basePreview, tried);
    }
    ++m_cropRevision;
    emit cropPreviewChanged();
}

QRectF EditSession::constrainCropRect(const QRectF &rect, PhotoWarp warp, QSize aspect) const {
    const QSize size = uncroppedSize();
    if (size.isEmpty() || !qIsFinite(rect.x()) || !qIsFinite(rect.y()) || !qIsFinite(rect.width()) || !qIsFinite(rect.height()))
        return {0, 0, 1, 1};
    const QRectF bounded = rect.intersected(QRectF(0, 0, 1, 1));
    QRect pixels;
    if (!bounded.isEmpty()) {
        const int x = qRound(bounded.left() * size.width()), y = qRound(bounded.top() * size.height());
        pixels = QRect(x, y, std::max(1, qRound(bounded.right() * size.width()) - x),
                       std::max(1, qRound(bounded.bottom() * size.height()) - y));
    }
    const QSize locked = Adjustments::reducedAspect(aspect.width(), aspect.height());
    QRect kept = constrainCrop(pixels, size, clampedWarp(warp), Adjustments::validAspect(locked) ? locked : QSize());
    if (kept.isEmpty())
        kept = QRect(QPoint(), size);
    return {double(kept.x()) / size.width(), double(kept.y()) / size.height(), double(kept.width()) / size.width(),
            double(kept.height()) / size.height()};
}

bool EditSession::cropFits(const QRectF &rect, PhotoWarp warp) const {
    const QSize size = uncroppedSize();
    if (size.isEmpty() || !rect.isValid())
        return false;
    // In pixels rounded outward, so a box that fits here still fits once applied.
    const QRect pixels = QRectF(rect.x() * size.width(), rect.y() * size.height(), rect.width() * size.width(),
                                rect.height() * size.height()).toAlignedRect();
    return cropInsidePhoto(pixels & QRect(QPoint(), size), size, clampedWarp(warp));
}

QPointF EditSession::warpPoint(QPointF point, PhotoWarp warp) const {
    const QSizeF size = uncroppedSize();
    if (size.isEmpty())
        return point;
    const QPointF shown = ::warpPoint(QPointF(point.x() * size.width(), point.y() * size.height()), size, clampedWarp(warp));
    return {shown.x() / size.width(), shown.y() / size.height()};
}

std::optional<QPointF> EditSession::unwarpPoint(QPointF shown, PhotoWarp warp) const {
    const QSizeF size = uncroppedSize();
    if (size.isEmpty())
        return std::nullopt;
    const auto point = ::unwarpPoint(QPointF(shown.x() * size.width(), shown.y() * size.height()), size, clampedWarp(warp));
    if (!point)
        return std::nullopt;
    return QPointF(point->x() / size.width(), point->y() / size.height());
}

PhotoWarp EditSession::solveGuides(const QList<GuideLine> &lines, PhotoWarp start, WarpAxes axes,
                                   WarpAxes *solved) const {
    const QSizeF size = uncroppedSize();
    QList<GuideLine> pixels;
    for (const auto &line : lines)
        pixels << GuideLine{QPointF(line.from.x() * size.width(), line.from.y() * size.height()),
                            QPointF(line.to.x() * size.width(), line.to.y() * size.height()), line.upright};
    return ::solveGuides(pixels, size, clampedWarp(start), axes, solved);
}

QSize EditSession::cropAspect() const {
    return m_library.selected() < 0 ? QSize() : m_library.selectedPhoto().edits().cropAspect;
}

QRectF EditSession::cropRect() const {
    const QRectF full(0, 0, 1, 1);
    if (m_library.selected() < 0 || m_library.selectedPhoto().edits().crop.isEmpty())
        return full;
    const auto &photo = m_library.selectedPhoto();
    const auto size = rotatedSize(photo.size, photo.edits().rotation);
    const auto rect = photo.edits().crop;
    return {double(rect.x()) / size.width(), double(rect.y()) / size.height(),
            double(rect.width()) / size.width(), double(rect.height()) / size.height()};
}

QVariantList EditSession::values() const {
    QVariantList list;
    const Adjustments edits = m_library.selected() < 0 ? Adjustments{} : m_library.selectedPhoto().edits();
    for (int value : edits.values)
        list.append(value);
    return list;
}

QVariantList EditSession::curves() const {
    QVariantList list;
    const Adjustments edits = m_library.selected() < 0 ? Adjustments{} : m_library.selectedPhoto().edits();
    for (const auto &curve : edits.curves) {
        QVariantList points;
        for (const QPoint p : curve)
            points.append(QVariant(QVariantList{p.x(), p.y()}));
        list.append(QVariant(points));
    }
    return list;
}

QVariantList EditSession::sampledColors() const {
    QVariantList list;
    const Adjustments edits = m_library.selected() < 0 ? Adjustments{} : m_library.selectedPhoto().edits();
    for (const auto &color : edits.sampledColors) {
        QVariantMap entry;
        const auto fields = color.fields();
        for (int f = 0; f < Adjustments::SampledColor::FieldCount; ++f)
            entry.insert(QLatin1String(Adjustments::SampledColor::keys[f]), fields[f]);
        entry.insert("color", QColor::fromHsvF(color.hue / 360.0, color.saturation / 100.0, color.value / 100.0));
        list.append(entry);
    }
    return list;
}

bool EditSession::canUndo() const {
    return m_originals.sourceReady() && m_library.selectedPhoto().step > 0;
}

bool EditSession::canRedo() const {
    return m_originals.sourceReady() && m_library.selectedPhoto().step + 1 < m_library.selectedPhoto().history.size();
}

bool EditSession::dirty() const {
    return std::any_of(m_library.photos().cbegin(), m_library.photos().cend(), [](const PhotoLibrary::Photo &photo) {
        return !(photo.edits() == photo.exported);
    });
}

QStringList EditSession::controlLabels() {
    QStringList labels;
    for (const auto &row : adjustmentTable)
        labels << QString::fromUtf8(row.label);
    return labels;
}

int EditSession::controlMinimum(int control) {
    return control >= 0 && control < Adjustments::Count ? adjustmentTable[control].minimum : 0;
}

int EditSession::controlMaximum(int control) {
    return control >= 0 && control < Adjustments::Count ? adjustmentTable[control].maximum : 0;
}

QUrl EditSession::suggestedExport(const QString &nameTemplate) const {
    if (m_library.selected() < 0)
        return {};
    const auto &photo = m_library.selectedPhoto();
    const QFileInfo info(photo.path);
    // The capture time export embeds: the override, else the file's own.
    QString capturedAt = photo.metadata.captureOverride;
    if (capturedAt.isEmpty() && photo.source && photo.source->readOk)
        capturedAt = photo.source->capturedAt;
    const QString path = availableExportPath(info.absolutePath(), nameTemplate,
                                             {info.completeBaseName(), capturedAt, photo.metadata.title}, "jpg");
    return path.isEmpty() ? QUrl() : QUrl::fromLocalFile(path);
}

void EditSession::forgetSelection() {
    m_exportSelection = -1;
    m_activeControl = -1;
    m_beforeGesture.reset();
    m_depthStroke = -1;
    // Another catalog's photos: nothing of the last paste is here to undo. The copy stays.
    m_lastPaste.clear();
}

void EditSession::setDetailZoom(bool enabled, bool original) {
    const DetailMode mode = !enabled ? Fit : original ? OriginalPixels : EditedPixels;
    if (mode == m_detailMode)
        return;
    m_detailMode = mode;
    updateDetail();
}

QString EditSession::detailKey() const {
    if (m_detailMode == Fit || m_library.selected() < 0)
        return {};
    return m_catalog.path() + '\n' + m_library.selectedPhoto().key() + '\n' + QString::number(int(m_detailMode));
}

Adjustments EditSession::detailFrame() const {
    if (m_detailMode != EditedPixels || m_library.selected() < 0)
        return {};
    return frameOf(m_library.selectedPhoto().edits());
}

Adjustments EditSession::frameOf(const Adjustments &edits) {
    // What places the photo's pixels in an image of it: its turns, geometry, crop, and lens. Tone,
    // masks, spots, and effects change pixels in place.
    Adjustments frame;
    frame.rotation = edits.rotation;
    frame.straighten = edits.straighten;
    frame.flipHorizontal = edits.flipHorizontal;
    frame.flipVertical = edits.flipVertical;
    frame.perspectiveVertical = edits.perspectiveVertical;
    frame.perspectiveHorizontal = edits.perspectiveHorizontal;
    frame.crop = edits.crop;
    for (const auto c : {Adjustments::LensDistortion, Adjustments::LensVignetting, Adjustments::LensVignettingMidpoint,
                         Adjustments::FringeRedCyan, Adjustments::FringeBlueYellow})
        frame.values[c] = edits.values[c];
    frame.lensProfile = edits.lensProfile;
    return frame;
}

void EditSession::updateDetail() {
    ++m_detailGeneration;
    // The same photo in the same mode and frame keeps its image until the new one is ready: an
    // image of another frame (a turn, the geometry, the crop, or the lens changed, by an edit, undo,
    // paste, or snapshot) would put the spots, and a click, in the wrong place, so it goes at once.
    const QString key = detailKey();
    if (key.isEmpty() || key != m_detailShownKey || !(detailFrame() == m_detailShownFrame)) {
        m_detailImage = {};
        m_detailShownKey.clear();
        m_detailSpotView = {};
        ++m_detailRevision;
    }
    m_detailFailed = false;
    emit detailChanged();
    loadDetail();
}

QImage EditSession::spotView(int threshold) const {
    settle();
    if (m_spotView.revision != m_revision || m_spotView.threshold != threshold) {
        m_spotView = {spotview::visualize(m_preview, threshold), m_revision, threshold};
    }
    return m_spotView.image;
}

void EditSession::releaseSpotViews() {
    m_spotView = {};
    m_detailSpotView = {};
    // A view under way is dropped when it finishes, rather than held again.
    m_detailSpotWanted.reset();
}

namespace edit_session_testing {
namespace {
QMutex detailHookMutex;
std::function<void()> detailHook;
QMutex overlayHookMutex;
std::function<void(const char *)> overlayHook;
}
void setDetailHook(std::function<void()> hook) {
    QMutexLocker lock(&detailHookMutex);
    detailHook = std::move(hook);
}
void setOverlayHook(std::function<void(const char *)> hook) {
    QMutexLocker lock(&overlayHookMutex);
    overlayHook = std::move(hook);
}
void overlayStarts(const char *what) {
    std::function<void(const char *)> hook;
    {
        QMutexLocker lock(&overlayHookMutex);
        hook = overlayHook;
    }
    if (hook)
        hook(what);
}
}  // namespace edit_session_testing

QImage EditSession::detailSpotView(int threshold) const {
    const bool views = m_noWait > 0 && QThread::currentThread() == thread();
    if (m_detailSpotView.revision == m_detailRevision && m_detailSpotView.threshold == threshold) {
        // The views want the one held now: a view they asked for before, still under way, is dropped
        // when it finishes rather than replacing this one. A direct read leaves what they want alone.
        if (views)
            m_detailSpotWanted.reset();
        return m_detailSpotView.image;
    }
    // The views ask within NoWait (issue #273): a full-size view takes tens of milliseconds, so it is
    // made on a worker, and the view held meanwhile is of an image in the same place (updateDetail lets
    // it go when the place changes). Code reading it directly gets it at once.
    if (views && !m_detailImage.isNull()) {
        m_detailSpotWanted = std::make_pair(m_detailRevision, threshold);
        startDetailSpotView();
        return m_detailSpotView.image;
    }
    if (!m_detailImage.isNull())
        edit_session_testing::overlayStarts("detailSpots");
    m_detailSpotView = {spotview::visualize(m_detailImage, threshold), m_detailRevision, threshold};
    return m_detailSpotView.image;
}

void EditSession::startDetailSpotView() const {
    if (m_detailSpotWorker || !m_detailSpotWanted)
        return;
    const int revision = m_detailSpotWanted->first, threshold = m_detailSpotWanted->second;
    // Its image has gone: the views ask again for the next one's.
    if (revision != m_detailRevision || m_detailImage.isNull()) {
        m_detailSpotWanted.reset();
        return;
    }
    auto *self = const_cast<EditSession *>(this);
    auto *watcher = new QFutureWatcher<QImage>(self);
    m_detailSpotWorker = watcher;
    // The watcher is the session's child: destroyed with it, it never calls back.
    connect(watcher, &QFutureWatcherBase::finished, self, [self, watcher, revision, threshold] {
        watcher->deleteLater();
        self->m_detailSpotWorker = nullptr;
        // Kept only while it is still what the views want of the image shown: a view of an image or a
        // threshold replaced since is dropped, and the one wanted now is made next.
        if (self->m_detailSpotWanted == std::make_pair(revision, threshold) && revision == self->m_detailRevision) {
            self->m_detailSpotWanted.reset();
            self->m_detailSpotView = {watcher->result(), revision, threshold};
            ++self->m_overlayRevision;
            emit self->overlayChanged();
        }
        self->startDetailSpotView();
    });
    // Only its own copy of the image crosses to the worker; neither side writes to it.
    watcher->setFuture(QtConcurrent::run([image = m_detailImage, threshold] {
        edit_session_testing::overlayStarts("detailSpots");
        return spotview::visualize(image, threshold);
    }));
}

void EditSession::loadDetail() {
    if (m_loadingDetail || m_detailMode == Fit || !m_originals.sourceReady())
        return;

    m_loadingDetail = true;
    const auto &photo = m_library.selectedPhoto();
    auto *watcher = new QFutureWatcher<QImage>(this);
    connect(watcher, &QFutureWatcherBase::finished, this,
            [this, watcher, generation = m_detailGeneration, key = detailKey(), frame = detailFrame()] {
        m_loadingDetail = false;
        if (generation == m_detailGeneration) {
            m_detailImage = watcher->result();
            m_detailFailed = m_detailImage.isNull();
            m_detailShownKey = m_detailFailed ? QString() : key;
            m_detailShownFrame = frame;
            m_detailShownGeneration = generation;
            // The spot view held stays until the new image's is made (issue #273): updateDetail let
            // it go already if this image lies elsewhere. A failed load has nothing to lie over.
            if (m_detailFailed)
                m_detailSpotView = {};
            ++m_detailRevision;
            emit detailChanged();
        } else {
            // Changes made during rendering require only the latest image.
            loadDetail();
        }
        watcher->deleteLater();
    });
    watcher->setFuture(QtConcurrent::run([path = photo.path, size = photo.size,
                                         oriented = photo.pngExifOrientation,
                                         edits = photo.edits(), mode = m_detailMode,
                                         id = photo.id, catalog = m_catalog.path()] {
        std::function<void()> hook;
        {
            QMutexLocker lock(&edit_session_testing::detailHookMutex);
            hook = edit_session_testing::detailHook;
        }
        if (hook)
            hook();
        QFileInfo info(path);
        info.stat();
        if (!sourceMatches(catalog, id, readOfflinePreview(catalog, id, false), info))
            return QImage{};
        // The original's own pixels are in the built-in color, as Original shows them; a missing
        // profile leaves the edit in it too, under the notice.
        const ChosenCameraProfile profile = mode != OriginalPixels && takesCameraProfile(path)
                                                ? chosenCameraProfile(edits.cameraProfile)
                                                : ChosenCameraProfile{};
        const QImage source = readPhoto(path, oriented, false, ExportProfile::SRgb, profile.get());
        if (source.size() != size || !sameFileVersion(info, QFileInfo(path)))
            return QImage{};
        return mode == OriginalPixels ? source : developPhoto(source, edits);
    }));
}

void EditSession::setCompareKeys(const QStringList &keys) {
    const QStringList pair = keys.size() == 2 && keys[0] != keys[1] &&
        m_library.rowForKey(keys[0]) >= 0 && m_library.rowForKey(keys[1]) >= 0
        ? keys : QStringList{};
    if (pair == m_compareKeys)
        return;
    m_compareKeys = pair;
    ++m_compareGeneration;
    m_compareLoading = !m_compareKeys.isEmpty();
    m_comparePreviews.clear();
    emit compareChanged();
    loadCompare();
}

void EditSession::readLook(const Adjustments::LookChoice &choice) {
    if (m_readingLook == choice.id)
        return;
    m_readingLook = choice.id;
    auto *watcher = new QFutureWatcher<void>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, id = choice.id] {
        watcher->deleteLater();
        if (m_readingLook != id)
            return;
        m_readingLook.clear();
        if (m_library.selected() >= 0 && m_library.selectedPhoto().edits().look.id == id)
            refresh(true);
    });
    watcher->setFuture(QtConcurrent::run([choice] { chosenLook(choice); }));
}

bool EditSession::compareUses(const QString &id) const {
    for (const auto &key : m_compareKeys) {
        const int row = m_library.rowForKey(key);
        if (row >= 0 && (m_library.photo(row).edits().cameraProfile.id == id || m_library.photo(row).edits().look.id == id))
            return true;
    }
    return false;
}

void EditSession::reloadCompare() {
    if (m_compareKeys.isEmpty())
        return;
    ++m_compareGeneration;
    m_compareLoading = true;
    emit compareChanged();
    loadCompare();
}

void EditSession::loadCompare() {
    if (m_compareWorkerActive || m_compareKeys.isEmpty())
        return;

    QList<StoredPreviewSource> photos;
    for (const auto &key : std::as_const(m_compareKeys)) {
        const int row = m_library.rowForKey(key);
        if (row < 0) {
            setCompareKeys({});
            return;
        }
        const auto &photo = m_library.photo(row);
        photos.append({photo.path, photo.id, photo.size, photo.edits(), photo.pngExifOrientation});
    }

    m_compareWorkerActive = true;
    auto *watcher = new QFutureWatcher<QList<QImage>>(this);
    connect(watcher, &QFutureWatcherBase::finished, this,
            [this, watcher, generation = m_compareGeneration] {
        m_compareWorkerActive = false;
        if (generation == m_compareGeneration) {
            m_comparePreviews = watcher->result();
            m_compareLoading = false;
            emit compareChanged();
        } else {
            loadCompare();
        }
        watcher->deleteLater();
    });
    watcher->setFuture(QtConcurrent::run([photos, catalog = m_catalog.path()] {
        QList<QImage> previews;
        for (const auto &photo : photos)
            previews.append(renderStoredPreview(catalog, photo));
        return previews;
    }));
}

void EditSession::refresh(bool rebuildBase) {
    ++m_editRevision;
    dropStaleMaskSample();
    updateDetail();
    if (m_library.selected() < 0) {
        // Nothing to render: shown at once, and a render under way is dropped.
        m_renderShown = m_renderWanted = m_renderWanted + 1;
        m_renderQueued.reset();
        m_rebuildWanted = false;
        m_fullPreview = {};
        m_basePreview = {};
        m_pendingGeometry.reset();
        m_pendingPreview = {};
        m_preview = {};
        m_histogram.clear();
        m_scopes = {};
        ++m_revision;
        m_previewReadyNotified = false;
        emit changed();
        emit previewChanged();
        return;
    }
    const auto &photo = m_library.selectedPhoto();
    RenderInput input;
    input.developed = m_originals.developedPreview();
    input.edits = photo.edits();
    input.size = photo.size;
    // A base asked for by a render not shown yet is still owed.
    m_rebuildWanted = m_rebuildWanted || rebuildBase;
    input.rebuildBase = m_rebuildWanted;
    input.base = m_basePreview;
    input.full = m_fullPreview;
    input.id = ++m_renderWanted;
    startRender(std::move(input));
    emit changed();
    // A new photo, source, or frame can turn previewReady before a render does.
    if (previewReady() != m_previewReadyNotified) {
        m_previewReadyNotified = !m_previewReadyNotified;
        emit previewChanged();
    }
}

EditSession::RenderOutput EditSession::render(const RenderInput &input) {
    RenderOutput output;
    output.id = input.id;
    output.source = input.developed.cacheKey();
    output.frame = layoutOf(input.edits);
    const auto &edits = input.edits;
    if (input.rebuildBase) {
        Adjustments unturned = edits;
        unturned.clearGeometry();
        // A look not read yet is read on a worker, and the photo developed again with it then.
        const DeferLookReads deferred;
        // Only the preview keeps mask layers (issue #22), so moving a mask reuses them.
        const masks::CacheLayers cacheLayers;
        output.base = developBasePhoto(input.developed, unturned);
        output.lookDeferred = deferred.skipped();
        output.full = applyGeometry(output.base, edits);
    } else {
        output.base = input.base;
        output.full = input.full;
    }
    // Detail is measured in the original's pixels, which the preview has fewer of.
    const QSize turned = rotatedSize(input.size, edits.rotation);
    const double scale = turned.width() > 0 ? double(output.full.width()) / turned.width() : 1.0;
    output.preview = applyEffects(cropPhoto(output.full, edits.crop, turned), edits, scale);
    output.scopes = readScopes(output.preview);
    const auto &bins = output.scopes.luminance;
    const int peak = *std::max_element(bins.begin(), bins.end());
    for (int bin : bins)
        output.histogram.append(peak ? double(bin) / peak : 0.0);
    return output;
}

namespace edit_session_testing {
namespace {
QMutex renderHookMutex;
std::function<void()> renderHook;
}
void setRenderHook(std::function<void()> hook) {
    QMutexLocker lock(&renderHookMutex);
    renderHook = std::move(hook);
}
}  // namespace edit_session_testing

void EditSession::startRender(RenderInput input) {
    if (m_render) {
        // One render at a time: the latest edits wait for it, and replace any waiting before them.
        m_renderQueued = std::move(input);
        return;
    }
    m_render = new QFutureWatcher<RenderOutput>(this);
    m_renderRunning = input.id;
    connect(m_render, &QFutureWatcherBase::finished, this, [this, watcher = m_render] {
        // Already shown by settle().
        if (watcher != m_render)
            return;
        const RenderOutput output = watcher->result();
        m_render = nullptr;
        watcher->deleteLater();
        showRender(output, false);
        if (auto queued = std::exchange(m_renderQueued, std::nullopt))
            startRender(std::move(*queued));
    });
    m_render->setFuture(QtConcurrent::run([input = std::move(input)] {
        {
            QMutexLocker lock(&edit_session_testing::renderHookMutex);
            if (edit_session_testing::renderHook)
                edit_session_testing::renderHook();
        }
        return render(input);
    }));
}

void EditSession::showRender(const RenderOutput &output, bool deferSignal) {
    // A render overtaken by later edits is dropped: the one for them follows.
    if (output.id <= m_renderShown || output.id != m_renderWanted)
        return;
    m_renderShown = output.id;
    m_shownSource = output.source;
    m_shownFrame = output.frame;
    m_rebuildWanted = false;
    const bool rebuilt = output.base.cacheKey() != m_basePreview.cacheKey();
    m_basePreview = output.base;
    m_fullPreview = output.full;
    m_preview = output.preview;
    m_scopes = output.scopes;
    m_histogram = output.histogram;
    if (output.lookDeferred && m_library.selected() >= 0)
        readLook(m_library.selectedPhoto().edits().look);
    if (m_pendingGeometry && rebuilt)
        updatePendingPreview();
    ++m_revision;
    m_previewReadyNotified = previewReady();
    if (deferSignal)
        QMetaObject::invokeMethod(this, &EditSession::previewChanged, Qt::QueuedConnection);
    else
        emit previewChanged();
}

bool EditSession::previewReady() const {
    return !m_preview.isNull() && m_library.selected() >= 0 &&
           m_shownSource == m_originals.developedPreview().cacheKey() &&
           m_shownFrame == layoutOf(m_library.selectedPhoto().edits());
}

Adjustments EditSession::layoutOf(const Adjustments &edits) {
    // The frame without the lens, whose small warps a slider moves continuously: the view keeps
    // showing the last render while they change.
    Adjustments layout = frameOf(edits);
    for (const auto c : {Adjustments::LensDistortion, Adjustments::LensVignetting, Adjustments::LensVignettingMidpoint,
                         Adjustments::FringeRedCyan, Adjustments::FringeBlueYellow})
        layout.values[c] = Adjustments{}.values[c];
    layout.lensProfile = {};
    return layout;
}

void EditSession::settle() const {
    if (!m_render || m_noWait > 0 || QThread::currentThread() != thread())
        return;
    auto *self = const_cast<EditSession *>(this);
    while (self->m_render) {
        QFutureWatcher<RenderOutput> *watcher = self->m_render;
        // The render runs on its worker; only the wait is here.
        watcher->waitForFinished();
        const RenderOutput output = watcher->result();
        self->m_render = nullptr;
        watcher->deleteLater();
        // Shown now; the signal follows from the event loop, so a binding reading this doesn't loop.
        self->showRender(output, true);
        if (auto queued = std::exchange(self->m_renderQueued, std::nullopt))
            self->startRender(std::move(*queued));
    }
}

void EditSession::queueCurrentEdit() {
    if (!m_catalog.locked() || m_library.selected() < 0)
        return;
    const auto &photo = m_library.selectedPhoto();
    m_catalog.enqueuePhoto(photo);
    m_catalog.queueSave();
}

void EditSession::push(const Adjustments &edits, bool rebuildBase) {
    auto &photo = m_library.selectedPhoto();
    if (photo.edits() == edits)
        return;
    // A step pushed drops the steps to redo, and the oldest of a full history: kept until the gesture ends.
    if (m_activeControl >= 0)
        m_beforeGesture = photo.catalogHistory();
    photo.pushEdits(edits);
    refresh(rebuildBase);
    if (m_activeControl < 0)
        queueCurrentEdit();
}

void EditSession::adjust(int control, int value) {
    if (m_catalog.transfer() || !m_originals.sourceReady() || control < 0 || control >= Adjustments::Count)
        return;
    auto &photo = m_library.selectedPhoto();
    auto edits = photo.edits();
    const auto kind = static_cast<Adjustments::Control>(control);
    value = std::clamp(value, Adjustments::minimum(kind), Adjustments::maximum(kind));
    if (edits.values[control] == value)
        return;
    if (m_activeControl != control)
        finishAdjustment();
    edits.values[control] = value;
    const bool rebuildBase = rebuildsBase(kind);
    if (m_activeControl == control) {
        photo.history[photo.step] = edits;
        refresh(rebuildBase);
    } else {
        m_activeControl = control;
        emit activeControlChanged();
        push(edits, rebuildBase);
    }
}

bool EditSession::setCurve(int curve, const QVariantList &points) {
    if (m_catalog.transfer() || !m_originals.sourceReady() || curve < 0 || curve >= Adjustments::CurveCount)
        return false;
    // Numbers only, each within 0..255 before rounding, so nothing wraps or truncates into range.
    const auto number = [](const QVariant &value) {
        const int type = value.typeId();
        const bool numeric = type == QMetaType::Double || type == QMetaType::Float || type == QMetaType::Int ||
                             type == QMetaType::UInt || type == QMetaType::LongLong || type == QMetaType::ULongLong;
        const double v = numeric ? value.toDouble() : std::nan("");
        return std::isfinite(v) && v >= 0 && v <= 255 ? v : std::nan("");
    };
    std::vector<QPoint> parsed;
    for (const QVariant &point : points) {
        double x = std::nan(""), y = std::nan("");
        if (point.typeId() == QMetaType::QVariantList && point.toList().size() == 2) {
            x = number(point.toList()[0]);
            y = number(point.toList()[1]);
        } else if (point.typeId() == QMetaType::QVariantMap) {
            x = number(point.toMap().value("x"));
            y = number(point.toMap().value("y"));
        } else if (point.typeId() == QMetaType::QPointF || point.typeId() == QMetaType::QPoint) {
            x = number(point.toPointF().x());
            y = number(point.toPointF().y());
        }
        if (std::isnan(x) || std::isnan(y))
            return false;
        parsed.push_back(QPoint(int(std::lround(x)), int(std::lround(y))));
    }
    if (!curveIsValid(parsed))
        return false;
    auto &photo = m_library.selectedPhoto();
    auto edits = photo.edits();
    if (edits.curves[curve] == parsed)
        return true;
    // Curves are gestures after the sliders' controls. Points that keep the curve straight change
    // nothing, so they go into the current step in place: they stay on the graph to be pulled, without
    // an undo step that does nothing. The first change that bends it pushes the gesture's step.
    const int control = Adjustments::Count + curve;
    if (m_activeControl != control) {
        finishAdjustment();
        m_activeControl = control;
        emit activeControlChanged();
    }
    edits.curves[curve] = parsed;
    if (m_beforeGesture) {
        photo.history[photo.step] = edits;
        refresh(true);
    } else if (edits == photo.edits()) {
        photo.history[photo.step] = edits;
        refresh(false);
    } else {
        push(edits, true);
    }
    return true;
}

QVariantList EditSession::curveSamples(int curve, int count) const {
    QVariantList samples;
    if (curve < 0 || curve >= Adjustments::CurveCount || count < 2 || count > 4096)
        return samples;
    const Adjustments edits = m_library.selected() < 0 ? Adjustments{} : m_library.selectedPhoto().edits();
    for (const double value : curveTable(edits.curves[curve], count))
        samples.append(value);
    return samples;
}

QImage EditSession::shownOriginal() const {
    // The pixels the edit develops from, through its camera profile when it has one.
    const QImage original = m_originals.developedPreview();
    if (original.isNull() || m_library.selected() < 0)
        return {};
    const auto &photo = m_library.selectedPhoto();
    const auto edits = photo.edits();
    // The original as the editor shows it before any adjustment: through its look, then its lens
    // corrected (issue #18) and its spots healed or cloned (issue #24), in the order developing
    // applies them, so a point picked on screen is the photo's point there, as it shows; then turned,
    // flipped, straightened, and cropped. Callers develop it with the look, lens, and spots cleared.
    QImage corrected = original.convertToFormat(QImage::Format_ARGB32);
    if (const auto look = chosenLook(edits.look); look.lut)
        applyLook(corrected, *look.lut, look.amount);
    lens::apply(corrected, edits);
    retouch::apply(corrected, edits.spots);
    return cropPhoto(orientPhoto(corrected, edits), edits.crop, rotatedSize(photo.size, edits.rotation));
}

bool EditSession::autoTone() {
    if (m_catalog.transfer() || !m_originals.sourceReady())
        return false;
    // The shown original has the look already (see shownOriginal).
    const Adjustments edits = m_library.selectedPhoto().edits();
    Adjustments unlooked = edits;
    unlooked.look = {};
    auto toned = ::autoTone(shownOriginal(), unlooked);
    if (!toned)
        return false;
    toned->look = edits.look;
    // A slider being dragged ends first, so Auto tone is its own undo step.
    finishAdjustment();
    push(*toned, true);
    return true;
}

bool EditSession::autoUpright(upright::Mode mode) {
    if (m_catalog.transfer() || !m_originals.sourceReady())
        return false;
    const auto &photo = m_library.selectedPhoto();
    const Adjustments edits = photo.edits();
    const auto solved = upright::solve(upright::measuredPhoto(m_originals.developedPreview(), edits), mode);
    if (!solved) {
        emit statusChanged(45);
        return false;
    }
    Adjustments upright = edits;
    upright.straighten = solved->straighten;
    upright.perspectiveVertical = solved->vertical;
    upright.perspectiveHorizontal = solved->horizontal;
    // A warped photo keeps its crop inside it, as applyCrop keeps it.
    const QSize size = rotatedSize(photo.size, edits.rotation);
    const QRect inside = constrainCrop(upright.crop, size, *solved, upright.cropAspect);
    upright.crop = inside.size() == size ? QRect() : inside;
    // A slider being dragged ends first, so Upright is its own undo step.
    finishAdjustment();
    push(upright, true);
    return true;
}

namespace {
// The opacity-weighted average of a 5 x 5 area around (x, y), as fractions of image, in channel
// values from 0 to 1; nullopt when every pixel there is transparent.
std::optional<std::array<double, 3>> averageAround(const QImage &image, double x, double y) {
    const QImage shown = image.convertToFormat(QImage::Format_ARGB32);
    // Clamped as fractions first, so a huge coordinate can't overflow the conversion.
    const int cx = std::clamp(int(std::clamp(x, 0.0, 1.0) * shown.width()), 0, shown.width() - 1);
    const int cy = std::clamp(int(std::clamp(y, 0.0, 1.0) * shown.height()), 0, shown.height() - 1);
    // A 5 x 5 average, so one noisy pixel doesn't decide it, weighted by opacity: a transparent
    // pixel's color is arbitrary.
    double sums[3] = {0, 0, 0};
    double count = 0;
    for (int dy = -2; dy <= 2; ++dy)
        for (int dx = -2; dx <= 2; ++dx) {
            const int px = cx + dx, py = cy + dy;
            if (px < 0 || py < 0 || px >= shown.width() || py >= shown.height())
                continue;
            const QRgb pixel = shown.pixel(px, py);
            const double weight = qAlpha(pixel) / 255.0;
            sums[0] += qRed(pixel) * weight;
            sums[1] += qGreen(pixel) * weight;
            sums[2] += qBlue(pixel) * weight;
            count += weight;
        }
    if (count <= 0)
        return std::nullopt;
    return std::array<double, 3>{sums[0] / count / 255, sums[1] / count / 255, sums[2] / count / 255};
}
}  // namespace

EditSession::NeutralPick EditSession::sampleWhiteBalance(double x, double y) {
    if (m_catalog.transfer() || !m_originals.sourceReady() || !std::isfinite(x) || !std::isfinite(y))
        return NeutralPick::Unavailable;
    const QImage shown = shownOriginal();
    if (shown.isNull())
        return NeutralPick::Unavailable;
    auto &photo = m_library.selectedPhoto();
    auto edits = photo.edits();
    // White balance follows the look and the calibration (issue #237), so it is judged on the original
    // through them.
    QImage calibrated = shown;
    calibration::apply(calibrated, edits);
    const auto average = averageAround(calibrated, x, y);
    const auto balance = average ? neutralWhiteBalance((*average)[0], (*average)[1], (*average)[2]) : std::nullopt;
    if (!balance)
        return NeutralPick::TooDark;
    // An adjustment being dragged ends first, so the balance is its own undo step.
    finishAdjustment();
    if (edits.values[Adjustments::Temperature] == balance->temperature && edits.values[Adjustments::Tint] == balance->tint)
        return NeutralPick::Balanced;
    edits.values[Adjustments::Temperature] = balance->temperature;
    edits.values[Adjustments::Tint] = balance->tint;
    push(edits, true);
    return NeutralPick::Balanced;
}

EditSession::ColorPick EditSession::sampleColor(double x, double y) {
    if (m_catalog.transfer() || !m_originals.sourceReady() || !std::isfinite(x) || !std::isfinite(y))
        return ColorPick::Unavailable;
    const QImage shown = shownOriginal();
    if (shown.isNull())
        return ColorPick::Unavailable;
    auto &photo = m_library.selectedPhoto();
    auto edits = photo.edits();
    if (edits.sampledColors.size() >= std::size_t(Adjustments::MaxSampledColors))
        return ColorPick::Full;
    // The color as the mixer sees it: the shown original, which has the look, through the tone the
    // photo has.
    Adjustments unlooked = edits;
    unlooked.look = {};
    const auto average = averageAround(mixerInput(shown, unlooked), x, y);
    const auto color = average ? sampledColor((*average)[0], (*average)[1], (*average)[2]) : std::nullopt;
    if (!color)
        return ColorPick::TooGray;
    finishAdjustment();
    edits.sampledColors.push_back(*color);
    push(edits, true);
    return ColorPick::Added;
}

bool EditSession::setSampledColor(int index, int field, int value) {
    if (m_catalog.transfer() || !m_originals.sourceReady() || field < 3 ||
        field >= Adjustments::SampledColor::FieldCount)
        return false;
    auto &photo = m_library.selectedPhoto();
    auto edits = photo.edits();
    if (index < 0 || std::size_t(index) >= edits.sampledColors.size())
        return false;
    auto fields = edits.sampledColors[index].fields();
    fields[field] = value;
    const auto color = Adjustments::SampledColor::fromFields(fields);
    if (!color.valid())
        return false;
    if (color == edits.sampledColors[index])
        return true;
    edits.sampledColors[index] = color;
    // Sampled colors' fields are gestures after the curves', like a slider drag.
    const int control = Adjustments::Count + Adjustments::CurveCount +
                        index * Adjustments::SampledColor::FieldCount + field;
    if (m_activeControl == control) {
        photo.history[photo.step] = edits;
        refresh(true);
    } else {
        finishAdjustment();
        m_activeControl = control;
        emit activeControlChanged();
        push(edits, true);
    }
    return true;
}

bool EditSession::removeSampledColor(int index) {
    if (m_catalog.transfer() || !m_originals.sourceReady())
        return false;
    auto edits = m_library.selectedPhoto().edits();
    if (index < 0 || std::size_t(index) >= edits.sampledColors.size())
        return false;
    finishAdjustment();
    edits.sampledColors.erase(edits.sampledColors.begin() + index);
    push(edits, true);
    return true;
}

void EditSession::finishAdjustment() {
    if (m_activeControl < 0)
        return;
    // A depth stroke was painted without developing (issue #25 slice 2): develop it now.
    if (m_depthStroke >= 0) {
        m_depthStroke = -1;
        refresh(true);
    }
    // A gesture that ended where it began changed nothing, as a double-click that resets a slider
    // already at its default (issue #254): the history is put back whole, steps to redo and all. A
    // curve bent and straightened again keeps its points where they were left, in the step it began on.
    if (m_beforeGesture && m_library.selected() >= 0) {
        auto &photo = m_library.selectedPhoto();
        if (photo.edits() == m_beforeGesture->steps[m_beforeGesture->step]) {
            const auto curves = photo.edits().curves;
            photo.history = m_beforeGesture->steps;
            photo.step = m_beforeGesture->step;
            photo.history[photo.step].curves = curves;
            refresh(false);
        }
    }
    m_beforeGesture.reset();
    m_activeControl = -1;
    m_brushMask = -1;
    queueCurrentEdit();
    emit activeControlChanged();
}

bool EditSession::copySettings() {
    if (m_library.selected() < 0)
        return false;
    finishAdjustment();
    const auto &photo = m_library.selectedPhoto();
    m_copied = std::pair{photo.edits(), photo.size};
    m_copiedCamera = cachedCameraModel(photo.path);
    emit changed();
    return true;
}

std::optional<std::pair<Adjustments, QSize>> EditSession::currentSettings() const {
    if (m_library.selected() < 0)
        return std::nullopt;
    const auto &photo = m_library.selectedPhoto();
    return std::pair{photo.edits(), photo.size};
}

bool EditSession::setCameraProfile(const QString &id) {
    if (m_catalog.transfer() || !m_originals.sourceReady() || !takesCameraProfile(m_library.selectedPhoto().path))
        return false;
    Adjustments::CameraProfileChoice choice;
    if (!id.isEmpty()) {
        // Only a profile in the store, named as the store names it, so the recipe always saves.
        const auto stored = storedCameraProfile(id);
        if (!stored)
            return false;
        choice = {stored->id, stored->name};
    }
    auto edits = m_library.selectedPhoto().edits();
    finishAdjustment();
    edits.cameraProfile = choice;
    push(edits, true);
    return true;
}

bool EditSession::setLook(const QString &id, const QString &name) {
    if (m_catalog.transfer() || !m_originals.sourceReady() || m_library.selected() < 0)
        return false;
    auto edits = m_library.selectedPhoto().edits();
    Adjustments::LookChoice choice;
    if (!id.isEmpty()) {
        // Only a look in the store, with a name the recipe keeps, so it always saves.
        choice = {id, name.left(maximumLookName), edits.look.isEmpty() ? 100 : edits.look.amount};
        if (!isLookId(id) || lookFileMissing(choice))
            return false;
    }
    finishAdjustment();
    // Choosing it again develops it again, as when it was added back to the store.
    if (choice == edits.look && choice.name == edits.look.name) {
        refresh(true);
        return true;
    }
    edits.look = choice;
    push(edits, true);
    return true;
}

bool EditSession::setLensProfile(const Adjustments::LensProfileChoice &choice) {
    if (m_catalog.transfer() || !m_originals.sourceReady() || m_library.selected() < 0)
        return false;
    // Only a profile the recipe keeps, so it always saves.
    if (!choice.isEmpty() && !choice.valid())
        return false;
    auto edits = m_library.selectedPhoto().edits();
    if (edits.lensProfile == choice)
        return false;
    finishAdjustment();
    edits.lensProfile = choice;
    push(edits, true);
    return true;
}

bool EditSession::setLookAmount(int amount) {
    if (m_catalog.transfer() || !m_originals.sourceReady() || m_library.selected() < 0)
        return false;
    auto &photo = m_library.selectedPhoto();
    auto edits = photo.edits();
    if (edits.look.isEmpty() || amount < Adjustments::LookChoice::MinAmount ||
        amount > Adjustments::LookChoice::MaxAmount)
        return false;
    if (edits.look.amount == amount)
        return true;
    edits.look.amount = amount;
    // The look's amount is a gesture after the sampled colors', like a slider drag.
    constexpr int control = Adjustments::Count + Adjustments::CurveCount +
                            Adjustments::MaxSampledColors * Adjustments::SampledColor::FieldCount;
    if (m_activeControl == control) {
        photo.history[photo.step] = edits;
        refresh(true);
    } else {
        finishAdjustment();
        m_activeControl = control;
        emit activeControlChanged();
        push(edits, true);
    }
    return true;
}

int EditSession::pasteSettings(const QStringList &keys, const QStringList &groups) {
    if (!m_copied)
        return -1;
    return applySettings(keys, m_copied->first, m_copied->second, groups, m_copiedCamera);
}

std::optional<Adjustments::LensProfileChoice> EditSession::lensProfileFor(const std::optional<SourceMetadataRecord> &exif,
                                                                         const Adjustments::LensProfileChoice &profile) {
    if (!exif)
        return std::nullopt;
    const auto own = lensprofile::match(exif->make, exif->model, exif->lens, exif->focalLengthMm, exif->fNumber,
                                        exif->focalLength35mm ? std::optional<double>(*exif->focalLength35mm) : std::nullopt)
                         .choice;
    if (own.isEmpty() || own.maker != profile.maker || own.model != profile.model ||
        !lensprofile::sameCropFactor(own.cropFactor, profile.cropFactor))
        return std::nullopt;
    return own;
}

int EditSession::applySettings(const QStringList &keys, const Adjustments &source, QSize sourceSize,
                               const QStringList &groups, const QString &sourceCamera) {
    if (m_catalog.transfer())
        return -1;
    const auto fields = editfields::fieldsOf(groups);
    if (fields.isEmpty())
        return -1;
    finishAdjustment();
    m_lastPasteProfileSkipped = 0;
    // The camera the profile belongs to: a DCP names its own; an ICC profile, or the built-in color,
    // belongs to the source photo's camera.
    const bool pastesProfile = fields.contains("cameraProfile");
    QString profileCamera = sourceCamera;
    if (pastesProfile && source.cameraProfile.id.endsWith(".dcp"))
        if (const auto stored = storedCameraProfile(source.cameraProfile.id); stored && !stored->cameraModel.isEmpty())
            profileCamera = stored->cameraModel;
    // A lens profile (issue #18, slice 3) is evaluated at each photo's own focal length and aperture,
    // and goes only onto photos whose own lens matches the same profile.
    m_lastPasteLensProfileSkipped = 0;
    // Masks from a newer Photo Lab (issue #22) are neither pasted onto other photos nor replaced.
    m_lastPasteMasksSkipped = 0;
    const bool pastesMasks = fields.contains("masks");
    // Likewise heal and clone spots from a newer Photo Lab (issue #24).
    m_lastPasteRetouchSkipped = 0;
    const bool pastesRetouch = fields.contains("retouch");
    const bool pastesLensProfile = fields.contains("lensProfile") && !source.lensProfile.isEmpty();
    QList<Pasted> pasted;
    bool selectedChanged = false;
    for (const QString &key : keys) {
        const int row = m_library.rowForKey(key);
        if (!m_library.contains(row))
            continue;
        auto &photo = m_library.photo(row);
        if (std::any_of(pasted.cbegin(), pasted.cend(), [&](const Pasted &p) { return p.id == photo.id; }))
            continue;
        auto targetFields = fields;
        if (pastesProfile && !(photo.edits().cameraProfile == source.cameraProfile) &&
            !sameCameraModel(profileCamera, cachedCameraModel(photo.path))) {
            targetFields.remove("cameraProfile");
            ++m_lastPasteProfileSkipped;
        }
        if (pastesMasks && (source.hasUnknownMasks() || photo.edits().hasUnknownMasks())) {
            targetFields.remove("masks");
            ++m_lastPasteMasksSkipped;
        }
        if (pastesRetouch && (source.hasUnknownRetouch() || photo.edits().hasUnknownRetouch())) {
            targetFields.remove("retouch");
            ++m_lastPasteRetouchSkipped;
        }
        std::optional<Adjustments::LensProfileChoice> ownLensProfile;
        if (pastesLensProfile) {
            ownLensProfile = lensProfileFor(photo.source, source.lensProfile);
            if (!ownLensProfile) {
                targetFields.remove("lensProfile");
                ++m_lastPasteLensProfileSkipped;
            }
        }
        auto edits = editfields::apply(photo.edits(), photo.size, source, sourceSize, targetFields);
        if (ownLensProfile)
            edits.lensProfile = *ownLensProfile;
        if (edits == photo.edits())
            continue;
        photo.pushEdits(edits);
        pasted.append({photo.id, photo.step, edits});
        selectedChanged = selectedChanged || row == m_library.selected();
        if (m_catalog.locked())
            m_catalog.enqueuePhoto(photo);
    }
    if (pasted.isEmpty())
        return 0;
    m_lastPaste = pasted;
    if (m_catalog.locked())
        m_catalog.queueSave();
    if (selectedChanged)
        refresh(true);
    else
        emit changed();
    return int(pasted.size());
}

QPair<int, int> EditSession::undoPaste() {
    if (m_lastPaste.isEmpty() || m_catalog.transfer())
        return {0, 0};
    finishAdjustment();
    int reverted = 0, skipped = 0;
    bool selectedChanged = false;
    for (const auto &entry : std::as_const(m_lastPaste)) {
        int row = -1;
        for (int r = 0; r < m_library.count() && row < 0; ++r)
            if (m_library.photo(r).id == entry.id)
                row = r;
        if (row < 0) {
            ++skipped;
            continue;
        }
        auto &photo = m_library.photo(row);
        // Only a photo still exactly as the paste left it: anything since would be lost.
        if (photo.step != entry.step || !(photo.edits() == entry.edits)) {
            ++skipped;
            continue;
        }
        --photo.step;
        ++reverted;
        selectedChanged = selectedChanged || row == m_library.selected();
        if (m_catalog.locked())
            m_catalog.enqueuePhoto(photo);
    }
    m_lastPaste.clear();
    if (reverted && m_catalog.locked())
        m_catalog.queueSave();
    if (selectedChanged)
        refresh(true);
    else
        emit changed();
    return {reverted, skipped};
}

void EditSession::undo() {
    finishAdjustment();
    if (!m_catalog.transfer() && canUndo()) {
        --m_library.selectedPhoto().step;
        refresh();
        queueCurrentEdit();
    }
}

void EditSession::redo() {
    finishAdjustment();
    if (!m_catalog.transfer() && canRedo()) {
        ++m_library.selectedPhoto().step;
        refresh();
        queueCurrentEdit();
    }
}

bool EditSession::editable() const {
    return !m_catalog.transfer() && m_originals.sourceReady() && m_library.selected() >= 0;
}

bool EditSession::goToStep(int step) {
    finishAdjustment();
    if (!editable())
        return false;
    auto &photo = m_library.selectedPhoto();
    if (step < 0 || step >= photo.history.size())
        return false;
    if (step != photo.step) {
        photo.step = step;
        refresh();
        queueCurrentEdit();
    }
    return true;
}

int EditSession::historyStep() const {
    return m_library.selected() >= 0 ? m_library.selectedPhoto().step : 0;
}

QList<QStringList> EditSession::historyChanges() const {
    QList<QStringList> changes;
    if (m_library.selected() < 0)
        return changes;
    const auto &photo = m_library.selectedPhoto();
    // The panel reads this on every change, drags included; the history changes far less often.
    if (photo.id == m_changesPhoto && photo.history == m_changesHistory)
        return m_changes;
    for (int i = 0; i < photo.history.size(); ++i) {
        QStringList groups;
        if (i > 0) {
            const auto &before = photo.history[i - 1];
            const auto &after = photo.history[i];
            // The other groups are measured after the step's quarter turns, which turn the crop and
            // swap the flips: a turn alone is only Rotation.
            const auto turned =
                editfields::apply(before, photo.size, after, photo.size, editfields::fieldsOf({"rotation"}));
            for (const auto &group : editfields::groups()) {
                const auto fields = editfields::fieldsOf({group.key});
                const auto &from = group.key == QLatin1String("rotation") ? before : turned;
                if (!(editfields::apply(from, photo.size, after, photo.size, fields) == from))
                    groups.append(group.key);
            }
            // Lens blur (issue #25) belongs to no paste group, so it is named on its own.
            if (before.lensBlur != after.lensBlur)
                groups.append(QStringLiteral("lensBlur"));
        }
        changes.append(groups);
    }
    m_changesPhoto = photo.id;
    m_changesHistory = photo.history;
    m_changes = changes;
    return changes;
}

QList<CatalogSnapshot> EditSession::snapshots() const {
    return m_library.selected() >= 0 ? m_library.selectedPhoto().snapshots : QList<CatalogSnapshot>{};
}

void EditSession::queueSnapshots() {
    if (!m_catalog.locked() || m_library.selected() < 0)
        return;
    m_catalog.enqueuePhoto(m_library.selectedPhoto(), {false, false, true, false});
    m_catalog.queueSave();
}

namespace {
bool nameTaken(const QList<CatalogSnapshot> &snapshots, const QString &name, int except = -1) {
    for (int i = 0; i < snapshots.size(); ++i)
        if (i != except && snapshots[i].name.compare(name, Qt::CaseInsensitive) == 0)
            return true;
    return false;
}
}

QString EditSession::saveSnapshot(const QString &name) {
    finishAdjustment();
    if (m_catalog.transfer() || m_library.selected() < 0)
        return QStringLiteral("noPhoto");
    const QString trimmed = name.trimmed();
    if (!isValidSnapshotName(trimmed))
        return QStringLiteral("invalidName");
    auto &photo = m_library.selectedPhoto();
    if (nameTaken(photo.snapshots, trimmed))
        return QStringLiteral("exists");
    if (photo.snapshots.size() >= maximumSnapshots)
        return QStringLiteral("full");
    photo.snapshots.append({QUuid::createUuid().toString(QUuid::WithoutBraces), trimmed, photo.edits(),
                            QDateTime::currentDateTimeUtc().toString(Qt::ISODate)});
    queueSnapshots();
    emit changed();
    return QStringLiteral("saved");
}

QString EditSession::renameSnapshot(int index, const QString &name) {
    if (m_catalog.transfer() || m_library.selected() < 0)
        return QStringLiteral("noPhoto");
    auto &photo = m_library.selectedPhoto();
    if (index < 0 || index >= photo.snapshots.size())
        return QStringLiteral("missing");
    const QString trimmed = name.trimmed();
    if (!isValidSnapshotName(trimmed))
        return QStringLiteral("invalidName");
    if (nameTaken(photo.snapshots, trimmed, index))
        return QStringLiteral("exists");
    if (photo.snapshots[index].name != trimmed) {
        photo.snapshots[index].name = trimmed;
        queueSnapshots();
        emit changed();
    }
    return QStringLiteral("renamed");
}

bool EditSession::restoreSnapshot(int index) {
    finishAdjustment();
    if (!editable())
        return false;
    const auto &photo = m_library.selectedPhoto();
    if (index < 0 || index >= photo.snapshots.size())
        return false;
    push(photo.snapshots[index].edits);
    return true;
}

bool EditSession::deleteSnapshot(int index) {
    if (m_catalog.transfer() || m_library.selected() < 0)
        return false;
    auto &photo = m_library.selectedPhoto();
    if (index < 0 || index >= photo.snapshots.size())
        return false;
    photo.snapshots.removeAt(index);
    queueSnapshots();
    emit changed();
    return true;
}

void EditSession::reset() {
    finishAdjustment();
    if (m_catalog.transfer() || !m_originals.sourceReady())
        return;
    auto &photo = m_library.selectedPhoto();
    // A newer Photo Lab's masks (issue #22) and spots (issue #24) stay: this build can't show them,
    // so can't reset them.
    Adjustments reset;
    reset.unknownMasks = photo.edits().unknownMasks;
    reset.unknownRetouch = photo.edits().unknownRetouch;
    if (photo.edits() == reset) {
        // Nothing to undo, but points left on straight curves still go: in place, as they came.
        if (photo.edits().curves != Adjustments{}.curves) {
            photo.history[photo.step].curves = {};
            refresh(false);
        }
        return;
    }
    push(reset);
}

void EditSession::rotate(bool clockwise) {
    finishAdjustment();
    if (m_catalog.transfer() || !m_originals.sourceReady())
        return;
    const auto &photo = m_library.selectedPhoto();
    auto edits = photo.edits();
    const auto size = rotatedSize(photo.size, edits.rotation);
    const QRect crop = edits.crop;
    if (!crop.isEmpty()) {
        edits.crop = clockwise
            ? QRect(size.height() - crop.y() - crop.height(), crop.x(), crop.height(), crop.width())
            : QRect(crop.y(), size.width() - crop.x() - crop.width(), crop.height(), crop.width());
    }
    edits.cropAspect.transpose();
    // A quarter turn makes a horizontal flip a vertical one and turns the perspective's tilt with it;
    // straighten turns about the same center.
    std::swap(edits.flipHorizontal, edits.flipVertical);
    std::tie(edits.perspectiveVertical, edits.perspectiveHorizontal) =
        turnPerspective(edits.perspectiveVertical, edits.perspectiveHorizontal, clockwise);
    edits.rotation = (edits.rotation + (clockwise ? 1 : 3)) % 4;
    push(edits);
}

void EditSession::applyCrop(const QRectF &rect, QSize aspect, std::optional<Geometry> geometry) {
    if (m_catalog.transfer() || !m_originals.sourceReady() || !qIsFinite(rect.left()) || !qIsFinite(rect.top()) ||
        !qIsFinite(rect.right()) || !qIsFinite(rect.bottom()))
        return;
    const auto bounded = rect.intersected(QRectF(0, 0, 1, 1));
    if (bounded.isEmpty())
        return;

    finishAdjustment();
    const auto &photo = m_library.selectedPhoto();
    auto edits = photo.edits();
    const auto size = rotatedSize(photo.size, edits.rotation);
    const int x = std::min(size.width() - 1, qRound(bounded.left() * size.width()));
    const int y = std::min(size.height() - 1, qRound(bounded.top() * size.height()));
    const int right = qRound(bounded.right() * size.width());
    const int bottom = qRound(bounded.bottom() * size.height());
    const QSize locked = Adjustments::reducedAspect(aspect.width(), aspect.height());
    if (!Adjustments::validAspect(locked))
        return;
    // A locked aspect to the nearest pixel: the overlay keeps it as fractions, which round.
    const QRect crop = editfields::fitAspect(QRect(x, y, std::max(1, right - x), std::max(1, bottom - y)), locked, size);
    if (geometry)
        setGeometry(edits, *geometry);
    // A warped photo keeps its crop inside it.
    const QRect inside = constrainCrop(crop, size, warpOf(edits), locked);
    edits.crop = inside.size() == size ? QRect() : inside;
    edits.cropAspect = locked;
    push(edits);
    clearPreviewGeometry();
}

void EditSession::exportPhoto(const QUrl &url, const ExportOptions &chosen) {
    if (m_catalog.busy() || !m_originals.sourceReady() || !url.isLocalFile())
        return;
    if (!chosen.isValid()) {
        emit statusChanged(5);
        return;
    }
    const QString path = url.toLocalFile();
    if (std::any_of(m_library.photos().cbegin(), m_library.photos().cend(), [&](const PhotoLibrary::Photo &p) {
            return sameFile(p.path, path);
        })) {
        emit statusChanged(3);
        return;
    }
    // A DNG keeps the RAW data, so it can't take the choices that change pixels.
    const bool dng = isDngExport(path);
    // The name is chosen after the options, so 16 bits is dropped rather than refused for a format
    // that can't hold them: a DNG keeps the sensor's own data, and JPEG is 8-bit.
    ExportOptions options = chosen;
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (dng || suffix == "jpg" || suffix == "jpeg")
        options.highBitDepth = false;
    if (dng && !dngKeepsOptions(options)) {
        emit statusChanged(18);
        return;
    }
    // A DNG keeps the sensor's data, which a camera profile doesn't change (issue #144).
    if (dng && takesCameraProfile(m_library.selectedPhoto().path) &&
        !m_library.selectedPhoto().edits().cameraProfile.isEmpty()) {
        emit statusChanged(23);
        return;
    }
    m_catalog.setBusy(true);
    const int index = m_library.selected();
    const QString source = m_library.photo(index).path;
    const Adjustments edits = m_library.photo(index).edits();
    // The metadata as it is now, so an edit made during the export doesn't change what it embeds.
    std::optional<PhotoMetadata> metadata;
    // Exports add each keyword's synonyms (issue #236).
    QHash<QString, QStringList> synonyms;
    if (options.includeMetadata || options.includeLocation) {
        metadata = m_library.photo(index).metadata;
        synonyms = m_library.keywordSynonyms();
    }
    auto *watcher = new QFutureWatcher<ExportResult>(this);
    auto lock = std::make_shared<QEventLoopLocker>();
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, lock, index, edits, dng] {
        const ExportResult result = watcher->result();
        watcher->deleteLater();
        if (result == ExportResult::Written)
            m_library.photo(index).exported = edits;
        emit statusChanged(result == ExportResult::Written          ? 4
                           : result == ExportResult::MetadataFailed ? 14
                           : result == ExportResult::TooLarge       ? 17
                           : result == ExportResult::NotBayerRaw    ? 19
                           : result == ExportResult::DngWarped ? 22
                           : result == ExportResult::ProfileMissing ? 24
                           : result == ExportResult::ProfileFailed ? 25
                           : result == ExportResult::LookMissing ? 26
                           : result == ExportResult::DngMasked ? 27
                           : result == ExportResult::MasksUnknown ? 28
                           : result == ExportResult::DngRetouched ? 30
                           : result == ExportResult::RetouchUnknown ? 31
                           : result == ExportResult::DngBlurred ? 33
                           : dng                                    ? 20
                                                                    : 5);
        m_catalog.setBusy(false);
        emit changed();
    });
    watcher->setFuture(QtConcurrent::run([source, path, edits, metadata, synonyms, options, dng,
                                         cached = m_library.photo(index).source,
                                         expectedSize = m_library.photo(index).size, id = m_library.photo(index).id,
                                         oriented = m_library.photo(index).pngExifOrientation,
                                         catalog = m_catalog.path()] {
        QFileInfo sourceInfo(source);
        sourceInfo.stat();
        if (!sourceMatches(catalog, id, readOfflinePreview(catalog, id, false), sourceInfo))
            return ExportResult::WriteFailed;
        // Masks from a newer Photo Lab (issue #22) can't be applied, so the photo isn't exported
        // without them, in any format.
        if (edits.hasUnknownMasks())
            return ExportResult::MasksUnknown;
        // Likewise heal and clone spots from a newer Photo Lab (issue #24).
        if (edits.hasUnknownRetouch())
            return ExportResult::RetouchUnknown;
        const auto embedding = [&]() -> std::optional<ExportMetadata> {
            if (!metadata)
                return std::nullopt;
            // A photo cataloged before its source metadata was cached reads it from the original,
            // which was just checked.
            const auto record = cached ? cached : std::optional<SourceMetadataRecord>(readSourceRecord(source));
            return exportMetadataFor(*metadata, record, options.includeLocation, synonyms);
        };
        if (dng)
            return writeRawDngExport(source, path, edits, expectedSize, true, embedding(), &sourceInfo);
        // A RAW whose profile is gone isn't exported in the built-in color instead.
        const ChosenCameraProfile profile =
            takesCameraProfile(source) ? chosenCameraProfile(edits.cameraProfile) : ChosenCameraProfile{};
        if (profile.missing)
            return ExportResult::ProfileMissing;
        // Nor is a photo whose look is gone exported without it.
        // Read once: the table checked here is the one developed, even if the file goes meanwhile.
        const ChosenLook look = chosenLook(edits.look);
        if (look.missing)
            return ExportResult::LookMissing;
        const QImage image = readPhoto(source, oriented, options.highBitDepth, ExportProfile(options.colorProfile),
                                       profile.get());
        // Only when the file is still the one read: one moved or rewritten meanwhile is a plain failure.
        if (image.isNull() && profile.get() && sameFileVersion(sourceInfo, QFileInfo(source)))
            return ExportResult::ProfileFailed;
        if (image.size() != expectedSize || !sameFileVersion(sourceInfo, QFileInfo(source)))
            return ExportResult::WriteFailed;
        const std::optional<ExportMetadata> embedded = embedding();
        Adjustments developed = edits;
        developed.look = {};
        return writeExport(developPhoto(developInput(image, options.highBitDepth, look.lut.get(), look.amount), developed,
                                        options.highBitDepth),
                           path, true, embedded, options);
    }));
}

void EditSession::exportCurrent(const ExportOptions &options) {
    if (m_picker && !m_catalog.busy() && m_originals.sourceReady()) {
        // Out-of-range choices fail now, before the user picks a destination.
        if (!options.isValid()) {
            emit statusChanged(5);
            return;
        }
        m_exportSelection = m_library.selected();
        m_exportOptions = options;
        m_picker->exportPhoto(suggestedExport(options.nameTemplate));
    }
}

void EditSession::exportSelected(const QUrl &url) {
    if (m_library.selected() == m_exportSelection)
        exportPhoto(url, m_exportOptions);
    else
        emit statusChanged(6);
}
