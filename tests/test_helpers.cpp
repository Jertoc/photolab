#include "test_helpers.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QBuffer>
#include <QFileInfo>
#include <QImage>
#include <QtEndian>
#include <QJsonDocument>
#include <QQuickItem>
#include <QRegularExpression>

#include <avif/avif.h>
#include <jxl/decode.h>
#include <memory>
#include <tiffio.h>

namespace photolab_test {

bool write(const QString &path, const QByteArray &contents) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size();
}

TiffRead readTiffWithLibtiff(const QString &path) {
    TiffRead read;
    TIFFSetWarningHandler(nullptr);
    TIFF *tiff = TIFFOpen(QFile::encodeName(path).constData(), "r");
    if (!tiff)
        return read;
    uint32_t width = 0, height = 0;
    uint16_t bits = 0, samples = 0, photometric = 0, compression = 0;
    TIFFGetField(tiff, TIFFTAG_IMAGEWIDTH, &width);
    TIFFGetField(tiff, TIFFTAG_IMAGELENGTH, &height);
    TIFFGetFieldDefaulted(tiff, TIFFTAG_BITSPERSAMPLE, &bits);
    TIFFGetFieldDefaulted(tiff, TIFFTAG_SAMPLESPERPIXEL, &samples);
    TIFFGetField(tiff, TIFFTAG_PHOTOMETRIC, &photometric);
    TIFFGetFieldDefaulted(tiff, TIFFTAG_COMPRESSION, &compression);
    read.size = QSize(int(width), int(height));
    read.bitsPerSample = bits;
    read.samplesPerPixel = samples;
    read.photometric = photometric;
    read.compression = compression;
    void *dngVersion = nullptr;
    read.dng = TIFFGetField(tiff, TIFFTAG_DNGVERSION, &dngVersion) != 0;
    uint32_t iccLength = 0;
    void *icc = nullptr;
    if (TIFFGetField(tiff, TIFFTAG_ICCPROFILE, &iccLength, &icc) && icc)
        read.iccProfile = QByteArray(static_cast<const char *>(icc), qsizetype(iccLength));
    QList<uint32_t> raster(qsizetype(width) * height);
    if (width > 0 && height > 0 && TIFFReadRGBAImageOriented(tiff, width, height, raster.data(), ORIENTATION_TOPLEFT, 0)) {
        read.pixels = QImage(int(width), int(height), QImage::Format_RGB32);
        for (uint32_t y = 0; y < height; ++y)
            for (uint32_t x = 0; x < width; ++x) {
                const uint32_t p = raster[qsizetype(y) * width + x];
                read.pixels.setPixel(int(x), int(y), qRgb(TIFFGetR(p), TIFFGetG(p), TIFFGetB(p)));
            }
        read.ok = true;
    }
    do
        ++read.directories;
    while (TIFFReadDirectory(tiff));
    TIFFClose(tiff);
    return read;
}

int lines(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll().count('\n') : 0;
}

// The window's item with this objectName. What a Repeater, ListView or Loader
// makes isn't a QObject child of the window, so findChild never finds it; walk
// the items instead. Popups aren't items: find those with findChild.
QQuickItem *item(QQuickItem *from, const QString &name) {
    for (auto *child : from->childItems()) {
        if (child->objectName() == name)
            return child;
        if (auto *found = item(child, name))
            return found;
    }
    return nullptr;
}

