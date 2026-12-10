#include "metadata/metadata.h"
#include "metadata/limits.h"

#include <exiv2/exiv2.hpp>

#include <QCryptographicHash>
#include <QDate>
#include <QDateTime>
#include <QSet>
#include <QFile>
#include <QFileInfo>
#include <QTime>
#include <QXmlStreamReader>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <mutex>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {
std::mutex xmpMutex;

// Exiv2 calls this around every use of the XMP toolkit, which is not
// thread-safe by itself.
void lockXmp(void *data, bool lock) {
    auto *mutex = static_cast<std::mutex *>(data);
    if (lock)
        mutex->lock();
    else
        mutex->unlock();
}

// Runs one field's extraction. A value Exiv2 can't convert leaves that field
// unset instead of failing the whole read.
template <typename Read> void attempt(Read read) {
    try {
        read();
    } catch (...) {
    }
}

const Exiv2::Exifdatum *findExif(const Exiv2::ExifData &exif, const char *key) {
    try {
        const auto it = exif.findKey(Exiv2::ExifKey(key));
        return it == exif.end() ? nullptr : &*it;
    } catch (...) {
        return nullptr;
    }
}

const Exiv2::Xmpdatum *findXmp(const Exiv2::XmpData &xmp, const char *key) {
    try {
        const auto it = xmp.findKey(Exiv2::XmpKey(key));
        return it == xmp.end() ? nullptr : &*it;
    } catch (...) {
        return nullptr;
    }
}

// Text up to the first NUL, without surrounding whitespace.
QString cleanText(const std::string &raw) {
    QString text = QString::fromUtf8(raw.data(), qsizetype(raw.size()));
    const auto nul = text.indexOf(QChar(0));
    if (nul >= 0)
        text.truncate(nul);
    return text.trimmed();
}

// An EXIF ASCII field's text; any other type counts as missing.
QString exifText(const Exiv2::ExifData &exif, const char *key) {
    const auto *datum = findExif(exif, key);
    if (!datum || datum->typeId() != Exiv2::asciiString)
        return {};
    return cleanText(datum->toString());
}

// Component n of a rational value as a finite double. Other types, a missing
// component, and a zero denominator count as missing.
std::optional<double> rationalAt(const Exiv2::Value &value, size_t n) {
    double numerator = 0, denominator = 0;
    if (const auto *list = dynamic_cast<const Exiv2::URationalValue *>(&value)) {
        if (n >= list->value_.size())
            return std::nullopt;
        numerator = list->value_[n].first;
        denominator = list->value_[n].second;
    } else if (const auto *list = dynamic_cast<const Exiv2::RationalValue *>(&value)) {
        if (n >= list->value_.size())
            return std::nullopt;
        numerator = list->value_[n].first;
        denominator = list->value_[n].second;
    } else {
        return std::nullopt;
    }
    if (denominator == 0)
        return std::nullopt;
    const double result = numerator / denominator;
    return std::isfinite(result) ? std::optional<double>(result) : std::nullopt;
}

// A single positive rational no larger than maximum, such as a focal length or an f-number.
std::optional<double> positiveRational(const Exiv2::ExifData &exif, const char *key, double maximum) {
    const auto *datum = findExif(exif, key);
    if (!datum || datum->count() != 1)
        return std::nullopt;
    const auto value = rationalAt(datum->value(), 0);
    return value && *value > 0 && *value <= maximum ? value : std::nullopt;
}

std::optional<int> positiveInteger(const Exiv2::ExifData &exif, const char *key) {
    const auto *datum = findExif(exif, key);
    if (!datum || datum->count() < 1)
        return std::nullopt;
    switch (datum->typeId()) {
    case Exiv2::unsignedShort:
    case Exiv2::unsignedLong:
    case Exiv2::signedShort:
    case Exiv2::signedLong:
        break;
    default:
        return std::nullopt;
    }
    const int64_t value = datum->value().toInt64(0);
    if (!datum->value().ok() || value <= 0 || value > MetadataLimits::maxIso)
        return std::nullopt;
    return int(value);
}

std::optional<int> isoValue(const Exiv2::ExifData &exif) {
    const auto iso = positiveInteger(exif, "Exif.Photo.ISOSpeedRatings");
    // A 16-bit field saturates at 65535; EXIF 2.3 records higher speeds in ISOSpeed.
    if (iso == 65535) {
        if (const auto extended = positiveInteger(exif, "Exif.Photo.ISOSpeed"))
            return extended;
    }
    return iso;
}

