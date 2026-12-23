#include "photo_io.h"

#include "pixels.h"

#include <QBuffer>
#include <QColorSpace>
#include <QColorTransform>
#include <QRgbaFloat>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QImageWriter>
#include <QPainter>
#include <QSaveFile>
#include <QSet>
#include <QThread>
#include <QThreadPool>
#include <QTransform>
#include <QTemporaryFile>
#include <avif/avif.h>
#include <jxl/encode.h>
#include <jxl/thread_parallel_runner.h>
#include <libraw/libraw.h>
#include <algorithm>
#include <atomic>
#include <thread>
#include <vector>
#include <cmath>
#include <cstring>
#include <functional>
#include <memory>
#include <cerrno>
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {
bool isAvif(const QString &path) {
    if (QFileInfo(path).suffix().compare("avif", Qt::CaseInsensitive) == 0)
        return true;

    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return false;
    const QByteArray header = file.peek(4096);
    const avifROData data{reinterpret_cast<const uint8_t *>(header.constData()), size_t(header.size())};
    return avifPeekCompatibleFileType(&data);
}

// With highBitDepth, a photo stored above 8 bits is read as 16-bit RGBA64.
QImage readAvif(const QString &path, bool highBitDepth) {
    std::unique_ptr<avifDecoder, decltype(&avifDecoderDestroy)> decoder(
        avifDecoderCreate(), &avifDecoderDestroy);
    if (!decoder || avifDecoderSetIOFile(decoder.get(), QFile::encodeName(path).constData()) != AVIF_RESULT_OK ||
        avifDecoderParse(decoder.get()) != AVIF_RESULT_OK ||
        avifDecoderNextImage(decoder.get()) != AVIF_RESULT_OK)
        return {};

    const avifImage *photo = decoder->image;
    const bool deep = highBitDepth && photo->depth > 8;
    // Deep without an alpha plane is opaque RGBX64, as Qt reads an opaque 16-bit PNG.
    QImage image(int(photo->width), int(photo->height),
                 !deep ? QImage::Format_RGBA8888 : photo->alphaPlane ? QImage::Format_RGBA64 : QImage::Format_RGBX64);
    if (image.isNull())
        return {};
    avifRGBImage rgb{};
    avifRGBImageSetDefaults(&rgb, photo);
    rgb.format = AVIF_RGB_FORMAT_RGBA;
    rgb.depth = deep ? 16 : 8;
    rgb.pixels = image.bits();
    rgb.rowBytes = uint32_t(image.bytesPerLine());
    if (avifImageYUVToRGB(photo, &rgb) != AVIF_RESULT_OK)
        return {};

    if (photo->transformFlags & AVIF_TRANSFORM_CLAP) {
        avifCropRect crop{};
        if (!avifCropRectFromCleanApertureBox(&crop, &photo->clap, photo->width, photo->height, nullptr))
            return {};
        image = image.copy(int(crop.x), int(crop.y), int(crop.width), int(crop.height));
    }
    if (photo->transformFlags & AVIF_TRANSFORM_IROT)
        image = image.transformed(QTransform().rotate(-90 * photo->irot.angle));
    if (photo->transformFlags & AVIF_TRANSFORM_IMIR)
        image = image.flipped(photo->imir.axis == 0 ? Qt::Vertical : Qt::Horizontal);

    if (photo->icc.size) {
        image.setColorSpace(QColorSpace::fromIccProfile(QByteArray(
            reinterpret_cast<const char *>(photo->icc.data), qsizetype(photo->icc.size))));
    } else if (photo->transferCharacteristics == AVIF_TRANSFER_CHARACTERISTICS_SRGB &&
               photo->colorPrimaries == AVIF_COLOR_PRIMARIES_SMPTE432) {
        image.setColorSpace(QColorSpace::DisplayP3);
    }
    return image;
}
}

namespace {
std::atomic<RawCameraObserver> rawCameraObserver{nullptr};

// The camera of a RAW LibRaw has opened, as rawCameraModel names it.
QString cameraOf(const LibRaw &raw) {
    const auto text = [](const char *chars, std::size_t size) {
        return QString::fromUtf8(chars, qsizetype(strnlen(chars, size))).simplified();
    };
    const QString unique = text(raw.imgdata.color.UniqueCameraModel, sizeof raw.imgdata.color.UniqueCameraModel);
    if (!unique.isEmpty())
        return unique;
    const QString make = text(raw.imgdata.idata.normalized_make, sizeof raw.imgdata.idata.normalized_make);
    const QString model = text(raw.imgdata.idata.normalized_model, sizeof raw.imgdata.idata.normalized_model);
    return QStringList{make, model}.join(' ').simplified();
}
}  // namespace

RawCameraObserver setRawCameraObserver(RawCameraObserver observer) {
    return rawCameraObserver.exchange(observer);
}

QString rawCameraModel(const QString &path) {
    if (!rawPhotoExtensions().contains(QFileInfo(path).suffix().toLower()))
        return {};
    LibRaw raw;
    if (raw.open_file(QFile::encodeName(path).constData()) != LIBRAW_SUCCESS)
        return {};
    return cameraOf(raw);
}

bool sameCameraModel(const QString &a, const QString &b) {
    const auto key = [](const QString &name) {
        QString compact;
        for (const QChar c : name)
            if (!c.isSpace())
                compact += c.toCaseFolded();
        return compact;
    };
    const QString first = key(a);
    return !first.isEmpty() && first == key(b);
}

const QStringList &rawPhotoExtensions() {
    static const QStringList extensions{"3fr", "arw", "cr2", "cr3", "crw", "dcr", "dng", "erf", "iiq", "kdc",
                                        "mef", "mos", "mrw", "nef", "nrw", "orf", "pef", "raf", "raw", "rw2",
                                        "rwl", "sr2", "srf", "srw"};
    return extensions;
}

bool isImportablePhoto(const QString &path) {
    static const QSet<QByteArray> extensions = [] {
        QSet<QByteArray> set{"avif"};
        for (const auto &extension : rawPhotoExtensions())
            set.insert(extension.toLatin1());
        const auto formats = QImageReader::supportedImageFormats();
        for (const auto &format : formats)
            set.insert(format);
        return set;
    }();
    return extensions.contains(QFileInfo(path).suffix().toLower().toLatin1());
}

