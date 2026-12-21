#include "catalog.h"
#include "exportname.h"
#include "lookstore.h"
#include "profilestore.h"
#include "imaging/curves.h"
#include "imaging/develop.h"
#include "imaging/photo_io.h"
#include "metadata/limits.h"

#include <QDir>
#include <QFile>
#include <QBuffer>
#include <QFileInfo>
#include <QImageReader>
#include <QImageWriter>
#include <QDate>
#include <QDateTime>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QMutex>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScopeGuard>
#include <QSet>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QTime>
#include <QTimeZone>
#include <QUuid>
#include <QVariant>
#include <algorithm>
#include <list>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <fcntl.h>
#include <system_error>

QString keywordName(const QString &keyword) {
    return keyword.trimmed().normalized(QString::NormalizationForm_C);
}

// Qt folds one character to one, so "Ä" matches "ä" and "ẞ" matches "ß", but "ß" and "ss" stay
// different keywords, as German "Maße" and "Masse" are different words.
QString keywordKey(const QString &keyword) {
    return keywordName(keyword).toCaseFolded().normalized(QString::NormalizationForm_C);
}

bool isValidKeyword(const QString &keyword) {
    const QString name = keywordName(keyword);
    if (name.isEmpty() || name.size() > MetadataLimits::maxKeywordLength)
        return false;
    return std::none_of(name.cbegin(), name.cend(), [](QChar c) { return c.category() == QChar::Other_Control; });
}

QStringList keywordPathParts(const QString &path) {
    if (const QString whole = keywordName(path); whole.startsWith(KeywordLiteralMark))
        return {keywordName(whole.mid(1))};
    QStringList parts;
    for (const auto &part : path.split(KeywordPathSeparator)) {
        const QString name = keywordName(part);
        if (name.isEmpty())
            return {keywordName(path)};
        parts.append(name);
    }
    return parts;
}

QString keywordPath(const QStringList &parts) {
    QStringList names;
    for (const auto &part : parts)
        names.append(keywordName(part));
    if (names.size() == 1 && names.constFirst().contains(KeywordPathSeparator) &&
        !names.constFirst().startsWith(KeywordLiteralMark))
        return KeywordLiteralMark + names.constFirst();
    return names.join(KeywordPathSeparator);
}

QString keywordPathText(const QString &path) {
    return keywordPath(keywordPathParts(path));
}

QString keywordLeaf(const QString &path) {
    return keywordPathParts(path).constLast();
}

QString keywordParent(const QString &path) {
    QStringList parts = keywordPathParts(path);
    parts.removeLast();
    return keywordPath(parts);
}

bool isValidKeywordPath(const QString &path) {
    if (isValidKeyword(path))
        return true;
    // A marked name is checked without its mark.
    const QStringList parts = keywordPathParts(path);
    return parts.size() > 1 ? std::all_of(parts.cbegin(), parts.cend(), isValidKeyword)
                            : isValidKeyword(parts.constFirst());
}

bool isValidKeywordNodeName(const QString &name) {
    return isValidKeyword(name) && !name.contains(KeywordPathSeparator);
}

QSet<QString> keywordMatchKeys(const QString &keyword) {
    QStringList parts;
    for (const auto &part : keywordPathParts(keyword))
        parts.append(keywordKey(part));
    QSet<QString> keys{keywordKey(keyword)};
    for (qsizetype first = 0; first < parts.size(); ++first) {
        for (qsizetype count = 1; first + count <= parts.size(); ++count)
            keys.insert(parts.mid(first, count).join(KeywordPathSeparator));
    }
    return keys;
}

bool keywordMatches(const QString &keyword, const QString &filterKeyword) {
    return keywordMatchKeys(keyword).contains(keywordKey(keywordPathText(filterKeyword)));
}

bool isValidKeywordSetName(const QString &name) {
    const QString trimmed = name.trimmed();
    return !trimmed.isEmpty() && trimmed.size() <= CatalogKeywordSet::maximumNameLength &&
           std::none_of(trimmed.cbegin(), trimmed.cend(), [](QChar c) { return c.category() == QChar::Other_Control; });
}

namespace {
constexpr int schemaVersion = 14;
constexpr int applicationId = 0x50484c42;  // PHLB

enum class OpenMode { Create, Existing, ReadOnly };

class Connection {
public:
    // busyTimeout, in milliseconds, replaces the driver's default wait for other clients' locks.
    Connection(const QString &path, OpenMode mode, int busyTimeout = -1) : name(QUuid::createUuid().toString()),
        database(QSqlDatabase::addDatabase("QSQLITE", name)) {
        database.setDatabaseName(path);
        QStringList options;
        if (mode == OpenMode::ReadOnly)
            options.append(QStringLiteral("QSQLITE_OPEN_READONLY"));
        if (busyTimeout >= 0)
            options.append(QStringLiteral("QSQLITE_BUSY_TIMEOUT=%1").arg(busyTimeout));
        database.setConnectOptions(options.join(';'));
        if (mode != OpenMode::Create && !QFileInfo::exists(path)) {
            error = QStringLiteral("The catalog file is missing.");
            return;
        }
        if (!database.open()) {
            error = database.lastError().text();
            return;
        }
        QSqlQuery query(database);
        if (!query.exec("PRAGMA foreign_keys = ON"))
            error = query.lastError().text();
    }

    ~Connection() {
        database.close();
        database = {};
        QSqlDatabase::removeDatabase(name);
    }

    QString name;
    QSqlDatabase database;
    QString error;
};

bool validAlbums(const QList<CatalogAlbum> &albums) {
    bool hasQuickCollection = false;
    QSet<QString> stacked;
    for (const auto &album : albums) {
        if (album.id == QuickCollectionId) {
            if (album.kind != CatalogAlbum::Manual)
                return false;
            hasQuickCollection = true;
        } else if (album.id.isEmpty() || album.name.trimmed().isEmpty()) {
            return false;
        }
        switch (album.kind) {
        case CatalogAlbum::Manual:
            break;
        case CatalogAlbum::Smart:
            // A rule from a newer build is kept as stored, and only needs to be there.
            if (!album.photoIds.isEmpty() || (album.ruleUnsupported ? album.rule.isEmpty() : !album.filter.isValid()))
                return false;
            break;
        case CatalogAlbum::Stack:
            if (album.photoIds.size() < 2)
                return false;
            for (const auto &id : album.photoIds) {
                if (stacked.contains(id))
                    return false;
                stacked.insert(id);
            }
            break;
        default:
            return false;
        }
    }
    return hasQuickCollection;
}

// Photo deletion cascades through album_members, so a stack can lose members outside
// Photo Lab. Load keeps the catalog usable: a photo stays in the first stack that holds
// it by album order, and stacks left with fewer than two members are dropped.
void dropUndersizedStacks(QList<CatalogAlbum> &albums, const QList<CatalogPhoto> &photos) {
    QSet<QString> known;
    for (const auto &photo : photos)
        known.insert(photo.id);
    QSet<QString> stacked;
    for (auto album = albums.begin(); album != albums.end();) {
        if (album->kind != CatalogAlbum::Stack) {
            ++album;
            continue;
        }
        QStringList members;
        for (const auto &id : std::as_const(album->photoIds)) {
            if (known.contains(id) && !stacked.contains(id) && !members.contains(id))
                members.append(id);
        }
        if (members.size() < 2) {
            album = albums.erase(album);
            continue;
        }
        for (const auto &id : std::as_const(members))
            stacked.insert(id);
        album->photoIds = members;
        ++album;
    }
}

// Masks (issue #22): {"version": 1, "list": [...]}, each mask {"id", "name", "invert", "component",
// "local"}. The component is {"type": "linear", "start": [x, y], "end": [x, y]} or {"type": "radial",
// "center": [x, y], "radiusX", "radiusY", "angle", "feather"} or {"type": "brush", "strokes": [{"points":
// "<base64>", "size", "feather", "flow", "mode": "paint" | "erase"}, ...]} (slice 2, still version 1:
// an older build reads the brush as an unknown component, keeps it, and won't export the photo) or
// {"type": "luminance", "low", "high", "lowSmoothness", "highSmoothness"} or {"type": "color",
// "samples": [[L, a, b], ...], "amount"} (slice 3, still version 1, likewise unknown to older builds);
// "local" holds the local controls that aren't 0, by the photo's control keys. A new field or
// control needs a new version.
//
// Automatic selections (issue #23, still version 1, unknown to older builds as the brush was):
// {"type": "auto", "select": "subject" | "sky" | "people" | "object", "model": "<id>", "modelSha256": "<64 hex
// digits>", "map": "<base64 of an 8-bit grayscale PNG>"}, the map at most Mask::MaxCoverageEdge a side. An
// object's (slice 4) also has "box": [left, top, right, bottom], fractions of the unturned photo; builds
// before it read "object" as a newer selection.
//
// Version 2 (slice 4, maintainer decision): each mask has "parts", 1 to 8 of {"mode": "add" |
// "subtract" | "intersect", "invert", "component"}, the first's mode "add", in place of "component".
// It is written only when some mask of the photo has more than one part or an inverted part; every
// other edit is written as version 1, byte for byte as before, so older builds read it. They keep a
// version 2 recipe as it is and refuse to export it. This build reads both.
constexpr int masksVersion = 1;
constexpr int combinedMasksVersion = 2;

QJsonArray pointValue(QPointF p) {
    return QJsonArray{p.x(), p.y()};
}

QString encodePoints(const std::vector<QPointF> &points);
bool wholeNumber(const QJsonValue &value);
bool decodePoints(const QJsonValue &value, int most, std::vector<QPointF> &points);

// Brush strokes, a brush mask's and lens blur's brushes' (issue #25): each {"points", "size",
// "feather", "flow", "mode": "paint" or "erase"}.
QJsonArray encodeStrokes(const std::vector<Adjustments::Mask::Stroke> &strokes) {
    QJsonArray list;
    for (const auto &stroke : strokes)
        list.append(QJsonObject{{"points", encodePoints(stroke.points)}, {"size", stroke.size},
                                {"feather", stroke.feather}, {"flow", stroke.flow},
                                {"mode", stroke.erase ? "erase" : "paint"}});
    return list;
}

// Strict, as the writer writes them; at most Mask::MaxBrushPoints points with brushPoints, the count
// read before, which it adds to.
bool decodeStrokes(const QJsonValue &value, int &brushPoints, std::vector<Adjustments::Mask::Stroke> &strokes) {
    if (!value.isArray())
        return false;
    for (const auto &item : value.toArray()) {
        const auto stroke = item.toObject();
        const auto points = stroke.value("points"), size = stroke.value("size"), feather = stroke.value("feather"),
                   flow = stroke.value("flow"), mode = stroke.value("mode");
        if (!item.isObject() || stroke.size() != 5 || !size.isDouble() || !wholeNumber(feather) || !wholeNumber(flow) ||
            !mode.isString() || (mode.toString() != "paint" && mode.toString() != "erase"))
            return false;
        // At most the points the photo has left, so a huge list is refused without holding it.
        Adjustments::Mask::Stroke read;
        if (!decodePoints(points, Adjustments::Mask::MaxBrushPoints - brushPoints, read.points))
            return false;
        brushPoints += int(read.points.size());
        read.size = size.toDouble();
        read.feather = feather.toInt();
        read.flow = flow.toInt();
        read.erase = mode.toString() == "erase";
        if (!read.valid())
            return false;
        strokes.push_back(std::move(read));
    }
    return true;
}

// A brush stroke's points (maintainer decision, December 14, 2026), compact since every history step
// and snapshot holds them all: on a grid of 1e-5 of the photo, as base64 of an unsigned varint count
// and then, for each point, its x and y as zigzag varints of the difference from the point before
// (the first from 0). Varints are little-endian groups of 7 bits, the high bit set on all but the last.
constexpr double brushGrid = Adjustments::Mask::PointGrid;
constexpr qint64 brushGridMin = qint64(Adjustments::Mask::MinCoordinate * brushGrid);
constexpr qint64 brushGridMax = qint64(Adjustments::Mask::MaxCoordinate * brushGrid);

void appendVarint(QByteArray &bytes, quint64 value) {
    do {
        const char low = char(value & 0x7f);
        value >>= 7;
        bytes.append(value ? char(low | 0x80) : low);
    } while (value);
}

// A brush point as the reader will see it: on the stored 1e-5 grid.
QPointF onBrushGrid(QPointF p) {
    return QPointF(double(std::llround(p.x() * brushGrid)) / brushGrid,
                   double(std::llround(p.y() * brushGrid)) / brushGrid);
}

QString encodePoints(const std::vector<QPointF> &points) {
    QByteArray bytes;
    appendVarint(bytes, points.size());
    qint64 x = 0, y = 0;
    for (const QPointF p : points) {
        const qint64 gx = std::llround(p.x() * brushGrid), gy = std::llround(p.y() * brushGrid);
        for (const qint64 delta : {gx - x, gy - y})
            // Zigzag without shifting a negative value, which C++17 leaves undefined.
            appendVarint(bytes, (quint64(delta) << 1) ^ quint64(delta >> 63));
        x = gx;
        y = gy;
    }
    return QString::fromLatin1(bytes.toBase64());
}

// Strict: canonical base64, at most `most` points, each varint at most 5 bytes with no needless
// trailing group, every coordinate on the photo's allowed range, and nothing after the last point.
bool decodePoints(const QJsonValue &value, int most, std::vector<QPointF> &points) {
    if (!value.isString())
        return false;
    const QByteArray text = value.toString().toLatin1();
    const auto decoded = QByteArray::fromBase64Encoding(text, QByteArray::AbortOnBase64DecodingErrors);
    if (!decoded || decoded.decoded.toBase64() != text)
        return false;
    const QByteArray &bytes = decoded.decoded;
    qsizetype at = 0;
    const auto varint = [&](quint64 &value) {
        value = 0;
        for (int shift = 0; shift < 35; shift += 7) {
            if (at >= bytes.size())
                return false;
            const quint8 byte = quint8(bytes[at++]);
            value |= quint64(byte & 0x7f) << shift;
            if (!(byte & 0x80))
                return byte != 0 || shift == 0;
        }
        return false;
    };
    quint64 count = 0;
    // Each point takes two bytes at least.
    if (!varint(count) || count < 1 || count > quint64(std::max(0, most)) || qint64(count) * 2 > bytes.size() - at)
        return false;
    points.clear();
    points.reserve(count);
    qint64 x = 0, y = 0;
    for (quint64 i = 0; i < count; ++i) {
        for (qint64 *coordinate : {&x, &y}) {
            quint64 zigzag = 0;
            if (!varint(zigzag))
                return false;
            *coordinate += (zigzag & 1) ? -qint64(zigzag >> 1) - 1 : qint64(zigzag >> 1);
            if (*coordinate < brushGridMin || *coordinate > brushGridMax)
                return false;
        }
        points.push_back(QPointF(x / brushGrid, y / brushGrid));
    }
    return at == bytes.size();
}

// Coverage maps lately written or read, by image and by stored text (review of #220): every history
// step and snapshot holds the photo's maps, nearly always the same ones, so a save encodes each map
// once, and a load decodes it once and the steps share that image instead of a copy each. A
// QImage's cacheKey is never reused for other pixels.
struct CoverageCache {
    QMutex lock;
    QHash<qint64, QString> encoded;
    QHash<QString, QImage> decoded;
    static constexpr int most = 64;
    void remember(const QImage &map, const QString &text) {
        if (encoded.size() >= most || decoded.size() >= most) {
            encoded.clear();
            decoded.clear();
        }
        encoded.insert(map.cacheKey(), text);
        decoded.insert(text, map);
    }
};
CoverageCache &coverageCache() {
    static CoverageCache cache;
    return cache;
}

// A coverage map as stored: an 8-bit grayscale PNG, in base64. Empty if it can't be written.
QString encodeCoverage(const QImage &map) {
    if (map.format() != QImage::Format_Grayscale8 || map.isNull())
        return {};
    CoverageCache &cache = coverageCache();
    {
        QMutexLocker locked(&cache.lock);
        if (const auto known = cache.encoded.constFind(map.cacheKey()); known != cache.encoded.cend())
            return *known;
    }
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    QImageWriter writer(&buffer, "png");
    // Qt's scale for PNG is 0 to 100 (100 is zlib's level 9; 9 would be level 0, stored raw). Fixed,
    // so the same map always writes the same recipe.
    writer.setCompression(100);
    if (!writer.write(map))
        return {};
    const QString text = QString::fromLatin1(bytes.toBase64());
    QMutexLocker locked(&cache.lock);
    cache.remember(map, text);
    return text;
}

// Strict: canonical base64 of a PNG, its size read before its pixels and at most
// Mask::MaxCoverageEdge a side, and 8-bit grayscale.
bool decodeCoverage(const QJsonValue &value, QImage &map) {
    // The largest map's pixels, uncompressed, with room for PNG's framing, in base64.
    constexpr qsizetype most = qsizetype(Adjustments::Mask::MaxCoverageEdge) * Adjustments::Mask::MaxCoverageEdge * 2;
    if (!value.isString() || value.toString().size() > most)
        return false;
    CoverageCache &cache = coverageCache();
    {
        QMutexLocker locked(&cache.lock);
        if (const auto known = cache.decoded.constFind(value.toString()); known != cache.decoded.cend()) {
            map = *known;
            return true;
        }
    }
    const QByteArray text = value.toString().toLatin1();
    const auto decoded = QByteArray::fromBase64Encoding(text, QByteArray::AbortOnBase64DecodingErrors);
    if (!decoded || decoded.decoded.toBase64() != text || !decoded.decoded.startsWith("\x89PNG\r\n\x1a\n"))
        return false;
    QBuffer buffer;
    buffer.setData(decoded.decoded);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer, "png");
    reader.setAutoTransform(false);
    const QSize size = reader.size();
    if (size.isEmpty() || std::max(size.width(), size.height()) > Adjustments::Mask::MaxCoverageEdge ||
        reader.imageFormat() != QImage::Format_Grayscale8)
        return false;
    map = reader.read();
    if (map.isNull() || map.size() != size || map.format() != QImage::Format_Grayscale8)
        return false;
    QMutexLocker locked(&cache.lock);
    cache.remember(map, value.toString());
    return true;
}

QJsonObject componentValue(const Adjustments::MaskComponent &mask) {
    if (mask.kind == Adjustments::Mask::Auto) {
        QJsonObject value{{"type", "auto"}, {"select", mask.select}, {"model", mask.model},
                          {"modelSha256", mask.modelSha256}, {"map", encodeCoverage(mask.coverage)}};
        if (mask.select == QLatin1String("object"))
            value.insert("box", QJsonArray{mask.box.left(), mask.box.top(), mask.box.right(), mask.box.bottom()});
        return value;
    }
    if (mask.kind == Adjustments::Mask::Linear)
        return {{"type", "linear"}, {"start", pointValue(mask.start)}, {"end", pointValue(mask.end)}};
    if (mask.kind == Adjustments::Mask::Luminance)
        return {{"type", "luminance"}, {"low", mask.low}, {"high", mask.high},
                {"lowSmoothness", mask.lowSmoothness}, {"highSmoothness", mask.highSmoothness}};
    if (mask.kind == Adjustments::Mask::Color) {
        QJsonArray samples;
        for (const auto &sample : mask.samples)
            samples.append(QJsonArray{sample.l, sample.a, sample.b});
        return {{"type", "color"}, {"samples", samples}, {"amount", mask.amount}};
    }
    if (mask.kind == Adjustments::Mask::Brush)
        return {{"type", "brush"}, {"strokes", encodeStrokes(mask.strokes)}};
    return {{"type", "radial"}, {"center", pointValue(mask.center)}, {"radiusX", mask.radiusX},
            {"radiusY", mask.radiusY}, {"angle", mask.angle}, {"feather", mask.feather}};
}

const char *modeName(Adjustments::Mask::Mode mode) {
    return mode == Adjustments::Mask::Add ? "add" : mode == Adjustments::Mask::Subtract ? "subtract" : "intersect";
}