bool digits(const QString &text, int from, int count) {
    if (from + count > text.size())
        return false;
    for (int i = from; i < from + count; ++i)
        if (!text[i].isDigit() || text[i].unicode() > 127)
            return false;
    return true;
}

int number(const QString &text, int from, int count) { return text.mid(from, count).toInt(); }

// "YYYY-MM-DDThh:mm:ss" when the parts form a real date and time.
QString wallClock(int year, int month, int day, int hour, int minute, int second) {
    if (!QDate(year, month, day).isValid() || !QTime(hour, minute, second).isValid())
        return {};
    return QString::asprintf("%04d-%02d-%02dT%02d:%02d:%02d", year, month, day, hour, minute, second);
}

// EXIF's "YYYY:MM:DD hh:mm:ss".
QString exifDateTime(const QString &text) {
    if (text.size() != 19 || !digits(text, 0, 4) || text[4] != ':' || !digits(text, 5, 2) || text[7] != ':' ||
        !digits(text, 8, 2) || (text[10] != ' ' && text[10] != 'T') || !digits(text, 11, 2) || text[13] != ':' ||
        !digits(text, 14, 2) || text[16] != ':' || !digits(text, 17, 2))
        return {};
    return wallClock(number(text, 0, 4), number(text, 5, 2), number(text, 8, 2), number(text, 11, 2),
                     number(text, 14, 2), number(text, 17, 2));
}

// "+hh:mm" or "-hh:mm" at from, as minutes east of UTC, within ±14:00.
std::optional<int> offsetAt(const QString &text, int from) {
    if (text.size() != from + 6 || (text[from] != '+' && text[from] != '-') || !digits(text, from + 1, 2) ||
        text[from + 3] != ':' || !digits(text, from + 4, 2))
        return std::nullopt;
    const int hours = number(text, from + 1, 2), minutes = number(text, from + 4, 2);
    if (minutes > 59 || hours * 60 + minutes > MetadataLimits::maxUtcOffsetMinutes)
        return std::nullopt;
    return (text[from] == '-' ? -1 : 1) * (hours * 60 + minutes);
}

struct XmpDate {
    QString wallClock;
    std::optional<int> offset;
};

// XMP's "YYYY-MM-DDThh:mm[:ss[.s+]][Z|+hh:mm|-hh:mm]". Dates without a time
// are too coarse for a capture time and count as missing.
std::optional<XmpDate> xmpDateTime(const QString &text) {
    if (text.size() < 16 || !digits(text, 0, 4) || text[4] != '-' || !digits(text, 5, 2) || text[7] != '-' ||
        !digits(text, 8, 2) || text[10] != 'T' || !digits(text, 11, 2) || text[13] != ':' || !digits(text, 14, 2))
        return std::nullopt;
    int position = 16, second = 0;
    QString fraction;
    if (position < text.size() && text[position] == ':') {
        if (!digits(text, position + 1, 2))
            return std::nullopt;
        second = number(text, position + 1, 2);
        position += 3;
        if (position < text.size() && text[position] == '.') {
            int end = position + 1;
            while (end < text.size() && digits(text, end, 1))
                ++end;
            if (end == position + 1 || end - position - 1 > 9)
                return std::nullopt;
            fraction = text.mid(position, end - position);
            position = end;
        }
    }
    XmpDate date;
    date.wallClock = wallClock(number(text, 0, 4), number(text, 5, 2), number(text, 8, 2), number(text, 11, 2),
                               number(text, 14, 2), second);
    if (date.wallClock.isEmpty())
        return std::nullopt;
    date.wallClock += fraction;
    if (position == text.size())
        return date;
    if (text.size() == position + 1 && text[position] == 'Z') {
        date.offset = 0;
        return date;
    }
    date.offset = offsetAt(text, position);
    return date.offset ? std::optional<XmpDate>(date) : std::nullopt;
}

// The XMP dates that can describe the capture, most specific first.
std::vector<XmpDate> xmpCaptureDates(const Exiv2::XmpData &xmp) {
    std::vector<XmpDate> dates;
    for (const char *key : {"Xmp.exif.DateTimeOriginal", "Xmp.photoshop.DateCreated", "Xmp.xmp.CreateDate"}) {
        attempt([&] {
            if (const auto *datum = findXmp(xmp, key))
                if (const auto date = xmpDateTime(cleanText(datum->toString())))
                    dates.push_back(*date);
        });
    }
    return dates;
}

