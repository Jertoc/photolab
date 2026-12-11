#include "batchexport.h"

#include "catalogsession.h"
#include "exportname.h"
#include "imaging/develop.h"
#include "imaging/photo_io.h"
#include "importcopy.h"
#include "metadatacontroller.h"
#include "offlinepreview.h"
#include "originalcheck.h"
#include "photolibrary.h"

#include <QDir>
#include <QHash>
#include <QEventLoopLocker>
#include <QFileInfo>
#include <QtConcurrentRun>
#include <memory>

namespace {
// How often one photo looks for another name when a file takes the chosen one during the write.
constexpr int nameRetries = 10;
} // namespace

BatchExport::BatchExport(PhotoLibrary &library, CatalogSession &catalog, QObject *parent)
    : QObject(parent), m_library(library), m_catalog(catalog) {}

bool BatchExport::start(const QList<int> &rows, const QString &folder, const ExportOptions &options) {
    const QFileInfo info(folder);
    // The real folder, as the catalog records originals, so a symlinked folder can't hide one's path.
    const QString canonical = info.canonicalFilePath();
    if (m_active || m_catalog.busy() || rows.isEmpty() || !options.isValid() || !QDir::isAbsolutePath(folder) ||
        canonical.isEmpty() || !info.isDir() || !info.isWritable())
        return false;
    m_items.clear();
    for (const int row : rows) {
        if (!m_library.contains(row))
            continue;
        const auto &photo = m_library.photo(row);
        Item item{row, photo.id, photo.path, photo.size, photo.pngExifOrientation, photo.edits(), std::nullopt,
                  photo.source, photo.metadata.captureOverride, photo.metadata.title};
        if (options.includeMetadata || options.includeLocation)
            item.metadata = photo.metadata;
        m_items.append(item);
    }
    if (m_items.isEmpty())
        return false;
    // Every cataloged original's path, so an export never takes one, even while it is missing: as
    // recorded, and in its folder's real path now, in case a folder on the way became a symlink.
    m_reserved.clear();
    QHash<QString, QString> realFolders;
    for (const auto &photo : m_library.photos()) {
        const QFileInfo original(photo.path);
        m_reserved.insert(importPathKey(QDir::cleanPath(photo.path)));
        const QString parent = original.absolutePath();
        auto real = realFolders.find(parent);
        if (real == realFolders.end())
            real = realFolders.insert(parent, QFileInfo(parent).canonicalFilePath());
        if (!real->isEmpty())
            m_reserved.insert(importPathKey(QDir(*real).filePath(original.fileName())));
    }
    m_folder = canonical;
    m_options = options;
    m_generation = m_library.generation();
    m_done = m_written = m_skipped = m_failed = 0;
    m_total = int(m_items.size());
    m_cancelling = false;
    m_active = true;
    m_catalog.setBusy(true);
    emit progressChanged();
    next();
    return true;
}

void BatchExport::cancel() {
    if (!m_active || m_cancelling)
        return;
    m_cancelling = true;
    emit progressChanged();
}

void BatchExport::next() {
    if (m_cancelling || m_done >= m_items.size()) {
        finish();
        return;
    }
    const Item item = m_items[m_done];
    auto *watcher = new QFutureWatcher<Outcome>(this);
    // Quitting waits for the photo being written.
    auto lock = std::make_shared<QEventLoopLocker>();
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, lock, item] {
        const Outcome outcome = watcher->result();
        watcher->deleteLater();
        if (outcome == Outcome::Written) {
            ++m_written;
            // Rows stay put within a generation (imports only append); the id and path make sure.
            if (m_library.generation() == m_generation && m_library.contains(item.row) &&
                m_library.photo(item.row).id == item.id && m_library.photo(item.row).path == item.path) {
                m_library.photo(item.row).exported = item.edits;
                emit photoExported();
            }
        } else if (outcome == Outcome::Skipped) {
            ++m_skipped;
        } else {
            ++m_failed;
        }
        ++m_done;
        emit progressChanged();
        next();
    });
    watcher->setFuture(QtConcurrent::run([item, folder = m_folder, options = m_options, reserved = m_reserved,
                                         catalog = m_catalog.path()] {
        QFileInfo sourceInfo(item.path);
        sourceInfo.stat();
        if (!sourceMatches(catalog, item.id, readOfflinePreview(catalog, item.id), sourceInfo))
            return Outcome::Skipped;
        const QImage image = readPhoto(item.path, item.pngExifOrientation);
        if (image.isNull() || image.size() != item.size || !sameFileVersion(sourceInfo, QFileInfo(item.path)))
            return Outcome::Skipped;
        // A photo cataloged before its source metadata was cached reads it from the original, which
        // was just checked, for the capture time it is named and stamped with.
        const auto record =
            item.source ? item.source : std::optional<SourceMetadataRecord>(readSourceRecord(item.path));
        std::optional<ExportMetadata> embedded;
        if (item.metadata)
            embedded = exportMetadataFor(*item.metadata, record, options.includeLocation);
        const QString capturedAt = !item.captureOverride.isEmpty() ? item.captureOverride
                                   : record && record->readOk      ? record->capturedAt
                                                                   : QString();
        const ExportNameFields fields{QFileInfo(item.path).completeBaseName(), capturedAt, item.title};
        const QImage rendered = developPhoto(image, item.edits);
        for (int attempt = 0; attempt < nameRetries; ++attempt) {
            const QString path = availableExportPath(folder, options.nameTemplate, fields, "jpg", reserved);
            if (path.isEmpty())
                return Outcome::Failed;
            const ExportResult result = writeExport(rendered, path, false, embedded, options);
            if (result == ExportResult::Written)
                return Outcome::Written;
            // Only a file that took the name during the write is worth another name.
            const QFileInfo now(path);
            if (result == ExportResult::MetadataFailed || !(now.exists() || now.isSymLink()))
                return Outcome::Failed;
        }
        return Outcome::Failed;
    }));
}

void BatchExport::finish() {
    const bool cancelled = m_cancelling && m_done < m_items.size();
    m_active = false;
    m_cancelling = false;
    m_items.clear();
    m_catalog.setBusy(false);
    emit progressChanged();
    emit finished(m_written, m_skipped, m_failed, cancelled);
}
