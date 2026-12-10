#include "photo_io.h"

#include <QColorSpace>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QImageWriter>
#include <QSaveFile>
#include <avif/avif.h>
#include <libraw/libraw.h>
#include <memory>
#include <sys/stat.h>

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

QImage readAvif(const QString &path) {
    std::unique_ptr<avifDecoder, decltype(&avifDecoderDestroy)> decoder(
        avifDecoderCreate(), &avifDecoderDestroy);
    if (!decoder || avifDecoderSetIOFile(decoder.get(), QFile::encodeName(path).constData()) != AVIF_RESULT_OK ||
        avifDecoderParse(decoder.get()) != AVIF_RESULT_OK ||
        avifDecoderNextImage(decoder.get()) != AVIF_RESULT_OK)
        return {};

    const avifImage *photo = decoder->image;
    QImage image(int(photo->width), int(photo->height), QImage::Format_RGBA8888);
    if (image.isNull())
        return {};
    avifRGBImage rgb{};
    avifRGBImageSetDefaults(&rgb, photo);
    rgb.format = AVIF_RGB_FORMAT_RGBA;
    rgb.depth = 8;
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

const QStringList &rawPhotoExtensions() {
    static const QStringList extensions{"3fr", "arw", "cr2", "cr3", "crw", "dcr", "dng", "erf", "iiq", "kdc",
                                        "mef", "mos", "mrw", "nef", "nrw", "orf", "pef", "raf", "raw", "rw2",
                                        "rwl", "sr2", "srf", "srw", "x3f"};
    return extensions;
}

QImage readPhoto(const QString &path) {
    // Qt's default 256 MiB decode limit rejects photos above about 64 MP as RGB32. Allow up to 4 GiB,
    // about 1,000 MP, so large sensor and stitched photos open. Set once; the limit is process-wide.
    static const bool limitSet = (QImageReader::setAllocationLimit(4096), true);
    Q_UNUSED(limitSet);
    QImageReader reader(path);
    reader.setAutoTransform(true);
    QImage image;
    if (!rawPhotoExtensions().contains(QFileInfo(path).suffix().toLower()))
        image = reader.read();
    if (image.isNull() && isAvif(path)) {
        image = readAvif(path);
    } else if (image.isNull()) {
        LibRaw raw;
        raw.imgdata.params.output_color = 1;
        raw.imgdata.params.output_bps = 8;
        raw.imgdata.params.no_auto_bright = 1;
        raw.imgdata.params.use_camera_wb = 1;
        if (raw.open_file(QFile::encodeName(path).constData()) != LIBRAW_SUCCESS ||
            raw.unpack() != LIBRAW_SUCCESS || raw.dcraw_process() != LIBRAW_SUCCESS)
            return {};
        std::unique_ptr<libraw_processed_image_t, decltype(&LibRaw::dcraw_clear_mem)> pixels(
            raw.dcraw_make_mem_image(), &LibRaw::dcraw_clear_mem);
        if (!pixels || pixels->type != LIBRAW_IMAGE_BITMAP || pixels->colors != 3 || pixels->bits != 8)
            return {};
        image = QImage(pixels->data, pixels->width, pixels->height,
                       pixels->width * 3, QImage::Format_RGB888).copy();
    }
    if (image.colorSpace().isValid())
        image.convertToColorSpace(QColorSpace::SRgb);
    else
        image.setColorSpace(QColorSpace::SRgb);
    return image;
}

bool writePhoto(const QImage &image, const QString &path) {
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (image.isNull() || (suffix != "jpg" && suffix != "jpeg" && suffix != "png"))
        return false;
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly))
        return false;
    QImageWriter writer(&file, suffix.toLatin1());
    if (suffix != "png")
        writer.setQuality(95);
    return writer.write(image) && file.commit();
}

bool sameFile(const QString &first, const QString &second) {
    if (QFileInfo(first).absoluteFilePath() == QFileInfo(second).absoluteFilePath())
        return true;
    struct stat a{}, b{};
    return stat(QFile::encodeName(first).constData(), &a) == 0 &&
        stat(QFile::encodeName(second).constData(), &b) == 0 &&
        a.st_dev == b.st_dev && a.st_ino == b.st_ino;
}
