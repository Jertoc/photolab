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
#include "importplan.h"
#include "metadatacontroller.h"
#include "offlinepreview.h"
#include "originalcheck.h"
#include "photolibrary.h"
#include "sidecarimport.h"

bool ImportController::isImportablePhoto(const QString &path) {
    static const QSet<QByteArray> extensions = [] {
        QSet<QByteArray> set{"avif"};
        for (const auto &extension : rawPhotoExtensions())
            set.insert(extension.toLatin1());
        const auto formats = QImageReader::supportedImageFormats();
        for (const auto &format : formats)
            set.insert(format);
        return set;
    }();
    return extensions.contains(QFileInfo(path).suffix().toLower().toLatin1());
}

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
    start(urls, {}, {}, preset, metadataPreset, false);
}

QString ImportController::copyDestination(const QString &destination) {
    const QFileInfo folder(destination);
    const QString path = folder.canonicalFilePath();
    if (destination.isEmpty() || path.isEmpty() || !folder.isDir() || !folder.isWritable())
        return {};
    return path;
}

void ImportController::importCopies(const QList<QUrl> &urls, const QString &destination, const QString &prefix,
                                    const std::optional<EditPreset> &preset,
                                    const std::optional<MetadataPreset> &metadataPreset,
                                    const QString &nameTemplate, bool dateFolders) {
    if (m_catalog.busy() || !m_catalog.loadError().isEmpty())
        return;
    const QString path = copyDestination(destination);
    if (path.isEmpty()) {
        emit statusChanged(9);
        return;
    }
    if (prefix.contains('/') || prefix.contains(QChar(92)) || prefix.contains(QChar::Null)) {
        emit statusChanged(11);
        return;
    }
    const CopyNaming naming{nameTemplate, dateFolders, prefix};
    if (!naming.isValid()) {
        emit statusChanged(44);
        return;
    }
    start(urls, path, naming, preset, metadataPreset, false);
}

bool ImportController::importWatched(const QStringList &paths, const QString &destination, const CopyNaming &naming,
                                     const std::optional<EditPreset> &preset,
                                     const std::optional<MetadataPreset> &metadataPreset) {
    if (m_catalog.busy() || !m_catalog.loadError().isEmpty() || !naming.isValid())
        return false;
    QString folder;
    if (!destination.isEmpty()) {
        folder = copyDestination(destination);
        if (folder.isEmpty())
            return false;
    }
    QList<QUrl> urls;
    for (const auto &path : paths)
        urls.append(QUrl::fromLocalFile(path));
    start(urls, folder, naming, preset, metadataPreset, true);
    return true;
}

QStringList ImportController::candidates(const QList<QUrl> &urls, int *unavailable, int *known) const {
    QStringList paths;
    QSet<QString> pendingPaths;
    for (const auto &url : urls) {
        const auto path = url.isLocalFile() ? QFileInfo(url.toLocalFile()).canonicalFilePath() : QString{};
        if (path.isEmpty()) {
            if (unavailable)
                ++*unavailable;
        } else if (pendingPaths.contains(path) || m_library.rowForPath(path) >= 0) {
            if (known)
                ++*known;
        } else {
            paths.append(path);
            pendingPaths.insert(path);
        }
    }
    return paths;
}

QSet<QString> ImportController::reservedCopyPaths() const {
    // Each file once: a virtual copy shares its original's (issue #16). Missing originals still
    // occupy their catalog paths.
    QSet<QString> keys;
    keys.reserve(m_library.count());
    for (const auto &photo : m_library.photos())
        if (photo.copyOf.isEmpty())
            keys.insert(importPathKey(photo.path));
    return keys;
}

