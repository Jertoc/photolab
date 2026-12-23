#pragma once

// Helpers shared by the test executables.

#include <QByteArray>
#include <QFile>
#include <QRectF>
#include <array>
#include <QImage>
#include <QJsonObject>
#include <QMap>
#include <QSignalSpy>
#include <QString>
#include <QStringList>
#include <QVariantMap>
#include <QUrl>

#include "editor/filepicker.h"
#include "editor/photolistmodel.h"

class QQuickItem;

namespace photolab_test {

// Starts a sidecar write on target (a Backend or MetadataController) and waits for its result:
// "" when written, else why not. A write that didn't start returns its refusal.
template <typename Target>
QString finishSidecarWrite(Target &target, const QString &photo = {}, bool overwrite = false) {
    QSignalSpy finished(&target, &Target::sidecarWriteFinished);
    const QString started = overwrite ? target.overwriteSidecar(photo) : target.writeSidecar(photo);
    if (started != QStringLiteral("started"))
        return started;
    if (finished.isEmpty() && !finished.wait(10000))
        return QStringLiteral("timeout");
    return finished.first().at(1).toString();
}

class CatalogTestPicker : public FilePicker {
public:
    void openPhotos() override {}
    void openImportFolder() override {}
    void openReplacementPhoto() override { ++replacementRequests; }
    int replacementRequests = 0;
    void openImportDestination() override { ++destinationRequests; }
    int destinationRequests = 0;
    void exportPhoto(const QUrl &suggestion) override {
        ++exportRequests;
        lastExportSuggestion = suggestion;
    }
    int exportRequests = 0;
    QUrl lastExportSuggestion;
    void openExportFolder() override { ++exportFolderRequests; }
    int exportFolderRequests = 0;
    void saveCatalogBackup(const QUrl &) override {}
    void openCatalogBackup() override {}
    void saveNewCatalog(const QUrl &suggestion) override {
        ++newCatalogRequests;
        lastNewCatalogSuggestion = suggestion;
    }
    int newCatalogRequests = 0;
    QUrl lastNewCatalogSuggestion;
    void openExistingCatalog() override { ++openCatalogRequests; }
    int openCatalogRequests = 0;
    void openBackupFolder() override { ++backupFolderRequests; }
    int backupFolderRequests = 0;
    void saveEditPreset(const QUrl &suggestion) override {
        ++presetExportRequests;
        lastPresetSuggestion = suggestion;
    }
    int presetExportRequests = 0;
    QUrl lastPresetSuggestion;
    void openEditPreset() override { ++presetImportRequests; }
    int presetImportRequests = 0;
    void openCameraProfile() override { ++cameraProfileRequests; }
    int cameraProfileRequests = 0;
    void openLook() override { ++lookRequests; }
    int lookRequests = 0;
    void openMaskModel() override { ++maskModelRequests; }
    int maskModelRequests = 0;
    void openWatchFolder() override { ++watchFolderRequests; }
    int watchFolderRequests = 0;
};

// Points XDG_CONFIG_HOME at a folder of the test's own for its lifetime (issue #243), so the catalog
// settings it reads and writes are never the user's or another test's. Restores it on destruction.
class ConfigHome {
public:
    explicit ConfigHome(const QString &path)
        : m_had(qEnvironmentVariableIsSet("XDG_CONFIG_HOME")), m_previous(qgetenv("XDG_CONFIG_HOME")) {
        qputenv("XDG_CONFIG_HOME", QFile::encodeName(path));
    }
    ~ConfigHome() { m_had ? qputenv("XDG_CONFIG_HOME", m_previous) : qunsetenv("XDG_CONFIG_HOME"); }
    ConfigHome(const ConfigHome &) = delete;
    ConfigHome &operator=(const ConfigHome &) = delete;

private:
    bool m_had;
    QByteArray m_previous;
};

// Points HOME and XDG_DATA_HOME at folders inside root for its lifetime (issue #232), so the desktop
// trash is root/home/data/Trash, on the same filesystem as the test's photos, and a test never
// touches the user's own trash or home. Restores both on destruction.
class TrashEnvironment {
public:
    explicit TrashEnvironment(const QString &root);
    ~TrashEnvironment();
    TrashEnvironment(const TrashEnvironment &) = delete;
    TrashEnvironment &operator=(const TrashEnvironment &) = delete;
    // The trash folder, holding files/ and info/.
    QString trash() const { return m_trash; }
    // The files in the trash's files/ folder, by name.
    QStringList trashedFiles() const;
    // The Path= of the trash's info file for a trashed file name, percent-decoded; empty if none.
    QString trashedPath(const QString &name) const;

private:
    QByteArray m_home, m_data;
    bool m_hadHome = false, m_hadData = false;
    QString m_trash;
};
// Asks to move the photos with keys to the trash and confirms it at once. Returns an empty string when it started,
// or why not.
template <typename Backend>
QString startTrash(Backend &backend, const QStringList &keys) {
    QVariantMap plan = backend.deletePlan(keys);
    plan.insert("keys", keys); // A refused plan has none; it must be refused again.
    const QVariantMap next = backend.deletePhotos(plan);
    const QString error = next.value("error").toString();
    return error.isEmpty() ? next.value("notice").toString() : error;
}
// A file's bytes and its modification time in nanoseconds, for checking that it wasn't touched.
struct FileState {
    QByteArray bytes;
    qint64 mtimeNs = -1;
    bool operator==(const FileState &other) const { return bytes == other.bytes && mtimeNs == other.mtimeNs; }
};
FileState fileState(const QString &path);

bool write(const QString &path, const QByteArray &contents);
// The first value of a baseline JPEG's first 8-bit quantization table (its luminance DC step), or -1.
// libjpeg scales it from 16 by the quality: 2 at quality 95, 13 at 60, 16 at 50.
int jpegLuminanceDc(const QByteArray &jpeg);
// A TIFF structure as a PNG eXIf chunk holds it: IFD0 with one Orientation entry (SHORT, one value),
// little-endian ("II") or big-endian ("MM"). type and count change the entry, for malformed cases.
QByteArray exifOrientation(int orientation, bool littleEndian = false, int type = 3, int count = 1);
// image saved as PNG at path, with an eXIf chunk holding tiff after IHDR, or before IEND when late.
bool writePngWithExif(const QImage &image, const QString &path, const QByteArray &tiff, bool late = false);
// A TIFF as libtiff, not Qt, decodes it: its first directory's layout and pixels.
struct TiffRead {
    bool ok = false;
    QSize size;
    int bitsPerSample = 0;
    int samplesPerPixel = 0;
    int photometric = -1;
    int compression = -1;
    // Whether it carries a DNG version tag, as a raw or RAW-preserving DNG would.
    bool dng = false;
    int directories = 0;
    QByteArray iccProfile;
    // Opaque RGB, top row first.
    QImage pixels;
};
TiffRead readTiffWithLibtiff(const QString &path);
// An AVIF or JPEG XL as its own library (libavif, libjxl) decodes it, not Photo Lab's import: the
// stored 8-bit samples as RGBA, unconverted, whether it has alpha, and its ICC profile.
struct ModernRead {
    bool ok = false;
    bool alpha = false;
    int depth = 0;
    QByteArray iccProfile;
    // Format_RGBA8888, the samples as stored; opaque when the file has no alpha.
    QImage pixels;
};
ModernRead readAvifWithLibavif(const QString &path);
ModernRead readJxlWithLibjxl(const QString &path);
// A synthetic camera DNG to stand in for a RAW original: a 2 x 2 Bayer mosaic (pattern of CFA
// colors 0 red, 1 green, 2 blue, row by row), or, when linear, three samples a pixel (no mosaic).
// Each sample is black + (x * 37 + y * 91) % 4000; white is 4095.
struct SyntheticDng {
    int width = 64;
    int height = 48;
    quint16 orientation = 1;
    std::array<quint8, 4> pattern{0, 1, 1, 2};
    // One level, or a level per position of the pattern when they differ.
    std::array<float, 4> black{64, 64, 64, 64};
    bool linear = false;
    // When set, a black level table of blackRows x blackColumns (row by row) in place of black.
    int blackRows = 0, blackColumns = 0;
    QList<float> blackTable;
    // Pixels on each side outside the ActiveArea.
    int margin = 0;
    // Its UniqueCameraModel; Make and Model stay "Testmaker" and "Bayer 1".
    QByteArray camera = "Testmaker Bayer 1";
    // When set (width x height, inside the margins), the linear camera RGB each pixel samples, full
    // scale (65535) for 4000 above black, in place of the usual ramp: a Bayer pixel takes its CFA
    // color's channel.
    QImage scene;
    // When set, an embedded preview as the camera would write one (issue #244): a reduced-resolution
    // IFD of 8-bit RGB after the RAW's, stored as the RAW is oriented (orientation applies to both).
    QImage preview;
};
bool writeSyntheticDng(const QString &path, const SyntheticDng &dng = {});

// Calibration (issue #237): a color chart of sixteen patches, eight a row, side pixels each: seven
// grays from light to dark, then red, green, and blue, then yellow, magenta, cyan, orange, skin, and
// purple, as sRGB values.
inline constexpr int calibrationGrays = 7;
inline constexpr int calibrationRed = 7;  // Green and blue follow.
QList<QRgb> calibrationPatches();
QImage calibrationChart(int side = 16);
// The same chart as linear camera RGB for writeSyntheticDng's camera (its color matrix and as-shot
// neutral of (0.5, 1, 0.7)), so a RAW of it develops to about the chart's colors, its grays gray.
QImage calibrationCameraChart(int side = 16);
// The mean color, 0 to 255 a channel, of the middle half of a patch of the chart, at any size.
std::array<double, 3> chartPatch(const QImage &image, int index);
// Why calibrated, the chart developed with control set to value, doesn't show what that control does
// against base, the chart developed without it; empty when it does. The grays may move at most
// grayTolerance of 255 in any channel (Shadows tint isn't checked for that); the control's primary's
// patch must move its hue (by at least 3 degrees at +-100) or saturation (1 less the mean of the
// other channels over the largest, by at least 0.03 at +-100; both in proportion below) the control's
// way, and further than the other two primaries'
// patches move.
QString calibrationMoves(const QImage &base, const QImage &calibrated, int control, int value,
                         double grayTolerance = 1.0);
// A DNG camera profile (DCP) built tag by tag: each tag's type (TIFF numbering) and its values,
// written as that type, rationals as value / 10000. Tags are written in increasing order, values over
// four bytes after the directory.
struct DcpTag {
    quint16 type = 0;
    QList<double> values;  // Numbers; for ASCII (type 2), use text
    QByteArray text;
};
QByteArray syntheticDcp(const QMap<quint16, DcpTag> &tags, bool bigEndian = false);
// A DNG as LibRaw unpacks it and libtiff reads its tags.
struct DngRead {
    bool ok = false;
    QSize visible;               // LibRaw's width and height, before its flip
    int flip = 0;                // LibRaw's flip
    int colors = 0;
    unsigned filters = 0;
    QString pattern;             // COLOR() of the first 2 x 2, e.g. "0112"
    std::array<int, 4> black{};  // The effective black per position of that 2 x 2
    unsigned maximum = 0;
    std::array<float, 3> camMul{};
    std::array<float, 9> matrix{};  // XYZ to camera, as cam_xyz
    QList<quint16> visibleSamples;  // Row by row over the visible area
    quint16 orientation = 0;
    QRectF defaultCrop;             // From DefaultCropOrigin and DefaultCropSize
    QByteArray xmp;
    QString software;
};
DngRead readDng(const QString &path);
int lines(const QString &path);
QQuickItem *item(QQuickItem *from, const QString &name);
// Scrolls each Flickable (a ScrollView's too) that holds item so that item is in its view, as a
// person would before clicking it; returns true. The panels are taller than a test's window with
// some fonts (CI's DejaVu), so a control near the bottom can be out of the window.
bool scrollIntoView(QQuickItem *item);
// An item's bounds in its window.
QRectF sceneRect(const QQuickItem *item);
// Whether crop mode has been laid out: the photo beside the crop tools, which took the adjustments'
// place (issue #173). Until the next polish after they show they can sit over the photo and take a
// press meant for it; a frame always comes first for a person. Nothing may wait to be polished: a
// crop opened again, before that polish, shows the tools where the last crop laid them out, clear
// of a photo still laid out for editing, and a drag there misses.
bool cropLaidOut(QQuickItem *root);
// The key (photoKey) of the first library photo of this file, or empty.
QString photoKey(const PhotoListModel *model, const QString &path);
// Model entries for photos without a catalog, whose keys are their paths.
QList<PhotoListModel::Entry> entries(const QStringList &paths);
QString fakeHyprctl(const QString &directory);

// A tiny ONNX model (issue #23), written as protobuf here rather than committed: input "input_image"
// float [1, 3, side, side], output "output_image". Brightness gives [1, 1, side, side], the mean of
// the three channels; WrongShape gives the input back, [1, 3, side, side]; NotANumber the mean of
// each channel's square root, NaN for a negative input; Slow brightness after `steps` Sin and Asin
// pairs, slow enough to cancel midway.
enum class TestModel { Brightness, WrongShape, NotANumber, Slow };
QByteArray onnxModel(TestModel kind, int side, int steps = 0);
// A pair with MobileSAM's interface (Select object): the encoder makes every value of its
// 1x256x64x64 embedding the photo's mean; the decoder's map is a logit of 10 inside the box (its
// corners, in the 1024 frame, as SAM's long side) and -10 outside, at orig_im_size, plus offset.
// With steps, the encoder first runs that many sines and arcsines over the photo, to be slow
// enough to cancel.
QByteArray onnxSamEncoder(int steps = 0);
QByteArray onnxSamDecoder(float offset = 0);
// A model with Depth Anything V2's interface (issue #25): pixel_values 1x3xHxW to predicted_depth
// 1xHxW, the mean of the three channels, so brighter is nearer; flat, every value 0.
QByteArray onnxDepthModel(bool flat = false);

} // namespace photolab_test
