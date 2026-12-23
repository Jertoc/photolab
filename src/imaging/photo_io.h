#pragma once

#include <QByteArray>
#include "cameraprofile.h"
#include <QColorSpace>
#include <QImage>
#include <QFileInfo>
#include <QString>
#include <QStringList>
#include <sys/types.h>

// Output sharpening, applied to the final pixels after any resize: an unsharp mask on the color
// channels with a Gaussian blur of about 0.8 px, at increasing amounts per level, leaving differences
// below a small threshold (flat areas and fine noise) and alpha alone. Neighbours count by their
// opacity, so a transparent pixel's hidden color never makes a rim at an alpha edge.
enum class OutputSharpening { Off = 0, Low = 1, Standard = 2, High = 3 };
constexpr int maximumOutputSharpening = 3;
// The image sharpened at level as 8-bit (A)RGB32, with alpha only if it had one; Off returns it
// unchanged.
QImage sharpenForOutput(const QImage &image, OutputSharpening level);

// The color profile an export is converted to and labelled with (issue #129). sRGB, the default, is
// what every export wrote before. Display P3 and Adobe RGB read and develop the photo in that profile
// (issue #12), so colors outside sRGB in the original or a RAW are kept.
enum class ExportProfile { SRgb = 0, DisplayP3 = 1, AdobeRgb = 2 };
constexpr int maximumExportProfile = 2;
// Qt's color space for profile.
QColorSpace exportColorSpace(ExportProfile profile);
// The space an export in profile is read and developed in: its primaries with sRGB's tone curve, so
// develop's curve math, written for sRGB, treats every tone as in an sRGB export (a gray develops to the
// same value). Display P3 already has that curve; Adobe RGB (gamma 2.2) is converted at encode.
QColorSpace workingColorSpace(ExportProfile profile);
// Camera RAW extensions decoded with LibRaw, lowercase. TIFF-based RAWs must not go to Qt's TIFF reader, which returns the embedded thumbnail.
const QStringList &rawPhotoExtensions();
// Whether path's suffix, in either case, is one import and folder scans take: AVIF, a camera RAW, or a
// format Qt reads here, which depends on its installed image plugins. Never looks at the file.
bool isImportablePhoto(const QString &path);
// The camera a RAW at path was taken with, as DNG camera profiles name it (issue #144): a DNG's
// UniqueCameraModel, else LibRaw's normalized make and model; empty for anything else, or a file
// LibRaw can't open. Reads only the file's metadata.
QString rawCameraModel(const QString &path);
// Told the camera, as rawCameraModel names it, of each RAW readPhoto opens, from that open, so a
// cache of cameras needn't open the file again; installed by the profile store. Called from any
// thread.
// before is the file as it was just before the open, so a file replaced meanwhile isn't credited.
using RawCameraObserver = void (*)(const QString &path, const QFileInfo &before, const QString &camera);
// Returns the observer it replaces.
RawCameraObserver setRawCameraObserver(RawCameraObserver observer);
// Whether two camera names are the same camera, ignoring case and spacing; never for an empty one.
bool sameCameraModel(const QString &a, const QString &b);
// Decodes the photo at path, upright as its format's orientation says, in sRGB (or the working profile below). Qt ignores a PNG's
// eXIf orientation; with applyPngExifOrientation it is applied too. Photos cataloged before Photo Lab
// read it pass false, so they keep the pixels, size, and crop they were edited with. With highBitDepth,
// for a 16-bit export (issue #12), a RAW or an AVIF above 8 bits is decoded at 16 bits (RGBX64 or
// RGBA64); without it they are 8-bit, as the editor shows them. Qt reads a 16-bit PNG or TIFF at 16
// bits either way. With a working profile other than sRGB, for an export in it (issue #12), the photo
// is converted to its workingColorSpace instead: a RAW is decoded at 16 bits through LibRaw's Adobe RGB
// output, treated as having the sRGB decode's tone curve, so neutral tones match; colors outside sRGB
// stay. A RAW without a color matrix, which LibRaw leaves in camera RGB, is treated the same way, so it
// exports more saturated in a wider profile.
// With a camera profile that was Read (issue #144), a RAW is developed through it instead of LibRaw's
// matrix: LibRaw's white-balanced, linear camera RGB at 16 bits goes through a DCP's matrices, maps,
// and tone curve to linear ProPhoto, or is taken as in an ICC profile's space (a matrix profile's
// curve taken as linear), and is then converted to the working space with sRGB's curve, at 16 bits
// for a 16-bit or wide read and 8 otherwise. Other photos ignore it.
QImage readPhoto(const QString &path, bool applyPngExifOrientation = true, bool highBitDepth = false,
                 ExportProfile working = ExportProfile::SRgb, const ProfileRead *cameraProfile = nullptr);
