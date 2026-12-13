#include "test_helpers.h"

#include "editor/photolistmodel.h"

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
#include <cstring>
#include <cmath>
#include <libraw/libraw.h>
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
QString photoKey(const PhotoListModel *model, const QString &path) {
    return model->index(model->rowForPath(path), 0).data(PhotoListModel::KeyRole).toString();
}

QList<PhotoListModel::Entry> entries(const QStringList &paths) {
    QList<PhotoListModel::Entry> result;
    for (const auto &path : paths)
        result.append({path, path});
    return result;
}

QQuickItem *item(QQuickItem *from, const QString &name) {
    for (auto *child : from->childItems()) {
        if (child->objectName() == name)
            return child;
        if (auto *found = item(child, name))
            return found;
    }
    return nullptr;
}

QRectF sceneRect(const QQuickItem *item) {
    return QRectF(item->mapToScene(QPointF(0, 0)), QSizeF(item->width(), item->height()));
}

bool cropLaidOut(QQuickItem *root) {
    auto *crop = item(root, "cropOverlay");
    auto *panel = item(root, "cropPanel");
    auto *adjustments = item(root, "adjustmentPanel");
    return crop && panel && crop->isVisible() && panel->isVisible() && crop->width() > 0 && panel->width() > 0 &&
           (!adjustments || !adjustments->isVisible()) && !sceneRect(crop).intersects(sceneRect(panel));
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

QByteArray syntheticDcp(const QMap<quint16, DcpTag> &tags, bool bigEndian) {
    auto put16 = [bigEndian](QByteArray &out, quint16 v) {
        uchar b[2];
        bigEndian ? qToBigEndian(v, b) : qToLittleEndian(v, b);
        out.append(reinterpret_cast<const char *>(b), 2);
    };
    auto put32 = [bigEndian](QByteArray &out, quint32 v) {
        uchar b[4];
        bigEndian ? qToBigEndian(v, b) : qToLittleEndian(v, b);
        out.append(reinterpret_cast<const char *>(b), 4);
    };
    QByteArray header(bigEndian ? "MMCR" : "IIRC");
    put32(header, 8);
    QByteArray directory;
    put16(directory, quint16(tags.size()));
    const qsizetype dataStart = 8 + 2 + tags.size() * 12 + 4;
    QByteArray data;
    for (auto it = tags.cbegin(); it != tags.cend(); ++it) {
        const DcpTag &tag = it.value();
        QByteArray value;
        quint32 count = 0;
        if (tag.type == 2) {
            value = tag.text + '\0';
            count = quint32(value.size());
        } else {
            for (double v : tag.values) {
                switch (tag.type) {
                case 1: value.append(char(quint8(v))); break;
                case 3: put16(value, quint16(v)); break;
                case 4: put32(value, quint32(v)); break;
                case 10:
                    put32(value, quint32(qint32(std::lround(v * 10000))));
                    put32(value, 10000);
                    break;
                case 11: {
                    const float f = float(v);
                    quint32 bits;
                    std::memcpy(&bits, &f, 4);
                    put32(value, bits);
                    break;
                }
                default: qFatal("syntheticDcp: unsupported type %d", tag.type);
                }
            }
            count = quint32(tag.values.size());
        }
        put16(directory, it.key());
        put16(directory, tag.type);
        put32(directory, count);
        if (value.size() <= 4) {
            directory.append(value.leftJustified(4, '\0'));
        } else {
            put32(directory, quint32(dataStart + data.size()));
            data.append(value);
            if (data.size() % 2)
                data.append('\0');
        }
    }
    put32(directory, 0);
    return header + directory + data;
}

bool writeSyntheticDng(const QString &path, const SyntheticDng &dng) {
    std::unique_ptr<TIFF, decltype(&TIFFClose)> tiff(TIFFOpen(QFile::encodeName(path).constData(), "w"), &TIFFClose);
    if (!tiff)
        return false;
    TIFF *t = tiff.get();
    const int samples = dng.linear ? 3 : 1;
    const quint8 version[4] = {1, 4, 0, 0};
    const quint16 repeat[2] = {2, 2};
    const float matrix[9] = {1.0f, -0.3f, -0.1f, -0.4f, 1.3f, 0.1f, -0.1f, 0.2f, 0.6f};
    const float neutral[3] = {0.5f, 1.0f, 0.7f};
    const uint32_t white = 4095;
    bool ok = TIFFSetField(t, TIFFTAG_SUBFILETYPE, 0) && TIFFSetField(t, TIFFTAG_IMAGEWIDTH, dng.width) &&
              TIFFSetField(t, TIFFTAG_IMAGELENGTH, dng.height) && TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, 16) &&
              TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, samples) &&
              TIFFSetField(t, TIFFTAG_COMPRESSION, COMPRESSION_NONE) &&
              TIFFSetField(t, TIFFTAG_PHOTOMETRIC, dng.linear ? 34892 : 32803) &&
              TIFFSetField(t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG) &&
              TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, dng.height) &&
              TIFFSetField(t, TIFFTAG_ORIENTATION, dng.orientation) && TIFFSetField(t, TIFFTAG_MAKE, "Testmaker") &&
              TIFFSetField(t, TIFFTAG_MODEL, "Bayer 1") && TIFFSetField(t, TIFFTAG_DNGVERSION, version) &&
              TIFFSetField(t, TIFFTAG_DNGBACKWARDVERSION, version) &&
              TIFFSetField(t, TIFFTAG_UNIQUECAMERAMODEL, dng.camera.constData()) &&
              TIFFSetField(t, TIFFTAG_COLORMATRIX1, 9, matrix) && TIFFSetField(t, TIFFTAG_CALIBRATIONILLUMINANT1, 21) &&
              TIFFSetField(t, TIFFTAG_ASSHOTNEUTRAL, 3, neutral) && TIFFSetField(t, TIFFTAG_WHITELEVEL, 1, &white);
    if (!dng.linear)
        ok = ok && TIFFSetField(t, TIFFTAG_CFAREPEATPATTERNDIM, repeat) &&
             TIFFSetField(t, TIFFTAG_CFAPATTERN, 4, dng.pattern.data());
    const bool table = dng.blackRows > 0 && dng.blackColumns > 0;
    const auto blackAt = [&](int x, int y) {
        return table ? dng.blackTable[(y % dng.blackRows) * dng.blackColumns + x % dng.blackColumns]
                     : dng.black[(y % 2) * 2 + x % 2];
    };
    const bool oneBlack = !table && (dng.linear || (dng.black[0] == dng.black[1] && dng.black[0] == dng.black[2] &&
                                                    dng.black[0] == dng.black[3]));
    const quint16 tableRepeat[2] = {quint16(dng.blackRows), quint16(dng.blackColumns)};
    if (table)
        ok = ok && TIFFSetField(t, TIFFTAG_BLACKLEVELREPEATDIM, tableRepeat) &&
             TIFFSetField(t, TIFFTAG_BLACKLEVEL, uint32_t(dng.blackTable.size()), dng.blackTable.constData());
    else
        ok = ok && (oneBlack ? TIFFSetField(t, TIFFTAG_BLACKLEVEL, 1, dng.black.data())
                             : TIFFSetField(t, TIFFTAG_BLACKLEVELREPEATDIM, repeat) &&
                                   TIFFSetField(t, TIFFTAG_BLACKLEVEL, 4, dng.black.data()));
    if (dng.margin > 0) {
        const uint32_t area[4] = {uint32_t(dng.margin), uint32_t(dng.margin), uint32_t(dng.height - dng.margin),
                                  uint32_t(dng.width - dng.margin)};
        ok = ok && TIFFSetField(t, TIFFTAG_ACTIVEAREA, area);
    }
    QList<quint16> row(qsizetype(dng.width) * samples);
    for (int y = 0; ok && y < dng.height; ++y) {
        for (int x = 0; x < dng.width; ++x)
            for (int s = 0; s < samples; ++s)
                row[x * samples + s] = quint16(blackAt(x - dng.margin + 720, y - dng.margin + 720) +
                                               (x * 37 + y * 91 + s * 500) % 4000);
        ok = TIFFWriteScanline(t, row.data(), y, 0) == 1;
    }
    return ok;
}

