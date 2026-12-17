#include "importcontroller.h"

#include "imaging/editfields.h"

#include <QDir>
#include <QDirIterator>
#include <QEventLoopLocker>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QImageReader>
#include <QPromise>
#include <QSet>
#include <QUuid>
#include <QtConcurrentRun>
#include <algorithm>
#include <optional>

#include "catalogsession.h"
#include "filepicker.h"
#include "fingerprintcache.h"
#include "imaging/photo_io.h"
#include "importcopy.h"
#include "metadatacontroller.h"
#include "offlinepreview.h"
#include "originalcheck.h"
#include "photolibrary.h"
#include "sidecarimport.h"

ImportController::ImportController(PhotoLibrary &library, CatalogSession &catalog)
    : m_library(library), m_catalog(catalog) {}

void ImportController::setPicker(FilePicker *picker) {
    m_picker = picker;
    connect(picker, &FilePicker::importFolderSelected, this, &ImportController::scanFolder);
    connect(picker, &FilePicker::importDestinationSelected, this, [this](const QUrl &url) {
        if (url.isLocalFile())
            emit importDestinationSelected(url.toLocalFile());
    });
}

void ImportController::chooseDestination() {
    if (m_picker && !m_catalog.busy())
        m_picker->openImportDestination();
}

void ImportController::importPhotos(const QList<QUrl> &urls, const std::optional<EditPreset> &preset,
                                    const std::optional<MetadataPreset> &metadataPreset) {
    start(urls, {}, {}, preset, metadataPreset);
}

void ImportController::importCopies(const QList<QUrl> &urls, const QString &destination, const QString &prefix,
                                    const std::optional<EditPreset> &preset,
                                    const std::optional<MetadataPreset> &metadataPreset) {
    if (m_catalog.busy() || !m_catalog.loadError().isEmpty())
        return;
    const QFileInfo folder(destination);
    const QString path = folder.canonicalFilePath();
    if (destination.isEmpty() || path.isEmpty() || !folder.isDir() || !folder.isWritable()) {
        emit statusChanged(9);
        return;
    }
    if (prefix.contains('/') || prefix.contains(QChar(92)) || prefix.contains(QChar::Null)) {
        emit statusChanged(11);
        return;
    }
    start(urls, path, prefix, preset, metadataPreset);
}

void ImportController::chooseFolder() {
    if (m_picker && !m_catalog.busy() && m_catalog.loadError().isEmpty())
        m_picker->openImportFolder();
}

void ImportController::scanFolder(const QUrl &url) {
    if (m_catalog.busy() || !m_catalog.loadError().isEmpty() || !url.isLocalFile())
        return;
    const QFileInfo folder(url.toLocalFile());
    const QString root = folder.canonicalFilePath();
    if (!folder.isDir() || root.isEmpty() || !folder.isReadable()) {
        emit statusChanged(12);
        return;
    }
    m_catalog.setBusy(true);
    auto *watcher = new QFutureWatcher<QVariantList>(this);
    auto lock = std::make_shared<QEventLoopLocker>();
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, lock] {
        const auto files = watcher->result();
        watcher->deleteLater();
        m_catalog.setBusy(false);
        if (files.isEmpty())
            emit statusChanged(1);
        else
            emit importFolderScanned(files);
    });
    watcher->setFuture(QtConcurrent::run([root] {
        QSet<QByteArray> extensions{"avif"};
        for (const auto &extension : rawPhotoExtensions())
            extensions.insert(extension.toLatin1());
        const auto formats = QImageReader::supportedImageFormats();
        for (const auto &format : formats)
            extensions.insert(format);
        QStringList paths;
        QDirIterator files(root, QDir::Files | QDir::Readable | QDir::NoSymLinks, QDirIterator::Subdirectories);
        while (files.hasNext()) {
            const auto path = files.next();
            if (extensions.contains(QFileInfo(path).suffix().toLower().toLatin1()))
                paths.append(path);
        }
        paths.sort(Qt::CaseInsensitive);
        QVariantList result;
        const QDir folder(root);
        for (const auto &path : std::as_const(paths))
            result.append(QVariantMap{{"url", QUrl::fromLocalFile(path)}, {"name", folder.relativeFilePath(path)}});
        return result;
    }));
}

