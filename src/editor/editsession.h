#pragma once

#include <functional>
#include <optional>

#include "imaging/perspective.h"
#include "imaging/scopes.h"
#include "imaging/upright.h"

#include <QFutureWatcher>
#include <QImage>
#include <QObject>
#include <QRectF>
#include <QSize>
#include <QStringList>
#include <QUrl>
#include <QVariantList>

#include "catalog.h"
#include "exportfile.h"
#include "imaging/adjustments.h"

namespace edit_session_testing {
// Called on the worker as each preview render starts (issue #244), so tests can see where it runs and
// hold it there. Empty removes it.
void setRenderHook(std::function<void()> hook);
// Called on the worker as each 1:1 image load starts, so a test can hold it there, as it may otherwise
// finish before the fitted preview's render. Empty removes it.
void setDetailHook(std::function<void()> hook);
// Called as each image that issue #273 moved off the GUI thread starts being made, on the thread
// making it: "detailSpots" (the 1:1 spot view) or "maskBase" (the photo developed without masks, which
// a range mask's overlay, a color sample, and a selection read), so tests can see where it runs and
// hold it there. Empty removes it.
void setOverlayHook(std::function<void(const char *)> hook);
// Calls that hook: the session's own use.
void overlayStarts(const char *what);
}

class CatalogSession;
class FilePicker;
class OfflineOriginals;
class PhotoLibrary;
struct Adjustments;

// Editing the selected photo: its preview with histogram, undo history, adjustments, crop and
// rotation, the 1:1 detail render, the compare pair, and export. A slider drag is one adjustment:
// the first move pushes a history entry and later moves of the same control replace it, and the edit
// is saved once the drag finishes. While a drag runs, activeControl() is the control, and the catalog
// holds transfers back. The preview is rendered from the original preview, which the offline
// originals own; the uncropped base preview is kept for the crop tool and reused while effects move.
class EditSession : public QObject {
    Q_OBJECT
public:
    EditSession(PhotoLibrary &library, CatalogSession &catalog, const OfflineOriginals &originals);

    // The picker shared with the rest of the editor; it asks for export destinations.
    void setPicker(FilePicker *picker) { m_picker = picker; }

    // The preview is rendered on a worker (issue #244): refresh() returns at once, and the develop,
    // effects, and scopes are made off the GUI thread, the latest edits only (a render whose edits were
    // overtaken is dropped, and edits made while one runs coalesce into the next). previewChanged()
    // follows each render, with revision() counting them. The accessors that read the render (preview,
    // cropPreview, histogram, scopes, revision, spotView, clippingImage) first wait for a render under
    // way, so code that changes the edits and then reads the preview sees it; the views read only after
    // previewChanged, through a NoWait scope, so they never wait.
    QImage preview() const {
        settle();
        return m_preview;
    }
    // The uncropped photo the crop tool shows: with the geometry being tried, while there is one.
    QImage cropPreview() const {
        settle();
        return m_pendingGeometry ? m_pendingPreview : m_fullPreview;
    }
    // Whether a render is under way or waiting for one to finish.
    bool rendering() const { return m_render != nullptr; }
    // Whether the preview shown was rendered from the open photo's current decoded preview and in its
    // current frame (turns, flips, straighten, perspective, crop), so a view can wait for it rather than show nothing,
    // another photo, or pixels where they no longer are (issue #244). Doesn't wait.
    bool previewReady() const;
    // Counts refreshes, at once rather than with each render shown: what a view follows for the edits
    // themselves, such as the handles of masks and spots (issue #244).
    int editRevision() const { return m_editRevision; }
    // Waits for the render under way, and any waiting behind it, on their workers, then shows them.
    // Does nothing within a NoWait scope, or off the GUI thread.
    void settle() const;
    // While one exists, the render accessors return what was last rendered instead of waiting, as the
    // views read them: after previewChanged. GUI thread only.
    class NoWait {
    public:
        explicit NoWait(const EditSession &session) : m_session(session) { ++m_session.m_noWait; }
        ~NoWait() { --m_session.m_noWait; }
        NoWait(const NoWait &) = delete;
        NoWait &operator=(const NoWait &) = delete;