namespace {
quint32 bigEndian32(const uchar *bytes) {
    return quint32(bytes[0]) << 24 | quint32(bytes[1]) << 16 | quint32(bytes[2]) << 8 | bytes[3];
}

// The orientation tag of IFD0 in the TIFF structure an eXIf chunk holds, or 1.
int tiffOrientation(const QByteArray &tiff) {
    const auto *data = reinterpret_cast<const uchar *>(tiff.constData());
    const qsizetype size = tiff.size();
    if (size < 8)
        return 1;
    const bool little = data[0] == 'I' && data[1] == 'I';
    if (!little && !(data[0] == 'M' && data[1] == 'M'))
        return 1;
    const auto read16 = [&](qsizetype at) {
        return little ? quint16(data[at] | data[at + 1] << 8) : quint16(data[at] << 8 | data[at + 1]);
    };
    const auto read32 = [&](qsizetype at) {
        return little ? quint32(data[at]) | quint32(data[at + 1]) << 8 | quint32(data[at + 2]) << 16 |
                            quint32(data[at + 3]) << 24
                      : bigEndian32(data + at);
    };
    if (read16(2) != 42)
        return 1;
    const quint32 ifd = read32(4);
    if (ifd < 8 || qsizetype(ifd) + 2 > size)
        return 1;
    const int count = read16(ifd);
    for (int i = 0; i < count; ++i) {
        const qsizetype entry = qsizetype(ifd) + 2 + qsizetype(i) * 12;
        if (entry + 12 > size)
            return 1;
        // Orientation: SHORT, one value, held in the entry itself.
        if (read16(entry) == 0x0112) {
            if (read16(entry + 2) != 3 || read32(entry + 4) != 1)
                return 1;
            const int orientation = read16(entry + 8);
            return orientation >= 1 && orientation <= 8 ? orientation : 1;
        }
    }
    return 1;
}

// image turned upright as EXIF orientation says.
QImage oriented(const QImage &image, int orientation) {
    switch (orientation) {
    case 2: return image.flipped(Qt::Horizontal);
    case 3: return image.transformed(QTransform().rotate(180));
    case 4: return image.flipped(Qt::Vertical);
    case 5: return image.transformed(QTransform().rotate(90)).flipped(Qt::Horizontal);
    case 6: return image.transformed(QTransform().rotate(90));
    case 7: return image.transformed(QTransform().rotate(270)).flipped(Qt::Horizontal);
    case 8: return image.transformed(QTransform().rotate(270));
    default: return image;
    }
}
} // namespace

int pngExifOrientation(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return 1;
    static const QByteArray signature("\x89PNG\r\n\x1a\n", 8);
    if (file.read(8) != signature)
        return 1;
    // Chunk headers only, skipping data, until eXIf or the end. A broken file just has no eXIf.
    for (int chunks = 0; chunks < 100000; ++chunks) {
        const QByteArray header = file.read(8);
        if (header.size() != 8)
            return 1;
        const quint32 length = bigEndian32(reinterpret_cast<const uchar *>(header.constData()));
        const QByteArray type = header.mid(4);
        if (length > 0x7fffffffu || type == "IEND")
            return 1;
        if (type == "eXIf") {
            if (length > 1024 * 1024)
                return 1;
            const QByteArray tiff = file.read(length);
            return tiff.size() == qsizetype(length) ? tiffOrientation(tiff) : 1;
        }
        // The data and its CRC.
        if (!file.seek(file.pos() + qint64(length) + 4))
            return 1;
    }
    return 1;
}

QColorSpace exportColorSpace(ExportProfile profile) {
    static const QColorSpace spaces[] = {QColorSpace(QColorSpace::SRgb), QColorSpace(QColorSpace::DisplayP3),
                                         QColorSpace(QColorSpace::AdobeRgb)};
    const int index = int(profile);
    return index >= 0 && index <= maximumExportProfile ? spaces[index] : QColorSpace();
}

QColorSpace workingColorSpace(ExportProfile profile) {
    if (profile == ExportProfile::AdobeRgb)
        return QColorSpace(QColorSpace::Primaries::AdobeRgb, QColorSpace::TransferFunction::SRgb);
    return exportColorSpace(profile);
}

namespace {
// LibRaw's linear, white-balanced camera RGB (16 bits, three samples a pixel) through a camera
// profile into target, at 16 bits when deep and 8 otherwise, in bands of rows worked in parallel.
// Every working space has sRGB's curve, so a DCP's ProPhoto or an ICC matrix profile reaches it by
// one exact matrix and the curve worked out per sample (Qt's image conversion rounds the dark tones
// through a table, by up to about 100 levels in 65535); an ICC profile of another kind goes through
// Qt's transform pixel by pixel, which is exact too.
QImage developThroughProfile(const libraw_processed_image_t &pixels, const float *whiteBalance,
                             const ProfileRead &profile, const QColorSpace &target, bool deep) {
    std::optional<ProfileTransform> dcp;
    QColorSpace source;
    if (profile.kind == ProfileKind::Dcp) {
        dcp = ProfileTransform::prepare(profile.camera, {whiteBalance[0], whiteBalance[1], whiteBalance[2]});
        if (!dcp)
            return {};
        source = QColorSpace(QColorSpace::Primaries::ProPhotoRgb, QColorSpace::TransferFunction::Linear);
    } else {
        // The data is linear: a matrix profile's own curve would decode it a second time.
        source = profile.icc.transformModel() == QColorSpace::TransformModel::ThreeComponentMatrix
                     ? profile.icc.withTransferFunction(QColorSpace::TransferFunction::Linear)
                     : profile.icc;
    }
    if (!source.isValid())
        return {};
    const bool byMatrix = target.transferFunction() == QColorSpace::TransferFunction::SRgb
                          && source.transformModel() == QColorSpace::TransformModel::ThreeComponentMatrix
                          && source.transferFunction() == QColorSpace::TransferFunction::Linear;
    Matrix3 toLinearTarget{};
    QColorTransform toTarget;
    if (byMatrix) {
        // Qt's transform between two linear spaces is their matrix, unclamped: its columns are where
        // the source's primaries land.
        const QColorTransform linear =
            source.transformationToColorSpace(target.withTransferFunction(QColorSpace::TransferFunction::Linear));
        for (int column = 0; column < 3; ++column) {
            const QRgbaFloat32 primary = linear.map(
                QRgbaFloat32{float(column == 0), float(column == 1), float(column == 2), 1.0f});
            toLinearTarget[column] = primary.r;
            toLinearTarget[3 + column] = primary.g;
            toLinearTarget[6 + column] = primary.b;
        }
    } else {
        toTarget = source.transformationToColorSpace(target);
    }
    QImage image(pixels.width, pixels.height, QImage::Format_RGBX64);
    if (image.isNull())
        return {};
    image.setColorSpace(target);
    const auto *samples = reinterpret_cast<const quint16 *>(pixels.data);
    // Rows are written through the pixels' address, taken once: QImage::scanLine detaches, which
    // isn't safe from several threads.
    uchar *const bits = image.bits();
    const qsizetype stride = image.bytesPerLine();
    auto level = [](double v) { return quint16(std::lround(std::clamp(v, 0.0, 1.0) * 65535.0)); };
    auto encoded = [](double v) {
        v = std::clamp(v, 0.0, 1.0);
        return v <= 0.0031308 ? 12.92 * v : 1.055 * std::pow(v, 1 / 2.4) - 0.055;
    };
    constexpr int bandRows = 32;
    const int bands = (image.height() + bandRows - 1) / bandRows;
    std::atomic<int> next{0};
    auto work = [&] {
        for (int band = next++; band < bands; band = next++) {
            const int top = band * bandRows, bottom = std::min(top + bandRows, image.height());
            for (int y = top; y < bottom; ++y) {
                auto *row = reinterpret_cast<QRgba64 *>(bits + y * stride);
                const quint16 *in = samples + qsizetype(y) * image.width() * 3;
                for (int x = 0; x < image.width(); ++x, in += 3) {
                    Vec3 rgb{in[0] / 65535.0, in[1] / 65535.0, in[2] / 65535.0};
                    if (dcp)
                        rgb = (*dcp)(rgb);
                    if (byMatrix) {
                        const Vec3 out = multiply(toLinearTarget, rgb);
                        row[x] = qRgba64(level(encoded(out[0])), level(encoded(out[1])), level(encoded(out[2])), 65535);
                    } else {
                        const QRgbaFloat32 out =
                            toTarget.map(QRgbaFloat32{float(rgb[0]), float(rgb[1]), float(rgb[2]), 1.0f});
                        row[x] = qRgba64(level(out.r), level(out.g), level(out.b), 65535);
                    }
                }
            }
        }
    };
    // Shared with the pool's other workers when called from one (the editor reads off the GUI
    // thread), so several reads at once don't each take every core.
    QThreadPool *pool = QThreadPool::globalInstance();
    const int busy = pool->contains(QThread::currentThread()) ? std::max(1, pool->activeThreadCount()) : 1;
    const int threads = std::clamp(QThread::idealThreadCount() / busy, 1, std::max(1, bands));
    std::vector<std::thread> workers;
    // A thread that can't be started leaves its bands to the others, this one included.
    try {
        for (int i = 1; i < threads; ++i)
            workers.emplace_back(work);
    } catch (...) {
    }
    work();
    for (auto &worker : workers)
        worker.join();
    if (!deep)
        image.convertTo(QImage::Format_RGB888);
    return image;
}
}  // namespace