void ImportController::cancelCopy() {
    if (m_copyCancellation && !m_copyCancellation->exchange(true))
        emit copyImportChanged();
}

void ImportController::start(const QList<QUrl> &urls, const QString &destination, const QString &prefix,
                             const std::optional<EditPreset> &preset,
                             const std::optional<MetadataPreset> &metadataPreset) {
    if (m_catalog.busy() || !m_catalog.loadError().isEmpty())
        return;
    if (urls.isEmpty()) {
        emit statusChanged(1);
        return;
    }

    const bool copying = !destination.isEmpty();
    QStringList paths;
    QSet<QString> pendingPaths;
    int unavailable = 0;
    int knownPaths = 0;
    for (const auto &url : urls) {
        const auto path = url.isLocalFile() ? QFileInfo(url.toLocalFile()).canonicalFilePath() : QString{};
        if (path.isEmpty()) {
            ++unavailable;
        } else if (pendingPaths.contains(path) || m_library.rowForPath(path) >= 0) {
            ++knownPaths;
        } else {
            paths.append(path);
            pendingPaths.insert(path);
        }
    }
    if (paths.isEmpty()) {
        emit statusChanged(copying ? 0 : 1);
        if (copying) {
            emit importDuplicatesSkipped(knownPaths);
            emit copyImportFinished(0, unavailable, false);
        }
        return;
    }

    struct ImportBatch {
        QList<PhotoLibrary::Photo> photos;
        QImage firstPreview;
        bool selectFirst = false;
        int duplicates = 0;
        int failed = 0;
        // Sidecars that couldn't be read, and photos with two differing sidecars.
        int sidecarsUnreadable = 0;
        int sidecarsDiffering = 0;
        bool cancelled = false;
    };

    QStringList existingPaths;
    existingPaths.reserve(m_library.count());
    // Each file once: a virtual copy shares its original's (issue #16).
    for (const auto &photo : m_library.photos())
        if (photo.copyOf.isEmpty())
            existingPaths.append(photo.path);

    m_catalog.setBusy(true);
    if (copying) {
        m_copyCancellation = std::make_shared<std::atomic_bool>(false);
        emit copyImportChanged();
    }
    const int firstRow = m_library.count();
    auto *watcher = new QFutureWatcher<ImportBatch>(this);
    auto lock = std::make_shared<QEventLoopLocker>();
    // Keywords a photo already in the library uses keep that spelling, as the catalog would. The
    // library's spellings are gathered once per import, on the first batch that carries keywords,
    // and each batch adds its own. A keyword typed during the import may keep the sidecar's spelling
    // here; the catalog stores and reloads the first-saved one either way.
    auto spellings = std::make_shared<std::optional<QHash<QString, QString>>>();
    connect(watcher, &QFutureWatcherBase::resultReadyAt, this,
            [this, watcher, spellings, preset, metadataPreset](int result) {
        auto batch = watcher->resultAt(result);
        if (batch.photos.isEmpty())
            return;
        const bool hasKeywords = std::any_of(batch.photos.cbegin(), batch.photos.cend(),
                                             [](const PhotoLibrary::Photo &photo) { return !photo.metadata.keywords.isEmpty(); });
        if (hasKeywords && !*spellings) {
            QHash<QString, QString> known;
            for (const auto &photo : m_library.photos()) {
                for (const auto &keyword : photo.metadata.keywords)
                    known.insert(keywordKey(keyword), keyword);
            }
            *spellings = std::move(known);
        }
        for (auto &photo : batch.photos) {
            if (*spellings) {
                auto &known = **spellings;
                for (auto &keyword : photo.metadata.keywords) {
                    const QString key = keywordKey(keyword);
                    keyword = known.value(key, keyword);
                    known.insert(key, keyword);
                }
            }
            // The preset's fields, as the photo's first edit: undo returns it to unedited.
            if (preset) {
                const auto edits = editfields::apply(Adjustments{}, photo.size, preset->edits, preset->size,
                                                     editfields::fieldsOf(preset->groups));
                if (!(edits == Adjustments{})) {
                    photo.history = {Adjustments{}, edits};
                    photo.step = 1;
                }
            }
            // The metadata preset's fields, over the sidecar's (issue #235); the rest stay as read.
            const bool presetChanged = metadataPreset && applyMetadataPreset(photo.metadata, *metadataPreset);
            // Imported photos carry their folder, for the library's folder filter.
            const QString folder = QFileInfo(photo.path).dir().absolutePath();
            if (m_catalog.locked()) {
                CatalogPhoto record{photo.id, photo.path, photo.size, photo.edits(), folder, photo.culling};
                record.pngExifOrientation = photo.pngExifOrientation;
                record.source = photo.source;
                record.history = photo.catalogHistory();
                // Only a sidecar that was read or a metadata preset seeds metadata; otherwise the new
                // photo has none.
                if (photo.sidecarState == PhotoLibrary::SidecarRead || presetChanged)
                    record.metadata = photo.metadata;
                m_catalog.enqueue(record);
            }
        }
        const int start = m_library.count();
        m_library.append(std::move(batch.photos));
        if (batch.selectFirst)
            emit firstPhotoReady(start, batch.firstPreview);
        else
            m_catalog.queueSave();
    });
    connect(watcher, &QFutureWatcherBase::finished, this,
            [this, watcher, lock, firstRow, copying, knownPaths] {
        const auto result = watcher->resultAt(watcher->future().resultCount() - 1);
        const int completed = m_library.count() - firstRow;
        watcher->deleteLater();
        emit statusChanged(!copying && result.failed ? 2 : 0);
        emit importDuplicatesSkipped(result.duplicates + (copying ? knownPaths : 0));
        if (result.sidecarsUnreadable || result.sidecarsDiffering)
            emit importSidecarNotes(result.sidecarsUnreadable, result.sidecarsDiffering);
        if (copying) {
            m_copyCancellation.reset();
            emit copyImportFinished(completed, result.failed, result.cancelled);
        }
        m_catalog.setBusy(false);
        if (copying)
            emit copyImportChanged();
    });
    watcher->setFuture(QtConcurrent::run([paths, existingPaths, destination, prefix, copying, unavailable,
                                          cancellation = m_copyCancellation,
                                          catalog = m_catalog.locked() ? m_catalog.path() : QString{}](QPromise<ImportBatch> &promise) {
        const auto cancelled = [&] { return cancellation && cancellation->load(); };
        struct OriginalGroup {
            QList<QFileInfo> pending;
            QMultiHash<QByteArray, QFileInfo> fingerprints;
        };
        QHash<qint64, OriginalGroup> originalsBySize;
        for (const auto &path : existingPaths) {
            if (cancelled())
                break;
            QFileInfo info(path);
            info.stat();
            if (info.isFile())
                originalsBySize[info.size()].pending.append(info);
        }

        QSet<QString> reservedPathKeys;
        if (copying) {
            reservedPathKeys.reserve(existingPaths.size());
            for (const auto &path : existingPaths)
                reservedPathKeys.insert(importPathKey(path));
        }

        ImportBatch batch;
        SidecarFinder sidecars;
        int sidecarsUnreadable = 0, sidecarsDiffering = 0;
        bool first = true;
        int duplicates = 0;
        int failed = copying ? unavailable : 0;
        int cacheWrites = 0;
        for (const auto &path : paths) {
            if (cancelled())
                break;
            QFileInfo info(path);
            info.stat();
            const qint64 size = info.size();
            const QImage image = readPhoto(path);
            if (image.isNull()) {
                ++failed;
                continue;
            }

            auto &originals = originalsBySize[size];
            Fingerprint fingerprint;
            if (!originals.pending.isEmpty() || !originals.fingerprints.isEmpty())
                fingerprint = fingerprintFile(info, cancelled);
            if (!fingerprint.digest.isEmpty()) {
                const auto matches = originals.fingerprints.values(fingerprint.digest);
                bool duplicate = std::any_of(matches.cbegin(), matches.cend(), [](const QFileInfo &original) {
                    return sameFileVersion(original, QFileInfo(original.filePath()));
                });
                while (!duplicate && !originals.pending.isEmpty() && !cancelled()) {
                    const QFileInfo original = originals.pending.takeLast();
                    const auto originalFingerprint = fingerprintFile(original, cancelled).digest;
                    if (!originalFingerprint.isEmpty())
                        originals.fingerprints.insert(originalFingerprint, original);
                    duplicate = originalFingerprint == fingerprint.digest;
                }
                // Reading same-size originals can take long enough for the candidate to change.
                if (!sameFileVersion(info, QFileInfo(path))) {
                    fingerprint = {};
                } else if (duplicate) {
                    ++duplicates;
                    continue;
                }
            }
            if (cancelled())
                break;

            FileStamp copiedStamp;
            const QString accepted = copying
                ? copyImportFile(info, destination, reservedPathKeys, cancelled, prefix, &copiedStamp) : path;
            if (accepted.isEmpty()) {
                if (cancelled())
                    break;
                ++failed;
                continue;
            }
            if (copying)
                reservedPathKeys.insert(importPathKey(accepted));
            QFileInfo acceptedInfo = accepted == path ? info : QFileInfo(accepted);
            if (accepted != path)
                acceptedInfo.stat();
            if (fingerprint.digest.isEmpty())
                originals.pending.append(acceptedInfo);
            else
                originals.fingerprints.insert(fingerprint.digest, acceptedInfo);

            PhotoLibrary::Photo photo;
            photo.path = accepted;
            photo.size = image.size();
            // readPhoto applied any PNG eXIf orientation, as it will for this photo from now on.
            photo.pngExifOrientation = true;
            // The file's own metadata is cached with the photo, so it shows while offline too.
            photo.source = readSourceRecord(accepted);
            // The sidecar beside the chosen file, only read. A copy's sidecar stays beside the
            // source: it seeds the metadata, but its stamp isn't recorded for the copy.
            const SidecarImport sidecar = sidecars.read(path, photo.source->capturedAt, accepted == path);
            photo.sidecarName = sidecar.name;
            if (sidecar.differing)
                ++sidecarsDiffering;
            switch (sidecar.state) {
            case SidecarImport::None:
                photo.sidecarState = PhotoLibrary::SidecarNone;
                break;
            case SidecarImport::Unreadable:
                photo.sidecarState = PhotoLibrary::SidecarUnreadable;
                ++sidecarsUnreadable;
                break;
            case SidecarImport::Read:
                photo.sidecarState = PhotoLibrary::SidecarRead;
                photo.metadata = sidecar.metadata;
                break;
            }
            if (!catalog.isEmpty()) {
                photo.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
                if (!fingerprint.digest.isEmpty() && sameFileVersion(acceptedInfo, QFileInfo(accepted))) {
                    // A copy has its own stamp, recorded only when it is the inode that was verified.
                    if (accepted != path)
                        fingerprint.stamp = copiedStamp;
                    saveVerifiedOriginal(catalog, photo.id, fingerprint, image);
                } else
                    cacheOriginal(catalog, photo.id, acceptedInfo, image);
                if (++cacheWrites % 32 == 0)
                    pruneOfflinePreviews(catalog);
            }
            batch.photos.append(std::move(photo));
            if (first) {
                batch.firstPreview = resizedPreview(image, previewBounds);
                batch.selectFirst = true;
                first = false;
            }
            // Publish the first result immediately, then add rows in small batches.
            if (batch.selectFirst || batch.photos.size() == BatchSize) {
                promise.addResult(std::move(batch));
                batch = {};
            }
        }
        // Publish the final duplicate count even when the last photo batch was already sent.
        batch.duplicates = duplicates;
        batch.failed = failed;
        batch.sidecarsUnreadable = sidecarsUnreadable;
        batch.sidecarsDiffering = sidecarsDiffering;
        batch.cancelled = cancelled();
        pruneOfflinePreviews(catalog);
        promise.addResult(std::move(batch));
    }));
}