void readCaptureTime(const Exiv2::ExifData &exif, const Exiv2::XmpData &xmp, SourceMetadata &result) {
    const auto xmpDates = xmpCaptureDates(xmp);
    result.capturedAt = exifDateTime(exifText(exif, "Exif.Photo.DateTimeOriginal"));
    if (!result.capturedAt.isEmpty()) {
        const QString subseconds = exifText(exif, "Exif.Photo.SubSecTimeOriginal");
        if (!subseconds.isEmpty() && subseconds.size() <= 9 && digits(subseconds, 0, int(subseconds.size())))
            result.capturedAt += '.' + subseconds;
        result.utcOffsetMinutes = offsetAt(exifText(exif, "Exif.Photo.OffsetTimeOriginal"), 0);
    } else if (!xmpDates.empty()) {
        result.capturedAt = xmpDates.front().wallClock;
    }
    if (result.capturedAt.isEmpty() || result.utcOffsetMinutes)
        return;
    // An XMP offset applies only to a date naming the same second, so an
    // offset recorded for another moment (or edited apart) is never borrowed.
    for (const auto &date : xmpDates) {
        if (date.offset && date.wallClock.left(19) == result.capturedAt.left(19)) {
            result.utcOffsetMinutes = date.offset;
            return;
        }
    }
}

// Degrees, minutes, and seconds with a hemisphere reference, as signed
// decimal degrees. A missing or unknown reference counts as missing.
std::optional<double> coordinate(const Exiv2::ExifData &exif, const char *valueKey, const char *referenceKey,
                                 QChar positive, QChar negative, double limit) {
    const QString reference = exifText(exif, referenceKey).toUpper();
    if (reference != QString(positive) && reference != QString(negative))
        return std::nullopt;
    const auto *datum = findExif(exif, valueKey);
    if (!datum || datum->count() != 3)
        return std::nullopt;
    const auto degrees = rationalAt(datum->value(), 0), minutes = rationalAt(datum->value(), 1),
               seconds = rationalAt(datum->value(), 2);
    if (!degrees || !minutes || !seconds || *degrees < 0 || *minutes < 0 || *minutes >= 60 || *seconds < 0 ||
        *seconds >= 60)
        return std::nullopt;
    const double value = *degrees + *minutes / 60 + *seconds / 3600;
    if (value > limit)
        return std::nullopt;
    return reference == QString(negative) ? -value : value;
}

QString lensText(const Exiv2::ExifData &exif) {
    QString lens = exifText(exif, "Exif.Photo.LensModel");
    if (!lens.isEmpty())
        return lens;
    // Maker notes name the lens in vendor fields; Exiv2 prints their names.
    attempt([&] {
        const auto it = Exiv2::lensName(exif);
        if (it != exif.end()) {
            const QString printed = cleanText(it->print(&exif));
            if (!printed.isEmpty() && !printed.startsWith('(') && printed != "Unknown")
                lens = printed;
        }
    });
    return lens;
}

// Drops a high surrogate left at the end by a cut, so a character is never split.
QString limited(QString text, int length) {
    if (text.size() > length) {
        text.truncate(length);
        if (!text.isEmpty() && text.back().isHighSurrogate())
            text.chop(1);
    }
    return text.trimmed();
}

// One line: control characters, line breaks included, become spaces.
QString oneLine(QString text, int length) {
    for (auto &c : text) {
        if (c.category() == QChar::Other_Control)
            c = ' ';
    }
    return limited(text.trimmed(), length);
}

QString captionText(QString text) {
    text.replace("\r\n", "\n").replace('\r', '\n');
    return limited(text.trimmed(), MetadataLimits::maxCaptionLength);
}

// A language alternative's x-default text, else its first; a plain value's text.
QString langAltText(const Exiv2::XmpData &xmp, const char *key) {
    const auto *datum = findXmp(xmp, key);
    if (!datum)
        return {};
    if (const auto *alt = dynamic_cast<const Exiv2::LangAltValue *>(&datum->value())) {
        const auto it = alt->value_.find("x-default");
        if (it != alt->value_.end())
            return cleanText(it->second);
        return alt->value_.empty() ? QString() : cleanText(alt->value_.begin()->second);
    }
    return cleanText(datum->toString());
}