// A hyprctl that answers with response.json beside it and counts its calls.
QString fakeHyprctl(const QString &directory) {
    const QString command = directory + "/hyprctl";
    write(command, "#!/bin/bash\necho >> '" + directory.toUtf8() + "/calls'\ncat '" + directory.toUtf8()
                       + "/response.json'\n");
    QFile::setPermissions(command, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    return command;
}

QJsonObject readCatalog(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject();
}

// The placeholders in a text, sorted: %1 to %99, and the count (%n, %Ln).
QStringList placeholders(const QString &text) {
    static const QRegularExpression placeholder("%L?(?:[1-9][0-9]?|n)");
    QStringList found;
    for (auto it = placeholder.globalMatch(text); it.hasNext();)
        found << it.next().captured();
    found.sort();
    return found;
}

// Every text the sources hand to qsTr() or tr(), and whether a call passes it
// a count. It walks the code a token at a time, so a string never hides a
// comment or the other way round, C++'s adjacent literals join, and QML's
// single quotes count. A text that isn't a literal can't be in a catalog.
QMap<QString, bool> translatables(const QString &folder, QStringList *problems) {
    QMap<QString, bool> found;
    QDirIterator sources(folder, {"*.qml", "*.js", "*.cpp", "*.h"}, QDir::Files, QDirIterator::Subdirectories);
    while (sources.hasNext()) {
        const QFileInfo info(sources.next());
        QFile file(info.filePath());
        if (!file.open(QIODevice::ReadOnly))
            continue;
        const QString code = QString::fromUtf8(file.readAll());
        qsizetype i = 0;
        auto literal = [&](QString *text) {
            const QChar quote = code[i++];
            for (; i < code.size() && code[i] != quote; ++i) {
                if (code[i] == '\\' && i + 1 < code.size()) {
                    const QChar escaped = code[++i];
                    const int digits = escaped == 'u' ? 4 : escaped == 'x' ? 2 : 0;
                    bool hex = false;
                    const ushort unit = code.mid(i + 1, digits).toUShort(&hex, 16);
                    if (digits && hex) {
                        *text += QChar(unit);
                        i += digits;
                    } else {
                        *text += escaped == 'n' ? QChar('\n') : escaped == 't' ? QChar('\t') : escaped;
                    }
                } else {
                    *text += code[i];
                }
            }
            ++i;
        };
        auto skipSpace = [&] {
            while (i < code.size() && code[i].isSpace())
                ++i;
        };
        while (i < code.size()) {
            const QChar c = code[i];
            if (code.mid(i, 2) == "//") {
                i = code.indexOf('\n', i);
                if (i < 0)
                    break;
            } else if (code.mid(i, 2) == "/*") {
                i = code.indexOf("*/", i + 2);
                if (i < 0)
                    break;
                i += 2;
            } else if (c == '"' || c == '\'') {
                QString skipped;
                literal(&skipped);
            } else if (c.isLetter() || c == '_') {
                const qsizetype start = i;
                while (i < code.size() && (code[i].isLetterOrNumber() || code[i] == '_'))
                    ++i;
                const QString word = code.mid(start, i - start);
                skipSpace();
                // QT_TR_NOOP marks text a table holds and the UI translates later.
                if ((word != "qsTr" && word != "tr" && word != "QT_TR_NOOP") || i >= code.size() || code[i] != '(')
                    continue;
                ++i;
                skipSpace();
                if (i >= code.size() || (code[i] != '"' && code[i] != '\'')) {
                    *problems << info.fileName() + ": not a literal: " + code.mid(start, 40);
                    continue;
                }
                QString text;
                do {
                    literal(&text);
                    skipSpace();
                } while (i < code.size() && code[i] == '"');
                // The arguments after the text, to the call's closing parenthesis.
                int depth = 0, commas = 0;
                while (i < code.size()) {
                    const QChar d = code[i];
                    if (d == '"' || d == '\'') {
                        QString skipped;
                        literal(&skipped);
                        continue;
                    }
                    if (d == '(' || d == '[' || d == '{')
                        ++depth;
                    else if ((d == ')' || d == ']' || d == '}') && depth-- == 0)
                        break;
                    else if (d == ',' && depth == 0)
                        ++commas;
                    ++i;
                }
                found[text] = found.value(text) || commas >= 2;
            } else {
                ++i;
            }
        }
    }
    return found;
}


QByteArray exifOrientation(int orientation, bool littleEndian, int type, int count) {
    QByteArray tiff(8 + 2 + 12 + 4, '\0');
    auto *data = reinterpret_cast<uchar *>(tiff.data());
    const auto put16 = [&](int at, quint16 value) {
        littleEndian ? qToLittleEndian(value, data + at) : qToBigEndian(value, data + at);
    };
    const auto put32 = [&](int at, quint32 value) {
        littleEndian ? qToLittleEndian(value, data + at) : qToBigEndian(value, data + at);
    };
    data[0] = data[1] = littleEndian ? 'I' : 'M';
    put16(2, 42);
    put32(4, 8);
    put16(8, 1);
    put16(10, 0x0112);
    put16(12, quint16(type));
    put32(14, quint32(count));
    put16(18, quint16(orientation));
    return tiff;
}

namespace {
quint32 pngCrc(const QByteArray &bytes) {
    quint32 crc = 0xffffffffu;
    for (const char byte : bytes) {
        crc ^= uchar(byte);
        for (int bit = 0; bit < 8; ++bit)
            crc = crc & 1 ? 0xedb88320u ^ (crc >> 1) : crc >> 1;
    }
    return crc ^ 0xffffffffu;
}
} // namespace

bool writePngWithExif(const QImage &image, const QString &path, const QByteArray &tiff, bool late) {
    QByteArray png;
    QBuffer buffer(&png);
    if (!buffer.open(QIODevice::WriteOnly) || !image.save(&buffer, "png"))
        return false;
    QByteArray chunk(4, '\0');
    qToBigEndian(quint32(tiff.size()), chunk.data());
    const QByteArray body = "eXIf" + tiff;
    chunk += body;
    QByteArray crc(4, '\0');
    qToBigEndian(pngCrc(body), crc.data());
    chunk += crc;
    // The signature and IHDR take 33 bytes; IEND is the last 12.
    png.insert(late ? png.size() - 12 : 33, chunk);
    return write(path, png);
}

int jpegLuminanceDc(const QByteArray &jpeg) {
    // Segments after SOI: FF, marker, a big-endian length that includes itself, then the data.
    qsizetype at = 2;
    while (at + 4 <= jpeg.size() && uchar(jpeg[at]) == 0xff) {
        const uchar marker = uchar(jpeg[at + 1]);
        const int length = uchar(jpeg[at + 2]) << 8 | uchar(jpeg[at + 3]);
        if (marker == 0xdb && length >= 3 + 64 && at + 2 + length <= jpeg.size() && (uchar(jpeg[at + 4]) >> 4) == 0)
            return uchar(jpeg[at + 5]);
        if (marker == 0xda || length < 2)
            return -1;
        at += 2 + length;
    }
    return -1;
}

ModernRead readAvifWithLibavif(const QString &path) {
    ModernRead read;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return read;
    const QByteArray bytes = file.readAll();
    std::unique_ptr<avifDecoder, decltype(&avifDecoderDestroy)> decoder(avifDecoderCreate(), &avifDecoderDestroy);
    if (!decoder ||
        avifDecoderSetIOMemory(decoder.get(), reinterpret_cast<const uint8_t *>(bytes.constData()),
                               size_t(bytes.size())) != AVIF_RESULT_OK ||
        avifDecoderParse(decoder.get()) != AVIF_RESULT_OK || avifDecoderNextImage(decoder.get()) != AVIF_RESULT_OK)
        return read;
    const avifImage *image = decoder->image;
    read.alpha = image->alphaPlane != nullptr;
    read.depth = int(image->depth);
    read.iccProfile = QByteArray(reinterpret_cast<const char *>(image->icc.data), qsizetype(image->icc.size));
    read.pixels = QImage(int(image->width), int(image->height), QImage::Format_RGBA8888);
    avifRGBImage rgb;
    avifRGBImageSetDefaults(&rgb, image);
    rgb.format = AVIF_RGB_FORMAT_RGBA;
    rgb.depth = 8;
    rgb.pixels = read.pixels.bits();
    rgb.rowBytes = uint32_t(read.pixels.bytesPerLine());
    read.ok = image->depth == 8 && avifImageYUVToRGB(image, &rgb) == AVIF_RESULT_OK;
    return read;
}

ModernRead readJxlWithLibjxl(const QString &path) {
    ModernRead read;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return read;
    const QByteArray bytes = file.readAll();
    std::unique_ptr<JxlDecoder, decltype(&JxlDecoderDestroy)> decoder(JxlDecoderCreate(nullptr), &JxlDecoderDestroy);
    if (!decoder ||
        JxlDecoderSubscribeEvents(decoder.get(), JXL_DEC_BASIC_INFO | JXL_DEC_COLOR_ENCODING | JXL_DEC_FULL_IMAGE) !=
            JXL_DEC_SUCCESS ||
        JxlDecoderSetInput(decoder.get(), reinterpret_cast<const uint8_t *>(bytes.constData()), size_t(bytes.size())) !=
            JXL_DEC_SUCCESS)
        return read;
    JxlDecoderCloseInput(decoder.get());
    const JxlPixelFormat format{4, JXL_TYPE_UINT8, JXL_NATIVE_ENDIAN, 0};
    for (;;) {
        const JxlDecoderStatus status = JxlDecoderProcessInput(decoder.get());
        if (status == JXL_DEC_BASIC_INFO) {
            JxlBasicInfo info;
            if (JxlDecoderGetBasicInfo(decoder.get(), &info) != JXL_DEC_SUCCESS)
                return read;
            read.alpha = info.alpha_bits > 0;
            read.depth = int(info.bits_per_sample);
            read.pixels = QImage(int(info.xsize), int(info.ysize), QImage::Format_RGBA8888);
        } else if (status == JXL_DEC_COLOR_ENCODING) {
            size_t size = 0;
            if (JxlDecoderGetICCProfileSize(decoder.get(), JXL_COLOR_PROFILE_TARGET_DATA, &size) != JXL_DEC_SUCCESS)
                return read;
            read.iccProfile.resize(qsizetype(size));
            if (JxlDecoderGetColorAsICCProfile(decoder.get(), JXL_COLOR_PROFILE_TARGET_DATA,
                                               reinterpret_cast<uint8_t *>(read.iccProfile.data()),
                                               size) != JXL_DEC_SUCCESS)
                return read;
        } else if (status == JXL_DEC_NEED_IMAGE_OUT_BUFFER) {
            size_t size = 0;
            if (JxlDecoderImageOutBufferSize(decoder.get(), &format, &size) != JXL_DEC_SUCCESS ||
                size != size_t(read.pixels.sizeInBytes()) ||
                JxlDecoderSetImageOutBuffer(decoder.get(), &format, read.pixels.bits(), size) != JXL_DEC_SUCCESS)
                return read;
        } else if (status == JXL_DEC_FULL_IMAGE) {
            continue;
        } else if (status == JXL_DEC_SUCCESS) {
            read.ok = !read.pixels.isNull();
            return read;
        } else {
            return read;
        }
    }
}

} // namespace photolab_test