namespace {
std::atomic<photo_io_testing::DecodeObserver> decodeObserver{nullptr};

void notifyDecode(const QString &path) {
    if (const auto observe = decodeObserver.load())
        observe(path);
}

// The EXIF orientation (1 to 8) of LibRaw's flip (dcraw's bits: 1 mirrors left to right, 2 top to
// bottom, 4 swaps the axes), as LibRaw read it from the file's orientation.
int orientationOfFlip(int flip) {
    static const int orientations[8] = {1, 2, 4, 3, 5, 8, 6, 7};
    return flip >= 0 && flip < 8 ? orientations[flip] : 1;
}

// The RAW's embedded preview, decoded and upright as the RAW says; null when it has none LibRaw can
// unpack, or one in a form other than JPEG or 8-bit RGB or gray.
QImage embeddedRawPreview(LibRaw &raw) {
    if (raw.unpack_thumb() != LIBRAW_SUCCESS)
        return {};
    int error = 0;
    std::unique_ptr<libraw_processed_image_t, decltype(&LibRaw::dcraw_clear_mem)> thumb(
        raw.dcraw_make_mem_thumb(&error), &LibRaw::dcraw_clear_mem);
    if (!thumb || error != LIBRAW_SUCCESS)
        return {};
    QImage image;
    if (thumb->type == LIBRAW_IMAGE_JPEG) {
        QByteArray bytes = QByteArray::fromRawData(reinterpret_cast<const char *>(thumb->data), qsizetype(thumb->data_size));
        QBuffer buffer(&bytes);
        QImageReader reader(&buffer, "jpeg");
        // The RAW's own orientation is applied below; a JPEG's EXIF inside it would apply it twice.
        reader.setAutoTransform(false);
        image = reader.read();
    } else if (thumb->type == LIBRAW_IMAGE_BITMAP && thumb->bits == 8 && (thumb->colors == 3 || thumb->colors == 1)) {
        image = QImage(thumb->data, thumb->width, thumb->height, thumb->width * thumb->colors,
                       thumb->colors == 3 ? QImage::Format_RGB888 : QImage::Format_Grayscale8).copy();
    }
    return image.isNull() ? QImage() : oriented(image, orientationOfFlip(raw.imgdata.sizes.flip));
}

// Develops the RAW at path with LibRaw, at half size when halfSize. When previewSide is above 0 and
// the RAW embeds a preview whose shorter side is at least that, returns the preview instead, with
// *usedPreview set. Null when it can't be read.
QImage readRaw(const QString &path, bool highBitDepth, ExportProfile working, const ProfileRead *cameraProfile,
               const QColorSpace &target, bool halfSize = false, int previewSide = 0, bool *usedPreview = nullptr) {
    const bool wide = working != ExportProfile::SRgb;
    LibRaw raw;
    const bool profiled = cameraProfile && cameraProfile->status == ProfileStatus::Read;
    // sRGB, or Adobe RGB for a wider export, where a 16-bit decode keeps the conversion's precision.
    raw.imgdata.params.output_color = wide ? 2 : 1;
    // At 16 bits the same gamma curve is applied, so the two depths agree to within a level.
    raw.imgdata.params.output_bps = highBitDepth || wide ? 16 : 8;
    if (profiled) {
        // Linear camera RGB, balanced, for the profile to take from there.
        raw.imgdata.params.output_color = 0;
        raw.imgdata.params.output_bps = 16;
        raw.imgdata.params.gamm[0] = 1.0;
        raw.imgdata.params.gamm[1] = 1.0;
    }
    raw.imgdata.params.no_auto_bright = 1;
    raw.imgdata.params.use_camera_wb = 1;
    // Each 2 x 2 block of the mosaic as one pixel: a quarter of the pixels, without demosaicing.
    raw.imgdata.params.half_size = halfSize ? 1 : 0;
    QFileInfo before(path);
    before.stat();
    if (raw.open_file(QFile::encodeName(path).constData()) != LIBRAW_SUCCESS)
        return {};
    // The camera is known from this open, so whoever keeps it needn't open the file again.
    if (const RawCameraObserver observe = rawCameraObserver.load())
        observe(path, before, cameraOf(raw));
    if (previewSide > 0) {
        const QImage preview = embeddedRawPreview(raw);
        if (!preview.isNull() && std::min(preview.width(), preview.height()) >= previewSide) {
            if (usedPreview)
                *usedPreview = true;
            return preview;
        }
    }
    if (raw.unpack() != LIBRAW_SUCCESS || raw.dcraw_process() != LIBRAW_SUCCESS)
        return {};
    std::unique_ptr<libraw_processed_image_t, decltype(&LibRaw::dcraw_clear_mem)> pixels(
        raw.dcraw_make_mem_image(), &LibRaw::dcraw_clear_mem);
    if (!pixels || pixels->type != LIBRAW_IMAGE_BITMAP || pixels->colors != 3 ||
        pixels->bits != raw.imgdata.params.output_bps)
        return {};
    QImage image;
    if (profiled) {
        image = developThroughProfile(*pixels, raw.imgdata.color.pre_mul, *cameraProfile, target,
                                      highBitDepth || wide);
        if (image.isNull())
            return {};
    } else if (pixels->bits == 8) {
        image = QImage(pixels->data, pixels->width, pixels->height,
                       pixels->width * 3, QImage::Format_RGB888).copy();
    } else {
        // Qt has no 48-bit RGB format, so each triplet of native-endian samples gets an opaque alpha.
        image = QImage(pixels->width, pixels->height, QImage::Format_RGBX64);
        if (image.isNull())
            return {};
        const auto *samples = reinterpret_cast<const quint16 *>(pixels->data);
        for (int y = 0; y < image.height(); ++y) {
            auto *row = reinterpret_cast<QRgba64 *>(image.scanLine(y));
            const quint16 *in = samples + qsizetype(y) * image.width() * 3;
            for (int x = 0; x < image.width(); ++x, in += 3)
                row[x] = qRgba64(in[0], in[1], in[2], 65535);
        }
    }
    // The sRGB decode is treated as sRGB though LibRaw's curve is its own, so the Adobe RGB decode
    // is treated as having the same curve: a neutral tone then converts to the same value.
    if (wide && !profiled)
        image.setColorSpace(QColorSpace(QColorSpace::Primaries::AdobeRgb, QColorSpace::TransferFunction::SRgb));
    return image;
}

// image in target, as readPhoto leaves every decode.
QImage inWorkingSpace(QImage image, const QColorSpace &target, bool wide, bool highBitDepth) {
    if (!image.colorSpace().isValid())
        image.setColorSpace(QColorSpace::SRgb);
    if (image.colorSpace() != target) {
        // For a 16-bit export, an 8-bit source is widened first, so the conversion keeps every level.
        if (wide && highBitDepth && !isHighBitDepth(image))
            image.convertTo(image.hasAlphaChannel() ? QImage::Format_RGBA64 : QImage::Format_RGBX64);
        image.convertToColorSpace(target);
    }
    return image;
}

bool isRawPath(const QString &path) {
    return rawPhotoExtensions().contains(QFileInfo(path).suffix().toLower());
}

void allowLargeDecodes() {
    // Qt's default 256 MiB decode limit rejects photos above about 64 MP as RGB32. Allow up to 4 GiB,
    // about 1,000 MP, so large sensor and stitched photos open. Set once; the limit is process-wide.
    static const bool limitSet = (QImageReader::setAllocationLimit(4096), true);
    Q_UNUSED(limitSet);
}
}  // namespace

