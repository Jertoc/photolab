#include "offlineoriginals.h"

#include <QEventLoopLocker>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QMutex>
#include <QtConcurrentRun>
#include <algorithm>
#include <memory>
#include <optional>
#include <utility>

#include "catalog.h"
#include "catalogsession.h"
#include "filepicker.h"
#include "fingerprintcache.h"
#include "imaging/photo_io.h"
#include "importcopy.h"
#include "metadatacontroller.h"
#include "offlinepreview.h"
#include "originalcheck.h"
#include "photolibrary.h"
#include "profilestore.h"
#include "thumbnailcache.h"

namespace {
QMutex previewHookMutex;
std::function<void()> previewCheckedHook;

void previewChecked() {
    std::function<void()> hook;
    {
        QMutexLocker lock(&previewHookMutex);
        hook = previewCheckedHook;
    }
    if (hook)
        hook();
}
} // namespace

namespace offline_originals_testing {
namespace {
quint64 keptReadsAhead = 0;
}
void setPreviewCheckedHook(std::function<void()> hook) {
    QMutexLocker lock(&previewHookMutex);
    previewCheckedHook = std::move(hook);
}
quint64 readsAheadKept() {
    return keptReadsAhead;
}
}

OfflineOriginals::OfflineOriginals(PhotoLibrary &library, CatalogSession &catalog, ThumbnailCache &thumbnails)
    : m_library(library), m_catalog(catalog), m_thumbnails(thumbnails) {
    connect(&m_sourceWatcher, &QFileSystemWatcher::fileChanged, this, [this](const QString &path) {
        if (m_library.selected() < 0 || m_catalog.transfer() || m_library.selectedPhoto().path != path)
            return;
        ++m_sourceGeneration;
        m_originalPreview = {};
        m_library.selectedPhoto().missing = false;
        m_thumbnails.remove(m_library.selectedPhoto().key());
        emit sourceUpdated();
        loadSelectedPreview();
    });
}

bool OfflineOriginals::sourceReady() const {
    return m_library.selected() >= 0 && !m_library.selectedPhoto().missing && !m_originalPreview.isNull();
}

bool OfflineOriginals::sourceMissing() const {
    return m_library.selected() >= 0 && m_library.selectedPhoto().missing;
}

bool OfflineOriginals::sourceChanged() const {
    return sourceMissing() && m_library.selectedPhoto().changed;
}

void OfflineOriginals::reset() {
    m_originalPreview = {};
    m_kept.clear();
    m_relinkSelection.clear();
}

void OfflineOriginals::select(int row, QImage original) {
    ++m_sourceGeneration;
    m_library.setSelected(row);
    m_library.photo(row).missing = false;
    watchSelectedSource();
    m_originalPreview = std::move(original);
    if (sourceReady())
        m_thumbnails.offer(m_library.photo(row).key(), m_originalPreview);
}

OfflineOriginals::ProfilePreview OfflineOriginals::wantedProfilePreview() const {
    if (!sourceReady())
        return {};
    const auto &photo = m_library.selectedPhoto();
    ProfilePreview wanted;
    wanted.photo = photo.key();
    wanted.original = m_originalPreview.cacheKey();
    wanted.profile = takesCameraProfile(photo.path) ? photo.edits().cameraProfile.id : QString();
    return wanted;
}

bool OfflineOriginals::profilePreviewCurrent() const {
    const ProfilePreview wanted = wantedProfilePreview();
    return !wanted.profile.isEmpty() && wanted.photo == m_profilePreview.photo &&
           wanted.original == m_profilePreview.original && wanted.profile == m_profilePreview.profile;
}

QImage OfflineOriginals::developedPreview() const {
    return profilePreviewCurrent() && !m_profilePreview.image.isNull() ? m_profilePreview.image : m_originalPreview;
}

QImage OfflineOriginals::previewThrough(const QString &profile) const {
    if (m_library.selected() < 0 || profile.isEmpty() || !takesCameraProfile(m_library.selectedPhoto().path))
        return m_originalPreview;
    const ProfilePreview wanted = wantedProfilePreview();
    return wanted.photo == m_profilePreview.photo && wanted.original == m_profilePreview.original &&
                   profile == m_profilePreview.profile
               ? m_profilePreview.image
               : QImage();
}

