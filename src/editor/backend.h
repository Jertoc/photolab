#pragma once

#include "automasks.h"
#include "batchexport.h"
#include "cameraprofiles.h"
#include "looks.h"
#include "imaging/lensprofile.h"
#include "catalog.h"
#include "catalogsession.h"
#include "collections.h"
#include "editpresets.h"
#include "metadatapresets.h"
#include "editsession.h"
#include "sideview.h"
#include "exportpresets.h"
#include "importcontroller.h"
#include "metadatacontroller.h"
#include "offlineoriginals.h"
#include "photofiles.h"
#include "photolibrary.h"
#include "thumbnailcache.h"
#include "watchfolders.h"

#include <QAbstractItemModel>
#include <QObject>
#include <QImage>
#include <QUrl>
#include <QVariantList>

class FilePicker;
class Backend : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList albums READ albums NOTIFY albumsChanged)
    // Each preset as {name, includeMetadata, includeLocation, quality, longEdge, nameTemplate, sharpening,
    // watermark: {text, position, size, opacity}, colorProfile}, read from the per-user
    // file (see exportpresets.h) on first use and again by reloadExportPresets.
    Q_PROPERTY(QVariantList exportPresets READ exportPresets NOTIFY exportPresetsChanged)
    // False when the presets file exists but can't be read; saving and deleting then refuse.
    Q_PROPERTY(bool exportPresetsReadable READ exportPresetsReadable NOTIFY exportPresetsChanged)
    // Edit presets (issue #15), as {name, groups}, from the per-user file (see editpresets.h), read on
    // first use and again by reloadEditPresets.
    Q_PROPERTY(QVariantList editPresets READ editPresets NOTIFY editPresetsChanged)
    Q_PROPERTY(bool editPresetsReadable READ editPresetsReadable NOTIFY editPresetsChanged)
    // Metadata presets (issue #235), as {name, fields} with fields a map of the field keys each sets to
    // its value, from the per-user file (see metadatapresets.h), read on first use and again by
    // reloadMetadataPresets.
    Q_PROPERTY(QVariantList metadataPresets READ metadataPresets NOTIFY metadataPresetsChanged)
    Q_PROPERTY(bool metadataPresetsReadable READ metadataPresetsReadable NOTIFY metadataPresetsChanged)
    Q_PROPERTY(QVariantList watchFolders READ watchFolders NOTIFY watchFoldersChanged)
    Q_PROPERTY(QString defaultExportNameTemplate READ defaultExportNameTemplate CONSTANT)
    Q_PROPERTY(QString activeAlbum READ activeAlbum NOTIFY albumsChanged)
    Q_PROPERTY(bool compareLoading READ compareLoading NOTIFY compareChanged)
    Q_PROPERTY(QAbstractItemModel *photoModel READ photoModel CONSTANT)
    Q_PROPERTY(LibraryPhotoModel *libraryModel READ libraryModel CONSTANT)
    Q_PROPERTY(MarkedPhotoModel *markedModel READ markedModel CONSTANT)
    Q_PROPERTY(int selected READ selected NOTIFY changed)
    // The preview renders off the GUI thread (issue #244): revision, histogram, and scopes change with
    // each render shown, and QML reads what was last rendered, never waiting for one under way.
    Q_PROPERTY(int revision READ shownRevision NOTIFY previewChanged)
    // Changes with the edits at once (see EditSession::editRevision), for handles drawn from them.
    Q_PROPERTY(int editRevision READ editRevision NOTIFY changed)
    Q_PROPERTY(QVariantList values READ values NOTIFY changed)
    Q_PROPERTY(QVariantList curves READ curves NOTIFY changed)
    Q_PROPERTY(QVariantList sampledColors READ sampledColors NOTIFY changed)
    // Masks (issue #22): see EditSession::masks.
    Q_PROPERTY(QVariantList masks READ masks NOTIFY changed)
    Q_PROPERTY(bool masksUnknown READ masksUnknown NOTIFY changed)
    Q_PROPERTY(int maxMasks READ maxMasks CONSTANT)
    Q_PROPERTY(int maxMaskParts READ maxMaskParts CONSTANT)
    // Automatic selections (issue #23): see AutoMasks.
    Q_PROPERTY(bool subjectModelReady READ subjectModelReady NOTIFY autoMasksChanged)
    Q_PROPERTY(QString subjectModelName READ subjectModelName CONSTANT)
    Q_PROPERTY(QString subjectModelLicense READ subjectModelLicense CONSTANT)
    Q_PROPERTY(bool skyModelReady READ skyModelReady NOTIFY autoMasksChanged)
    Q_PROPERTY(QString skyModelName READ skyModelName CONSTANT)
    Q_PROPERTY(QString skyModelLicense READ skyModelLicense CONSTANT)
    Q_PROPERTY(bool peopleModelReady READ peopleModelReady NOTIFY autoMasksChanged)
    Q_PROPERTY(QString peopleModelName READ peopleModelName CONSTANT)
    Q_PROPERTY(QString peopleModelLicense READ peopleModelLicense CONSTANT)
    // Select object (issue #23 slice 4): MobileSAM's two files, each chosen with the same button.
    Q_PROPERTY(bool objectModelReady READ objectModelReady NOTIFY autoMasksChanged)
    Q_PROPERTY(bool objectEncoderReady READ objectEncoderReady NOTIFY autoMasksChanged)
    Q_PROPERTY(bool objectDecoderReady READ objectDecoderReady NOTIFY autoMasksChanged)
    Q_PROPERTY(QString objectModelLicense READ objectModelLicense CONSTANT)
    Q_PROPERTY(QString objectEncoderName READ objectEncoderName CONSTANT)
    Q_PROPERTY(QString objectDecoderName READ objectDecoderName CONSTANT)
    Q_PROPERTY(bool autoModelChecking READ autoModelChecking NOTIFY autoMasksChanged)
    Q_PROPERTY(bool autoMaskRunning READ autoMaskRunning NOTIFY autoMasksChanged)
    Q_PROPERTY(QString autoMaskMessage READ autoMaskMessage NOTIFY autoMasksChanged)
    // Lens blur (issue #25): its settings, its depth model, and making the depth map.
    Q_PROPERTY(QVariantMap lensBlur READ lensBlur NOTIFY changed)
    Q_PROPERTY(bool depthModelReady READ depthModelReady NOTIFY autoMasksChanged)
    Q_PROPERTY(QString depthModelName READ depthModelName CONSTANT)
    Q_PROPERTY(QString depthModelLicense READ depthModelLicense CONSTANT)
    Q_PROPERTY(bool depthRunning READ depthRunning NOTIFY autoMasksChanged)
    Q_PROPERTY(QString depthMessage READ depthMessage NOTIFY autoMasksChanged)
    Q_PROPERTY(int maxAutoMasks READ maxAutoMasks CONSTANT)
    // Heal, clone, red eye, and pet eye spots (issue #24).
    Q_PROPERTY(QVariantList spots READ spots NOTIFY changed)
    Q_PROPERTY(bool retouchUnknown READ retouchUnknown NOTIFY changed)
    Q_PROPERTY(int maxSpots READ maxSpots CONSTANT)
    Q_PROPERTY(double minSpotSize READ minSpotSize CONSTANT)
    Q_PROPERTY(double maxSpotSize READ maxSpotSize CONSTANT)
    // Copy and paste settings (issue #15).
    Q_PROPERTY(bool hasCopiedSettings READ hasCopiedSettings NOTIFY changed)
    Q_PROPERTY(int pastedCount READ pastedCount NOTIFY changed)
    Q_PROPERTY(QVariantList pasteGroups READ pasteGroups CONSTANT)
    Q_PROPERTY(int firstColorControl READ firstColorControl CONSTANT)
    Q_PROPERTY(int mixerRanges READ mixerRanges CONSTANT)
    Q_PROPERTY(int monochromeControl READ monochromeControl CONSTANT)
    Q_PROPERTY(int sharpenRadiusControl READ sharpenRadiusControl CONSTANT)
    Q_PROPERTY(int glowStyleControl READ glowStyleControl CONSTANT)
    Q_PROPERTY(QVariantList effectPanelControls READ effectPanelControls CONSTANT)
    Q_PROPERTY(int firstGradingControl READ firstGradingControl CONSTANT)
    Q_PROPERTY(int maxSampledColors READ maxSampledColors CONSTANT)
    Q_PROPERTY(int firstEffectControl READ firstEffectControl CONSTANT)
    Q_PROPERTY(int firstDetailControl READ firstDetailControl CONSTANT)
    Q_PROPERTY(int firstLensControl READ firstLensControl CONSTANT)
    Q_PROPERTY(int firstCalibrationControl READ firstCalibrationControl CONSTANT)
    Q_PROPERTY(QStringList controlLabels READ controlLabels CONSTANT)
    Q_PROPERTY(QVariantList histogram READ shownHistogram NOTIFY previewChanged)
    // Whether the preview shown is a render of the open photo's current decoded preview (see
    // EditSession::previewReady); it changes with a render (and revision) or a new photo, source, or frame.
    Q_PROPERTY(bool previewReady READ previewReady NOTIFY previewChanged)
    // The scopes (issue #20): see scopes().
    Q_PROPERTY(QVariantMap scopes READ shownScopes NOTIFY previewChanged)
    Q_PROPERTY(QString name READ name NOTIFY changed)
    Q_PROPERTY(QRectF cropRect READ cropRect NOTIFY changed)
    Q_PROPERTY(QSize uncroppedSize READ uncroppedSize NOTIFY changed)
    Q_PROPERTY(QSize cropAspect READ cropAspect NOTIFY changed)
    // Straighten (tenths of a degree), flips, and perspective stored for the open photo (issue #17).
    Q_PROPERTY(int straighten READ straighten NOTIFY changed)
    Q_PROPERTY(bool flipHorizontal READ flipHorizontal NOTIFY changed)
    Q_PROPERTY(bool flipVertical READ flipVertical NOTIFY changed)
    Q_PROPERTY(int perspectiveVertical READ perspectiveVertical NOTIFY changed)
    Q_PROPERTY(int perspectiveHorizontal READ perspectiveHorizontal NOTIFY changed)
    // Bumps when the crop tool's preview changes with the geometry being tried.
    Q_PROPERTY(int cropRevision READ cropRevision NOTIFY cropPreviewChanged)
    Q_PROPERTY(QSize dimensions READ dimensions NOTIFY changed)
    Q_PROPERTY(bool canUndo READ canUndo NOTIFY changed)
    // The open photo's history (issue #16): for each step, oldest first, {groups: the labels of the
    // editfields groups it changed}; and the current step.
    Q_PROPERTY(QVariantList historySteps READ historySteps NOTIFY changed)
    Q_PROPERTY(int historyStep READ historyStep NOTIFY changed)
    // The open photo's named snapshots, in order: {name, createdAt (ISO 8601 UTC)}.
    Q_PROPERTY(QVariantList snapshots READ snapshots NOTIFY changed)
    // The open photo as a version (issue #16): whether it's a virtual copy, its version name, and the
    // name of the original it shares a file with; and whether versions can be made or removed now.
    Q_PROPERTY(bool isVirtualCopy READ isVirtualCopy NOTIFY changed)
    Q_PROPERTY(QString versionName READ versionName NOTIFY changed)
    Q_PROPERTY(QString photoKey READ photoKey NOTIFY changed)
    // The open photo's other versions (issue #16): {key, name}, name empty for the original.
    Q_PROPERTY(QVariantList versions READ versions NOTIFY changed)
    // The pane beside the edited photo (issue #16): sideView is 0 (none), 1 (before/after), or 2
    // (reference); sideShown whether it has something to show (not the open photo as its own
    // reference); its image is image://photos/side/<sideRevision>, null until rendered.
    Q_PROPERTY(int sideView READ sideView NOTIFY sideChanged)
    Q_PROPERTY(bool sideShown READ sideShown NOTIFY sideChanged)
    Q_PROPERTY(bool sideLoading READ sideLoading NOTIFY sideChanged)
    Q_PROPERTY(bool sideReady READ sideReady NOTIFY sideChanged)
    Q_PROPERTY(int sideRevision READ sideRevision NOTIFY sideChanged)
    Q_PROPERTY(QString sideLabel READ sideLabel NOTIFY sideChanged)
    Q_PROPERTY(QString referenceKey READ referenceKey NOTIFY sideChanged)
    // canEditVersions notifies only with changed: a binding reads busy, catalogTransfer,
    // batchExportActive, copyImportActive, and sidecarWriting first, whose own signals cover those.
    // writable() changes only while busy is set (open, restore, backup), so busyChanged covers it.
    Q_PROPERTY(bool canEditVersions READ canEditVersions NOTIFY changed)
    // The last remove or move to the trash that can be undone (issue #232): {kind: "remove", "delete",
    // or "", count}.
    Q_PROPERTY(QVariantMap fileUndo READ fileUndo NOTIFY fileUndoChanged)
    Q_PROPERTY(bool canRedo READ canRedo NOTIFY changed)
    Q_PROPERTY(bool dirty READ dirty NOTIFY changed)
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    Q_PROPERTY(bool copyImportActive READ copyImportActive NOTIFY copyImportChanged)
    Q_PROPERTY(bool copyImportCancelling READ copyImportCancelling NOTIFY copyImportChanged)
    Q_PROPERTY(bool sourceReady READ sourceReady NOTIFY changed)
    Q_PROPERTY(bool sourceMissing READ sourceMissing NOTIFY changed)
    Q_PROPERTY(bool sourceChanged READ sourceChanged NOTIFY changed)
    Q_PROPERTY(bool offlinePreviewReady READ offlinePreviewReady NOTIFY changed)
    // The selected RAW's camera profile is missing from the store, or it couldn't be developed through
    // it, and the profile's name, from its recipe (issue #144).
    Q_PROPERTY(bool cameraProfileMissing READ cameraProfileMissing NOTIFY changed)
    Q_PROPERTY(bool cameraProfileFailed READ cameraProfileFailed NOTIFY changed)
    Q_PROPERTY(QString cameraProfileName READ cameraProfileName NOTIFY changed)
    // The open photo takes a camera profile (a ready camera RAW), the id of the one it develops
    // through ("" for the built-in color), and the camera it was taken with.
    Q_PROPERTY(bool cameraProfileAvailable READ cameraProfileAvailable NOTIFY changed)
    Q_PROPERTY(QString cameraProfileId READ cameraProfileId NOTIFY changed)
    Q_PROPERTY(QString photoCamera READ photoCamera NOTIFY changed)
    // The store's profiles, by name: {id, name, kind ("dcp" or "icc"), camera (a DCP's)}.
    Q_PROPERTY(QVariantList cameraProfiles READ cameraProfiles NOTIFY cameraProfilesChanged)
    Q_PROPERTY(bool addingCameraProfile READ addingCameraProfile NOTIFY cameraProfilesChanged)
    // The selected photo's look (issue #144, slice 4): its store id (empty for none), name, amount,
    // and whether the store lacks it, so it develops without it and can't be exported.
    Q_PROPERTY(bool lookAvailable READ lookAvailable NOTIFY changed)
    Q_PROPERTY(QString lookId READ lookId NOTIFY changed)
    Q_PROPERTY(QString lookName READ lookName NOTIFY changed)
    Q_PROPERTY(int lookAmount READ lookAmount NOTIFY changed)
    Q_PROPERTY(bool lookMissing READ lookMissing NOTIFY changed)
    // The selected photo's lens profile (issue #18, slice 3), for the Lens section: state is "none"
    // (no profile for its lens, no lens recorded, or no database), "match" (one can be applied),
    // "noFocal" (one matches, but the photo doesn't record its focal length), "unusable" (one
    // matches, but the photo's numbers are out of range), "nothing" (one matches but corrects
    // nothing at the photo's setting), "applied" (rendered from its stored numbers, with a note when
    // the database no longer lists it), or "inert" (applied, but correcting nothing, so the photo
    // renders without it); name is the profile's; exact whether the match was exact;
    // text is the status line. Empty without a photo, or before its lens has been read. It depends on
    // the source metadata too, so QML reads sourceMetadata with it.
    Q_PROPERTY(QVariantMap lensProfile READ lensProfile NOTIFY changed)
    // The looks in the store, by name: {id, name, size}.
    Q_PROPERTY(QVariantList looks READ looks NOTIFY looksChanged)
    Q_PROPERTY(bool addingLook READ addingLook NOTIFY looksChanged)
    Q_PROPERTY(bool catalogEnabled READ catalogEnabled NOTIFY catalogChanged)
    Q_PROPERTY(bool catalogSaving READ catalogSaving NOTIFY catalogChanged)
    Q_PROPERTY(QString catalogLoadError READ catalogLoadError NOTIFY catalogChanged)
    Q_PROPERTY(QString catalogSaveError READ catalogSaveError NOTIFY catalogChanged)
    Q_PROPERTY(bool canBackupCatalog READ canBackupCatalog NOTIFY catalogAvailabilityChanged)
    Q_PROPERTY(bool canRestoreCatalog READ canRestoreCatalog NOTIFY catalogAvailabilityChanged)
    Q_PROPERTY(bool catalogTransfer READ catalogTransfer NOTIFY catalogChanged)
    Q_PROPERTY(QString catalogTransferError READ catalogTransferError NOTIFY catalogChanged)
    Q_PROPERTY(QString catalogRecoveryPath READ catalogRecoveryPath NOTIFY catalogChanged)
    // Multiple catalogs (issue #243): the open catalog's file; the catalogs opened recently, newest
    // first, as {path, name, current, missing}; whether another catalog may be opened now; and a note
    // about which catalog opened, such as why the last one couldn't be reopened.
    Q_PROPERTY(QString catalogPath READ catalogPath NOTIFY catalogChanged)
    Q_PROPERTY(QVariantList recentCatalogs READ recentCatalogs NOTIFY catalogSettingsChanged)
    Q_PROPERTY(bool canSwitchCatalog READ canSwitchCatalog NOTIFY catalogAvailabilityChanged)
    Q_PROPERTY(QString catalogNotice READ catalogNotice NOTIFY catalogChanged)
    // Scheduled catalog backups (issue #243): {interval ("off", "exit", "daily", or "weekly"), folder,
    // keep (0 keeps every backup), lastBackup (when the open catalog last had one, ISO 8601 UTC, or ""),
    // readable (false when the settings file exists but can't be read, so nothing is saved)}.
    Q_PROPERTY(QVariantMap backupSchedule READ backupSchedule NOTIFY catalogSettingsChanged)
    Q_PROPERTY(bool detailReady READ detailReady NOTIFY detailChanged)
    Q_PROPERTY(int detailRevision READ detailRevision NOTIFY detailChanged)
    Q_PROPERTY(bool detailDeveloping READ detailDeveloping NOTIFY detailChanged)
    Q_PROPERTY(bool detailFailed READ detailFailed NOTIFY detailChanged)
    // Counts the overlays made on a worker (the 1:1 spot view, a range mask's overlay; issue #273):
    // their image sources follow it, so they ask again for one that wasn't ready.
    Q_PROPERTY(int overlayRevision READ overlayRevision NOTIFY overlayChanged)
    // The selected photo's metadata. metadataChanged reports a change in place (an edit, or a lazily
    // read source); selecting a photo, loading a catalog, or accepting a changed original emits
    // changed instead, so QML reads these in bindings that also depend on selected.
    Q_PROPERTY(QVariantMap metadata READ metadata NOTIFY metadataChanged)
    // Without coordinates: hasLocation only. sourceLocation() gives them when the user asks.
    Q_PROPERTY(QVariantMap sourceMetadata READ sourceMetadata NOTIFY metadataChanged)
    // The selected photo's keywords, read like metadata.
    Q_PROPERTY(QStringList keywords READ keywords NOTIFY metadataChanged)
    // Whether a sidecar write is running; Write, Overwrite, and Load wait for it.
    Q_PROPERTY(bool sidecarWriting READ sidecarWriting NOTIFY sidecarWritingChanged)
    // An export of the shown photos into a folder: running, cancelling, and photos handled of all.
    Q_PROPERTY(bool batchExportActive READ batchExportActive NOTIFY batchExportChanged)
    Q_PROPERTY(bool batchExportCancelling READ batchExportCancelling NOTIFY batchExportChanged)
    Q_PROPERTY(int batchExportDone READ batchExportDone NOTIFY batchExportChanged)
    Q_PROPERTY(int batchExportTotal READ batchExportTotal NOTIFY batchExportChanged)
    // The jobs of the last batch export, for the queue (issue #11); and whether any can be retried.
    Q_PROPERTY(QAbstractItemModel *batchQueue READ batchQueue CONSTANT)
    Q_PROPERTY(bool batchExportCanRetry READ batchExportCanRetry NOTIFY batchExportChanged)
    Q_PROPERTY(int batchQueueCount READ batchQueueCount NOTIFY batchExportChanged)
