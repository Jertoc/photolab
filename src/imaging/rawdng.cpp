#include "rawdng.h"

#include "develop.h"
#include "photo_io.h"

#include <QFile>
#include <QFileInfo>
#include <QRectF>
#include <QTemporaryDir>
#include <QTransform>
#include <libraw/libraw.h>
#include <tiffio.h>

#include <algorithm>
#include <array>
#include <memory>
#include <string>

namespace {
// LibRaw's flip as clockwise quarter turns, or -1 for a mirrored one.
int flipTurns(int flip) {
    switch (flip) {
    case 0: return 0;
    case 3: return 2;
    case 5: return 3;
    case 6: return 1;
    default: return -1;
    }
}

// The TIFF orientation that shows the stored image turned clockwise by turns quarter turns.
quint16 orientationFor(int turns) {
    static constexpr quint16 orientations[] = {1, 6, 3, 8};
    return orientations[turns % 4];
}

QString xmlEscape(const QString &text) {
    return text.toHtmlEscaped();
}

// The adjustments as an XMP packet, for reference: a DNG reader applies none of them.
QByteArray editsXmp(const Adjustments &edits) {
    QString attributes;
    for (const auto &row : adjustmentTable)
        attributes += QString("\n   photolab:%1=\"%2\"").arg(QLatin1String(row.key)).arg(edits.values[row.control]);
    attributes += QString("\n   photolab:rotation=\"%1\"").arg(edits.rotation * 90);
    if (!edits.crop.isEmpty())
        attributes += QString("\n   photolab:crop=\"%1,%2,%3,%4\"")
                          .arg(edits.crop.x())
                          .arg(edits.crop.y())
                          .arg(edits.crop.width())
                          .arg(edits.crop.height());
    const QString packet =
        QString("<?xpacket begin=\"\xEF\xBB\xBF\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>\n"
                "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\">\n"
                " <rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">\n"
                "  <rdf:Description rdf:about=\"\"\n   xmlns:photolab=\"%1\"%2/>\n"
                " </rdf:RDF>\n"
                "</x:xmpmeta>\n"
                "<?xpacket end=\"r\"?>")
            .arg(xmlEscape(QLatin1String(rawDngXmpNamespace)), attributes);
    return packet.toUtf8();
}
}  // namespace