// How readReducedPhoto decoded a photo.
enum class ReducedDecode {
    Failed,
    // Decoded whole, or scaled while reading (a JPEG's DCT scaling), by Qt or libavif.
    Image,
    // A RAW's embedded preview, turned upright as the RAW says (issue #244: unedited RAW thumbnails).
    EmbeddedPreview,
    // A RAW developed by LibRaw at half size, as readPhoto develops it otherwise.
    HalfSizeRaw,
};
struct ReducedPhoto {
    QImage image;
    ReducedDecode decode = ReducedDecode::Failed;
    // The size readPhoto would decode the photo at, upright, when known without decoding it whole;
    // invalid for a RAW.
    QSize fullSize;
};
// Decodes the photo at path for a small view (issue #244), in sRGB and upright as readPhoto turns it,
// reading less than readPhoto where the format allows: a photo Qt reads is decoded scaled while reading
// (JPEG's DCT scaling) so its shorter side stays at least minimumSide, and a RAW is developed by LibRaw
// at half size. With embeddedPreview, a RAW's embedded preview is used instead when its shorter side is
// at least minimumSide; it is the camera's rendering, not Photo Lab's. The image may be larger than
// needed, never smaller than minimumSide unless the photo is. With a camera profile that was Read, a RAW
// develops through it as readPhoto does.
ReducedPhoto readReducedPhoto(const QString &path, int minimumSide, bool applyPngExifOrientation = true,
                              bool embeddedPreview = false, const ProfileRead *cameraProfile = nullptr);
// The EXIF orientation (1 to 8) in the eXIf chunk of the PNG at path, or 1 when it has none, isn't a
// PNG, or can't be read. Reads only chunk headers and at most a 1 MiB eXIf chunk.
int pngExifOrientation(const QString &path);
// The quality every export used before it could be chosen, and still the default: JPEG's, and AVIF's
// and JPEG XL's (where 100 is lossless). PNG and TIFF are lossless and ignore it.
constexpr int defaultJpegQuality = 95;
// With replace false, the write fails rather than replace an existing file or symlink, even one created during the write.
// With highBitDepth (issue #12), PNG, TIFF, and JPEG XL hold 16 bits a sample and AVIF 10; JPEG stays
// 8-bit. Without it, AVIF, JPEG XL, and TIFF are 8-bit; a 16-bit image to PNG stays 16-bit, as before.
bool writePhoto(const QImage &image, const QString &path, bool replace = true, int jpegQuality = defaultJpegQuality,
                ExportProfile profile = ExportProfile::SRgb, bool highBitDepth = false);
// Metadata an AVIF or JPEG XL export is encoded with, since Exiv2 can read those formats but not write
// them: an Exif block from its TIFF header, and an XMP packet. Empty writes none.
struct EncodedMetadata {
    QByteArray exif, xmp;
    bool isEmpty() const { return exif.isEmpty() && xmp.isEmpty(); }
};
// The largest AVIF that decoders with libavif's default limits, Photo Lab's import among them, open:
// 32768 pixels a side and 16384 x 16384 pixels in all. Larger ones would encode but not open.
constexpr int maximumAvifSide = 32768;
constexpr qint64 maximumAvifPixels = qint64(16384) * 16384;
// Whether an image of size fits the format of path's suffix as an export (only AVIF limits it here).
bool fitsExportFormat(const QSize &size, const QString &path);
// Whether path's suffix is a format the encoder embeds metadata into itself (AVIF, JPEG XL).
bool encodesMetadata(const QString &path);
// The bytes writePhoto would write for image at path (JPEG, PNG, TIFF, AVIF, or JPEG XL by path's
// suffix), in memory, so they can change before writePhotoBytes writes them. metadata is written only
// into AVIF and JPEG XL; given for another format, nothing is encoded. Empty when the image or suffix
// can't be encoded.
QByteArray encodePhotoBytes(const QImage &image, const QString &path, int jpegQuality = defaultJpegQuality,
                            ExportProfile profile = ExportProfile::SRgb, const EncodedMetadata &metadata = {},
                            bool highBitDepth = false);
// image scaled down, smoothly and keeping its aspect ratio, so its longer side is at most longEdge
// pixels (the shorter side at least 1). An image already within it, or a longEdge of 0, is returned
// as it is: export never enlarges.
QImage fitLongEdge(const QImage &image, int longEdge);
// Writes already encoded bytes to path with writePhoto's protections: an atomic replace, or with
// replace false a publish that never replaces an existing file or symlink.
bool writePhotoBytes(const QByteArray &bytes, const QString &path, bool replace = true);
// Writes bytes to path as writePhotoBytes does (never replacing an existing file unless replace),
// whatever the suffix: for formats written outside the encoder, such as a DNG.
bool writeFileBytes(const QByteArray &bytes, const QString &path, bool replace);
bool sameFile(const QString &first, const QString &second);
// The mode open(O_CREAT, 0666) would give a new file under the process umask. Thread-safe: it reads
// the umask from /proc instead of changing it.
mode_t newFileMode();

// Publishes stagedPath at target without ever replacing an existing file or symlink there.
// Tries an atomic no-replace rename, then a hard link, then an exclusive create and copy, so
// filesystems without RENAME_NOREPLACE or hard links (NFS, sshfs, some FUSE) still work.
// The copy step is not atomic: a crash mid-copy can leave a partial file at target.
// On success the staged name no longer exists. On failure *error holds the errno; EEXIST means
// the target name is taken and the caller may try another name.
bool publishWithoutReplacing(const QByteArray &stagedPath, const QByteArray &target, int *error);

namespace photo_io_testing {
// Told the path of every decode readPhoto and readReducedPhoto start, on the thread that runs it, so
// tests can check no photo is decoded on the GUI thread (issue #244). Returns the observer it replaces.
using DecodeObserver = void (*)(const QString &path);
DecodeObserver setDecodeObserver(DecodeObserver observer);
}

namespace photo_io_detail {
enum class PublishStep { Rename, Link, Copy };
// Starts publication at a fallback step, so tests can cover paths their filesystem doesn't reach.
bool publishWithoutReplacing(const QByteArray &stagedPath, const QByteArray &target, int *error,
                             PublishStep start);
}