void OfflineOriginals::retryProfilePreview(bool discardReadUnderWay) {
    if (m_profilePreview.missing || m_profilePreview.failed)
        m_profilePreview = {};
    if (discardReadUnderWay)
        ++m_profileGeneration;
    loadProfilePreview();
}

void OfflineOriginals::forgetProfilePreview() {
    m_profilePreview = {};
    ++m_profileGeneration;
    loadProfilePreview();
}

bool OfflineOriginals::cameraProfileMissing() const {
    return profilePreviewCurrent() && m_profilePreview.missing;
}

bool OfflineOriginals::cameraProfileFailed() const {
    return profilePreviewCurrent() && m_profilePreview.failed;
}

void OfflineOriginals::loadProfilePreview() {
    if (m_loadingProfile || m_catalog.transfer())
        return;
    const ProfilePreview wanted = wantedProfilePreview();
    if (wanted.profile.isEmpty() || profilePreviewCurrent())
        return;
    m_loadingProfile = true;
    const auto &photo = m_library.selectedPhoto();
    auto *watcher = new QFutureWatcher<ProfilePreview>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, wanted, generation = m_profileGeneration] {
        ProfilePreview result = watcher->result();
        watcher->deleteLater();
        m_loadingProfile = false;
        // Kept only for the preview and profile it was read for, and only if not forgotten since;
        // anything else reads again.
        const ProfilePreview now = wantedProfilePreview();
        if (generation == m_profileGeneration && now.photo == wanted.photo && now.original == wanted.original && now.profile == wanted.profile) {
            m_profilePreview = std::move(result);
            m_profilePreview.photo = wanted.photo;
            m_profilePreview.original = wanted.original;
            m_profilePreview.profile = wanted.profile;
            emit sourceUpdated();
        }
        loadProfilePreview();
    });
    watcher->setFuture(QtConcurrent::run([path = photo.path, size = photo.size, oriented = photo.pngExifOrientation,
                                         choice = photo.edits().cameraProfile] {
        ProfilePreview result;
        const ChosenCameraProfile profile = chosenCameraProfile(choice);
        if (profile.missing) {
            result.missing = true;
            return result;
        }
        QFileInfo source(path);
        source.stat();
        const QImage image = readPhoto(path, oriented, false, ExportProfile::SRgb, profile.get());
        // The original was checked when its preview was read; one that changed since is read again
        // when the watcher sees it.
        if (image.size() != size || !sameFileVersion(source, QFileInfo(path))) {
            result.failed = true;
            return result;
        }
        result.image = resizedPreview(image, previewBounds);
        return result;
    }));
}

void OfflineOriginals::watchSelectedSource() {
    const QString path = m_library.selected() >= 0 ? m_library.selectedPhoto().path : QString{};
    const auto watched = m_sourceWatcher.files();
    if (watched.contains(path))
        return;
    if (!watched.isEmpty())
        m_sourceWatcher.removePaths(watched);
    if (QFileInfo(path).isFile())
        m_sourceWatcher.addPath(path);
}

OfflineOriginals::ReadAhead OfflineOriginals::readSource(const QString &path, const QSize &size, bool oriented) {
    ReadAhead result{path, size, oriented};
    const FileStamp before = fileStamp(path);
    result.read = readPreviewSource(path, oriented, size);
    // A failed read keeps no stamp, so it is never used: the photo is read again when opened.
    if (!result.read.image.isNull() && before == fileStamp(path) && stampSettled(before))
        result.stamp = before;
    return result;
}

const OfflineOriginals::ReadAhead *OfflineOriginals::keptRead(const QString &path, const QSize &size,
                                                              bool oriented) const {
    for (const auto &kept : m_kept)
        if (kept.path == path && kept.size == size && kept.oriented == oriented)
            return &kept;
    return nullptr;
}

void OfflineOriginals::keepRead(ReadAhead read) {
    // The selected photo and those either side of it, with one to spare for a step back.
    constexpr qsizetype keptReads = 4;
    m_kept.removeIf([&](const ReadAhead &kept) {
        return kept.path == read.path && kept.size == read.size && kept.oriented == read.oriented;
    });
    m_kept.prepend(std::move(read));
    while (m_kept.size() > keptReads)
        m_kept.removeLast();
}