// An array's items, or a plain value as one item, without empty ones.
QStringList xmpItems(const Exiv2::XmpData &xmp, const char *key) {
    const auto *datum = findXmp(xmp, key);
    if (!datum)
        return {};
    QStringList items;
    if (const auto *array = dynamic_cast<const Exiv2::XmpArrayValue *>(&datum->value())) {
        for (size_t i = 0; i < array->count(); ++i)
            items.append(cleanText(array->toString(i)));
    } else {
        items.append(cleanText(datum->toString()));
    }
    items.removeAll(QString());
    return items;
}

// The catalog's keyword rule (isValidKeyword in the editor): not blank, at most
// maxKeywordLength, and no control characters.
bool isKeyword(const QString &name) {
    if (name.isEmpty() || name.size() > MetadataLimits::maxKeywordLength)
        return false;
    return std::none_of(name.cbegin(), name.cend(), [](QChar c) { return c.category() == QChar::Other_Control; });
}

const QString &rdfNamespace() {
    static const QString uri = QStringLiteral("http://www.w3.org/1999/02/22-rdf-syntax-ns#");
    return uri;
}

const QString &metaNamespace() {
    static const QString uri = QStringLiteral("adobe:ns:meta/");
    return uri;
}

// Whether the whole of bytes is laid out as an XMP packet that Exiv2 decodes completely. Exiv2
// decodes other XML without an error but drops what it doesn't expect, which a write would then lose:
// it reads a document as empty unless the RDF namespace uses the prefix "rdf", and it ignores
// anything in x:xmpmeta besides its first rdf:RDF. So:
// - Before and after the document element there are only the XML declaration, processing
//   instructions such as xpacket, comments, and whitespace. A DTD is refused, so no entity is ever
//   declared.
// - The document element is x:xmpmeta (namespace adobe:ns:meta/, any prefix) holding exactly one
//   rdf:RDF and only whitespace and comments besides, or rdf:RDF itself.
// - Every element and attribute in the RDF namespace is written with the prefix "rdf".
// - No processing instruction appears inside the document element.
// What rdf:RDF holds is checked by keepsEveryValue once Exiv2 has decoded it.
bool isXmpDocument(const QByteArray &bytes) {
    QXmlStreamReader xml(bytes);
    bool metaRoot = false;
    bool rdfSeen = false;
    bool rootSeen = false;
    int depth = 0;
    while (!xml.atEnd()) {
        switch (xml.readNext()) {
        case QXmlStreamReader::StartDocument:
        case QXmlStreamReader::EndDocument:
        case QXmlStreamReader::Comment:
            continue;
        case QXmlStreamReader::ProcessingInstruction:
            if (depth > 0)
                return false;
            continue;
        case QXmlStreamReader::Characters:
            // Text outside the root, or beside rdf:RDF in x:xmpmeta, isn't XMP.
            if ((depth == 0 || (metaRoot && depth == 1)) && !xml.isWhitespace())
                return false;
            continue;
        case QXmlStreamReader::StartElement: {
            if (xml.namespaceUri() == rdfNamespace() && xml.prefix() != QLatin1String("rdf"))
                return false;
            for (const auto &attribute : xml.attributes()) {
                if (attribute.namespaceUri() == rdfNamespace() && attribute.prefix() != QLatin1String("rdf"))
                    return false;
            }
            const bool isRdf = xml.namespaceUri() == rdfNamespace() && xml.name() == QLatin1String("RDF");
            if (depth == 0) {
                if (rootSeen)
                    return false;
                rootSeen = true;
                if (xml.namespaceUri() == metaNamespace() && xml.name() == QLatin1String("xmpmeta"))
                    metaRoot = true;
                else if (isRdf)
                    rdfSeen = true;
                else
                    return false;
            } else if (metaRoot && depth == 1) {
                if (!isRdf || rdfSeen)
                    return false;
                rdfSeen = true;
            }
            ++depth;
            continue;
        }
        case QXmlStreamReader::EndElement:
            --depth;
            continue;
        default:
            // A DTD, an entity reference, or an error.
            return false;
        }
    }
    return !xml.hasError() && rdfSeen && depth == 0;
}