QJsonObject encodeMasks(const std::vector<Adjustments::Mask> &masks) {
    QSet<QString> ids;
    // The masks written, for the brush's limits across them.
    Adjustments written;
    for (auto mask : masks) {
        // One part inverted alone is the mask inverted: version 1 can store it.
        mask.foldSinglePart();
        // Checked on the points as stored, on the grid, so the reader's limits see exactly what the
        // writer checked: a mask that passes here can't make the catalog unreadable once saved.
        for (int p = 0; p < mask.partCount(); ++p)
            for (auto &stroke : mask.component(p).strokes)
                for (auto &point : stroke.points)
                    point = onBrushGrid(point);
        // Only what decodeMasks accepts, so a bad mask can't make the catalog unreadable once saved: a
        // map that can't be written (review of #220) leaves its mask out.
        bool mapsWritten = true;
        for (int p = 0; p < mask.partCount(); ++p)
            if (mask.component(p).kind == Adjustments::Mask::Auto &&
                encodeCoverage(mask.component(p).coverage).isEmpty())
                mapsWritten = false;
        if (!mapsWritten || !mask.valid() || ids.contains(mask.id) ||
            int(written.masks.size()) >= Adjustments::MaxMasks)
            continue;
        written.masks.push_back(mask);
        if (!written.brushWithinLimits()) {
            written.masks.pop_back();
            continue;
        }
        ids.insert(mask.id);
    }
    const bool combined = std::any_of(written.masks.begin(), written.masks.end(),
                                      [](const Adjustments::Mask &mask) { return mask.combined(); });
    QJsonArray list;
    for (const auto &mask : written.masks) {
        QJsonObject local;
        for (int l = 0; l < Adjustments::Mask::LocalCount; ++l)
            if (mask.local[l])
                local.insert(QLatin1String(adjustmentTable[Adjustments::Mask::localControls[l]].key), mask.local[l]);
        QJsonObject entry{{"id", mask.id}, {"name", mask.name}, {"invert", mask.invert}, {"local", local}};
        if (combined) {
            QJsonArray parts;
            for (int p = 0; p < mask.partCount(); ++p)
                parts.append(QJsonObject{{"mode", modeName(mask.partMode(p))},
                                         {"invert", mask.partInverted(p)},
                                         {"component", componentValue(mask.component(p))}});
            entry.insert("parts", parts);
        } else {
            entry.insert("component", componentValue(mask));
        }
        list.append(entry);
    }
    return list.isEmpty() ? QJsonObject()
                          : QJsonObject{{"version", combined ? combinedMasksVersion : masksVersion}, {"list", list}};
}

enum class MasksRead { Read, Unknown, Invalid };

bool readPoint(const QJsonValue &value, QPointF &point) {
    const auto xy = value.toArray();
    if (!value.isArray() || xy.size() != 2 || !xy[0].isDouble() || !xy[1].isDouble())
        return false;
    point = QPointF(xy[0].toDouble(), xy[1].toDouble());
    return true;
}

bool wholeNumber(const QJsonValue &value) {
    return value.isDouble() && value.toDouble() == std::floor(value.toDouble()) && std::abs(value.toDouble()) <= 1e6;
}

// One component, into mask, its brush points counted into brushPoints: Unknown for a type this build
// doesn't know.
MasksRead readComponent(const QJsonValue &value, Adjustments::MaskComponent &mask, int &brushPoints) {
    const auto parts = value.toObject();
    const auto type = parts.value("type");
    if (!value.isObject() || !type.isString())
        return MasksRead::Invalid;
    if (type.toString() == "linear") {
        mask.kind = Adjustments::Mask::Linear;
        if (parts.size() != 3 || !readPoint(parts.value("start"), mask.start) ||
            !readPoint(parts.value("end"), mask.end))
            return MasksRead::Invalid;
    } else if (type.toString() == "radial") {
        mask.kind = Adjustments::Mask::Radial;
        const auto radiusX = parts.value("radiusX"), radiusY = parts.value("radiusY"),
                   angle = parts.value("angle"), feather = parts.value("feather");
        if (parts.size() != 6 || !readPoint(parts.value("center"), mask.center) || !radiusX.isDouble() ||
            !radiusY.isDouble() || !angle.isDouble() || !wholeNumber(feather))
            return MasksRead::Invalid;
        mask.radiusX = radiusX.toDouble();
        mask.radiusY = radiusY.toDouble();
        mask.angle = angle.toDouble();
        mask.feather = feather.toInt();
    } else if (type.toString() == "brush") {
        mask.kind = Adjustments::Mask::Brush;
        if (parts.size() != 2 || !decodeStrokes(parts.value("strokes"), brushPoints, mask.strokes))
            return MasksRead::Invalid;
    } else if (type.toString() == "auto") {
        mask.kind = Adjustments::Mask::Auto;
        const auto select = parts.value("select"), model = parts.value("model"),
                   modelSha256 = parts.value("modelSha256");
        if (!select.isString())
            return MasksRead::Invalid;
        // A later Photo Lab's selection (objects, ...) is a newer mask, kept as it is, whatever
        // else it holds.
        if (!Adjustments::Mask::validSelection(select.toString()))
            return MasksRead::Unknown;
        // An object's box, and no box for the others.
        const bool object = select.toString() == QLatin1String("object");
        if (parts.size() != (object ? 6 : 5) || !model.isString() || !modelSha256.isString() ||
            !decodeCoverage(parts.value("map"), mask.coverage))
            return MasksRead::Invalid;
        if (object) {
            const QJsonArray box = parts.value("box").toArray();
            if (!parts.value("box").isArray() || box.size() != 4 ||
                !std::all_of(box.begin(), box.end(), [](const QJsonValue &v) { return v.isDouble(); }))
                return MasksRead::Invalid;
            mask.box = QRectF(QPointF(box[0].toDouble(), box[1].toDouble()), QPointF(box[2].toDouble(), box[3].toDouble()));
        }
        mask.select = select.toString();
        mask.model = model.toString();
        mask.modelSha256 = modelSha256.toString();
    } else if (type.toString() == "luminance") {
        mask.kind = Adjustments::Mask::Luminance;
        const auto low = parts.value("low"), high = parts.value("high"), lowSmoothness = parts.value("lowSmoothness"),
                   highSmoothness = parts.value("highSmoothness");
        if (parts.size() != 5 || !wholeNumber(low) || !wholeNumber(high) || !wholeNumber(lowSmoothness) ||
            !wholeNumber(highSmoothness))
            return MasksRead::Invalid;
        mask.low = low.toInt();
        mask.high = high.toInt();
        mask.lowSmoothness = lowSmoothness.toInt();
        mask.highSmoothness = highSmoothness.toInt();
    } else if (type.toString() == "color") {
        mask.kind = Adjustments::Mask::Color;
        const auto samples = parts.value("samples"), amount = parts.value("amount");
        if (parts.size() != 3 || !samples.isArray() || !wholeNumber(amount) ||
            samples.toArray().size() > Adjustments::Mask::MaxColorSamples)
            return MasksRead::Invalid;
        for (const auto &item : samples.toArray()) {
            const auto lab = item.toArray();
            if (!item.isArray() || lab.size() != 3 || !lab[0].isDouble() || !lab[1].isDouble() || !lab[2].isDouble())
                return MasksRead::Invalid;
            mask.samples.push_back({lab[0].toDouble(), lab[1].toDouble(), lab[2].toDouble()});
        }
        mask.amount = amount.toInt();
    } else {
        return MasksRead::Unknown;
    }
    return mask.valid() ? MasksRead::Read : MasksRead::Invalid;
}

// Unknown is a version or component this build doesn't know, from a newer Photo Lab: the recipe's
// masks read as none, the rest kept. Anything else malformed is an invalid record, as for any key.
MasksRead decodeMasks(const QJsonValue &stored, std::vector<Adjustments::Mask> &masks) {
    masks.clear();
    const auto object = stored.toObject();
    const auto version = object.value("version");
    if (!stored.isObject() || !wholeNumber(version))
        return MasksRead::Invalid;
    if (version.toInt() != masksVersion && version.toInt() != combinedMasksVersion)
        return version.toInt() > combinedMasksVersion ? MasksRead::Unknown : MasksRead::Invalid;
    const bool combined = version.toInt() == combinedMasksVersion;
    const auto list = object.value("list");
    if (object.size() != 2 || !list.isArray() || list.toArray().isEmpty() ||
        list.toArray().size() > Adjustments::MaxMasks)
        return MasksRead::Invalid;
    QSet<QString> ids;
    bool unknown = false;
    // Every brush's points together, at most Mask::MaxBrushPoints.
    int brushPoints = 0;
    for (const auto &entry : list.toArray()) {
        const auto fields = entry.toObject();
        // Version 1 has a "component", version 2 its "parts".
        const auto id = fields.value("id"), name = fields.value("name"), invert = fields.value("invert"),
                   component = fields.value(combined ? "parts" : "component"), local = fields.value("local");
        if (!entry.isObject() || fields.size() != 5 || !id.isString() || !name.isString() || !invert.isBool() ||
            !(combined ? component.isArray() : component.isObject()) || !local.isObject())
            return MasksRead::Invalid;
        Adjustments::Mask mask;
        mask.id = id.toString();
        mask.name = name.toString();
        mask.invert = invert.toBool();
        bool known = true;
        if (!combined) {
            const MasksRead read = readComponent(component, mask, brushPoints);
            if (read == MasksRead::Invalid)
                return read;
            known = read == MasksRead::Read;
        } else {
            const auto list = component.toArray();
            if (list.isEmpty() || list.size() > Adjustments::Mask::MaxParts)
                return MasksRead::Invalid;
            for (qsizetype p = 0; p < list.size(); ++p) {
                const auto part = list[p].toObject();
                const auto mode = part.value("mode"), partInvert = part.value("invert");
                if (!list[p].isObject() || part.size() != 3 || !mode.isString() || !partInvert.isBool())
                    return MasksRead::Invalid;
                Adjustments::Mask::Part read;
                // The first part's mode is add.
                const QString modeName = mode.toString();
                if (modeName == "add")
                    read.mode = Adjustments::Mask::Add;
                else if (modeName == "subtract" && p > 0)
                    read.mode = Adjustments::Mask::Subtract;
                else if (modeName == "intersect" && p > 0)
                    read.mode = Adjustments::Mask::Intersect;
                else
                    return MasksRead::Invalid;
                read.invert = partInvert.toBool();
                const MasksRead component = readComponent(part.value("component"), read.component, brushPoints);
                if (component == MasksRead::Invalid)
                    return component;
                known = known && component == MasksRead::Read;
                if (p == 0) {
                    static_cast<Adjustments::MaskComponent &>(mask) = read.component;
                    mask.partInvert = read.invert;
                } else {
                    mask.moreParts.push_back(std::move(read));
                }
            }
        }
        // Checked to the end, so a malformed mask after an unknown one is still invalid.
        unknown = unknown || !known;
        const auto controls = local.toObject();
        int controlCount = 0;
        for (int l = 0; l < Adjustments::Mask::LocalCount; ++l) {
            const auto value = controls.value(QLatin1String(adjustmentTable[Adjustments::Mask::localControls[l]].key));
            if (value.isUndefined())
                continue;
            // A control at 0 isn't written.
            if (!wholeNumber(value) || value.toInt() == 0)
                return MasksRead::Invalid;
            mask.local[l] = value.toInt();
            ++controlCount;
        }
        if (controlCount != controls.size() || ids.contains(mask.id))
            return MasksRead::Invalid;
        ids.insert(mask.id);
        if (known) {
            // As the writer stores it: a version 2 mask of one inverted part reads as the mask inverted.
            mask.foldSinglePart();
            if (!mask.valid())
                return MasksRead::Invalid;
            masks.push_back(mask);
        } else if (!Adjustments::Mask::validId(mask.id) || !Adjustments::Mask::validName(mask.name)) {
            return MasksRead::Invalid;
        }
    }
    if (unknown) {
        masks.clear();
        return MasksRead::Unknown;
    }
    Adjustments read;
    read.masks = masks;
    if (!read.brushWithinLimits()) {
        masks.clear();
        return MasksRead::Invalid;
    }
    return MasksRead::Read;
}

// Retouching (issue #24): {"version": 1, "spots": [...]}, each spot {"type": "heal" or "clone",
// "target": [x, y], "source": [x, y], "size", "feather", "opacity"}, or (slice 3) {"type": "redeye",
// "target", "size", "pupil", "darken"} or {"type": "peteye", "target", "size", "pupil", "catchlight"}
// (a boolean). Only spots decodeRetouch
// accepts are written, at most Adjustments::MaxSpots, so a bad spot can't make the catalog
// unreadable once saved; none, and the recipe has no key.
constexpr int retouchVersion = 1;

// Lens blur (issue #25): {"amount", "focus", "range", "transition" (whole numbers 0..100), "map" (the
// depth map as a coverage map is stored), "model", "modelSha256"}, present only once a map is made.
// Builds before #25 don't know the key and drop it when they save the photo (maintainer decision,
// December 16, 2026, as for #13's controls).
QJsonObject encodeLensBlur(Adjustments::LensBlur blur) {
    // Its brushes are lensBlurBrush's to check: a stroke that can't be written leaves the map.
    blur.focusBrush = blur.blurBrush = Adjustments::LensBlur::brush();
    if (!blur.present() || !blur.valid())
        return {};
    const QString map = encodeCoverage(blur.map);
    if (map.isEmpty())
        return {};
    return {{"amount", blur.amount}, {"focus", blur.focus}, {"range", blur.range},
            {"transition", blur.transition}, {"map", map}, {"model", blur.model},
            {"modelSha256", blur.modelSha256}};
}

// Lens blur's brushes (issue #25 slice 2): {"focus": [strokes], "blur": [strokes]}, a top-level key
// of its own beside lensBlur, written only with strokes (maintainer decision, December 16, 2026).
// lensBlur is read strictly, so a key inside it would make slice 1's builds refuse the catalog; this
// one they ignore, showing the blur without the brushes and dropping it when they save the photo.
// Points are on the brush grid, as a brush mask's, and only what the reader accepts is written.
QJsonObject encodeLensBlurBrush(Adjustments::LensBlur blur) {
    if (!blur.present() || !blur.brushed())
        return {};
    for (auto *brush : {&blur.focusBrush, &blur.blurBrush})
        for (auto &stroke : brush->strokes)
            for (auto &point : stroke.points)
                point = onBrushGrid(point);
    if (!blur.valid())
        return {};
    return {{"focus", encodeStrokes(blur.focusBrush.strokes)}, {"blur", encodeStrokes(blur.blurBrush.strokes)}};
}

bool decodeLensBlurBrush(const QJsonValue &stored, Adjustments::LensBlur &blur) {
    const QJsonObject object = stored.toObject();
    if (!stored.isObject() || object.size() != 2 || !blur.present())
        return false;
    int points = 0;
    if (!decodeStrokes(object.value("focus"), points, blur.focusBrush.strokes) ||
        !decodeStrokes(object.value("blur"), points, blur.blurBrush.strokes))
        return false;
    return blur.brushed() && blur.valid();
}

bool decodeLensBlur(const QJsonValue &stored, Adjustments::LensBlur &blur) {
    blur = {};
    const QJsonObject object = stored.toObject();
    if (!stored.isObject() || object.size() != 7)
        return false;
    for (const auto &[key, value] : {std::pair{"amount", &blur.amount}, {"focus", &blur.focus},
                                     {"range", &blur.range}, {"transition", &blur.transition}}) {
        const QJsonValue number = object.value(QLatin1String(key));
        if (!wholeNumber(number))
            return false;
        *value = number.toInt();
    }
    const QJsonValue model = object.value("model"), sha256 = object.value("modelSha256");
    if (!model.isString() || !sha256.isString() || !decodeCoverage(object.value("map"), blur.map))
        return false;
    blur.model = model.toString();
    blur.modelSha256 = sha256.toString();
    return blur.present() && blur.valid();
}

QJsonObject encodeRetouch(const std::vector<Adjustments::Spot> &spots) {
    QJsonArray list;
    for (const auto &spot : spots) {
        if (!spot.valid() || list.size() >= Adjustments::MaxSpots)
            continue;
        QJsonObject entry{{"target", QJsonArray{spot.target.x(), spot.target.y()}}, {"size", spot.size}};
        switch (spot.type) {
        case Adjustments::Spot::Heal:
        case Adjustments::Spot::Clone:
            entry.insert("type", spot.type == Adjustments::Spot::Heal ? "heal" : "clone");
            entry.insert("source", QJsonArray{spot.source.x(), spot.source.y()});
            entry.insert("feather", spot.feather);
            entry.insert("opacity", spot.opacity);
            break;
        case Adjustments::Spot::RedEye:
            entry.insert("type", "redeye");
            entry.insert("pupil", spot.pupil);
            entry.insert("darken", spot.darken);
            break;
        case Adjustments::Spot::PetEye:
            entry.insert("type", "peteye");
            entry.insert("pupil", spot.pupil);
            entry.insert("catchlight", spot.catchlight);
            break;
        }
        list.append(entry);
    }
    return list.isEmpty() ? QJsonObject() : QJsonObject{{"version", retouchVersion}, {"spots", list}};
}

// As MasksRead: Unknown is a newer version or a spot type this build doesn't know, from a newer
// Photo Lab, read as no spots and kept; anything else malformed is an invalid record.
MasksRead decodeRetouch(const QJsonValue &stored, std::vector<Adjustments::Spot> &spots) {
    spots.clear();
    const auto object = stored.toObject();
    const auto version = object.value("version");
    if (!stored.isObject() || !wholeNumber(version))
        return MasksRead::Invalid;
    if (version.toInt() != retouchVersion)
        return version.toInt() > retouchVersion ? MasksRead::Unknown : MasksRead::Invalid;
    const auto list = object.value("spots");
    if (object.size() != 2 || !list.isArray() || list.toArray().isEmpty() ||
        list.toArray().size() > Adjustments::MaxSpots)
        return MasksRead::Invalid;
    const auto point = [](const QJsonValue &value, QPointF &into) {
        const auto pair = value.toArray();
        if (!value.isArray() || pair.size() != 2 || !pair[0].isDouble() || !pair[1].isDouble())
            return false;
        into = QPointF(pair[0].toDouble(), pair[1].toDouble());
        return true;
    };
    bool unknown = false;
    for (const auto &entry : list.toArray()) {
        const auto fields = entry.toObject();
        const auto type = fields.value("type");
        if (!entry.isObject() || !type.isString())
            return MasksRead::Invalid;
        Adjustments::Spot spot;
        const auto size = fields.value("size");
        if (type.toString() == "redeye" || type.toString() == "peteye") {
            const bool red = type.toString() == "redeye";
            spot.type = red ? Adjustments::Spot::RedEye : Adjustments::Spot::PetEye;
            const auto pupil = fields.value("pupil"), darken = fields.value("darken"),
                       catchlight = fields.value("catchlight");
            if (fields.size() != 5 || !point(fields.value("target"), spot.target) || !size.isDouble() ||
                !wholeNumber(pupil) || (red ? !wholeNumber(darken) : !catchlight.isBool()))
                return MasksRead::Invalid;
            spot.size = size.toDouble();
            spot.pupil = pupil.toInt();
            if (red)
                spot.darken = darken.toInt();
            else
                spot.catchlight = catchlight.toBool();
            // No source: it stays on the target.
            spot.source = spot.target;
            if (!spot.valid())
                return MasksRead::Invalid;
            spots.push_back(spot);
            continue;
        }
        if (type.toString() == "heal") {
            spot.type = Adjustments::Spot::Heal;
        } else if (type.toString() == "clone") {
            spot.type = Adjustments::Spot::Clone;
        } else {
            // A newer Photo Lab's kind of spot, whose fields this build can't check. The rest are
            // still checked, so a malformed spot beside it is invalid.
            unknown = true;
            continue;
        }
        const auto feather = fields.value("feather"), opacity = fields.value("opacity");
        if (fields.size() != 6 || !point(fields.value("target"), spot.target) ||
            !point(fields.value("source"), spot.source) || !size.isDouble() || !wholeNumber(feather) ||
            !wholeNumber(opacity))
            return MasksRead::Invalid;
        spot.size = size.toDouble();
        spot.feather = feather.toInt();
        spot.opacity = opacity.toInt();
        if (!spot.valid())
            return MasksRead::Invalid;
        spots.push_back(spot);
    }
    if (unknown) {
        spots.clear();
        return MasksRead::Unknown;
    }
    return MasksRead::Read;
}