void OfflineOriginals::readAhead() {
    if (m_readingAhead || m_loadingPreview || m_catalog.transfer() || m_library.selected() < 0)
        return;
    const auto &model = m_library.libraryModel();
    const int shown = model.rowForKey(m_library.selectedPhoto().key());
    if (shown < 0)
        return;
    for (const int row : {shown + 1, shown - 1}) {
        const int source = model.sourceRowForKey(model.keyAt(row));
        if (!m_library.contains(source))
            continue;
        const auto &photo = m_library.photo(source);
        if (photo.missing || keptRead(photo.path, photo.size, photo.pngExifOrientation))
            continue;
        m_readingAhead = true;
        auto *watcher = new QFutureWatcher<ReadAhead>(this);
        connect(watcher, &QFutureWatcherBase::finished, this,
                [this, watcher, generation = m_library.generation()] {
            watcher->deleteLater();
            m_readingAhead = false;
            if (generation != m_library.generation())
                return;
            // A failed read is kept too, so it isn't tried again and again; it is never used.
            keepRead(watcher->result());
            ++offline_originals_testing::keptReadsAhead;
            readAhead();
        });
        watcher->setFuture(QtConcurrent::run(&OfflineOriginals::readSource, photo.path, photo.size,
                                             photo.pngExifOrientation));
        return;
    }
}

void OfflineOriginals::loadSelectedPreview() {
    if (m_loadingPreview || m_catalog.transfer() || !m_catalog.loadError().isEmpty() ||
        m_library.selected() < 0 || sourceReady() || sourceMissing())
        return;

    m_loadingPreview = true;
    const auto &photo = m_library.selectedPhoto();
    struct Preview {
        QImage image;
        bool missing = false;
        bool changed = false;
        // The read the preview came from, to keep.
        ReadAhead read = {};
    };
    std::optional<ReadAhead> kept;
    if (const auto *read = keptRead(photo.path, photo.size, photo.pngExifOrientation); read && read->stamp.isValid())
        kept = *read;
    auto *watcher = new QFutureWatcher<Preview>(this);
    connect(watcher, &QFutureWatcherBase::finished, this,
            [this, watcher, index = m_library.selected(), generation = m_library.generation(),
             sourceGeneration = m_sourceGeneration, path = photo.path] {
        const auto preview = watcher->result();
        watcher->deleteLater();
        m_loadingPreview = false;
        if (generation == m_library.generation() && sourceGeneration == m_sourceGeneration &&
            index == m_library.selected() && m_library.photo(index).path == path) {
            m_library.photo(index).missing = preview.missing;
            m_library.photo(index).changed = preview.changed;
            m_originalPreview = preview.image;
            watchSelectedSource();
            m_thumbnails.offer(m_library.photo(index).key(), preview.image);
            if (!preview.missing)
                emit originalLoaded(index);
            emit sourceUpdated();
        }
        if (generation == m_library.generation() && !preview.missing && preview.read.stamp.isValid())
            keepRead(preview.read);
        loadSelectedPreview();
        readAhead();
        m_thumbnails.loadNext();
    });
    watcher->setFuture(QtConcurrent::run([path = photo.path, expectedSize = photo.size,
                                         oriented = photo.pngExifOrientation,
                                         id = photo.id, catalog = m_catalog.path(), kept] {
        QFileInfo source(path);
        source.stat();
        // Read ahead from this file as it is now, or read now.
        const ReadAhead fresh = kept && fileStamp(path) == kept->stamp ? *kept : readSource(path, expectedSize, oriented);
        const PreviewSource &read = fresh.read;
        // Its camera, for the camera profile picker and paste (issue #144), off the GUI thread.
        cachedCameraModel(path);
        // The fingerprint and stamp only: the saved preview's pixels are needed only if the original
        // no longer matches, or the record holds none (an evicted preview).
        const auto cached = readOfflinePreview(catalog, id, false);
        const bool matches = sourceMatches(catalog, id, cached, source);
        previewChecked();
        if (read.fullSize == expectedSize && matches && sameFileVersion(source, QFileInfo(path))) {
            if (!cached.hasPreview) {
                // A verified fingerprint is reused for an evicted preview instead of hashing again.
                if (cached.fingerprint.isEmpty())
                    cacheOriginal(catalog, id, source, read.image);
                else
                    saveOfflinePreview(catalog, id, {cached.fingerprint, resizedPreview(read.image, QSize(512, 512))});
                pruneOfflinePreviews(catalog);
            }
            return Preview{read.image, false, false, fresh};
        }
        // A same-size photo with different bytes was usually rewritten in place, for example by a metadata
        // editor. It stays offline until the user confirms it with acceptChangedSource().
        const bool changed = !matches && !read.image.isNull() && read.fullSize == expectedSize &&
                             sameFileVersion(source, QFileInfo(path));
        return Preview{readOfflinePreview(catalog, id).image, true, changed};
    }));
}

