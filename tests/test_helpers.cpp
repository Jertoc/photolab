#include "test_helpers.h"

#include "editor/photolistmodel.h"
#include "imaging/adjustments.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QBuffer>
#include <QFileInfo>
#include <QColor>
#include <QImage>
#include <QtEndian>
#include <QJsonDocument>
#include <QQuickItem>
#include <QQuickWindow>
#include <QtQuickTest/quicktest.h>
#include <QRegularExpression>

#include <avif/avif.h>
#include <jxl/decode.h>
#include <algorithm>
#include <memory>
#include <cstring>
#include <cmath>
#include <libraw/libraw.h>
#include <tiffio.h>
#include <sys/stat.h>

namespace photolab_test {

TrashEnvironment::TrashEnvironment(const QString &root)
    : m_home(qgetenv("HOME")), m_data(qgetenv("XDG_DATA_HOME")), m_hadHome(qEnvironmentVariableIsSet("HOME")),
      m_hadData(qEnvironmentVariableIsSet("XDG_DATA_HOME")) {
    const QString home = QDir(root).filePath("home");
    const QString data = QDir(home).filePath("data");
    QDir().mkpath(data);
    qputenv("HOME", home.toUtf8());
    qputenv("XDG_DATA_HOME", data.toUtf8());
    m_trash = QDir(data).filePath("Trash");
}

TrashEnvironment::~TrashEnvironment() {
    m_hadHome ? qputenv("HOME", m_home) : qunsetenv("HOME");
    m_hadData ? qputenv("XDG_DATA_HOME", m_data) : qunsetenv("XDG_DATA_HOME");
}

QStringList TrashEnvironment::trashedFiles() const {
    QStringList names = QDir(QDir(m_trash).filePath("files")).entryList(QDir::Files | QDir::Hidden | QDir::System);
    names.sort();
    return names;
}

QString TrashEnvironment::trashedPath(const QString &name) const {
    QFile info(QDir(m_trash).filePath("info/" + name + ".trashinfo"));
    if (!info.open(QIODevice::ReadOnly))
        return {};
    const QStringList lines = QString::fromUtf8(info.readAll()).split('\n');
    if (lines.value(0).trimmed() != "[Trash Info]")
        return {};
    for (const auto &line : lines)
        if (line.startsWith("Path="))
            return QUrl::fromPercentEncoding(line.mid(5).trimmed().toUtf8());
    return {};
}

FileState fileState(const QString &path) {
    FileState state;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return state;
    state.bytes = file.readAll();
    struct stat status {};
    if (::stat(QFile::encodeName(path).constData(), &status) == 0)
        state.mtimeNs = qint64(status.st_mtim.tv_sec) * 1000000000 + status.st_mtim.tv_nsec;
    return state;
}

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

bool scrollIntoView(QQuickItem *item) {
    for (QQuickItem *parent = item->parentItem(); parent; parent = parent->parentItem()) {
        if (!parent->inherits("QQuickFlickable"))
            continue;
        auto *content = parent->property("contentItem").value<QQuickItem *>();
        if (!content)
            continue;
        const QRectF rect = item->mapRectToItem(content, QRectF(0, 0, item->width(), item->height()));
        const double top = parent->property("contentY").toDouble(), view = parent->height();
        if (rect.top() >= top && rect.bottom() <= top + view)
            continue;
        const double most = std::max(0.0, parent->property("contentHeight").toDouble() - view);
        parent->setProperty("contentY", std::clamp(rect.center().y() - view / 2, 0.0, most));
    }
    return true;
}

QRectF sceneRect(const QQuickItem *item) {
    return QRectF(item->mapToScene(QPointF(0, 0)), QSizeF(item->width(), item->height()));
}

bool cropLaidOut(QQuickItem *root) {
    auto *crop = item(root, "cropOverlay");
    auto *panel = item(root, "cropPanel");
    auto *adjustments = item(root, "adjustmentPanel");
    // A layout still to be polished leaves the geometry of the last crop: the tools where they were
    // then, beside a photo still sized for the adjustments and the filmstrip.
    return crop && panel && root->window() && !QQuickTest::qIsPolishScheduled(root->window()) && crop->isVisible() &&
           panel->isVisible() && crop->width() > 0 && panel->width() > 0 && (!adjustments || !adjustments->isVisible()) &&
           !sceneRect(crop).intersects(sceneRect(panel));
}

// A hyprctl that answers with response.json beside it and counts its calls.
QString fakeHyprctl(const QString &directory) {
    const QString command = directory + "/hyprctl";
    write(command, "#!/bin/bash\necho >> '" + directory.toUtf8() + "/calls'\ncat '" + directory.toUtf8()
                       + "/response.json'\n");
    QFile::setPermissions(command, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    return command;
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
            for (int s = 0; s < samples; ++s) {
                int value = (x * 37 + y * 91 + s * 500) % 4000;
                if (!dng.scene.isNull()) {
                    const QRgba64 c = dng.scene.pixelColor(std::clamp(x - dng.margin, 0, dng.scene.width() - 1),
                                                           std::clamp(y - dng.margin, 0, dng.scene.height() - 1))
                                          .rgba64();
                    const int channel = dng.linear ? s : dng.pattern[std::size_t((y % 2) * 2 + x % 2)];
                    value = int((channel == 0 ? c.red() : channel == 1 ? c.green() : c.blue()) * 4000 / 65535);
                }
                row[x * samples + s] = quint16(blackAt(x - dng.margin + 720, y - dng.margin + 720) + value);
            }
        ok = TIFFWriteScanline(t, row.data(), y, 0) == 1;
    }
    if (ok && !dng.preview.isNull()) {
        const QImage preview = dng.preview.convertToFormat(QImage::Format_RGB888);
        ok = TIFFWriteDirectory(t) && TIFFSetField(t, TIFFTAG_SUBFILETYPE, FILETYPE_REDUCEDIMAGE) &&
             TIFFSetField(t, TIFFTAG_IMAGEWIDTH, preview.width()) &&
             TIFFSetField(t, TIFFTAG_IMAGELENGTH, preview.height()) && TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, 8) &&
             TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, 3) && TIFFSetField(t, TIFFTAG_COMPRESSION, COMPRESSION_NONE) &&
             TIFFSetField(t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB) &&
             TIFFSetField(t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG) &&
             TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, preview.height());
        for (int y = 0; ok && y < preview.height(); ++y)
            ok = TIFFWriteScanline(t, const_cast<uchar *>(preview.constScanLine(y)), y, 0) == 1;
    }
    return ok;
}

