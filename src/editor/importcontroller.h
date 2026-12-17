#pragma once

#include "editpresets.h"
#include "importplan.h"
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
    // Copies into destination, an existing writable folder, naming each copy with prefix. With a name
    // template or date folders (issue #240), each copy's path is planned first (planCopyPaths) and
    // written exactly there unless another file takes it meanwhile; prefix applies only without a
    // template. An invalid template is status 44.
    void importCopies(const QList<QUrl> &urls, const QString &destination, const QString &prefix = {},
                      const std::optional<EditPreset> &preset = std::nullopt,
                      const std::optional<MetadataPreset> &metadataPreset = std::nullopt,
                      const QString &nameTemplate = {}, bool dateFolders = false);
    // The paths, relative to destination, that importCopies would give the first limit of urls (all with
    // -1) with nameTemplate, dateFolders, and prefix, from the same plan; empty unless destination is a
    // writable folder and the naming is set and valid. An empty entry has no free name.
    QStringList copyNames(const QList<QUrl> &urls, const QString &destination, const QString &nameTemplate,
                          bool dateFolders, const std::optional<MetadataPreset> &metadataPreset = std::nullopt,
                          int limit = -1, const QString &prefix = {}) const;
    // Imports a watch folder's new files (issue #240): by reference with an empty destination, else as
    // copies named by naming. Quiet when every file is already in the library, and selects the first
    // photo only when none is open. False when it can't start now (busy, or the destination is gone).
    bool importWatched(const QStringList &paths, const QString &destination, const CopyNaming &naming,
                       const std::optional<EditPreset> &preset, const std::optional<MetadataPreset> &metadataPreset);
    // Whether path's suffix is one import and folder scans take: AVIF, a camera RAW, or a Qt image format.
    static bool isImportablePhoto(const QString &path);
    // destination's canonical path when it is an existing writable folder, else empty.
    static QString copyDestination(const QString &destination);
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
    void start(const QList<QUrl> &urls, const QString &destination, const CopyNaming &naming,
               const std::optional<EditPreset> &preset, const std::optional<MetadataPreset> &metadataPreset,
               bool watched);
    // The canonical paths of urls to import, in order, without unavailable files, repeats, and paths
    // already in the library, which are counted when asked.
    QStringList candidates(const QList<QUrl> &urls, int *unavailable, int *known) const;
    // The importPathKey of every cataloged original's path: names a copy never takes.
    QSet<QString> reservedCopyPaths() const;

    PhotoLibrary &m_library;
    CatalogSession &m_catalog;
    FilePicker *m_picker = nullptr;
    std::shared_ptr<std::atomic_bool> m_copyCancellation;
};