DngRead readDng(const QString &path) {
    DngRead read;
    auto raw = std::make_unique<LibRaw>();
    if (raw->open_file(QFile::encodeName(path).constData()) != LIBRAW_SUCCESS || raw->unpack() != LIBRAW_SUCCESS)
        return read;
    const auto &sizes = raw->imgdata.sizes;
    const auto &color = raw->imgdata.color;
    read.visible = QSize(sizes.width, sizes.height);
    read.flip = sizes.flip;
    read.colors = raw->imgdata.idata.colors;
    read.filters = raw->imgdata.idata.filters;
    for (int k = 0; k < 4; ++k) {
        const int row = k / 2, col = k % 2;
        read.pattern += QString::number(raw->COLOR(row, col));
        int level = int(color.black + color.cblack[raw->COLOR(row, col)]);
        if (color.cblack[4] && color.cblack[5])
            level += int(color.cblack[6 + (row % color.cblack[4]) * color.cblack[5] + col % color.cblack[5]]);
        read.black[k] = level;
    }
    read.maximum = color.maximum;
    for (int i = 0; i < 3; ++i) {
        read.camMul[i] = color.cam_mul[i];
        for (int j = 0; j < 3; ++j)
            read.matrix[i * 3 + j] = color.cam_xyz[i][j];
    }
    if (const ushort *mosaic = raw->imgdata.rawdata.raw_image) {
        const int pitch = sizes.raw_pitch / 2;
        for (int y = 0; y < sizes.height; ++y)
            for (int x = 0; x < sizes.width; ++x)
                read.visibleSamples << mosaic[qsizetype(y + sizes.top_margin) * pitch + x + sizes.left_margin];
    }
    TIFFSetWarningHandler(nullptr);
    std::unique_ptr<TIFF, decltype(&TIFFClose)> tiff(TIFFOpen(QFile::encodeName(path).constData(), "r"), &TIFFClose);
    if (!tiff)
        return read;
    TIFFGetFieldDefaulted(tiff.get(), TIFFTAG_ORIENTATION, &read.orientation);
    float *origin = nullptr, *extent = nullptr;
    if (TIFFGetField(tiff.get(), TIFFTAG_DEFAULTCROPORIGIN, &origin) &&
        TIFFGetField(tiff.get(), TIFFTAG_DEFAULTCROPSIZE, &extent))
        read.defaultCrop = QRectF(origin[0], origin[1], extent[0], extent[1]);
    uint32_t xmpSize = 0;
    const char *xmp = nullptr;
    if (TIFFGetField(tiff.get(), TIFFTAG_XMLPACKET, &xmpSize, &xmp))
        read.xmp = QByteArray(xmp, xmpSize);
    const char *software = nullptr;
    if (TIFFGetField(tiff.get(), TIFFTAG_SOFTWARE, &software))
        read.software = QString::fromUtf8(software);
    read.ok = true;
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