photo_io_testing::DecodeObserver photo_io_testing::setDecodeObserver(DecodeObserver observer) {
    return decodeObserver.exchange(observer);
}

QImage readPhoto(const QString &path, bool applyPngExifOrientation, bool highBitDepth, ExportProfile working,
                 const ProfileRead *cameraProfile) {
    notifyDecode(path);
    const QColorSpace target = workingColorSpace(working);
    if (!target.isValid())
        return {};
    const bool wide = working != ExportProfile::SRgb;
    allowLargeDecodes();
    QImageReader reader(path);
    reader.setAutoTransform(true);
    QImage image;
    if (!isRawPath(path)) {
        // The format is known only before the read, which closes the file.
        const bool png = reader.format() == "png";
        // A photo cataloged without eXIf keeps its pixels even if a later Qt reads eXIf itself.
        if (png && !applyPngExifOrientation)
            reader.setAutoTransform(false);
        image = reader.read();
        // Qt applies the orientation of other formats; a PNG's eXIf it ignores.
        if (applyPngExifOrientation && !image.isNull() && png &&
            reader.transformation() == QImageIOHandler::TransformationNone)
            image = oriented(image, pngExifOrientation(path));
    }
    if (image.isNull() && isAvif(path)) {
        image = readAvif(path, highBitDepth);
    } else if (image.isNull()) {
        image = readRaw(path, highBitDepth, working, cameraProfile, target);
        if (image.isNull())
            return {};
    }
    return inWorkingSpace(std::move(image), target, wide, highBitDepth);
}

ReducedPhoto readReducedPhoto(const QString &path, int minimumSide, bool applyPngExifOrientation,
                              bool embeddedPreview, const ProfileRead *cameraProfile) {
    notifyDecode(path);
    const QColorSpace target = workingColorSpace(ExportProfile::SRgb);
    allowLargeDecodes();
    ReducedPhoto result;
    QImage image;
    if (!isRawPath(path)) {
        QImageReader reader(path);
        reader.setAutoTransform(true);
        const bool png = reader.format() == "png";
        if (png && !applyPngExifOrientation)
            reader.setAutoTransform(false);
        const QSize stored = reader.size();
        // Known before the read: a JPEG's EXIF orientation, which Qt applies after scaling.
        const bool turned = reader.autoTransform() &&
                            (reader.transformation() & QImageIOHandler::TransformationRotate90);
        const int shorter = std::min(stored.width(), stored.height());
        // Scaled only by a handler that decodes less for it, such as JPEG's; Qt would otherwise decode
        // the whole photo and then scale it, no faster than doing so here.
        if (stored.isValid() && minimumSide > 0 && shorter >= 2 * minimumSide &&
            reader.supportsOption(QImageIOHandler::ScaledSize)) {
            const double factor = double(shorter) / minimumSide;
            reader.setScaledSize(QSize(std::max(1, int(std::ceil(stored.width() / factor))),
                                       std::max(1, int(std::ceil(stored.height() / factor)))));
        }
        image = reader.read();
        if (!image.isNull()) {
            result.fullSize = turned ? stored.transposed() : stored;
            if (applyPngExifOrientation && png && reader.transformation() == QImageIOHandler::TransformationNone) {
                const int orientation = pngExifOrientation(path);
                image = oriented(image, orientation);
                if (orientation >= 5)
                    result.fullSize.transpose();
            }
            result.decode = ReducedDecode::Image;
        }
    }
    if (image.isNull() && isAvif(path)) {
        image = readAvif(path, false);
        result.fullSize = image.size();
        result.decode = ReducedDecode::Image;
    } else if (image.isNull()) {
        bool usedPreview = false;
        image = readRaw(path, false, ExportProfile::SRgb, cameraProfile, target, true,
                        embeddedPreview ? std::max(1, minimumSide) : 0, &usedPreview);
        result.fullSize = {};
        result.decode = usedPreview ? ReducedDecode::EmbeddedPreview : ReducedDecode::HalfSizeRaw;
    }
    if (image.isNull())
        return {};
    result.image = inWorkingSpace(std::move(image), target, false, false);
    return result;
}