public:
    explicit Backend(QObject *parent = nullptr, qsizetype thumbnailCacheKiB = 64 * 1024);
    PhotoListModel *photoModel() const { return m_library.model(); }
    LibraryPhotoModel *libraryModel() { return &m_library.libraryModel(); }
    MarkedPhotoModel *markedModel() { return &m_library.markedModel(); }
    QVariantList photos() const;
    QVariantList values() const { return m_edit.values(); }
    QVariantList curves() const { return m_edit.curves(); }
    QVariantList sampledColors() const { return m_edit.sampledColors(); }
    QVariantList masks() const { return m_edit.masks(); }
    bool masksUnknown() const { return m_edit.masksUnknown(); }
    int maxMasks() const { return Adjustments::MaxMasks; }
    QVariantList spots() const { return m_edit.spots(); }
    bool retouchUnknown() const { return m_edit.retouchUnknown(); }
    int maxSpots() const { return Adjustments::MaxSpots; }
    double minSpotSize() const { return Adjustments::Spot::MinSize; }
    double maxSpotSize() const { return Adjustments::Spot::MaxSize; }
    int maxMaskParts() const { return Adjustments::Mask::MaxParts; }
    // The mask's overlay for the photo provider.
    QImage maskOverlay(int index) const { return m_edit.maskOverlay(index); }
    QImage depthView() const { return m_edit.depthView(); }
    Q_INVOKABLE void releaseDepthView() { m_edit.releaseDepthView(); }
    bool depthViewHeld() const { return m_edit.depthViewHeld(); }
    bool hasCopiedSettings() const { return m_edit.hasCopiedSettings(); }
    int pastedCount() const { return m_edit.pastedCount(); }
    // The groups of fields a paste chooses between, as {key, label} with English labels.
    static QVariantList pasteGroups();
    int firstColorControl() const { return ::firstColorControl(); }
    int mixerRanges() const { return Adjustments::MixerRanges; }
    int monochromeControl() const { return Adjustments::Monochrome; }
    int sharpenRadiusControl() const { return Adjustments::SharpenRadius; }
    // Glow's style (issue #21), a menu among the Effects sliders, before its spread and warmth.
    int glowStyleControl() const { return Adjustments::GlowStyle; }
    // The Effects tab's controls in the panel's order, each refinement under its control (issue #21).
    QVariantList effectPanelControls() const {
        QVariantList controls;
        for (const auto control : effectPanelOrder)
            controls << int(control);
        return controls;
    }
    // Color grading (issue #14): three per zone (hue, saturation, luminance), then Blending, Balance.
    int firstGradingControl() const { return Adjustments::ShadowHue; }
    int maxSampledColors() const { return Adjustments::MaxSampledColors; }
    int firstEffectControl() const { return ::firstEffectControl(); }
    int firstDetailControl() const { return ::firstDetailControl(); }
    int firstLensControl() const { return ::firstLensControl(); }
    int firstCalibrationControl() const { return ::firstCalibrationControl(); }
    // English source text, one per control in enum order; QML translates it.
    QStringList controlLabels() const { return EditSession::controlLabels(); }
    QVariantList histogram() const { return m_edit.histogram(); }
    QVariantList shownHistogram() const {
        const EditSession::NoWait shown(m_edit);
        return m_edit.histogram();
    }
    // The edited preview's scopes: "red", "green", and "blue" histograms (64 bins each, scaled together
    // to their highest), "vectorscope" (65 by 65 cells, row by row, scaled to its highest), and the
    // fractions of pixels with a clipped highlight or shadow, "highlights" and "shadows".
    QVariantMap scopes() const;
    QVariantMap shownScopes() const {
        const EditSession::NoWait shown(m_edit);
        return scopes();
    }
    // The preview's clipped pixels as a transparent overlay, for the photo provider.
    QImage clippingImage() const { return m_edit.clippingImage(); }
    QString name() const;
    QSize dimensions() const { return m_edit.dimensions(); }
    QRectF cropRect() const { return m_edit.cropRect(); }
    QSize uncroppedSize() const { return m_edit.uncroppedSize(); }
    QSize cropAspect() const { return m_edit.cropAspect(); }
    int straighten() const { return m_edit.straighten(); }
    bool flipHorizontal() const { return m_edit.flipHorizontal(); }
    bool flipVertical() const { return m_edit.flipVertical(); }
    int perspectiveVertical() const { return m_edit.perspectiveVertical(); }
    int perspectiveHorizontal() const { return m_edit.perspectiveHorizontal(); }
    int cropRevision() const { return m_edit.cropRevision(); }
    int selected() const { return m_library.selected(); }
    // The C++ accessors of the preview's render wait for one under way (see EditSession::preview).
    int revision() const { return m_edit.revision(); }
    int shownRevision() const {
        const EditSession::NoWait shown(m_edit);
        return m_edit.revision();
    }
    // While the result lives, the render accessors return what was last rendered without waiting:
    // the photo provider reads through it, as QML asks for images only after previewChanged.
    EditSession::NoWait shownRendersOnly() const { return EditSession::NoWait(m_edit); }
    // Whether a preview render is under way or waiting.
    bool previewRendering() const { return m_edit.rendering(); }
    bool previewReady() const { return m_edit.previewReady(); }
    int editRevision() const { return m_edit.editRevision(); }
    bool busy() const { return m_catalog.busy(); }
    bool copyImportActive() const { return m_import.copyActive(); }
    bool copyImportCancelling() const { return m_import.copyCancelling(); }
    bool sourceReady() const { return m_originals.sourceReady(); }
    bool sourceMissing() const { return m_originals.sourceMissing(); }
    // The saved path holds a readable photo of the same size whose bytes no longer match the fingerprint.
    bool sourceChanged() const { return m_originals.sourceChanged(); }
    bool offlinePreviewReady() const { return m_originals.offlinePreviewReady(); }
    bool cameraProfileMissing() const { return m_originals.cameraProfileMissing(); }
    bool cameraProfileAvailable() const;
    QString cameraProfileId() const {
        return m_library.selected() < 0 ? QString() : m_library.selectedPhoto().edits().cameraProfile.id;
    }
    QString photoCamera() const;
    QVariantList cameraProfiles() const;
    bool addingCameraProfile() const { return m_cameraProfiles.adding(); }
    bool lookAvailable() const { return sourceReady() && !m_catalog.transfer(); }
    QString lookId() const { return m_library.selected() < 0 ? QString() : m_library.selectedPhoto().edits().look.id; }
    QString lookName() const { return m_library.selected() < 0 ? QString() : m_library.selectedPhoto().edits().look.name; }
    int lookAmount() const {
        return m_library.selected() < 0 || m_library.selectedPhoto().edits().look.isEmpty()
                   ? 100
                   : m_library.selectedPhoto().edits().look.amount;
    }
    bool lookMissing() const;
    QVariantList looks() const;
    QVariantMap lensProfile() const;
    bool addingLook() const { return m_looks.adding(); }
    bool cameraProfileFailed() const { return m_originals.cameraProfileFailed(); }
    QString cameraProfileName() const {
        return m_library.selected() < 0 ? QString() : m_library.selectedPhoto().edits().cameraProfile.name;
    }
    bool catalogEnabled() const { return m_catalog.enabled(); }
    bool catalogSaving() const { return m_catalog.saving(); }
    QString catalogLoadError() const { return m_catalog.loadError(); }
    QString catalogSaveError() const { return m_catalog.saveError(); }
    bool canBackupCatalog() const { return m_catalog.canBackup(); }
    bool canRestoreCatalog() const { return m_catalog.canRestore(); }
    bool catalogTransfer() const { return m_catalog.transfer(); }
    QString catalogTransferError() const { return m_catalog.transferError(); }
    QString catalogRecoveryPath() const { return m_catalog.recoveryPath(); }
    void openCatalog(const QString &path, const QList<QUrl> &initialPhotos = {});
    // Opens the catalog that was open last, from the per-user catalog settings (issue #243), else
    // defaultPath. When the last one is missing or can't be opened (another Photo Lab holds it, or it
    // can't be read), opens defaultPath instead and says why in catalogNotice. Every catalog opened
    // from here on is remembered as the current one.
    void openStartupCatalog(const QString &defaultPath, const QList<QUrl> &initialPhotos = {});
    QString catalogPath() const { return m_catalog.path(); }
    QVariantList recentCatalogs() const;
    bool canSwitchCatalog() const;
    QString catalogNotice() const { return m_catalog.notice(); }
    QVariantMap backupSchedule() const;
    // Asks the picker for a new catalog file, or an existing one to open.
    Q_INVOKABLE void chooseNewCatalog();
    Q_INVOKABLE void chooseCatalogToOpen();
    // Opens the catalog file at url in place of the open one, or creates a new one there (see
    // CatalogSession::switchTo). False when it can't start now, or url isn't a .sqlite3 or .sqlite file
    // (then catalogTransferError says so), or is the open catalog.
    Q_INVOKABLE bool openCatalogFile(const QUrl &url);
    Q_INVOKABLE bool createCatalogFile(const QUrl &url);
    // As openCatalogFile, for a recent catalog's path.
    Q_INVOKABLE bool openCatalogPath(const QString &path) { return openCatalogFile(QUrl::fromLocalFile(path)); }
    Q_INVOKABLE void chooseBackupFolder();
    // Saves the backup schedule: interval as backupSchedule names it, folder an absolute folder (needed
    // unless the interval is "off"), keep 0 to keep every backup. Returns "saved", "invalid",
    // "unreadable" (the settings file exists but can't be read, so it is left alone), or "failed".
    Q_INVOKABLE QString setBackupSchedule(const QString &interval, const QString &folder, int keep);
    // Starts a scheduled backup of the open catalog when one is due (as on quitting); false otherwise.
    // scheduledBackupFinished reports the result.
    Q_INVOKABLE bool backUpCatalogIfDue();
    // Whether the open catalog's schedule makes a backup due now, whether or not one can start yet.
    Q_INVOKABLE bool catalogBackupDue() const { return dueBackup().has_value(); }
    Q_INVOKABLE void dismissCatalogNotice() { m_catalog.setNotice({}); }
    Q_INVOKABLE void retryCatalogSave();
    Q_INVOKABLE void retrySource();
    // Accepts the changed file at the saved path as this photo's original, after the user confirms.
    Q_INVOKABLE void acceptChangedSource();
    Q_INVOKABLE void chooseReplacement();
    Q_INVOKABLE void relinkOriginal(const QUrl &url);
    bool canUndo() const { return m_edit.canUndo(); }
    QVariantList historySteps() const;
    int historyStep() const { return m_edit.historyStep(); }
    QVariantList snapshots() const;
    bool isVirtualCopy() const;
    QString versionName() const;
    bool canEditVersions() const;
    QVariantList versions() const;
    int sideView() const { return m_side.view(); }
    bool sideShown() const { return m_side.shown(); }
    bool sideLoading() const { return m_side.loading(); }
    bool sideReady() const { return !m_side.image().isNull(); }
    int sideRevision() const { return m_side.revision(); }
    QString sideLabel() const { return m_side.label(); }
    QString referenceKey() const { return m_side.referenceKey(); }
    QImage sidePreview() const { return m_side.image(); }
    bool canRedo() const { return m_edit.canRedo(); }
    bool dirty() const { return m_edit.dirty(); }
    QImage preview() const { return m_edit.preview(); }
    QImage cropPreview() const { return m_edit.cropPreview(); }
    QImage originalPreview() const { return m_originals.originalPreview(); }
    QImage detailImage() const { return m_edit.detailImage(); }
    bool detailReady() const { return m_edit.detailReady(); }
    int detailRevision() const { return m_edit.detailRevision(); }
    bool detailDeveloping() const { return m_edit.detailDeveloping(); }
    Q_INVOKABLE void releaseSpotViews() { m_edit.releaseSpotViews(); }
    bool spotViewsHeld() const { return m_edit.spotViewsHeld(); }
    QImage spotView(int threshold) const { return m_edit.spotView(threshold); }
    QImage detailSpotView(int threshold) const { return m_edit.detailSpotView(threshold); }
    int overlayRevision() const { return m_edit.overlayRevision(); }
    // Develops the photo without masks on a worker ahead of a color sample, a range mask's overlay,
    // or a selection (issue #273); the Masks tab asks while it shows.
    Q_INVOKABLE void prepareMaskBase() { m_edit.prepareMaskBase(); }
    bool maskBaseReady() const { return m_edit.maskBaseReady(); }
    bool overlaysWorking() const { return m_edit.overlaysWorking(); }
    bool detailFailed() const { return m_edit.detailFailed(); }
    Q_INVOKABLE void setDetailZoom(bool enabled, bool original);
    QImage thumbnail(int index) const;
    // Thumbnails are requested and announced by photo key (the model's photoKey), not by file.
    Q_INVOKABLE void requestThumbnail(const QString &key);
    Q_INVOKABLE void releaseThumbnail(const QString &key);
    QUrl suggestedExport() const { return m_edit.suggestedExport(defaultNameTemplate); }
    void setPicker(FilePicker *picker);
    Q_INVOKABLE void openPicker();
    // Export embeds the photo's metadata unless includeMetadata is false, and its GPS position only
    // with includeLocation, which implies the metadata.
    // The quality of JPEG, AVIF, and JPEG XL (1 to 100), the long edge in pixels to fit (0 keeps the size), and the filename
    // template (see exportname.h; it names the chooser's suggestion), and the output sharpening (0 off to
    // 3 high, after the resize), the watermark ({text, position, size, opacity}; see watermark.h, none
    // without text), and the color profile (ExportProfile: 0 sRGB, 1 Display P3, 2 Adobe RGB) are
    // checked; out of range or invalid, the export reports failure and writes nothing. highBitDepth
    // reads, develops, and writes at 16 bits (ExportOptions::highBitDepth).
    Q_INVOKABLE void exportCurrent(bool includeMetadata = true, bool includeLocation = false,
                                   int quality = defaultJpegQuality, int longEdge = 0,
                                   const QString &nameTemplate = defaultNameTemplate, int sharpening = 0,
                                   const QVariantMap &watermark = {}, int colorProfile = 0,
                                   bool highBitDepth = false);
    // The file name the chooser would suggest for the selected photo with nameTemplate, free of
    // collisions; empty when the template is invalid or no photo is selected.
    Q_INVOKABLE QString exportNameExample(const QString &nameTemplate) const;
    Q_INVOKABLE bool isValidExportNameTemplate(const QString &nameTemplate) const {
        return isValidNameTemplate(nameTemplate);
    }
    QString defaultExportNameTemplate() const { return defaultNameTemplate; }
    // The photos the library shows (its folder, album, or collection, searched and filtered, collapsed
    // stacks by their cover), as library rows in the order shown.
    QList<int> shownPhotoRows() const;
    Q_INVOKABLE int shownPhotoCount() const { return int(shownPhotoRows().size()); }
    // The first shown photo's file name with nameTemplate, as an export into an empty folder would
    // name it; empty when the template is invalid or nothing is shown.
    Q_INVOKABLE QString batchExportNameExample(const QString &nameTemplate, const QString &format = "jpg") const;
    // Takes the shown photos and the choices (checked as exportCurrent checks them, failing with
    // status 5), then asks the picker for a folder; the export starts when one is chosen.
    Q_INVOKABLE void chooseBatchExportFolder(bool includeMetadata = true, bool includeLocation = false,
                                             int quality = defaultJpegQuality, int longEdge = 0,
                                             const QString &nameTemplate = defaultNameTemplate, int sharpening = 0,
                                             const QVariantMap &watermark = {}, int colorProfile = 0,
                                             const QString &format = "jpg", bool highBitDepth = false);
    // Exports the photos taken by chooseBatchExportFolder into the folder at url; status 15 when it
    // isn't an existing writable folder, 16 when the catalog was replaced or is busy since.
    Q_INVOKABLE void exportToFolder(const QUrl &url);
    Q_INVOKABLE void cancelBatchExport() { m_batchExport.cancel(); }
    // Exports again every job of the last batch export that wasn't written; status 16 while the
    // catalog is busy or after it was replaced, 21 when the folder is gone or no longer writable.
    Q_INVOKABLE void retryBatchExport();
    // Forgets the jobs of a finished batch export.
    Q_INVOKABLE void clearBatchQueue() { m_batchExport.clear(); }
    QAbstractItemModel *batchQueue() const { return m_batchQueue; }
    bool batchExportCanRetry() const { return m_batchExport.canRetry(); }
    int batchQueueCount() const { return int(m_batchExport.jobs().size()); }
    bool batchExportActive() const { return m_batchExport.active(); }
    bool batchExportCancelling() const { return m_batchExport.cancelling(); }
    int batchExportDone() const { return m_batchExport.done(); }
    int batchExportTotal() const { return m_batchExport.total(); }
    QVariantList exportPresets();
    bool exportPresetsReadable();
    // The position in exportPresets of the preset named name, ignoring case as saving does, or -1.
    Q_INVOKABLE int exportPresetIndex(const QString &name);
    // Reads the file again, since the command line or another window may have changed it.
    Q_INVOKABLE void reloadExportPresets();
    // Saves the choices as the preset name, replacing one of that name (ignoring case). Returns
    // "saved", "invalidName", "invalid" (choices out of range), "unreadable" (the file exists but can't
    // be read, so it is left alone), or "failed".
    Q_INVOKABLE QString saveExportPreset(const QString &name, bool includeMetadata, bool includeLocation,
                                         int quality, int longEdge,
                                         const QString &nameTemplate = defaultNameTemplate, int sharpening = 0,
                                         const QVariantMap &watermark = {}, int colorProfile = 0);
    // Returns "deleted", "missing", "unreadable", or "failed".
    Q_INVOKABLE QString deleteExportPreset(const QString &name);
    Q_INVOKABLE void chooseCatalogBackupDestination();
    Q_INVOKABLE void chooseCatalogBackupSource();
    Q_INVOKABLE void createCatalogBackup(const QUrl &url);
    Q_INVOKABLE void restoreCatalogBackup(const QUrl &url);

    // With presetName, each new photo gets that edit preset (issue #15); false, importing nothing, when
    // there's no such preset (or the presets file can't be read). True otherwise, though a busy catalog
    // still imports nothing, as before. With metadataPresetName, each new photo's metadata gets that
    // metadata preset's fields (issue #235), refused in the same way when there's no such preset.
    Q_INVOKABLE bool importPhotos(const QList<QUrl> &urls, const QString &presetName = {},
                                  const QString &metadataPresetName = {});
    // With nameTemplate (an export file name template) or dateFolders (issue #240), each copy is named
    // and placed as copyImportNames previews it.
    Q_INVOKABLE bool importCopies(const QList<QUrl> &urls, const QString &destination, const QString &prefix = {},
                                  const QString &presetName = {}, const QString &metadataPresetName = {},
                                  const QString &nameTemplate = {}, bool dateFolders = false);
    // The paths, relative to destination, that importCopies with these choices would write for the
    // first limit of urls (every one with -1): the import's own plan. Empty without a writable
    // destination, a template or date folders, or with an invalid template or prefix. A missing metadata
    // preset counts as none. prefix is importCopies's, used only without a template.
    Q_INVOKABLE QStringList copyImportNames(const QList<QUrl> &urls, const QString &destination,
                                            const QString &nameTemplate, bool dateFolders,
                                            const QString &metadataPresetName = {}, int limit = -1,
                                            const QString &prefix = {});
    // Watch folders (issue #240), kept in the catalog: see WatchFolders.
    QVariantList watchFolders() const { return m_watch.list(); }
    // Returns the new watch's id, or why it wasn't added (WatchFolders::add).
    Q_INVOKABLE QString addWatchFolder(const QString &path, bool copy, const QString &destination = {},
                                       const QString &nameTemplate = {}, bool dateFolders = false,
                                       const QString &editPreset = {}, const QString &metadataPreset = {});
    Q_INVOKABLE bool removeWatchFolder(const QString &id);
    // Asks the picker for a folder to watch; watchFolderSelected answers.
    Q_INVOKABLE void chooseWatchFolder();
    // Checks every watch folder now.
    Q_INVOKABLE void scanWatchFolders() { m_watch.scan(); }
    WatchFolders &watchFolderPart() { return m_watch; }
    Q_INVOKABLE void chooseImportFolder();
    Q_INVOKABLE void scanImportFolder(const QUrl &url);
    Q_INVOKABLE void chooseImportDestination();
    Q_INVOKABLE void cancelCopyImport();
    Q_INVOKABLE void exportPhoto(const QUrl &url, bool includeMetadata = true, bool includeLocation = false,
                                 int quality = defaultJpegQuality, int longEdge = 0, int sharpening = 0,
                                 const QVariantMap &watermark = {}, int colorProfile = 0,
                                 bool highBitDepth = false);
    Q_INVOKABLE void select(int index);
    Q_INVOKABLE QVariantMap photoCulling(int row) const;
    QVariantList albums() const;
    QString activeAlbum() const { return m_collections.activeAlbum(); }
    Q_INVOKABLE void selectAlbum(const QString &id);
    Q_INVOKABLE void createAlbum(const QString &name);
    Q_INVOKABLE void createSmartCollection(const QString &name);
    Q_INVOKABLE bool canCreateStack(const QStringList &keys) const;
    Q_INVOKABLE QString createStack(const QStringList &keys);
    Q_INVOKABLE QVariantMap photoStack(int row) const;
    Q_INVOKABLE void toggleStack(const QString &id);
    Q_INVOKABLE void unstack(const QString &id);
    Q_INVOKABLE void addPhotoToAlbum(const QString &id, int row);
    Q_INVOKABLE void removePhotoFromAlbum(const QString &id, int row);
    Q_INVOKABLE void toggleQuickCollection(int row);
    // Drags the photo with key to row of the library as shown, in the view's custom order (issue #234;
    // see CollectionsController::movePhoto), and saves the order. Returns "", or "readOnly", "order",
    // or "missing", changing nothing.
    Q_INVOKABLE QString moveLibraryPhoto(const QString &key, int row) { return m_collections.movePhoto(key, row); }
    Q_INVOKABLE void setCompareKeys(const QStringList &keys);
    QImage comparePreview(int slot) const { return m_edit.comparePreview(slot); }
    Q_INVOKABLE bool comparePreviewAvailable(int slot) const { return !comparePreview(slot).isNull(); }
    bool compareLoading() const { return m_edit.compareLoading(); }
    Q_INVOKABLE void setPhotoCulling(int row, int rating, int flag, int label);
    Q_INVOKABLE int controlMinimum(int control) const { return EditSession::controlMinimum(control); }
    Q_INVOKABLE int controlMaximum(int control) const { return EditSession::controlMaximum(control); }
    Q_INVOKABLE void adjust(int control, int value);
    Q_INVOKABLE void finishAdjustment();
    // Sets Temperature and Tint so the point at (x, y), as fractions of the shown photo, becomes
    // neutral, as one undo step: 0 when set, 1 when the point is too dark to judge, 2 when no photo
    // can be edited now. Anything but 0 changes nothing.
    Q_INVOKABLE int sampleWhiteBalance(double x, double y);
    // Sampled colors (issue #14): adds one around the color at (x, y) of the shown photo, returning
    // 0 when added, 1 when too gray, 2 when there are already 4, and 3 when no photo can be edited.
    Q_INVOKABLE int sampleColor(double x, double y);
    // Width (field 3) or Hue, Saturation, Luminance shift (4, 5, 6): a gesture until finishAdjustment.
    Q_INVOKABLE bool setSampledColor(int index, int field, int value);
    Q_INVOKABLE bool removeSampledColor(int index);
    // Masks (issue #22), forwarded to EditSession.
    Q_INVOKABLE int addMask(int kind) { return m_edit.addMask(kind); }
    Q_INVOKABLE bool removeMask(int index) { return m_edit.removeMask(index); }
    Q_INVOKABLE bool renameMask(int index, const QString &name) { return m_edit.renameMask(index, name); }
    Q_INVOKABLE bool setMaskInvert(int index, bool invert) { return m_edit.setMaskInvert(index, invert); }
    Q_INVOKABLE bool resetMask(int index) { return m_edit.resetMask(index); }
    Q_INVOKABLE bool setMaskLocal(int index, int local, int value) { return m_edit.setMaskLocal(index, local, value); }
    Q_INVOKABLE bool setMaskFeather(int index, int feather, int part = 0) {
        return m_edit.setMaskFeather(index, feather, part);
    }
    Q_INVOKABLE QVariantMap maskShape(int index, int part = 0) const { return m_edit.maskShape(index, part); }
    Q_INVOKABLE bool moveMaskHandle(int index, int handle, double x, double y, int part = 0) {
        return m_edit.moveMaskHandle(index, handle, x, y, part);
    }
    Q_INVOKABLE int beginBrushStroke(int index, double x, double y, double size, int feather, int flow, bool erase,
                                     int part = 0) {
        return m_edit.beginBrushStroke(index, x, y, size, feather, flow, erase, part);
    }
    Q_INVOKABLE int extendBrushStroke(double x, double y) { return m_edit.extendBrushStroke(x, y); }
    Q_INVOKABLE bool setMaskRange(int index, int field, int value, int part = 0) {
        return m_edit.setMaskRange(index, field, value, part);
    }
    Q_INVOKABLE bool setMaskAmount(int index, int amount, int part = 0) {
        return m_edit.setMaskAmount(index, amount, part);
    }
    Q_INVOKABLE int sampleMaskColor(int index, double x, double y, bool add, int part = 0) {
        return m_edit.sampleMaskColor(index, x, y, add, part);
    }
    // A click's color sample (MaskOverlay.qml): never develops or waits on the GUI thread, and returns
    // 2 when the sample follows once the photo without masks is made on a worker (issue #273; see
    // EditSession::pickMaskColor).
    Q_INVOKABLE int pickMaskColor(int index, double x, double y, bool add, int part = 0) {
        return m_edit.pickMaskColor(index, x, y, add, part);
    }
    Q_INVOKABLE bool removeMaskSample(int index, int sample, int part = 0) {
        return m_edit.removeMaskSample(index, sample, part);
    }
    Q_INVOKABLE int addMaskPart(int index, int kind, int mode) { return m_edit.addMaskPart(index, kind, mode); }
    Q_INVOKABLE bool removeMaskPart(int index, int part) { return m_edit.removeMaskPart(index, part); }
    Q_INVOKABLE bool setMaskPartInvert(int index, int part, bool invert) {
        return m_edit.setMaskPartInvert(index, part, invert);
    }
    Q_INVOKABLE QVariantList spotShapes() const { return m_edit.spotShapes(); }
    Q_INVOKABLE int addSpot(double x, double y, double size, int type, int feather = 50, int opacity = 100,
                            int pupil = 80, int darken = 50, bool catchlight = false) {
        return m_edit.addSpot(x, y, size, type, feather, opacity, pupil, darken, catchlight);
    }
    Q_INVOKABLE bool removeSpot(int index) { return m_edit.removeSpot(index); }
    Q_INVOKABLE bool moveSpot(int index, bool source, double x, double y) {
        return m_edit.moveSpot(index, source, x, y);
    }
    Q_INVOKABLE bool setSpotSize(int index, double size) { return m_edit.setSpotSize(index, size); }
    Q_INVOKABLE bool setSpotFeather(int index, int feather) { return m_edit.setSpotFeather(index, feather); }
    Q_INVOKABLE bool setSpotOpacity(int index, int opacity) { return m_edit.setSpotOpacity(index, opacity); }
    Q_INVOKABLE bool setSpotType(int index, int type) { return m_edit.setSpotType(index, type); }
    Q_INVOKABLE bool setSpotPupil(int index, int pupil) { return m_edit.setSpotPupil(index, pupil); }
    Q_INVOKABLE bool setSpotDarken(int index, int darken) { return m_edit.setSpotDarken(index, darken); }
    Q_INVOKABLE bool setSpotCatchlight(int index, bool catchlight) { return m_edit.setSpotCatchlight(index, catchlight); }
    Q_INVOKABLE QVariantList brushOutline(double x, double y, double size) const {
        return m_edit.brushOutline(x, y, size);
    }
    // Copy and paste settings (issue #15): copy the open photo's edits; paste the fields of these
    // group keys onto the photos with these photo keys, or the open photo, returning how many changed (-1 when it
    // can't paste, as during a catalog transfer); undo the
    // last paste on every photo still as it left them, returning {reverted, skipped}.
    Q_INVOKABLE bool copySettings();
    Q_INVOKABLE int pasteSettings(const QStringList &keys, const QStringList &groups);
    // Develops the open RAW through the stored camera profile with id, or the built-in color for "".
    Q_INVOKABLE bool setCameraProfile(const QString &id);
    // Asks the picker for a profile to add; addCameraProfileFrom adds it to the store and, when the
    // same RAW is still open and the profile is for its camera, develops it through it.
    Q_INVOKABLE void addCameraProfile();
    Q_INVOKABLE void addCameraProfileFrom(const QUrl &url);
    // Chooses the selected photo's look, by store id, or none for an empty id; false when refused.
    Q_INVOKABLE bool setLook(const QString &id);
    // Sets its amount, 1 to 100, as a gesture until finishAdjustment; false when refused.
    Q_INVOKABLE bool setLookAmount(int amount);
    // Applies the profile matching the selected photo's lens, at its focal length and aperture, or
    // removes the one applied; undoable steps. False when there is none to apply or remove, or the
    // photo can't be edited now.
    Q_INVOKABLE bool applyLensProfile();
    Q_INVOKABLE bool removeLensProfile();
    // Asks the picker for a look to add; addLookFrom adds it to the store and, when the photo it was
    // added for is still open, chooses it.
    Q_INVOKABLE void addLook();
    // Automatic selections: picks a model's file (checked, then kept for what it selects), and finds
    // the subject, the sky or people (select) as a new mask (index -1) or a part of mask index added,
    // subtracted, or intersected (mode 0 to 2), inverted when invert (the background).
    // Opens the model file picker; the result's messages are for tab ("masks", or "depth" for lens blur's).
    Q_INVOKABLE void chooseAutoModel(const QString &tab = QStringLiteral("masks"));
    Q_INVOKABLE void chooseAutoModelFrom(const QUrl &url);
    Q_INVOKABLE bool selectAuto(const QString &select, int index = -1, int mode = 0, bool invert = false) {
        return m_autoMasks.select(select, index, mode, invert);
    }
    // The object in a box drawn on the photo as shown (fractions of it), as selectAuto does; false
    // when the box isn't on the photo or the selection didn't start.
    Q_INVOKABLE bool selectObject(double left, double top, double right, double bottom, int index = -1, int mode = 0) {
        const QRectF box = m_edit.objectBox(left, top, right, bottom);
        return !box.isNull() && m_autoMasks.selectObject(box, index, mode);
    }
    Q_INVOKABLE void cancelAutoMask() { m_autoMasks.cancel(); }
    bool subjectModelReady() const { return m_autoMasks.modelReady(QStringLiteral("subject")); }
    QString subjectModelName() const { return m_autoMasks.modelName(QStringLiteral("subject")); }
    QString subjectModelLicense() const { return m_autoMasks.modelLicense(QStringLiteral("subject")); }
    bool skyModelReady() const { return m_autoMasks.modelReady(QStringLiteral("sky")); }
    QString skyModelName() const { return m_autoMasks.modelName(QStringLiteral("sky")); }
    QString skyModelLicense() const { return m_autoMasks.modelLicense(QStringLiteral("sky")); }
    bool peopleModelReady() const { return m_autoMasks.modelReady(QStringLiteral("people")); }
    QString peopleModelName() const { return m_autoMasks.modelName(QStringLiteral("people")); }
    QString peopleModelLicense() const { return m_autoMasks.modelLicense(QStringLiteral("people")); }
    bool objectModelReady() const { return m_autoMasks.modelReady(QStringLiteral("object")); }
    bool objectEncoderReady() const { return m_autoMasks.modelReady(QStringLiteral("object-encoder")); }
    bool objectDecoderReady() const { return m_autoMasks.modelReady(QStringLiteral("object-decoder")); }
    QString objectModelLicense() const { return m_autoMasks.modelLicense(QStringLiteral("object")); }
    QString objectEncoderName() const { return m_autoMasks.modelName(QStringLiteral("object-encoder")); }
    QString objectDecoderName() const { return m_autoMasks.modelName(QStringLiteral("object-decoder")); }
    // What trained the select's model, when its terms differ from the weights' license (or empty).
    Q_INVOKABLE QString autoModelTraining(const QString &select) const { return m_autoMasks.modelTraining(select); }
    bool autoModelChecking() const { return m_autoMasks.checking(); }
    bool autoMaskRunning() const { return m_autoMasks.running() && !m_autoMasks.makingDepth(); }
    QString autoMaskMessage() const {
        return m_autoMasks.messageTab() == QLatin1String("masks") ? m_autoMasks.message() : QString();
    }
    QVariantMap lensBlur() const { return m_edit.lensBlur(); }
    bool depthModelReady() const { return m_autoMasks.modelReady(QStringLiteral("depth")); }
    QString depthModelName() const { return m_autoMasks.modelName(QStringLiteral("depth")); }
    QString depthModelLicense() const { return m_autoMasks.modelLicense(QStringLiteral("depth")); }
    bool depthRunning() const { return m_autoMasks.makingDepth(); }
    QString depthMessage() const {
        return m_autoMasks.messageTab() == QLatin1String("depth") ? m_autoMasks.message() : QString();
    }
    Q_INVOKABLE bool makeDepthMap() { return m_autoMasks.makeDepth(); }
    Q_INVOKABLE bool setLensBlur(int field, int value) { return m_edit.setLensBlur(field, value); }
    Q_INVOKABLE int depthAt(double x, double y) const { return m_edit.depthAt(x, y); }
    Q_INVOKABLE bool focusAt(double x, double y) { return m_edit.focusAt(x, y); }
    Q_INVOKABLE bool removeLensBlur() { return m_edit.removeLensBlur(); }
    Q_INVOKABLE int beginDepthStroke(int brush, double x, double y, double size, int feather, int flow, bool erase) {
        return m_edit.beginDepthStroke(brush, x, y, size, feather, flow, erase);
    }
    Q_INVOKABLE int extendDepthStroke(double x, double y) { return m_edit.extendDepthStroke(x, y); }
    bool paintingDepth() const { return m_edit.paintingDepth(); }
    int maxAutoMasks() const { return Adjustments::Mask::MaxAutoParts; }
    AutoMasks &autoMasks() { return m_autoMasks; }
    Q_INVOKABLE void addLookFrom(const QUrl &url);
    // Take the profile or look with id out of its store (issue #144, slice 5c), after the panel has
    // asked: photos with it then show it missing, and develop without it, until the same file is
    // added again. False, with nothing changed, while one is being added or when it couldn't be
    // removed.
    Q_INVOKABLE bool removeCameraProfile(const QString &id);
    Q_INVOKABLE bool removeLook(const QString &id);
    // Whether two camera names are the same camera, as pasting a profile compares them.
    Q_INVOKABLE bool sameCamera(const QString &a, const QString &b) const;
    // The photos the last paste or preset left with their own camera profile.
    Q_INVOKABLE int lastPasteProfileSkipped() const { return m_edit.lastPasteProfileSkipped(); }
    // The photos the last paste left without the copied lens profile, their lens not matching it.
    Q_INVOKABLE int lastPasteLensProfileSkipped() const { return m_edit.lastPasteLensProfileSkipped(); }
    Q_INVOKABLE int lastPasteMasksSkipped() const { return m_edit.lastPasteMasksSkipped(); }
    Q_INVOKABLE int lastPasteRetouchSkipped() const { return m_edit.lastPasteRetouchSkipped(); }
    Q_INVOKABLE int pasteToCurrent(const QStringList &groups);
    Q_INVOKABLE QVariantMap undoPaste();

    // Edit presets (issue #15). Saving takes the open photo's edits, keeping the fields of groups, and
    // replaces a preset of the same name (ignoring case); results as for export presets: "saved",
    // "invalidName", "invalid", "noPhoto", "unreadable", "failed"; deleting: "deleted", "missing", ...
    // Applying works as Paste does, onto photo keys or the open photo, returning how many photos changed or
    // -1 when it can't (no such preset, a catalog transfer); Undo paste takes it back. Export and import
    // ask the picker for a file; editPresetFileFinished reports the result.
    QVariantList editPresets();
    bool editPresetsReadable();
    Q_INVOKABLE void reloadEditPresets();
    Q_INVOKABLE QString saveEditPreset(const QString &name, const QStringList &groups);
    Q_INVOKABLE QString deleteEditPreset(const QString &name);
    Q_INVOKABLE int applyEditPreset(const QString &name, const QStringList &keys);
    Q_INVOKABLE int applyEditPresetToCurrent(const QString &name);
    Q_INVOKABLE void chooseEditPresetExport(const QString &name);
    Q_INVOKABLE void chooseEditPresetImport();
    // Metadata presets (issue #235). Saving takes fields, a map of the field keys the preset sets
    // (metadataPresetFieldKeys) to their values, an empty value clearing that field, and replaces a
    // preset of the same name (ignoring case); it returns "saved", "invalidName", "invalid" (no field,
    // an unknown one, or a value that isn't text), "unreadable", or "failed"; deleting "deleted",
    // "missing", "unreadable", or "failed". Applying sets the preset's fields, and only those, of the
    // photos with these keys, returning how many changed, or -1 when there is no such preset or the
    // catalog can't be written. Not part of the undo history, like any metadata edit.
    QVariantList metadataPresets();
    bool metadataPresetsReadable();
    Q_INVOKABLE void reloadMetadataPresets();
    Q_INVOKABLE QStringList metadataPresetFieldKeys() const;
    Q_INVOKABLE QString saveMetadataPreset(const QString &name, const QVariantMap &fields);
    Q_INVOKABLE QString deleteMetadataPreset(const QString &name);
    Q_INVOKABLE int applyMetadataPreset(const QString &name, const QStringList &keys);
    // Auto tone (issue #13): Exposure, Highlights, Shadows, Whites, and Blacks for a balanced range,
    // as one undo step. False, changing nothing, when no photo can be edited or none of it is opaque.
    Q_INVOKABLE bool autoTone();
    // Upright (issue #241): mode 0 Auto, 1 Level, 2 Vertical, 3 Full sets Straighten and the
    // perspective from the photo's lines, as one undo step. False, changing nothing, when refused or
    // when no usable lines are found (status 45).
    Q_INVOKABLE bool autoUpright(int mode);
    // Point curves (issue #13): 0 RGB, 1 Red, 2 Green, 3 Blue; points as [x, y] in 0..255, x
    // increasing, 2 to 16 of them, or none for the identity. A drag is one undo step until
    // finishAdjustment. False, changing nothing, for an invalid curve.
    Q_INVOKABLE bool setCurve(int curve, const QVariantList &points);
    Q_INVOKABLE QVariantList curveSamples(int curve, int count) const;
    Q_INVOKABLE void undo();
    Q_INVOKABLE void redo();
    // Jumps to a history step, as undo and redo would.
    Q_INVOKABLE bool goToHistoryStep(int step);
    // Snapshots of the open photo, saved at once (see EditSession::saveSnapshot for the results).
    Q_INVOKABLE QString saveSnapshot(const QString &name);
    Q_INVOKABLE QString renameSnapshot(int index, const QString &name);
    // Makes the snapshot's edits the photo's, as a new undo step.
    Q_INVOKABLE bool restoreSnapshot(int index);
    Q_INVOKABLE bool deleteSnapshot(int index);
    // Virtual copies (issue #16): a new library photo sharing the original's file, with the photo's
    // current edits, metadata, and culling, fresh history, no snapshots, and the next free "Copy N"
    // name; added at the end of the library and, when one is open, to the open manual album. A copy
    // of a copy shares the same original. createVirtualCopy copies the open photo and opens the copy;
    // createVirtualCopies copies each photo of keys once and returns how many, or -1 when refused.
    Q_INVOKABLE bool createVirtualCopy();
    Q_INVOKABLE int createVirtualCopies(const QStringList &keys);
    // Removes the open photo when it's the virtual copy with key: its catalog record, edits, history,
    // snapshots, and album places, never the original or any file. Opens the original. False when
    // refused, or when another photo is open.
    Q_INVOKABLE bool removeVirtualCopy(const QString &key);
    // Photos and folders on disk (issue #232; see PhotoFiles). Each returns an empty string when done
    // or started, else why nothing changed. removePhotos removes photos from the catalog, an original
    // with its virtual copies, never touching a file. deletePlan says what deletePhotos would move to
    // the trash ({error, names, sidecars}); deletePhotos takes the plan the user confirmed, moves exactly
    // its originals and sidecars there, and removes the photos, refusing virtual copies and originals that
    // still have copies. It returns an empty map when started, else the plan to ask about next. renamePhoto
    // renames a photo's file and sidecar; createFolder, renameFolder, and moveFolder change the
    // library's folders, moving every photo in them. Transfers end with fileOperationFinished.
    // undoFileOperation undoes the last remove or delete, putting trashed files back.
    Q_INVOKABLE QString removePhotos(const QStringList &keys) { return m_files.remove(keys); }
    Q_INVOKABLE QVariantMap deletePlan(const QStringList &keys) const { return m_files.deletePlan(keys); }
    Q_INVOKABLE QVariantMap deletePhotos(const QVariantMap &plan) { return m_files.moveToTrash(plan); }
    Q_INVOKABLE QString renamePhoto(const QString &key, const QString &name) { return m_files.rename(key, name); }
    Q_INVOKABLE QString createFolder(const QString &parent, const QString &name) {
        return m_files.createFolder(parent, name);
    }
    Q_INVOKABLE QString renameFolder(const QString &folder, const QString &name) {
        return m_files.renameFolder(folder, name);
    }
    Q_INVOKABLE QString moveFolder(const QString &folder, const QString &parent) {
        return m_files.moveFolder(folder, parent);
    }
    Q_INVOKABLE QStringList folderMoveTargets(const QString &folder) const { return m_files.folderTargets(folder); }
    Q_INVOKABLE QString undoFileOperation() { return m_files.undo(); }
    QVariantMap fileUndo() const { return m_files.undoState(); }
    // The side pane (issue #16). setSideView shows 0 (none), 1 (before/after), or 2 (reference, once
    // a photo is pinned); toggling one turns the other off. setBefore chooses Before for the open
    // photo and shows it: 0 unedited, 1 a snapshot by index, 2 a history step, 3 another version by
    // key. pinReference pins the open photo, or unpins it when it's already pinned. Each returns
    // false, changing nothing, when refused.
    Q_INVOKABLE bool setSideView(int view);
    Q_INVOKABLE bool toggleSideView(int view);
    Q_INVOKABLE bool setBefore(int kind, const QVariant &value = {});
    Q_INVOKABLE bool setReference(const QString &key);
    Q_INVOKABLE bool pinReference();
    // The open photo's key (its id, or its path without a catalog), or empty.
    QString photoKey() const;
    Q_INVOKABLE void reset();
    Q_INVOKABLE void rotate(bool clockwise);
    // aspectWidth and aspectHeight lock the crop's aspect; zero for a free crop.
    Q_INVOKABLE void applyCrop(const QRectF &rect, int aspectWidth = 0, int aspectHeight = 0);
    // The crop tool's geometry is an object with straighten (tenths of a degree), flipHorizontal,
    // flipVertical, vertical, and horizontal (perspective); a missing key is 0 or false.
    // The crop with the crop tool's geometry, as one undo step.
    Q_INVOKABLE void applyCropGeometry(const QRectF &rect, int aspectWidth, int aspectHeight,
                                       const QVariantMap &geometry);
    // The crop tool's geometry, shown in cropPreview until applied or cleared.
    Q_INVOKABLE void previewGeometry(const QVariantMap &geometry) { m_edit.previewGeometry(geometryOf(geometry)); }
    Q_INVOKABLE void clearPreviewGeometry() { m_edit.clearPreviewGeometry(); }
    // A box as fractions shrunk inside the photo with the geometry, at the aspect.
    Q_INVOKABLE QRectF constrainCropRect(const QRectF &rect, const QVariantMap &geometry, int aspectWidth,
                                         int aspectHeight) const {
        return m_edit.constrainCropRect(rect, warpOf(geometry), QSize(aspectWidth, aspectHeight));
    }
    Q_INVOKABLE bool cropFits(const QRectF &rect, const QVariantMap &geometry) const {
        return m_edit.cropFits(rect, warpOf(geometry));
    }
    // A point as fractions: where the geometry's straighten and perspective show it, and back (null
    // where nothing of the photo is shown). Flips aren't applied.
    Q_INVOKABLE QPointF warpPoint(QPointF point, const QVariantMap &geometry) const {
        return m_edit.warpPoint(point, warpOf(geometry));
    }
    Q_INVOKABLE QVariant unwarpPoint(QPointF shown, const QVariantMap &geometry) const;
    // Level and guided perspective: lines are objects with x1, y1, x2, y2 as fractions before the
    // straighten and perspective, and upright; axes has straighten, vertical, and horizontal set for
    // those to solve. The geometry with those solved, the rest as given, and tiltRefused when a tilt
    // asked for couldn't be told from the lines.
    Q_INVOKABLE QVariantMap solveGuides(const QVariantList &lines, const QVariantMap &geometry,
                                        const QVariantMap &axes) const;
    QVariantMap metadata() const { return m_metadata.metadata(); }
    QVariantMap sourceMetadata() const { return m_metadata.sourceMetadata(); }
    Q_INVOKABLE QVariantMap sourceLocation() const { return m_metadata.sourceLocation(); }
    // Commits title, caption, creator, copyright, captureOverride, or an IPTC field (issue #235) of the photo with key photo
    // (metadata.photo), or of the selected photo. Returns "" when saved, else why it was refused:
    // "missing", "readOnly", or "invalid".
    Q_INVOKABLE QString setMetadataField(const QString &field, const QString &value, const QString &photo = {}) {
        return m_metadata.setField(field, value, photo);
    }
    bool metadataReading() const { return m_metadata.reading(); }
    bool sidecarWriting() const { return m_metadata.writing(); }
    QStringList keywords() const { return m_metadata.keywords(); }
    // Adds one or more comma-separated keywords to the photo with key photo, or the selected photo,
    // and saves them at once. Returns as setMetadataField does. Not part of the undo history.
    Q_INVOKABLE QString addKeyword(const QString &text, const QString &photo = {}) {
        return m_metadata.addKeyword(text, photo);
    }
    Q_INVOKABLE QString removeKeyword(const QString &text, const QString &photo = {}) {
        return m_metadata.removeKeyword(text, photo);
    }
    // Up to 20 keywords other photos carry that start with prefix, ignoring case and Unicode form.
    Q_INVOKABLE QStringList keywordSuggestions(const QString &prefix) const {
        return m_metadata.keywordSuggestions(prefix);
    }
    // The keyword tree, keyword sets, and their changes (issue #236); see MetadataController. A change
    // emits metadataChanged. Keywords are named by path ("Places|Canada|Edmonton").
    Q_INVOKABLE QVariantList keywordTree() const { return m_metadata.keywordTree(); }
    Q_INVOKABLE QString createKeyword(const QString &path) { return m_metadata.createKeyword(path); }
    Q_INVOKABLE QString renameKeyword(const QString &path, const QString &name) {
        return m_metadata.renameKeyword(path, name);
    }
    Q_INVOKABLE QString moveKeyword(const QString &path, const QString &parent) {
        return m_metadata.moveKeyword(path, parent);
    }
    Q_INVOKABLE QString setKeywordSynonyms(const QString &path, const QString &synonyms) {
        return m_metadata.setKeywordSynonyms(path, synonyms);
    }
    Q_INVOKABLE QVariantList keywordSets() const { return m_metadata.keywordSets(); }
    Q_INVOKABLE QString createKeywordSet(const QString &name, const QString &keywords) {
        return m_metadata.createKeywordSet(name, keywords);
    }
    Q_INVOKABLE QString applyKeywordSet(const QString &id, const QString &photo = {}) {
        return m_metadata.applyKeywordSet(id, photo);
    }
    // Starts writing the photo's metadata to "<basename>.xmp" beside its original on a worker, only
    // when the user asks. Returns "started", and sidecarWriteFinished gives the result; otherwise,
    // having started nothing, "missing", "readOnly", "busy", or "offline".
    Q_INVOKABLE QString writeSidecar(const QString &photo = {}) { return m_metadata.writeSidecar(photo); }
    // Retry the write for the confirmed languages and sidecar hash.
    Q_INVOKABLE QString confirmLanguageClear(const QString &photo, const QStringList &languages, const QString &sha256) {
        return m_metadata.confirmLanguageClear(photo, languages, sha256);
    }
    // After a conflict and a second confirmation: replaces the sidecar found then, if unchanged since.
    Q_INVOKABLE QString overwriteSidecar(const QString &photo = {}) { return m_metadata.overwriteSidecar(photo); }
    // Replaces the photo's metadata with its sidecar's. Returns "", "missing", "readOnly", "busy",
    // "none", or "unreadable".
    Q_INVOKABLE QString loadSidecar(const QString &photo = {}) { return m_metadata.loadSidecar(photo); }

