#include "batchexport.h"

#include "lookstore.h"

#include "catalogsession.h"
#include "exportname.h"
#include "imaging/develop.h"
#include "imaging/photo_io.h"
#include "importcopy.h"
#include "metadatacontroller.h"
#include "offlinepreview.h"
#include "profilestore.h"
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

}  // namespace

bool isBatchExportFormat(const QString &suffix) {
    static const QStringList suffixes{"jpg", "png", "tif", "avif", "jxl"};
    return suffixes.contains(suffix);
}

namespace {

// The folder's real path when it's an existing writable folder given absolutely, else empty.
QString usableFolder(const QString &folder) {
    const QFileInfo info(folder);
    // The real folder, as the catalog records originals, so a symlinked folder can't hide one's path.
    const QString canonical = info.canonicalFilePath();
    if (!QDir::isAbsolutePath(folder) || canonical.isEmpty() || !info.isDir() || !info.isWritable())
        return {};
    return canonical;
}
} // namespace

BatchExport::BatchExport(PhotoLibrary &library, CatalogSession &catalog, QObject *parent)
    : QObject(parent), m_library(library), m_catalog(catalog) {}

bool BatchExport::canRetry() const {
    return !m_active && m_library.generation() == m_generation && std::any_of(m_jobs.cbegin(), m_jobs.cend(),
                                    [](const Job &job) { return job.state != JobState::Written; });
}

bool BatchExport::start(const QList<int> &rows, const QString &folder, const ExportOptions &options,
                        const QString &suffix) {
    const QString canonical = usableFolder(folder);
    if (m_active || m_catalog.busy() || rows.isEmpty() || !options.isValid() || !isBatchExportFormat(suffix) ||
        canonical.isEmpty())
        return false;
    QList<Item> items;
    const QHash<QString, QStringList> synonyms = m_library.keywordSynonyms();
    for (const int row : rows) {
        if (!m_library.contains(row))
            continue;
        const auto &photo = m_library.photo(row);
        Item item{row, photo.id, photo.path, photo.size, photo.pngExifOrientation, photo.edits(), std::nullopt,
                  photo.source, photo.metadata.captureOverride, photo.metadata.title};
        if (options.includeMetadata || options.includeLocation) {
            item.metadata = photo.metadata;
            item.synonyms = synonyms;
        }
        items.append(item);
    }
    if (items.isEmpty())
        return false;
    emit jobsAboutToReset();
    m_items = items;
    m_jobs.clear();
    for (const Item &item : std::as_const(m_items))
        m_jobs.append({QFileInfo(item.path).fileName(), JobState::Waiting, JobReason::None, {}});
    emit jobsReset();
    m_folder = canonical;
    m_options = options;
    m_suffix = suffix;
    m_generation = m_library.generation();
    QList<int> all;
    for (int i = 0; i < m_items.size(); ++i)
        all.append(i);
    run(all);
    return true;
}

BatchExport::RetryResult BatchExport::retryUnfinished() {
    if (m_active || m_catalog.busy())
        return RetryResult::Busy;
    QList<int> unfinished;
    for (int i = 0; i < m_jobs.size(); ++i)
        if (m_jobs[i].state != JobState::Written)
            unfinished.append(i);
    if (unfinished.isEmpty())
        return RetryResult::NothingToRetry;
    // The jobs name photos of the library they were made in.
    if (m_library.generation() != m_generation)
        return RetryResult::LibraryReplaced;
    const QString canonical = usableFolder(m_folder);
    if (canonical.isEmpty())
        return RetryResult::FolderUnavailable;
    m_folder = canonical;
    for (const int i : unfinished)
        setJob(i, JobState::Waiting);
    run(unfinished);
    return RetryResult::Started;
}

void BatchExport::clear() {
    if (m_active || m_jobs.isEmpty())
        return;
    emit jobsAboutToReset();
    m_jobs.clear();
    m_items.clear();
    emit jobsReset();
}

bool BatchExport::reserveOriginals() {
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
    return true;
}

void BatchExport::run(const QList<int> &indexes) {
    reserveOriginals();
    m_queue = indexes;
    m_done = m_written = m_skipped = m_failed = 0;
    m_total = int(m_queue.size());
    m_cancelling = false;
    m_active = true;
    m_catalog.setBusy(true);
    emit progressChanged();
    next();
}

void BatchExport::cancel() {
    if (!m_active || m_cancelling)
        return;
    m_cancelling = true;
    emit progressChanged();
}

void BatchExport::setJob(int index, JobState state, JobReason reason, const QString &output) {
    m_jobs[index] = {m_jobs[index].name, state, reason, output};
    emit jobChanged(index);
}