// The photo's recipe: its edits and, for a photo cataloged once Photo Lab applied a PNG's eXIf
// orientation, "pngExifOrientation": true. Photos cataloged before have no such key and keep
// decoding without it, so their size and crop stay as they were edited (maintainer decision, #114).
QString encodeRecipe(const Adjustments &edits, bool pngExifOrientation) {
    QJsonObject recipe{{"rotation", edits.rotation}};
    if (pngExifOrientation)
        recipe.insert("pngExifOrientation", true);
    // Straighten, flip, and perspective (issue #17), only when set, so an edit without them stores
    // what it did.
    if (edits.straighten)
        recipe.insert("straighten", edits.straighten);
    if (edits.flipHorizontal)
        recipe.insert("flipHorizontal", true);
    if (edits.flipVertical)
        recipe.insert("flipVertical", true);
    if (edits.perspectiveVertical)
        recipe.insert("perspectiveVertical", edits.perspectiveVertical);
    if (edits.perspectiveHorizontal)
        recipe.insert("perspectiveHorizontal", edits.perspectiveHorizontal);
    for (const auto &row : adjustmentTable) {
        // Issue #21's refinements of Glow, Grain, and Vignette (the effects after Glow's style) only
        // when set, like the geometry above: a recipe or edit preset without them is one a build from
        // before them reads (it refuses a preset holding a key it doesn't know), and they read as 0
        // when missing.
        // Calibration (issue #237) likewise, so a recipe without it is byte for byte what it was.
        const bool refinement = (row.control >= Adjustments::GlowStyle && row.control < firstDetailControl()) ||
                                row.group == AdjustmentGroup::Calibration;
        if (!refinement || edits.values[row.control])
            recipe.insert(QLatin1String(row.key), edits.values[row.control]);
    }
    // Point curves (issue #13): only the channels that aren't the identity, and no key without any,
    // so an edit without curves stores exactly what it did before.
    QJsonObject curves;
    for (int c = 0; c < Adjustments::CurveCount; ++c) {
        if (curveIsIdentity(edits.curves[c]))
            continue;
        QJsonArray points;
        for (const QPoint p : edits.curves[c])
            points.append(QJsonArray{p.x(), p.y()});
        curves.insert(QLatin1String(curveKeys[c]), points);
    }
    if (!curves.isEmpty())
        recipe.insert("curves", curves);
    // Sampled colors (issue #14): no key without any, like the curves.
    QJsonArray sampled;
    for (const auto &color : edits.sampledColors) {
        QJsonObject entry;
        const auto fields = color.fields();
        for (int f = 0; f < Adjustments::SampledColor::FieldCount; ++f)
            entry.insert(QLatin1String(Adjustments::SampledColor::keys[f]), fields[f]);
        sampled.append(entry);
    }
    if (!sampled.isEmpty())
        recipe.insert("sampledColors", sampled);
    if (!edits.cropAspect.isEmpty())
        recipe.insert("cropAspect", QJsonObject{{"width", edits.cropAspect.width()}, {"height", edits.cropAspect.height()}});
    if (edits.crop.isValid()) {
        recipe.insert("crop", QJsonObject{{"x", edits.crop.x()}, {"y", edits.crop.y()},
                                         {"width", edits.crop.width()}, {"height", edits.crop.height()}});
    }
    // A camera profile (issue #144), only when one is chosen.
    // Only what decodeRecipe accepts, so a bad value can't make the catalog unreadable once saved:
    // an id that isn't a store id develops in the built-in color, and a long name is shortened.
    if (isCameraProfileId(edits.cameraProfile.id))
        recipe.insert("cameraProfile", QJsonObject{{"id", edits.cameraProfile.id},
                                                   {"name", edits.cameraProfile.name.left(maximumCameraProfileName)}});
    // A look (issue #144, slice 4), likewise only when chosen, and only as decodeRecipe accepts it.
    if (isLookId(edits.look.id))
        recipe.insert("look", QJsonObject{{"id", edits.look.id},
                                          {"name", edits.look.name.left(maximumLookName)},
                                          {"amount", std::clamp(edits.look.amount, Adjustments::LookChoice::MinAmount,
                                                                Adjustments::LookChoice::MaxAmount)}});
    // A lens profile (issue #18, slice 3), only when applied, and only as decodeRecipe accepts it.
    // Its numbers are written as doubles, which JSON keeps exactly, so they read back equal.
    if (const auto &profile = edits.lensProfile; profile.valid()) {
        QJsonObject object{{"maker", profile.maker},
                           {"model", profile.model},
                           {"cropFactor", profile.cropFactor},
                           {"cameraCropFactor", profile.cameraCropFactor},
                           {"focalLength", profile.focalLength},
                           {"aperture", profile.aperture},
                           {"lensType", profile.calibration.lensType},
                           {"aspectRatio", profile.calibration.aspectRatio}};
        const auto model = [&](const char *key, const QString &name, const std::vector<double> &terms) {
            if (name.isEmpty())
                return;
            QJsonArray values;
            for (const double term : terms)
                values.append(term);
            object.insert(QLatin1String(key), QJsonObject{{"model", name}, {"terms", values}});
        };
        model("distortion", profile.calibration.distortionModel, profile.calibration.distortion);
        model("tca", profile.calibration.tcaModel, profile.calibration.tca);
        model("vignetting", profile.calibration.vignettingModel, profile.calibration.vignetting);
        recipe.insert("lensProfile", object);
    }
    // Masks (issue #22), only when there are any, so an edit without them stores what it did.
    if (const QJsonObject masks = encodeMasks(edits.masks); !masks.isEmpty())
        recipe.insert("masks", masks);
    // A newer Photo Lab's masks go back as they came, so this build never loses them.
    else if (edits.hasUnknownMasks())
        recipe.insert("masks", QJsonDocument::fromJson(edits.unknownMasks.toUtf8()).object());
    // Spots (issue #24), likewise only when there are any, and a newer Photo Lab's as they came.
    if (const QJsonObject retouch = encodeRetouch(edits.spots); !retouch.isEmpty())
        recipe.insert("retouch", retouch);
    else if (edits.hasUnknownRetouch())
        recipe.insert("retouch", QJsonDocument::fromJson(edits.unknownRetouch.toUtf8()).object());
    // Lens blur (issue #25), once its depth map is made.
    if (const QJsonObject blur = encodeLensBlur(edits.lensBlur); !blur.isEmpty()) {
        recipe.insert("lensBlur", blur);
        if (const QJsonObject brush = encodeLensBlurBrush(edits.lensBlur); !brush.isEmpty())
            recipe.insert("lensBlurBrush", brush);
    }
    return QString::fromUtf8(QJsonDocument(recipe).toJson(QJsonDocument::Compact));
}

// masksUnknown, when given, is set when the recipe's masks are from a newer Photo Lab: they render as
// none, and edits.unknownMasks keeps them to be written back unchanged. retouchUnknown likewise for
// its spots (issue #24) and edits.unknownRetouch.
bool decodeRecipe(const QString &stored, const QSize &size, Adjustments &edits, bool &pngExifOrientation,
                  bool *masksUnknown = nullptr, bool *retouchUnknown = nullptr) {
    const auto document = QJsonDocument::fromJson(stored.toUtf8());
    if (!document.isObject())
        return false;
    const auto recipe = document.object();
    if (masksUnknown)
        *masksUnknown = false;
    edits.masks.clear();
    edits.unknownMasks.clear();
    if (recipe.contains("masks")) {
        switch (decodeMasks(recipe.value("masks"), edits.masks)) {
        case MasksRead::Invalid:
            return false;
        case MasksRead::Unknown:
            if (masksUnknown)
                *masksUnknown = true;
            edits.unknownMasks = QString::fromUtf8(
                QJsonDocument(recipe.value("masks").toObject()).toJson(QJsonDocument::Compact));
            break;
        case MasksRead::Read:
            break;
        }
    }
    if (retouchUnknown)
        *retouchUnknown = false;
    edits.spots.clear();
    edits.unknownRetouch.clear();
    if (recipe.contains("retouch")) {
        switch (decodeRetouch(recipe.value("retouch"), edits.spots)) {
        case MasksRead::Invalid:
            return false;
        case MasksRead::Unknown:
            if (retouchUnknown)
                *retouchUnknown = true;
            edits.unknownRetouch = QString::fromUtf8(
                QJsonDocument(recipe.value("retouch").toObject()).toJson(QJsonDocument::Compact));
            break;
        case MasksRead::Read:
            break;
        }
    }
    edits.lensBlur = {};
    if (recipe.contains("lensBlur") && !decodeLensBlur(recipe.value("lensBlur"), edits.lensBlur))
        return false;
    if (recipe.contains("lensBlurBrush") && !decodeLensBlurBrush(recipe.value("lensBlurBrush"), edits.lensBlur))
        return false;
    const auto orientation = recipe.value("pngExifOrientation");
    if (!orientation.isUndefined() && !orientation.isBool())
        return false;
    pngExifOrientation = orientation.toBool(false);
    const auto rotation = recipe.value("rotation");
    edits.rotation = rotation.isUndefined() ? 0 : rotation.toInt(-1);
    if (edits.rotation < 0 || edits.rotation > 3)
        return false;
    const auto straighten = recipe.value("straighten");
    edits.straighten = straighten.isUndefined() ? 0 : straighten.toInt(Adjustments::MaxStraighten + 1);
    if (std::abs(edits.straighten) > Adjustments::MaxStraighten)
        return false;
    for (const auto &[key, flip] : {std::pair{"flipHorizontal", &edits.flipHorizontal}, {"flipVertical", &edits.flipVertical}}) {
        const auto stored = recipe.value(QLatin1String(key));
        if (!stored.isUndefined() && !stored.isBool())
            return false;
        *flip = stored.toBool(false);
    }
    for (const auto &[key, tilt] : {std::pair{"perspectiveVertical", &edits.perspectiveVertical},
                                    {"perspectiveHorizontal", &edits.perspectiveHorizontal}}) {
        const auto stored = recipe.value(QLatin1String(key));
        *tilt = stored.isUndefined() ? 0 : stored.toInt(Adjustments::MaxPerspective + 1);
        if (std::abs(*tilt) > Adjustments::MaxPerspective)
            return false;
    }

    // A camera profile (issue #144): a store id and a name. The file itself may be missing.
    const auto profile = recipe.value("cameraProfile");
    edits.cameraProfile = {};
    if (!profile.isUndefined()) {
        const auto object = profile.toObject();
        const auto id = object.value("id"), name = object.value("name");
        if (!profile.isObject() || object.size() != 2 || !id.isString() || !isCameraProfileId(id.toString())
            || !name.isString() || name.toString().size() > maximumCameraProfileName)
            return false;
        edits.cameraProfile = {id.toString(), name.toString()};
    }
    // A look: a store id, a name, and an amount. The file itself may be missing.
    const auto look = recipe.value("look");
    edits.look = {};
    if (!look.isUndefined()) {
        const auto object = look.toObject();
        const auto id = object.value("id"), name = object.value("name"), amount = object.value("amount");
        const int value = amount.isDouble() && amount.toDouble() == std::floor(amount.toDouble()) ? amount.toInt(-1) : -1;
        if (!look.isObject() || object.size() != 3 || !id.isString() || !isLookId(id.toString()) || !name.isString() ||
            name.toString().size() > maximumLookName || value < Adjustments::LookChoice::MinAmount ||
            value > Adjustments::LookChoice::MaxAmount)
            return false;
        edits.look = {id.toString(), name.toString(), value};
    }
    // A lens profile: the database entry's name, what it is evaluated at, and its numbers there. A
    // profile written before its numbers were stored (only ever by this feature's unmerged branch)
    // reads as none.
    const auto lensProfile = recipe.value("lensProfile");
    edits.lensProfile = {};
    if (!lensProfile.isUndefined()) {
        const auto object = lensProfile.toObject();
        static const QStringList strings{"maker", "model"};
        static const QStringList numbers{"cropFactor", "cameraCropFactor", "focalLength", "aperture"};
        if (!lensProfile.isObject())
            return false;
        for (const auto &key : strings)
            if (!object.value(key).isString())
                return false;
        for (const auto &key : numbers)
            if (!object.value(key).isDouble())
                return false;
        const bool withoutNumbers = object.size() == strings.size() + numbers.size();
        Adjustments::LensProfileChoice choice{object.value("maker").toString(), object.value("model").toString(),
                                              object.value("cropFactor").toDouble(),
                                              object.value("cameraCropFactor").toDouble(),
                                              object.value("focalLength").toDouble(), object.value("aperture").toDouble(),
                                              {}};
        if (!withoutNumbers) {
            auto &calibration = choice.calibration;
            const auto type = object.value("lensType"), aspect = object.value("aspectRatio");
            if (!type.isString() || !aspect.isDouble())
                return false;
            calibration.lensType = type.toString();
            calibration.aspectRatio = aspect.toDouble();
            int keys = strings.size() + numbers.size() + 2;
            const auto model = [&](const char *key, QString &name, std::vector<double> &terms) {
                const auto value = object.value(QLatin1String(key));
                if (value.isUndefined())
                    return true;
                ++keys;
                const auto entry = value.toObject();
                const auto modelName = entry.value("model"), values = entry.value("terms");
                if (!value.isObject() || entry.size() != 2 || !modelName.isString() || !values.isArray())
                    return false;
                name = modelName.toString();
                for (const auto &term : values.toArray()) {
                    if (!term.isDouble())
                        return false;
                    terms.push_back(term.toDouble());
                }
                // A model named is one with its terms: never empty.
                return !name.isEmpty();
            };
            if (!model("distortion", calibration.distortionModel, calibration.distortion) ||
                !model("tca", calibration.tcaModel, calibration.tca) ||
                !model("vignetting", calibration.vignettingModel, calibration.vignetting) || keys != object.size() ||
                !choice.valid())
                return false;
            edits.lensProfile = choice;
        }
    }

    for (const auto &row : adjustmentTable) {
        const auto storedControl = recipe.value(QLatin1String(row.key));
        const int value = storedControl.isUndefined() ? 0 : storedControl.toInt(1000);
        if (value < row.minimum || value > row.maximum)
            return false;
        edits.values[row.control] = value;
    }
    edits.curves = {};
    if (recipe.contains("curves")) {
        const auto curves = recipe.value("curves");
        if (!curves.isObject())
            return false;
        for (int c = 0; c < Adjustments::CurveCount; ++c) {
            const auto storedCurve = curves.toObject().value(QLatin1String(curveKeys[c]));
            if (storedCurve.isUndefined())
                continue;
            if (!storedCurve.isArray())
                return false;
            std::vector<QPoint> points;
            for (const auto &point : storedCurve.toArray()) {
                const auto xy = point.toArray();
                if (xy.size() != 2 || !xy[0].isDouble() || !xy[1].isDouble())
                    return false;
                points.push_back(QPoint(xy[0].toInt(-1), xy[1].toInt(-1)));
            }
            if (points.empty() || !curveIsValid(points))
                return false;
            edits.curves[c] = normalizedCurve(points);
        }
    }
    edits.sampledColors.clear();
    if (recipe.contains("sampledColors")) {
        const auto sampled = recipe.value("sampledColors");
        if (!sampled.isArray() || sampled.toArray().size() > Adjustments::MaxSampledColors)
            return false;
        for (const auto &stored : sampled.toArray()) {
            if (!stored.isObject())
                return false;
            std::array<int, Adjustments::SampledColor::FieldCount> fields{};
            for (int f = 0; f < Adjustments::SampledColor::FieldCount; ++f) {
                const auto field = stored.toObject().value(QLatin1String(Adjustments::SampledColor::keys[f]));
                // Whole numbers only; a missing field is invalid, since a sample has no neutral value.
                if (!field.isDouble() || field.toDouble() != std::floor(field.toDouble()) || std::abs(field.toDouble()) > 1000)
                    return false;
                fields[f] = field.toInt();
            }
            const auto color = Adjustments::SampledColor::fromFields(fields);
            if (!color.valid())
                return false;
            edits.sampledColors.push_back(color);
        }
    }
    // A locked crop aspect (issue #17): positive terms in lowest form, read as free when missing.
    if (recipe.contains("cropAspect")) {
        const auto aspect = recipe.value("cropAspect").toObject();
        const int width = aspect.value("width").toInt(0), height = aspect.value("height").toInt(0);
        const QSize reduced = Adjustments::reducedAspect(width, height);
        if (reduced.isEmpty() || reduced != QSize(width, height) || !Adjustments::validAspect(reduced))
            return false;
        edits.cropAspect = reduced;
    }
    const QSize canvas = edits.rotation % 2 ? size.transposed() : size;
    if (!recipe.contains("crop")) {
        // A warped photo always has a crop inside it; a recipe without one gets the largest.
        edits.crop = constrainCrop({}, canvas, warpOf(edits), edits.cropAspect);
        return true;
    }
    const auto crop = recipe.value("crop").toObject();
    const int x = crop.value("x").toInt(-1);
    const int y = crop.value("y").toInt(-1);
    const int width = crop.value("width").toInt(0);
    const int height = crop.value("height").toInt(0);
    const QSize rotated = edits.rotation % 2 ? size.transposed() : size;
    if (x < 0 || y < 0 || width <= 0 || height <= 0 ||
        qint64(x) + width > rotated.width() || qint64(y) + height > rotated.height())
        return false;
    edits.crop = constrainCrop(QRect(x, y, width, height), canvas, warpOf(edits), edits.cropAspect);
    return true;
}

QString invalidMetadataError() {
    return QStringLiteral("The catalog contains invalid metadata.");
}

// ISO 8601 "YYYY-MM-DDThh:mm:ss" with up to nine fractional digits naming a real date and
// time, optionally followed by "Z" or "+hh:mm"/"-hh:mm" within ±14:00 when allowOffset.
bool isIsoDateTime(const QString &text, bool allowOffset) {
    static const QRegularExpression pattern(QStringLiteral(
        "^(\\d{4})-(\\d{2})-(\\d{2})T(\\d{2}):(\\d{2}):(\\d{2})(\\.\\d{1,9})?(Z|([+-])(\\d{2}):(\\d{2}))?$"));
    const auto match = pattern.match(text);
    if (!match.hasMatch())
        return false;
    const auto part = [&](int n) { return match.captured(n).toInt(); };
    if (!QDate(part(1), part(2), part(3)).isValid() || !QTime(part(4), part(5), part(6)).isValid())
        return false;
    if (match.captured(8).isEmpty())
        return true;
    return allowOffset && part(11) < 60 && part(10) * 60 + part(11) <= MetadataLimits::maxUtcOffsetMinutes;
}

bool inRange(const std::optional<double> &value, double minimum, double maximum, bool exclusiveMinimum = false) {
    if (!value)
        return true;
    return std::isfinite(*value) && (exclusiveMinimum ? *value > minimum : *value >= minimum) && *value <= maximum;
}