signals:
    void changed();
    void cameraProfilesChanged();
    void looksChanged();
    // How adding a look ended (Looks::Added), its name, and whether it was chosen for the open photo.
    void lookAdded(int result, const QString &name, bool chosen);
    // How adding a profile ended (CameraProfiles::Added), its name, a DCP's camera, and whether the
    // open photo now develops through it.
    void cameraProfileAdded(int result, const QString &name, const QString &camera, bool chosen);
    void exportPresetsChanged();
    void editPresetsChanged();
    // An edit preset file was written or read: result is "exported", "exportFailed", "imported",
    // "notPreset", "tooLarge", "invalid", "exists", "unreadable" (the presets file), or "failed"
    // (saving it).
    void editPresetFileFinished(const QString &result, const QString &name);
    void photoCullingChanged(int row);
    void albumsChanged();
    void compareChanged();
    void sideChanged();
    void cropPreviewChanged();
    void detailChanged();
    void busyChanged();
    void thumbnailChanged(const QString &key);
    void catalogChanged();
    void catalogAvailabilityChanged();
    void importDuplicatesSkipped(int count);
    void importSidecarNotes(int unreadable, int differing);
    void importDestinationSelected(const QString &path);
    void importFolderScanned(const QVariantList &files);
    void copyImportChanged();
    void copyImportFinished(int completed, int failed, bool cancelled);
    void importSelectionReady(const QList<QUrl> &urls);
    void catalogRestoreSelected(const QUrl &url);
    void catalogRestored();
    void statusChanged(int status);
    void pickerFailed(const QString &message);
    void metadataChanged();
    // A sidecar write finished for the photo with key: "" when written, else why not (see
    // MetadataController::sidecarWriteFinished).
    void sidecarWriteFinished(const QString &photoKey, const QString &result, const QStringList &languages,
                              const QString &sha256);
    void sidecarWritingChanged();
    void batchExportChanged();
    void batchExportFinished(int written, int skipped, int failed, bool cancelled);
    void autoMasksChanged();
    // A selection ended: the mask it made or changed, or -1 with why.
    void autoMaskSelected(int mask, const QString &message);
    void fileUndoChanged();
    // A file operation run as a catalog transfer ended (see PhotoFiles::finished).
    void fileOperationFinished(const QString &operation, const QString &error);
    void metadataPresetsChanged();
    // The watch folders or a watch's state changed (issue #240).
    void watchFoldersChanged();
    // The folder chosen by chooseWatchFolder, as a local path.
    void watchFolderSelected(const QString &path);
    // Another catalog replaced the open one (issue #243).
    void catalogSwitched();
    void catalogSettingsChanged();
    // A scheduled backup ended: written to path, or failed with error.
    void scheduledBackupFinished(const QString &path, const QString &error);
    void backupFolderSelected(const QString &path);
    // A preview render finished and is shown: revision, histogram, and scopes changed (issue #244).
    void previewChanged();
    // An overlay made on a worker is ready (overlayRevision).
    void overlayChanged();

