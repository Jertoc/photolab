#include "rawdng.h"

#include "calibration.h"
#include "curves.h"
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
#include <numeric>
#include <string>

namespace {
// TIFF orientation o (1 to 8) as the transform from the stored image to the shown one, in Qt's
// row-vector form (x' = m11 x + m21 y, y' = m12 x + m22 y) without the translation.
QTransform orientationTransform(int o) {
    static constexpr int m[9][4] = {{1, 0, 0, 1},  {1, 0, 0, 1},  {-1, 0, 0, 1}, {-1, 0, 0, -1}, {1, 0, 0, -1},
                                    {0, 1, 1, 0},  {0, 1, -1, 0}, {0, -1, -1, 0}, {0, -1, 1, 0}};
    const auto &e = m[o >= 1 && o <= 8 ? o : 1];
    return QTransform(e[0], e[1], e[2], e[3], 0, 0);
}

// The TIFF orientation of a transform from orientationTransform's eight, else 0.
int orientationOf(const QTransform &t) {
    for (int o = 1; o <= 8; ++o) {
        const QTransform e = orientationTransform(o);
        if (qRound(t.m11()) == qRound(e.m11()) && qRound(t.m12()) == qRound(e.m12()) &&
            qRound(t.m21()) == qRound(e.m21()) && qRound(t.m22()) == qRound(e.m22()))
            return o;
    }
    return 0;
}

// LibRaw's flip as the TIFF orientation it was read from (LibRaw maps orientation o to "50132467"[o]).
int orientationOfFlip(int flip) {
    static constexpr int orientations[] = {1, 2, 4, 3, 5, 8, 6, 7};
    return flip >= 0 && flip < 8 ? orientations[flip] : 0;
}

QString xmlEscape(const QString &text) {
    return text.toHtmlEscaped();
}

// The adjustments as an XMP packet, for reference: a DNG reader applies none of them.
QByteArray editsXmp(const Adjustments &edits) {
    QString attributes;
    for (const auto &row : adjustmentTable)
        // Calibration (issue #237) only when set, as in the recipe, so a DNG without it is what it was.
        if (row.group != AdjustmentGroup::Calibration || edits.values[row.control])
            attributes += QString("\n   photolab:%1=\"%2\"").arg(QLatin1String(row.key)).arg(edits.values[row.control]);
    for (int c = 0; c < Adjustments::CurveCount; ++c)
        if (!curveIsIdentity(edits.curves[c]))
            attributes += QString("\n   photolab:curve%1=\"%2\"")
                              .arg(QString(QLatin1String(curveKeys[c])).left(1).toUpper() + QLatin1String(curveKeys[c]).mid(1))
                              .arg(formatCurve(edits.curves[c]));
    // Sampled colors (issue #14), as the command line takes them, separated by semicolons.
    if (!edits.sampledColors.empty()) {
        QStringList colors;
        for (const auto &color : edits.sampledColors) {
            QStringList fields;
            for (const int field : color.fields())
                fields << QString::number(field);
            colors << fields.join(',');
        }
        attributes += QString("\n   photolab:sampledColors=\"%1\"").arg(colors.join(';'));
    }
    attributes += QString("\n   photolab:rotation=\"%1\"").arg(edits.rotation * 90);
    // The flips (issue #17) come before the crop, which is measured after them.
    if (edits.flipHorizontal)
        attributes += QString("\n   photolab:flipHorizontal=\"true\"");
    if (edits.flipVertical)
        attributes += QString("\n   photolab:flipVertical=\"true\"");
    if (!edits.crop.isEmpty())
        attributes += QString("\n   photolab:crop=\"%1,%2,%3,%4\"")
                          .arg(edits.crop.x())
                          .arg(edits.crop.y())
                          .arg(edits.crop.width())
                          .arg(edits.crop.height());
    // Calibration (issue #237) also under Camera Raw's own names, for reference (maintainer
    // decision), only when set, so a DNG without it holds what it did. Lightroom and Camera Raw read
    // these settings, and their calibration is like Photo Lab's but not the same.
    QString namespaces = QString("\n   xmlns:photolab=\"%1\"").arg(xmlEscape(QLatin1String(rawDngXmpNamespace)));
    if (calibration::active(edits)) {
        namespaces += QString("\n   xmlns:crs=\"%1\"").arg(QLatin1String(cameraRawXmpNamespace));
        for (const auto &[control, name] : cameraRawCalibration)
            attributes += QString("\n   crs:%1=\"%2\"").arg(QLatin1String(name)).arg(edits.values[control]);
    }
    const QString packet =
        QString("<?xpacket begin=\"\xEF\xBB\xBF\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>\n"
                "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\">\n"
                " <rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">\n"
                "  <rdf:Description rdf:about=\"\"%1%2/>\n"
                " </rdf:RDF>\n"
                "</x:xmpmeta>\n"
                "<?xpacket end=\"r\"?>")
            .arg(namespaces, attributes);
    return packet.toUtf8();
}
}  // namespace