// Every non-blank text node and attribute value of an XML document, trimmed, with how often each
// appears. With skipSyntax, attributes that only shape the document are left out: namespace
// declarations (never reported as attributes), rdf:about, rdf:parseType, rdf:ID, and rdf:nodeID,
// and x:xmptk, which Exiv2 replaces with its own.
QHash<QString, int> documentValues(const QByteArray &bytes, bool skipSyntax) {
    QHash<QString, int> values;
    QXmlStreamReader xml(bytes);
    while (!xml.atEnd()) {
        const auto token = xml.readNext();
        if (token == QXmlStreamReader::Characters) {
            const QString text = xml.text().toString().trimmed();
            if (!text.isEmpty())
                ++values[text];
        } else if (token == QXmlStreamReader::StartElement) {
            for (const auto &attribute : xml.attributes()) {
                if (skipSyntax) {
                    if (attribute.namespaceUri() == metaNamespace())
                        continue;
                    if (attribute.namespaceUri() == rdfNamespace() &&
                        (attribute.name() == QLatin1String("about") || attribute.name() == QLatin1String("parseType") ||
                         attribute.name() == QLatin1String("ID") || attribute.name() == QLatin1String("nodeID")))
                        continue;
                }
                const QString value = attribute.value().toString().trimmed();
                if (!value.isEmpty())
                    ++values[value];
            }
        }
    }
    return values;
}

// The guard against shapes nobody thought of: whether every value of the original document is
// still there, as often, once Exiv2 has decoded it and encoded it again unchanged. A value Exiv2
// dropped would be lost by a write, so such a file is never merged. A false refusal is acceptable;
// a false pass isn't.
bool keepsEveryValue(const QByteArray &original, const Exiv2::XmpData &xmp) {
    std::string packet;
    if (Exiv2::XmpParser::encode(packet, xmp, Exiv2::XmpParser::omitPacketWrapper | Exiv2::XmpParser::useCompactFormat) != 0)
        return false;
    const QHash<QString, int> kept = documentValues(QByteArray::fromStdString(packet), false);
    const QHash<QString, int> values = documentValues(original, true);
    for (auto it = values.cbegin(); it != values.cend(); ++it) {
        if (kept.value(it.key()) < it.value())
            return false;
    }
    return true;
}

// Decodes bytes into xmp when Photo Lab can merge into them without losing anything. Returns an
// empty string, or why not.
QString decodeSidecar(const QByteArray &bytes, Exiv2::XmpData &xmp) {
    if (bytes.trimmed().isEmpty() || !isXmpDocument(bytes) || Exiv2::XmpParser::decode(xmp, bytes.toStdString()) != 0)
        return QStringLiteral("The sidecar is not well-formed XMP.");
    if (!keepsEveryValue(bytes, xmp))
        return QStringLiteral("The sidecar holds content Photo Lab can't keep, so it can't be merged safely.");
    return {};
}

void readSidecarFields(const Exiv2::XmpData &xmp, SidecarRead &result) {
    attempt([&] { result.title = oneLine(langAltText(xmp, "Xmp.dc.title"), MetadataLimits::maxLineLength); });
    attempt([&] { result.caption = captionText(langAltText(xmp, "Xmp.dc.description")); });
    attempt([&] { result.copyright = oneLine(langAltText(xmp, "Xmp.dc.rights"), MetadataLimits::maxLineLength); });
    attempt([&] {
        result.creator = oneLine(xmpItems(xmp, "Xmp.dc.creator").join("; "), MetadataLimits::maxLineLength);
    });
    attempt([&] {
        for (const auto &item : xmpItems(xmp, "Xmp.dc.subject")) {
            const QString name = item.trimmed().normalized(QString::NormalizationForm_C);
            if (isKeyword(name))
                result.keywords.append(name);
        }
    });
    attempt([&] {
        const auto dates = xmpCaptureDates(xmp);
        if (!dates.empty()) {
            result.capturedAt = dates.front().wallClock;
            result.utcOffsetMinutes = dates.front().offset;
        }
    });
    attempt([&] {
        if (const auto *datum = findXmp(xmp, "Xmp.xmp.Rating")) {
            bool ok = false;
            const int rating = cleanText(datum->toString()).toInt(&ok);
            if (ok && rating >= -1 && rating <= 5)
                result.rating = rating;
        }
    });
}