void BatchExport::next() {
    if (m_cancelling || m_done >= m_queue.size()) {
        finish();
        return;
    }
    const int index = m_queue[m_done];
    const Item item = m_items[index];
    setJob(index, JobState::Exporting);
    auto *watcher = new QFutureWatcher<Result>(this);
    // Quitting waits for the photo being written.
    auto lock = std::make_shared<QEventLoopLocker>();
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, lock, item, index] {
        const Result result = watcher->result();
        watcher->deleteLater();
        if (result.state == JobState::Written) {
            ++m_written;
            // Rows stay put within a generation (imports only append); the id and path make sure.
            if (m_library.generation() == m_generation && m_library.contains(item.row) &&
                m_library.photo(item.row).id == item.id && m_library.photo(item.row).path == item.path) {
                m_library.photo(item.row).exported = item.edits;
                emit photoExported();
            }
        } else if (result.state == JobState::Skipped) {
            ++m_skipped;
        } else {
            ++m_failed;
        }
        setJob(index, result.state, result.reason, result.output);
        ++m_done;
        emit progressChanged();
        next();
    });
    watcher->setFuture(QtConcurrent::run([item, folder = m_folder, options = m_options, suffix = m_suffix,
                                         reserved = m_reserved, catalog = m_catalog.path()]() -> Result {
        QFileInfo sourceInfo(item.path);
        sourceInfo.stat();
        if (!sourceInfo.exists())
            return {JobState::Skipped, JobReason::Offline, {}};
        if (!sourceMatches(catalog, item.id, readOfflinePreview(catalog, item.id, false), sourceInfo))
            return {JobState::Skipped, JobReason::Changed, {}};
        // Nor a photo whose masks, from a newer Photo Lab, this build can't apply (issue #22).
        if (item.edits.hasUnknownMasks())
            return {JobState::Failed, JobReason::MasksUnknown, {}};
        // Nor one whose heal and clone spots are from a newer Photo Lab (issue #24).
        if (item.edits.hasUnknownRetouch())
            return {JobState::Failed, JobReason::RetouchUnknown, {}};
        // A RAW whose profile is gone isn't exported in the built-in color instead.
        const ChosenCameraProfile profile = takesCameraProfile(item.path)
                                                ? chosenCameraProfile(item.edits.cameraProfile)
                                                : ChosenCameraProfile{};
        if (profile.missing)
            return {JobState::Failed, JobReason::ProfileMissing, {}};
        // Read once: the table checked here is the one developed, even if the file goes meanwhile.
        const ChosenLook look = chosenLook(item.edits.look);
        if (look.missing)
            return {JobState::Failed, JobReason::LookMissing, {}};
        const QImage image = readPhoto(item.path, item.pngExifOrientation, options.highBitDepth,
                                       ExportProfile(options.colorProfile), profile.get());
        if (image.isNull() && profile.get() && sameFileVersion(sourceInfo, QFileInfo(item.path)))
            return {JobState::Failed, JobReason::ProfileFailed, {}};
        if (image.isNull())
            return {JobState::Skipped, JobReason::Unreadable, {}};
        if (image.size() != item.size || !sameFileVersion(sourceInfo, QFileInfo(item.path)))
            return {JobState::Skipped, JobReason::Changed, {}};
        // A photo cataloged before its source metadata was cached reads it from the original, which
        // was just checked, for the capture time it is named and stamped with.
        const auto record =
            item.source ? item.source : std::optional<SourceMetadataRecord>(readSourceRecord(item.path));
        std::optional<ExportMetadata> embedded;
        if (item.metadata)
            embedded = exportMetadataFor(*item.metadata, record, options.includeLocation, item.synonyms);
        const QString capturedAt = !item.captureOverride.isEmpty() ? item.captureOverride
                                   : record && record->readOk      ? record->capturedAt
                                                                   : QString();
        const ExportNameFields fields{QFileInfo(item.path).completeBaseName(), capturedAt, item.title};
        Adjustments developed = item.edits;
        developed.look = {};
        const QImage rendered =
            developPhoto(developInput(image, options.highBitDepth, look.lut.get(), look.amount), developed, options.highBitDepth);
        for (int attempt = 0; attempt < nameRetries; ++attempt) {
            const QString path = availableExportPath(folder, options.nameTemplate, fields, suffix, reserved);
            if (path.isEmpty())
                return {JobState::Failed, JobReason::NoFreeName, {}};
            const ExportResult result = writeExport(rendered, path, false, embedded, options);
            if (result == ExportResult::Written)
                return {JobState::Written, JobReason::None, QFileInfo(path).fileName()};
            if (result == ExportResult::MetadataFailed)
                return {JobState::Failed, JobReason::MetadataFailed, {}};
            if (result == ExportResult::TooLarge)
                return {JobState::Failed, JobReason::TooLarge, {}};
            // Only a file that took the name during the write is worth another name.
            const QFileInfo now(path);
            if (!(now.exists() || now.isSymLink()))
                return {JobState::Failed, JobReason::WriteFailed, {}};
        }
        return {JobState::Failed, JobReason::WriteFailed, {}};
    }));
}

void BatchExport::finish() {
    const bool cancelled = m_cancelling && m_done < m_queue.size();
    for (int i = m_done; i < m_queue.size(); ++i)
        setJob(m_queue[i], JobState::NotStarted);
    m_queue.clear();
    m_active = false;
    m_cancelling = false;
    m_catalog.setBusy(false);
    emit progressChanged();
    emit finished(m_written, m_skipped, m_failed, cancelled);
}

BatchQueueModel::BatchQueueModel(const BatchExport &batch, QObject *parent)
    : QAbstractListModel(parent), m_batch(batch) {
    connect(&batch, &BatchExport::jobsAboutToReset, this, [this] { beginResetModel(); });
    connect(&batch, &BatchExport::jobsReset, this, [this] { endResetModel(); });
    connect(&batch, &BatchExport::jobChanged, this, [this](int row) {
        emit dataChanged(index(row), index(row));
    });
}

int BatchQueueModel::rowCount(const QModelIndex &parent) const {
    return parent.isValid() ? 0 : int(m_batch.jobs().size());
}

QVariant BatchQueueModel::data(const QModelIndex &index, int role) const {
    if (!index.isValid() || index.row() >= m_batch.jobs().size())
        return {};
    const auto &job = m_batch.jobs()[index.row()];
    switch (role) {
    case NameRole: return job.name;
    case StateRole: return int(job.state);
    case ReasonRole: return int(job.reason);
    case OutputRole: return job.output;
    default: return {};
    }
}

QHash<int, QByteArray> BatchQueueModel::roleNames() const {
    // Not "state", which every QML item already has.
    return {{NameRole, "name"}, {StateRole, "jobState"}, {ReasonRole, "reason"}, {OutputRole, "output"}};
}