    private:
        const EditSession &m_session;
    };
    int cropRevision() const { return m_cropRevision; }
    // The crop tool's geometry (issue #17): straighten, flips, and perspective.
    struct Geometry {
        int straighten = 0;
        bool flipHorizontal = false;
        bool flipVertical = false;
        int perspectiveVertical = 0;
        int perspectiveHorizontal = 0;
    };
    // Geometry while cropping: shown in cropPreview, stored only by applyCrop. Values are clamped to
    // their ranges; clearing goes back to the stored geometry.
    void previewGeometry(const Geometry &geometry);
    void clearPreviewGeometry();
    // The open photo's stored straighten (tenths of a degree), flips, and perspective.
    int straighten() const;
    bool flipHorizontal() const;
    bool flipVertical() const;
    int perspectiveVertical() const;
    int perspectiveHorizontal() const;
    // A crop as fractions of the open photo after rotation, shrunk to lie inside it warped by warp,
    // and to the aspect; the whole photo for an empty one, or when none fits.
    QRectF constrainCropRect(const QRectF &rect, PhotoWarp warp, QSize aspect) const;
    // Whether the box lies inside the photo warped by warp, as fractions, unrounded.
    bool cropFits(const QRectF &rect, PhotoWarp warp) const;
    // A point as fractions of the open photo after rotation: where warp shows it, and back (nothing
    // for a point no point of the photo's plane is shown at).
    QPointF warpPoint(QPointF point, PhotoWarp warp) const;
    std::optional<QPointF> unwarpPoint(QPointF shown, PhotoWarp warp) const;
    // The warp from start that makes the lines, as fractions before the warp, upright or level;
    // solved, when given, is set to the axes it could solve.
    PhotoWarp solveGuides(const QList<GuideLine> &lines, PhotoWarp start, WarpAxes axes,
                          WarpAxes *solved = nullptr) const;
    QVariantList histogram() const {
        settle();
        return m_histogram;
    }
    // The scopes (issue #20) of the edited, cropped preview, as refresh last read them.
    const ScopeReading &scopes() const {
        settle();
        return m_scopes;
    }
    // The preview's clipped pixels as a transparent overlay (see clippingOverlay); never exported.
    // Made when first asked for after each refresh. GUI thread only (the photo provider loads
    // synchronously): it fills a cache.
    // Visualize spots (issue #24, slice 2; see spotview.h) of the preview as shown, or of the 1:1
    // image; never stored or exported. Made when first asked for, then kept until the image or the
    // threshold changes. GUI thread only, like clippingImage.
    // The 1:1 view (and maskOverlay) are made on a worker when the views ask, within a NoWait scope
    // (issue #273): until it is ready, the call returns the last view held for the same image's place
    // (another threshold, or the image before an edit that kept its frame), or nothing, and
    // overlayChanged follows once it is. Called outside NoWait, as code that edits and then reads
    // does, they make it at once, as before.
    QImage spotView(int threshold) const;
    QImage detailSpotView(int threshold) const;
    // Lets the spot views' images go, when Visualize spots is off.
    void releaseSpotViews();
    // Counts the overlays made on a worker and kept (issue #273): what the views' sources follow, so
    // they ask again for one that wasn't ready.
    int overlayRevision() const { return m_overlayRevision; }
    // Develops what range masks weigh, a color sample is taken from, and a selection runs on (the photo
    // without masks, maskBase) on a worker, unless it is kept for the open photo as it is now, so that
    // sampleMaskColor and autoMaskInput find it ready (issue #273).
    void prepareMaskBase();
    // For tests: whether the photo without masks is kept for the open photo as it is now, and whether
    // an overlay or it is being made on a worker, or waits to be.
    bool maskBaseReady() const;
    bool overlaysWorking() const {
        return m_detailSpotWorker || m_maskBaseWorker || m_detailSpotWanted || m_maskBaseWanted;
    }
    // For tests: whether either spot view holds an image.
    bool spotViewsHeld() const { return !m_spotView.image.isNull() || !m_detailSpotView.image.isNull(); }
    QImage clippingImage() const {
        settle();
        if (m_clippingRevision != m_revision) {
            m_clipping = clippingOverlay(m_preview);
            m_clippingRevision = m_revision;
        }
        return m_clipping;
    }
    int revision() const {
        settle();
        return m_revision;
    }
    // The control a drag is moving, or -1.
    int activeControl() const { return m_activeControl; }
    QVariantList values() const;
    // The point curves (issue #13): RGB, Red, Green, Blue, each a list of [x, y] in 0..255.
    QVariantList curves() const;
    // Sampled colors (issue #14): one map per range with its fields by recipe key, and "color", the
    // sampled color as a QColor for a swatch.
    QVariantList sampledColors() const;
    QSize dimensions() const;
    QRectF cropRect() const;
    // The open photo's size after rotation, before the crop, and its locked crop aspect (empty
    // for a free crop).
    QSize uncroppedSize() const;
    QSize cropAspect() const;
    bool canUndo() const;
    bool canRedo() const;
    bool dirty() const;
    // English source text, one per control in enum order; QML translates it.
    static QStringList controlLabels();
    static int controlMinimum(int control);
    static int controlMaximum(int control);
    // A free path beside the selected photo, named by nameTemplate with a .jpg suffix; empty when the
    // template is invalid or no photo is selected.
    QUrl suggestedExport(const QString &nameTemplate) const;

    QImage detailImage() const { return m_detailImage; }
    bool detailReady() const { return !m_detailImage.isNull(); }
    // Counts the detail images shown: an edit keeps the photo's last one shown until its new one is
    // ready (issue #24, slice 2), so the 1:1 view stays, at its place, while the edit develops.
    int detailRevision() const { return m_detailRevision; }
    // A newer 1:1 image is developing while the last one shows.
    bool detailDeveloping() const {
        return !m_detailImage.isNull() && m_detailShownGeneration != m_detailGeneration;
    }
    bool detailFailed() const { return m_detailFailed; }
    void setDetailZoom(bool enabled, bool original);