void OfflineOriginals::retrySource() {
    if (m_catalog.transfer() || !sourceMissing())
        return;
    m_thumbnails.remove(m_library.selectedPhoto().key());
    m_originalPreview = {};
    m_library.selectedPhoto().missing = false;
    m_library.selectedPhoto().changed = false;
    emit sourceUpdated();
    loadSelectedPreview();
}

void OfflineOriginals::acceptChangedSource() {
    if (!sourceChanged() || !m_catalog.canBackup())
        return;
    m_catalog.beginTransfer();
    struct Accepted {
        QString error;
        QImage preview;
        SourceMetadataRecord source;
        bool sourceSaved = false;
    };
    auto *watcher = new QFutureWatcher<Accepted>(this);
    auto eventLock = std::make_shared<QEventLoopLocker>();
    const auto photo = m_library.selectedPhoto();
    // Photos sharing the file (virtual copies and their original, issue #16) accept it together.
    QStringList siblings;
    for (const auto &other : m_library.photos())
        if (other.path == photo.path && other.id != photo.id && !other.id.isEmpty())
            siblings.append(other.id);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, eventLock, id = photo.id, siblings] {
        const auto result = watcher->result();
        watcher->deleteLater();
        bool saveSource = false;
        if (result.error.isEmpty()) {
            for (const auto &sibling : siblings) {
                const int row = m_library.rowForKey(sibling);
                if (!m_library.contains(row))
                    continue;
                auto &other = m_library.photo(row);
                m_thumbnails.remove(other.key());
                other.missing = false;
                other.changed = false;
                other.source = result.source;
            }
        }
        if (result.error.isEmpty() && m_library.selected() >= 0 && m_library.selectedPhoto().id == id) {
            auto &selected = m_library.selectedPhoto();
            m_thumbnails.remove(selected.key());
            selected.missing = false;
            selected.changed = false;
            selected.source = result.source;
            saveSource = !result.sourceSaved;
            m_originalPreview = result.preview;
            // Replace a thumbnail already on screen with the accepted file's.
            m_thumbnails.offer(selected.key(), result.preview);
            watchSelectedSource();
            emit sourceUpdated();
        }
        m_catalog.finishTransfer(result.error, 13);
        // A record the transfer couldn't write is saved normally, once nothing is queued during a transfer.
        if (saveSource && m_library.selected() >= 0 && m_library.selectedPhoto().id == id && m_catalog.writable()) {
            MetadataParts parts;
            parts.source = true;
            parts.history = false;
            m_catalog.enqueuePhoto(m_library.selectedPhoto(), parts);
            m_catalog.queueSave();
        }
    });
    watcher->setFuture(QtConcurrent::run([catalog = m_catalog.path(), catalogLock = m_catalog.lock(), photo, siblings] {
        Q_UNUSED(catalogLock);
        // Verify again: the file may have changed since the offline check.
        QFileInfo source(photo.path);
        source.stat();
        const PreviewSource read = readPreviewSource(photo.path, photo.pngExifOrientation, photo.size);
        if (read.image.isNull() || read.fullSize != photo.size)
            return Accepted{tr("The changed file could not be read or no longer matches this photo's size."), {}, {}, false};
        const auto fingerprint = fingerprintFile(source, [] { return false; });
        if (fingerprint.digest.isEmpty() || !sameFileVersion(source, QFileInfo(photo.path)))
            return Accepted{tr("The replacement could not be read or changed during verification."), {}, {}, false};
        for (const auto &id : QStringList{photo.id} + siblings) {
            saveVerifiedOriginal(catalog, id, fingerprint, read.image);
            if (readOfflinePreview(catalog, id).fingerprint != fingerprint.digest)
                return Accepted{tr("The changed file could not be recorded. Try again."), {}, {}, false};
        }
        // A new fingerprint means new bytes: read the source metadata again, even after a failed read.
        const auto metadata = readSourceRecord(photo.path);
        bool saved = true;
        for (const auto &id : QStringList{photo.id} + siblings)
            saved &= saveSourceMetadata(catalog, id, metadata).isEmpty();
        return Accepted{{}, read.image, metadata, saved};
    }));
}