RawDngResult writeRawDng(const QString &source, const QString &path, const Adjustments &edits, QSize photoSize,
                         bool replace) {
    if (!rawPhotoExtensions().contains(QFileInfo(source).suffix().toLower()))
        return {RawDngStatus::NotRaw, {}};
    auto raw = std::make_unique<LibRaw>();
    if (raw->open_file(QFile::encodeName(source).constData()) != LIBRAW_SUCCESS)
        return {RawDngStatus::NotRaw, {}};
    const auto &sizes = raw->imgdata.sizes;
    const auto &ids = raw->imgdata.idata;
    const auto &color = raw->imgdata.color;
    // A plain Bayer mosaic: three colors in a repeating 2 x 2 pattern (LibRaw's filters 9 is X-Trans,
    // and below 1000 means no mosaic or a small one), with square pixels laid out as developed.
    const int turns = flipTurns(sizes.flip);
    if (ids.colors != 3 || ids.filters < 1000 || turns < 0 || sizes.pixel_aspect != 1.0 || raw->is_fuji_rotated() || raw->is_sraw())
        return {RawDngStatus::NotBayer, {}};
    if (raw->unpack() != LIBRAW_SUCCESS)
        return {RawDngStatus::Failed, {}};
    const ushort *mosaic = raw->imgdata.rawdata.raw_image;
    if (!mosaic)
        return {RawDngStatus::NotBayer, {}};
    std::array<quint8, 4> pattern{};
    for (int k = 0; k < 4; ++k) {
        const int c = raw->COLOR(k / 2, k % 2);
        pattern[k] = quint8(c == 3 ? 1 : c);
        for (int row = k / 2; row < 16; row += 2)
            for (int col = k % 2; col < 16; col += 2)
                if (raw->COLOR(row, col) != c)
                    return {RawDngStatus::NotBayer, {}};
    }
    if ((pattern[0] == pattern[1] && pattern[0] == pattern[2]) ||
        std::count(pattern.cbegin(), pattern.cend(), quint8(1)) != 2)
        return {RawDngStatus::NotBayer, {}};

    // The visible area and how Photo Lab measures the crop on it.
    const QSize stored(sizes.width, sizes.height);
    const QSize developed = flipTurns(sizes.flip) % 2 ? stored.transposed() : stored;
    if (developed != photoSize)
        return {RawDngStatus::NotBayer, {}};
    const int total = (turns + edits.rotation) % 4;
    QRect crop(QPoint(), stored);
    if (!edits.crop.isEmpty()) {
        if (!QRect(QPoint(), rotatedSize(photoSize, edits.rotation)).contains(edits.crop))
            return {RawDngStatus::Failed, {}};
        // From the shown image back to the stored one: undo the clockwise turns.
        const QTransform turn = QTransform().rotate(90 * total);
        const QRectF bounds = turn.mapRect(QRectF(QPointF(), QSizeF(stored)));
        const QTransform toShown = turn * QTransform::fromTranslate(-bounds.x(), -bounds.y());
        crop = toShown.inverted().mapRect(QRectF(edits.crop)).toAlignedRect() & QRect(QPoint(), stored);
        if (crop.isEmpty())
            return {RawDngStatus::Failed, {}};
    }

    // Levels: the black per position of the 2 x 2 pattern, the white, and the color.
    std::array<float, 4> black{};
    for (int k = 0; k < 4; ++k) {
        const int row = k / 2, col = k % 2;
        float level = float(color.black + color.cblack[raw->COLOR(row, col)]);
        if (color.cblack[4] && color.cblack[5])
            level += float(color.cblack[6 + (row % color.cblack[4]) * color.cblack[5] + col % color.cblack[5]]);
        black[k] = level;
    }
    const bool dngMatrix = color.dng_color[0].colormatrix[0][0] != 0;
    std::array<float, 9> matrix{};
    bool anyMatrix = false;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) {
            matrix[i * 3 + j] = dngMatrix ? color.dng_color[0].colormatrix[i][j] : color.cam_xyz[i][j];
            anyMatrix = anyMatrix || matrix[i * 3 + j] != 0;
        }
    const float *multipliers = color.cam_mul[0] > 0 && color.cam_mul[1] > 0 && color.cam_mul[2] > 0
                                   ? color.cam_mul
                                   : color.pre_mul;
    if (!anyMatrix || color.maximum == 0 || multipliers[0] <= 0 || multipliers[1] <= 0 || multipliers[2] <= 0)
        return {RawDngStatus::Failed, {}};

    QTemporaryDir scratch;
    if (!scratch.isValid())
        return {RawDngStatus::Failed, {}};
    const QString temporary = scratch.filePath("export.dng");
    {
        std::unique_ptr<TIFF, decltype(&TIFFClose)> tiff(TIFFOpen(QFile::encodeName(temporary).constData(), "w"),
                                                         &TIFFClose);
        if (!tiff)
            return {RawDngStatus::Failed, {}};
        TIFF *t = tiff.get();
        const uint32_t width = sizes.raw_width, height = sizes.raw_height;
        const std::string make = ids.make, model = ids.model;
        const std::string unique = model.rfind(make, 0) == 0 ? model : make + " " + model;
        const quint8 version[4] = {1, 4, 0, 0}, backward[4] = {1, 3, 0, 0};
        const quint16 repeat[2] = {2, 2};
        const quint8 planes[3] = {0, 1, 2};
        const float neutral[3] = {multipliers[1] / multipliers[0], 1.0f, multipliers[1] / multipliers[2]};
        const uint32_t white = color.maximum;
        const uint32_t area[4] = {sizes.top_margin, sizes.left_margin, uint32_t(sizes.top_margin + sizes.height),
                                  uint32_t(sizes.left_margin + sizes.width)};
        const float origin[2] = {float(crop.x()), float(crop.y())};
        const float extent[2] = {float(crop.width()), float(crop.height())};
        const quint16 illuminant = dngMatrix && color.dng_color[0].illuminant ? color.dng_color[0].illuminant : 21;
        const QByteArray xmp = editsXmp(edits);
        bool ok = TIFFSetField(t, TIFFTAG_SUBFILETYPE, 0) && TIFFSetField(t, TIFFTAG_IMAGEWIDTH, width) &&
                  TIFFSetField(t, TIFFTAG_IMAGELENGTH, height) && TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, 16) &&
                  TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, 1) &&
                  TIFFSetField(t, TIFFTAG_COMPRESSION, COMPRESSION_NONE) &&
                  TIFFSetField(t, TIFFTAG_PHOTOMETRIC, 32803) &&
                  TIFFSetField(t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG) &&
                  TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, std::max<uint32_t>(1, (1u << 20) / (width * 2))) &&
                  TIFFSetField(t, TIFFTAG_ORIENTATION, orientationFor(total)) &&
                  TIFFSetField(t, TIFFTAG_MAKE, make.c_str()) && TIFFSetField(t, TIFFTAG_MODEL, model.c_str()) &&
                  TIFFSetField(t, TIFFTAG_SOFTWARE, "Photo Lab") &&
                  TIFFSetField(t, TIFFTAG_UNIQUECAMERAMODEL, unique.c_str()) &&
                  TIFFSetField(t, TIFFTAG_DNGVERSION, version) &&
                  TIFFSetField(t, TIFFTAG_DNGBACKWARDVERSION, backward) &&
                  TIFFSetField(t, TIFFTAG_CFAREPEATPATTERNDIM, repeat) &&
                  TIFFSetField(t, TIFFTAG_CFAPATTERN, 4, pattern.data()) &&
                  TIFFSetField(t, TIFFTAG_CFAPLANECOLOR, 3, planes) && TIFFSetField(t, TIFFTAG_CFALAYOUT, 1) &&
                  TIFFSetField(t, TIFFTAG_COLORMATRIX1, 9, matrix.data()) &&
                  TIFFSetField(t, TIFFTAG_CALIBRATIONILLUMINANT1, illuminant) &&
                  TIFFSetField(t, TIFFTAG_ASSHOTNEUTRAL, 3, neutral) &&
                  TIFFSetField(t, TIFFTAG_WHITELEVEL, 1, &white) && TIFFSetField(t, TIFFTAG_ACTIVEAREA, area) &&
                  TIFFSetField(t, TIFFTAG_DEFAULTCROPORIGIN, origin) &&
                  TIFFSetField(t, TIFFTAG_DEFAULTCROPSIZE, extent) &&
                  TIFFSetField(t, TIFFTAG_XMLPACKET, uint32_t(xmp.size()), xmp.constData());
        // One black level when every position shares it, as most readers expect; else per position.
        if (black[0] == black[1] && black[0] == black[2] && black[0] == black[3]) {
            ok = ok && TIFFSetField(t, TIFFTAG_BLACKLEVEL, 1, black.data());
        } else {
            ok = ok && TIFFSetField(t, TIFFTAG_BLACKLEVELREPEATDIM, repeat) &&
                 TIFFSetField(t, TIFFTAG_BLACKLEVEL, 4, black.data());
        }
        const int pitch = sizes.raw_pitch / 2;
        for (uint32_t y = 0; ok && y < height; ++y)
            ok = TIFFWriteScanline(t, const_cast<ushort *>(mosaic + qsizetype(y) * pitch), y, 0) == 1;
        if (!ok)
            return {RawDngStatus::Failed, {}};
        if (!TIFFWriteDirectory(t))
            return {RawDngStatus::Failed, {}};
    }
    QFile written(temporary);
    if (!written.open(QIODevice::ReadOnly))
        return {RawDngStatus::Failed, {}};
    if (!writeFileBytes(written.readAll(), path, replace))
        return {RawDngStatus::Failed, {}};
    const QSize croppedShown = total % 2 ? crop.size().transposed() : crop.size();
    return {RawDngStatus::Written, croppedShown};
}