    // The two photos to compare, by key (PhotoLibrary::Photo::key); anything else clears it.
    void setCompareKeys(const QStringList &keys);
    // Renders the photos being compared again, for a profile or look added back to its store.
    void reloadCompare();
    // Whether a photo being compared develops through the profile or look with this store id.
    bool compareUses(const QString &id) const;
    QImage comparePreview(int slot) const { return m_comparePreviews.value(slot); }
    bool compareLoading() const { return m_compareLoading; }

    // Forgets the drag and export request for a new catalog, without signals.
    void forgetSelection();
    // Drops the row an open export picker was for, when rows move under it (removing a copy).
    void forgetExportSelection() { m_exportSelection = -1; }
    // Renders the selected photo's preview again, emitting detailChanged, then changed. Without
    // rebuildBase the cached base preview is reused, for effects-only changes.
    void refresh(bool rebuildBase = true);

    void adjust(int control, int value);
    // Sets one curve's points, a list of [x, y] (or {x, y}) in 0..255 with x increasing; an empty
    // list is the identity. Consecutive calls for one curve are one gesture, like a slider drag,
    // until finishAdjustment. False, changing nothing, for an invalid curve or no editable photo.
    bool setCurve(int curve, const QVariantList &points);
    // The curve at count evenly spaced inputs from 0 to 1, as develop applies it, for drawing.
    QVariantList curveSamples(int curve, int count) const;
    void finishAdjustment();
    // Sets Temperature and Tint, as one undo step, so the point at (x, y), as fractions of the shown
    // photo (rotated and cropped), becomes neutral, judged from the original before any adjustment
    // (issue #13). Anything but Balanced changes nothing.
    enum class NeutralPick { Balanced = 0, TooDark = 1, Unavailable = 2 };
    NeutralPick sampleWhiteBalance(double x, double y);
    // Adds a sampled color (issue #14) around the color at (x, y), as fractions of the shown photo, as
    // the color mixer sees it, at the default width with no shifts, as one undo step. Anything but
    // Added changes nothing.
    enum class ColorPick { Added = 0, TooGray = 1, Full = 2, Unavailable = 3 };
    ColorPick sampleColor(double x, double y);
    // Sets a sampled color's width (field 3) or a shift (4 Hue, 5 Saturation, 6 Luminance), in the
    // order of SampledColor::keys. Consecutive calls for one field are one gesture, like a slider drag,
    // until finishAdjustment. False, changing nothing, for a bad index, field, or value.
    bool setSampledColor(int index, int field, int value);
    // Removes a sampled color as one undo step; false for a bad index.
    bool removeSampledColor(int index);
    // Sets Exposure, Highlights, Shadows, Whites, and Blacks by autoTone (issue #13) as one undo
    // step, judged from the original as shown. False, changing nothing, when no photo can be edited
    // or no pixel counts.
    bool autoTone();
    // Sets Straighten and the Vertical and Horizontal perspective by Upright (issue #241, upright.h)
    // as one undo step, from the lines of the original as measured there (lens corrected, turned, and
    // flipped, before any straighten or tilt), so the same photo always gives the same values; a crop
    // is kept inside the warped photo, as applying a crop keeps it. Nothing else changes, and the mode
    // isn't stored. False, changing nothing, when no photo can be edited, or, with status 45, when
    // the mode finds no usable lines.
    bool autoUpright(upright::Mode mode);
    void undo();
    void redo();
    // Makes step the current one, as undo and redo would; false for a bad step or when no photo can be
    // edited.
    bool goToStep(int step);
    // The open photo's history, oldest first: for each step, the keys of the editfields groups it
    // changed from the step before (none for the first).
    QList<QStringList> historyChanges() const;
    int historyStep() const;

    // Named snapshots of the open photo's edits (issue #16), saved at once. saveSnapshot returns
    // "saved", "invalidName", "exists" (the name, ignoring case, is taken), "full" (maximumSnapshots),
    // or "noPhoto"; renameSnapshot the same with "renamed" and "missing". Restoring one is a new undo
    // step.
    static constexpr int maximumSnapshots = 100;
    QList<CatalogSnapshot> snapshots() const;
    QString saveSnapshot(const QString &name);
    QString renameSnapshot(int index, const QString &name);
    bool restoreSnapshot(int index);
    bool deleteSnapshot(int index);
    void reset();
    void rotate(bool clockwise);
    // The crop as fractions of the photo after rotation, with its locked aspect (empty for free) and
    // the geometry the crop tool chose, as one undo step. The crop is kept inside the warped photo.
    void applyCrop(const QRectF &rect, QSize aspect = {}, std::optional<Geometry> geometry = std::nullopt);