namespace {
// JPEG has no alpha. Transparent pixels can hold arbitrary RGB, so composite over opaque white first.
// 16-bit with deep, else 8-bit.
QImage flattenOntoWhite(const QImage &image, bool deep) {
    QImage flat(image.size(), deep ? QImage::Format_RGBX64 : QImage::Format_RGB32);
    flat.setColorSpace(image.colorSpace());
    flat.setDevicePixelRatio(image.devicePixelRatio());
    flat.fill(Qt::white);
    QPainter painter(&flat);
    painter.drawImage(0, 0, image);
    painter.end();
    return flat;
}

// The image without its text: Qt's readers keep a source's text chunks (a PNG's tEXt, zTXt, and
// iTXt, its XMP included) and comments as QImage text, and its writers emit them again, as PNG chunks
// or a JPEG comment. An export never carries the source's metadata, so the pixels, color space, and
// density are copied into an image that has none.
QImage withoutText(const QImage &image) {
    if (image.textKeys().isEmpty())
        return image;
    QImage clean(image.size(), image.format());
    if (clean.isNull())
        return clean;
    clean.setColorTable(image.colorTable());
    clean.setColorSpace(image.colorSpace());
    clean.setDotsPerMeterX(image.dotsPerMeterX());
    clean.setDotsPerMeterY(image.dotsPerMeterY());
    clean.setDevicePixelRatio(image.devicePixelRatio());
    const qsizetype length = std::min(clean.bytesPerLine(), image.bytesPerLine());
    for (int y = 0; y < image.height(); ++y)
        std::memcpy(clean.scanLine(y), image.constScanLine(y), size_t(length));
    return clean;
}

// The image converted to profile and labelled with Qt's own profile for it. readPhoto leaves a source
// whose profile already matches sRGB with that profile, bytes and text tags included, so a profile
// from the source never reaches an export; every export in a profile carries the same profile. An
// unlabelled image is taken as sRGB.
QImage withQtProfile(QImage image, ExportProfile profile) {
    static const QByteArray profiles[] = {exportColorSpace(ExportProfile::SRgb).iccProfile(),
                                          exportColorSpace(ExportProfile::DisplayP3).iccProfile(),
                                          exportColorSpace(ExportProfile::AdobeRgb).iccProfile()};
    const QColorSpace target = exportColorSpace(profile);
    if (!image.colorSpace().isValid())
        image.setColorSpace(exportColorSpace(ExportProfile::SRgb));
    if (image.colorSpace() != target)
        image.convertToColorSpace(target);
    // Already Qt's profile, as after developPhoto for sRGB: relabelling would copy the pixels for nothing.
    if (image.colorSpace().iccProfile() == profiles[int(profile)])
        return image;
    // setColorSpace ignores a color space that compares equal, as one matching sRGB does, so clear
    // the profile first.
    image.setColorSpace(QColorSpace());
    image.setColorSpace(target);
    return image;
}

// Whether image has a pixel that isn't fully opaque: a rendered photo is ARGB32 even when opaque, and
// AVIF and JPEG XL then store no alpha channel.
bool usesAlpha(const QImage &image) {
    return hasTransparentPixel(image);
}

// image (already in its export profile) as AVIF: 8-bit RGB, or 10-bit from a 16-bit image (issue #12;
// 10 bits, not 12, so the Main and High profiles every decoder supports hold it), with alpha when a
// pixel isn't fully opaque, at quality (100 near-lossless), 4:4:4 chroma from quality 90 and 4:2:0
// below, the profile as ICC.
bool encodeAvif(const QImage &image, QIODevice &device, int quality, const EncodedMetadata &metadata) {
    if (image.width() > maximumAvifSide || image.height() > maximumAvifSide ||
        qint64(image.width()) * image.height() > maximumAvifPixels)
        return false;
    const bool alpha = usesAlpha(image);
    const bool deep = isHighBitDepth(image);
    const QImage pixels = deep ? image.convertToFormat(alpha ? QImage::Format_RGBA64 : QImage::Format_RGBX64)
                               : image.convertToFormat(alpha ? QImage::Format_RGBA8888 : QImage::Format_RGBX8888);
    std::unique_ptr<avifImage, decltype(&avifImageDestroy)> avif(
        avifImageCreate(uint32_t(pixels.width()), uint32_t(pixels.height()), deep ? 10 : 8,
                        quality >= 90 ? AVIF_PIXEL_FORMAT_YUV444 : AVIF_PIXEL_FORMAT_YUV420),
        &avifImageDestroy);
    if (!avif)
        return false;
    // Stated rather than left unspecified, so every decoder converts back the same way.
    avif->matrixCoefficients = AVIF_MATRIX_COEFFICIENTS_BT601;
    const QByteArray icc = image.colorSpace().iccProfile();
    avifRGBImage rgb;
    avifRGBImageSetDefaults(&rgb, avif.get());
    rgb.format = AVIF_RGB_FORMAT_RGBA;
    rgb.depth = deep ? 16 : 8;
    rgb.ignoreAlpha = alpha ? AVIF_FALSE : AVIF_TRUE;
    rgb.pixels = const_cast<uint8_t *>(pixels.constBits());
    rgb.rowBytes = uint32_t(pixels.bytesPerLine());
    if (avifImageSetProfileICC(avif.get(), reinterpret_cast<const uint8_t *>(icc.constData()), size_t(icc.size())) !=
            AVIF_RESULT_OK ||
        avifImageRGBToYUV(avif.get(), &rgb) != AVIF_RESULT_OK)
        return false;
    if (!metadata.exif.isEmpty() &&
        avifImageSetMetadataExif(avif.get(), reinterpret_cast<const uint8_t *>(metadata.exif.constData()),
                                 size_t(metadata.exif.size())) != AVIF_RESULT_OK)
        return false;
    if (!metadata.xmp.isEmpty() &&
        avifImageSetMetadataXMP(avif.get(), reinterpret_cast<const uint8_t *>(metadata.xmp.constData()),
                                size_t(metadata.xmp.size())) != AVIF_RESULT_OK)
        return false;
    std::unique_ptr<avifEncoder, decltype(&avifEncoderDestroy)> encoder(avifEncoderCreate(), &avifEncoderDestroy);
    if (!encoder)
        return false;
    encoder->quality = quality;
    encoder->qualityAlpha = quality;
    encoder->speed = 6;
    encoder->maxThreads = std::max(1, QThread::idealThreadCount());
    avifRWData output = AVIF_DATA_EMPTY;
    const bool encoded = avifEncoderWrite(encoder.get(), avif.get(), &output) == AVIF_RESULT_OK;
    const bool written =
        encoded && device.write(reinterpret_cast<const char *>(output.data), qint64(output.size)) == qint64(output.size);
    avifRWDataFree(&output);
    return written;
}

// image (already in its export profile) as JPEG XL: 8-bit RGB, or 16-bit from a 16-bit image, with alpha when a pixel isn't fully opaque, at
// quality (100 lossless, else a distance from JxlEncoderDistanceFromQuality), the profile as ICC, and
// metadata in Exif and xml boxes.
bool encodeJxl(const QImage &image, QIODevice &device, int quality, const EncodedMetadata &metadata) {
    const bool alpha = usesAlpha(image);
    const bool deep = isHighBitDepth(image);
    QImage pixels;
    QByteArray rgb48;
    if (!deep) {
        pixels = image.convertToFormat(alpha ? QImage::Format_RGBA8888 : QImage::Format_RGB888);
    } else {
        pixels = image.convertToFormat(QImage::Format_RGBA64);
        if (!alpha && !pixels.isNull()) {
            // Qt has no 48-bit RGB format: the samples without alpha, packed.
            rgb48.resize(qsizetype(pixels.width()) * pixels.height() * 3 * 2);
            auto *out = reinterpret_cast<quint16 *>(rgb48.data());
            for (int y = 0; y < pixels.height(); ++y) {
                const auto *row = reinterpret_cast<const QRgba64 *>(pixels.constScanLine(y));
                for (int x = 0; x < pixels.width(); ++x) {
                    *out++ = row[x].red();
                    *out++ = row[x].green();
                    *out++ = row[x].blue();
                }
            }
        }
    }
    if (pixels.isNull())
        return false;
    std::unique_ptr<JxlEncoder, decltype(&JxlEncoderDestroy)> encoder(JxlEncoderCreate(nullptr), &JxlEncoderDestroy);
    std::unique_ptr<void, decltype(&JxlThreadParallelRunnerDestroy)> runner(
        JxlThreadParallelRunnerCreate(nullptr, JxlThreadParallelRunnerDefaultNumWorkerThreads()),
        &JxlThreadParallelRunnerDestroy);
    if (!encoder || !runner ||
        JxlEncoderSetParallelRunner(encoder.get(), JxlThreadParallelRunner, runner.get()) != JXL_ENC_SUCCESS)
        return false;
    const bool lossless = quality >= 100;
    JxlBasicInfo info;
    JxlEncoderInitBasicInfo(&info);
    info.xsize = uint32_t(pixels.width());
    info.ysize = uint32_t(pixels.height());
    info.bits_per_sample = deep ? 16 : 8;
    info.num_color_channels = 3;
    info.num_extra_channels = alpha ? 1 : 0;
    info.alpha_bits = alpha ? info.bits_per_sample : 0;
    // Lossless keeps the samples as they are; lossy encodes in the format's own color space.
    info.uses_original_profile = lossless ? JXL_TRUE : JXL_FALSE;
    const QByteArray icc = image.colorSpace().iccProfile();
    if (JxlEncoderUseBoxes(encoder.get()) != JXL_ENC_SUCCESS ||
        JxlEncoderSetBasicInfo(encoder.get(), &info) != JXL_ENC_SUCCESS ||
        JxlEncoderSetICCProfile(encoder.get(), reinterpret_cast<const uint8_t *>(icc.constData()),
                                size_t(icc.size())) != JXL_ENC_SUCCESS)
        return false;
    if (!metadata.exif.isEmpty()) {
        // The box starts with the offset of the TIFF header within it.
        const QByteArray box = QByteArray(4, '\0') + metadata.exif;
        if (JxlEncoderAddBox(encoder.get(), "Exif", reinterpret_cast<const uint8_t *>(box.constData()),
                             size_t(box.size()), JXL_FALSE) != JXL_ENC_SUCCESS)
            return false;
    }
    if (!metadata.xmp.isEmpty() &&
        JxlEncoderAddBox(encoder.get(), "xml ", reinterpret_cast<const uint8_t *>(metadata.xmp.constData()),
                         size_t(metadata.xmp.size()), JXL_FALSE) != JXL_ENC_SUCCESS)
        return false;
    JxlEncoderCloseBoxes(encoder.get());
    JxlEncoderFrameSettings *settings = JxlEncoderFrameSettingsCreate(encoder.get(), nullptr);
    if (!settings ||
        (lossless ? JxlEncoderSetFrameLossless(settings, JXL_TRUE)
                  : JxlEncoderSetFrameDistance(settings, JxlEncoderDistanceFromQuality(float(quality)))) !=
            JXL_ENC_SUCCESS)
        return false;
    const bool packed = deep && !alpha;
    const JxlPixelFormat format{uint32_t(alpha ? 4 : 3), deep ? JXL_TYPE_UINT16 : JXL_TYPE_UINT8, JXL_NATIVE_ENDIAN,
                                packed ? size_t(pixels.width()) * 6 : size_t(pixels.bytesPerLine())};
    const void *samples = packed ? static_cast<const void *>(rgb48.constData()) : pixels.constBits();
    const size_t length = packed ? size_t(rgb48.size()) : size_t(pixels.sizeInBytes());
    if (JxlEncoderAddImageFrame(settings, &format, samples, length) != JXL_ENC_SUCCESS)
        return false;
    JxlEncoderCloseInput(encoder.get());
    QByteArray output(64 * 1024, Qt::Uninitialized);
    qsizetype used = 0;
    for (;;) {
        auto *next = reinterpret_cast<uint8_t *>(output.data()) + used;
        size_t available = size_t(output.size() - used);
        const JxlEncoderStatus status = JxlEncoderProcessOutput(encoder.get(), &next, &available);
        used = next - reinterpret_cast<uint8_t *>(output.data());
        if (status == JXL_ENC_SUCCESS)
            break;
        if (status != JXL_ENC_NEED_MORE_OUTPUT)
            return false;
        output.resize(output.size() * 2);
    }
    return device.write(output.constData(), used) == used;
}

bool encodePhoto(const QImage &source, QIODevice &device, const QString &suffix, int jpegQuality,
                 ExportProfile profile, const EncodedMetadata &metadata = {}, bool highBitDepth = false) {
    const bool encoderMetadata = suffix == "avif" || suffix == "jxl";
    if (!metadata.isEmpty() && !encoderMetadata)
        return false;
    if (int(profile) < 0 || int(profile) > maximumExportProfile)
        return false;
    // Only a 16-bit export keeps 16 bits; JPEG holds 8 whatever is asked.
    const bool deep = highBitDepth && suffix != "jpg" && suffix != "jpeg";
    QImage image = withoutText(source);
    if (deep && !isHighBitDepth(image))
        image = image.convertToFormat(image.hasAlphaChannel() ? QImage::Format_RGBA64 : QImage::Format_RGBX64);
    // An image developed in the export's working space (issue #12; workingColorSpace) stays in it,
    // keeping colors outside sRGB, until the conversion to the profile below; any other goes through
    // sRGB, as before.
    const bool working = profile != ExportProfile::SRgb && image.colorSpace().isValid() &&
                         image.colorSpace() == workingColorSpace(profile);
    if (!working)
        image = withQtProfile(image, ExportProfile::SRgb);
    if (image.isNull())
        return false;
    // JPEG and TIFF have no alpha: flattened onto white in sRGB, as the preview shows it, before any
    // conversion, so every profile holds the same flattened colors; an image developed in the export's
    // working space is flattened in that space. PNG, AVIF, and JPEG XL keep alpha.
    const bool tiff = suffix == "tif" || suffix == "tiff";
    if (suffix != "png" && !encoderMetadata)
        image = image.hasAlphaChannel() ? flattenOntoWhite(image, deep)
                : tiff                  ? image.convertToFormat(deep ? QImage::Format_RGBX64 : QImage::Format_RGB32)
                                        : image;
    image = withQtProfile(image, profile);
    // Converted at 16 bits, then encoded at 8, as before 16-bit export.
    if (!deep && isHighBitDepth(image) && encoderMetadata)
        image = image.convertToFormat(image.hasAlphaChannel() ? QImage::Format_ARGB32 : QImage::Format_RGB32);
    if (suffix == "avif")
        return encodeAvif(image, device, jpegQuality, metadata);
    if (suffix == "jxl")
        return encodeJxl(image, device, jpegQuality, metadata);
    if (tiff) {
        // RGB as rendered, 8-bit or for a 16-bit export 16-bit, compressed losslessly with LZW. Without the TIFF plugin
        // (qt6-imageformats) the write fails and nothing is published.
        QImageWriter writer(&device, "tiff");
        writer.setCompression(1);
        return writer.write(image);
    }
    QImageWriter writer(&device, suffix.toLatin1());
    if (suffix != "png")
        writer.setQuality(jpegQuality);
    return writer.write(image);
}

// Writes the file's content to device: an image to encode, or bytes already encoded.
using WriteContent = std::function<bool(QIODevice &)>;

bool writeNewPhoto(const WriteContent &write, const QString &path) {
    QTemporaryFile staged(QFileInfo(path).absoluteDir().filePath(".photolab-export-XXXXXX"));
    if (!staged.open())
        return false;
    // Give the export the permissions a newly created file gets, not the temporary file's owner-only mode.
    if (::fchmod(staged.handle(), newFileMode()) != 0 || !write(staged) || !staged.flush() ||
        ::fsync(staged.handle()) != 0)
        return false;
    // Publish without replacing anything at the destination, even if it appeared during the write.
    int error = 0;
    if (!publishWithoutReplacing(QFile::encodeName(staged.fileName()), QFile::encodeName(path), &error))
        return false;
    staged.setAutoRemove(false);
    return true;
}

bool copyToNewFile(const QByteArray &stagedPath, const QByteArray &target, int *error) {
    const int source = ::open(stagedPath.constData(), O_RDONLY | O_CLOEXEC);
    if (source < 0) {
        *error = errno;
        return false;
    }
    struct stat status {};
    if (::fstat(source, &status) != 0) {
        *error = errno;
        ::close(source);
        return false;
    }
    const mode_t mode = status.st_mode & 07777;
    // O_EXCL refuses any existing name, including a dangling symlink.
    const int output = ::open(target.constData(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, mode);
    if (output < 0) {
        *error = errno;
        ::close(source);
        return false;
    }
    // From here on the target is the file just created. Remove it on failure only while the name still
    // refers to that file, so a file someone else put there meanwhile survives.
    struct stat created {};
    const bool identified = ::fstat(output, &created) == 0;
    const auto removeCreated = [&] {
        struct stat current {};
        if (identified && ::lstat(target.constData(), &current) == 0 && current.st_dev == created.st_dev &&
            current.st_ino == created.st_ino)
            ::unlink(target.constData());
    };
    const auto fail = [&](int code) {
        removeCreated();
        ::close(output);
        ::close(source);
        *error = code;
        return false;
    };
    // Match the staged file's mode, as a rename would, regardless of the umask.
    if (::fchmod(output, mode) != 0)
        return fail(errno);
    QByteArray buffer(256 * 1024, Qt::Uninitialized);
    for (;;) {
        const ssize_t count = ::read(source, buffer.data(), buffer.size());
        if (count < 0) {
            if (errno == EINTR)
                continue;
            return fail(errno);
        }
        if (count == 0)
            break;
        for (ssize_t written = 0; written < count;) {
            const ssize_t result = ::write(output, buffer.constData() + written, count - written);
            if (result < 0) {
                if (errno == EINTR)
                    continue;
                return fail(errno);
            }
            written += result;
        }
    }
    if (::fsync(output) != 0)
        return fail(errno);
    const int closed = ::close(output);
    const int closeError = errno;
    ::close(source);
    if (closed != 0) {
        removeCreated();
        *error = closeError;
        return false;
    }
    ::unlink(stagedPath.constData());
    return true;
}
}

bool photo_io_detail::publishWithoutReplacing(const QByteArray &stagedPath, const QByteArray &target, int *error,
                                              PublishStep start) {
    int ignored = 0;
    if (!error)
        error = &ignored;
    *error = 0;
    if (start == PublishStep::Rename) {
        if (::renameat2(AT_FDCWD, stagedPath.constData(), AT_FDCWD, target.constData(), RENAME_NOREPLACE) == 0)
            return true;
        const int code = errno;
        if (code != EINVAL && code != ENOSYS) {
            *error = code;
            return false;
        }
        start = PublishStep::Link;
    }
    if (start == PublishStep::Link) {
        // link() also refuses an existing name, including a dangling symlink.
        if (::link(stagedPath.constData(), target.constData()) == 0) {
            ::unlink(stagedPath.constData());
            return true;
        }
        const int code = errno;
        // Filesystems without hard links, such as sshfs, fall through to an exclusive copy.
        if (code != EPERM && code != ENOTSUP && code != EOPNOTSUPP && code != EXDEV && code != ENOSYS) {
            *error = code;
            return false;
        }
    }
    return copyToNewFile(stagedPath, target, error);
}

bool publishWithoutReplacing(const QByteArray &stagedPath, const QByteArray &target, int *error) {
    return photo_io_detail::publishWithoutReplacing(stagedPath, target, error, photo_io_detail::PublishStep::Rename);
}

namespace {
QString exportSuffix(const QString &path) {
    const QString suffix = QFileInfo(path).suffix().toLower();
    return suffix == "jpg" || suffix == "jpeg" || suffix == "png" || suffix == "tif" || suffix == "tiff" ||
                   suffix == "avif" || suffix == "jxl"
               ? suffix
               : QString();
}

bool writeExportFile(const WriteContent &write, const QString &path, bool replace) {
    if (!replace)
        return writeNewPhoto(write, path);
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly))
        return false;
    return write(file) && file.commit();
}
}

