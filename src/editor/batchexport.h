#pragma once

#include "catalog.h"
#include "exportfile.h"
#include "imaging/adjustments.h"

#include <QAbstractListModel>
#include <QFutureWatcher>
#include <QList>
#include <QObject>
#include <QSet>
#include <QSize>
#include <QString>
#include <optional>

class CatalogSession;
class PhotoLibrary;

// Whether suffix is a format a batch export writes: jpg, png, tif, avif, or jxl.
bool isBatchExportFormat(const QString &suffix);

// Exports several photos into one folder as a queue (issue #10, slice 4; issue #11). What each photo
// exports, its edits and metadata, is fixed as a job when the export starts; the jobs are then written
// one at a time off the UI thread, in order, while the catalog stays busy. Each is named by the
// options' template in the folder, never replacing a file or taking a cataloged original's path,
// missing ones included. A photo whose original is offline, changed, or unreadable is skipped; one
// that can't be written, or whose camera profile is missing, fails, with its reason; the rest continue. Cancelling stops after the photo
// being written and leaves the rest not started. The jobs stay, for the session, until the next
// export or clear(); retryUnfinished() runs again every job that wasn't written.
class BatchExport : public QObject {
    Q_OBJECT

public:
    enum class JobState { Waiting, Exporting, Written, Skipped, Failed, NotStarted };
    enum class JobReason {
        None,
        Offline,         // The original is missing.
        Changed,         // The original isn't the cataloged file or changed while being read.
        Unreadable,      // The original couldn't be decoded.
        NoFreeName,      // The name template found no free name.
        WriteFailed,     // The folder couldn't be written.
        MetadataFailed,  // The metadata couldn't be added.
        TooLarge,        // Larger than the format holds (AVIF).
        ProfileMissing,  // The camera profile the RAW develops through isn't in the store (issue #144).
        ProfileFailed,   // The RAW couldn't be developed through its camera profile.
        LookMissing,     // The photo's look isn't in the store (issue #144, slice 4).
        MasksUnknown,    // The photo has masks from a newer Photo Lab, which can't be applied (issue #22).
        RetouchUnknown,  // The photo has heal or clone spots from a newer Photo Lab (issue #24), likewise.
    };
    struct Job {
        QString name;    // The original's file name
        JobState state = JobState::Waiting;
        JobReason reason = JobReason::None;
        QString output;  // The written file's name
    };

    BatchExport(PhotoLibrary &library, CatalogSession &catalog, QObject *parent = nullptr);

    bool active() const { return m_active; }
    bool cancelling() const { return m_cancelling; }
    // Jobs handled in this run (written, skipped, or failed) and in all of it.
    int done() const { return m_done; }
    int total() const { return m_total; }
    const QList<Job> &jobs() const { return m_jobs; }
    // Whether retryUnfinished() has something to run: idle, in the library the jobs were made in,
    // with a job that wasn't written.
    bool canRetry() const;

    // Exports the library photos at rows, in that order, into folder in the format of suffix (jpg,
    // png, tif, avif, or jxl), replacing the jobs of the last export. Returns false, starting
    // nothing, while the catalog is busy or an export runs, without rows, with invalid options or
    // suffix, or when folder isn't an existing writable folder.
    bool start(const QList<int> &rows, const QString &folder, const ExportOptions &options,
               const QString &suffix = QStringLiteral("jpg"));
    enum class RetryResult { Started, NothingToRetry, Busy, LibraryReplaced, FolderUnavailable };
    // Runs every job that wasn't written again, with the choices it was made with, into the same
    // folder under free names; its original is checked again.
    RetryResult retryUnfinished();
    void cancel();
    // Forgets the jobs of an export that has finished.
    void clear();

signals:
    // active, cancelling, or done changed.
    void progressChanged();
    // A photo was written; the library already records the edits it exported.
    void photoExported();
    // The job at index changed state.
    void jobChanged(int index);
    // The list of jobs is about to be replaced or cleared, and was.
    void jobsAboutToReset();
    void jobsReset();
    // A run ended: its counts, and whether it was cancelled with jobs not started.
    void finished(int written, int skipped, int failed, bool cancelled);

private:
    struct Item {
        int row = -1;
        // Empty without a catalog.
        QString id;
        QString path;
        QSize size;
        bool pngExifOrientation = false;
        Adjustments edits;
        // Set when the export embeds metadata.
        std::optional<PhotoMetadata> metadata;
        std::optional<SourceMetadataRecord> source;
        QString captureOverride;
        QString title;
        // The synonyms of the catalog's keywords, by keywordKey of the path, when it embeds metadata.
        QHash<QString, QStringList> synonyms = {};
    };
    struct Result {
        JobState state = JobState::Failed;
        JobReason reason = JobReason::None;
        QString output;
    };
    bool reserveOriginals();
    void run(const QList<int> &indexes);
    void next();
    void finish();
    void setJob(int index, JobState state, JobReason reason = JobReason::None, const QString &output = {});

    PhotoLibrary &m_library;
    CatalogSession &m_catalog;
    QList<Item> m_items;
    QList<Job> m_jobs;
    // The indexes of m_items this run exports, in order.
    QList<int> m_queue;
    QString m_folder;
    QString m_suffix;
    ExportOptions m_options;
    QSet<QString> m_reserved;
    int m_generation = 0;
    int m_done = 0;
    int m_total = 0;
    int m_written = 0;
    int m_skipped = 0;
    int m_failed = 0;
    bool m_active = false;
    bool m_cancelling = false;
};

// The jobs of a BatchExport for QML: name, jobState (JobState), reason (JobReason), and output.
class BatchQueueModel : public QAbstractListModel {
    Q_OBJECT

public:
    enum Role { NameRole = Qt::UserRole + 1, StateRole, ReasonRole, OutputRole };
    explicit BatchQueueModel(const BatchExport &batch, QObject *parent = nullptr);
    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

private:
    const BatchExport &m_batch;
};