    // Copy and paste settings (issue #15). Copy keeps the open photo's recipe for the session, across
    // catalogs. Paste applies the fields of these groups (editfields::groups) to the photos with these keys,
    // as one step in each one's history, saved; it returns how many changed, or -1 when it can't paste
    // (nothing copied, no group, or a catalog transfer). A paste that changed something remembers what
    // it did, replacing the last, for undoPaste.
    bool copySettings();
    bool hasCopiedSettings() const { return m_copied.has_value(); }
    // Develops the selected camera RAW through the stored profile with id (issue #144), or through
    // LibRaw's own matrix for an empty id, as an undoable step. False, changing nothing, for a photo
    // that isn't a RAW or isn't ready, or an id the store doesn't hold.
    bool setCameraProfile(const QString &id);
    // Chooses the look (issue #144, slice 4) the selected photo develops through: a look store id
    // and the name the store lists it by, or empty for none, as one undo step, keeping the amount.
    // False, changing nothing, during a transfer, before the source is ready, or for an id the store
    // doesn't hold.
    bool setLook(const QString &id, const QString &name);
    // Applies a lens profile to the selected photo, or none for an empty one (issue #18, slice 3).
    bool setLensProfile(const Adjustments::LensProfileChoice &choice);
    // Sets the look's amount, 1 to 100; consecutive calls are one gesture, like a slider drag, until
    // finishAdjustment. False, changing nothing, with no look or an amount out of range.
    bool setLookAmount(int amount);
    int pasteSettings(const QStringList &keys, const QStringList &groups);
    // The same for any source edits, from a photo of sourceSize: an edit preset (issue #15). It is the
    // last paste for undoPaste too.
    // A camera profile (issue #144) goes only onto camera RAWs from the camera it was made for: a
    // DCP's own camera, else sourceCamera, the camera of the photo it was copied from. Other targets
    // keep theirs and are counted in lastPasteProfileSkipped().
    int applySettings(const QStringList &keys, const Adjustments &source, QSize sourceSize, const QStringList &groups,
                      const QString &sourceCamera = {});
    // The photos the last paste or preset left with their own camera profile, being from another
    // camera, not a RAW, or offline.
    int lastPasteProfileSkipped() const { return m_lastPasteProfileSkipped; }
    // The photos the last paste left without the copied lens profile (issue #18, slice 3): it is
    // pasted only onto photos whose own lens matches the same profile, evaluated at their own focal
    // length and aperture, and these didn't (another lens, no focal length, or EXIF not read yet).
    int lastPasteLensProfileSkipped() const { return m_lastPasteLensProfileSkipped; }
    // Photos the masks weren't pasted onto because the copied photo, or the photo itself, has masks
    // from a newer Photo Lab (issue #22), which stay where they are.
    int lastPasteMasksSkipped() const { return m_lastPasteMasksSkipped; }
    // Likewise for heal and clone spots from a newer Photo Lab (issue #24).
    int lastPasteRetouchSkipped() const { return m_lastPasteRetouchSkipped; }
    // The lens profile as evaluated for a photo, from its cached EXIF, when its lens matches the same
    // profile (maker, model, and calibration crop factor), with that photo's own setting and the
    // profile's numbers there; nullopt otherwise.
    static std::optional<Adjustments::LensProfileChoice> lensProfileFor(const std::optional<SourceMetadataRecord> &exif,
                                                                     const Adjustments::LensProfileChoice &profile);
    // The open photo's edits and full size, for saving a preset; nullopt without one.
    std::optional<std::pair<Adjustments, QSize>> currentSettings() const;
    // How many photos the last paste changed, whatever happened to them since, or 0 when there's no
    // paste to undo.
    int pastedCount() const { return int(m_lastPaste.size()); }
    // Steps every photo of the last paste back, as one operation, if its edits are still exactly what
    // the paste left; the others are skipped. Returns {reverted, skipped}.
    QPair<int, int> undoPaste();