namespace {
template <typename P>
QImage sharpenPixels(const QImage &image, double amount, double threshold8) {
    // The threshold in this depth's units: the same 3 out of 255 at 16 bits.
    const double threshold = threshold8 * P::unit;
    const bool alpha = image.hasAlphaChannel();
    const QImage source = image.convertToFormat(alpha ? P::format : P::opaqueFormat);
    const int width = source.width(), height = source.height();
    // A Gaussian of sigma 0.8 in five taps, in fixed point summing to 1024; edges repeat.
    static constexpr int weights[] = {23, 234, 510, 234, 23};
    // Each neighbour counts by its opacity, so a transparent pixel's hidden color never pulls a
    // visible one; without alpha every pixel counts fully, and the blur is the plain Gaussian.
    const auto opacity = [alpha](typename P::Pixel p) { return alpha ? P::alpha(p) : 1; };
    // Horizontal sums per channel (color times opacity, then opacity) in fixed point, kept for the
    // five rows the vertical pass reads, so memory stays a few rows whatever the image's size.
    constexpr int taps = 5, channels = 4;
    QList<qint64> ring(qsizetype(width) * channels * taps);
    int ringRows[taps] = {-1, -1, -1, -1, -1};
    const auto horizontalRow = [&](int y) -> const qint64 * {
        qint64 *out = ring.data() + qsizetype(y % taps) * width * channels;
        if (ringRows[y % taps] == y)
            return out;
        const auto *row = reinterpret_cast<const typename P::Pixel *>(source.constScanLine(y));
        for (int x = 0; x < width; ++x) {
            qint64 r = 0, g = 0, b = 0, a = 0;
            for (int k = -2; k <= 2; ++k) {
                const auto p = row[std::clamp(x + k, 0, width - 1)];
                const qint64 w = qint64(weights[k + 2]) * opacity(p);
                r += w * P::red(p);
                g += w * P::green(p);
                b += w * P::blue(p);
                a += w;
            }
            out[x * channels] = r;
            out[x * channels + 1] = g;
            out[x * channels + 2] = b;
            out[x * channels + 3] = a;
        }
        ringRows[y % taps] = y;
        return out;
    };
    QImage result(source.size(), source.format());
    result.setColorSpace(source.colorSpace());
    result.setDotsPerMeterX(source.dotsPerMeterX());
    result.setDotsPerMeterY(source.dotsPerMeterY());
    result.setDevicePixelRatio(source.devicePixelRatio());
    for (int y = 0; y < height; ++y) {
        const auto *row = reinterpret_cast<const typename P::Pixel *>(source.constScanLine(y));
        auto *out = reinterpret_cast<typename P::Pixel *>(result.scanLine(y));
        // The five distinct rows y-2 to y+2 (edges repeat) all fit the ring at once.
        const qint64 *rows[taps];
        for (int k = -2; k <= 2; ++k)
            rows[k + 2] = horizontalRow(std::clamp(y + k, 0, height - 1));
        for (int x = 0; x < width; ++x) {
            const auto p = row[x];
            qint64 blurred[channels] = {0, 0, 0, 0};
            for (int k = 0; k < taps; ++k)
                for (int c = 0; c < channels; ++c)
                    blurred[c] += weights[k] * rows[k][x * channels + c];
            // A transparent pixel shows nothing to sharpen. A visible one always counts itself, so
            // its weights never sum to zero.
            if (opacity(p) == 0) {
                out[x] = p;
                continue;
            }
            const int original[3] = {P::red(p), P::green(p), P::blue(p)};
            int sharpened[3];
            for (int c = 0; c < 3; ++c) {
                const double blur = double(blurred[c]) / double(blurred[3]);
                const double difference = original[c] - blur;
                sharpened[c] = std::abs(difference) < threshold
                                   ? original[c]
                                   : std::clamp(int(std::lround(original[c] + amount * difference)), 0, P::max);
            }
            out[x] = P::make(sharpened[0], sharpened[1], sharpened[2], P::alpha(p));
        }
    }
    return result;
}

}

