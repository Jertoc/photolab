#include "sideview.h"

#include <QFileInfo>
#include <QFutureWatcher>
#include <QtConcurrentRun>

#include "catalogsession.h"
#include "imaging/develop.h"
#include "imaging/photo_io.h"
#include "importcopy.h"
#include "offlineoriginals.h"
#include "offlinepreview.h"
#include "originalcheck.h"
#include "photolibrary.h"

namespace {
// The main preview's steps, so a pane and the edited photo match pixel for pixel for one recipe.
QImage developPreview(const QImage &decoded, const QSize &size, const Adjustments &edits) {
    if (decoded.isNull())
        return {};
    return applyEffects(cropPhoto(developBasePhoto(decoded, edits), edits.crop, rotatedSize(size, edits.rotation)),
                        edits);
}
} // namespace

QImage renderStoredPreview(const QString &catalog, const StoredPreviewSource &photo) {
    QFileInfo source(photo.path);
    source.stat();
    const auto cached = readOfflinePreview(catalog, photo.id);
    const QImage image = readPhoto(photo.path, photo.oriented);
    const bool matches = sourceMatches(catalog, photo.id, cached, source);
    const QImage preview = image.size() == photo.size && matches && sameFileVersion(source, QFileInfo(photo.path))
                               ? resizedPreview(image, previewBounds)
                               : cached.image;
    return developPreview(preview, photo.size, photo.edits);
}

SideView::SideView(PhotoLibrary &library, CatalogSession &catalog, const OfflineOriginals &originals)
    : m_library(library), m_catalog(catalog), m_originals(originals) {}

QString SideView::label() const {
    if (!m_request)
        return {};
    if (m_view == Reference) {
        const int row = m_library.rowForKey(m_referenceKey);
        if (!m_library.contains(row))
            return {};
        const auto &photo = m_library.photo(row);
        const QString name = QFileInfo(photo.path).fileName();
        return tr("Reference: %1").arg(photo.versionName.isEmpty() ? name : tr("%1 · %2").arg(name, photo.versionName));
    }
    const auto &open = m_library.selectedPhoto();
    switch (m_beforeKind) {
    case Snapshot:
        return tr("Before: snapshot “%1”").arg(m_beforeValue);
    case Step:
        return tr("Before: history step %1").arg(m_beforeValue.toInt() + 1);
    case Version: {
        const int row = m_library.rowForKey(m_beforeValue);
        if (m_library.contains(row)) {
            const auto &version = m_library.photo(row);
            return version.versionName.isEmpty() ? tr("Before: the original version")
                                                 : tr("Before: version “%1”").arg(version.versionName);
        }
        break;
    }
    default:
        break;
    }
    return tr("Before: unedited");
}

bool SideView::setView(int view) {
    if (view < None || view > Reference || (view == Before && m_library.selected() < 0) ||
        (view == Reference && m_referenceKey.isEmpty()))
        return false;
    if (view == m_view)
        return true;
    m_view = view;
    update();
    emit changed();
    return true;
}

bool SideView::setBefore(int kind, const QString &value) {
    if (kind < Unedited || kind > Version || m_library.selected() < 0)
        return false;
    const auto &open = m_library.selectedPhoto();
    bool valid = kind == Unedited;
    Adjustments edits;
    QString label = value;
    if (kind == Snapshot)
        for (const auto &snapshot : open.snapshots)
            if (snapshot.id == value) {
                valid = true;
                edits = snapshot.edits;
                label = snapshot.name;
            }
    if (kind == Step) {
        bool number = false;
        const int step = value.toInt(&number);
        valid = number && step >= 0 && step < open.history.size();
        if (valid)
            edits = open.history[step];
    }
    if (kind == Version) {
        const int row = m_library.rowForKey(value);
        valid = m_library.contains(row) && value != open.key() && m_library.photo(row).path == open.path;
    }
    if (!valid)
        return false;
    m_beforeKind = kind;
    m_beforeValue = kind == Unedited ? QString() : label;
    m_beforeEdits = edits;
    m_beforeFor = open.key();
    m_view = Before;
    update();
    emit changed();
    return true;
}