QList<QRgb> calibrationPatches() {
    return {qRgb(245, 245, 245), qRgb(200, 200, 200), qRgb(160, 160, 160), qRgb(122, 122, 122),
            qRgb(85, 85, 85),    qRgb(52, 52, 52),    qRgb(20, 20, 20),    qRgb(175, 54, 60),
            qRgb(70, 148, 73),   qRgb(56, 61, 150),   qRgb(231, 199, 31),  qRgb(187, 86, 149),
            qRgb(8, 133, 161),   qRgb(214, 126, 44),  qRgb(194, 150, 130), qRgb(94, 60, 108)};
}

QImage calibrationChart(int side) {
    const auto patches = calibrationPatches();
    QImage chart(8 * side, 2 * side, QImage::Format_RGB32);
    for (int i = 0; i < patches.size(); ++i)
        for (int y = 0; y < side; ++y)
            for (int x = 0; x < side; ++x)
                chart.setPixel(i % 8 * side + x, i / 8 * side + y, patches[i]);
    return chart;
}

QImage calibrationCameraChart(int side) {
    const auto patches = calibrationPatches();
    const auto linear = [](int v) {
        const double x = v / 255.0;
        return x <= 0.04045 ? x / 12.92 : std::pow((x + 0.055) / 1.055, 2.4);
    };
    // linear sRGB to the camera: to XYZ (D65), through writeSyntheticDng's ColorMatrix1, each row
    // normalized as LibRaw normalizes its camera matrix so white stays white, then the as-shot neutral.
    // At 0.7 of full scale, so the lightest gray doesn't clip.
    const double toXyz[3][3] = {{0.4124, 0.3576, 0.1805}, {0.2126, 0.7152, 0.0722}, {0.0193, 0.1192, 0.9505}};
    const double colorMatrix[3][3] = {{1.0, -0.3, -0.1}, {-0.4, 1.3, 0.1}, {-0.1, 0.2, 0.6}};
    const double neutral[3] = {0.5, 1.0, 0.7};
    double toCamera[3][3];
    for (int r = 0; r < 3; ++r) {
        double sum = 0;
        for (int c = 0; c < 3; ++c) {
            toCamera[r][c] = 0;
            for (int k = 0; k < 3; ++k)
                toCamera[r][c] += colorMatrix[r][k] * toXyz[k][c];
            sum += toCamera[r][c];
        }
        for (int c = 0; c < 3; ++c)
            toCamera[r][c] *= neutral[r] / sum * 0.7;
    }
    QImage chart(8 * side, 2 * side, QImage::Format_RGBA64);
    for (int i = 0; i < patches.size(); ++i) {
        const double lin[3] = {linear(qRed(patches[i])), linear(qGreen(patches[i])), linear(qBlue(patches[i]))};
        quint16 cam[3];
        for (int r = 0; r < 3; ++r) {
            const double v = toCamera[r][0] * lin[0] + toCamera[r][1] * lin[1] + toCamera[r][2] * lin[2];
            cam[r] = quint16(std::clamp(std::lround(v * 65535), 0L, 65535L));
        }
        const QRgba64 camera = qRgba64(cam[0], cam[1], cam[2], 65535);
        for (int y = 0; y < side; ++y)
            for (int x = 0; x < side; ++x)
                chart.setPixelColor(i % 8 * side + x, i / 8 * side + y, QColor::fromRgba64(camera));
    }
    return chart;
}