RawDngResult encodeRawDng(const QString &source, const Adjustments &edits, QSize photoSize) {
    if (!rawPhotoExtensions().contains(QFileInfo(source).suffix().toLower()))
        return {RawDngStatus::NotRaw, {}, {}};
    auto raw = std::make_unique<LibRaw>();
    if (raw->open_file(QFile::encodeName(source).constData()) != LIBRAW_SUCCESS)
        return {RawDngStatus::NotRaw, {}, {}};
    const auto &sizes = raw->imgdata.sizes;
    const auto &ids = raw->imgdata.idata;
    const auto &color = raw->imgdata.color;
    // A plain Bayer mosaic: three colors in a repeating 2 x 2 pattern (LibRaw's filters 9 is X-Trans,
    // and below 1000 means no mosaic or a small one), with square pixels laid out as developed.
    const int sourceOrientation = orientationOfFlip(sizes.flip);
    if (ids.colors != 3 || ids.filters < 1000 || !sourceOrientation || sizes.pixel_aspect != 1.0 ||
        raw->is_fuji_rotated() || raw->is_sraw())
        return {RawDngStatus::NotBayer, {}, {}};
    if (raw->unpack() != LIBRAW_SUCCESS)
        return {RawDngStatus::Failed, {}, {}};
    const ushort *mosaic = raw->imgdata.rawdata.raw_image;
    // LibRaw finishes a Phase One file's black and calibration after unpacking, so its mosaic isn't final.
    libraw_decoder_info_t decoder{};
    const bool phaseOne = (raw->get_decoder_info(&decoder) == LIBRAW_SUCCESS && decoder.decoder_name &&
                           QByteArray(decoder.decoder_name).contains("phase_one")) ||
                          QByteArray(ids.make).startsWith("Phase One");
    if (!mosaic || phaseOne || raw->imgdata.rawdata.ph1_cblack || raw->imgdata.rawdata.ph1_rblack)
        return {RawDngStatus::NotBayer, {}, {}};
    std::array<quint8, 4> pattern{};
    for (int k = 0; k < 4; ++k) {
        const int c = raw->COLOR(k / 2, k % 2);
        pattern[k] = quint8(c == 3 ? 1 : c);
        for (int row = k / 2; row < 16; row += 2)
            for (int col = k % 2; col < 16; col += 2)
                if (raw->COLOR(row, col) != c)
                    return {RawDngStatus::NotBayer, {}, {}};
    }
    // One red, two greens, and one blue.
    for (const auto [plane, count] : {std::pair{0, 1}, {1, 2}, {2, 1}})
        if (std::count(pattern.cbegin(), pattern.cend(), quint8(plane)) != count)
            return {RawDngStatus::NotBayer, {}, {}};

    // The visible area and how Photo Lab measures the crop on it: the original's orientation, then
    // the rotation, from the stored image to the shown one.
    const QSize stored(sizes.width, sizes.height);
    const QTransform sourceTurn = orientationTransform(sourceOrientation);
    const QSize developed = sourceTurn.mapRect(QRect(QPoint(), stored)).size();
    if (developed != photoSize)
        return {RawDngStatus::NotBayer, {}, {}};
    // Then the flips (issue #17), across the shown photo's axes; straighten, perspective, and the lens's
    // distortion and fringes (issue #18) have no DNG form.
    const QTransform turn = sourceTurn * QTransform().rotate(90 * edits.rotation) *
                            QTransform::fromScale(edits.flipHorizontal ? -1 : 1, edits.flipVertical ? -1 : 1);
    // Nor have masks (issue #22): their local adjustments would be lost; a newer Photo Lab's ones too.
    // Nor have heal and clone spots (issue #24), or lens blur (issue #25).
    if (!dngKeepsGeometry(edits) || !edits.masks.empty() || edits.hasUnknownMasks() || !edits.spots.empty() ||
        edits.hasUnknownRetouch() || edits.lensBlur.active())
        return {RawDngStatus::Failed, {}, {}};
    const int orientation = orientationOf(turn);
    if (!orientation)
        return {RawDngStatus::Failed, {}, {}};
    QRect crop(QPoint(), stored);
    if (!edits.crop.isEmpty()) {
        if (!QRect(QPoint(), rotatedSize(photoSize, edits.rotation)).contains(edits.crop))
            return {RawDngStatus::Failed, {}, {}};
        // From the shown image back to the stored one.
        const QRectF bounds = turn.mapRect(QRectF(QPointF(), QSizeF(stored)));
        const QTransform toShown = turn * QTransform::fromTranslate(-bounds.x(), -bounds.y());
        crop = toShown.inverted().mapRect(QRectF(edits.crop)).toAlignedRect() & QRect(QPoint(), stored);
        if (crop.isEmpty())
            return {RawDngStatus::Failed, {}, {}};
    }

    // The black level per position of a pattern that repeats both the 2 x 2 colors and LibRaw's own
    // black pattern (cblack[4] rows by cblack[5] columns), in visible-area coordinates as DNG's.
    const int blackRows = color.cblack[4] && color.cblack[5] ? std::lcm(2, int(color.cblack[4])) : 2;
    const int blackColumns = color.cblack[4] && color.cblack[5] ? std::lcm(2, int(color.cblack[5])) : 2;
    if (blackRows > 16 || blackColumns > 16)
        return {RawDngStatus::NotBayer, {}, {}};
    QList<float> black;
    for (int row = 0; row < blackRows; ++row)
        for (int col = 0; col < blackColumns; ++col) {
            float level = float(color.black + color.cblack[raw->COLOR(row, col)]);
            if (color.cblack[4] && color.cblack[5])
                level += float(
                    color.cblack[6 + (row % color.cblack[4]) * color.cblack[5] + col % color.cblack[5]]);
            black << level;
        }
    const bool oneBlack = std::all_of(black.cbegin(), black.cend(), [&](float b) { return b == black.first(); });
    // The source DNG's matrix with its illuminant, else LibRaw's camera matrix (Adobe's, under D65).
    const auto &dngColor = color.dng_color[0].colormatrix[0][0] != 0 ? color.dng_color[0] : color.dng_color[1];
    const bool dngMatrix = dngColor.colormatrix[0][0] != 0;
    std::array<float, 9> matrix{};
    bool anyMatrix = false;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) {
            matrix[i * 3 + j] = dngMatrix ? dngColor.colormatrix[i][j] : color.cam_xyz[i][j];
            anyMatrix = anyMatrix || matrix[i * 3 + j] != 0;
        }
    const quint16 illuminant = dngMatrix ? dngColor.illuminant : 21;
    const float *multipliers = color.cam_mul[0] > 0 && color.cam_mul[1] > 0 && color.cam_mul[2] > 0
                                   ? color.cam_mul
                                   : color.pre_mul;
    if (!anyMatrix || color.maximum == 0 || multipliers[0] <= 0 || multipliers[1] <= 0 || multipliers[2] <= 0)
        return {RawDngStatus::Failed, {}, {}};

    QTemporaryDir scratch;
    if (!scratch.isValid())
        return {RawDngStatus::Failed, {}, {}};
    const QString temporary = scratch.filePath("export.dng");
    {
        std::unique_ptr<TIFF, decltype(&TIFFClose)> tiff(TIFFOpen(QFile::encodeName(temporary).constData(), "w"),
                                                         &TIFFClose);
        if (!tiff)
            return {RawDngStatus::Failed, {}, {}};
        TIFF *t = tiff.get();
        const uint32_t width = sizes.raw_width, height = sizes.raw_height;
        const std::string make = ids.make, model = ids.model;
        const std::string unique = model.rfind(make, 0) == 0 ? model : make + " " + model;
        const quint8 version[4] = {1, 4, 0, 0}, backward[4] = {1, 3, 0, 0};
        const quint16 repeat[2] = {2, 2};
        const quint16 blackRepeat[2] = {quint16(blackRows), quint16(blackColumns)};
        const quint8 planes[3] = {0, 1, 2};
        const float neutral[3] = {multipliers[1] / multipliers[0], 1.0f, multipliers[1] / multipliers[2]};
        const uint32_t white = color.maximum;
        const uint32_t area[4] = {sizes.top_margin, sizes.left_margin, uint32_t(sizes.top_margin + sizes.height),
                                  uint32_t(sizes.left_margin + sizes.width)};
        const float origin[2] = {float(crop.x()), float(crop.y())};
        const float extent[2] = {float(crop.width()), float(crop.height())};
        const QByteArray xmp = editsXmp(edits);
        bool ok = TIFFSetField(t, TIFFTAG_SUBFILETYPE, 0) && TIFFSetField(t, TIFFTAG_IMAGEWIDTH, width) &&
                  TIFFSetField(t, TIFFTAG_IMAGELENGTH, height) && TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, 16) &&
                  TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, 1) &&
                  TIFFSetField(t, TIFFTAG_COMPRESSION, COMPRESSION_NONE) &&
                  TIFFSetField(t, TIFFTAG_PHOTOMETRIC, 32803) &&
                  TIFFSetField(t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG) &&
                  TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, std::max<uint32_t>(1, (1u << 20) / (width * 2))) &&
                  TIFFSetField(t, TIFFTAG_ORIENTATION, quint16(orientation)) &&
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
        // One black level when every position shares it, as most readers expect; else the pattern.
        if (oneBlack)
            ok = ok && TIFFSetField(t, TIFFTAG_BLACKLEVEL, 1, black.constData());
        else
            ok = ok && TIFFSetField(t, TIFFTAG_BLACKLEVELREPEATDIM, blackRepeat) &&
                 TIFFSetField(t, TIFFTAG_BLACKLEVEL, uint32_t(black.size()), black.constData());
        const int pitch = sizes.raw_pitch / 2;
        for (uint32_t y = 0; ok && y < height; ++y)
            ok = TIFFWriteScanline(t, const_cast<ushort *>(mosaic + qsizetype(y) * pitch), y, 0) == 1;
        if (!ok || !TIFFWriteDirectory(t))
            return {RawDngStatus::Failed, {}, {}};
    }
    // LibRaw's copy of the mosaic is no longer needed while the file is read back.
    raw.reset();
    QFile written(temporary);
    if (!written.open(QIODevice::ReadOnly))
        return {RawDngStatus::Failed, {}, {}};
    QByteArray bytes = written.readAll();
    if (bytes.isEmpty())
        return {RawDngStatus::Failed, {}, {}};
    const QSize shown = turn.mapRect(QRect(QPoint(), crop.size())).size();
    return {RawDngStatus::Written, shown, bytes};
}

