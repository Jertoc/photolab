#pragma once

#include "editpresets.h"
#include "metadatapresets.h"

#include <QImage>
#include <QList>
#include <QObject>
#include <QString>
#include <QUrl>
#include <QVariantList>
#include <atomic>
#include <memory>
#include <optional>

class CatalogSession;
class FilePicker;
class PhotoLibrary;

// Adds photos to the library: by reference, as copies into a destination folder, or from a scanned
// folder. A worker reads each photo, skips byte duplicates of photos already in the library by
// fingerprint, copies when asked, records each new photo's offline preview and fingerprint stamp,
// and reads the XMP sidecar beside it (see SidecarFinder), never writing it. Its results reach the
// main thread in batches, appended to the library as they arrive: the first photo alone, so it can
// be shown at once, then BatchSize photos at a time. Imports, scans
// and the import pickers wait while the catalog session is busy, and an import holds busy until it
// ends.
class ImportController : public QObject {
    Q_OBJECT
public:
    // Photos per batch after the first.
    static constexpr int BatchSize = 16;

    ImportController(PhotoLibrary &library, CatalogSession &catalog);

    // The picker shared with the rest of the editor; the controller answers its folder and
    // destination choices.
    void setPicker(FilePicker *picker);

    bool copyActive() const { return bool(m_copyCancellation); }
    bool copyCancelling() const { return m_copyCancellation && m_copyCancellation->load(); }

    // With a preset (issue #15), each new photo gets its fields as its first edit, one undo step
    // from unedited; photos already in the library and skipped duplicates are untouched. With a
    // metadata preset (issue #235), each new photo's metadata then gets the preset's fields, over any its
    // sidecar gave, and only those; not part of the undo history, like any metadata edit.
    void importPhotos(const QList<QUrl> &urls, const std::optional<EditPreset> &preset = std::nullopt,
                      const std::optional<MetadataPreset> &metadataPreset = std::nullopt);
    // Copies into destination, an existing writable folder, naming each copy with prefix.
    void importCopies(const QList<QUrl> &urls, const QString &destination, const QString &prefix = {},
                      const std::optional<EditPreset> &preset = std::nullopt,
                      const std::optional<MetadataPreset> &metadataPreset = std::nullopt);
    void chooseFolder();
    void scanFolder(const QUrl &url);
    void chooseDestination();
    // Stops a copy import after the file in progress; photos already added stay.
    void cancelCopy();

signals:
    void statusChanged(int status);
    void importDuplicatesSkipped(int count);
    // After importDuplicatesSkipped, only when there is something to note: sidecars that couldn't be
    // read (their photos imported without them), and photos beside two differing sidecars, which
    // used "<basename>.xmp".
    void importSidecarNotes(int unreadable, int differing);
    void importDestinationSelected(const QString &path);
    void importFolderScanned(const QVariantList &files);
    void copyImportChanged();
    void copyImportFinished(int completed, int failed, bool cancelled);
    // The first photo of an import was added at row, with its preview; the owner selects it.
    void firstPhotoReady(int row, const QImage &preview);

private:
    void start(const QList<QUrl> &urls, const QString &destination, const QString &prefix,
               const std::optional<EditPreset> &preset, const std::optional<MetadataPreset> &metadataPreset);

    PhotoLibrary &m_library;
    CatalogSession &m_catalog;
    FilePicker *m_picker = nullptr;
    std::shared_ptr<std::atomic_bool> m_copyCancellation;
};
