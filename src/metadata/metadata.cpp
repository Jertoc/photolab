#include "metadata/metadata.h"
#include "metadata/limits.h"

#include <exiv2/exiv2.hpp>

#include <QDate>
#include <QFile>
#include <QFileInfo>
#include <QTime>

#include <cmath>
#include <mutex>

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