bool validMetadata(const CatalogPhoto &photo) {
    if (const auto &metadata = photo.metadata) {
        static const QRegularExpression sha256(QStringLiteral("^[0-9a-f]{64}$"));
        if ((!metadata->captureOverride.isEmpty() && !isIsoDateTime(metadata->captureOverride, true)) ||
            (!metadata->sidecarSha256.isEmpty() && !sha256.match(metadata->sidecarSha256).hasMatch()) ||
            (metadata->sidecarSize && *metadata->sidecarSize < 0) || metadata->iptcUnread > iptc::allFields ||
            !std::all_of(metadata->keywords.cbegin(), metadata->keywords.cend(), isValidKeywordPath))
            return false;
    }
    if (const auto &source = photo.source) {
        if ((!source->capturedAt.isEmpty() && !isIsoDateTime(source->capturedAt, false)) ||
            (source->utcOffsetMinutes && std::abs(*source->utcOffsetMinutes) > MetadataLimits::maxUtcOffsetMinutes) ||
            !inRange(source->focalLengthMm, 0, MetadataLimits::maxFocalLengthMm, true) ||
            !inRange(source->fNumber, 0, MetadataLimits::maxFNumber, true) ||
            !inRange(source->exposureSeconds, 0, MetadataLimits::maxExposureSeconds, true) ||
            (source->iso && (*source->iso < 1 || *source->iso > MetadataLimits::maxIso)) ||
            (source->focalLength35mm &&
             (*source->focalLength35mm < 1 || *source->focalLength35mm > MetadataLimits::maxFocalLengthMm)) ||
            !inRange(source->gpsLatitude, -MetadataLimits::maxLatitude, MetadataLimits::maxLatitude) ||
            !inRange(source->gpsLongitude, -MetadataLimits::maxLongitude, MetadataLimits::maxLongitude) ||
            source->gpsLatitude.has_value() != source->gpsLongitude.has_value())
            return false;
    }
    return true;
}

// Keyword names (see keywordName) without repeats by keywordKey; the first spelling wins.
QStringList normalizedKeywords(const QStringList &keywords) {
    QStringList result;
    QSet<QString> seen;
    for (const auto &keyword : keywords) {
        const QString key = keywordKey(keyword);
        if (!seen.contains(key)) {
            seen.insert(key);
            result.append(keywordName(keyword));
        }
    }
    return result;
}

QVariant nullable(const QString &text) {
    return text.isEmpty() ? QVariant() : QVariant(text);
}

template <typename T> QVariant nullable(const std::optional<T> &value) {
    return value ? QVariant::fromValue(*value) : QVariant();
}

// A stored INTEGER, or NULL. Other storage classes are invalid.
bool readInteger(const QVariant &value, std::optional<qint64> &result) {
    result.reset();
    if (value.isNull())
        return true;
    switch (value.metaType().id()) {
    case QMetaType::Int:
    case QMetaType::LongLong:
        result = value.toLongLong();
        return true;
    default:
        return false;
    }
}

bool readInteger(const QVariant &value, std::optional<int> &result) {
    std::optional<qint64> wide;
    result.reset();
    if (!readInteger(value, wide))
        return false;
    if (!wide)
        return true;
    if (*wide < std::numeric_limits<int>::min() || *wide > std::numeric_limits<int>::max())
        return false;
    result = int(*wide);
    return true;
}

// A stored REAL or INTEGER, or NULL.
bool readReal(const QVariant &value, std::optional<double> &result) {
    result.reset();
    if (value.isNull())
        return true;
    switch (value.metaType().id()) {
    case QMetaType::Double:
    case QMetaType::Int:
    case QMetaType::LongLong:
        result = value.toDouble();
        return true;
    default:
        return false;
    }
}

QVariant keywordParentValue(qint64 parent) {
    return parent == 0 ? QVariant(QMetaType(QMetaType::LongLong)) : QVariant(qlonglong(parent));
}

// The id of the keyword at path (issue #236), adding it and any missing parents when create is set;
// 0 when it isn't there. A top-level keyword stored before the tree whose name holds the separator
// is found only by its marked name (KeywordLiteralMark). error is set when a statement fails. cache,
// when given, holds the ids found so far by keywordKey of the path, for a save in which the tree
// doesn't change.
qint64 findKeyword(QSqlDatabase &database, const QString &path, bool create, QString &error,
                   QHash<QString, qint64> *cache = nullptr) {
    const QString pathKey = keywordKey(path);
    if (cache) {
        if (const auto found = cache->constFind(pathKey); found != cache->cend())
            return *found;
    }
    QSqlQuery query(database);
    const auto fail = [&] {
        error = query.lastError().text();
        return qint64(0);
    };
    const auto lookUp = [&](qint64 parent, const QString &name) -> std::optional<qint64> {
        if (!query.prepare("SELECT id FROM keywords WHERE ifnull(parent_id, 0) = ? AND name_key = ?"))
            return std::nullopt;
        query.addBindValue(qlonglong(parent));
        query.addBindValue(keywordKey(name));
        if (!query.exec())
            return std::nullopt;
        const qint64 id = query.next() ? query.value(0).toLongLong() : 0;
        query.finish();
        return id;
    };
    // Only the parts are looked up: a marked name is one part, so "\x1Fa|b" finds the legacy top-level
    // "a|b", while the unmarked path "a|b" walks to "b" under "a" and never reaches that legacy row.
    std::optional<qint64> id = 0;
    qint64 parent = 0;
    for (const auto &part : keywordPathParts(path)) {
        id = lookUp(parent, part);
        if (!id)
            return fail();
        if (*id == 0) {
            if (!create)
                return 0;
            if (!query.prepare("INSERT INTO keywords(name, name_key, parent_id) VALUES (?, ?, ?)"))
                return fail();
            query.addBindValue(part);
            query.addBindValue(keywordKey(part));
            query.addBindValue(keywordParentValue(parent));
            if (!query.exec())
                return fail();
            id = query.lastInsertId().toLongLong();
            if (*id == 0) {
                error = QStringLiteral("Could not find a saved keyword.");
                return 0;
            }
        }
        parent = *id;
    }
    if (cache)
        cache->insert(pathKey, *id);
    return *id;
}

// Whether candidate is the keyword with id or below it, following candidate's parents up; a cycle in
// the stored tree counts as yes, so nothing is moved into one.
bool isSameOrBelow(QSqlDatabase &database, qint64 candidate, qint64 id, QString &error) {
    QSqlQuery query(database);
    for (int steps = 0; candidate != 0; ++steps) {
        if (candidate == id || steps > 100000)
            return true;
        if (!query.prepare("SELECT ifnull(parent_id, 0) FROM keywords WHERE id = ?")) {
            error = query.lastError().text();
            return true;
        }
        query.addBindValue(qlonglong(candidate));
        if (!query.exec()) {
            error = query.lastError().text();
            return true;
        }
        candidate = query.next() ? query.value(0).toLongLong() : 0;
        query.finish();
    }
    return false;
}

QString keywordNotFoundError() {
    return QStringLiteral("The keyword isn't in the catalog.");
}

QString keywordTakenError() {
    return QStringLiteral("A keyword with that name is already there.");
}

// Whether a keyword already sits under parent (0: the top level) with name's key, other than except.
bool siblingTaken(QSqlDatabase &database, qint64 parent, const QString &name, qint64 except, QString &error) {
    QSqlQuery query(database);
    if (!query.prepare("SELECT 1 FROM keywords WHERE ifnull(parent_id, 0) = ? AND name_key = ? AND id <> ?")) {
        error = query.lastError().text();
        return true;
    }
    query.addBindValue(qlonglong(parent));
    query.addBindValue(keywordKey(name));
    query.addBindValue(qlonglong(except));
    if (!query.exec()) {
        error = query.lastError().text();
        return true;
    }
    return query.next();
}

// Applies one change to the keyword tree (issue #236). Photos stay linked to their keywords by id, so a
// rename or move changes the path of every photo tagged with the keyword or its children.
QString applyKeywordChange(QSqlDatabase &database, const CatalogKeywordChange &change) {
    if (!isValidKeywordPath(change.path))
        return invalidMetadataError();
    QString error;
    // A keyword a queued photo was just tagged with may not be saved yet: the photos are written after
    // the changes, so it is added here.
    const qint64 id = findKeyword(database, change.path, true, error);
    if (!error.isEmpty())
        return error;
    if (change.kind == CatalogKeywordChange::Create)
        return {};
    if (id == 0)
        return keywordNotFoundError();
    QSqlQuery query(database);
    switch (change.kind) {
    case CatalogKeywordChange::Rename: {
        const QString name = keywordName(change.value);
        if (!isValidKeywordNodeName(name))
            return invalidMetadataError();
        if (!query.prepare("SELECT ifnull(parent_id, 0) FROM keywords WHERE id = ?"))
            return query.lastError().text();
        query.addBindValue(qlonglong(id));
        if (!query.exec() || !query.next())
            return query.lastError().isValid() ? query.lastError().text() : keywordNotFoundError();
        const qint64 parent = query.value(0).toLongLong();
        query.finish();
        if (siblingTaken(database, parent, name, id, error))
            return error.isEmpty() ? keywordTakenError() : error;
        if (!query.prepare("UPDATE keywords SET name = ?, name_key = ? WHERE id = ?"))
            return query.lastError().text();
        query.addBindValue(name);
        query.addBindValue(keywordKey(name));
        query.addBindValue(qlonglong(id));
        return query.exec() ? QString() : query.lastError().text();
    }
    case CatalogKeywordChange::Move: {
        qint64 parent = 0;
        if (!change.value.trimmed().isEmpty()) {
            if (!isValidKeywordPath(change.value))
                return invalidMetadataError();
            parent = findKeyword(database, change.value, true, error);
            if (!error.isEmpty())
                return error;
            if (isSameOrBelow(database, parent, id, error))
                return error.isEmpty() ? QStringLiteral("A keyword can't move under itself.") : error;
        }
        if (!query.prepare("SELECT name FROM keywords WHERE id = ?"))
            return query.lastError().text();
        query.addBindValue(qlonglong(id));
        if (!query.exec() || !query.next())
            return query.lastError().isValid() ? query.lastError().text() : keywordNotFoundError();
        const QString name = query.value(0).toString();
        query.finish();
        // A name holding the separator, kept from before the tree, would read as a path under a parent.
        if (parent != 0 && !isValidKeywordNodeName(name))
            return invalidMetadataError();
        if (siblingTaken(database, parent, name, id, error))
            return error.isEmpty() ? keywordTakenError() : error;
        if (!query.prepare("UPDATE keywords SET parent_id = ? WHERE id = ?"))
            return query.lastError().text();
        query.addBindValue(keywordParentValue(parent));
        query.addBindValue(qlonglong(id));
        return query.exec() ? QString() : query.lastError().text();
    }
    case CatalogKeywordChange::SetSynonyms: {
        if (!std::all_of(change.synonyms.cbegin(), change.synonyms.cend(), isValidKeyword))
            return invalidMetadataError();
        if (!query.prepare("DELETE FROM keyword_synonyms WHERE keyword_id = ?"))
            return query.lastError().text();
        query.addBindValue(qlonglong(id));
        if (!query.exec() ||
            !query.prepare("INSERT INTO keyword_synonyms(keyword_id, name, name_key, position) VALUES (?, ?, ?, ?)"))
            return query.lastError().text();
        int position = 0;
        QSet<QString> seen;
        for (const auto &synonym : change.synonyms) {
            const QString name = keywordName(synonym);
            if (seen.contains(keywordKey(name)))
                continue;
            seen.insert(keywordKey(name));
            query.bindValue(0, qlonglong(id));
            query.bindValue(1, name);
            query.bindValue(2, keywordKey(name));
            query.bindValue(3, position++);
            if (!query.exec())
                return query.lastError().text();
        }
        return {};
    }
    case CatalogKeywordChange::Create:
        break;
    }
    return {};
}

bool validKeywordSets(const QList<CatalogKeywordSet> &sets) {
    QSet<QString> ids;
    for (const auto &set : sets) {
        if (set.id.isEmpty() || ids.contains(set.id) || !isValidKeywordSetName(set.name) ||
            !std::all_of(set.keywords.cbegin(), set.keywords.cend(), isValidKeywordPath))
            return false;
        ids.insert(set.id);
    }
    return true;
}

// Replaces the stored keyword sets, adding any keyword they name that isn't there yet.
QString writeKeywordSets(QSqlDatabase &database, const QList<CatalogKeywordSet> &sets) {
    if (!validKeywordSets(sets))
        return invalidMetadataError();
    QSqlQuery query(database), member(database);
    if (!query.exec("DELETE FROM keyword_sets") ||
        !query.prepare("INSERT INTO keyword_sets(id, name, position) VALUES (?, ?, ?)") ||
        !member.prepare("INSERT INTO keyword_set_members(set_id, keyword_id, position) VALUES (?, ?, ?)"))
        return query.lastError().isValid() ? query.lastError().text() : member.lastError().text();
    for (qsizetype index = 0; index < sets.size(); ++index) {
        query.bindValue(0, sets[index].id);
        query.bindValue(1, sets[index].name.trimmed());
        query.bindValue(2, int(index));
        if (!query.exec())
            return query.lastError().text();
        QSet<qint64> added;
        int position = 0;
        for (const auto &keyword : sets[index].keywords) {
            QString error;
            const qint64 id = findKeyword(database, keyword, true, error);
            if (!error.isEmpty())
                return error;
            if (added.contains(id))
                continue;
            added.insert(id);
            member.bindValue(0, sets[index].id);
            member.bindValue(1, qlonglong(id));
            member.bindValue(2, position++);
            if (!member.exec())
                return member.lastError().text();
        }
    }
    return {};
}

// Removes the top-level keywords nothing uses any more: no photo, child, synonym, or set. A keyword
// with a parent is part of a tree the user built and stays.
QString removeUnusedKeywords(QSqlDatabase &database) {
    QSqlQuery cleanup(database);
    if (!cleanup.exec("DELETE FROM keywords WHERE parent_id IS NULL "
                      "AND NOT EXISTS (SELECT 1 FROM photo_keywords WHERE photo_keywords.keyword_id = keywords.id) "
                      "AND NOT EXISTS (SELECT 1 FROM keywords AS child WHERE child.parent_id = keywords.id) "
                      "AND NOT EXISTS (SELECT 1 FROM keyword_synonyms WHERE keyword_synonyms.keyword_id = keywords.id) "
                      "AND NOT EXISTS (SELECT 1 FROM keyword_set_members "
                      "WHERE keyword_set_members.keyword_id = keywords.id)"))
        return cleanup.lastError().text();
    return {};
}

// Writes the metadata of every photo that carries a value, leaving the rest untouched. Keywords are
// found by path, and added with any missing parents. Runs inside the caller's transaction.
QString writeMetadata(QSqlDatabase &database, const QList<CatalogPhoto> &photos) {
    const bool anyMetadata = std::any_of(photos.cbegin(), photos.cend(),
                                         [](const CatalogPhoto &photo) { return photo.metadata.has_value(); });
    const bool anySource = std::any_of(photos.cbegin(), photos.cend(),
                                       [](const CatalogPhoto &photo) { return photo.source.has_value(); });
    if (!anyMetadata && !anySource)
        return {};

    QSqlQuery fields(database), clearKeywords(database), link(database), source(database);
    QHash<QString, qint64> keywordIds;
    QString error;
    const auto prepare = [&](QSqlQuery &query, const char *statement) {
        if (error.isEmpty() && !query.prepare(QString::fromLatin1(statement)))
            error = query.lastError().text();
    };
    if (anyMetadata) {
        // The IPTC Core columns (schema v13) follow the earlier ones, in iptc::fields order.
        QString columns, values, updates;
        for (const auto &field : iptc::fields) {
            columns += QStringLiteral(", %1").arg(QLatin1String(field.column));
            values += QStringLiteral(", ?");
            updates += QStringLiteral(", %1 = excluded.%1").arg(QLatin1String(field.column));
        }
        const QString statement =
            QStringLiteral("INSERT INTO photo_metadata(photo_id, title, caption, creator, copyright, capture_override, "
                           "sidecar_sha256, sidecar_size, sidecar_mtime_ns, iptc_unread%1) "
                           "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?%2) "
                           "ON CONFLICT(photo_id) DO UPDATE SET title = excluded.title, caption = excluded.caption, "
                           "creator = excluded.creator, copyright = excluded.copyright, "
                           "capture_override = excluded.capture_override, sidecar_sha256 = excluded.sidecar_sha256, "
                           "sidecar_size = excluded.sidecar_size, sidecar_mtime_ns = excluded.sidecar_mtime_ns, "
                           "iptc_unread = excluded.iptc_unread%3")
                .arg(columns, values, updates);
        prepare(fields, statement.toUtf8().constData());
        prepare(clearKeywords, "DELETE FROM photo_keywords WHERE photo_id = ?");
        prepare(link, "INSERT OR IGNORE INTO photo_keywords(photo_id, keyword_id) VALUES (?, ?)");
    }
    if (anySource)
        prepare(source, "INSERT INTO source_metadata(photo_id, read_ok, captured_at, utc_offset_min, make, model, lens, "
                        "focal_mm, f_number, exposure_s, iso, gps_lat, gps_lon, focal_35mm) "
                        "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?) "
                        "ON CONFLICT(photo_id) DO UPDATE SET read_ok = excluded.read_ok, "
                        "captured_at = excluded.captured_at, utc_offset_min = excluded.utc_offset_min, "
                        "make = excluded.make, model = excluded.model, lens = excluded.lens, "
                        "focal_mm = excluded.focal_mm, f_number = excluded.f_number, "
                        "exposure_s = excluded.exposure_s, iso = excluded.iso, gps_lat = excluded.gps_lat, "
                        "gps_lon = excluded.gps_lon, focal_35mm = excluded.focal_35mm");
    if (!error.isEmpty())
        return error;

    for (const auto &photo : photos) {
        if (const auto &metadata = photo.metadata) {
            const QStringList values{photo.id, metadata->title, metadata->caption, metadata->creator,
                                     metadata->copyright};
            for (int index = 0; index < values.size(); ++index)
                fields.bindValue(index, values[index].isNull() ? QStringLiteral("") : values[index]);
            fields.bindValue(5, nullable(metadata->captureOverride));
            fields.bindValue(6, nullable(metadata->sidecarSha256));
            fields.bindValue(7, nullable(metadata->sidecarSize));
            fields.bindValue(8, nullable(metadata->sidecarMtimeNs));
            fields.bindValue(9, qlonglong(metadata->iptcUnread));
            for (int field = 0; field < iptc::FieldCount; ++field) {
                const QString &value = metadata->iptc[field];
                fields.bindValue(10 + field, value.isNull() ? QStringLiteral("") : value);
            }
            if (!fields.exec())
                return fields.lastError().text();
            clearKeywords.bindValue(0, photo.id);
            if (!clearKeywords.exec())
                return clearKeywords.lastError().text();
            for (const auto &keyword : normalizedKeywords(metadata->keywords)) {
                const qint64 keywordId = findKeyword(database, keyword, true, error, &keywordIds);
                if (!error.isEmpty())
                    return error;
                link.bindValue(0, photo.id);
                link.bindValue(1, qlonglong(keywordId));
                if (!link.exec())
                    return link.lastError().text();
            }
        }
        if (const auto &record = photo.source) {
            source.bindValue(0, photo.id);
            source.bindValue(1, record->readOk ? 1 : 0);
            source.bindValue(2, nullable(record->capturedAt));
            source.bindValue(3, nullable(record->utcOffsetMinutes));
            source.bindValue(4, nullable(record->make));
            source.bindValue(5, nullable(record->model));
            source.bindValue(6, nullable(record->lens));
            source.bindValue(7, nullable(record->focalLengthMm));
            source.bindValue(8, nullable(record->fNumber));
            source.bindValue(9, nullable(record->exposureSeconds));
            source.bindValue(10, nullable(record->iso));
            source.bindValue(11, nullable(record->gpsLatitude));
            source.bindValue(12, nullable(record->gpsLongitude));
            source.bindValue(13, nullable(record->focalLength35mm));
            if (!source.exec())
                return source.lastError().text();
        }
    }
    return anyMetadata ? removeUnusedKeywords(database) : QString();
}

// The order loadCatalog returns keywords in: by keywordKey, in code point order as SQLite compares text.
void sortByKeywordKey(QStringList &keywords) {
    std::sort(keywords.begin(), keywords.end(), [](const QString &left, const QString &right) {
        return keywordKey(left).toUcs4() < keywordKey(right).toUcs4();
    });
}