RawDngResult writeRawDng(const QString &source, const QString &path, const Adjustments &edits, QSize photoSize,
                         bool replace) {
    RawDngResult result = encodeRawDng(source, edits, photoSize);
    if (result.status == RawDngStatus::Written && !writeFileBytes(result.bytes, path, replace))
        result.status = RawDngStatus::Failed;
    result.bytes.clear();
    return result;
}

bool sameRawDngData(const QByteArray &first, const QByteArray &second) {
    QTemporaryDir scratch;
    if (!scratch.isValid())
        return false;
    using Tiff = std::unique_ptr<TIFF, decltype(&TIFFClose)>;
    const auto open = [&](const QByteArray &bytes, const QString &name) -> Tiff {
        QFile file(scratch.filePath(name));
        if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
            return Tiff(nullptr, &TIFFClose);
        file.close();
        TIFFSetWarningHandler(nullptr);
        return Tiff(TIFFOpen(QFile::encodeName(file.fileName()).constData(), "r"), &TIFFClose);
    };
    const Tiff a = open(first, "first.dng"), b = open(second, "second.dng");
    if (!a || !b)
        return false;
    // The layout, then the samples a row at a time, so only two rows are held.
    for (const ttag_t tag : {TIFFTAG_IMAGEWIDTH, TIFFTAG_IMAGELENGTH}) {
        uint32_t x = 0, y = 0;
        if (!TIFFGetField(a.get(), tag, &x) || !TIFFGetField(b.get(), tag, &y) || x != y)
            return false;
    }
    for (const ttag_t tag : {TIFFTAG_BITSPERSAMPLE, TIFFTAG_SAMPLESPERPIXEL}) {
        quint16 x = 0, y = 0;
        if (!TIFFGetFieldDefaulted(a.get(), tag, &x) || !TIFFGetFieldDefaulted(b.get(), tag, &y) || x != y)
            return false;
    }
    uint32_t height = 0;
    TIFFGetField(a.get(), TIFFTAG_IMAGELENGTH, &height);
    const tmsize_t line = TIFFScanlineSize(a.get());
    if (line <= 0 || line != TIFFScanlineSize(b.get()))
        return false;
    QByteArray rowA(line, Qt::Uninitialized), rowB(line, Qt::Uninitialized);
    for (uint32_t y = 0; y < height; ++y)
        if (TIFFReadScanline(a.get(), rowA.data(), y, 0) != 1 || TIFFReadScanline(b.get(), rowB.data(), y, 0) != 1 ||
            rowA != rowB)
            return false;
    return true;
}