QStringList ImportController::copyNames(const QList<QUrl> &urls, const QString &destination,
                                        const QString &nameTemplate, bool dateFolders,
                                        const std::optional<MetadataPreset> &metadataPreset, int limit,
                                        const QString &prefix) const {
    const QString folder = copyDestination(destination);
    // As importCopies names them (a template leaves the prefix unused).
    const CopyNaming naming{nameTemplate, dateFolders, prefix};
    if (folder.isEmpty() || !naming.isSet() || !naming.isValid())
        return {};
    QStringList paths = candidates(urls, nullptr, nullptr);
    if (limit >= 0 && paths.size() > limit)
        paths = paths.mid(0, limit);
    // The plan the import worker makes from the same inputs; planning is in order, so the first
    // photos' names are theirs in the whole import's plan too.
    QList<CopySource> sources;
    for (const auto &path : std::as_const(paths))
        sources.append(readCopySource(path, metadataPreset));
    QSet<QString> reserved = reservedCopyPaths();
    const QStringList planned = planCopyPaths(sources, folder, naming, reserved);
    const QDir root(folder);
    QStringList names;
    for (const auto &path : planned)
        names.append(path.isEmpty() ? QString{} : root.relativeFilePath(path));
    return names;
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
        QStringList paths;
        QDirIterator files(root, QDir::Files | QDir::Readable | QDir::NoSymLinks, QDirIterator::Subdirectories);
        while (files.hasNext()) {
            const auto path = files.next();
            if (isImportablePhoto(path))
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

void ImportController::start(const QList<QUrl> &urls, const QString &destination, const CopyNaming &naming,
                             const std::optional<EditPreset> &preset,
                             const std::optional<MetadataPreset> &metadataPreset, bool watched) {
    if (m_catalog.busy() || !m_catalog.loadError().isEmpty())
        return;
    if (urls.isEmpty()) {
        if (!watched)
            emit statusChanged(1);
        return;
    }

    const bool copying = !destination.isEmpty();
    int unavailable = 0;
    int knownPaths = 0;
    const QStringList paths = candidates(urls, &unavailable, &knownPaths);
    // A watch folder's files already in the library are left alone without a word (issue #240).
    if (paths.isEmpty() && watched)
        return;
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
    const QSet<QString> reservedKeys = copying ? reservedCopyPaths() : QSet<QString>{};
    // A watch folder's import selects its first photo only when none is open, so it never takes away
    // the photo being edited.
    const bool selectFirst = !watched || m_library.selected() < 0;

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
            [this, watcher, spellings, preset, metadataPreset, selectFirst](int result) {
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
        if (batch.selectFirst && selectFirst)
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
    watcher->setFuture(QtConcurrent::run([paths, existingPaths, reservedKeys, destination, naming,
                                          metadataPreset, copying, unavailable, cancellation = m_copyCancellation,
                                          catalog = m_catalog.locked() ? m_catalog.path() : QString{}](
                                             QPromise<ImportBatch> &promise) {
        QSet<QString> reservedPathKeys = reservedKeys;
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

        // A rename template or date folders (issue #240): every copy's path is planned before the first
        // is written, by the function the dialog's preview uses, so the names are the ones shown. A
        // duplicate skipped below leaves its planned name unused.
        const bool planned = copying && naming.isSet();
        QHash<QString, CopySource> sources;
        QHash<QString, QString> plannedPaths;
        if (planned) {
            QList<CopySource> list;
            for (const auto &path : paths) {
                if (cancelled())
                    break;
                list.append(readCopySource(path, metadataPreset));
            }
            const QStringList targets = planCopyPaths(list, destination, naming, reservedPathKeys);
            for (qsizetype i = 0; i < list.size(); ++i) {
                sources.insert(list[i].path, list[i]);
                plannedPaths.insert(list[i].path, targets[i]);
            }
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
            // Read as it will be opened, so the first preview matches it pixel for pixel. Without a
            // size, it couldn't be opened.
            const PreviewSource read = readPreviewSource(path, true, {});
            if (read.image.isNull() || !read.fullSize.isValid()) {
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
            QString accepted;
            if (planned) {
                const QString target = plannedPaths.value(path);
                const QString key = importPathKey(QDir::cleanPath(target));
                const CopySource source = sources.value(path);
                reservedPathKeys.remove(key);
                accepted = copyImportFileTo(info, target, reservedPathKeys, cancelled, [&] {
                    return plannedCopyPath(destination, naming, source, reservedPathKeys);
                }, &copiedStamp);
                if (!target.isEmpty())
                    reservedPathKeys.insert(key);
            } else {
                accepted = copying
                    ? copyImportFile(info, destination, reservedPathKeys, cancelled, naming.prefix, &copiedStamp)
                    : path;
            }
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
            photo.size = read.fullSize;
            // Any PNG eXIf orientation was applied, as it will be for this photo from now on.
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
                photo.culling.rating = sidecar.rating;
                break;
            }
            if (!catalog.isEmpty()) {
                photo.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
                if (!fingerprint.digest.isEmpty() && sameFileVersion(acceptedInfo, QFileInfo(accepted))) {
                    // A copy has its own stamp, recorded only when it is the inode that was verified.
                    if (accepted != path)
                        fingerprint.stamp = copiedStamp;
                    saveVerifiedOriginal(catalog, photo.id, fingerprint, read.image);
                } else
                    cacheOriginal(catalog, photo.id, acceptedInfo, read.image);
                if (++cacheWrites % 32 == 0)
                    pruneOfflinePreviews(catalog);
            }
            batch.photos.append(std::move(photo));
            if (first) {
                batch.firstPreview = read.image;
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