// Reads at most limit + 1 bytes from descriptor, so a file that grew past the limit is noticed
// without reading all of it.
bool readBounded(int descriptor, qint64 limit, QByteArray &bytes) {
    bytes.clear();
    char buffer[65536];
    while (bytes.size() <= limit) {
        const ssize_t count = ::read(descriptor, buffer, sizeof buffer);
        if (count < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        if (count == 0)
            break;
        bytes.append(buffer, qsizetype(std::min<qint64>(count, limit + 1 - bytes.size())));
    }
    return true;
}

qint64 modifiedNs(const struct stat &status) {
    return qint64(status.st_mtim.tv_sec) * 1000000000 + status.st_mtim.tv_nsec;
}

void readFields(const Exiv2::ExifData &exif, const Exiv2::XmpData &xmp, SourceMetadata &result) {
    attempt([&] { readCaptureTime(exif, xmp, result); });
    attempt([&] { result.make = exifText(exif, "Exif.Image.Make"); });
    attempt([&] { result.model = exifText(exif, "Exif.Image.Model"); });
    attempt([&] { result.lens = lensText(exif); });
    attempt([&] { result.focalLengthMm = positiveRational(exif, "Exif.Photo.FocalLength", MetadataLimits::maxFocalLengthMm); });
    attempt([&] { result.fNumber = positiveRational(exif, "Exif.Photo.FNumber", MetadataLimits::maxFNumber); });
    attempt([&] {
        result.exposureSeconds = positiveRational(exif, "Exif.Photo.ExposureTime", MetadataLimits::maxExposureSeconds);
    });
    attempt([&] { result.iso = isoValue(exif); });
    attempt([&] {
        const auto latitude = coordinate(exif, "Exif.GPSInfo.GPSLatitude", "Exif.GPSInfo.GPSLatitudeRef", QLatin1Char('N'),
                                         QLatin1Char('S'), MetadataLimits::maxLatitude);
        const auto longitude = coordinate(exif, "Exif.GPSInfo.GPSLongitude", "Exif.GPSInfo.GPSLongitudeRef",
                                          QLatin1Char('E'), QLatin1Char('W'), MetadataLimits::maxLongitude);
        if (latitude && longitude) {
            result.gpsLatitude = latitude;
            result.gpsLongitude = longitude;
        }
    });
}
}

void ensureExiv2Initialized() {
    static std::once_flag once;
    std::call_once(once, [] {
        Exiv2::LogMsg::setLevel(Exiv2::LogMsg::mute);
        Exiv2::XmpParser::initialize(lockXmp, &xmpMutex);
    });
}

QString exiv2Version() {
    ensureExiv2Initialized();
    return QString::fromStdString(Exiv2::versionString());
}

SourceMetadata readSourceMetadata(const QString &path) {
    SourceMetadata result;
    try {
        ensureExiv2Initialized();
        const QFileInfo info(path);
        if (!info.exists()) {
            result.error = QStringLiteral("The file does not exist.");
            return result;
        }
        if (!info.isFile()) {
            result.error = QStringLiteral("The path is not a regular file.");
            return result;
        }
        // Each call opens its own image, so concurrent reads share nothing but
        // the XMP toolkit, which ensureExiv2Initialized() locks.
        auto image = Exiv2::ImageFactory::open(std::string(QFile::encodeName(path).constData()));
        if (!image) {
            result.error = QStringLiteral("Exiv2 could not open the file.");
            return result;
        }
        image->readMetadata();
        result.readOk = true;
        readFields(image->exifData(), image->xmpData(), result);
    } catch (const std::exception &error) {
        result = SourceMetadata{};
        result.error = QStringLiteral("Could not read metadata: %1").arg(QString::fromLocal8Bit(error.what()));
    } catch (...) {
        result = SourceMetadata{};
        result.error = QStringLiteral("Could not read metadata.");
    }
    return result;
}

