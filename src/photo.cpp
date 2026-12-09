#include "photo.h"

#include <QColorSpace>
#include <QFileInfo>
#include <QImageReader>
#include <QImageWriter>
#include <QSaveFile>
#include <algorithm>
#include <avif/avif.h>
#include <cmath>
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

QImage readPhoto(const QString &path) {
    QImageReader reader(path);
    reader.setAutoTransform(true);
    const QStringList rawExtensions{"dng", "cr2", "cr3", "nef", "arw", "raf", "orf", "rw2", "pef"};
    QImage image;
    if (!rawExtensions.contains(QFileInfo(path).suffix().toLower()))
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

QSize rotatedSize(QSize size, int rotation) {
    if (rotation % 2)
        size.transpose();
    return size;
}

QImage cropPhoto(const QImage &image, const QRect &crop, QSize fullSize) {
    if (crop.isEmpty() || image.isNull())
        return image;
    // Round each boundary separately so the preview covers the same area as the export.
    const double scaleX = double(image.width()) / fullSize.width();
    const double scaleY = double(image.height()) / fullSize.height();
    const int x = std::clamp(qRound(crop.x() * scaleX), 0, image.width() - 1);
    const int y = std::clamp(qRound(crop.y() * scaleY), 0, image.height() - 1);
    const int right = qRound((crop.x() + crop.width()) * scaleX);
    const int bottom = qRound((crop.y() + crop.height()) * scaleY);
    return image.copy(x, y, std::max(1, right - x), std::max(1, bottom - y));
}

QImage developPhoto(const QImage &source, const Adjustments &edits) {
    if (source.isNull())
        return {};
    QImage image = source.convertToFormat(QImage::Format_ARGB32);
    if (image.isNull())
        return {};
    const auto &v = edits.values;
    const double exposure = std::exp2(v[Adjustments::Exposure] / 100.0);
    const double contrast = 1 + v[Adjustments::Contrast] / 125.0;
    const double saturation = 1 + v[Adjustments::Saturation] / 100.0;
    const double warmth = v[Adjustments::Warmth] / 450.0;
    float tone[256];
    for (int i = 0; i < 256; ++i) {
        const double x = i / 255.0;
        const double linear = x <= 0.04045 ? x / 12.92 : std::pow((x + 0.055) / 1.055, 2.4);
        const double lit = linear * exposure;
        const double srgb = lit <= 0.0031308 ? lit * 12.92 : 1.055 * std::pow(lit, 1 / 2.4) - 0.055;
        tone[i] = (srgb - 0.5) * contrast + 0.5;
    }
    auto channel = [](double value) { return qRound(std::clamp(value, 0.0, 1.0) * 255); };
    for (int y = 0; y < image.height(); ++y) {
        auto *line = reinterpret_cast<QRgb *>(image.scanLine(y));
        for (int x = 0; x < image.width(); ++x) {
            const QRgb pixel = line[x];
            const double r = tone[qRed(pixel)], g = tone[qGreen(pixel)], b = tone[qBlue(pixel)];
            const double luma = 0.2126 * r + 0.7152 * g + 0.0722 * b;
            const double t = std::clamp(luma, 0.0, 1.0);
            const double lift = t * (1 - t) * 0.012 *
                (v[Adjustments::Shadows] * (1 - t) + v[Adjustments::Highlights] * t);
            line[x] = qRgba(channel(luma + (r - luma) * saturation + lift + warmth * t),
                            channel(luma + (g - luma) * saturation + lift),
                            channel(luma + (b - luma) * saturation + lift - warmth * t), qAlpha(pixel));
        }
    }
    if (edits.rotation)
        image = image.transformed(QTransform().rotate(edits.rotation * 90));
    return cropPhoto(image, edits.crop, rotatedSize(source.size(), edits.rotation));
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
