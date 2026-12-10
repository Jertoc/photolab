#include "metadata_fixtures.h"

#include "metadata/metadata.h"

#include <QColor>
#include <QFile>
#include <QImage>

#include <exiv2/exiv2.hpp>

namespace photolab_test {

QString writeStampedPhoto(const QString &path, const QList<MetadataValue> &values) {
    QImage pixels(32, 24, QImage::Format_RGB32);
    pixels.fill(QColor(90, 140, 200));
    if (!pixels.save(path))
        return "Qt could not write " + path;
    try {
        ensureExiv2Initialized();
        auto image = Exiv2::ImageFactory::open(std::string(QFile::encodeName(path).constData()));
        if (!image)
            return "Exiv2 could not open " + path;
        image->readMetadata();
        Exiv2::ExifData exif = image->exifData();
        Exiv2::XmpData xmp = image->xmpData();
        for (const auto &entry : values) {
            const std::string key = entry.key.toStdString(), text = entry.value.toStdString();
            if (entry.key.startsWith("Xmp.")) {
                if (xmp[key].setValue(text) != 0)
                    return "Exiv2 rejected " + entry.key + " = " + entry.value;
            } else if (entry.type.isEmpty()) {
                if (exif[key].setValue(text) != 0)
                    return "Exiv2 rejected " + entry.key + " = " + entry.value;
            } else {
                const auto type = Exiv2::TypeInfo::typeId(entry.type.toStdString());
                auto value = Exiv2::Value::create(type);
                if (type == Exiv2::invalidTypeId || !value || value->read(text) != 0)
                    return "Exiv2 rejected " + entry.key + " = " + entry.value + " as " + entry.type;
                exif.add(Exiv2::ExifKey(key), value.get());
            }
        }
        image->setExifData(exif);
        image->setXmpData(xmp);
        image->writeMetadata();
    } catch (const std::exception &error) {
        return QString("Exiv2 could not stamp %1: %2").arg(path, QString::fromLocal8Bit(error.what()));
    }
    return {};
}

QString writeSidecar(const QString &path, const QList<MetadataValue> &values) {
    try {
        ensureExiv2Initialized();
        Exiv2::XmpData xmp;
        for (const auto &entry : values) {
            if (!entry.key.startsWith("Xmp."))
                return "Not an XMP key: " + entry.key;
            if (xmp[entry.key.toStdString()].setValue(entry.value.toStdString()) != 0)
                return "Exiv2 rejected " + entry.key + " = " + entry.value;
        }
        std::string packet;
        if (Exiv2::XmpParser::encode(packet, xmp) != 0)
            return "Exiv2 could not encode the sidecar " + path;
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate) ||
            file.write(packet.data(), qint64(packet.size())) != qint64(packet.size()))
            return "Could not write " + path;
    } catch (const std::exception &error) {
        return QString("Exiv2 could not encode %1: %2").arg(path, QString::fromLocal8Bit(error.what()));
    }
    return {};
}

QList<MetadataValue> completeMetadata() {
    return {
        {"Exif.Image.Make", "Photo Lab Test"},
        {"Exif.Image.Model", "Fixture One"},
        {"Exif.Photo.LensModel", "Test Lens 35mm F1.4"},
        {"Exif.Photo.DateTimeOriginal", "2024:06:15 14:30:45"},
        {"Exif.Photo.OffsetTimeOriginal", "-03:00"},
        {"Exif.Photo.FocalLength", "35/1"},
        {"Exif.Photo.FNumber", "14/10"},
        {"Exif.Photo.ExposureTime", "1/250"},
        {"Exif.Photo.ISOSpeedRatings", "400"},
        {"Exif.GPSInfo.GPSLatitudeRef", "S"},
        {"Exif.GPSInfo.GPSLatitude", "33/1 52/1 4800/100"},
        {"Exif.GPSInfo.GPSLongitudeRef", "W"},
        {"Exif.GPSInfo.GPSLongitude", "151/1 12/1 3600/100"},
    };
}

} // namespace photolab_test