SidecarRead readSidecar(const QString &path, QByteArray *bytesRead) {
    SidecarRead result;
    if (bytesRead)
        bytesRead->clear();
    // lstat refuses a symlink or a non-regular file before anything is opened, since opening a
    // device can have effects. The open repeats the checks for a file swapped in meanwhile:
    // O_NOFOLLOW refuses a symlink, O_NONBLOCK keeps a FIFO from blocking, and fstat refuses
    // anything that isn't a regular file. The file is only ever opened for reading.
    const QByteArray encoded = QFile::encodeName(path);
    struct stat entry {};
    if (::lstat(encoded.constData(), &entry) != 0) {
        result.error = errno == ENOENT ? QStringLiteral("The sidecar does not exist.")
                                       : QStringLiteral("The sidecar could not be opened.");
        return result;
    }
    if (S_ISLNK(entry.st_mode)) {
        result.error = QStringLiteral("The sidecar is a symbolic link.");
        return result;
    }
    if (!S_ISREG(entry.st_mode)) {
        result.error = QStringLiteral("The sidecar is not a regular file.");
        return result;
    }
    const int descriptor = ::open(encoded.constData(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (descriptor < 0) {
        result.error = errno == ELOOP    ? QStringLiteral("The sidecar is a symbolic link.")
                       : errno == ENOENT ? QStringLiteral("The sidecar does not exist.")
                                         : QStringLiteral("The sidecar could not be opened.");
        return result;
    }
    struct stat before {};
    struct stat after {};
    QByteArray bytes;
    const bool regular = ::fstat(descriptor, &before) == 0 && S_ISREG(before.st_mode);
    const bool small = regular && before.st_size <= MetadataLimits::maxSidecarBytes;
    const bool read = small && readBounded(descriptor, MetadataLimits::maxSidecarBytes, bytes) &&
                      ::fstat(descriptor, &after) == 0;
    ::close(descriptor);
    if (!regular) {
        result.error = QStringLiteral("The sidecar is not a regular file.");
        return result;
    }
    if (!small || (read && bytes.size() > MetadataLimits::maxSidecarBytes)) {
        result.error = QStringLiteral("The sidecar is larger than %1 MiB.")
                           .arg(MetadataLimits::maxSidecarBytes / (1024 * 1024));
        return result;
    }
    if (!read) {
        result.error = QStringLiteral("The sidecar could not be read.");
        return result;
    }
    if (modifiedNs(before) != modifiedNs(after) || after.st_size != bytes.size()) {
        result.error = QStringLiteral("The sidecar changed while it was read.");
        return result;
    }
    result.sha256 = QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
    result.size = bytes.size();
    result.mtimeNs = modifiedNs(after);
    if (bytesRead)
        *bytesRead = bytes;
    try {
        ensureExiv2Initialized();
        Exiv2::XmpData xmp;
        // A sidecar Photo Lab couldn't merge into without loss isn't read either, so import never
        // records its stamp and a write never replaces it.
        result.error = decodeSidecar(bytes, xmp);
        if (result.error.isEmpty()) {
            result.readOk = true;
            readSidecarFields(xmp, result);
        }
    } catch (const std::exception &error) {
        result.error = QStringLiteral("Could not read the sidecar: %1").arg(QString::fromLocal8Bit(error.what()));
    } catch (...) {
        result.error = QStringLiteral("Could not read the sidecar.");
    }
    if (!result.readOk) {
        // A file that didn't parse gives no fields, only its stamp.
        SidecarRead failed;
        failed.error = result.error;
        failed.sha256 = result.sha256;
        failed.size = result.size;
        failed.mtimeNs = result.mtimeNs;
        result = failed;
    }
    return result;
}

namespace {
// Removes key and anything nested under it (qualifiers, struct fields, array items).
void eraseProperty(Exiv2::XmpData &xmp, const char *key) {
    auto it = xmp.findKey(Exiv2::XmpKey(key));
    if (it != xmp.end())
        xmp.eraseFamily(it);
}

void setProperty(Exiv2::XmpData &xmp, const char *key, const Exiv2::Value &value) {
    auto it = xmp.findKey(Exiv2::XmpKey(key));
    if (it != xmp.end())
        it->setValue(&value);
    else
        xmp.add(Exiv2::XmpKey(key), &value);
}

// Sets the x-default text of a language alternative, keeping its other languages; empty removes it.
void setLangAlt(Exiv2::XmpData &xmp, const char *key, const QString &text) {
    if (text.isEmpty()) {
        eraseProperty(xmp, key);
        return;
    }
    Exiv2::LangAltValue alt;
    if (const auto *datum = findXmp(xmp, key)) {
        if (const auto *old = dynamic_cast<const Exiv2::LangAltValue *>(&datum->value()))
            alt.value_ = old->value_;
    }
    alt.value_["x-default"] = text.toStdString();
    setProperty(xmp, key, alt);
}

// Sets an ordered or unordered array of text items; no items removes it.
void setArray(Exiv2::XmpData &xmp, const char *key, Exiv2::TypeId type, const QStringList &items) {
    if (items.isEmpty()) {
        eraseProperty(xmp, key);
        return;
    }
    Exiv2::XmpArrayValue array(type);
    for (const auto &item : items)
        array.read(item.toStdString());
    setProperty(xmp, key, array);
}

QString offsetText(int minutes) {
    return QString::asprintf("%c%02d:%02d", minutes < 0 ? '-' : '+', std::abs(minutes) / 60, std::abs(minutes) % 60);
}

void mergeFields(Exiv2::XmpData &xmp, const SidecarFields &fields) {
    // Each field is compared with what readSidecar reads, so an unchanged one keeps its exact form
    // in the file: its other languages, a creator list, or the date property it came from.
    SidecarRead current;
    readSidecarFields(xmp, current);
    if (current.title != fields.title)
        setLangAlt(xmp, "Xmp.dc.title", fields.title);
    if (current.caption != fields.caption)
        setLangAlt(xmp, "Xmp.dc.description", fields.caption);
    if (current.copyright != fields.copyright)
        setLangAlt(xmp, "Xmp.dc.rights", fields.copyright);
    if (current.creator != fields.creator) {
        // The reader joins dc:creator with "; ", so a joined value splits back into its names.
        QStringList names;
        for (const auto &name : fields.creator.split(QStringLiteral("; "))) {
            if (!name.trimmed().isEmpty())
                names.append(name.trimmed());
        }
        setArray(xmp, "Xmp.dc.creator", Exiv2::xmpSeq, names);
    }
    const QSet<QString> currentKeywords(current.keywords.cbegin(), current.keywords.cend());
    const QSet<QString> newKeywords(fields.keywords.cbegin(), fields.keywords.cend());
    if (currentKeywords != newKeywords || current.keywords.size() != fields.keywords.size()) {
        // Items the reader drops (too long, or holding a control character) were never the
        // catalog's to remove, so they are kept after the catalog's keywords.
        QStringList items = fields.keywords;
        attempt([&] {
            for (const auto &item : xmpItems(xmp, "Xmp.dc.subject")) {
                if (!isKeyword(item.trimmed().normalized(QString::NormalizationForm_C)))
                    items.append(item);
            }
        });
        setArray(xmp, "Xmp.dc.subject", Exiv2::xmpBag, items);
    }
    if (!fields.capturedAt.isEmpty()) {
        const QString currentDate =
            current.capturedAt + (current.utcOffsetMinutes ? offsetText(*current.utcOffsetMinutes) : QString());
        if (currentDate != fields.capturedAt) {
            // The first date the reader tries, and the IPTC date other apps show.
            xmp["Xmp.exif.DateTimeOriginal"] = fields.capturedAt.toStdString();
            xmp["Xmp.photoshop.DateCreated"] = fields.capturedAt.toStdString();
        }
    }
    // Lightroom and others compare this to decide which copy of the metadata is newer.
    const QDateTime now = QDateTime::currentDateTime();
    xmp["Xmp.xmp.MetadataDate"] = now.toOffsetFromUtc(now.offsetFromUtc()).toString(Qt::ISODate).toStdString();
}
} // namespace

SidecarMerge mergeSidecar(const QByteArray &existing, const SidecarFields &fields) {
    SidecarMerge result;
    try {
        ensureExiv2Initialized();
        Exiv2::XmpData xmp;
        if (!existing.isEmpty()) {
            result.error = decodeSidecar(existing, xmp);
            if (!result.error.isEmpty())
                return result;
        }
        mergeFields(xmp, fields);
        std::string packet;
        if (Exiv2::XmpParser::encode(packet, xmp,
                                     Exiv2::XmpParser::omitPacketWrapper | Exiv2::XmpParser::useCompactFormat) != 0 ||
            packet.empty()) {
            result.error = QStringLiteral("Exiv2 could not encode the sidecar.");
            return result;
        }
        result.bytes = QByteArrayLiteral("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n") +
                       QByteArray(packet.data(), qsizetype(packet.size()));
        result.ok = true;
    } catch (const std::exception &error) {
        result = SidecarMerge{};
        result.error = QStringLiteral("Could not merge the sidecar: %1").arg(QString::fromLocal8Bit(error.what()));
    } catch (...) {
        result = SidecarMerge{};
        result.error = QStringLiteral("Could not merge the sidecar.");
    }
    return result;
}