void OfflineOriginals::chooseReplacement() {
    if (!m_picker || !sourceMissing() || !m_catalog.canBackup())
        return;
    m_relinkSelection = m_library.selectedPhoto().id;
    m_picker->openReplacementPhoto();
}

void OfflineOriginals::replacementSelected(const QUrl &url) {
    if (m_library.selected() >= 0 && m_library.selectedId() == std::exchange(m_relinkSelection, {}))
        relinkOriginal(url);
}

void OfflineOriginals::relinkOriginal(const QUrl &url) {
    if (!sourceMissing() || !m_catalog.canBackup() || !url.isLocalFile())
        return;
    const auto photo = m_library.selectedPhoto();
    QFileInfo source(url.toLocalFile());
    const QString target = source.canonicalFilePath();
    if (target == photo.path) {
        retrySource();
        return;
    }
    const auto targetKey = importPathKey(target);
    if (target.isEmpty() || std::any_of(m_library.photos().cbegin(), m_library.photos().cend(),
                                        [&](const PhotoLibrary::Photo &other) {
                                            return importPathKey(other.path) == targetKey;
                                        })) {
        m_catalog.setTransferError(tr("Choose an available file that isn’t already in the catalog."));
        return;
    }

    m_catalog.beginTransfer();
    struct Relink {
        QString error;
        QImage preview;
    };
    auto *watcher = new QFutureWatcher<Relink>(this);
    auto eventLock = std::make_shared<QEventLoopLocker>();
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, eventLock, target] {
        const auto result = watcher->result();
        watcher->deleteLater();
        if (result.error.isEmpty()) {
            // The catalog moved every photo of the file; so does the library.
            const QString previous = m_library.selectedPhoto().path;
            for (int row = 0; row < m_library.count(); ++row) {
                auto &photo = m_library.photo(row);
                if (photo.path != previous)
                    continue;
                m_thumbnails.remove(photo.key());
                photo.path = target;
                photo.missing = false;
                photo.changed = false;
            }
            m_originalPreview = result.preview;
            emit relinked();
            watchSelectedSource();
            emit sourceUpdated();
        }
        m_catalog.finishTransfer(result.error, 10);
    });
    watcher->setFuture(QtConcurrent::run([catalog = m_catalog.path(), catalogLock = m_catalog.lock(),
                                         photo, target] {
        Q_UNUSED(catalogLock);
        const auto expected = readOfflinePreview(catalog, photo.id);
        if (expected.fingerprint.isEmpty())
            return Relink{tr("This original has no cached fingerprint. Restore it to its saved location."), {}};
        QFileInfo source(target);
        source.stat();
        // A match records the new file's stamp, so it opens without another hash once relinked.
        if (!sourceMatches(catalog, photo.id, expected, source))
            return Relink{tr("This file does not match the original."), {}};
        const PreviewSource read = readPreviewSource(target, photo.pngExifOrientation, photo.size);
        if (read.image.isNull() || read.fullSize != photo.size || !sameFileVersion(source, QFileInfo(target)))
            return Relink{tr("The replacement could not be read or changed during verification."), {}};
        return Relink{relinkCatalogPhoto(catalog, photo.id, photo.path, target),
                      read.image};
    }));
}