// Reads every keyword's path into paths by id, the tree with synonyms, and the keyword sets (issue
// #236). A name or synonym that isn't valid, a key that doesn't match its name, a parent that is
// missing or makes a cycle, or a set that isn't valid makes the catalog invalid.
QString readKeywordTree(QSqlDatabase &database, QHash<qint64, QString> &paths, QList<CatalogKeyword> &tree,
                        QList<CatalogKeywordSet> &sets) {
    struct Node {
        QString name;
        qint64 parent = 0;
    };
    QHash<qint64, Node> nodes;
    QSqlQuery query(database);
    if (!query.exec("SELECT id, name, name_key, ifnull(parent_id, 0) FROM keywords"))
        return query.lastError().text();
    while (query.next()) {
        const QString name = query.value(1).toString();
        const qint64 parent = query.value(3).toLongLong();
        // A key that doesn't match its name would let the same keyword be saved twice. Only a top-level
        // keyword, as stored before the tree, may hold the separator.
        if (!isValidKeyword(name) || query.value(2).toString() != keywordKey(name) ||
            (parent != 0 && !isValidKeywordNodeName(name)))
            return invalidMetadataError();
        nodes.insert(query.value(0).toLongLong(), {keywordName(name), parent});
    }
    if (query.lastError().isValid())
        return query.lastError().text();
    for (auto it = nodes.cbegin(); it != nodes.cend(); ++it) {
        QStringList parts{it->name};
        for (qint64 parent = it->parent; parent != 0;) {
            const auto found = nodes.constFind(parent);
            if (found == nodes.cend() || parts.size() > nodes.size())
                return invalidMetadataError();
            parts.prepend(found->name);
            parent = found->parent;
        }
        // A top-level name holding the separator comes back marked as one name.
        paths.insert(it.key(), keywordPath(parts));
    }

    QHash<qint64, QStringList> synonyms;
    if (!query.exec("SELECT keyword_id, name, name_key FROM keyword_synonyms ORDER BY keyword_id, position"))
        return query.lastError().text();
    while (query.next()) {
        const QString name = query.value(1).toString();
        if (!paths.contains(query.value(0).toLongLong()) || !isValidKeyword(name) ||
            query.value(2).toString() != keywordKey(name))
            return invalidMetadataError();
        synonyms[query.value(0).toLongLong()].append(keywordName(name));
    }
    if (query.lastError().isValid())
        return query.lastError().text();
    for (auto it = paths.cbegin(); it != paths.cend(); ++it)
        tree.append(CatalogKeyword{it.value(), synonyms.value(it.key())});
    std::sort(tree.begin(), tree.end(), [](const CatalogKeyword &left, const CatalogKeyword &right) {
        return keywordKey(left.path).toUcs4() < keywordKey(right.path).toUcs4();
    });

    if (!query.exec("SELECT id, name FROM keyword_sets ORDER BY position"))
        return query.lastError().text();
    QHash<QString, qsizetype> setRows;
    while (query.next()) {
        setRows.insert(query.value(0).toString(), sets.size());
        sets.append(CatalogKeywordSet{query.value(0).toString(), query.value(1).toString(), {}});
    }
    if (query.lastError().isValid())
        return query.lastError().text();
    if (!query.exec("SELECT set_id, keyword_id FROM keyword_set_members ORDER BY set_id, position"))
        return query.lastError().text();
    while (query.next()) {
        const auto row = setRows.constFind(query.value(0).toString());
        const auto path = paths.constFind(query.value(1).toLongLong());
        if (row == setRows.cend() || path == paths.cend())
            return invalidMetadataError();
        sets[*row].keywords.append(*path);
    }
    if (query.lastError().isValid())
        return query.lastError().text();
    return validKeywordSets(sets) ? QString() : invalidMetadataError();
}

// Reads the metadata tables into photos, and the keyword tree and sets. Returns an error for a broken
// reference, a value of the wrong type, or one that fails validation.
QString readMetadata(QSqlDatabase &database, QList<CatalogPhoto> &photos, QList<CatalogKeyword> &tree,
                     QList<CatalogKeywordSet> &sets) {
    QSqlQuery query(database);
    for (const char *table : {"photo_metadata", "photo_keywords", "source_metadata", "keywords", "keyword_synonyms",
                              "keyword_set_members"}) {
        if (!query.exec(QStringLiteral("PRAGMA foreign_key_check(%1)").arg(QLatin1String(table))))
            return query.lastError().text();
        if (query.next())
            return invalidMetadataError();
    }
    QHash<QString, qsizetype> rows;
    for (qsizetype index = 0; index < photos.size(); ++index)
        rows.insert(photos[index].id, index);

    QString iptcColumns;
    for (const auto &field : iptc::fields)
        iptcColumns += QStringLiteral(", %1").arg(QLatin1String(field.column));
    if (!query.exec(QStringLiteral("SELECT photo_id, title, caption, creator, copyright, capture_override, sidecar_sha256, "
                                   "sidecar_size, sidecar_mtime_ns, iptc_unread%1 FROM photo_metadata")
                        .arg(iptcColumns)))
        return query.lastError().text();
    while (query.next()) {
        const auto row = rows.constFind(query.value(0).toString());
        if (row == rows.cend())
            return invalidMetadataError();
        PhotoMetadata metadata;
        metadata.title = query.value(1).toString();
        metadata.caption = query.value(2).toString();
        metadata.creator = query.value(3).toString();
        metadata.copyright = query.value(4).toString();
        metadata.captureOverride = query.value(5).toString();
        metadata.sidecarSha256 = query.value(6).toString();
        std::optional<qint64> unread;
        if (!readInteger(query.value(7), metadata.sidecarSize) || !readInteger(query.value(8), metadata.sidecarMtimeNs) ||
            !readInteger(query.value(9), unread) || !unread || *unread < 0 || *unread > iptc::allFields)
            return invalidMetadataError();
        metadata.iptcUnread = quint32(*unread);
        for (int field = 0; field < iptc::FieldCount; ++field) {
            const QVariant value = query.value(10 + field);
            if (value.typeId() != QMetaType::QString)
                return invalidMetadataError();
            metadata.iptc[field] = value.toString();
        }
        photos[*row].metadata = std::move(metadata);
    }
    if (query.lastError().isValid())
        return query.lastError().text();

    QHash<qint64, QString> paths;
    if (const QString error = readKeywordTree(database, paths, tree, sets); !error.isEmpty())
        return error;
    if (!query.exec("SELECT photo_id, keyword_id FROM photo_keywords"))
        return query.lastError().text();
    while (query.next()) {
        const auto row = rows.constFind(query.value(0).toString());
        const auto path = paths.constFind(query.value(1).toLongLong());
        if (row == rows.cend() || path == paths.cend())
            return invalidMetadataError();
        auto &metadata = photos[*row].metadata;
        if (!metadata)
            metadata = PhotoMetadata{};
        metadata->keywords.append(*path);
    }
    if (query.lastError().isValid())
        return query.lastError().text();

    if (!query.exec("SELECT photo_id, read_ok, captured_at, utc_offset_min, make, model, lens, focal_mm, f_number, "
                    "exposure_s, iso, gps_lat, gps_lon, focal_35mm FROM source_metadata"))
        return query.lastError().text();
    while (query.next()) {
        const auto row = rows.constFind(query.value(0).toString());
        std::optional<qint64> readOk;
        if (row == rows.cend() || !readInteger(query.value(1), readOk) || !readOk || (*readOk != 0 && *readOk != 1))
            return invalidMetadataError();
        SourceMetadataRecord record;
        record.readOk = *readOk == 1;
        record.capturedAt = query.value(2).toString();
        record.make = query.value(4).toString();
        record.model = query.value(5).toString();
        record.lens = query.value(6).toString();
        if (!readInteger(query.value(3), record.utcOffsetMinutes) || !readReal(query.value(7), record.focalLengthMm) ||
            !readReal(query.value(8), record.fNumber) || !readReal(query.value(9), record.exposureSeconds) ||
            !readInteger(query.value(10), record.iso) || !readReal(query.value(11), record.gpsLatitude) ||
            !readReal(query.value(12), record.gpsLongitude) || !readInteger(query.value(13), record.focalLength35mm))
            return invalidMetadataError();
        photos[*row].source = std::move(record);
    }
    if (query.lastError().isValid())
        return query.lastError().text();

    for (auto &photo : photos) {
        if (photo.metadata) {
            sortByKeywordKey(photo.metadata->keywords);
            photo.metadata->keywords = normalizedKeywords(photo.metadata->keywords);
        }
        if (!validMetadata(photo))
            return invalidMetadataError();
    }
    return {};
}

bool validHistory(const CatalogPhoto &photo) {
    if (!photo.history)
        return true;
    const auto &history = *photo.history;
    return !history.steps.isEmpty() && history.steps.size() <= CatalogHistory::maximumSteps && history.step >= 0 &&
           history.step < history.steps.size() && history.steps[history.step] == photo.edits;
}

bool validSnapshots(const CatalogPhoto &photo) {
    if (!photo.snapshots)
        return true;
    QSet<QString> ids;
    for (const auto &snapshot : *photo.snapshots) {
        if (snapshot.id.isEmpty() || ids.contains(snapshot.id) || !isValidSnapshotName(snapshot.name) ||
            snapshot.createdAt.isEmpty())
            return false;
        ids.insert(snapshot.id);
    }
    return true;
}

// Replaces the stored history and snapshots of each photo that carries them.
QString writeHistory(QSqlDatabase &database, const QList<CatalogPhoto> &photos) {
    QSqlQuery query(database);
    for (const auto &photo : photos) {
        if (photo.history) {
            const auto &history = *photo.history;
            query.prepare("DELETE FROM photo_history WHERE photo_id = ?");
            query.addBindValue(photo.id);
            if (!query.exec())
                return query.lastError().text();
            query.prepare("INSERT INTO photo_history(photo_id, position, recipe) VALUES (?, ?, ?)");
            for (int i = 0; i < history.steps.size(); ++i) {
                query.bindValue(0, photo.id);
                query.bindValue(1, i);
                query.bindValue(2, encodeRecipe(history.steps[i], photo.pngExifOrientation));
                if (!query.exec())
                    return query.lastError().text();
            }
            query.prepare("UPDATE photos SET history_step = ? WHERE id = ?");
            query.addBindValue(history.step);
            query.addBindValue(photo.id);
            if (!query.exec())
                return query.lastError().text();
        }
        if (photo.snapshots) {
            query.prepare("DELETE FROM snapshots WHERE photo_id = ?");
            query.addBindValue(photo.id);
            if (!query.exec())
                return query.lastError().text();
            query.prepare("INSERT INTO snapshots(id, photo_id, name, recipe, created_at, position) VALUES (?, ?, ?, ?, ?, ?)");
            for (int i = 0; i < photo.snapshots->size(); ++i) {
                const auto &snapshot = (*photo.snapshots)[i];
                query.bindValue(0, snapshot.id);
                query.bindValue(1, photo.id);
                query.bindValue(2, snapshot.name.trimmed());
                query.bindValue(3, encodeRecipe(snapshot.edits, photo.pngExifOrientation));
                query.bindValue(4, snapshot.createdAt);
                query.bindValue(5, i);
                if (!query.exec())
                    return query.lastError().text();
            }
        }
    }
    return {};
}

// Reads the stored history and snapshots of photos. A history that is incomplete, too long, or
// disagrees with the photo's edits is ignored, so the current edits are never lost; a snapshot that
// can't be read makes the catalog invalid, like any other record.
QString readHistory(QSqlDatabase &database, QList<CatalogPhoto> &photos, const QHash<QString, int> &steps) {
    QHash<QString, int> rows;
    for (int i = 0; i < photos.size(); ++i)
        rows.insert(photos[i].id, i);
    QSqlQuery query(database);
    if (!query.exec("SELECT photo_id, position, recipe FROM photo_history ORDER BY photo_id, position"))
        return query.lastError().text();
    QHash<QString, QList<Adjustments>> histories;
    QSet<QString> broken;
    while (query.next()) {
        const QString id = query.value(0).toString();
        const int row = rows.value(id, -1);
        if (row < 0 || broken.contains(id))
            continue;
        auto &steps = histories[id];
        Adjustments edits;
        bool orientation = false, masksUnknown = false, retouchUnknown = false;
        if (query.value(1).toInt() != steps.size() ||
            !decodeRecipe(query.value(2).toString(), photos[row].size, edits, orientation, &masksUnknown,
                          &retouchUnknown)) {
            broken.insert(id);
            continue;
        }
        photos[row].masksUnknown |= masksUnknown;
        photos[row].retouchUnknown |= retouchUnknown;
        steps.append(edits);
    }
    if (query.lastError().isValid())
        return query.lastError().text();
    for (auto it = histories.cbegin(); it != histories.cend(); ++it) {
        auto &photo = photos[rows.value(it.key())];
        const CatalogHistory history{it.value(), steps.value(it.key(), 0)};
        photo.history = history;
        if (broken.contains(it.key()) || !validHistory(photo))
            photo.history.reset();
    }
    for (auto &photo : photos)
        photo.snapshots = QList<CatalogSnapshot>{};
    if (!query.exec("SELECT photo_id, id, name, recipe, created_at FROM snapshots ORDER BY photo_id, position"))
        return query.lastError().text();
    while (query.next()) {
        const int row = rows.value(query.value(0).toString(), -1);
        if (row < 0)
            return QStringLiteral("The catalog contains an invalid snapshot.");
        CatalogSnapshot snapshot{query.value(1).toString(), query.value(2).toString(), {}, query.value(4).toString()};
        bool orientation = false;
        bool masksUnknown = false, retouchUnknown = false;
        if (!decodeRecipe(query.value(3).toString(), photos[row].size, snapshot.edits, orientation, &masksUnknown,
                          &retouchUnknown))
            return QStringLiteral("The catalog contains an invalid snapshot.");
        photos[row].masksUnknown |= masksUnknown;
        photos[row].retouchUnknown |= retouchUnknown;
        photos[row].snapshots->append(snapshot);
    }
    if (query.lastError().isValid())
        return query.lastError().text();
    for (const auto &photo : photos)
        if (!validSnapshots(photo))
            return QStringLiteral("The catalog contains an invalid snapshot.");
    return {};
}