QImage sharpenForOutput(const QImage &image, OutputSharpening level) {
    // The mask's strength per level, and the smallest difference it acts on, out of 255.
    static constexpr double amounts[] = {0.0, 0.35, 0.7, 1.2};
    constexpr int threshold = 3;
    const int index = int(level);
    if (image.isNull() || index <= 0 || index > maximumOutputSharpening)
        return image;
    return isHighBitDepth(image) ? sharpenPixels<Pixels16>(image, amounts[index], threshold)
                                 : sharpenPixels<Pixels8>(image, amounts[index], threshold);
}

QImage fitLongEdge(const QImage &image, int longEdge) {
    const int longest = std::max(image.width(), image.height());
    if (longEdge <= 0 || longest <= longEdge)
        return image;
    const auto scaled = [&](int side) { return std::max(1, int(std::lround(double(side) * longEdge / longest))); };
    return image.scaled(scaled(image.width()), scaled(image.height()), Qt::IgnoreAspectRatio,
                        Qt::SmoothTransformation);
}

bool writePhoto(const QImage &image, const QString &path, bool replace, int jpegQuality, ExportProfile profile,
                bool highBitDepth) {
    const QString suffix = exportSuffix(path);
    if (image.isNull() || suffix.isEmpty())
        return false;
    return writeExportFile(
        [&](QIODevice &device) { return encodePhoto(image, device, suffix, jpegQuality, profile, {}, highBitDepth); },
        path, replace);
}

