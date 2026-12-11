#pragma once

#include "catalog.h"
#include "exportfile.h"
#include "imaging/adjustments.h"

#include <QFutureWatcher>
#include <QList>
#include <QObject>
#include <QSet>
#include <QSize>
#include <QString>
#include <optional>

class CatalogSession;
class PhotoLibrary;

// Exports several photos into one folder (issue #10, slice 4). What each photo exports, its edits and
// metadata, is taken when the export starts; the photos are then written one at a time off the UI
// thread, in order, while the catalog stays busy. Each is named by the options' template in the
// folder, never replacing a file or taking a cataloged original's path, missing ones included. A photo
// whose original is offline, changed, or unreadable is skipped; one that can't be written fails; the
// rest continue. Cancelling stops after the photo being written.
class BatchExport : public QObject {
    Q_OBJECT

public:
    BatchExport(PhotoLibrary &library, CatalogSession &catalog, QObject *parent = nullptr);

    bool active() const { return m_active; }
    bool cancelling() const { return m_cancelling; }
    // Photos handled so far (exported, skipped, or failed) and in all.
    int done() const { return m_done; }
    int total() const { return m_total; }

    // Exports the library photos at rows, in that order, into folder as JPEG. Returns false, starting
    // nothing, while the catalog is busy, without rows, with invalid options, or when folder isn't an
    // existing writable folder.
    bool start(const QList<int> &rows, const QString &folder, const ExportOptions &options);
    void cancel();

    enum class Outcome { Written, Skipped, Failed };

signals:
    // active, cancelling, or done changed.
    void progressChanged();
    // A photo was written; the library already records the edits it exported.
    void photoExported();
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
    };
    void next();
    void finish();

    PhotoLibrary &m_library;
    CatalogSession &m_catalog;
    QList<Item> m_items;
    QString m_folder;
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