QString migrate(QSqlDatabase &database) {
    QSqlQuery query(database);
    if (!query.exec("PRAGMA user_version") || !query.next())
        return query.lastError().text();
    const int version = query.value(0).toInt();
    query.finish();
    if (version < 0 || version > schemaVersion)
        return QStringLiteral("Unsupported catalog version %1.").arg(version);
    if (!query.exec("PRAGMA application_id") || !query.next())
        return query.lastError().text();
    const int storedId = query.value(0).toInt();
    query.finish();
    if (storedId != (version == 0 ? 0 : applicationId))
        return QStringLiteral("This database is not a Photo Lab catalog.");
    if (version == schemaVersion)
        return {};
    // Versions 9 and 11 rebuild the photos and keywords tables, which other tables reference, so
    // foreign keys are off for the migration (they can't change inside a transaction) and checked
    // before it commits.
    if (!query.exec("PRAGMA foreign_keys = OFF"))
        return query.lastError().text();
    const auto foreignKeysOn = qScopeGuard([&database] { QSqlQuery(database).exec("PRAGMA foreign_keys = ON"); });
    if (!database.transaction())
        return database.lastError().text();

    // Version 1 stored photos and recipes before there was a saved selection.
    bool ok = true;
    if (version == 0) {
        ok = query.exec("SELECT name FROM sqlite_schema WHERE type = 'table'") && !query.next();
        query.finish();
        if (!ok) {
            database.rollback();
            return QStringLiteral("This database is not a Photo Lab catalog.");
        }
        ok = query.exec("CREATE TABLE photos (id TEXT NOT NULL PRIMARY KEY, path TEXT NOT NULL UNIQUE, "
                        "width INTEGER NOT NULL, height INTEGER NOT NULL, recipe TEXT NOT NULL)")
          && query.exec(QStringLiteral("PRAGMA application_id = %1").arg(applicationId));
    }
    if (ok && version < 2) {
        // Materialize the legacy import order so it survives backup and VACUUM.
        ok = query.exec("ALTER TABLE photos ADD COLUMN import_order INTEGER NOT NULL DEFAULT 0")
          && query.exec("UPDATE photos SET import_order = rowid")
          && query.exec("CREATE UNIQUE INDEX photos_import_order ON photos(import_order)")
          && query.exec("CREATE TABLE catalog_state (singleton INTEGER PRIMARY KEY CHECK(singleton = 1), "
                        "selection TEXT NOT NULL)")
          && query.exec("PRAGMA user_version = 2");
    }
    if (ok && version < 3) {
        // Add folder column for library grid grouping
        ok = query.exec("ALTER TABLE photos ADD COLUMN folder TEXT NOT NULL DEFAULT ''")
          && query.exec("CREATE INDEX photos_folder ON photos(folder)")
          && query.exec("PRAGMA user_version = 3");
    }
    if (ok && version < 4) {
        ok = query.exec("ALTER TABLE photos ADD COLUMN rating INTEGER NOT NULL DEFAULT 0 CHECK(rating BETWEEN 0 AND 5)")
          && query.exec("ALTER TABLE photos ADD COLUMN flag INTEGER NOT NULL DEFAULT 0 CHECK(flag BETWEEN -1 AND 1)")
          && query.exec("ALTER TABLE photos ADD COLUMN color_label INTEGER NOT NULL DEFAULT 0 CHECK(color_label BETWEEN 0 AND 5)")
          && query.exec("PRAGMA user_version = 4");
    }
    if (ok && version < 5) {
        ok = query.exec("CREATE TABLE albums (id TEXT PRIMARY KEY NOT NULL, name TEXT NOT NULL, "
                        "position INTEGER NOT NULL UNIQUE, CHECK(id = 'quick-collection' OR length(trim(name)) > 0))")
          && query.exec("CREATE TABLE album_members (album_id TEXT NOT NULL REFERENCES albums(id) ON DELETE CASCADE, "
                        "photo_id TEXT NOT NULL REFERENCES photos(id) ON DELETE CASCADE, position INTEGER NOT NULL, "
                        "PRIMARY KEY (album_id, photo_id), UNIQUE (album_id, position))")
          && query.exec("INSERT INTO albums VALUES ('quick-collection', '', 0)")
          && query.exec("PRAGMA user_version = 5");
    }
    if (ok && version < 6) {
        ok = query.exec("ALTER TABLE albums ADD COLUMN kind INTEGER NOT NULL DEFAULT 0 CHECK(kind BETWEEN 0 AND 2)")
          && query.exec("ALTER TABLE albums ADD COLUMN rule TEXT NOT NULL DEFAULT ''")
          && query.exec("PRAGMA user_version = 6");
    }
    if (ok && version < 7) {
        // Editable metadata and keywords, and the cached source metadata. Existing photos get
        // no rows: the source cache fills in when an original next loads.
        ok = query.exec("CREATE TABLE photo_metadata (photo_id TEXT NOT NULL PRIMARY KEY "
                        "REFERENCES photos(id) ON DELETE CASCADE, title TEXT NOT NULL DEFAULT '', "
                        "caption TEXT NOT NULL DEFAULT '', creator TEXT NOT NULL DEFAULT '', "
                        "copyright TEXT NOT NULL DEFAULT '', capture_override TEXT NULL, sidecar_sha256 TEXT NULL, "
                        "sidecar_size INTEGER NULL, sidecar_mtime_ns INTEGER NULL)")
          // name is the display spelling; name_key, its case-folded NFC form, makes keywords unique.
          && query.exec("CREATE TABLE keywords (id INTEGER PRIMARY KEY, name TEXT NOT NULL, "
                        "name_key TEXT NOT NULL UNIQUE)")
          && query.exec("CREATE TABLE photo_keywords (photo_id TEXT NOT NULL REFERENCES photos(id) ON DELETE CASCADE, "
                        "keyword_id INTEGER NOT NULL REFERENCES keywords(id) ON DELETE CASCADE, "
                        "PRIMARY KEY (photo_id, keyword_id))")
          && query.exec("CREATE INDEX photo_keywords_keyword ON photo_keywords(keyword_id)")
          && query.exec("CREATE TABLE source_metadata (photo_id TEXT NOT NULL PRIMARY KEY "
                        "REFERENCES photos(id) ON DELETE CASCADE, read_ok INTEGER NOT NULL, captured_at TEXT, "
                        "utc_offset_min INTEGER, make TEXT, model TEXT, lens TEXT, focal_mm REAL, f_number REAL, "
                        "exposure_s REAL, iso INTEGER, gps_lat REAL, gps_lon REAL)")
          && query.exec("PRAGMA user_version = 7");
    }
    if (ok && version < 8) {
        // Undo history and named snapshots (issue #16). photos.recipe stays the current edits, the
        // history's step at history_step; a photo without history rows has just its recipe.
        ok = query.exec("ALTER TABLE photos ADD COLUMN history_step INTEGER NOT NULL DEFAULT 0 CHECK(history_step >= 0)")
          && query.exec("CREATE TABLE photo_history (photo_id TEXT NOT NULL REFERENCES photos(id) ON DELETE CASCADE, "
                        "position INTEGER NOT NULL CHECK(position >= 0), recipe TEXT NOT NULL, "
                        "PRIMARY KEY (photo_id, position))")
          && query.exec("CREATE TABLE snapshots (id TEXT PRIMARY KEY NOT NULL, "
                        "photo_id TEXT NOT NULL REFERENCES photos(id) ON DELETE CASCADE, "
                        "name TEXT NOT NULL CHECK(length(trim(name)) > 0), recipe TEXT NOT NULL, "
                        "created_at TEXT NOT NULL, position INTEGER NOT NULL, UNIQUE (photo_id, position))")
          && query.exec("PRAGMA user_version = 8");
    }
    if (ok && version < 9) {
        // Virtual copies (issue #16) share their original's path, so only an original's path is
        // unique. The table is rebuilt with every row, column, and import order kept.
        ok = query.exec("CREATE TABLE photos_v9 (id TEXT NOT NULL PRIMARY KEY, path TEXT NOT NULL, "
                        "width INTEGER NOT NULL, height INTEGER NOT NULL, recipe TEXT NOT NULL, "
                        "import_order INTEGER NOT NULL DEFAULT 0, folder TEXT NOT NULL DEFAULT '', "
                        "rating INTEGER NOT NULL DEFAULT 0 CHECK(rating BETWEEN 0 AND 5), "
                        "flag INTEGER NOT NULL DEFAULT 0 CHECK(flag BETWEEN -1 AND 1), "
                        "color_label INTEGER NOT NULL DEFAULT 0 CHECK(color_label BETWEEN 0 AND 5), "
                        "history_step INTEGER NOT NULL DEFAULT 0 CHECK(history_step >= 0), "
                        "copy_of TEXT NULL REFERENCES photos(id) ON DELETE CASCADE, "
                        "version_name TEXT NOT NULL DEFAULT '', "
                        "CHECK(copy_of IS NULL OR copy_of <> id), CHECK((copy_of IS NULL) = (version_name = '')))")
          && query.exec("INSERT INTO photos_v9 (id, path, width, height, recipe, import_order, folder, rating, flag, "
                        "color_label, history_step) SELECT id, path, width, height, recipe, import_order, folder, "
                        "rating, flag, color_label, history_step FROM photos")
          && query.exec("DROP TABLE photos")
          && query.exec("ALTER TABLE photos_v9 RENAME TO photos")
          && query.exec("CREATE UNIQUE INDEX photos_import_order ON photos(import_order)")
          && query.exec("CREATE INDEX photos_folder ON photos(folder)")
          && query.exec("CREATE UNIQUE INDEX photos_original_path ON photos(path) WHERE copy_of IS NULL")
          && query.exec("CREATE INDEX photos_copy_of ON photos(copy_of)")
          && query.exec("PRAGMA user_version = 9");
        if (ok) {
            ok = query.exec("PRAGMA foreign_key_check") && !query.next();
            query.finish();
            if (!ok) {
                database.rollback();
                return QStringLiteral("The catalog contains an invalid reference to a photo.");
            }
        }
    }
    if (ok && version < 10) {
        // The 35 mm equivalent focal length (issue #18), for a lens profile on a camera Lensfun
        // doesn't know. Rows cached before keep their other values and leave it unknown (NULL):
        // a cached row isn't read again from its original, and dropping the rows to force that
        // would lose the capture details of offline originals.
        ok = query.exec("ALTER TABLE source_metadata ADD COLUMN focal_35mm INTEGER")
          && query.exec("PRAGMA user_version = 10");
    }
    if (ok && version < 11) {
        // The keyword tree, synonyms, and keyword sets (issue #236, approved by the maintainer December
        // 16, 2026). A keyword gets a parent, and its name is unique among its siblings rather than in
        // the catalog, so the table is rebuilt without the old UNIQUE name_key, keeping every id: photos
        // keep their keywords, which all become top-level keywords with unchanged names.
        ok = query.exec("CREATE TABLE keywords_v11 (id INTEGER PRIMARY KEY, name TEXT NOT NULL, name_key TEXT NOT NULL, "
                        "parent_id INTEGER NULL REFERENCES keywords(id), CHECK(parent_id IS NULL OR parent_id <> id))")
          && query.exec("INSERT INTO keywords_v11 (id, name, name_key) SELECT id, name, name_key FROM keywords")
          && query.exec("DROP TABLE keywords")
          && query.exec("ALTER TABLE keywords_v11 RENAME TO keywords")
          // Siblings are unique by name_key; top-level keywords (parent 0, as no id is 0) are siblings.
          && query.exec("CREATE UNIQUE INDEX keywords_parent_name ON keywords(ifnull(parent_id, 0), name_key)")
          && query.exec("CREATE INDEX keywords_parent ON keywords(parent_id)")
          && query.exec("CREATE TABLE keyword_synonyms (keyword_id INTEGER NOT NULL REFERENCES keywords(id) "
                        "ON DELETE CASCADE, name TEXT NOT NULL, name_key TEXT NOT NULL, position INTEGER NOT NULL, "
                        "PRIMARY KEY (keyword_id, name_key), UNIQUE (keyword_id, position))")
          && query.exec("CREATE TABLE keyword_sets (id TEXT PRIMARY KEY NOT NULL, name TEXT NOT NULL "
                        "CHECK(length(trim(name)) > 0), position INTEGER NOT NULL UNIQUE)")
          && query.exec("CREATE TABLE keyword_set_members (set_id TEXT NOT NULL REFERENCES keyword_sets(id) "
                        "ON DELETE CASCADE, keyword_id INTEGER NOT NULL REFERENCES keywords(id) ON DELETE CASCADE, "
                        "position INTEGER NOT NULL, PRIMARY KEY (set_id, keyword_id), UNIQUE (set_id, position))")
          && query.exec("CREATE INDEX keyword_set_members_keyword ON keyword_set_members(keyword_id)")
          && query.exec("PRAGMA user_version = 11");
    }
    if (ok && version < 12) {
        // Custom orders (issue #234, maintainer decision D1): the drag order of All Photos (list 0) and of
        // folders (list 1, one sequence each folder shows its own photos of), keyed by photo id with
        // cascading deletes. A manual album's order is its members' positions, as before. Existing
        // catalogs start without custom orders, so every view shows library order until a drag.
        ok = query.exec("CREATE TABLE photo_order (list INTEGER NOT NULL CHECK(list BETWEEN 0 AND 1), "
                        "photo_id TEXT NOT NULL REFERENCES photos(id) ON DELETE CASCADE, "
                        "position INTEGER NOT NULL CHECK(position >= 0), "
                        "PRIMARY KEY (list, photo_id), UNIQUE (list, position))")
          && query.exec("CREATE INDEX photo_order_photo ON photo_order(photo_id)")
          && query.exec("PRAGMA user_version = 12");
    }
    if (ok && version < 13) {
        // The IPTC Core fields (issue #235, maintainer decision 1): a text column each, empty for existing
        // rows, and iptc_unread, the fields Photo Lab has never read or been given. Existing rows get every
        // field's bit, since a sidecar read before v13 was never read for them, so a sidecar write leaves
        // their properties in the file alone until the user sets or loads them.
        for (const auto &field : iptc::fields) {
            ok = ok && query.exec(QStringLiteral("ALTER TABLE photo_metadata ADD COLUMN %1 TEXT NOT NULL DEFAULT ''")
                                      .arg(QLatin1String(field.column)));
        }
        ok = ok && query.exec(QStringLiteral("ALTER TABLE photo_metadata ADD COLUMN iptc_unread INTEGER NOT NULL "
                                             "DEFAULT %1 CHECK(iptc_unread BETWEEN 0 AND %1)")
                                  .arg(iptc::allFields))
          && query.exec("PRAGMA user_version = 13");
    }
    if (ok && version < 14) {
        // Watch folders (issue #240, maintainer decision 1): each folder's import mode, a copy's
        // destination, date folders, and name template, and the presets it applies, by name. Existing
        // catalogs start without any.
        ok = query.exec("CREATE TABLE watch_folders (id TEXT PRIMARY KEY NOT NULL, path TEXT NOT NULL UNIQUE, "
                        "position INTEGER NOT NULL UNIQUE, mode INTEGER NOT NULL CHECK(mode BETWEEN 0 AND 1), "
                        "destination TEXT NOT NULL DEFAULT '', "
                        "date_folders INTEGER NOT NULL DEFAULT 0 CHECK(date_folders BETWEEN 0 AND 1), "
                        "name_template TEXT NOT NULL DEFAULT '', edit_preset TEXT NOT NULL DEFAULT '', "
                        "metadata_preset TEXT NOT NULL DEFAULT '', "
                        "CHECK(mode = 1 OR (destination = '' AND date_folders = 0 AND name_template = '')))")
          && query.exec("PRAGMA user_version = 14");
    }
    if (ok && database.commit())
        return {};
    const QString error = ok ? database.lastError().text() : query.lastError().text();
    database.rollback();
    return error;
}
}

int catalogSchemaVersion() {
    return schemaVersion;
}

QString catalogRecipe(const Adjustments &edits) {
    return encodeRecipe(edits, false);
}

bool readCatalogRecipe(const QString &stored, const QSize &size, Adjustments &edits) {
    bool pngExifOrientation = false;
    Adjustments read;
    if (!decodeRecipe(stored, size, read, pngExifOrientation))
        return false;
    edits = read;
    return true;
}

CatalogContents loadCatalog(const QString &path) {
    CatalogContents result;
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
        result.error = QStringLiteral("Could not create the catalog directory.");
        return result;
    }
    auto lock = std::make_shared<QLockFile>(path + ".lock");
    lock->setStaleLockTime(0);
    if (!lock->tryLock()) {
        result.error = lock->error() == QLockFile::LockFailedError
            ? QStringLiteral("The catalog is already open in another Photo Lab window.")
            : QStringLiteral("Could not lock the catalog file.");
        return result;
    }

    // An unreadable catalog still needs its lock so only this window can recover it.
    result.lock = std::move(lock);
    Connection connection(path, OpenMode::Create);
    result.error = connection.error;
    if (result.error.isEmpty())
        result.error = migrate(connection.database);
    if (!result.error.isEmpty())
        return result;

    QSqlQuery query(connection.database);
    QHash<QString, int> historySteps;
    if (!query.exec("SELECT id, path, width, height, recipe, folder, rating, flag, color_label, history_step, "
                    "copy_of, version_name FROM photos ORDER BY import_order")) {
        result.error = query.lastError().text();
        return result;
    }
    while (query.next()) {
        CatalogPhoto photo{query.value(0).toString(), query.value(1).toString(),
                           QSize(query.value(2).toInt(), query.value(3).toInt()), {},
                           query.value(5).toString(),
                           {query.value(6).toInt(), query.value(7).toInt(), query.value(8).toInt()}};
        if (photo.id.isEmpty() || !QFileInfo(photo.path).isAbsolute() || photo.size.isEmpty() ||
            !decodeRecipe(query.value(4).toString(), photo.size, photo.edits, photo.pngExifOrientation,
                          &photo.masksUnknown, &photo.retouchUnknown)) {
            result.error = QStringLiteral("The catalog contains an invalid photo record.");
            return result;
        }
        historySteps.insert(photo.id, query.value(9).toInt());
        photo.copyOf = query.value(10).toString();
        photo.versionName = query.value(11).toString();
        result.photos.append(std::move(photo));
    }
    if (query.lastError().isValid() || !query.exec("SELECT selection FROM catalog_state WHERE singleton = 1")) {
        result.error = query.lastError().text();
        return result;
    }
    if (query.next())
        result.selection = query.value(0).toString();
    result.error = readMetadata(connection.database, result.photos, result.keywordTree, result.keywordSets);
    if (!result.error.isEmpty())
        return result;
    result.error = readHistory(connection.database, result.photos, historySteps);
    if (!result.error.isEmpty())
        return result;
    // A virtual copy names an original of the same file.
    QHash<QString, const CatalogPhoto *> originals;
    for (const auto &photo : std::as_const(result.photos))
        if (photo.copyOf.isEmpty())
            originals.insert(photo.id, &photo);
    for (const auto &photo : std::as_const(result.photos)) {
        if (photo.copyOf.isEmpty() ? !photo.versionName.isEmpty()
                                   : !originals.contains(photo.copyOf) || originals[photo.copyOf]->path != photo.path ||
                                         !isValidVersionName(photo.versionName)) {
            result.error = QStringLiteral("The catalog contains an invalid virtual copy.");
            return result;
        }
    }
    if (!query.exec("PRAGMA foreign_key_check(album_members)")) {
        result.error = query.lastError().text();
        return result;
    }
    if (query.next()) {
        result.error = QStringLiteral("The catalog contains an invalid album membership.");
        return result;
    }
    if (!query.exec("SELECT albums.id, albums.name, album_members.photo_id, albums.kind, albums.rule FROM albums "
                    "LEFT JOIN album_members ON album_members.album_id = albums.id "
                    "ORDER BY albums.position, album_members.position")) {
        result.error = query.lastError().text();
        return result;
    }
    while (query.next()) {
        const QString id = query.value(0).toString();
        if (result.albums.isEmpty() || result.albums.constLast().id != id) {
            const int kind = query.value(3).toInt();
            CatalogAlbum album{id, query.value(1).toString(), {}, static_cast<CatalogAlbum::Kind>(kind)};
            if (kind < CatalogAlbum::Manual || kind > CatalogAlbum::Stack) {
                result.error = QStringLiteral("The catalog contains an invalid collection rule.");
                return result;
            }
            if (album.kind == CatalogAlbum::Smart) {
                // The rule's text is kept, so a save writes it back byte for byte (issue #234, D3).
                album.rule = query.value(4).toString();
                const auto read = decodeLibraryRule(album.rule, album.filter);
                if (read == LibraryRuleRead::Invalid) {
                    result.error = QStringLiteral("The catalog contains an invalid collection rule.");
                    return result;
                }
                if (read == LibraryRuleRead::Unsupported) {
                    album.ruleUnsupported = true;
                    album.filter = {};
                    qWarning("Smart collection %s has a rule from a newer Photo Lab, which this build keeps as it is "
                             "but can't apply.", qPrintable(id));
                }
            }
            result.albums.append(std::move(album));
        }
        if (!query.value(2).isNull())
            result.albums.last().photoIds.append(query.value(2).toString());
    }
    if (query.lastError().isValid()) {
        result.error = query.lastError().text();
        return result;
    }
    dropUndersizedStacks(result.albums, result.photos);
    if (!validAlbums(result.albums)) {
        result.error = QStringLiteral("The catalog contains invalid album, stack, or smart collection data.");
        return result;
    }
    // The custom orders (issue #234); the references cascade, so every id names a photo.
    if (!query.exec("SELECT list, photo_id FROM photo_order ORDER BY list, position")) {
        result.error = query.lastError().text();
        return result;
    }
    while (query.next())
        (query.value(0).toInt() == 0 ? result.orders.library : result.orders.folders).append(query.value(1).toString());
    if (query.lastError().isValid()) {
        result.error = query.lastError().text();
        return result;
    }
    // The watch folders (issue #240).
    if (!query.exec("SELECT id, path, mode, destination, date_folders, name_template, edit_preset, metadata_preset "
                    "FROM watch_folders ORDER BY position")) {
        result.error = query.lastError().text();
        return result;
    }
    while (query.next()) {
        CatalogWatchFolder watch{query.value(0).toString(), query.value(1).toString(), query.value(2).toInt() == 1,
                                 query.value(3).toString(), query.value(4).toInt() == 1, query.value(5).toString(),
                                 query.value(6).toString(), query.value(7).toString()};
        if (!isValidWatchFolder(watch)) {
            result.error = QStringLiteral("The catalog contains an invalid watch folder.");
            return result;
        }
        result.watchFolders.append(std::move(watch));
    }
    if (query.lastError().isValid())
        result.error = query.lastError().text();
    return result;
}

bool isValidWatchFolder(const CatalogWatchFolder &watch) {
    if (watch.id.isEmpty() || watch.path.isEmpty() || !QFileInfo(watch.path).isAbsolute())
        return false;
    if (!watch.copy)
        return watch.destination.isEmpty() && !watch.dateFolders && watch.nameTemplate.isEmpty();
    return !watch.destination.isEmpty() && QFileInfo(watch.destination).isAbsolute() &&
           (watch.nameTemplate.isEmpty() || isValidNameTemplate(watch.nameTemplate));
}