    // Masks (issue #22) on the open photo. Adding, removing, renaming, inverting, and resetting one are
    // undo steps; consecutive changes to one mask's local control, feather, or handle are one gesture,
    // like a slider drag, until finishAdjustment. Each is false (or -1), changing nothing, without an
    // editable photo or for a bad index or value.
    // One map per mask: id, name, kind ("linear", "radial", "brush", "luminance", "color",
    // "subject", "sky", or "people"), invert, feather, strokes (a brush's count), low, high, lowSmoothness,
    // highSmoothness, amount, samples (a color mask's, each with l, a, b, and the color it shows as),
    // and local (the local controls in Mask::Local order); the kind to samples are its first part's.
    // parts lists every part (slice 4) with its kind to samples, mode ("add", "subtract", or
    // "intersect"), and invert.
    QVariantList masks() const;
    // Whether the open photo's catalog record held masks from a newer Photo Lab, read as none.
    bool masksUnknown() const;
    // Adds a linear (0), radial (1), brush (2), luminance (3), or color (4) mask, a gradient placed on
    // the photo as shown, a brush with no strokes yet, a color range with no samples yet; returns its
    // index.
    int addMask(int kind);
    bool removeMask(int index);
    bool renameMask(int index, const QString &name);
    bool setMaskInvert(int index, bool invert);
    bool resetMask(int index);
    bool setMaskLocal(int index, int local, int value);
    // A part's settings (slice 4): part is the mask's part, 0 its first, as masks() lists them.
    bool setMaskFeather(int index, int feather, int part = 0);
    // The mask's handles and outlines on the photo as shown (turned, flipped, straightened, tilted,
    // and cropped), as fractions of it: {"handles": [points], "outlines": [[points], ...]}. A linear
    // mask's handles are its start, end, and middle; a radial mask's its center, the end of its first
    // radius, and the end of its second. A point no point of the photo is shown at is left out.
    QVariantMap maskShape(int index, int part = 0) const;
    // Moves a handle to (x, y), as fractions of the photo as shown.
    bool moveMaskHandle(int index, int handle, double x, double y, int part = 0);
    // The mask's weight over the preview, turned and cropped as it is: red, up to half opacity. GUI
    // thread only, like clippingImage: it fills a cache. Within NoWait it is made on a worker (see
    // detailSpotView).
    QImage maskOverlay(int index) const;
    // Lens blur (issue #25) on the open photo: {"present", "amount", "focus", "range", "transition"},
    // present false (and the defaults) before a depth map is made.
    QVariantMap lensBlur() const;
    // Keeps map (made by model, with its SHA-256) as the photo's depth map, an undo step; the
    // settings stay as they were, or start at their defaults, and the Focus and Blur brush strokes
    // are cleared. False when refused.
    bool setLensBlurMap(const QImage &map, const QString &model, const QString &modelSha256);
    // Sets field (0 Amount, 1 Focus, 2 Range, 3 Transition) to value, 0 to 100; consecutive calls
    // for one field are one gesture, like a slider drag, until finishAdjustment. False without a map.
    bool setLensBlur(int field, int value);
    // The depth shown at (x, y), as fractions of the photo as shown, as a Focus value (100 nearest),
    // or -1 off the photo or without a map.
    int depthAt(double x, double y) const;
    // Focuses at (x, y) (depthAt), an undo step; false when refused.
    bool focusAt(double x, double y);
    // Takes the depth map away (an undo step), and with it the blur.
    bool removeLensBlur();
    // Lens blur's brushes (slice 2): a stroke of brush 0 (Focus) or 1 (Blur) at (x, y), fractions of
    // the photo as shown, its size a radius in half diagonals, as a brush mask's. One undo step,
    // begun here and taken on by extendDepthStroke (a point at least a quarter of the brush's width
    // from the last) until finishAdjustment, which develops the photo once: while it is painted, the
    // stroke is in the edit but not developed, and the view draws it. Each returns 0; 1 when the
    // brushes hold their most (status 34), which ends the stroke; -1 when refused; and
    // extendDepthStroke 2 when the point is passed over (too near the last, or off the photo).
    int beginDepthStroke(int brush, double x, double y, double size, int feather, int flow, bool erase);
    int extendDepthStroke(double x, double y);
    // Whether a depth stroke is being painted (tests).
    bool paintingDepth() const { return m_depthStroke >= 0; }
    // The depth map over the preview, turned and cropped as it is: near white, far black, the depths
    // kept sharp tinted green. GUI thread only: it fills a cache.
    QImage depthView() const;
    // Lets the depth view's image go, when Visualize depth is off; and whether it is held (tests).
    void releaseDepthView() {
        m_depthView = {};
        m_depthViewRevision = -1;
    }
    bool depthViewHeld() const { return !m_depthView.isNull(); }
    // Brush strokes (slice 2), at (x, y) as fractions of the photo as shown, the brush's size its
    // radius in half diagonals of the photo. A stroke is one undo step, shown as it is painted:
    // beginBrushStroke starts it and extendBrushStroke takes it on, keeping a point only a quarter of
    // the brush's width from the last, until finishAdjustment ends it. Each returns 0, or 1 when the
    // photo's strokes hold Mask::MaxBrushPoints, which ends the stroke and reports status 29, or -1
    // when refused.
    int beginBrushStroke(int index, double x, double y, double size, int feather, int flow, bool erase,
                         int part = 0);
    // Range masks (slice 3). A luminance mask's low (0), high (1), low smoothness (2), or high
    // smoothness (3), 0 to 100 with low at most high, and a color mask's amount, each a gesture.
    bool setMaskRange(int index, int field, int value, int part = 0);
    bool setMaskAmount(int index, int amount, int part = 0);
    // Samples the photo as develop weighs it (without masks) at (x, y), as fractions of the photo as
    // shown, averaged over a few preview pixels: the color mask's only sample, or with add one more.
    // One undo step. 0 sampled, 1 the mask holds Mask::MaxColorSamples already, -1 refused (no such
    // color mask, or no point of the photo there).
    int sampleMaskColor(int index, double x, double y, bool add, int part = 0);
    // A click's color sample, as the Masks tab takes it (issue #273): as sampleMaskColor, but when
    // maskBase isn't kept for the photo as it is now, nothing is developed or waited for here: it is
    // made on a worker, 2 is returned, and the sample is taken, as sampleMaskColor takes it, once the
    // base is kept. It is dropped if the photo or its edits (the mask, its parts, or what the base
    // develops) change meanwhile; a later click replaces it.
    int pickMaskColor(int index, double x, double y, bool add, int part = 0);
    // A look or camera profile was added to its store or taken out of it: what maskBase kept, or a
    // worker is making, may have been developed through the file as it was, so it is made again: at
    // once when a range overlay or a color sample waits for it, as no refresh may follow to ask again.
    void storeChanged();
    bool removeMaskSample(int index, int sample, int part = 0);
    // Combining (slice 4): adds a part of a kind, as addMask's, added (0), subtracted (1), or
    // intersected (2) after the mask's parts; returns its part, or -1 when refused (the mask holds
    // Mask::MaxParts). Removing a part (not the mask's last; the next becomes the first, added) and
    // inverting one are undo steps.
    int addMaskPart(int index, int kind, int mode);
    // Automatic selections (issue #23): a coverage map the model made of select ("subject",
    // "sky", or "people"), as a new mask named "Subject n", "Sky n", "People n", or, inverted,
    // "Background n" (index -1), or a
    // part of mask index, added, subtracted, or intersected as mode; invert inverts the new mask, or
    // the new part before it combines. One undo step. Returns the mask's index, or -1 when refused (not editable, no room, a
    // newer Photo Lab's masks, the photo's Mask::MaxAutoParts maps already, or an invalid selection,
    // map, or model).
    int addAutoMask(int index, int mode, const QImage &coverage, const QString &select, bool invert,
                    const QString &model, const QString &modelSha256, const QRectF &box = {});
    // A box drawn on the photo as shown (left, top, right, bottom as fractions of it), as the box
    // around it on the unturned photo, in fractions of that, within the photo; empty when it isn't
    // on the photo (Select object, issue #23 slice 4).
    QRectF objectBox(double left, double top, double right, double bottom) const;
    // What a selection runs on: the open photo developed without masks at the preview's size,
    // unturned, as range masks weigh it.
    QImage autoMaskInput() const;
    bool removeMaskPart(int index, int part);
    bool setMaskPartInvert(int index, int part, bool invert);
    int extendBrushStroke(double x, double y);
    // The brush's outline at (x, y) on the photo as shown, through its turns, geometry, and crop, as
    // fractions of it; empty where no point of the photo is shown.
    QVariantList brushOutline(double x, double y, double size) const;

