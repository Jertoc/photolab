#include "metadata/metadata.h"
#include "metadata/limits.h"

#include <map>
#include <set>
#include <vector>
#include <exiv2/exiv2.hpp>

#include <QCryptographicHash>
#include <QDate>
#include <QDateTime>
#include <QSet>
#include <QFile>
#include <QFileInfo>
#include <QTime>
#include <QRegularExpression>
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
    // Written in EXIF's "YYYY:MM:DD hh:mm:ss" form, which can't state an offset.
    bool exifForm = false;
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

// EXIF's "YYYY:MM:DD hh:mm:ss[.s+]" in an XMP property, as darktable writes exif:DateTimeOriginal.
// It states no offset.
std::optional<XmpDate> exifStyleXmpDate(const QString &text) {
    if (text.size() < 19 || text[10] != ' ')
        return std::nullopt;
    XmpDate date;
    date.exifForm = true;
    date.wallClock = exifDateTime(text.left(19));
    if (date.wallClock.isEmpty())
        return std::nullopt;
    if (text.size() == 19)
        return date;
    if (text[19] != '.' || text.size() < 21 || text.size() > 29 || !digits(text, 20, int(text.size()) - 20))
        return std::nullopt;
    date.wallClock += text.mid(19);
    return date;
}

// The XMP dates that can describe the capture, most specific first, each in ISO 8601 or EXIF's form.
// A first date in EXIF's form can't state an offset, so it borrows one from another date naming the
// same second (as readCaptureTime does for EXIF): darktable keeps a CreateDate other apps wrote
// beside its own exif:DateTimeOriginal. A date for another second never lends its offset, and an
// ISO date without one never borrows: it states that the offset is unknown, as Photo Lab writes it.
std::vector<XmpDate> xmpCaptureDates(const Exiv2::XmpData &xmp) {
    std::vector<XmpDate> dates;
    for (const char *key : {"Xmp.exif.DateTimeOriginal", "Xmp.photoshop.DateCreated", "Xmp.xmp.CreateDate"}) {
        attempt([&] {
            if (const auto *datum = findXmp(xmp, key)) {
                const QString text = cleanText(datum->toString());
                auto date = xmpDateTime(text);
                if (!date)
                    date = exifStyleXmpDate(text);
                if (date)
                    dates.push_back(*date);
            }
        });
    }
    if (!dates.empty() && dates.front().exifForm) {
        for (const auto &date : dates) {
            if (date.offset && date.wallClock.left(19) == dates.front().wallClock.left(19)) {
                dates.front().offset = date.offset;
                break;
            }
        }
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
            if (!printed.isEmpty() && !printed.startsWith('(') && printed != "Unknown" &&
                printed.compare("n/a", Qt::CaseInsensitive) != 0)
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
// Whether value is only the head of an array or struct whose items Exiv2 holds as separate keys,
// as it does when an item has a qualifier or a language. Its text is then type="Bag" or similar,
// never a value to read.
bool isNestedValue(const Exiv2::Value &value) {
    const auto *xmpValue = dynamic_cast<const Exiv2::XmpValue *>(&value);
    return xmpValue && value.typeId() == Exiv2::xmpText &&
           (xmpValue->xmpArrayType() != Exiv2::XmpValue::xaNone || xmpValue->xmpStruct() != Exiv2::XmpValue::xsNone);
}

QString langAltText(const Exiv2::XmpData &xmp, const char *key) {
    const auto *datum = findXmp(xmp, key);
    if (!datum)
        return {};
    if (isNestedValue(datum->value()))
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
QStringList xmpItems(const Exiv2::XmpData &xmp, const char *key, QString (*text)(const std::string &) = cleanText) {
    const auto *datum = findXmp(xmp, key);
    if (!datum)
        return {};
    QStringList items;
    if (isNestedValue(datum->value()))
        return {};
    if (const auto *array = dynamic_cast<const Exiv2::XmpArrayValue *>(&datum->value())) {
        for (size_t i = 0; i < array->count(); ++i)
            items.append(text(array->toString(i)));
    } else {
        items.append(text(datum->toString()));
    }
    items.removeAll(QString());
    return items;
}

bool hasControlCharacter(const QString &text) {
    return std::any_of(text.cbegin(), text.cend(), [](QChar c) { return c.category() == QChar::Other_Control; });
}

// The catalog's keyword rule (isValidKeyword in the editor): not blank, at most
// maxKeywordLength, and no control characters.
bool isKeyword(const QString &name) {
    return !name.isEmpty() && name.size() <= MetadataLimits::maxKeywordLength && !hasControlCharacter(name);
}

// The path an lr:hierarchicalSubject entry reads as: its "|"-separated parts, each trimmed and in NFC.
// Empty for an entry Photo Lab skips, which has a part that is no keyword, a control character
// anywhere, or more than maxKeywordDepth parts. Reading and writing both go by this, so a write never
// removes an entry that a read skipped.
QString hierarchyPath(const QString &entry) {
    // Looked for before trimming, which would take a tab or line break off the end of a part.
    if (hasControlCharacter(entry))
        return {};
    QStringList parts;
    // One more part than the limit is enough to see that there are too many.
    for (const auto &part : entry.split(QLatin1Char('|')).mid(0, MetadataLimits::maxKeywordDepth + 1))
        parts.append(part.trimmed().normalized(QString::NormalizationForm_C));
    if (parts.size() > MetadataLimits::maxKeywordDepth || !std::all_of(parts.cbegin(), parts.cend(), isKeyword))
        return {};
    return parts.join(QLatin1Char('|'));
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
// - The document element is x:xmpmeta, or the older x:xapmeta (namespace adobe:ns:meta/, any
//   prefix), holding exactly one rdf:RDF and only whitespace and comments besides, or rdf:RDF itself.
// - Every element and attribute in the RDF namespace is written with the prefix "rdf".
// - No processing instruction appears inside the document element.
// What rdf:RDF holds, and attributes and processing instructions Exiv2 would drop, are checked by
// the loss guard (RdfWalker) once Exiv2 has decoded the file.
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
                // Adobe apps before XMP's 2002 rename wrote the root as x:xapmeta; Exiv2 reads both.
                if (xml.namespaceUri() == metaNamespace() &&
                    (xml.name() == QLatin1String("xmpmeta") || xml.name() == QLatin1String("xapmeta")))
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

// Serializes every sidecar decode and encode. Exiv2 keeps one process-wide namespace registry, and
// decoding a file binds each prefix it uses to that file's URI, even over a built-in such as crs or
// photoshop. The binding outlives the call, so a later encode of another file would write its
// properties under the earlier file's URI. Each decode therefore starts from a cleared registry
// (Exiv2::XmpProperties::unregisterNs) and holds this lock until its encode is done. Every other use
// of the registry, such as decoding the XMP inside a photo, holds it too, so a reset never frees an
// entry another thread is using.
std::mutex sidecarMutex;

// The normalized statements of a sidecar's RDF, with how often each appears, for comparing a file
// with Exiv2's encoding of it. Each entry is the path of enclosing properties (namespace URI and
// local name, and for an array item the array kind and, in a Seq, its position), the property's own
// namespace URI and local name, its xml:lang, and its trimmed text. Equivalent RDF forms give the
// same entries: a property attribute and a property element, rdf:Description and
// rdf:parseType="Resource" wrappers, and Bag and Alt items in any order. URIs are compared exactly.
// supported is false for anything this model doesn't cover, which is then never merged:
// rdf:nodeID, rdf:resource, rdf:datatype, other rdf:parseType values, typed nodes, and mixed content.
struct RdfStatements {
    bool supported = true;
    QHash<QString, int> entries;
    // The first property of each entry's path, or the property itself, by entry.
    QHash<QString, QString> topProperty;
};

class RdfWalker {
public:
    explicit RdfWalker(const QByteArray &bytes) : m_xml(bytes) {}

    // Outside rdf:RDF, what Exiv2 would drop is unsupported: a processing instruction other than
    // xpacket, and any attribute on x:xmpmeta but x:xmptk and x:xaptk, or on rdf:RDF. Older Adobe
    // apps and Photo Mechanic put <?adobe-xap-filters esc="CRLF"?> before the root; it only tells
    // readers how line ends were escaped, which the XML parser undoes, so it is allowed there, and
    // only there, and only as esc="CR", "LF", or "CRLF". Any other content is a filter Photo Lab
    // doesn't know, and is refused.
    // (Namespace declarations aren't attributes here.)
    RdfStatements walk() {
        bool rootSeen = false;
        while (!m_xml.atEnd() && m_result.supported) {
            const auto token = m_xml.readNext();
            if (token == QXmlStreamReader::ProcessingInstruction) {
                const auto target = m_xml.processingInstructionTarget();
                if (target == QLatin1String("adobe-xap-filters")) {
                    static const QRegularExpression escape(
                        QStringLiteral("^\\s*esc\\s*=\\s*(\"|')(CR|LF|CRLF)\\1\\s*$"));
                    if (rootSeen || !escape.matchView(m_xml.processingInstructionData()).hasMatch())
                        unsupported();
                } else if (target != QLatin1String("xpacket")) {
                    unsupported();
                }
            } else if (token == QXmlStreamReader::StartElement) {
                rootSeen = true;
                if (isRdf(QLatin1String("RDF"))) {
                    if (!m_xml.attributes().isEmpty())
                        unsupported();
                    rdf();
                } else {
                    for (const auto &attribute : m_xml.attributes()) {
                        if (attribute.namespaceUri() != metaNamespace() ||
                            (attribute.name() != QLatin1String("xmptk") && attribute.name() != QLatin1String("xaptk")))
                            unsupported();
                    }
                }
            }
        }
        if (m_xml.hasError())
            m_result.supported = false;
        return m_result;
    }

private:
    static QString nameOf(const QStringView uri, const QStringView local) {
        return QLatin1Char('{') + uri.toString() + QLatin1Char('}') + local.toString();
    }
    bool isRdf(QLatin1String local) const {
        return m_xml.namespaceUri() == rdfNamespace() && m_xml.name() == local;
    }
    void unsupported() { m_result.supported = false; }

public:
    static QString entryKey(const QStringList &path, const QString &name, const QString &lang, const QString &value) {
        // Language tags are case-insensitive, so X-Default is x-default.
        return path.join(QChar(0x1e)) + QChar(0x1f) + name + QChar(0x1f) + lang.toLower() + QChar(0x1f) +
               value.trimmed();
    }

private:
    void add(const QStringList &path, const QString &name, const QString &lang, const QString &value) {
        const QString entry = entryKey(path, name, lang, value);
        ++m_result.entries[entry];
        m_result.topProperty.insert(entry, path.isEmpty() ? name : path.first());
    }

    // At rdf:RDF: its children are node elements.
    void rdf() {
        while (!m_xml.atEnd() && m_result.supported) {
            switch (m_xml.readNext()) {
            case QXmlStreamReader::StartElement:
                if (isRdf(QLatin1String("Description")))
                    node({});
                else
                    unsupported();
                break;
            case QXmlStreamReader::EndElement:
                return;
            case QXmlStreamReader::Characters:
                if (!m_xml.isWhitespace())
                    unsupported();
                break;
            default:
                break;
            }
        }
    }

    // Attributes of a node element, or of a property element standing for a struct: each one that
    // isn't RDF syntax is a property of the node at path.
    bool nodeAttributes(const QStringList &path, const QXmlStreamAttributes &attributes) {
        bool any = false;
        for (const auto &attribute : attributes) {
            if (attribute.namespaceUri() == rdfNamespace()) {
                // rdf:about names the subject; nothing else is supported here. Exiv2 drops rdf:ID.
                if (attribute.name() != QLatin1String("about"))
                    unsupported();
                continue;
            }
            if (attribute.namespaceUri() == QLatin1String("http://www.w3.org/XML/1998/namespace")) {
                unsupported();
                continue;
            }
            add(path, nameOf(attribute.namespaceUri(), attribute.name()), {}, attribute.value().toString());
            any = true;
        }
        return any;
    }

    // At a node element (rdf:Description) for the resource at path: its attributes and child
    // elements are its properties.
    void node(const QStringList &path) {
        nodeAttributes(path, m_xml.attributes());
        while (!m_xml.atEnd() && m_result.supported) {
            switch (m_xml.readNext()) {
            case QXmlStreamReader::StartElement:
                property(path, nameOf(m_xml.namespaceUri(), m_xml.name()));
                break;
            case QXmlStreamReader::EndElement:
                return;
            case QXmlStreamReader::Characters:
                if (!m_xml.isWhitespace())
                    unsupported();
                break;
            default:
                break;
            }
        }
    }

    // At a property element named name (or an rdf:li, named by its array position) of the resource
    // at path.
    void property(const QStringList &path, const QString &name) {
        QString lang;
        bool resource = false;
        QXmlStreamAttributes fields;
        for (const auto &attribute : m_xml.attributes()) {
            if (attribute.namespaceUri() == rdfNamespace()) {
                if (attribute.name() == QLatin1String("parseType") && attribute.value() == QLatin1String("Resource"))
                    resource = true;
                else
                    unsupported();
            } else if (attribute.namespaceUri() == QLatin1String("http://www.w3.org/XML/1998/namespace")) {
                if (attribute.name() == QLatin1String("lang"))
                    lang = attribute.value().toString();
                else
                    unsupported();
            } else {
                fields.append(attribute);
            }
        }
        const QStringList inner = path + QStringList{name};
        const bool hasFields = nodeAttributes(inner, fields);
        QString text;
        bool children = false;
        while (!m_xml.atEnd() && m_result.supported) {
            switch (m_xml.readNext()) {
            case QXmlStreamReader::Characters:
                text += m_xml.text();
                break;
            case QXmlStreamReader::StartElement:
                children = true;
                if (resource)
                    property(inner, nameOf(m_xml.namespaceUri(), m_xml.name()));
                else if (isRdf(QLatin1String("Description")))
                    node(inner);
                else if (isRdf(QLatin1String("Bag")) || isRdf(QLatin1String("Seq")) || isRdf(QLatin1String("Alt")))
                {
                    // Exiv2 drops any attribute of the array element itself.
                    if (!m_xml.attributes().isEmpty())
                        unsupported();
                    array(inner, m_xml.name().toString());
                }
                else
                    unsupported();
                break;
            case QXmlStreamReader::EndElement:
                if ((children || resource || hasFields) && !text.trimmed().isEmpty())
                    unsupported();
                else if ((children || resource || hasFields) && !lang.isEmpty())
                    unsupported();
                else if (!children && !resource && !hasFields)
                    add(path, name, lang, text);
                return;
            default:
                break;
            }
        }
    }

    // At rdf:Bag, rdf:Seq, or rdf:Alt: its rdf:li items. A Seq keeps each item's position; Bag and Alt
    // items compare in any order.
    void array(const QStringList &path, const QString &kind) {
        int position = 0;
        while (!m_xml.atEnd() && m_result.supported) {
            switch (m_xml.readNext()) {
            case QXmlStreamReader::StartElement:
                if (!isRdf(QLatin1String("li"))) {
                    unsupported();
                    break;
                }
                ++position;
                property(path, kind == QLatin1String("Seq") ? QString("Seq[%1]").arg(position) : kind + "[]");
                break;
            case QXmlStreamReader::EndElement:
                return;
            case QXmlStreamReader::Characters:
                if (!m_xml.isWhitespace())
                    unsupported();
                break;
            default:
                break;
            }
        }
    }

    QXmlStreamReader m_xml;
    RdfStatements m_result;
};

// Whether every statement of original outside the properties in skipped is in output at least as
// often, less the statements in removed, which may go. Both must be fully supported.
bool keepsEveryStatement(const RdfStatements &original, const RdfStatements &output, const QSet<QString> &skipped = {},
                         const QHash<QString, int> &removed = {}) {
    if (!original.supported || !output.supported)
        return false;
    for (auto it = original.entries.cbegin(); it != original.entries.cend(); ++it) {
        if (skipped.contains(original.topProperty.value(it.key())))
            continue;
        if (output.entries.value(it.key()) + removed.value(it.key()) < it.value())
            return false;
    }
    return true;
}

// The statements of output whose path starts at property, with how often each appears.
QHash<QString, int> statementsOf(const RdfStatements &statements, const QString &property) {
    QHash<QString, int> found;
    for (auto it = statements.entries.cbegin(); it != statements.entries.cend(); ++it) {
        if (statements.topProperty.value(it.key()) == property)
            found.insert(it.key(), it.value());
    }
    return found;
}

QString encodePacket(const Exiv2::XmpData &xmp, bool *ok) {
    std::string packet;
    *ok = Exiv2::XmpParser::encode(packet, xmp, Exiv2::XmpParser::omitPacketWrapper |
                                                     Exiv2::XmpParser::useCompactFormat) == 0;
    return QString::fromStdString(packet);
}

// The Exiv2 forms Photo Lab reads and writes for the properties it manages. A file holding one in
// another form, or with anything nested under it (an item with a qualifier or a language, a
// qualifier on the property), can't be merged exactly, so it is refused.
QString managedFormError(const Exiv2::XmpData &xmp) {
    struct Form {
        std::string key;
        std::vector<Exiv2::TypeId> types;
    };
    static const std::vector<Form> forms = [] {
        std::vector<Form> list{
            {"Xmp.dc.title", {Exiv2::langAlt}},
            {"Xmp.dc.description", {Exiv2::langAlt}},
            {"Xmp.dc.rights", {Exiv2::langAlt}},
            {"Xmp.dc.creator", {Exiv2::xmpSeq, Exiv2::xmpBag}},
            {"Xmp.dc.subject", {Exiv2::xmpBag, Exiv2::xmpSeq}},
            {"Xmp.exif.DateTimeOriginal", {Exiv2::xmpText}},
            {"Xmp.photoshop.DateCreated", {Exiv2::xmpText}},
            {"Xmp.xmp.MetadataDate", {Exiv2::xmpText}},
            {"Xmp.lr.hierarchicalSubject", {Exiv2::xmpBag, Exiv2::xmpSeq}},
        };
        // The IPTC Core fields (issue #235): plain text, a language alternative for the usage terms, and
        // plain text for each contact field inside its struct.
        for (const auto &field : iptc::fields)
            list.push_back({field.xmpKey, {field.kind == iptc::Kind::LangAlt ? Exiv2::langAlt : Exiv2::xmpText}});
        return list;
    }();
    const std::string contactInfo = iptc::contactInfoKey;
    for (const auto &datum : xmp) {
        const std::string key = datum.key();
        // The contact details' struct itself: a struct of fields, the managed ones checked below as their
        // own properties. Fields Photo Lab doesn't manage may sit beside them and are kept.
        if (key == contactInfo) {
            const auto *value = dynamic_cast<const Exiv2::XmpValue *>(&datum.value());
            if (datum.typeId() != Exiv2::xmpText || !value || value->xmpStruct() != Exiv2::XmpValue::xsStruct ||
                value->xmpArrayType() != Exiv2::XmpValue::xaNone)
                return QStringLiteral("%1 has a form Photo Lab can't keep.").arg(QString::fromStdString(key));
            continue;
        }
        for (const auto &form : forms) {
            const std::string &name = form.key;
            if (key == name) {
                const auto type = datum.typeId();
                if (std::find(form.types.begin(), form.types.end(), type) == form.types.end() ||
                    isNestedValue(datum.value()))
                    return QStringLiteral("%1 has a form Photo Lab can't keep.").arg(QString::fromStdString(name));
            } else if (key.size() > name.size() && key.compare(0, name.size(), name) == 0 &&
                       (key[name.size()] == '[' || key[name.size()] == '/')) {
                return QStringLiteral("%1 has a form Photo Lab can't keep.").arg(QString::fromStdString(name));
            }
        }
    }
    return {};
}

const QString &unsafeError() {
    static const QString error =
        QStringLiteral("The sidecar holds content Photo Lab can't keep, so it can't be merged safely.");
    return error;
}

const QString dcNamespace = QStringLiteral("http://purl.org/dc/elements/1.1/");

QString expandedName(const QString &uri, const char *local) {
    return QLatin1Char('{') + uri + QLatin1Char('}') + QLatin1String(local);
}

// Decodes bytes into xmp when Photo Lab can merge into them without losing anything, and returns an
// empty string, or why not. The caller holds sidecarMutex. The loss guard re-encodes the decoded XMP
// unchanged and requires every statement of the file to be in that encoding, under the same
// namespace URIs and in the same structure.
// The managed properties must also be in the forms Photo Lab reads and writes exactly; when unsafe is
// given it is set for a refusal of well-formed XMP.
QString decodeSidecar(const QByteArray &bytes, Exiv2::XmpData &xmp, RdfStatements *statements = nullptr,
                      bool *unsafe = nullptr) {
    if (bytes.trimmed().isEmpty() || !isXmpDocument(bytes))
        return QStringLiteral("The sidecar is not well-formed XMP.");
    // Start from Exiv2's built-in namespaces, not the bindings of the last file decoded.
    Exiv2::XmpProperties::unregisterNs();
    if (Exiv2::XmpParser::decode(xmp, bytes.toStdString()) != 0)
        return QStringLiteral("The sidecar is not well-formed XMP.");
    if (unsafe)
        *unsafe = true;
    if (!managedFormError(xmp).isEmpty())
        return unsafeError();
    const RdfStatements original = RdfWalker(bytes).walk();
    bool encoded = false;
    const QString packet = encodePacket(xmp, &encoded);
    if (!encoded || !keepsEveryStatement(original, RdfWalker(packet.toUtf8()).walk()))
        return unsafeError();
    if (unsafe)
        *unsafe = false;
    if (statements)
        *statements = original;
    return {};
}

// An IPTC Core field's text as the reader takes it (issue #235): a language alternative's x-default,
// else first, text, or a plain property's or struct field's text, as the caption is when the field is
// multiline and as the title is otherwise.
QString iptcText(const Exiv2::XmpData &xmp, int field) {
    const auto &info = iptc::fields[field];
    QString text;
    if (info.kind == iptc::Kind::LangAlt) {
        text = langAltText(xmp, info.xmpKey);
    } else if (const auto *datum = findXmp(xmp, info.xmpKey); datum && !isNestedValue(datum->value()) &&
                                                               datum->typeId() == Exiv2::xmpText) {
        text = cleanText(datum->toString());
    }
    return info.multiline ? captionText(text) : oneLine(text, iptc::maxLength(field));
}

void readSidecarFields(const Exiv2::XmpData &xmp, SidecarRead &result) {
    for (int field = 0; field < iptc::FieldCount; ++field)
        attempt([&] { result.iptc[field] = iptcText(xmp, field); });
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
        for (const auto &item : xmpItems(xmp, "Xmp.lr.hierarchicalSubject", QString::fromStdString)) {
            if (const QString path = hierarchyPath(item); !path.isEmpty())
                result.hierarchy.append(path);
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
        const auto focal = positiveInteger(exif, "Exif.Photo.FocalLengthIn35mmFilm");
        if (focal && *focal <= MetadataLimits::maxFocalLengthMm)
            result.focalLength35mm = focal;
    });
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
        // Decoding the photo's XMP uses Exiv2's namespace registry, which a sidecar read resets.
        std::lock_guard<std::mutex> lock(sidecarMutex);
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
        std::lock_guard<std::mutex> lock(sidecarMutex);
        Exiv2::XmpData xmp;
        // A sidecar Photo Lab couldn't merge into without loss isn't read either, so import never
        // records its stamp and a write never replaces it.
        result.error = decodeSidecar(bytes, xmp, nullptr, &result.unsafe);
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
        failed.unsafe = result.unsafe;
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
        if (const auto *old = dynamic_cast<const Exiv2::LangAltValue *>(&datum->value())) {
            // Language tags ignore case, so an X-Default is the default being replaced.
            for (const auto &[lang, value] : old->value_) {
                if (QString::fromStdString(lang).compare(QLatin1String("x-default"), Qt::CaseInsensitive) != 0)
                    alt.value_[lang] = value;
            }
        }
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

const char *const hierarchyKey = "Xmp.lr.hierarchicalSubject";

// Removes from Lightroom's keyword hierarchy every entry whose leaf, the last "|"-separated
// component, is one of the removed keywords (keywordFold forms). Entries where a removed keyword is
// only an ancestor stay, as do those Photo Lab skips when it reads (see hierarchyPath), and the rest
// keep their order, spelling, and array kind. Returns the entries removed, as written.
QStringList pruneHierarchy(Exiv2::XmpData &xmp, const QSet<QString> &removed) {
    QStringList pruned;
    const auto *datum = findXmp(xmp, hierarchyKey);
    if (!datum || removed.isEmpty())
        return pruned;
    const auto *array = dynamic_cast<const Exiv2::XmpArrayValue *>(&datum->value());
    if (!array)
        return pruned;
    const Exiv2::TypeId type = array->typeId();
    QStringList kept;
    for (size_t i = 0; i < array->count(); ++i) {
        const QString entry = QString::fromStdString(array->toString(i));
        const QString path = hierarchyPath(entry);
        if (!path.isEmpty() && removed.contains(keywordFold(path.section(QLatin1Char('|'), -1))))
            pruned.append(entry);
        else
            kept.append(entry);
    }
    if (!pruned.isEmpty())
        setArray(xmp, hierarchyKey, type, kept);
    return pruned;
}

// What a merge changed, so its output can be checked against what was intended.
struct MergePlan {
    // The lr:hierarchicalSubject entries removed with their keywords, as written.
    QStringList pruned;
    // The managed properties the merge rewrote, by expanded name, with exactly the statements each
    // must have in the output. A rewritten language alternative named in otherLanguages also keeps
    // the original's statements in other languages.
    QHash<QString, QHash<QString, int>> rewritten;
    QSet<QString> otherLanguages;
    QStringList clears;
    // A rewritten struct (the IPTC contact details), by expanded name, with the expanded names of the
    // fields the merge replaced: its other fields keep the original's statements.
    QHash<QString, QSet<QString>> replacedFields;
    // The names the creator field splits into, as written.
    QStringList creatorNames;
    // The capture time written to both date properties, or empty when they were left alone.
    QString capturedAt;
    // The keywords dc:subject reads as afterwards (see keywordsToWrite).
    QStringList keywords;
};

// The keywords the file should hold for the catalog's. The catalog keeps one spelling of a keyword,
// the library's first, while the file may hold others ("sea" and "SEA" from Lightroom, where the
// catalog has "Sea"), so each catalog keyword is written as the file's spellings of it, in the
// file's order, and in the catalog's spelling only when the file has none. A keyword removed in
// Photo Lab removes every spelling.
QStringList keywordsToWrite(const QStringList &file, const QStringList &catalog) {
    QHash<QString, QStringList> spellings;
    for (const auto &keyword : file) {
        auto &list = spellings[keywordFold(keyword)];
        if (!list.contains(keyword))
            list.append(keyword);
    }
    QStringList result;
    QSet<QString> written;
    for (const auto &keyword : catalog) {
        const QString fold = keywordFold(keyword);
        if (written.contains(fold))
            continue;
        written.insert(fold);
        const auto found = spellings.constFind(fold);
        if (found != spellings.cend())
            result.append(*found);
        else
            result.append(keyword);
    }
    return result;
}

// The reader joins dc:creator with "; ", so a joined value splits back into its names.
QStringList creatorNames(const QString &creator) {
    QStringList names;
    for (const auto &name : creator.split(QStringLiteral("; "))) {
        if (!name.trimmed().isEmpty())
            names.append(name.trimmed());
    }
    return names;
}

// Compare the original entries before setLangAlt removes the property. Exiv2's language
// map compares tags without case, just as in langAltText.
void planClear(MergePlan &plan, const Exiv2::XmpData &xmp, const char *key, const QString &label) {
    const auto *datum = findXmp(xmp, key);
    const auto *alt = datum ? dynamic_cast<const Exiv2::LangAltValue *>(&datum->value()) : nullptr;
    if (!alt)
        return;
    const QString shown = langAltText(xmp, key);
    for (const auto &[lang, value] : alt->value_) {
        const QString text = cleanText(value);
        if (!text.isEmpty() && text != shown)
            plan.clears.append(label + QStringLiteral(": ") + QString::fromStdString(lang));
    }
}

void planLangAlt(MergePlan &plan, const QString &property, const QString &text) {
    auto &statements = plan.rewritten[property];
    if (!text.isEmpty()) {
        ++statements[RdfWalker::entryKey({property}, QStringLiteral("Alt[]"), QStringLiteral("x-default"), text)];
        plan.otherLanguages.insert(property);
    }
}

void planArray(MergePlan &plan, const QString &property, Exiv2::TypeId type, const QStringList &items) {
    auto &statements = plan.rewritten[property];
    for (int i = 0; i < items.size(); ++i) {
        const QString kind = type == Exiv2::xmpSeq ? QStringLiteral("Seq[%1]").arg(i + 1) : QStringLiteral("Bag[]");
        ++statements[RdfWalker::entryKey({property}, kind, {}, items[i])];
    }
}

void planText(MergePlan &plan, const QString &property, const QString &value) {
    ++plan.rewritten[property][RdfWalker::entryKey({}, property, {}, value)];
}

// A hierarchy entry as compared: each "|"-separated part by keywordFold.
QString hierarchyFold(const QString &entry) {
    QStringList parts;
    for (const auto &part : entry.split(QLatin1Char('|')))
        parts.append(keywordFold(part));
    return parts.join(QLatin1Char('|'));
}

// Adds to Lightroom's keyword hierarchy each path it lacks (issue #236), after its own entries, which
// keep their order, spelling, and array kind (a Bag when there was none). The property is then planned
// as rewritten with exactly the entries it ends with, so the output check allows the additions and
// nothing else.
void addHierarchy(Exiv2::XmpData &xmp, MergePlan &plan, const QStringList &paths) {
    if (paths.isEmpty())
        return;
    QStringList items;
    Exiv2::TypeId type = Exiv2::xmpBag;
    if (const auto *datum = findXmp(xmp, hierarchyKey)) {
        const auto *array = dynamic_cast<const Exiv2::XmpArrayValue *>(&datum->value());
        if (!array)
            return;
        type = array->typeId();
        for (size_t i = 0; i < array->count(); ++i)
            items.append(QString::fromStdString(array->toString(i)));
    }
    QSet<QString> present;
    for (const auto &item : std::as_const(items))
        present.insert(hierarchyFold(item));
    bool added = false;
    for (const auto &path : paths) {
        const QString fold = hierarchyFold(path);
        if (path.isEmpty() || present.contains(fold))
            continue;
        present.insert(fold);
        items.append(path);
        added = true;
    }
    if (!added)
        return;
    setArray(xmp, hierarchyKey, type, items);
    planArray(plan, QStringLiteral("{http://ns.adobe.com/lightroom/1.0/}hierarchicalSubject"), type, items);
}

// An IPTC Core field's property (or, for a contact field, the field's own name inside the struct) by
// expanded name.
QString iptcName(int field) {
    return expandedName(iptc::namespaceOf(field), iptc::fields[field].local);
}

const QString &contactInfoName() {
    static const QString name = expandedName(iptc::coreNamespace, "CreatorContactInfo");
    return name;
}

// Sets an IPTC Core field as a sidecar write and an export write it: plain text, the x-default of the
// usage terms (keeping its other languages), or a field of the contact details' struct, made when
// missing. Empty removes the property or struct field.
void setIptc(Exiv2::XmpData &xmp, int field, const QString &text) {
    const auto &info = iptc::fields[field];
    if (info.kind == iptc::Kind::LangAlt) {
        setLangAlt(xmp, info.xmpKey, text);
        return;
    }
    if (text.isEmpty()) {
        eraseProperty(xmp, info.xmpKey);
        return;
    }
    if (info.kind == iptc::Kind::Contact && !findXmp(xmp, iptc::contactInfoKey)) {
        Exiv2::XmpTextValue head;
        head.setXmpStruct();
        xmp.add(Exiv2::XmpKey(iptc::contactInfoKey), &head);
    }
    setProperty(xmp, info.xmpKey, Exiv2::XmpTextValue(text.toStdString()));
}

// Removes the contact details' struct once no field is left in it.
void pruneContactInfo(Exiv2::XmpData &xmp) {
    const std::string prefix = std::string(iptc::contactInfoKey) + '/';
    for (const auto &datum : xmp) {
        if (datum.key().compare(0, prefix.size(), prefix) == 0)
            return;
    }
    eraseProperty(xmp, iptc::contactInfoKey);
}

// Merges the IPTC Core fields (issue #235) that differ from what the file reads as, leaving alone those
// in fields.iptcUnread, and plans each one rewritten. A contact field rewrites only itself inside the
// struct; the struct's other fields stay.
void mergeIptc(Exiv2::XmpData &xmp, MergePlan &plan, const IptcValues &current, const SidecarFields &fields) {
    bool contact = false;
    for (int field = 0; field < iptc::FieldCount; ++field) {
        const QString &wanted = fields.iptc[field];
        if ((fields.iptcUnread & iptc::bit(field)) || current[field] == wanted)
            continue;
        if (iptc::fields[field].kind == iptc::Kind::LangAlt && wanted.isEmpty())
            planClear(plan, xmp, iptc::fields[field].xmpKey, QStringLiteral("usage terms"));
        setIptc(xmp, field, wanted);
        const QString name = iptcName(field);
        switch (iptc::fields[field].kind) {
        case iptc::Kind::LangAlt:
            planLangAlt(plan, name, wanted);
            break;
        case iptc::Kind::Text: {
            auto &statements = plan.rewritten[name];
            if (!wanted.isEmpty())
                ++statements[RdfWalker::entryKey({}, name, {}, wanted)];
            break;
        }
        case iptc::Kind::Contact: {
            auto &statements = plan.rewritten[contactInfoName()];
            plan.replacedFields[contactInfoName()].insert(name);
            if (!wanted.isEmpty())
                ++statements[RdfWalker::entryKey({contactInfoName()}, name, {}, wanted)];
            contact = true;
            break;
        }
        }
    }
    if (contact)
        pruneContactInfo(xmp);
}

// Merges fields into xmp and returns what it changed.
MergePlan mergeFields(Exiv2::XmpData &xmp, const SidecarFields &fields) {
    MergePlan plan;
    // Each field is compared with what readSidecar reads, so an unchanged one keeps its exact form
    // in the file: its other languages, a creator list, or the date property it came from.
    SidecarRead current;
    readSidecarFields(xmp, current);
    const struct {
        const char *key, *local, *label;
        const QString &now, &wanted;
    } langAlts[] = {
        {"Xmp.dc.title", "title", "title", current.title, fields.title},
        {"Xmp.dc.description", "description", "caption", current.caption, fields.caption},
        {"Xmp.dc.rights", "rights", "rights", current.copyright, fields.copyright},
    };
    for (const auto &field : langAlts) {
        if (field.now != field.wanted) {
            if (field.wanted.isEmpty())
                planClear(plan, xmp, field.key, QString::fromLatin1(field.label));
            setLangAlt(xmp, field.key, field.wanted);
            planLangAlt(plan, expandedName(dcNamespace, field.local), field.wanted);
        }
    }
    if (current.creator != fields.creator) {
        plan.creatorNames = creatorNames(fields.creator);
        setArray(xmp, "Xmp.dc.creator", Exiv2::xmpSeq, plan.creatorNames);
        planArray(plan, expandedName(dcNamespace, "creator"), Exiv2::xmpSeq, plan.creatorNames);
    }
    plan.keywords = keywordsToWrite(current.keywords, fields.keywords);
    const QSet<QString> currentKeywords(current.keywords.cbegin(), current.keywords.cend());
    const QSet<QString> newKeywords(plan.keywords.cbegin(), plan.keywords.cend());
    if (currentKeywords != newKeywords || current.keywords.size() != plan.keywords.size()) {
        // Items the reader drops (too long, or holding a control character) were never the
        // catalog's to remove, so they are kept after the catalog's keywords.
        QStringList items = plan.keywords;
        attempt([&] {
            for (const auto &item : xmpItems(xmp, "Xmp.dc.subject")) {
                if (!isKeyword(item.trimmed().normalized(QString::NormalizationForm_C)))
                    items.append(item);
            }
        });
        setArray(xmp, "Xmp.dc.subject", Exiv2::xmpBag, items);
        planArray(plan, expandedName(dcNamespace, "subject"), Exiv2::xmpBag, items);
        // A keyword the file has and the catalog no longer does was removed in Photo Lab, so it
        // leaves Lightroom's hierarchy too, or Lightroom would bring it back.
        QSet<QString> kept;
        for (const auto &keyword : fields.keywords)
            kept.insert(keywordFold(keyword));
        QSet<QString> removed;
        for (const auto &keyword : current.keywords) {
            if (!kept.contains(keywordFold(keyword)))
                removed.insert(keywordFold(keyword));
        }
        plan.pruned = pruneHierarchy(xmp, removed);
    }
    addHierarchy(xmp, plan, fields.hierarchy);
    mergeIptc(xmp, plan, current.iptc, fields);
    if (!fields.capturedAt.isEmpty()) {
        const QString currentDate =
            current.capturedAt + (current.utcOffsetMinutes ? offsetText(*current.utcOffsetMinutes) : QString());
        if (currentDate != fields.capturedAt) {
            // The first date the reader tries, and the IPTC date other apps show.
            xmp["Xmp.exif.DateTimeOriginal"] = fields.capturedAt.toStdString();
            xmp["Xmp.photoshop.DateCreated"] = fields.capturedAt.toStdString();
            plan.capturedAt = fields.capturedAt;
            planText(plan, QStringLiteral("{http://ns.adobe.com/exif/1.0/}DateTimeOriginal"), fields.capturedAt);
            planText(plan, QStringLiteral("{http://ns.adobe.com/photoshop/1.0/}DateCreated"), fields.capturedAt);
        }
    }
    // Lightroom and others compare this to decide which copy of the metadata is newer.
    const QDateTime now = QDateTime::currentDateTime();
    const QString metadataDate = now.toOffsetFromUtc(now.offsetFromUtc()).toString(Qt::ISODate);
    xmp["Xmp.xmp.MetadataDate"] = metadataDate.toStdString();
    planText(plan, QStringLiteral("{http://ns.adobe.com/xap/1.0/}MetadataDate"), metadataDate);
    return plan;
}

// Whether merged holds exactly what plan intended, given the original file's statements: everything
// outside the rewritten properties is kept (less the pruned hierarchy entries), and each rewritten
// property has exactly its planned statements.
bool followsPlan(const RdfStatements &original, const RdfStatements &merged, const MergePlan &plan) {
    QHash<QString, int> removed;
    const QString hierarchy = QStringLiteral("{http://ns.adobe.com/lightroom/1.0/}hierarchicalSubject");
    for (const auto &entry : plan.pruned) {
        for (const QString &kind : {QStringLiteral("Bag[]"), QStringLiteral("Alt[]")})
            ++removed[RdfWalker::entryKey({hierarchy}, kind, {}, entry)];
    }
    const QSet<QString> rewritten(plan.rewritten.keyBegin(), plan.rewritten.keyEnd());
    if (!keepsEveryStatement(original, merged, rewritten, removed))
        return false;
    for (auto it = plan.rewritten.cbegin(); it != plan.rewritten.cend(); ++it) {
        QHash<QString, int> expected = it.value();
        if (plan.otherLanguages.contains(it.key())) {
            const auto kept = statementsOf(original, it.key());
            for (auto entry = kept.cbegin(); entry != kept.cend(); ++entry) {
                if (entry.key().section(QChar(0x1f), 2, 2) != QLatin1String("x-default"))
                    expected[entry.key()] += entry.value();
            }
        }
        // A struct keeps every statement of the fields the merge didn't replace.
        if (const auto replaced = plan.replacedFields.constFind(it.key()); replaced != plan.replacedFields.cend()) {
            const auto kept = statementsOf(original, it.key());
            for (auto entry = kept.cbegin(); entry != kept.cend(); ++entry) {
                const bool field = entry.key().section(QChar(0x1f), 0, 0) == it.key() &&
                                   replaced->contains(entry.key().section(QChar(0x1f), 1, 1));
                if (!field)
                    expected[entry.key()] += entry.value();
            }
        }
        if (statementsOf(merged, it.key()) != expected)
            return false;
    }
    return true;
}

// Whether the fields of a merged sidecar, decoded again into back, read as the fields written.
bool readsBackAs(const Exiv2::XmpData &back, const SidecarFields &fields, const MergePlan &plan) {
    SidecarRead read;
    readSidecarFields(back, read);
    if (read.title != fields.title || read.caption != fields.caption || read.copyright != fields.copyright)
        return false;
    if (read.creator != fields.creator && read.creator != plan.creatorNames.join(QStringLiteral("; ")))
        return false;
    for (int field = 0; field < iptc::FieldCount; ++field) {
        if (!(fields.iptcUnread & iptc::bit(field)) && read.iptc[field] != fields.iptc[field])
            return false;
    }
    const QSet<QString> readKeywords(read.keywords.cbegin(), read.keywords.cend());
    const QSet<QString> keywords(plan.keywords.cbegin(), plan.keywords.cend());
    if (readKeywords != keywords || read.keywords.size() != plan.keywords.size())
        return false;
    if (!plan.capturedAt.isEmpty()) {
        for (const char *key : {"Xmp.exif.DateTimeOriginal", "Xmp.photoshop.DateCreated"}) {
            const auto *datum = findXmp(back, key);
            if (!datum || QString::fromStdString(datum->toString()) != plan.capturedAt)
                return false;
        }
        // And the reader takes the written time and offset, not another date's.
        const auto written = xmpDateTime(plan.capturedAt);
        if (!written || read.capturedAt != written->wallClock || read.utcOffsetMinutes != written->offset)
            return false;
    }
    return true;
}
} // namespace

namespace {
// Whether bytes wrap their packet in xpacket processing instructions, as Adobe apps and Photo
// Mechanic write sidecars. readSidecar allows them only outside the document element.
bool hasPacketWrapper(const QByteArray &bytes) {
    QXmlStreamReader xml(bytes);
    while (!xml.atEnd()) {
        const auto token = xml.readNext();
        if (token == QXmlStreamReader::ProcessingInstruction &&
            xml.processingInstructionTarget() == QLatin1String("xpacket"))
            return true;
        if (token == QXmlStreamReader::StartElement)
            return false;
    }
    return false;
}
} // namespace

SidecarMerge mergeSidecar(const QByteArray &existing, const SidecarFields &fields,
                          const QStringList &approvedClears) {
    SidecarMerge result;
    try {
        ensureExiv2Initialized();
        std::lock_guard<std::mutex> lock(sidecarMutex);
        // A new sidecar is encoded with the built-in namespaces too, never an earlier file's.
        Exiv2::XmpProperties::unregisterNs();
        Exiv2::XmpData xmp;
        RdfStatements original;
        if (!existing.isEmpty()) {
            result.error = decodeSidecar(existing, xmp, &original, &result.unsafe);
            if (!result.error.isEmpty())
                return result;
        }
        const MergePlan plan = mergeFields(xmp, fields);
        // A file with a packet wrapper keeps one; others, and new sidecars, are written without, as
        // Exiv2 writes its own sidecars.
        const auto format = hasPacketWrapper(existing)
                                ? Exiv2::XmpParser::useCompactFormat
                                : Exiv2::XmpParser::omitPacketWrapper | Exiv2::XmpParser::useCompactFormat;
        std::string packet;
        if (Exiv2::XmpParser::encode(packet, xmp, format) != 0 ||
            packet.empty()) {
            result.error = QStringLiteral("Exiv2 could not encode the sidecar.");
            return result;
        }
        const QByteArray encoded(packet.data(), qsizetype(packet.size()));
        // The final checks. The merged packet holds everything in the file besides what the merge
        // meant to change, under the same namespaces and in the same structure, and each property it
        // rewrote holds exactly what was meant. Decoded again, it passes every check a read makes and
        // its fields read as the ones written, so a write never reports values that aren't there.
        Exiv2::XmpData back;
        if (!followsPlan(original, RdfWalker(encoded).walk(), plan) || !decodeSidecar(encoded, back).isEmpty() ||
            !readsBackAs(back, fields, plan)) {
            result.error = unsafeError();
            result.unsafe = true;
            return result;
        }
        if (!plan.clears.isEmpty() && plan.clears != approvedClears) {
            result.otherLanguages = plan.clears;
            result.error = QStringLiteral("Clearing would remove other languages: %1").arg(plan.clears.join(", "));
            return result;
        }
        result.bytes = QByteArrayLiteral("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n") + encoded;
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

QString keywordFold(const QString &keyword) {
    return keyword.trimmed().normalized(QString::NormalizationForm_C).toCaseFolded().normalized(QString::NormalizationForm_C);
}

namespace {
// The parts of an ISO 8601 capture time: "YYYY-MM-DDThh:mm:ss", fractional digits, and the offset.
struct CaptureTime {
    QString wallClock, fraction;
    std::optional<int> offset;
};

std::optional<CaptureTime> captureTime(const ExportMetadata &metadata) {
    if (metadata.capturedAt.isEmpty())
        return std::nullopt;
    const auto date = xmpDateTime(metadata.capturedAt);
    if (!date)
        return std::nullopt;
    CaptureTime time;
    time.wallClock = date->wallClock.left(19);
    time.fraction = date->wallClock.mid(20);
    time.offset = date->offset ? date->offset : metadata.utcOffsetMinutes;
    if (time.offset && std::abs(*time.offset) > MetadataLimits::maxUtcOffsetMinutes)
        time.offset.reset();
    return time;
}

// Degrees, minutes, and seconds to a ten-thousandth of a second, as EXIF stores a coordinate.
std::string gpsRational(double degrees) {
    const qint64 tenThousandths = std::llround(std::abs(degrees) * 3600 * 10000);
    const qint64 whole = tenThousandths / (3600 * 10000);
    const qint64 minutes = tenThousandths / (60 * 10000) % 60;
    const qint64 seconds = tenThousandths % (60 * 10000);
    return QString("%1/1 %2/1 %3/10000").arg(whole).arg(minutes).arg(seconds).toStdString();
}

// The keys embedMetadata writes for metadata, and nothing else, less the EXIF directory pointer
// (Exif.Image.ExifTag), which Exiv2 adds as it needs.
QSet<QString> exportKeys(const ExportMetadata &metadata, const std::optional<CaptureTime> &time, bool location) {
    QSet<QString> keys{QStringLiteral("Exif.Image.Orientation")};
    const auto add = [&](bool present, const char *key) {
        if (present)
            keys.insert(QLatin1String(key));
    };
    add(!metadata.title.isEmpty(), "Xmp.dc.title");
    add(!metadata.caption.isEmpty(), "Xmp.dc.description");
    add(!metadata.copyright.isEmpty(), "Xmp.dc.rights");
    add(!creatorNames(metadata.creator).isEmpty(), "Xmp.dc.creator");
    add(!metadata.keywords.isEmpty(), "Xmp.dc.subject");
    add(!metadata.hierarchy.isEmpty(), "Xmp.lr.hierarchicalSubject");
    bool contact = false;
    for (int field = 0; field < iptc::FieldCount; ++field) {
        add(!metadata.iptc[field].isEmpty(), iptc::fields[field].xmpKey);
        contact = contact || (iptc::fields[field].kind == iptc::Kind::Contact && !metadata.iptc[field].isEmpty());
    }
    add(contact, iptc::contactInfoKey);
    if (time) {
        for (const char *key : {"Exif.Photo.DateTimeOriginal", "Xmp.exif.DateTimeOriginal", "Xmp.photoshop.DateCreated"})
            add(true, key);
        add(!time->fraction.isEmpty(), "Exif.Photo.SubSecTimeOriginal");
        add(time->offset.has_value(), "Exif.Photo.OffsetTimeOriginal");
    }
    if (location) {
        for (const char *key : {"Exif.Image.GPSTag", "Exif.GPSInfo.GPSVersionID", "Exif.GPSInfo.GPSLatitudeRef",
                                "Exif.GPSInfo.GPSLatitude", "Exif.GPSInfo.GPSLongitudeRef", "Exif.GPSInfo.GPSLongitude"})
            add(true, key);
    }
    return keys;
}

// Fills exif and xmp with what an export of metadata holds: the orientation, the fields, the capture
// time, and the location when it is valid. Returns whether the location was written.
bool fillExport(Exiv2::ExifData &exif, Exiv2::XmpData &xmp, const ExportMetadata &metadata,
                const std::optional<CaptureTime> &time) {
    // The pixels are already rotated.
    exif["Exif.Image.Orientation"] = uint16_t(1);
    setLangAlt(xmp, "Xmp.dc.title", metadata.title);
    setLangAlt(xmp, "Xmp.dc.description", metadata.caption);
    setLangAlt(xmp, "Xmp.dc.rights", metadata.copyright);
    setArray(xmp, "Xmp.dc.creator", Exiv2::xmpSeq, creatorNames(metadata.creator));
    setArray(xmp, "Xmp.dc.subject", Exiv2::xmpBag, metadata.keywords);
    setArray(xmp, hierarchyKey, Exiv2::xmpBag, metadata.hierarchy);
    for (int field = 0; field < iptc::FieldCount; ++field)
        setIptc(xmp, field, metadata.iptc[field]);
    if (time) {
        const QString fraction = time->fraction.isEmpty() ? QString() : '.' + time->fraction;
        const QString offset = time->offset ? offsetText(*time->offset) : QString();
        QString exifDate = time->wallClock;
        exifDate.replace(QLatin1Char('-'), QLatin1Char(':')).replace(QLatin1Char('T'), QLatin1Char(' '));
        exif["Exif.Photo.DateTimeOriginal"] = exifDate.toStdString();
        if (!time->fraction.isEmpty())
            exif["Exif.Photo.SubSecTimeOriginal"] = time->fraction.toStdString();
        if (time->offset)
            exif["Exif.Photo.OffsetTimeOriginal"] = offset.toStdString();
        xmp["Xmp.exif.DateTimeOriginal"] = (time->wallClock + fraction + offset).toStdString();
        xmp["Xmp.photoshop.DateCreated"] = (time->wallClock + fraction + offset).toStdString();
    }
    const bool location = metadata.gpsLatitude && metadata.gpsLongitude &&
                          std::abs(*metadata.gpsLatitude) <= MetadataLimits::maxLatitude &&
                          std::abs(*metadata.gpsLongitude) <= MetadataLimits::maxLongitude;
    if (location) {
        Exiv2::DataValue version(Exiv2::unsignedByte);
        version.read("2 3 0 0");
        exif.add(Exiv2::ExifKey("Exif.GPSInfo.GPSVersionID"), &version);
        exif["Exif.GPSInfo.GPSLatitudeRef"] = std::string(*metadata.gpsLatitude < 0 ? "S" : "N");
        exif["Exif.GPSInfo.GPSLongitudeRef"] = std::string(*metadata.gpsLongitude < 0 ? "W" : "E");
        Exiv2::URationalValue latitude, longitude;
        latitude.read(gpsRational(*metadata.gpsLatitude));
        longitude.read(gpsRational(*metadata.gpsLongitude));
        exif.add(Exiv2::ExifKey("Exif.GPSInfo.GPSLatitude"), &latitude);
        exif.add(Exiv2::ExifKey("Exif.GPSInfo.GPSLongitude"), &longitude);
    }
    return location;
}

// Whether the image holds exactly what embedMetadata wrote: each value as written, and no other EXIF,
// IPTC, or XMP key and no comment, so nothing from the source, such as an XMP location, can pass.
// For a DNG, kept holds the tags of the DNG as written, by key, with their values: each must still be
// there with its value (the strip layout, which Exiv2 may rewrite, and the XMP packet's own tag
// aside), and orientation is the DNG's rather than 1.
bool holdsExport(const Exiv2::Image &image, const ExportMetadata &metadata, const std::optional<CaptureTime> &time,
                 bool location, const std::map<std::string, std::string> *kept = nullptr, int orientation = 1) {
    const Exiv2::ExifData &exif = image.exifData();
    const Exiv2::XmpData &xmp = image.xmpData();
    if (!image.iptcData().empty() || !image.comment().empty())
        return false;
    QSet<QString> found;
    for (const auto &datum : exif)
        found.insert(QString::fromStdString(datum.key()));
    for (const auto &datum : xmp)
        found.insert(QString::fromStdString(datum.key()));
    found.remove(QStringLiteral("Exif.Image.ExifTag"));
    // A TIFF's own structure is in its first directory, beside the EXIF: it describes the pixels and
    // carries nothing personal, so it is allowed, and must describe 8-bit or 16-bit RGB as encoded. The XMP
    // packet's tag is how a TIFF holds the XMP checked below.
    if (kept) {
        static const std::set<std::string> moved{"Exif.Image.StripOffsets", "Exif.Image.StripByteCounts",
                                                 "Exif.Image.XMLPacket", "Exif.Image.Orientation"};
        for (const auto &[key, value] : *kept) {
            const QString name = QString::fromStdString(key);
            if (name.startsWith(QLatin1String("Xmp."))) {
                found.remove(name);
                const auto datum = xmp.findKey(Exiv2::XmpKey(key));
                if (datum == xmp.end() || datum->toString() != value)
                    return false;
                continue;
            }
            if (key == "Exif.Image.Orientation")
                continue;
            found.remove(name);
            const auto *datum = findExif(exif, key.c_str());
            if (!datum || (!moved.count(key) && datum->toString() != value))
                return false;
        }
    } else if (image.imageType() == Exiv2::ImageType::tiff) {
        static const QSet<QString> layout{
            "Exif.Image.ImageWidth", "Exif.Image.ImageLength", "Exif.Image.BitsPerSample",
            "Exif.Image.Compression", "Exif.Image.PhotometricInterpretation", "Exif.Image.StripOffsets",
            "Exif.Image.SamplesPerPixel", "Exif.Image.RowsPerStrip", "Exif.Image.StripByteCounts",
            "Exif.Image.XResolution", "Exif.Image.YResolution", "Exif.Image.PlanarConfiguration",
            "Exif.Image.ResolutionUnit", "Exif.Image.InterColorProfile", "Exif.Image.XMLPacket",
            "Exif.Image.SampleFormat"};
        const auto value = [&](const char *key) {
            const auto *datum = findExif(exif, key);
            return datum ? QString::fromStdString(datum->toString()) : QString();
        };
        const QString bits = value("Exif.Image.BitsPerSample");
        // Qt states a 16-bit TIFF's samples are unsigned integers; nothing else is allowed.
        const QString sampleFormat = value("Exif.Image.SampleFormat");
        if (!sampleFormat.isEmpty() && sampleFormat != "1" && sampleFormat != "1 1 1")
            return false;
        if ((bits != "8 8 8" && bits != "16 16 16") || value("Exif.Image.SamplesPerPixel") != "3" ||
            value("Exif.Image.PhotometricInterpretation") != "2")
            return false;
        found -= layout;
    }
    if (found != exportKeys(metadata, time, location))
        return false;
    SidecarRead fields;
    readSidecarFields(xmp, fields);
    SourceMetadata source;
    readFields(exif, xmp, source);
    const auto *stored = findExif(exif, "Exif.Image.Orientation");
    if (!stored || stored->toInt64() != orientation)
        return false;
    if (fields.title != metadata.title || fields.caption != metadata.caption ||
        fields.copyright != metadata.copyright || fields.creator != creatorNames(metadata.creator).join("; ") ||
        fields.keywords != metadata.keywords || fields.iptc != metadata.iptc)
        return false;
    QStringList hierarchy;
    if (const auto *datum = findXmp(xmp, hierarchyKey)) {
        const auto *array = dynamic_cast<const Exiv2::XmpArrayValue *>(&datum->value());
        if (!array)
            return false;
        for (size_t i = 0; i < array->count(); ++i)
            hierarchy.append(QString::fromStdString(array->toString(i)));
    }
    if (hierarchy != metadata.hierarchy)
        return false;
    const QString wanted = time ? time->wallClock + (time->fraction.isEmpty() ? QString() : '.' + time->fraction)
                                : QString();
    if (source.capturedAt != wanted || (time && source.utcOffsetMinutes != time->offset))
        return false;
    if (!location)
        return !source.gpsLatitude && !source.gpsLongitude;
    // A ten-thousandth of a second of arc is about 3 mm.
    return source.gpsLatitude && source.gpsLongitude && std::abs(*source.gpsLatitude - *metadata.gpsLatitude) < 1e-6 &&
           std::abs(*source.gpsLongitude - *metadata.gpsLongitude) < 1e-6;
}
}

ExportMetadataBlocks exportMetadataBlocks(const ExportMetadata &metadata) {
    ExportMetadataBlocks result;
    try {
        ensureExiv2Initialized();
        // The XMP is encoded with Exiv2's namespace registry, so it starts from the built-ins.
        std::lock_guard<std::mutex> lock(sidecarMutex);
        Exiv2::XmpProperties::unregisterNs();
        Exiv2::ExifData exif;
        Exiv2::XmpData xmp;
        fillExport(exif, xmp, metadata, captureTime(metadata));
        Exiv2::Blob blob;
        Exiv2::ExifParser::encode(blob, Exiv2::littleEndian, exif);
        std::string packet;
        if (Exiv2::XmpParser::encode(packet, xmp, Exiv2::XmpParser::useCompactFormat) != 0) {
            result.error = QStringLiteral("Could not encode the XMP.");
            return result;
        }
        result.exif = QByteArray(reinterpret_cast<const char *>(blob.data()), qsizetype(blob.size()));
        result.xmp = QByteArray::fromStdString(packet);
        // The Exif always holds the orientation; the XMP is empty when there are no fields to write.
        result.ok = !result.exif.isEmpty();
        if (!result.ok)
            result.error = QStringLiteral("Could not encode the metadata.");
    } catch (const std::exception &error) {
        result = ExportMetadataBlocks{};
        result.error = QStringLiteral("Could not encode the metadata: %1").arg(QString::fromLocal8Bit(error.what()));
    } catch (...) {
        result = ExportMetadataBlocks{};
        result.error = QStringLiteral("Could not encode the metadata.");
    }
    return result;
}

EmbedResult checkExportMetadata(const QByteArray &encoded, const ExportMetadata &metadata) {
    EmbedResult result;
    try {
        ensureExiv2Initialized();
        std::lock_guard<std::mutex> lock(sidecarMutex);
        auto check = Exiv2::ImageFactory::open(reinterpret_cast<const Exiv2::byte *>(encoded.constData()),
                                               size_t(encoded.size()));
        if (!check || check->imageType() != Exiv2::ImageType::bmff) {
            result.error = QStringLiteral("Only an AVIF or JPEG XL export is checked here.");
            return result;
        }
        Exiv2::XmpProperties::unregisterNs();
        check->readMetadata();
        const auto time = captureTime(metadata);
        const bool location = metadata.gpsLatitude && metadata.gpsLongitude &&
                              std::abs(*metadata.gpsLatitude) <= MetadataLimits::maxLatitude &&
                              std::abs(*metadata.gpsLongitude) <= MetadataLimits::maxLongitude;
        if (!holdsExport(*check, metadata, time, location)) {
            result.error = QStringLiteral("The exported file didn't hold the metadata written.");
            return result;
        }
        result.bytes = encoded;
        result.ok = true;
    } catch (const std::exception &error) {
        result = EmbedResult{};
        result.error = QStringLiteral("Could not read the metadata back: %1").arg(QString::fromLocal8Bit(error.what()));
    } catch (...) {
        result = EmbedResult{};
        result.error = QStringLiteral("Could not read the metadata back.");
    }
    return result;
}

EmbedResult embedDngMetadata(const QByteArray &dng, const QString &source,
                             const std::optional<ExportMetadata> &metadata) {
    EmbedResult result;
    try {
        ensureExiv2Initialized();
        auto image = Exiv2::ImageFactory::open(reinterpret_cast<const Exiv2::byte *>(dng.constData()),
                                               size_t(dng.size()));
        if (!image || image->imageType() != Exiv2::ImageType::tiff) {
            result.error = QStringLiteral("Only a DNG can hold this metadata.");
            return result;
        }
        std::lock_guard<std::mutex> lock(sidecarMutex);
        // LibRaw can decode some sources that Exiv2 cannot read.
        Exiv2::Image::UniquePtr raw;
        attempt([&] {
            auto sourceImage = Exiv2::ImageFactory::open(QFile::encodeName(source).toStdString());
            if (sourceImage) {
                sourceImage->readMetadata();
                raw = std::move(sourceImage);
            }
        });
        Exiv2::XmpProperties::unregisterNs();
        image->readMetadata();
        const auto *version = findExif(image->exifData(), "Exif.Image.DNGVersion");
        const auto *orientation = findExif(image->exifData(), "Exif.Image.Orientation");
        if (!version || !orientation || !image->iptcData().empty() || !image->comment().empty()) {
            result.error = QStringLiteral("The DNG couldn't be read for its metadata.");
            return result;
        }
        const int turned = int(orientation->toInt64());
        if (!raw && !metadata) {
            result.ok = true;
            result.bytes = dng;
            return result;
        }
        if (raw) {
            // Keep the source's typed values, including unnormalized camera names and exact fractions.
            // Never transplant maker notes, offsets, or the source's image layout.
            for (const char *key : {"Exif.Image.Make", "Exif.Image.Model", "Exif.Photo.ISOSpeedRatings",
                                    "Exif.Photo.FNumber", "Exif.Photo.ExposureTime", "Exif.Photo.FocalLength"}) {
                if (const auto *datum = findExif(raw->exifData(), key))
                    image->exifData()[key] = datum->value();
            }
            const QString lens = lensText(raw->exifData());
            if (!lens.isEmpty())
                image->exifData()["Exif.Photo.LensModel"] = lens.toStdString();
        }

        std::map<std::string, std::string> kept;
        for (const auto &datum : image->exifData())
            kept[datum.key()] = datum.toString();
        for (const auto &datum : image->xmpData())
            kept[datum.key()] = datum.toString();
        const ExportMetadata empty;
        const auto &fields = metadata ? *metadata : empty;
        const auto time = captureTime(fields);
        bool location = false;
        if (metadata) {
            location = fillExport(image->exifData(), image->xmpData(), fields, time);
            // fillExport states orientation 1 for rendered pixels; retain the DNG's own orientation.
            image->exifData()["Exif.Image.Orientation"] = uint16_t(turned);
        } else {
            // Preserve the original DNG XMP packet and its recorded adjustments when metadata is off.
            image->writeXmpFromPacket(true);
        }
        image->writeMetadata();
        auto &io = image->io();
        io.seek(0, Exiv2::BasicIo::beg);
        const Exiv2::DataBuf buffer = io.read(io.size());
        const QByteArray bytes(reinterpret_cast<const char *>(buffer.c_data()), qsizetype(buffer.size()));
        auto check = Exiv2::ImageFactory::open(reinterpret_cast<const Exiv2::byte *>(bytes.constData()),
                                               size_t(bytes.size()));
        Exiv2::XmpProperties::unregisterNs();
        check->readMetadata();
        if (!holdsExport(*check, fields, time, location, &kept, turned)) {
            result.error = QStringLiteral("The exported file didn't hold the metadata written.");
            return result;
        }
        result.bytes = bytes;
        result.ok = true;
    } catch (const std::exception &error) {
        result = EmbedResult{};
        result.error = QStringLiteral("Could not add the metadata: %1").arg(QString::fromLocal8Bit(error.what()));
    } catch (...) {
        result = EmbedResult{};
        result.error = QStringLiteral("Could not add the metadata.");
    }
    return result;
}

EmbedResult embedMetadata(const QByteArray &encoded, const ExportMetadata &metadata) {
    EmbedResult result;
    try {
        ensureExiv2Initialized();
        auto image = Exiv2::ImageFactory::open(reinterpret_cast<const Exiv2::byte *>(encoded.constData()),
                                               size_t(encoded.size()));
        if (!image || (image->imageType() != Exiv2::ImageType::jpeg && image->imageType() != Exiv2::ImageType::png &&
                       image->imageType() != Exiv2::ImageType::tiff)) {
            result.error = QStringLiteral("Only a JPEG, PNG, or TIFF export can hold metadata.");
            return result;
        }
        // The XMP is encoded with Exiv2's namespace registry, so it starts from the built-ins.
        std::lock_guard<std::mutex> lock(sidecarMutex);
        Exiv2::XmpProperties::unregisterNs();
        // Read so the encoder's color profile is kept, then drop every other piece of metadata: the
        // export holds only what is written below, never anything the source carried.
        image->readMetadata();
        const auto clearAll = [&] {
            image->clearExifData();
            image->clearIptcData();
            image->clearXmpPacket();
            image->clearXmpData();
            image->clearComment();
        };
        clearAll();
        // Exiv2 reads and drops one JPEG comment segment per write, and a JPEG can hold several
        // (Qt writes one per text key), so drop them until none is left. One left over fails the
        // read-back below.
        for (int pass = 0; pass < 64; ++pass) {
            image->writeMetadata();
            image->readMetadata();
            if (image->comment().empty())
                break;
            clearAll();
        }
        clearAll();
        const auto time = captureTime(metadata);
        const bool location = fillExport(image->exifData(), image->xmpData(), metadata, time);
        image->writeMetadata();
        auto &io = image->io();
        io.seek(0, Exiv2::BasicIo::beg);
        const Exiv2::DataBuf buffer = io.read(io.size());
        const QByteArray bytes(reinterpret_cast<const char *>(buffer.c_data()), qsizetype(buffer.size()));
        // Read the new file back, so an export never claims metadata it doesn't hold.
        auto check = Exiv2::ImageFactory::open(reinterpret_cast<const Exiv2::byte *>(bytes.constData()),
                                               size_t(bytes.size()));
        Exiv2::XmpProperties::unregisterNs();
        check->readMetadata();
        if (!holdsExport(*check, metadata, time, location)) {
            result.error = QStringLiteral("The exported file didn't hold the metadata written.");
            return result;
        }
        result.bytes = bytes;
        result.ok = true;
    } catch (const std::exception &error) {
        result = EmbedResult{};
        result.error = QStringLiteral("Could not add the metadata: %1").arg(QString::fromLocal8Bit(error.what()));
    } catch (...) {
        result = EmbedResult{};
        result.error = QStringLiteral("Could not add the metadata.");
    }
    return result;
}