namespace {
// Replaces the custom orders, leaving out ids of photos the catalog doesn't hold.
bool writeOrders(QSqlQuery &query, const CatalogOrders &orders) {
    if (!query.exec("DELETE FROM photo_order") ||
        !query.prepare("INSERT INTO photo_order(list, photo_id, position) "
                       "SELECT ?, id, ? FROM photos WHERE id = ?"))
        return false;
    for (const auto &[list, ids] : {std::pair{0, &orders.library}, std::pair{1, &orders.folders}}) {
        QSet<QString> seen;
        qsizetype position = 0;
        for (const auto &id : *ids) {
            if (seen.contains(id))
                continue;
            seen.insert(id);
            query.bindValue(0, list);
            query.bindValue(1, position++);
            query.bindValue(2, id);
            if (!query.exec())
                return false;
        }
    }
    return true;
}

// Replaces the watch folders, in order (issue #240).
bool writeWatchFolders(QSqlQuery &query, const QList<CatalogWatchFolder> &watchFolders) {
    if (!query.exec("DELETE FROM watch_folders") ||
        !query.prepare("INSERT INTO watch_folders(id, path, position, mode, destination, date_folders, name_template, "
                       "edit_preset, metadata_preset) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)"))
        return false;
    const auto text = [](const QString &value) { return value.isNull() ? QStringLiteral("") : value; };
    for (qsizetype index = 0; index < watchFolders.size(); ++index) {
        const auto &watch = watchFolders[index];
        query.bindValue(0, watch.id);
        query.bindValue(1, watch.path);
        query.bindValue(2, index);
        query.bindValue(3, watch.copy ? 1 : 0);
        query.bindValue(4, text(watch.destination));
        query.bindValue(5, watch.dateFolders ? 1 : 0);
        query.bindValue(6, text(watch.nameTemplate));
        query.bindValue(7, text(watch.editPreset));
        query.bindValue(8, text(watch.metadataPreset));
        if (!query.exec())
            return false;
    }
    return true;
}

// A smart collection's rule as stored: its stored text while that still reads as its filter, so a rule
// saved by another build, or one from a newer build that this one can't apply, keeps its bytes.
QString storedRule(const CatalogAlbum &album) {
    if (album.ruleUnsupported)
        return album.rule;
    LibraryFilter stored;
    if (!album.rule.isEmpty() && decodeLibraryRule(album.rule, stored) == LibraryRuleRead::Supported &&
        stored == album.filter)
        return album.rule;
    return encodeLibraryRule(album.filter);
}

bool writeAlbums(QSqlQuery &query, const QList<CatalogAlbum> &albums) {
    if (!query.exec("DELETE FROM albums") ||
        !query.prepare("INSERT INTO albums(id, name, position, kind, rule) VALUES (?, ?, ?, ?, ?)"))
        return false;
    for (qsizetype index = 0; index < albums.size(); ++index) {
        query.bindValue(0, albums[index].id);
        query.bindValue(1, albums[index].name.isNull() ? QStringLiteral("") : albums[index].name);
        query.bindValue(2, index);
        query.bindValue(3, albums[index].kind);
        query.bindValue(4, albums[index].kind == CatalogAlbum::Smart ? storedRule(albums[index]) : QStringLiteral(""));
        if (!query.exec())
            return false;
    }
    if (!query.prepare("INSERT INTO album_members(album_id, photo_id, position) VALUES (?, ?, ?)"))
        return false;
    for (const auto &album : albums) {
        for (qsizetype index = 0; index < album.photoIds.size(); ++index) {
            query.bindValue(0, album.id);
            query.bindValue(1, album.photoIds[index]);
            query.bindValue(2, index);
            if (!query.exec())
                return false;
        }
    }
    return true;
}

// Replay the writes against stable positions so even earlier inserts can be targets.
QString planPlacements(QSqlDatabase &database, const QList<CatalogPhoto> &written, QHash<QString, QVariant> &placements) {
    struct Row {
        QString id;
        std::optional<qint64> original;
    };
    std::list<Row> rows;
    QHash<QString, std::list<Row>::iterator> positions;
    QSqlQuery query(database);
    if (!query.exec("SELECT id, import_order FROM photos ORDER BY import_order"))
        return query.lastError().text();
    qint64 maximum = 0;
    while (query.next()) {
        const QString id = query.value(0).toString();
        maximum = query.value(1).toLongLong();
        positions.insert(id, rows.insert(rows.end(), {id, maximum}));
    }
    if (query.lastError().isValid())
        return query.lastError().text();
    query.finish();

    qint64 shift = 0;
    for (const auto &photo : written) {
        if (positions.contains(photo.id))
            continue;
        const auto target = photo.placeBefore.isEmpty() ? rows.end() : positions.value(photo.placeBefore, rows.end());
        positions.insert(photo.id, rows.insert(target, {photo.id, std::nullopt}));
        ++shift;
    }

    // Each original moves by the number of new rows preceding it. A run of new rows
    // ends just before the next original, or extends the old maximum at the tail.
    // Moving from the end frees each destination before it is used, even across gaps.
    if (!query.prepare("UPDATE photos SET import_order = import_order + ? WHERE id = ?"))
        return query.lastError().text();
    std::optional<qint64> next;
    for (auto row = rows.rbegin(); row != rows.rend() && shift; ++row) {
        if (row->original) {
            next = row->original;
            query.bindValue(0, shift);
            query.bindValue(1, row->id);
            if (!query.exec())
                return query.lastError().text();
        } else {
            const qint64 base = next.value_or(maximum);
            const qint64 offset = next ? shift - 1 : shift;
            // Match SQLite's promotion to REAL if integer addition overflows.
            const QVariant order = base > std::numeric_limits<qint64>::max() - offset
                                       ? QVariant(double(base) + double(offset))
                                       : QVariant(base + offset);
            placements.insert(row->id, order);
            --shift;
        }
    }
    return {};
}
}

QString saveCatalog(const QString &path, const QList<CatalogPhoto> &photos, const QString &selection,
                    const std::optional<QList<CatalogAlbum>> &albums, const QList<CatalogKeywordChange> &keywordChanges,
                    const std::optional<QList<CatalogKeywordSet>> &keywordSets,
                    const std::optional<CatalogOrders> &orders,
                    const std::optional<QList<CatalogWatchFolder>> &watchFolders) {
    if (!std::all_of(photos.cbegin(), photos.cend(), validMetadata) || (keywordSets && !validKeywordSets(*keywordSets)))
        return invalidMetadataError();
    if (watchFolders && !std::all_of(watchFolders->cbegin(), watchFolders->cend(), isValidWatchFolder))
        return QStringLiteral("A watch folder is invalid.");
    if (!std::all_of(photos.cbegin(), photos.cend(), validHistory) ||
        !std::all_of(photos.cbegin(), photos.cend(), validSnapshots))
        return QStringLiteral("A photo's history or snapshots are invalid.");
    if (!std::all_of(photos.cbegin(), photos.cend(), [](const CatalogPhoto &photo) {
            return photo.copyOf.isEmpty() ? photo.versionName.isEmpty()
                                          : photo.copyOf != photo.id && isValidVersionName(photo.versionName);
        }))
        return QStringLiteral("A virtual copy is invalid.");
    // A removed copy's other changes in this save are dropped: it is deleted after them.
    QSet<QString> removed;
    for (const auto &photo : photos)
        if (photo.remove)
            removed.insert(photo.id);
    QList<CatalogPhoto> written;
    for (const auto &photo : photos)
        if (!removed.contains(photo.id))
            written.append(photo);
    Connection connection(path, OpenMode::Existing);
    if (!connection.error.isEmpty())
        return connection.error;
    auto &database = connection.database;
    if (!database.transaction())
        return database.lastError().text();

    // The tree changes first: the photos in this save already name their keywords by the new paths. Unused
    // top-level keywords go first, as the library already dropped them, so none can block a rename.
    if (!keywordChanges.isEmpty()) {
        if (const QString error = removeUnusedKeywords(database); !error.isEmpty()) {
            database.rollback();
            return error;
        }
    }
    for (const auto &change : keywordChanges) {
        if (const QString error = applyKeywordChange(database, change); !error.isEmpty()) {
            database.rollback();
            return error;
        }
    }

    QSqlQuery query(database);
    if (!query.prepare("INSERT INTO photos(id, path, width, height, recipe, import_order, folder, rating, flag, color_label, "
                       "copy_of, version_name) "
                       "VALUES (?, ?, ?, ?, ?, COALESCE(?, (SELECT COALESCE(MAX(import_order), 0) + 1 FROM photos)), "
                       "?, ?, ?, ?, ?, ?) "
                       "ON CONFLICT(id) DO UPDATE SET recipe = excluded.recipe, rating = excluded.rating, "
                       "flag = excluded.flag, color_label = excluded.color_label, version_name = excluded.version_name")) {
        const QString error = query.lastError().text();
        database.rollback();
        return error;
    }
    QHash<QString, QVariant> placements;
    if (std::any_of(written.cbegin(), written.cend(), [](const auto &photo) { return !photo.placeBefore.isEmpty(); })) {
        if (const QString error = planPlacements(database, written, placements); !error.isEmpty()) {
            database.rollback();
            return error;
        }
    }
    for (const auto &photo : std::as_const(written)) {
        const QVariant order = placements.contains(photo.id) ? placements.take(photo.id)
                                                            : QVariant(QMetaType(QMetaType::LongLong));
        query.bindValue(0, photo.id);
        query.bindValue(1, photo.path);
        query.bindValue(2, photo.size.width());
        query.bindValue(3, photo.size.height());
        query.bindValue(4, encodeRecipe(photo.edits, photo.pngExifOrientation));
        query.bindValue(5, order);
        query.bindValue(6, photo.folder);
        query.bindValue(7, photo.culling.rating);
        query.bindValue(8, photo.culling.flag);
        query.bindValue(9, photo.culling.label);
        query.bindValue(10, photo.copyOf.isEmpty() ? QVariant(QMetaType(QMetaType::QString)) : QVariant(photo.copyOf));
        query.bindValue(11, photo.versionName.isEmpty() ? QStringLiteral("") : photo.versionName.trimmed());
        if (!query.exec()) {
            const QString error = query.lastError().text();
            database.rollback();
            return error;
        }
    }
    if (const QString error = writeMetadata(database, written); !error.isEmpty()) {
        database.rollback();
        return error;
    }
    if (const QString error = writeHistory(database, written); !error.isEmpty()) {
        database.rollback();
        return error;
    }
    if (keywordSets) {
        QString error = writeKeywordSets(database, *keywordSets);
        if (error.isEmpty())
            error = removeUnusedKeywords(database);
        if (!error.isEmpty()) {
            database.rollback();
            return error;
        }
    }
    // Removing a photo deletes its history, snapshots, metadata, and album places with it, and an
    // original's virtual copies (issue #232), through the cascading references. No file is touched.
    for (const auto &id : std::as_const(removed)) {
        QSqlQuery removal(database);
        const bool ok = removal.prepare("DELETE FROM photos WHERE id = ?");
        removal.addBindValue(id);
        if (!ok || !removal.exec()) {
            const QString error = removal.lastError().text();
            database.rollback();
            return error;
        }
    }

    // Each virtual copy still names an original of its file, as a load requires.
    {
        QSqlQuery check(database);
        if (!check.exec("SELECT 1 FROM photos AS copy LEFT JOIN photos AS original ON original.id = copy.copy_of "
                        "WHERE copy.copy_of IS NOT NULL AND (original.id IS NULL OR original.copy_of IS NOT NULL "
                        "OR original.path <> copy.path) LIMIT 1") ||
            check.next()) {
            database.rollback();
            return QStringLiteral("A virtual copy is invalid.");
        }
    }

    if (albums && !validAlbums(*albums)) {
        database.rollback();
        return QStringLiteral("The catalog contains invalid album, stack, or smart collection data.");
    }
    if (albums && !writeAlbums(query, *albums)) {
        const QString error = query.lastError().text();
        database.rollback();
        return error;
    }
    // After the photos and removals, so the orders name only photos the catalog keeps.
    if (orders && !writeOrders(query, *orders)) {
        const QString error = query.lastError().text();
        database.rollback();
        return error;
    }
    if (watchFolders && !writeWatchFolders(query, *watchFolders)) {
        const QString error = query.lastError().text();
        database.rollback();
        return error;
    }

    if (query.prepare("INSERT INTO catalog_state(singleton, selection) VALUES (1, ?) "
                      "ON CONFLICT(singleton) DO UPDATE SET selection = excluded.selection")) {
        query.addBindValue(selection.isNull() ? QStringLiteral("") : selection);
        if (query.exec() && database.commit())
            return {};
    }
    const QString error = query.lastError().isValid() ? query.lastError().text() : database.lastError().text();
    database.rollback();
    return error;
}

bool isValidVersionName(const QString &name) {
    return isValidSnapshotName(name);
}

const QStringList &libraryFileTypes() {
    static const QStringList types{"jpeg", "png", "tiff", "avif", "raw", "other"};
    return types;
}

QString libraryFileType(const QString &path) {
    const QString suffix = QFileInfo(path).suffix().toLower();
    // TIFF-based RAWs (NEF, DNG, ...) are RAWs, as photo_io decodes them.
    if (rawPhotoExtensions().contains(suffix))
        return QStringLiteral("raw");
    if (suffix == "jpg" || suffix == "jpeg" || suffix == "jpe" || suffix == "jfif")
        return QStringLiteral("jpeg");
    if (suffix == "tif" || suffix == "tiff")
        return QStringLiteral("tiff");
    if (suffix == "png" || suffix == "avif")
        return suffix;
    return QStringLiteral("other");
}

QString libraryCameraName(const SourceMetadataRecord &source) {
    QString camera = source.model;
    if (!source.make.isEmpty() && !camera.startsWith(source.make, Qt::CaseInsensitive))
        camera = QStringList{source.make, camera}.join(' ');
    return camera.trimmed();
}

LibraryCaptureKey libraryCaptureKey(const LibraryPhotoFacts &facts) {
    LibraryCaptureKey key;
    const bool overridden = !facts.captureOverride.isEmpty();
    const QString text = overridden ? facts.captureOverride : facts.source ? facts.source->capturedAt : QString();
    static const QRegularExpression pattern(QStringLiteral(
        "^(\\d{4})-(\\d{2})-(\\d{2})T(\\d{2}):(\\d{2}):(\\d{2})(\\.\\d{1,9})?(Z|([+-])(\\d{2}):(\\d{2}))?$"));
    const auto match = pattern.match(text);
    if (!match.hasMatch())
        return key;
    const auto part = [&](int n) { return match.captured(n).toInt(); };
    const QDate date(part(1), part(2), part(3));
    const QTime time(part(4), part(5), part(6));
    if (!date.isValid() || !time.isValid())
        return key;
    // The wall clock read as if it were UTC, which only orders times against each other.
    qint64 milliseconds = QDateTime(date, time, QTimeZone::UTC).toMSecsSinceEpoch();
    if (!match.captured(7).isEmpty())
        milliseconds += qint64(std::floor(match.captured(7).toDouble() * 1000));
    // The override states its own offset, or none; the file's time has the offset the file states.
    std::optional<int> offset;
    if (overridden) {
        if (match.captured(8) == "Z")
            offset = 0;
        else if (!match.captured(8).isEmpty())
            offset = (match.captured(9) == "-" ? -1 : 1) * (part(10) * 60 + part(11));
    } else {
        offset = facts.source->utcOffsetMinutes;
    }
    key.date = date;
    key.group = offset ? LibraryCaptureKey::Instant : LibraryCaptureKey::LocalTime;
    key.milliseconds = milliseconds - (offset ? qint64(*offset) * 60000 : 0);
    return key;
}

bool LibraryFilter::isValid() const {
    const auto validText = [](const QString &text) {
        return text.size() <= MetadataLimits::maxLineLength &&
               std::none_of(text.cbegin(), text.cend(), [](QChar c) { return c.category() == QChar::Other_Control; });
    };
    const auto validRange = [](const auto &range, double maximum) {
        const auto valid = [maximum](const auto &value) {
            return !value || (std::isfinite(double(*value)) && *value > 0 && *value <= maximum);
        };
        return valid(range.minimum) && valid(range.maximum) &&
               (!range.minimum || !range.maximum || *range.minimum <= *range.maximum);
    };
    QSet<QString> types;
    for (const auto &type : fileTypes) {
        if (!libraryFileTypes().contains(type) || types.contains(type))
            return false;
        types.insert(type);
    }
    return minimumRating >= 0 && minimumRating <= 5 && flag >= -1 && flag <= 2 && label >= -1 && label <= 5 &&
           order >= LibraryOrder && order <= CustomOrder &&
           std::all_of(keywords.cbegin(), keywords.cend(), isValidKeywordPath) && validText(camera) &&
           validText(lens) && validRange(iso, MetadataLimits::maxIso) &&
           validRange(focalLength, MetadataLimits::maxFocalLengthMm) && validRange(aperture, MetadataLimits::maxFNumber) &&
           (capturedFrom.isNull() || capturedFrom.isValid()) && (capturedTo.isNull() || capturedTo.isValid()) &&
           (!capturedFrom.isValid() || !capturedTo.isValid() || capturedFrom <= capturedTo) &&
           edited >= AnyEdits && edited <= EditedOnly;
}

LibraryMatch libraryMetadataMatch(const LibraryFilter &filter, const LibraryPhotoFacts &facts, const QString &path) {
    // A condition that excludes the photo outright wins over one that can't be told yet.
    bool notRead = false;
    if (filter.needsSource()) {
        if (!facts.source) {
            notRead = true;
        } else {
            const auto &source = *facts.source;
            const auto in = [](const auto &range, const auto &value) {
                return !range.isSet() || (value && range.contains(*value));
            };
            if ((!filter.camera.isEmpty() && libraryCameraName(source).compare(filter.camera, Qt::CaseInsensitive) != 0) ||
                (!filter.lens.isEmpty() && source.lens.trimmed().compare(filter.lens, Qt::CaseInsensitive) != 0) ||
                !in(filter.iso, source.iso) || !in(filter.focalLength, source.focalLengthMm) ||
                !in(filter.aperture, source.fNumber))
                return LibraryMatch::Excluded;
        }
    }
    if (filter.needsCaptureTime()) {
        const auto key = libraryCaptureKey(facts);
        if (key.group == LibraryCaptureKey::None) {
            if (!facts.captureOverride.isEmpty() || facts.source)
                return LibraryMatch::Excluded;
            notRead = true;
        } else if ((filter.capturedFrom.isValid() && key.date < filter.capturedFrom) ||
                   (filter.capturedTo.isValid() && key.date > filter.capturedTo)) {
            return LibraryMatch::Excluded;
        }
    }
    if (!filter.fileTypes.isEmpty() && !filter.fileTypes.contains(libraryFileType(path)))
        return LibraryMatch::Excluded;
    if (filter.edited != LibraryFilter::AnyEdits && facts.edited != (filter.edited == LibraryFilter::EditedOnly))
        return LibraryMatch::Excluded;
    return notRead ? LibraryMatch::NotRead : LibraryMatch::Matches;
}

namespace {
// The rule version this build reads. A rule without "version" is version 1, as every rule before issue
// #234 is; a build that changes what an existing key means raises it, so this build shows such a rule as
// unsupported instead of misreading it. A new condition needs no new version: it is a new key, which
// builds that don't know it find unknown.
constexpr int libraryRuleVersion = 1;

// Reads an optional range object {"min", "max"}, at least one of them, each a number (a whole one
// when whole). Unsupported for another key in it, as a newer build might add one.
template <typename T>
LibraryRuleRead readRange(const QJsonObject &rule, const char *key, bool whole, LibraryRange<T> &range) {
    if (!rule.contains(QLatin1String(key)))
        return LibraryRuleRead::Supported;
    const QJsonValue value = rule.value(QLatin1String(key));
    if (!value.isObject())
        return LibraryRuleRead::Invalid;
    const QJsonObject object = value.toObject();
    for (const auto &name : object.keys())
        if (name != "min" && name != "max")
            return LibraryRuleRead::Unsupported;
    for (const auto &[name, bound] : {std::pair{"min", &range.minimum}, std::pair{"max", &range.maximum}}) {
        if (!object.contains(QLatin1String(name)))
            continue;
        const QJsonValue number = object.value(QLatin1String(name));
        if (!number.isDouble() || (whole && number.toDouble() != std::trunc(number.toDouble())) ||
            std::abs(number.toDouble()) > 1e12)
            return LibraryRuleRead::Invalid;
        *bound = T(number.toDouble());
    }
    return range.isSet() ? LibraryRuleRead::Supported : LibraryRuleRead::Invalid;
}

template <typename T> QJsonObject rangeObject(const LibraryRange<T> &range) {
    QJsonObject object;
    if (range.minimum)
        object.insert("min", *range.minimum);
    if (range.maximum)
        object.insert("max", *range.maximum);
    return object;
}
}