std::array<double, 3> chartPatch(const QImage &image, int index) {
    const QImage rgb = image.convertToFormat(QImage::Format_RGBA64);
    const double width = rgb.width() / 8.0, height = rgb.height() / 2.0;
    const int left = int(std::ceil((index % 8 + 0.25) * width)), right = int(std::floor((index % 8 + 0.75) * width));
    const int top = int(std::ceil((index / 8 + 0.25) * height)), bottom = int(std::floor((index / 8 + 0.75) * height));
    std::array<double, 3> sum{};
    int count = 0;
    for (int y = top; y < std::max(bottom, top + 1); ++y)
        for (int x = left; x < std::max(right, left + 1); ++x) {
            const QRgba64 c = rgb.pixelColor(x, y).rgba64();
            sum[0] += c.red() / 257.0, sum[1] += c.green() / 257.0, sum[2] += c.blue() / 257.0;
            ++count;
        }
    return {sum[0] / count, sum[1] / count, sum[2] / count};
}

namespace {
// The HSV hue in degrees of a 0..255 color, and how saturated it is: 1 less the mean of the other two
// channels over the largest, which, unlike HSV's saturation, still moves when one channel is at 0.
std::pair<double, double> hueSaturation(const std::array<double, 3> &c) {
    const double high = std::max({c[0], c[1], c[2]}), low = std::min({c[0], c[1], c[2]}), chroma = high - low;
    if (chroma <= 0)
        return {0, 0};
    double hue = high == c[0] ? (c[1] - c[2]) / chroma : high == c[1] ? 2 + (c[2] - c[0]) / chroma : 4 + (c[0] - c[1]) / chroma;
    hue *= 60;
    return {hue < 0 ? hue + 360 : hue, 1 - (c[0] + c[1] + c[2] - high) / (2 * high)};
}
}  // namespace