bool fitsExportFormat(const QSize &size, const QString &path) {
    if (exportSuffix(path) != "avif")
        return true;
    return size.width() <= maximumAvifSide && size.height() <= maximumAvifSide &&
           qint64(size.width()) * size.height() <= maximumAvifPixels;
}

bool encodesMetadata(const QString &path) {
    const QString suffix = exportSuffix(path);
    return suffix == "avif" || suffix == "jxl";
}

QByteArray encodePhotoBytes(const QImage &image, const QString &path, int jpegQuality, ExportProfile profile,
                            const EncodedMetadata &metadata, bool highBitDepth) {
    const QString suffix = exportSuffix(path);
    if (image.isNull() || suffix.isEmpty())
        return {};
    QByteArray bytes;
    QBuffer buffer(&bytes);
    if (!buffer.open(QIODevice::WriteOnly) || !encodePhoto(image, buffer, suffix, jpegQuality, profile, metadata, highBitDepth))
        return {};
    return bytes;
}

bool writePhotoBytes(const QByteArray &bytes, const QString &path, bool replace) {
    return !exportSuffix(path).isEmpty() && writeFileBytes(bytes, path, replace);
}

bool writeFileBytes(const QByteArray &bytes, const QString &path, bool replace) {
    if (bytes.isEmpty())
        return false;
    return writeExportFile([&](QIODevice &device) { return device.write(bytes) == bytes.size(); }, path, replace);
}

mode_t newFileMode() {
    QFile status(QStringLiteral("/proc/self/status"));
    if (status.open(QIODevice::ReadOnly)) {
        for (const QByteArray &line : status.readAll().split('\n')) {
            if (!line.startsWith("Umask:"))
                continue;
            bool ok = false;
            const uint mask = line.mid(6).trimmed().toUInt(&ok, 8);
            if (ok)
                return 0666 & ~mode_t(mask);
        }
    }
    return 0644;
}

bool sameFile(const QString &first, const QString &second) {
    if (QFileInfo(first).absoluteFilePath() == QFileInfo(second).absoluteFilePath())
        return true;
    struct stat a{}, b{};
    return stat(QFile::encodeName(first).constData(), &a) == 0 &&
        stat(QFile::encodeName(second).constData(), &b) == 0 &&
        a.st_dev == b.st_dev && a.st_ino == b.st_ino;
}