    // Heal and clone spots (issue #24) on the open photo, in the order develop applies them. Adding,
    // removing, and changing a spot's type are undo steps; consecutive moves of one spot's target or
    // source, and changes to its size, feather, or opacity, are one gesture each, like a slider drag,
    // until finishAdjustment. Each is false (or -1), changing nothing, without an editable photo, for a
    // bad index or value, or when the photo has spots from a newer Photo Lab.
    // One map per spot: type ("heal" or "clone"), size (half diagonals), feather, and opacity; or for
    // the eye types (slice 3) type ("redeye" or "peteye"), size, pupil, and darken or catchlight.
    QVariantList spots() const;
    // Whether the open photo has spots from a newer Photo Lab, kept as they are and read as none.
    bool retouchUnknown() const;
    // Each spot on the photo as shown (turned, flipped, straightened, tilted, and cropped), as
    // fractions of it: target and source, its circle's centers (null where nothing of the photo is
    // shown; the source where develop takes it from), and outline and sourceOutline, the circles; and
    // type, as in spots. An eye spot has no source or sourceOutline, and has pupilOutline.
    QVariantList spotShapes() const;
    // Places a heal (0) or clone (1) spot of size half diagonals, feather, and opacity at (x, y), as
    // fractions of the photo as shown, its source the best match nearby (retouch::findSource) on the photo developed without
    // retouching at the preview's size; or a red eye (2) with pupil and darken, or a pet eye (3) with
    // pupil and catchlight, which have no source. Returns its index, or -1; at Adjustments::MaxSpots
    // spots (of every type), -1 and status 32.
    int addSpot(double x, double y, double size, int type, int feather = 50, int opacity = 100, int pupil = 80,
                int darken = 50, bool catchlight = false);
    bool removeSpot(int index);
    // Moves the spot's target, or with source its source, to (x, y) as fractions of the photo as shown,
    // kept on the photo.
    bool moveSpot(int index, bool source, double x, double y);
    bool setSpotSize(int index, double size);
    bool setSpotFeather(int index, int feather);
    bool setSpotOpacity(int index, int opacity);
    // Heal and clone become each other, and red eye and pet eye each other; nothing else.
    bool setSpotType(int index, int type);
    // An eye spot's pupil, a red eye's darken (gestures), and a pet eye's catchlight (a step).
    bool setSpotPupil(int index, int pupil);
    bool setSpotDarken(int index, int darken);
    bool setSpotCatchlight(int index, bool catchlight);

    // Exports the selected photo to url, embedding its metadata as options ask.
    void exportPhoto(const QUrl &url, const ExportOptions &options = {});
    // Asks the picker for a destination, then exports with options.
    void exportCurrent(const ExportOptions &options = {});
    // The picker's answer to exportCurrent; refused with status 6 if the selection changed since.
    void exportSelected(const QUrl &url);

signals:
    void changed();
    void detailChanged();
    void compareChanged();
    // A drag started or finished.
    void activeControlChanged();
    // The crop tool's preview changed with the geometry being tried.
    void cropPreviewChanged();
    void statusChanged(int status);
    // A render of the preview finished and is shown (see preview()), or previewReady changed without one.
    void previewChanged();
    // An overlay made on a worker is kept (overlayRevision).
    void overlayChanged();

private:
    // historyChanges for the history it was worked out from, kept while that history stays the same.
    mutable QString m_changesPhoto;
    mutable QList<Adjustments> m_changesHistory;
    mutable QList<QStringList> m_changes;
    // Saves the open photo's snapshots with its edits.
    void queueSnapshots();
    bool editable() const;
    void push(const Adjustments &edits, bool rebuildBase = true);
    void queueCurrentEdit();
    void updateDetail();
    void loadDetail();
    // The photo and mode a 1:1 image is for; empty at Fit or with no photo.
    QString detailKey() const;
    // The edits that place the pixels of the 1:1 edited image (all default otherwise).
    Adjustments detailFrame() const;
    // The edits that place a photo's pixels in an image of it (turns, geometry, crop, and lens), the
    // rest default.
    static Adjustments frameOf(const Adjustments &edits);
    // frameOf without the lens: what previewReady compares.
    static Adjustments layoutOf(const Adjustments &edits);
    void loadCompare();