QString calibrationMoves(const QImage &base, const QImage &calibrated, int control, int value, double grayTolerance) {
    constexpr int shadowTint = Adjustments::ShadowTint;
    if (control != shadowTint)
        for (int i = 0; i < calibrationGrays; ++i) {
            const auto before = chartPatch(base, i), after = chartPatch(calibrated, i);
            for (int c = 0; c < 3; ++c)
                if (std::abs(after[c] - before[c]) > grayTolerance)
                    return QString("gray %1 moved %2 in channel %3").arg(i).arg(after[c] - before[c]).arg(c);
        }
    if (control == shadowTint)
        return {};
    const int primary = (control - Adjustments::RedPrimaryHue) / 2;
    const bool saturation = (control - Adjustments::RedPrimaryHue) % 2;
    std::array<double, 3> moved{};
    for (int p = 0; p < 3; ++p) {
        const auto [hueBefore, satBefore] = hueSaturation(chartPatch(base, calibrationRed + p));
        const auto [hueAfter, satAfter] = hueSaturation(chartPatch(calibrated, calibrationRed + p));
        double turn = hueAfter - hueBefore;
        turn -= 360 * std::round(turn / 360);
        moved[std::size_t(p)] = saturation ? satAfter - satBefore : turn;
    }
    const double own = moved[std::size_t(primary)];
    if ((value > 0 ? own : -own) < (saturation ? 0.03 : 3) * std::abs(value) / 100)
        return QString("primary %1 moved %2").arg(primary).arg(own);
    for (int p = 0; p < 3; ++p)
        if (p != primary && std::abs(moved[std::size_t(p)]) >= std::abs(own))
            return QString("primary %1 moved %2, as far as primary %3's %4").arg(p).arg(moved[std::size_t(p)]).arg(primary).arg(own);
    return {};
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

namespace {
// Protobuf's wire format, enough for an ONNX model: varints, and length-delimited fields.
void varint(QByteArray &out, quint64 v) {
    do {
        const char low = char(v & 0x7f);
        v >>= 7;
        out.append(v ? char(low | 0x80) : low);
    } while (v);
}
void numberField(QByteArray &out, int field, quint64 v) {
    varint(out, quint64(field) << 3);
    varint(out, v);
}
void bytesField(QByteArray &out, int field, const QByteArray &bytes) {
    varint(out, (quint64(field) << 3) | 2);
    varint(out, quint64(bytes.size()));
    out.append(bytes);
}
// A float tensor's ValueInfoProto of shape.
QByteArray valueInfo(const QByteArray &name, const QList<qint64> &shape) {
    QByteArray dims;
    for (const qint64 d : shape) {
        QByteArray dim;
        numberField(dim, 1, quint64(d));
        bytesField(dims, 1, dim);
    }
    QByteArray tensor;
    numberField(tensor, 1, 1);  // FLOAT
    bytesField(tensor, 2, dims);
    QByteArray type;
    bytesField(type, 1, tensor);
    QByteArray info;
    bytesField(info, 1, name);
    bytesField(info, 2, type);
    return info;
}
QByteArray node(const QByteArray &op, const QByteArray &input, const QByteArray &output, bool reduce = false) {
    QByteArray n;
    bytesField(n, 1, input);
    bytesField(n, 2, output);
    bytesField(n, 4, op);
    if (reduce) {
        QByteArray axes;
        bytesField(axes, 1, "axes");
        numberField(axes, 8, 1);
        numberField(axes, 20, 7);  // INTS
        bytesField(n, 5, axes);
        QByteArray keep;
        bytesField(keep, 1, "keepdims");
        numberField(keep, 3, 1);
        numberField(keep, 20, 2);  // INT
        bytesField(n, 5, keep);
    }
    return n;
}
}  // namespace

namespace {
// A ValueInfoProto of type (1 float, 7 int64) and shape, a dim of -1 named (dim_param).
QByteArray valueInfoOf(const QByteArray &name, const QList<qint64> &shape, int type = 1) {
    QByteArray dims;
    for (int i = 0; i < shape.size(); ++i) {
        QByteArray dim;
        if (shape[i] < 0)
            bytesField(dim, 2, name + "_" + QByteArray::number(i));
        else
            numberField(dim, 1, quint64(shape[i]));
        bytesField(dims, 1, dim);
    }
    QByteArray tensor;
    numberField(tensor, 1, quint64(type));
    bytesField(tensor, 2, dims);
    QByteArray typeProto;
    bytesField(typeProto, 1, tensor);
    QByteArray info;
    bytesField(info, 1, name);
    bytesField(info, 2, typeProto);
    return info;
}
QByteArray intAttribute(const QByteArray &name, qint64 value) {
    QByteArray a;
    bytesField(a, 1, name);
    numberField(a, 3, quint64(value));
    numberField(a, 20, 2);  // INT
    return a;
}
QByteArray nodeOf(const QByteArray &op, const QList<QByteArray> &inputs, const QByteArray &output,
                  const QList<QByteArray> &attributes = {}) {
    QByteArray n;
    for (const auto &input : inputs)
        bytesField(n, 1, input);
    bytesField(n, 2, output);
    bytesField(n, 4, op);
    for (const auto &attribute : attributes)
        bytesField(n, 5, attribute);
    return n;
}
// A constant: floats, or int64s (as a TensorProto's raw data), of shape (a scalar when empty).
QByteArray floats(const QByteArray &name, const QList<float> &values, const QList<qint64> &shape = {}) {
    QByteArray t;
    for (const qint64 d : shape)
        numberField(t, 1, quint64(d));
    numberField(t, 2, 1);
    bytesField(t, 8, name);
    QByteArray raw;
    for (const float v : values)
        raw.append(reinterpret_cast<const char *>(&v), sizeof v);
    bytesField(t, 9, raw);
    return t;
}
QByteArray int64s(const QByteArray &name, const QList<qint64> &values, const QList<qint64> &shape) {
    QByteArray t;
    for (const qint64 d : shape)
        numberField(t, 1, quint64(d));
    numberField(t, 2, 7);
    bytesField(t, 8, name);
    QByteArray raw;
    for (const qint64 v : values)
        raw.append(reinterpret_cast<const char *>(&v), sizeof v);
    bytesField(t, 9, raw);
    return t;
}
QByteArray modelOf(const QByteArray &graph) {
    QByteArray opset;
    bytesField(opset, 1, "");
    numberField(opset, 2, 13);
    QByteArray model;
    numberField(model, 1, 7);
    bytesField(model, 2, "photolab-tests");
    bytesField(model, 7, graph);
    bytesField(model, 8, opset);
    return model;
}
}  // namespace

QByteArray onnxDepthModel(bool flat) {
    QByteArray graph;
    QByteArray axes;
    bytesField(axes, 1, "axes");
    numberField(axes, 8, 1);
    numberField(axes, 20, 7);  // INTS
    // The mean of the three normalized channels: brighter is nearer.
    bytesField(graph, 1, nodeOf("ReduceMean", {"pixel_values"}, flat ? "mean" : "predicted_depth",
                                {axes, intAttribute("keepdims", 0)}));
    if (flat) {
        bytesField(graph, 1, nodeOf("Mul", {"mean", "zero"}, "predicted_depth"));
        bytesField(graph, 5, floats("zero", {0.0f}));
    }
    bytesField(graph, 2, "depth");
    bytesField(graph, 11, valueInfoOf("pixel_values", {1, 3, -1, -1}));
    bytesField(graph, 12, valueInfoOf("predicted_depth", {1, -1, -1}));
    return modelOf(graph);
}

QByteArray onnxSamEncoder(int steps) {
    QByteArray graph;
    QByteArray from = "input_image";
    for (int i = 0; i < steps; ++i) {
        const QByteArray sine = "sine" + QByteArray::number(i), back = "back" + QByteArray::number(i);
        bytesField(graph, 1, nodeOf("Sin", {from}, sine));
        bytesField(graph, 1, nodeOf("Asin", {sine}, back));
        from = back;
    }
    bytesField(graph, 1, nodeOf("ReduceMean", {from}, "mean", {intAttribute("keepdims", 0)}));
    bytesField(graph, 1, nodeOf("Reshape", {"mean", "one_shape"}, "mean4"));
    bytesField(graph, 1, nodeOf("Expand", {"mean4", "embedding_shape"}, "image_embeddings"));
    bytesField(graph, 2, "sam-encoder");
    bytesField(graph, 5, int64s("one_shape", {1, 1, 1, 1}, {4}));
    bytesField(graph, 5, int64s("embedding_shape", {1, 256, 64, 64}, {4}));
    bytesField(graph, 11, valueInfoOf("input_image", {-1, -1, 3}));
    bytesField(graph, 12, valueInfoOf("image_embeddings", {1, 256, 64, 64}));
    return modelOf(graph);
}

QByteArray onnxSamDecoder(float offset) {
    QByteArray graph;
    const auto add = [&](const QByteArray &op, const QList<QByteArray> &inputs, const QByteArray &output,
                         const QList<QByteArray> &attributes = {}) {
        bytesField(graph, 1, nodeOf(op, inputs, output, attributes));
    };
    // The map's size, and the 1024 frame's scale.
    add("Gather", {"orig_im_size", "i0"}, "height");
    add("Gather", {"orig_im_size", "i1"}, "width");
    add("Max", {"height", "width"}, "longest");
    add("Div", {"f1024", "longest"}, "scale");
    // Each row's and column's center in the frame.
    add("Range", {"f0", "height", "f1"}, "rows");
    add("Range", {"f0", "width", "f1"}, "columns");
    add("Add", {"rows", "half"}, "rows_centered");
    add("Add", {"columns", "half"}, "columns_centered");
    add("Mul", {"rows_centered", "scale"}, "ys");
    add("Mul", {"columns_centered", "scale"}, "xs");
    // The box's corners.
    add("Reshape", {"point_coords", "four"}, "corners");
    add("Gather", {"corners", "i0"}, "x0");
    add("Gather", {"corners", "i1"}, "y0");
    add("Gather", {"corners", "i2"}, "x1");
    add("Gather", {"corners", "i3"}, "y1");
    add("GreaterOrEqual", {"xs", "x0"}, "after_left");
    add("LessOrEqual", {"xs", "x1"}, "before_right");
    add("And", {"after_left", "before_right"}, "in_columns");
    add("GreaterOrEqual", {"ys", "y0"}, "after_top");
    add("LessOrEqual", {"ys", "y1"}, "before_bottom");
    add("And", {"after_top", "before_bottom"}, "in_rows");
    add("Cast", {"in_columns"}, "column_weights", {intAttribute("to", 1)});
    add("Cast", {"in_rows"}, "row_weights", {intAttribute("to", 1)});
    add("Reshape", {"column_weights", "as_row"}, "column_grid");
    add("Reshape", {"row_weights", "as_column"}, "row_grid");
    add("Mul", {"row_grid", "column_grid"}, "inside");
    add("Mul", {"inside", "f20"}, "scaled");
    add("Sub", {"scaled", "f10"}, "logits");
    // The other inputs used, so each is a real input, adding nothing.
    add("ReduceMean", {"image_embeddings"}, "embedding_mean", {intAttribute("keepdims", 0)});
    add("ReduceMean", {"point_labels"}, "labels_mean", {intAttribute("keepdims", 0)});
    add("ReduceMean", {"mask_input"}, "mask_mean", {intAttribute("keepdims", 0)});
    add("ReduceMean", {"has_mask_input"}, "has_mean", {intAttribute("keepdims", 0)});
    add("Add", {"embedding_mean", "labels_mean"}, "sum1");
    add("Add", {"sum1", "mask_mean"}, "sum2");
    add("Add", {"sum2", "has_mean"}, "sum3");
    add("Mul", {"sum3", "f0"}, "nothing");
    add("Add", {"logits", "nothing"}, "shifted");
    add("Add", {"shifted", "offset"}, "masks");
    bytesField(graph, 2, "sam-decoder");
    bytesField(graph, 5, int64s("i0", {0}, {}));
    bytesField(graph, 5, int64s("i1", {1}, {}));
    bytesField(graph, 5, int64s("i2", {2}, {}));
    bytesField(graph, 5, int64s("i3", {3}, {}));
    bytesField(graph, 5, int64s("four", {4}, {1}));
    bytesField(graph, 5, int64s("as_row", {1, 1, 1, -1}, {4}));
    bytesField(graph, 5, int64s("as_column", {1, 1, -1, 1}, {4}));
    bytesField(graph, 5, floats("f0", {0}));
    bytesField(graph, 5, floats("f1", {1}));
    bytesField(graph, 5, floats("half", {0.5f}));
    bytesField(graph, 5, floats("f10", {10}));
    bytesField(graph, 5, floats("f20", {20}));
    bytesField(graph, 5, floats("f1024", {1024}));
    bytesField(graph, 5, floats("offset", {offset}));
    bytesField(graph, 11, valueInfoOf("image_embeddings", {1, 256, 64, 64}));
    bytesField(graph, 11, valueInfoOf("point_coords", {1, -1, 2}));
    bytesField(graph, 11, valueInfoOf("point_labels", {1, -1}));
    bytesField(graph, 11, valueInfoOf("mask_input", {1, 1, 256, 256}));
    bytesField(graph, 11, valueInfoOf("has_mask_input", {1}));
    bytesField(graph, 11, valueInfoOf("orig_im_size", {2}));
    bytesField(graph, 12, valueInfoOf("masks", {-1, -1, -1, -1}));
    return modelOf(graph);
}

QByteArray onnxModel(TestModel kind, int side, int steps) {
    QByteArray graph;
    if (kind == TestModel::WrongShape) {
        bytesField(graph, 1, node("Identity", "input_image", "output_image"));
    } else if (kind == TestModel::NotANumber) {
        bytesField(graph, 1, node("Sqrt", "input_image", "roots"));
        bytesField(graph, 1, node("ReduceMean", "roots", "output_image", true));
    } else {
        QByteArray from = "input_image";
        for (int i = 0; kind == TestModel::Slow && i < steps; ++i) {
            const QByteArray sine = "sine" + QByteArray::number(i), back = "back" + QByteArray::number(i);
            bytesField(graph, 1, node("Sin", from, sine));
            bytesField(graph, 1, node("Asin", sine, back));
            from = back;
        }
        bytesField(graph, 1, node("ReduceMean", from, "output_image", true));
    }
    bytesField(graph, 2, "test");
    bytesField(graph, 11, valueInfo("input_image", {1, 3, side, side}));
    bytesField(graph, 12, valueInfo("output_image", {1, kind == TestModel::WrongShape ? 3 : 1, side, side}));
    QByteArray opset;
    bytesField(opset, 1, "");
    numberField(opset, 2, 13);
    QByteArray model;
    numberField(model, 1, 7);
    bytesField(model, 2, "photolab-tests");
    bytesField(model, 7, graph);
    bytesField(model, 8, opset);
    return model;
}

}  // namespace photolab_test