private:
    static EditSession::Geometry geometryOf(const QVariantMap &geometry);
    static PhotoWarp warpOf(const QVariantMap &geometry);
    // Adds a virtual copy of the photo at row; returns its row, or -1.
    int addVirtualCopy(int row);
    using Photo = PhotoLibrary::Photo;
    // Reads the presets file, emitting exportPresetsChanged when what it holds differs.
    void readExportPresets();
    // Writes presets over the file, read again first; returns a saveExportPreset result.
    QString writeExportPresets(const std::function<QString(QList<ExportPreset> &)> &change);
    std::optional<QList<ExportPreset>> m_exportPresets;
    bool m_exportPresetsReadable = true;
    void readEditPresets();
    // The preset named name for an import: an empty optional for no name, nullopt when it's missing.
    std::optional<std::optional<EditPreset>> importPreset(const QString &name);
    QString writeEditPresets(const std::function<QString(QList<EditPreset> &)> &change);
    void exportEditPresetTo(const QUrl &url);
    void importEditPresetFrom(const QUrl &url);
    void readMetadataPresets();
    // As importPreset, for a metadata preset.
    std::optional<std::optional<MetadataPreset>> importMetadataPreset(const QString &name);
    QString writeMetadataPresets(const std::function<QString(QList<MetadataPreset> &)> &change);
    std::optional<QList<MetadataPreset>> m_metadataPresets;
    bool m_metadataPresetsReadable = true;
    std::optional<QList<EditPreset>> m_editPresets;
    bool m_editPresetsReadable = true;
    QString m_presetToExport;
    void activatePhoto(int index, QImage original = {});
    void applyCatalog(const CatalogContents &catalog);
    // Declared first: the other members read the photos and selection it holds.
    PhotoLibrary m_library;
    // Reads the selection when a save starts; albums and the edit state come through callbacks set
    // in the constructor.
    CatalogSession m_catalog;
    // Reads the catalog path and the transfer and preview state through callbacks, so it can come
    // before the members holding them.
    ThumbnailCache m_thumbnails;
    // Reads catalog writability and queues saves through callbacks into the catalog session.
    CollectionsController m_collections;
    // Adds photos to the library and queues them with the catalog session.
    ImportController m_import;
    // Loads and checks the selected photo's original, and retries, accepts and relinks it.
    OfflineOriginals m_originals;
    // The selected photo's preview, history, adjustments, detail and compare renders, and export. The
    // catalog session's transfer gate reads its active control through a callback.
    EditSession m_edit;
    // The pane beside the edited photo: before/after or a pinned reference (issue #16). Follows the
    // edit session's changes.
    SideView m_side;
    // The selected photo's editable metadata and the lazily filled source metadata cache.
    MetadataController m_metadata;
    // Removing, deleting, and renaming photos, and the library's folders (issue #232).
    PhotoFiles m_files;
    // The profile store's list, and profiles being added (issue #144).
    CameraProfiles m_cameraProfiles;
    Looks m_looks;
    // The photo a look is being added for.
    QString m_lookFor;
    // The photo a profile is being added for.
    QString m_cameraProfileFor;
    // Reads the open RAW's camera off the GUI thread when no worker has, then announces it.
    void readOpenCamera();
    // After a profile or look is added to its store, which may bring back one a photo was missing,
    // or removed from it: the side view and Compare render again when they show a photo with id, and
    // the open photo too when openPhoto.
    void redevelopAfterStoreChange(const QString &id, bool openPhoto);
    QString m_readingCamera;
    // The selected photo's lens profile match, from its cached source metadata; none before that is
    // read. The last match is kept with its inputs.
    std::optional<lensprofile::Match> lensMatch() const;
    mutable QString m_lensMatchKey;
    mutable std::optional<lensprofile::Match> m_lensMatch;
    // Exports several photos into a folder; the photos and choices wait in m_batch* for the folder.
    BatchExport m_batchExport;
    AutoMasks m_autoMasks;
    // Watch folders (issue #240), after the import controller they start imports through.
    WatchFolders m_watch;
    QString m_modelTab = QStringLiteral("masks");
    QList<int> m_batchRows;
    QString m_batchFormat = QStringLiteral("jpg");
    BatchQueueModel *m_batchQueue = nullptr;
    ExportOptions m_batchOptions;
    int m_batchGeneration = -1;
    FilePicker *m_picker = nullptr;
    // Imported once the catalog opened by openCatalog has loaded.
    QList<QUrl> m_initialPhotos;
    // Multiple catalogs (issue #243): the settings as last read, whether opened catalogs are remembered
    // in them (from openStartupCatalog on), the default catalog, and, while the last-open catalog is
    // loading at startup, that it can fall back to the default.
    CatalogSettings m_catalogSettings;
    bool m_rememberCatalogs = false;
    QString m_defaultCatalog;
    bool m_startupFallback = false;
    void reloadCatalogSettings();
    void rememberOpenCatalog();
    bool switchCatalog(const QUrl &url, bool create);
    // The schedule, when a scheduled backup of the open catalog is due now.
    std::optional<BackupSchedule> dueBackup() const;
};