LibraryRuleRead decodeLibraryRule(const QString &stored, LibraryFilter &filter) {
    using Read = LibraryRuleRead;
    QJsonParseError parse{};
    const QJsonDocument document = QJsonDocument::fromJson(stored.toUtf8(), &parse);
    if (parse.error != QJsonParseError::NoError || !document.isObject())
        return Read::Invalid;
    const QJsonObject object = document.object();
    if (object.contains("version")) {
        const QJsonValue version = object.value("version");
        if (!version.isDouble() || version.toDouble() != std::trunc(version.toDouble()) || version.toDouble() < 1)
            return Read::Invalid;
        if (version.toDouble() > libraryRuleVersion)
            return Read::Unsupported;
    }
    static const QSet<QString> known{"version", "search", "minimumRating", "flag", "label", "order", "keywords",
                                     "camera", "lens", "iso", "focalLength", "aperture", "captured",
                                     "fileTypes", "edited"};
    for (const auto &key : object.keys())
        if (!known.contains(key))
            return Read::Unsupported;
    if (!object.value("search").isString())
        return Read::Invalid;
    LibraryFilter read;
    read.search = object.value("search").toString();
    read.minimumRating = object.value("minimumRating").toInt(-1);
    read.flag = object.value("flag").toInt(-2);
    read.label = object.value("label").toInt(-2);
    read.order = object.value("order").toInt(-1);
    // A sort order added by a newer build.
    if (read.order > LibraryFilter::CustomOrder)
        return Read::Unsupported;
    if (object.contains("keywords")) {
        const QJsonValue keywords = object.value("keywords");
        if (!keywords.isArray())
            return Read::Invalid;
        for (const auto &keyword : keywords.toArray()) {
            if (!keyword.isString())
                return Read::Invalid;
            read.keywords.append(keyword.toString());
        }
    }
    for (const auto &[key, text] : {std::pair{"camera", &read.camera}, std::pair{"lens", &read.lens}}) {
        if (!object.contains(QLatin1String(key)))
            continue;
        const QJsonValue value = object.value(QLatin1String(key));
        if (!value.isString() || value.toString().trimmed().isEmpty() || value.toString().trimmed() != value.toString())
            return Read::Invalid;
        *text = value.toString();
    }
    for (const Read result : {readRange(object, "iso", true, read.iso),
                              readRange(object, "focalLength", false, read.focalLength),
                              readRange(object, "aperture", false, read.aperture)}) {
        if (result != Read::Supported)
            return result;
    }
    if (object.contains("captured")) {
        const QJsonValue value = object.value("captured");
        if (!value.isObject())
            return Read::Invalid;
        const QJsonObject captured = value.toObject();
        for (const auto &name : captured.keys())
            if (name != "from" && name != "to")
                return Read::Unsupported;
        for (const auto &[name, date] : {std::pair{"from", &read.capturedFrom}, std::pair{"to", &read.capturedTo}}) {
            if (!captured.contains(QLatin1String(name)))
                continue;
            const QJsonValue text = captured.value(QLatin1String(name));
            static const QRegularExpression isoDate(QStringLiteral("^\\d{4}-\\d{2}-\\d{2}$"));
            if (!text.isString() || !isoDate.match(text.toString()).hasMatch())
                return Read::Invalid;
            *date = QDate::fromString(text.toString(), Qt::ISODate);
            if (!date->isValid())
                return Read::Invalid;
        }
        if (!read.needsCaptureTime())
            return Read::Invalid;
    }
    if (object.contains("fileTypes")) {
        const QJsonValue value = object.value("fileTypes");
        if (!value.isArray() || value.toArray().isEmpty())
            return Read::Invalid;
        for (const auto &type : value.toArray()) {
            if (!type.isString())
                return Read::Invalid;
            // A file type added by a newer build.
            if (!libraryFileTypes().contains(type.toString()))
                return Read::Unsupported;
            read.fileTypes.append(type.toString());
        }
    }
    if (object.contains("edited")) {
        if (!object.value("edited").isBool())
            return Read::Invalid;
        read.edited = object.value("edited").toBool() ? LibraryFilter::EditedOnly : LibraryFilter::Unedited;
    }
    if (!read.isValid())
        return Read::Invalid;
    filter = read;
    return Read::Supported;
}

QString encodeLibraryRule(const LibraryFilter &filter) {
    // The five keys every rule has had; the rest only when set, so a rule without them keeps its form.
    QJsonObject object{{"search", filter.search}, {"minimumRating", filter.minimumRating},
                       {"flag", filter.flag}, {"label", filter.label}, {"order", filter.order}};
    if (!filter.keywords.isEmpty())
        object.insert("keywords", QJsonArray::fromStringList(filter.keywords));
    if (!filter.camera.isEmpty())
        object.insert("camera", filter.camera);
    if (!filter.lens.isEmpty())
        object.insert("lens", filter.lens);
    if (filter.iso.isSet())
        object.insert("iso", rangeObject(filter.iso));
    if (filter.focalLength.isSet())
        object.insert("focalLength", rangeObject(filter.focalLength));
    if (filter.aperture.isSet())
        object.insert("aperture", rangeObject(filter.aperture));
    if (filter.needsCaptureTime()) {
        QJsonObject captured;
        if (filter.capturedFrom.isValid())
            captured.insert("from", filter.capturedFrom.toString(Qt::ISODate));
        if (filter.capturedTo.isValid())
            captured.insert("to", filter.capturedTo.toString(Qt::ISODate));
        object.insert("captured", captured);
    }
    if (!filter.fileTypes.isEmpty())
        object.insert("fileTypes", QJsonArray::fromStringList(filter.fileTypes));
    if (filter.edited != LibraryFilter::AnyEdits)
        object.insert("edited", filter.edited == LibraryFilter::EditedOnly);
    return QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact));
}

bool isValidSnapshotName(const QString &name) {
    const QString trimmed = name.trimmed();
    return !trimmed.isEmpty() && trimmed.size() <= CatalogSnapshot::maximumNameLength &&
           std::none_of(trimmed.cbegin(), trimmed.cend(), [](QChar c) { return c.category() == QChar::Other_Control; });
}

bool isValidCaptureOverride(const QString &text) {
    return isIsoDateTime(text, true);
}

QString saveSourceMetadata(const QString &catalog, const QString &id, const SourceMetadataRecord &record) {
    CatalogPhoto photo;
    photo.id = id;
    photo.source = record;
    if (!validMetadata(photo))
        return invalidMetadataError();
    Connection connection(catalog, OpenMode::Existing);
    if (!connection.error.isEmpty())
        return connection.error;
    auto &database = connection.database;
    if (!database.transaction())
        return database.lastError().text();
    // Foreign keys are on, so a photo the catalog doesn't hold fails the insert.
    QString error = writeMetadata(database, {photo});
    if (error.isEmpty() && database.commit())
        return {};
    if (error.isEmpty())
        error = database.lastError().text();
    database.rollback();
    return error;
}

QString relinkCatalogPhoto(const QString &catalog, const QString &id,
                           const QString &previousPath, const QString &newPath) {
    Connection connection(catalog, OpenMode::Existing);
    if (!connection.error.isEmpty())
        return connection.error;
    QSqlQuery query(connection.database);
    // Every photo of the file moves together: an original and its virtual copies (issue #16).
    if (!query.prepare("UPDATE photos SET path = ?, folder = ? WHERE path = ? "
                       "AND EXISTS (SELECT 1 FROM photos WHERE id = ? AND path = ?)"))
        return query.lastError().text();
    query.addBindValue(newPath);
    query.addBindValue(QFileInfo(newPath).absolutePath());
    query.addBindValue(previousPath);
    query.addBindValue(id);
    query.addBindValue(previousPath);
    if (!query.exec())
        return query.lastError().text();
    if (query.numRowsAffected() < 1)
        return QObject::tr("The original’s catalog entry changed. Try again.");
    return {};
}

QString moveCatalogFolder(const QString &catalog, const QString &from, const QString &to, int *moved) {
    if (moved)
        *moved = 0;
    if (!QFileInfo(from).isAbsolute() || !QFileInfo(to).isAbsolute() || from.endsWith('/') || to.endsWith('/') ||
        from == to)
        return QObject::tr("The folder can't be moved there.");
    Connection connection(catalog, OpenMode::Existing);
    if (!connection.error.isEmpty())
        return connection.error;
    auto &database = connection.database;
    if (!database.transaction())
        return database.lastError().text();
    QSqlQuery query(database);
    const auto failed = [&](const QString &error) {
        database.rollback();
        return error;
    };
    // Compared here rather than in SQL, whose string functions count characters, not UTF-16 units.
    if (!query.exec("SELECT id, path FROM photos"))
        return failed(query.lastError().text());
    const QString prefix = from + '/';
    QList<std::pair<QString, QString>> photos;
    while (query.next()) {
        const QString path = query.value(1).toString();
        if (path.startsWith(prefix))
            photos.append({query.value(0).toString(), path});
    }
    if (query.lastError().isValid())
        return failed(query.lastError().text());
    QSqlQuery update(database);
    if (!update.prepare("UPDATE photos SET path = ?, folder = ? WHERE id = ?"))
        return failed(update.lastError().text());
    for (const auto &[id, path] : std::as_const(photos)) {
        const QString target = to + path.mid(from.size());
        update.addBindValue(target);
        update.addBindValue(QFileInfo(target).absolutePath());
        update.addBindValue(id);
        // The unique index on originals' paths refuses a collision with a photo outside the folder.
        if (!update.exec())
            return failed(update.lastError().text());
    }
    if (!database.commit())
        return failed(database.lastError().text());
    if (moved)
        *moved = int(photos.size());
    return {};
}

namespace {
QString makeSnapshot(QSqlDatabase &database, const QString &destination) {
    QSqlQuery query(database);
    if (!query.exec("PRAGMA application_id") || !query.next())
        return query.lastError().text();
    if (query.value(0).toInt() != applicationId)
        return QStringLiteral("This database is not a Photo Lab catalog.");
    query.finish();
    if (!query.exec("PRAGMA user_version") || !query.next())
        return query.lastError().text();
    const int version = query.value(0).toInt();
    if (version < 1 || version > schemaVersion)
        return QStringLiteral("Unsupported catalog version %1.").arg(version);
    query.finish();

    if (!query.prepare("VACUUM INTO ?"))
        return query.lastError().text();
    query.addBindValue(destination);
    if (!query.exec())
        return query.lastError().text();
    return {};
}

QString makeSnapshot(const QString &source, const QString &destination) {
    Connection connection(source, OpenMode::ReadOnly);
    if (!connection.error.isEmpty())
        return connection.error;
    return makeSnapshot(connection.database, destination);
}

QStringList journalSuffixes(const QString &path) {
    QStringList suffixes;
    for (const auto &suffix : {"-journal", "-wal", "-shm"}) {
        const QFileInfo file(path + suffix);
        if (file.exists() || file.isSymLink())
            suffixes.append(QString::fromLatin1(suffix));
    }
    return suffixes;
}

QString destinationJournalError() {
    return QStringLiteral("The destination has SQLite journal files.");
}

enum class Destination { File, StandaloneCatalog };

QString copyAtomically(const QString &source, const QString &destination, Destination kind = Destination::File) {
    if (kind == Destination::StandaloneCatalog && !journalSuffixes(destination).isEmpty())
        return destinationJournalError();

    QFile input(source);
    if (!input.open(QIODevice::ReadOnly))
        return input.errorString();

    QSaveFile output(destination);
    output.setDirectWriteFallback(false);
    if (!output.open(QIODevice::WriteOnly) ||
        !output.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner))
        return output.errorString();

    while (!input.atEnd()) {
        const QByteArray data = input.read(1024 * 1024);
        if (data.isEmpty())
            return input.errorString();
        if (output.write(data) != data.size())
            return output.errorString();
    }
    // Only publish a database file if SQLite cannot pair it with an older journal.
    if (kind == Destination::StandaloneCatalog && !journalSuffixes(destination).isEmpty())
        return destinationJournalError();
    return output.commit() ? QString() : output.errorString();
}

bool isLiveCatalogFile(const QString &path, const QString &other) {
    for (const QString &suffix : {QString(), QStringLiteral("-wal"), QStringLiteral("-shm"),
                                  QStringLiteral("-journal"), QStringLiteral(".lock")}) {
        if (sameFile(path + suffix, other))
            return true;
    }
    return false;
}

QString lockRecoveryFile(QFile &file) {
    const QFileInfo info(file.fileName());
    if (!info.isFile() || info.isSymLink())
        return QStringLiteral("The damaged catalog or its journal is not a regular file.");
    if (!file.open(QIODevice::ReadWrite | QIODevice::ExistingOnly))
        return file.errorString();

    // Linux open-file-description locks conflict with SQLite's POSIX locks
    // and stay held when the archive copy opens and closes a separate descriptor.
    struct flock lock{};
    lock.l_type = F_WRLCK;
    lock.l_whence = SEEK_SET;
    if (fcntl(file.handle(), F_OFD_SETLK, &lock) != -1)
        return {};
    const int error = errno;
    if (error == EACCES || error == EAGAIN)
        return QStringLiteral("Could not lock the damaged catalog. Close other database tools and try again.");
    return QStringLiteral("Could not lock the damaged catalog for safe recovery: %1")
        .arg(QString::fromStdString(std::error_code(error, std::generic_category()).message()));
}

QString recoverUnreadableCatalog(const QString &path, const QString &replacement,
                                 QTemporaryDir &recovery, QString &recoveryPath) {
    QFile original(path);
    auto error = lockRecoveryFile(original);
    if (!error.isEmpty())
        return error;

    // WAL-mode connections lock the shared-memory file separately.
    const auto suffixes = journalSuffixes(path);
    QFile shm(path + "-shm");
    if (suffixes.contains("-shm")) {
        error = lockRecoveryFile(shm);
        if (!error.isEmpty())
            return error;
    }

    const QString previous = recovery.filePath("catalog.sqlite3");
    error = copyAtomically(path, previous);
    if (!error.isEmpty())
        return error;
    for (const auto &suffix : suffixes) {
        error = copyAtomically(path + suffix, previous + suffix);
        if (!error.isEmpty())
            return error;
    }

    // Keep a complete, separately named catalog family before touching the live
    // paths, including if the process stops while detaching the old journals.
    recovery.setAutoRemove(false);
    recoveryPath = previous;
    if (journalSuffixes(path) != suffixes)
        return QStringLiteral("The damaged catalog's journal files changed while preparing recovery.");
    QTemporaryDir detached(recovery.filePath(".detached-XXXXXX"));
    if (!detached.isValid())
        return detached.errorString();

    QStringList moved;
    for (const auto &suffix : suffixes) {
        QFile sidecar(path + suffix);
        if (!sidecar.rename(detached.filePath("catalog.sqlite3" + suffix))) {
            error = sidecar.errorString();
            break;
        }
        moved.append(suffix);
    }
    if (error.isEmpty())
        error = copyAtomically(replacement, path, Destination::StandaloneCatalog);
    if (error.isEmpty())
        return {};

    for (const auto &suffix : moved) {
        QFile sidecar(detached.filePath("catalog.sqlite3" + suffix));
        if (!sidecar.rename(path + suffix))
            error += QStringLiteral(" Could not reattach %1. The archived files are in %2.").arg(suffix, recovery.path());
    }
    return error;
}

QString verifySnapshot(const QString &path) {
    Connection connection(path, OpenMode::ReadOnly);
    if (!connection.error.isEmpty())
        return connection.error;
    QSqlQuery query(connection.database);
    if (!query.exec("PRAGMA integrity_check") || !query.next())
        return query.lastError().text();
    if (query.value(0).toString() != "ok" || query.next())
        return QStringLiteral("The catalog backup failed its integrity check.");
    return {};
}
}

namespace {
// Copies source into candidate (a file in a staging folder) and reads it as a restore would: a Photo Lab
// catalog this build reads, passing SQLite's integrity check, every record valid. Never writes source.
CatalogContents readCatalogBackup(const QString &source, const QString &candidate) {
    CatalogContents contents;
    contents.error = makeSnapshot(source, candidate);
    if (contents.error.isEmpty())
        contents.error = verifySnapshot(candidate);
    if (!contents.error.isEmpty())
        return contents;
    contents = loadCatalog(candidate);
    contents.lock.reset();
    return contents;
}
}

QString validateCatalogBackup(const QString &path) {
    QTemporaryDir staging;
    if (!staging.isValid())
        return staging.errorString();
    return readCatalogBackup(path, staging.filePath("backup.sqlite3")).error;
}

QString backupCatalog(const QString &path, const QString &destination) {
    const QFileInfo target(destination);
    const QString resolved = target.isSymLink() ? target.canonicalFilePath() : target.absoluteFilePath();
    if (resolved.isEmpty())
        return QStringLiteral("Choose a backup destination with a valid file path.");
    if (isLiveCatalogFile(path, resolved))
        return QStringLiteral("Choose a destination outside the active catalog files.");
    if (!journalSuffixes(resolved).isEmpty())
        return QStringLiteral("The backup destination has SQLite journal files. Choose a new backup filename.");
    QTemporaryDir staging;
    if (!staging.isValid())
        return staging.errorString();
    const auto snapshot = staging.filePath("snapshot.sqlite3");
    auto error = makeSnapshot(path, snapshot);
    // Every backup, made by hand or on a schedule (issue #243), passes the check a restore makes before
    // it is written.
    if (error.isEmpty())
        error = validateCatalogBackup(snapshot);
    return error.isEmpty() ? copyAtomically(snapshot, resolved, Destination::StandaloneCatalog) : error;
}

CatalogRestore restoreCatalog(const QString &path, const QString &source, bool currentReadable) {
    CatalogRestore result;
    if (isLiveCatalogFile(path, source)) {
        result.error = QStringLiteral("Choose a backup file rather than the active catalog.");
        return result;
    }

    QTemporaryDir staging;
    if (!staging.isValid()) {
        result.error = staging.errorString();
        return result;
    }
    result.catalog = readCatalogBackup(source, staging.filePath("backup.sqlite3"));
    if (!result.catalog.error.isEmpty()) {
        result.error = result.catalog.error;
        return result;
    }

    // Rebuild only Photo Lab's schema and data. A backup can contain unrelated SQLite objects.
    const auto replacement = staging.filePath("replacement.sqlite3");
    {
        const auto empty = loadCatalog(replacement);
        result.error = empty.error;
        // The keyword tree (issue #236) is carried whole: keywords no photo uses, synonyms, and sets.
        QList<CatalogKeywordChange> tree;
        for (const auto &keyword : std::as_const(result.catalog.keywordTree)) {
            tree.append(CatalogKeywordChange{CatalogKeywordChange::Create, keyword.path, {}, {}});
            if (!keyword.synonyms.isEmpty())
                tree.append(CatalogKeywordChange{CatalogKeywordChange::SetSynonyms, keyword.path, {}, keyword.synonyms});
        }
        if (result.error.isEmpty())
            result.error = saveCatalog(replacement, result.catalog.photos, result.catalog.selection, result.catalog.albums,
                                       tree, result.catalog.keywordSets, result.catalog.orders,
                                       result.catalog.watchFolders);
    }
    if (!result.error.isEmpty())
        return result;

    const QString journalError = QStringLiteral(
        "The active catalog has SQLite journal files. Close other database tools and try again.");
    if (currentReadable && !journalSuffixes(path).isEmpty()) {
        result.error = journalError;
        return result;
    }
    if (QFileInfo::exists(path)) {
        const auto recoveryDir = QFileInfo(path).absoluteDir().filePath("catalog-recovery");
        if (!QDir().mkpath(recoveryDir)) {
            result.error = QStringLiteral("Could not create the catalog recovery folder.");
            return result;
        }
        QTemporaryDir recovery(QDir(recoveryDir).filePath("before-restore-XXXXXX"));
        if (!recovery.isValid()) {
            result.error = recovery.errorString();
            return result;
        }
        if (!currentReadable) {
            result.error = recoverUnreadableCatalog(path, replacement, recovery, result.recoveryPath);
            return result;
        }

        // Other SQLite clients keep the replaced file open, so a transaction of theirs that
        // straddled the swap would be lost or leave a journal beside the restored catalog. Hold an
        // exclusive lock from the recovery copy until the swap, and refuse while anyone else has
        // the catalog open in a transaction. Connections in this process are locked out as well.
        Connection guard(path, OpenMode::Existing, 500);
        result.error = guard.error;
        QSqlQuery lock(guard.database);
        if (result.error.isEmpty() && (!lock.exec("PRAGMA locking_mode = EXCLUSIVE") ||
                                       !lock.exec("BEGIN EXCLUSIVE") || !lock.exec("COMMIT")))
            result.error = QStringLiteral(
                "Another program is using the active catalog. Close other database tools and try again.");
        if (result.error.isEmpty() && !journalSuffixes(path).isEmpty())
            result.error = journalError;
        if (!result.error.isEmpty())
            return result;

        const auto snapshot = staging.filePath("previous.sqlite3");
        const QString previous = recovery.filePath("catalog.sqlite3");
        result.error = makeSnapshot(guard.database, snapshot);
        if (result.error.isEmpty())
            result.error = copyAtomically(snapshot, previous, Destination::StandaloneCatalog);
        if (!result.error.isEmpty())
            return result;
        recovery.setAutoRemove(false);
        result.recoveryPath = previous;
        result.error = !journalSuffixes(path).isEmpty()
            ? journalError : copyAtomically(replacement, path, Destination::StandaloneCatalog);
        return result;
    }
    result.error = copyAtomically(replacement, path, Destination::StandaloneCatalog);
    return result;
}