bool SideView::setReference(const QString &key) {
    if (!key.isEmpty() && !m_library.contains(m_library.rowForKey(key)))
        return false;
    if (key == m_referenceKey)
        return true;
    m_referenceKey = key;
    if (key.isEmpty() && m_view == Reference)
        m_view = None;
    update();
    emit changed();
    return true;
}

void SideView::reset() {
    const bool notify = m_view != None || !m_referenceKey.isEmpty() || m_request || !m_image.isNull();
    m_view = None;
    m_beforeKind = Unedited;
    m_beforeValue.clear();
    m_beforeFor.clear();
    m_beforeEdits = {};
    m_referenceKey.clear();
    m_request.reset();
    m_image = {};
    m_loading = false;
    ++m_generation;
    if (notify) {
        ++m_revision;
        emit changed();
    }
}

std::optional<SideView::Request> SideView::resolve() {
    if (!m_referenceKey.isEmpty() && !m_library.contains(m_library.rowForKey(m_referenceKey))) {
        m_referenceKey.clear();
        if (m_view == Reference)
            m_view = None;
    }
    if (m_view == None || m_library.selected() < 0)
        return std::nullopt;
    const auto &open = m_library.selectedPhoto();
    if (m_view == Reference) {
        if (m_referenceKey == open.key())
            return std::nullopt;
        const auto &photo = m_library.photo(m_library.rowForKey(m_referenceKey));
        return Request{photo.key(), {photo.path, photo.id, photo.size, photo.edits(), photo.pngExifOrientation}, {}};
    }
    if (m_beforeFor != open.key()) {
        m_beforeKind = Unedited;
        m_beforeValue.clear();
        m_beforeFor = open.key();
    }
    Adjustments edits;
    bool found = m_beforeKind == Unedited;
    if (m_beforeKind == Snapshot || m_beforeKind == Step) {
        edits = m_beforeEdits;
        found = true;
    } else if (m_beforeKind == Version) {
        const int row = m_library.rowForKey(m_beforeValue);
        if (m_library.contains(row) && m_library.photo(row).path == open.path) {
            edits = m_library.photo(row).edits();
            found = true;
        }
    }
    if (!found) {
        m_beforeKind = Unedited;
        m_beforeValue.clear();
        edits = {};
    }
    // The same file as the open photo: its decoded preview, as the main preview uses; nothing until
    // it's loaded, rather than reading the file a second time.
    if (m_originals.originalPreview().isNull())
        return std::nullopt;
    return Request{open.key(), {open.path, open.id, open.size, edits, open.pngExifOrientation},
                   m_originals.originalPreview()};
}

void SideView::update() {
    const int view = m_view;
    const int kind = m_beforeKind;
    const QString reference = m_referenceKey;
    auto request = resolve();
    const bool settingsChanged = view != m_view || kind != m_beforeKind || reference != m_referenceKey;
    if (request == m_request) {
        if (settingsChanged)
            emit changed();
        return;
    }
    m_request = std::move(request);
    ++m_generation;
    m_image = {};
    m_loading = m_request.has_value();
    ++m_revision;
    emit changed();
    render();
}

void SideView::render() {
    if (m_rendering || !m_request)
        return;
    m_rendering = true;
    auto *watcher = new QFutureWatcher<QImage>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, generation = m_generation] {
        m_rendering = false;
        watcher->deleteLater();
        if (generation != m_generation) {
            render();
            return;
        }
        m_image = watcher->result();
        m_loading = false;
        ++m_revision;
        emit changed();
    });
    const Request request = *m_request;
    watcher->setFuture(QtConcurrent::run([request, catalog = m_catalog.path()] {
        return request.decoded.isNull() ? renderStoredPreview(catalog, request.source)
                                        : developPreview(request.decoded, request.source.size, request.source.edits);
    }));
}