    PhotoLibrary &m_library;
    CatalogSession &m_catalog;
    const OfflineOriginals &m_originals;
    FilePicker *m_picker = nullptr;
    enum DetailMode { Fit, OriginalPixels, EditedPixels };
    DetailMode m_detailMode = Fit;
    QImage m_detailImage;
    int m_detailGeneration = 0;
    int m_detailRevision = 0;
    QString m_detailShownKey;
    Adjustments m_detailShownFrame;
    int m_detailShownGeneration = -1;
    bool m_loadingDetail = false;
    bool m_detailFailed = false;
    QStringList m_compareKeys;
    QList<QImage> m_comparePreviews;
    int m_compareGeneration = 0;
    bool m_compareLoading = false;
    bool m_compareWorkerActive = false;
    QImage m_preview;
    QImage m_fullPreview;
    // Developed and turned a quarter at a time, before the geometry: the crop tool tries
    // geometry on it without developing again.
    QImage m_basePreview;
    std::optional<Geometry> m_pendingGeometry;
    QString m_pendingFor;
    QImage m_pendingPreview;
    int m_cropRevision = 0;
    void updatePendingPreview();
    // The preview's render (issue #244): what it is made from, and what it makes.
    struct RenderInput {
        int id = 0;
        QImage developed;
        Adjustments edits;
        QSize size;
        bool rebuildBase = true;
        // Reused when the base isn't rebuilt.
        QImage base, full;
    };
    struct RenderOutput {
        int id = 0;
        qint64 source = 0;
        Adjustments frame;
        QImage base, full, preview;
        ScopeReading scopes;
        QVariantList histogram;
        // A look not read yet was left out (see DeferLookReads).
        bool lookDeferred = false;
    };
    static RenderOutput render(const RenderInput &input);
    // Starts the render, or queues it behind the one under way.
    void startRender(RenderInput input);
    // Shows a finished render, unless a later refresh made it stale.
    void showRender(const RenderOutput &output, bool deferSignal);
    QFutureWatcher<RenderOutput> *m_render = nullptr;
    int m_renderRunning = 0;
    std::optional<RenderInput> m_renderQueued;
    // Ids of the latest render asked for and the last one shown.
    int m_renderWanted = 0;
    int m_renderShown = 0;
    // The cacheKey of the decoded preview the render shown was made from.
    qint64 m_shownSource = 0;
    // The layout (layoutOf) of the edits the render shown was made with.
    Adjustments m_shownFrame;
    // previewReady as last notified with previewChanged.
    bool m_previewReadyNotified = false;
    int m_editRevision = 0;
    // Whether a render asked for since the last one shown rebuilds the base.
    bool m_rebuildWanted = false;
    mutable int m_noWait = 0;
    QVariantList m_histogram;
    ScopeReading m_scopes;
    mutable QImage m_clipping;
    mutable int m_clippingRevision = -1;
    struct SpotViewCache {
        QImage image;
        int revision = -1;
        int threshold = -1;
    };
    mutable SpotViewCache m_spotView, m_detailSpotView;
    // The 1:1 spot view made on a worker (issue #273), one at a time, and the one the views asked for
    // last, by detail revision and threshold: made after the one under way, unless its image has gone.
    mutable QFutureWatcher<QImage> *m_detailSpotWorker = nullptr;
    mutable std::optional<std::pair<int, int>> m_detailSpotWanted;
    void startDetailSpotView() const;
    mutable int m_overlayRevision = 0;
    int m_revision = 0;
    int m_exportSelection = -1;
    ExportOptions m_exportOptions;
    // The selected original as the editor shows it, rotated and cropped, before any adjustment.
    QImage shownOriginal() const;
    int m_activeControl = -1;
    // The history before the active gesture pushed its step, put back if the gesture changes nothing.
    // Empty while it has pushed none: a curve's edits the current step in place until it bends it.
    std::optional<CatalogHistory> m_beforeGesture;
    std::optional<std::pair<Adjustments, QSize>> m_copied;
    struct Pasted {
        QString id;
        int step;  // The history step the paste added.
        Adjustments edits;
    };
    QList<Pasted> m_lastPaste;
    int m_lastPasteProfileSkipped = 0;
    int m_lastPasteLensProfileSkipped = 0;
    int m_lastPasteMasksSkipped = 0;
    int m_lastPasteRetouchSkipped = 0;
    // The camera of the photo the settings were copied from, for pasting its camera profile.
    QString m_copiedCamera;
    // Masks: the gesture id of a mask's field, and a change to the open photo's masks as one step or
    // gesture.
    static int maskGesture(int index, int field, int part = 0);
    // The brush mask whose stroke is being painted, or -1, and its part painted.
    int m_brushMask = -1;
    int m_brushPart = 0;
    // A new part of a kind, a gradient placed on the photo as shown.
    Adjustments::MaskComponent newComponent(int kind) const;
    // A mask left with one part takes its invert (Mask::foldSinglePart).
    bool changeMasks(std::vector<Adjustments::Mask> masks, int gesture = -1);
    // The open photo developed without masks at the preview's size, unturned: what range masks weigh.
    // Kept for the photo as it is (issue #273); otherwise the worker making it is waited for, or, when
    // none is, it is developed here.
    QImage maskBase() const;
    // What maskBase develops: the decoded preview and the edits without masks, lens blur, or geometry,
    // with the stores' generation (storeChanged) they were developed in.
    struct MaskBaseInput {
        QImage developed;
        Adjustments without;
        int generation = 0;
    };
    MaskBaseInput maskBaseInput() const;
    static bool sameMaskBaseInput(const MaskBaseInput &a, const MaskBaseInput &b) {
        return a.developed.cacheKey() == b.developed.cacheKey() && a.without == b.without &&
               a.generation == b.generation;
    }
    // A maskBase made for an input. One made without a look not read yet (DeferLookReads) is kept only
    // until the next render, which follows the look's read, is shown: deferredAt is that revision.
    struct MaskBase {
        qint64 source = 0;
        Adjustments without;
        int generation = 0;
        QImage image;
        bool lookDeferred = false;
        int deferredAt = -1;
    };
    // Any thread.
    static MaskBase developMaskBase(const MaskBaseInput &input);
    // Whether base was made from input, whatever revision it was made in.
    static bool maskBaseMadeFrom(const MaskBase &base, const MaskBaseInput &input) {
        return !input.developed.isNull() && !base.image.isNull() && base.source == input.developed.cacheKey() &&
               base.without == input.without && base.generation == input.generation;
    }
    bool maskBaseCurrent(const MaskBase &base, const MaskBaseInput &input) const;
    // Keeps base, made from what the revision startedAt showed, if it is current; false otherwise.
    bool keepMaskBase(MaskBase base, int startedAt) const;
    // Starts maskBase on a worker unless it is kept, or after the one under way.
    void startMaskBase() const;
    mutable MaskBase m_maskBase;
    mutable QFutureWatcher<MaskBase> *m_maskBaseWorker = nullptr;
    mutable MaskBaseInput m_maskBaseRunning;
    mutable int m_maskBaseStartedAt = -1;
    mutable bool m_maskBaseWanted = false;
    int m_storeGeneration = 0;
    // A click's color sample waiting for maskBase (pickMaskColor), with the photo and edits it was
    // taken on; takePendingMaskSample takes it once the base is kept, or drops it if they changed.
    struct PendingMaskSample {
        QString photo;
        Adjustments edits;
        int index = -1;
        double x = 0, y = 0;
        bool add = false;
        int part = 0;
    };
    std::optional<PendingMaskSample> m_pendingMaskSample;
    // Drops the sample waiting if the open photo or its edits are no longer those it was taken on,
    // so an undo and redo, or a switch away and back, never takes an old click later.
    void dropStaleMaskSample();
    void takePendingMaskSample();
    int takeMaskColor(int index, double x, double y, bool add, int part, bool wait);
    // Where the overlay held lies (photo, mask, and frame): it stays shown while the next one for the
    // same place waits for its maskBase.
    struct MaskOverlayPlace {
        QString photo;
        int index = -1;
        Adjustments frame;
        bool operator==(const MaskOverlayPlace &other) const {
            return photo == other.photo && index == other.index && frame == other.frame;
        }
    };
    mutable MaskOverlayPlace m_maskOverlayPlace;
    // A view's ask for a range overlay found its maskBase not kept: the next base kept tells it
    // (overlayChanged), whether a worker or maskBase() on the GUI thread kept it.
    mutable bool m_maskOverlayWaiting = false;
    mutable QImage m_maskOverlay;
    // Retouching: the gesture id of a spot's field, after the masks', and a change to the open
    // photo's spots as one step or gesture.
    static int retouchGesture(int index, int field);
    bool changeSpots(std::vector<Adjustments::Spot> spots, int gesture = -1);
    // The open photo developed without spots and masks at the preview's size, unturned: where a new
    // spot's source is looked for.
    QImage retouchBase() const;
    mutable int m_maskOverlayRevision = -1;
    mutable QImage m_depthView;
    // The brush of the depth stroke being painted, or -1; it is developed when it ends.
    int m_depthStroke = -1;
    mutable int m_depthViewRevision = -1;
    // A change to the open photo's lens blur, as one step or, with gesture, one gesture.
    bool changeLensBlur(const Adjustments::LensBlur &blur, int gesture = -1);
    mutable int m_maskOverlayIndex = -1;
    // Reads choice's table on a worker, then develops the open photo again if it still has it.
    void readLook(const Adjustments::LookChoice &choice);
    QString m_readingLook;
};
