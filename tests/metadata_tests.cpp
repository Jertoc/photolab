// The Exiv2 metadata library.
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <sys/stat.h>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QtConcurrent>
#include <QtTest>
#include <exiv2/exiv2.hpp>
#include <cmath>
#include <numeric>
#include <vector>
#include "metadata/limits.h"
#include "metadata/metadata.h"
#include "metadata_fixtures.h"

using namespace photolab_test;

namespace {
bool near(const std::optional<double> &value, double expected) {
    return value && std::abs(*value - expected) < 1e-6;
}

QString text(const std::optional<int> &value) { return value ? QString::number(*value) : QString("unset"); }

// A distinct value for every IPTC field (issue #235), with a second line in the multiline ones.
IptcValues sampleIptc() {
    IptcValues values;
    for (int field = 0; field < iptc::FieldCount; ++field) {
        values[field] = QString("%1 välue").arg(QLatin1String(iptc::fields[field].key));
        if (iptc::fields[field].multiline)
            values[field] += "\nsecond line";
    }
    return values;
}

// The prefix packet declares for uri, or empty.
QString prefixFor(const QByteArray &packet, const QString &uri) {
    const auto match = QRegularExpression("xmlns:([A-Za-z0-9_-]+)=\"" + QRegularExpression::escape(uri) + "\"")
                           .match(QString::fromUtf8(packet));
    return match.hasMatch() ? match.captured(1) : QString();
}

// The XMP packet embedded in a JPEG's bytes, or empty.
QByteArray xmpPacket(const QByteArray &bytes) {
    const qsizetype start = bytes.indexOf("<x:xmpmeta");
    const qsizetype end = bytes.indexOf("</x:xmpmeta>", start);
    return start < 0 || end < 0 ? QByteArray() : bytes.mid(start, end + 12 - start);
}

QString describe(const SourceMetadata &metadata) {
    const auto number = [](const std::optional<double> &value) {
        return value ? QString::number(*value, 'g', 10) : QString("unset");
    };
    return QString("readOk=%1 error=%2 capturedAt=%3 offset=%4 make=%5 model=%6 lens=%7 focal=%8 f=%9 "
                   "exposure=%10 iso=%11 lat=%12 lon=%13")
        .arg(QString(metadata.readOk ? "true" : "false"))
        .arg(metadata.error, metadata.capturedAt,
             text(metadata.utcOffsetMinutes),
             metadata.make, metadata.model, metadata.lens, number(metadata.focalLengthMm), number(metadata.fNumber))
        .arg(number(metadata.exposureSeconds), text(metadata.iso),
             number(metadata.gpsLatitude), number(metadata.gpsLongitude));
}
}

#define STAMP(path, values)                                                                                            \
    do {                                                                                                               \
        const QString problem = writeStampedPhoto(path, values);                                                       \
        QVERIFY2(problem.isEmpty(), qPrintable(problem));                                                              \
    } while (false)

class MetadataTests : public QObject {
    Q_OBJECT

private slots:
    void reportsExiv2Version() {
        const QString version = exiv2Version();
        const auto match = QRegularExpression("^(\\d+)\\.(\\d+)\\.\\d+").match(version);
        QVERIFY2(match.hasMatch(), qPrintable(version));
        const int major = match.captured(1).toInt(), minor = match.captured(2).toInt();
        QVERIFY2(major > 0 || minor >= 28, qPrintable(version));
    }

    void initializesOnceFromManyThreads() {
        // Initialization is idempotent and safe to race from worker threads.
        std::vector<int> jobs(32);
        std::iota(jobs.begin(), jobs.end(), 0);
        const QList<QString> versions = QtConcurrent::blockingMapped<QList<QString>>(jobs, [](int) {
            ensureExiv2Initialized();
            ensureExiv2Initialized();
            return exiv2Version();
        });
        QCOMPARE(versions.size(), 32);
        for (const auto &version : versions)
            QCOMPARE(version, exiv2Version());
    }

    void readsCompleteExifWithOffsetAndLocation() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("complete.jpg");
        STAMP(path, completeMetadata());
        const auto metadata = readSourceMetadata(path);
        QVERIFY2(metadata.readOk, qPrintable(describe(metadata)));
        QVERIFY(metadata.error.isEmpty());
        QCOMPARE(metadata.capturedAt, QString("2024-06-15T14:30:45"));
        QCOMPARE(text(metadata.utcOffsetMinutes), QString::number(-180));
        QCOMPARE(metadata.make, QString("Photo Lab Test"));
        QCOMPARE(metadata.model, QString("Fixture One"));
        QCOMPARE(metadata.lens, QString("Test Lens 35mm F1.4"));
        QVERIFY2(near(metadata.focalLengthMm, 35), qPrintable(describe(metadata)));
        QVERIFY2(near(metadata.fNumber, 1.4), qPrintable(describe(metadata)));
        QVERIFY2(near(metadata.exposureSeconds, 0.004), qPrintable(describe(metadata)));
        QCOMPARE(text(metadata.iso), QString::number(400));
        QCOMPARE(text(metadata.focalLength35mm), QString::number(56));
        // South and west are negative.
        QVERIFY2(near(metadata.gpsLatitude, -33.88), qPrintable(describe(metadata)));
        QVERIFY2(near(metadata.gpsLongitude, -151.21), qPrintable(describe(metadata)));
    }

    void leavesAnUnstatedOffsetUnset() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("no-offset.jpg");
        STAMP(path, (QList<MetadataValue>{{"Exif.Photo.DateTimeOriginal", "2021:02:03 04:05:06"}}));
        const auto metadata = readSourceMetadata(path);
        QVERIFY2(metadata.readOk, qPrintable(describe(metadata)));
        QCOMPARE(metadata.capturedAt, QString("2021-02-03T04:05:06"));
        QVERIFY2(!metadata.utcOffsetMinutes, qPrintable(describe(metadata)));
        QVERIFY(metadata.make.isEmpty() && metadata.model.isEmpty() && metadata.lens.isEmpty());
        QVERIFY(!metadata.focalLengthMm && !metadata.fNumber && !metadata.exposureSeconds && !metadata.iso);
        QVERIFY(!metadata.focalLength35mm);
        QVERIFY(!metadata.gpsLatitude && !metadata.gpsLongitude);
        // EXIF's 0 for an unknown 35 mm equivalent is unknown.
        const QString unknown = dir.filePath("unknown-35mm.jpg");
        STAMP(unknown, (QList<MetadataValue>{{"Exif.Photo.FocalLengthIn35mmFilm", "0"}}));
        QVERIFY(!readSourceMetadata(unknown).focalLength35mm);
    }

    void addsSubsecondsToTheCaptureTime() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("subseconds.jpg");
        STAMP(path, (QList<MetadataValue>{{"Exif.Photo.DateTimeOriginal", "2023:01:02 03:04:05"},
                                          {"Exif.Photo.SubSecTimeOriginal", "042"},
                                          {"Exif.Photo.OffsetTimeOriginal", "+05:30"}}));
        const auto metadata = readSourceMetadata(path);
        QVERIFY2(metadata.readOk, qPrintable(describe(metadata)));
        QCOMPARE(metadata.capturedAt, QString("2023-01-02T03:04:05.042"));
        QCOMPARE(text(metadata.utcOffsetMinutes), QString::number(330));
    }

    void dropsMalformedValuesButKeepsTheRest() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("malformed.jpg");
        STAMP(path, (QList<MetadataValue>{
                        {"Exif.Image.Make", "Valid Make"},
                        {"Exif.Photo.DateTimeOriginal", "2024:13:45 25:61:00"},
                        {"Exif.Photo.OffsetTimeOriginal", "+99:00"},
                        {"Exif.Photo.FocalLength", "50/0"},
                        {"Exif.Photo.FNumber", "f/2.8", "Ascii"},
                        {"Exif.Photo.ExposureTime", "-1/100", "SRational"},
                        {"Exif.Photo.ISOSpeedRatings", "fast", "Ascii"},
                        {"Exif.GPSInfo.GPSLatitudeRef", "N"},
                        {"Exif.GPSInfo.GPSLatitude", "10/1 0/0 0/1"},
                        {"Exif.GPSInfo.GPSLongitudeRef", "E"},
                        {"Exif.GPSInfo.GPSLongitude", "20/1 0/1 0/1"},
                    }));
        const auto metadata = readSourceMetadata(path);
        QVERIFY2(metadata.readOk, qPrintable(describe(metadata)));
        QVERIFY(metadata.error.isEmpty());
        QCOMPARE(metadata.make, QString("Valid Make"));
        QVERIFY2(metadata.capturedAt.isEmpty() && !metadata.utcOffsetMinutes, qPrintable(describe(metadata)));
        QVERIFY2(!metadata.focalLengthMm && !metadata.fNumber && !metadata.exposureSeconds && !metadata.iso,
                 qPrintable(describe(metadata)));
        // A valid longitude alone is no location.
        QVERIFY2(!metadata.gpsLatitude && !metadata.gpsLongitude, qPrintable(describe(metadata)));

        // A zero denominator anywhere in a coordinate, and a missing reference, both drop the location.
        const QString noReference = dir.filePath("no-reference.jpg");
        STAMP(noReference, (QList<MetadataValue>{{"Exif.GPSInfo.GPSLatitude", "10/1 0/1 0/1"},
                                                 {"Exif.GPSInfo.GPSLongitudeRef", "E"},
                                                 {"Exif.GPSInfo.GPSLongitude", "20/1 0/1 0/1"},
                                                 {"Exif.Photo.ExposureTime", "1/0"}}));
        const auto unreferenced = readSourceMetadata(noReference);
        QVERIFY2(unreferenced.readOk, qPrintable(describe(unreferenced)));
        QVERIFY2(!unreferenced.gpsLatitude && !unreferenced.gpsLongitude && !unreferenced.exposureSeconds,
                 qPrintable(describe(unreferenced)));
    }

    void readsAnXmpOnlyDateWithItsOffset() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("xmp-only.jpg");
        STAMP(path, (QList<MetadataValue>{{"Xmp.photoshop.DateCreated", "2022-08-09T10:11:12+02:00"}}));
        const auto metadata = readSourceMetadata(path);
        QVERIFY2(metadata.readOk, qPrintable(describe(metadata)));
        QCOMPARE(metadata.capturedAt, QString("2022-08-09T10:11:12"));
        QCOMPARE(text(metadata.utcOffsetMinutes), QString::number(120));

        // An EXIF date without an offset takes it from an XMP date naming the same moment...
        const QString matching = dir.filePath("xmp-offset.jpg");
        STAMP(matching, (QList<MetadataValue>{{"Exif.Photo.DateTimeOriginal", "2022:08:09 10:11:12"},
                                              {"Xmp.xmp.CreateDate", "2022-08-09T10:11:12-07:00"}}));
        const auto borrowed = readSourceMetadata(matching);
        QVERIFY2(borrowed.readOk, qPrintable(describe(borrowed)));
        QCOMPARE(borrowed.capturedAt, QString("2022-08-09T10:11:12"));
        QCOMPARE(text(borrowed.utcOffsetMinutes), QString::number(-420));

        // ...but never from one for another moment.
        const QString other = dir.filePath("xmp-other.jpg");
        STAMP(other, (QList<MetadataValue>{{"Exif.Photo.DateTimeOriginal", "2022:08:09 10:11:12"},
                                           {"Xmp.xmp.CreateDate", "2022-08-09T18:00:00Z"}}));
        const auto unrelated = readSourceMetadata(other);
        QVERIFY2(unrelated.readOk, qPrintable(describe(unrelated)));
        QCOMPARE(unrelated.capturedAt, QString("2022-08-09T10:11:12"));
        QVERIFY2(!unrelated.utcOffsetMinutes, qPrintable(describe(unrelated)));
    }

    void readsMetadataFromAPng() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("stamped.png");
        STAMP(path, (QList<MetadataValue>{{"Exif.Image.Make", "PNG Maker"},
                                          {"Exif.Photo.DateTimeOriginal", "2020:05:06 07:08:09"},
                                          {"Exif.Photo.OffsetTimeOriginal", "+00:00"},
                                          {"Exif.Photo.FNumber", "8/1"}}));
        const auto metadata = readSourceMetadata(path);
        QVERIFY2(metadata.readOk, qPrintable(describe(metadata)));
        QCOMPARE(metadata.make, QString("PNG Maker"));
        QCOMPARE(metadata.capturedAt, QString("2020-05-06T07:08:09"));
        QCOMPARE(text(metadata.utcOffsetMinutes), QString::number(0));
        QVERIFY2(near(metadata.fNumber, 8), qPrintable(describe(metadata)));
    }

    void handlesPlaceholderAndPaddedValues() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        // Cameras without a clock write an all-zero date. It is no capture time, so its
        // offset is dropped with it, while the other fields still read.
        const QString zero = dir.filePath("zero-date.jpg");
        STAMP(zero, (QList<MetadataValue>{{"Exif.Photo.DateTimeOriginal", "0000:00:00 00:00:00"},
                                          {"Exif.Photo.OffsetTimeOriginal", "+02:00"},
                                          {"Exif.Image.Make", "Clockless"}}));
        const auto zeroDate = readSourceMetadata(zero);
        QVERIFY2(zeroDate.readOk, qPrintable(describe(zeroDate)));
        QVERIFY2(zeroDate.capturedAt.isEmpty() && !zeroDate.utcOffsetMinutes, qPrintable(describe(zeroDate)));
        QCOMPARE(zeroDate.make, QString("Clockless"));

        // Fixed-width ASCII fields padded with NULs or spaces read as their text alone.
        const QString nul(QChar(0));
        const QString padded = dir.filePath("padded.jpg");
        STAMP(padded, (QList<MetadataValue>{{"Exif.Image.Make", "Canon" + nul + nul + nul},
                                            {"Exif.Image.Model", "  EOS R5   "},
                                            {"Exif.Photo.LensModel", "RF 50mm   " + nul + nul},
                                            {"Exif.Photo.DateTimeOriginal", "2021:02:03 04:05:06" + nul}}));
        const auto paddedValues = readSourceMetadata(padded);
        QVERIFY2(paddedValues.readOk, qPrintable(describe(paddedValues)));
        QCOMPARE(paddedValues.make, QString("Canon"));
        QCOMPARE(paddedValues.model, QString("EOS R5"));
        QCOMPARE(paddedValues.lens, QString("RF 50mm"));
        QCOMPARE(paddedValues.capturedAt, QString("2021-02-03T04:05:06"));

        // An offset without its colon isn't EXIF's "+hh:mm", so it stays unset rather than guessed.
        const QString compact = dir.filePath("compact-offset.jpg");
        STAMP(compact, (QList<MetadataValue>{{"Exif.Photo.DateTimeOriginal", "2023:01:02 03:04:05"},
                                             {"Exif.Photo.OffsetTimeOriginal", "+0530"}}));
        const auto compactOffset = readSourceMetadata(compact);
        QVERIFY2(compactOffset.readOk, qPrintable(describe(compactOffset)));
        QCOMPARE(compactOffset.capturedAt, QString("2023-01-02T03:04:05"));
        QVERIFY2(!compactOffset.utcOffsetMinutes, qPrintable(describe(compactOffset)));

        // A latitude past the pole is no location, even beside a valid longitude; the pole itself is.
        const QString beyond = dir.filePath("beyond-pole.jpg");
        STAMP(beyond, (QList<MetadataValue>{{"Exif.GPSInfo.GPSLatitudeRef", "N"},
                                            {"Exif.GPSInfo.GPSLatitude", "91/1 0/1 0/1"},
                                            {"Exif.GPSInfo.GPSLongitudeRef", "E"},
                                            {"Exif.GPSInfo.GPSLongitude", "20/1 0/1 0/1"}}));
        const auto beyondPole = readSourceMetadata(beyond);
        QVERIFY2(beyondPole.readOk, qPrintable(describe(beyondPole)));
        QVERIFY2(!beyondPole.gpsLatitude && !beyondPole.gpsLongitude, qPrintable(describe(beyondPole)));
        const QString pole = dir.filePath("pole.jpg");
        STAMP(pole, (QList<MetadataValue>{{"Exif.GPSInfo.GPSLatitudeRef", "N"},
                                          {"Exif.GPSInfo.GPSLatitude", "90/1 0/1 0/1"},
                                          {"Exif.GPSInfo.GPSLongitudeRef", "E"},
                                          {"Exif.GPSInfo.GPSLongitude", "20/1 0/1 0/1"}}));
        const auto atPole = readSourceMetadata(pole);
        QVERIFY2(near(atPole.gpsLatitude, 90) && near(atPole.gpsLongitude, 20), qPrintable(describe(atPole)));
    }

    void treatsValuesBeyondTheSharedLimitsAsMissing() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        // Corrupt or placeholder values past metadata/limits.h read as missing, so the
        // catalog, which applies the same limits, accepts whatever the reader returns.
        const QString beyond = dir.filePath("beyond.jpg");
        STAMP(beyond, (QList<MetadataValue>{{"Exif.Image.Make", "Kept"},
                                            {"Exif.Photo.DateTimeOriginal", "2024:01:01 00:00:00"},
                                            {"Exif.Photo.OffsetTimeOriginal", "+14:59"},
                                            {"Exif.Photo.FNumber", "65535/1"},
                                            {"Exif.Photo.FocalLength", "20000/1"},
                                            {"Exif.Photo.ExposureTime", "2000000/1"}}));
        const auto out = readSourceMetadata(beyond);
        QVERIFY2(out.readOk, qPrintable(describe(out)));
        QCOMPARE(out.make, QString("Kept"));
        QCOMPARE(out.capturedAt, QString("2024-01-01T00:00:00"));
        QVERIFY2(!out.utcOffsetMinutes && !out.fNumber && !out.focalLengthMm && !out.exposureSeconds,
                 qPrintable(describe(out)));

        // The limits themselves are kept.
        const QString edge = dir.filePath("edge.jpg");
        STAMP(edge, (QList<MetadataValue>{{"Exif.Photo.DateTimeOriginal", "2024:01:01 00:00:00"},
                                          {"Exif.Photo.OffsetTimeOriginal", "-14:00"},
                                          {"Exif.Photo.FNumber", "1000/1"},
                                          {"Exif.Photo.FocalLength", "10000/1"},
                                          {"Exif.Photo.ExposureTime", "1000000/1"}}));
        const auto in = readSourceMetadata(edge);
        QVERIFY2(in.readOk, qPrintable(describe(in)));
        QCOMPARE(text(in.utcOffsetMinutes), QString::number(-MetadataLimits::maxUtcOffsetMinutes));
        QVERIFY2(near(in.fNumber, MetadataLimits::maxFNumber) && near(in.focalLengthMm, MetadataLimits::maxFocalLengthMm) &&
                     near(in.exposureSeconds, MetadataLimits::maxExposureSeconds),
                 qPrintable(describe(in)));
    }

    void reportsUnreadableFilesWithoutThrowing() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString complete = dir.filePath("complete.jpg");
        STAMP(complete, completeMetadata());
        QFile source(complete);
        QVERIFY(source.open(QIODevice::ReadOnly));
        const QByteArray bytes = source.readAll();

        // Cut the file at points throughout its EXIF segment. Whatever Exiv2 makes of each
        // cut, reading returns without crashing, and every field it reports is either unset
        // or exactly the stamped value: nothing garbled from a half-read entry.
        const auto exif = bytes.indexOf(QByteArray("Exif\0\0", 6));
        QVERIFY2(exif >= 4 && quint8(bytes[exif - 4]) == 0xFF && quint8(bytes[exif - 3]) == 0xE1,
                 "the stamped JPEG has no EXIF APP1 segment");
        const int segmentLength = (quint8(bytes[exif - 2]) << 8) | quint8(bytes[exif - 1]);
        const qsizetype segmentEnd = exif - 2 + segmentLength;
        QVERIFY(segmentEnd <= bytes.size() && segmentLength > 64);
        const auto stamped = readSourceMetadata(complete);
        QVERIFY(stamped.readOk && !stamped.make.isEmpty() && stamped.gpsLatitude);
        const QString truncated = dir.filePath("truncated.jpg");
        int cuts = 0;
        for (qsizetype length = exif + 6; length < segmentEnd; length += qMax<qsizetype>(1, segmentLength / 24)) {
            QFile cut(truncated);
            QVERIFY(cut.open(QIODevice::WriteOnly | QIODevice::Truncate) && cut.write(bytes.left(length)) == length);
            cut.close();
            const auto partial = readSourceMetadata(truncated);
            const QString context = QString("cut at %1 of %2: %3").arg(length).arg(bytes.size()).arg(describe(partial));
            QVERIFY2(partial.readOk || !partial.error.isEmpty(), qPrintable(context));
            const auto sameOrEmpty = [](const QString &value, const QString &expected) {
                return value.isEmpty() || value == expected;
            };
            const auto sameOrUnset = [](const auto &value, const auto &expected) { return !value || value == expected; };
            QVERIFY2(sameOrEmpty(partial.capturedAt, stamped.capturedAt) && sameOrEmpty(partial.make, stamped.make) &&
                         sameOrEmpty(partial.model, stamped.model) && sameOrEmpty(partial.lens, stamped.lens),
                     qPrintable(context));
            QVERIFY2(sameOrUnset(partial.utcOffsetMinutes, stamped.utcOffsetMinutes) &&
                         sameOrUnset(partial.focalLengthMm, stamped.focalLengthMm) &&
                         sameOrUnset(partial.fNumber, stamped.fNumber) &&
                         sameOrUnset(partial.exposureSeconds, stamped.exposureSeconds) &&
                         sameOrUnset(partial.iso, stamped.iso) &&
                         sameOrUnset(partial.gpsLatitude, stamped.gpsLatitude) &&
                         sameOrUnset(partial.gpsLongitude, stamped.gpsLongitude),
                     qPrintable(context));
            // The location stays a pair even when only part of the GPS directory survives.
            QVERIFY2(partial.gpsLatitude.has_value() == partial.gpsLongitude.has_value(), qPrintable(context));
            ++cuts;
        }
        QVERIFY(cuts >= 20);

        const QString garbage = dir.filePath("garbage.jpg");
        QFile noise(garbage);
        const QByteArray noiseBytes = QByteArray("this is not a photo ").repeated(50);
        QVERIFY(noise.open(QIODevice::WriteOnly) && noise.write(noiseBytes) == noiseBytes.size());
        noise.close();
        const auto unreadable = readSourceMetadata(garbage);
        QVERIFY2(!unreadable.readOk && !unreadable.error.isEmpty(), qPrintable(describe(unreadable)));
        QVERIFY(unreadable.capturedAt.isEmpty() && unreadable.make.isEmpty());

        const auto missing = readSourceMetadata(dir.filePath("does-not-exist.jpg"));
        QVERIFY(!missing.readOk);
        QVERIFY(!missing.error.isEmpty());
        QVERIFY(missing.capturedAt.isEmpty());
    }

    void readsManyFilesInParallel() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        std::vector<int> jobs(16);
        std::iota(jobs.begin(), jobs.end(), 0);
        QStringList paths;
        for (int i : jobs) {
            // Half carry XMP too, so the shared XMP toolkit is exercised concurrently.
            const QString path = dir.filePath(QString("parallel-%1.%2").arg(i).arg(QString(i % 4 == 3 ? "png" : "jpg")));
            QList<MetadataValue> values{{"Exif.Image.Model", QString("Camera %1").arg(i)},
                                        {"Exif.Photo.DateTimeOriginal", QString("2024:01:01 12:00:%1").arg(i, 2, 10, QChar('0'))},
                                        {"Exif.Photo.ISOSpeedRatings", QString::number(100 + i)}};
            if (i % 2)
                values.append(MetadataValue{"Xmp.xmp.CreateDate", QString("2024-01-01T12:00:%1+01:00").arg(i, 2, 10, QChar('0'))});
            STAMP(path, values);
            paths << path;
        }
        const QList<SourceMetadata> results =
            QtConcurrent::blockingMapped<QList<SourceMetadata>>(paths, [](const QString &path) {
                return readSourceMetadata(path);
            });
        QCOMPARE(results.size(), 16);
        for (int i : jobs) {
            const auto &metadata = results[i];
            QVERIFY2(metadata.readOk, qPrintable(describe(metadata)));
            QCOMPARE(metadata.model, QString("Camera %1").arg(i));
            QCOMPARE(metadata.capturedAt, QString("2024-01-01T12:00:%1").arg(i, 2, 10, QChar('0')));
            QCOMPARE(text(metadata.iso), QString::number(100 + i));
            QCOMPARE(text(metadata.utcOffsetMinutes), QString(i % 2 ? "60" : "unset"));
        }
    }

    void readsEverySidecarField() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("IMG_0001.xmp");
        const QString problem = writeSidecar(path, {
            {"Xmp.dc.title", "lang=x-default  Harbour at dawn "},
            {"Xmp.dc.description", "lang=x-default First line\nSecond line"},
            {"Xmp.dc.creator", "Ada"},
            {"Xmp.dc.creator", "Grace"},
            {"Xmp.dc.rights", "lang=x-default © 2024 Ada"},
            {"Xmp.dc.subject", "Beach"},
            {"Xmp.dc.subject", " Harbour "},
            {"Xmp.exif.DateTimeOriginal", "2024-06-15T14:30:45.12+02:00"},
            {"Xmp.xmp.Rating", "4"},
        });
        QVERIFY2(problem.isEmpty(), qPrintable(problem));
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray bytes = file.readAll();
        const QDateTime modified = QFileInfo(path).lastModified();

        const auto sidecar = readSidecar(path);
        QVERIFY2(sidecar.readOk, qPrintable(sidecar.error));
        QCOMPARE(sidecar.title, QString("Harbour at dawn"));
        QCOMPARE(sidecar.caption, QString("First line\nSecond line"));
        QCOMPARE(sidecar.creator, QString("Ada; Grace"));
        QCOMPARE(sidecar.copyright, QString("© 2024 Ada"));
        QCOMPARE(sidecar.keywords, (QStringList{"Beach", "Harbour"}));
        QCOMPARE(sidecar.capturedAt, QString("2024-06-15T14:30:45.12"));
        QCOMPARE(text(sidecar.utcOffsetMinutes), QString("120"));
        QCOMPARE(text(sidecar.rating), QString("4"));
        // The stamp describes the exact bytes read.
        QCOMPARE(sidecar.sha256, QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex()));
        QCOMPARE(sidecar.size, std::optional<qint64>(bytes.size()));
        struct stat status {};
        QCOMPARE(::stat(QFile::encodeName(path).constData(), &status), 0);
        QCOMPARE(sidecar.mtimeNs,
                 std::optional<qint64>(qint64(status.st_mtim.tv_sec) * 1000000000 + status.st_mtim.tv_nsec));
        // Reading leaves the file as it was.
        QVERIFY(file.seek(0));
        QCOMPARE(file.readAll(), bytes);
        QCOMPARE(QFileInfo(path).lastModified(), modified);
    }

    void readsSidecarDatesInOrderWithOffsetsOnlyWhenStated() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("dates.xmp");
        // No exif:DateTimeOriginal: photoshop:DateCreated comes before xmp:CreateDate, and has no offset.
        QString problem = writeSidecar(path, {{"Xmp.xmp.CreateDate", "2020-01-01T10:00:00+05:00"},
                                              {"Xmp.photoshop.DateCreated", "2024-06-15T14:30:45"}});
        QVERIFY2(problem.isEmpty(), qPrintable(problem));
        auto sidecar = readSidecar(path);
        QVERIFY2(sidecar.readOk, qPrintable(sidecar.error));
        QCOMPARE(sidecar.capturedAt, QString("2024-06-15T14:30:45"));
        QCOMPARE(text(sidecar.utcOffsetMinutes), QString("unset"));
        problem = writeSidecar(path, {{"Xmp.xmp.CreateDate", "2020-01-01T10:00:00Z"}, {"Xmp.xmp.Rating", "9"}});
        QVERIFY2(problem.isEmpty(), qPrintable(problem));
        sidecar = readSidecar(path);
        QCOMPARE(sidecar.capturedAt, QString("2020-01-01T10:00:00"));
        QCOMPARE(text(sidecar.utcOffsetMinutes), QString("0"));
        // A rating outside -1 to 5 is left out; nothing else is set.
        QCOMPARE(text(sidecar.rating), QString("unset"));
        QVERIFY(sidecar.title.isEmpty() && sidecar.keywords.isEmpty());
    }

    void readsExifStyleSidecarDatesAndXapmetaRoots() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("dates.xmp");
        // EXIF's form, as darktable writes it, with or without a fraction; never with an offset.
        const QList<std::pair<QString, QString>> cases{{"2023:05:01 12:34:56", "2023-05-01T12:34:56"},
                                                      {"2023:05:01 12:34:56.250", "2023-05-01T12:34:56.250"},
                                                      {"2023:05:01 12:34:56.", ""},
                                                      {"2023:05:01 12:34:56+02:00", ""},
                                                      {"2023:05:01T12:34:56", ""},
                                                      {"2023:05:01 12:34:56.1234567890", ""},
                                                      {"2023:02:30 12:34:56", ""},
                                                      {"2023:05:01", ""}};
        for (const auto &[written, expected] : cases) {
            const QString problem = writeSidecar(path, {{"Xmp.exif.DateTimeOriginal", written}});
            QVERIFY2(problem.isEmpty(), qPrintable(problem));
            const auto sidecar = readSidecar(path);
            QVERIFY2(sidecar.readOk, qPrintable(written + ": " + sidecar.error));
            QCOMPARE(sidecar.capturedAt, expected);
            QCOMPARE(text(sidecar.utcOffsetMinutes), QString("unset"));
        }
        // darktable's date borrows the offset of an ISO date naming the same second.
        QCOMPARE(writeSidecar(path, {{"Xmp.exif.DateTimeOriginal", "2023:05:01 12:34:56"},
                                     {"Xmp.xmp.CreateDate", "2023-05-01T12:34:56+02:00"}}),
                 QString());
        auto ranked = readSidecar(path);
        QCOMPARE(ranked.capturedAt, QString("2023-05-01T12:34:56"));
        QCOMPARE(text(ranked.utcOffsetMinutes), QString("120"));
        // An ISO date without an offset never borrows one.
        QCOMPARE(writeSidecar(path, {{"Xmp.exif.DateTimeOriginal", "2023-05-01T12:34:56"},
                                     {"Xmp.xmp.CreateDate", "2023-05-01T12:34:56+02:00"}}),
                 QString());
        ranked = readSidecar(path);
        QCOMPARE(ranked.capturedAt, QString("2023-05-01T12:34:56"));
        QCOMPARE(text(ranked.utcOffsetMinutes), QString("unset"));
        // Writing a time without an offset over darktable's date and a same-second CreateDate with
        // one: the file then reads back without an offset, as written.
        for (const QString first : {"2023:05:01 12:34:56", "2023-05-01T12:00:00"}) {
            QCOMPARE(writeSidecar(path, {{"Xmp.exif.DateTimeOriginal", first},
                                         {"Xmp.xmp.CreateDate", "2023-05-01T12:34:56+02:00"}}),
                     QString());
            QFile lender(path);
            QVERIFY(lender.open(QIODevice::ReadOnly));
            SidecarFields unknownOffset;
            unknownOffset.capturedAt = "2023-05-01T12:34:56";
            const auto cleared = mergeSidecar(lender.readAll(), unknownOffset);
            lender.close();
            QVERIFY2(cleared.ok, qPrintable(first + ": " + cleared.error));
            QVERIFY(lender.open(QIODevice::WriteOnly | QIODevice::Truncate));
            lender.write(cleared.bytes);
            lender.close();
            ranked = readSidecar(path);
            QCOMPARE(ranked.capturedAt, QString("2023-05-01T12:34:56"));
            QCOMPARE(text(ranked.utcOffsetMinutes), QString("unset"));
        }
        // A stale ISO date for another second neither wins nor lends its offset, and a merge of
        // that date rewrites darktable's.
        const QByteArray corrected =
            "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\">\n"
            " <rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">\n"
            "  <rdf:Description rdf:about=\"\" xmlns:exif=\"http://ns.adobe.com/exif/1.0/\"\n"
            "    xmlns:xmp=\"http://ns.adobe.com/xap/1.0/\"\n"
            "   exif:DateTimeOriginal=\"2023:05:01 13:00:00\"\n"
            "   xmp:CreateDate=\"2023-05-01T12:00:00+02:00\"/>\n"
            " </rdf:RDF>\n"
            "</x:xmpmeta>\n";
        QFile correctedFile(path);
        QVERIFY(correctedFile.open(QIODevice::WriteOnly | QIODevice::Truncate));
        correctedFile.write(corrected);
        correctedFile.close();
        ranked = readSidecar(path);
        QVERIFY2(ranked.readOk, qPrintable(ranked.error));
        QCOMPARE(ranked.capturedAt, QString("2023-05-01T13:00:00"));
        QCOMPARE(text(ranked.utcOffsetMinutes), QString("unset"));
        SidecarFields stale;
        stale.capturedAt = "2023-05-01T12:00:00+02:00";
        const auto rewritten = mergeSidecar(corrected, stale);
        QVERIFY2(rewritten.ok, qPrintable(rewritten.error));
        QVERIFY(!rewritten.bytes.contains("2023:05:01 13:00:00"));
        QVERIFY(correctedFile.open(QIODevice::WriteOnly | QIODevice::Truncate));
        correctedFile.write(rewritten.bytes);
        correctedFile.close();
        ranked = readSidecar(path);
        QCOMPARE(ranked.capturedAt, QString("2023-05-01T12:00:00"));
        QCOMPARE(text(ranked.utcOffsetMinutes), QString("120"));
        // An embedded XMP date in EXIF's form is the source's capture time when EXIF has none.
        const QString photo = dir.filePath("darktable.jpg");
        QCOMPARE(writeStampedPhoto(photo, {{"Xmp.exif.DateTimeOriginal", "2023:05:01 12:34:56"}}), QString());
        const auto source = readSourceMetadata(photo);
        QVERIFY(source.readOk);
        QCOMPARE(source.capturedAt, QString("2023-05-01T12:34:56"));
        // An invalid EXIF-style date gives way to the next date.
        QCOMPARE(writeSidecar(path, {{"Xmp.exif.DateTimeOriginal", "2023:13:01 12:34:56"},
                                     {"Xmp.photoshop.DateCreated", "2024-06-15T14:30:45+01:00"}}),
                 QString());
        auto sidecar = readSidecar(path);
        QCOMPARE(sidecar.capturedAt, QString("2024-06-15T14:30:45"));
        QCOMPARE(text(sidecar.utcOffsetMinutes), QString("60"));

        // The x:xapmeta root of Adobe apps before 2002 reads and merges like x:xmpmeta.
        const QByteArray xap =
            "<?xpacket begin=\"\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>\n"
            "<x:xapmeta xmlns:x=\"adobe:ns:meta/\" x:xaptk=\"XMP toolkit 2.8.2-33, framework 1.5\">\n"
            " <rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">\n"
            "  <rdf:Description rdf:about=\"\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\">\n"
            "   <dc:subject><rdf:Bag><rdf:li>Sea</rdf:li></rdf:Bag></dc:subject>\n"
            "  </rdf:Description>\n"
            " </rdf:RDF>\n"
            "</x:xapmeta>\n"
            "<?xpacket end=\"w\"?>\n";
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(xap);
        file.close();
        sidecar = readSidecar(path);
        QVERIFY2(sidecar.readOk, qPrintable(sidecar.error));
        QCOMPARE(sidecar.keywords, QStringList{"Sea"});
        SidecarFields fields;
        fields.title = "Harbour";
        fields.keywords = {"Sea", "Quay"};
        const auto merged = mergeSidecar(xap, fields);
        QVERIFY2(merged.ok, qPrintable(merged.error));
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(merged.bytes);
        file.close();
        sidecar = readSidecar(path);
        QVERIFY2(sidecar.readOk, qPrintable(sidecar.error));
        QCOMPARE(sidecar.title, QString("Harbour"));
        QCOMPARE(sidecar.keywords, (QStringList{"Sea", "Quay"}));
        // Another element in Adobe's meta namespace is still refused.
        QByteArray other = xap;
        other.replace("xapmeta", "xmpmetadata");
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(other);
        file.close();
        QVERIFY(!readSidecar(path).readOk);
    }

    void readsHandWrittenSidecarsAndKeepsUnknownFieldsInTheFile() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("lightroom.xmp");
        // A title in two languages without x-default takes the first, as Exiv2 orders them; an unknown
        // namespace is parsed without complaint; keywords that are blank, too long, or hold a control
        // character are dropped, and a decomposed "é" is normalized.
        const QString longKeyword(MetadataLimits::maxKeywordLength + 1, 'k');
        const QByteArray xml = QString(
            "<?xpacket begin=\"\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>\n"
            "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\">\n"
            " <rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">\n"
            "  <rdf:Description rdf:about=\"\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\"\n"
            "    xmlns:lr=\"http://ns.adobe.com/lightroom/1.0/\" xmlns:acme=\"http://example.com/acme/1.0/\"\n"
            "    acme:Secret=\"keep me\">\n"
            "   <dc:title><rdf:Alt><rdf:li xml:lang=\"fr\">Port</rdf:li><rdf:li xml:lang=\"en\">Harbour</rdf:li></rdf:Alt></dc:title>\n"
            "   <dc:subject><rdf:Bag>\n"
            "    <rdf:li>Cafe&#x301;</rdf:li><rdf:li>   </rdf:li><rdf:li>%1</rdf:li><rdf:li>bad&#x9;word</rdf:li><rdf:li>Sea</rdf:li>\n"
            "   </rdf:Bag></dc:subject>\n"
            "   <lr:hierarchicalSubject><rdf:Bag><rdf:li>Places|Denmark|Copenhagen</rdf:li></rdf:Bag></lr:hierarchicalSubject>\n"
            "   <acme:Notes>Unknown to Photo Lab</acme:Notes>\n"
            "  </rdf:Description>\n"
            " </rdf:RDF>\n"
            "</x:xmpmeta>\n"
            "<?xpacket end=\"w\"?>\n")
            .arg(longKeyword).toUtf8();
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(xml), qint64(xml.size()));
        file.close();
        const auto sidecar = readSidecar(path);
        QVERIFY2(sidecar.readOk, qPrintable(sidecar.error));
        QVERIFY(sidecar.title == "Port" || sidecar.title == "Harbour");
        QCOMPARE(sidecar.keywords, (QStringList{"Café", "Sea"}));
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), xml);
        QVERIFY(xml.contains("acme:Secret=\"keep me\""));
    }

    void refusesMalformedOversizeAndSpecialSidecars() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto writeFile = [&](const QString &name, const QByteArray &bytes) {
            QFile file(dir.filePath(name));
            return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
        };
        // Malformed XML: an error, the stamp of the bytes, and no fields.
        const QByteArray malformed = "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf="
                                     "\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\"><rdf:Description>"
                                     "<dc:title>unclosed</x:xmpmeta>";
        QVERIFY(writeFile("malformed.xmp", malformed));
        auto sidecar = readSidecar(dir.filePath("malformed.xmp"));
        QVERIFY(!sidecar.readOk);
        QVERIFY(!sidecar.error.isEmpty());
        QVERIFY(sidecar.title.isEmpty() && sidecar.keywords.isEmpty() && sidecar.capturedAt.isEmpty());
        QCOMPARE(sidecar.size, std::optional<qint64>(malformed.size()));
        QCOMPARE(sidecar.sha256.size(), 64);
        // Empty and non-XML files.
        QVERIFY(writeFile("empty.xmp", ""));
        QVERIFY(!readSidecar(dir.filePath("empty.xmp")).readOk);
        QVERIFY(writeFile("text.xmp", "just some text"));
        QVERIFY(!readSidecar(dir.filePath("text.xmp")).readOk);
        // Larger than the limit: refused unread, so there is no stamp.
        QVERIFY(writeFile("large.xmp", QByteArray(MetadataLimits::maxSidecarBytes + 1, ' ')));
        sidecar = readSidecar(dir.filePath("large.xmp"));
        QVERIFY(!sidecar.readOk);
        QVERIFY2(sidecar.error.contains("larger"), qPrintable(sidecar.error));
        QVERIFY(sidecar.sha256.isEmpty() && !sidecar.size);
        // A symlink is never followed, even to a valid sidecar; a folder or a missing file is refused.
        QCOMPARE(writeSidecar(dir.filePath("real.xmp"), {{"Xmp.dc.subject", "Linked"}}), QString());
        QVERIFY(readSidecar(dir.filePath("real.xmp")).readOk);
        QVERIFY(QFile::link(dir.filePath("real.xmp"), dir.filePath("link.xmp")));
        sidecar = readSidecar(dir.filePath("link.xmp"));
        QVERIFY(!sidecar.readOk);
        QVERIFY2(sidecar.error.contains("symbolic link"), qPrintable(sidecar.error));
        QVERIFY(sidecar.keywords.isEmpty());
        QVERIFY(QDir(dir.path()).mkdir("folder.xmp"));
        QVERIFY(!readSidecar(dir.filePath("folder.xmp")).readOk);
        // A FIFO with no writer is refused without being opened, so it can't block.
        QCOMPARE(::mkfifo(QFile::encodeName(dir.filePath("fifo.xmp")).constData(), 0600), 0);
        sidecar = readSidecar(dir.filePath("fifo.xmp"));
        QVERIFY(!sidecar.readOk);
        QVERIFY2(sidecar.error.contains("regular"), qPrintable(sidecar.error));
        QVERIFY(!readSidecar(dir.filePath("absent.xmp")).readOk);
    }

    void clearingLanguageAlternatives() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto packet = [](const QByteArray &property, const QByteArray &entries) {
            return QByteArray("<x:xmpmeta xmlns:x=\"adobe:ns:meta/\">"
                "<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
                "<rdf:Description rdf:about=\"\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\""
                " xmlns:xmpRights=\"http://ns.adobe.com/xap/1.0/rights/\""
                " xmlns:acme=\"http://example.com/acme/\" acme:Secret=\"keep me\"><") +
                property + "><rdf:Alt>" + entries + "</rdf:Alt></" + property +
                "></rdf:Description></rdf:RDF></x:xmpmeta>";
        };
        const QByteArray shown = "<rdf:li xml:lang=\"x-default\">Old title</rdf:li>";
        const QByteArray french = "<rdf:li xml:lang=\"fr\">Port</rdf:li>";
        SidecarFields fields;
        fields.iptcUnread = 0;
        const struct {
            QByteArray property;
            QString label;
            QByteArray entries;
        } cases[] = {
            {"dc:title", "title", shown + french},
            {"dc:description", "caption", shown + french},
            {"dc:rights", "rights", shown + french},
            {"xmpRights:UsageTerms", "usage terms", shown + french},
            {"dc:title", "title", QByteArray(shown).replace("x-default", "X-Default") + french},
            {"dc:title", "title", french + "<rdf:li xml:lang=\"en\">Harbour</rdf:li>"},
        };
        for (const auto &test : cases) {
            const auto existing = packet(test.property, test.entries);
            const auto refused = mergeSidecar(existing, fields);
            QVERIFY2(!refused.ok && !refused.unsafe && refused.bytes.isEmpty(), qPrintable(refused.error));
            QString other = "fr";
            if (test.entries.startsWith(french)) {
                QFile before(dir.filePath("before.xmp"));
                QVERIFY(before.open(QIODevice::WriteOnly));
                QCOMPARE(before.write(existing), existing.size());
                before.close();
                const auto title = readSidecar(before.fileName()).title;
                QVERIFY(title == "Port" || title == "Harbour");
                other = title == "Port" ? "en" : "fr";
            }
            QCOMPARE(refused.otherLanguages, QStringList{test.label + ": " + other});
            const auto cleared = mergeSidecar(existing, fields, refused.otherLanguages);
            QVERIFY2(cleared.ok, qPrintable(cleared.error));
            QVERIFY(!cleared.bytes.contains(test.property));
            QVERIFY(cleared.bytes.contains("keep me"));
            QFile file(dir.filePath("cleared.xmp"));
            QVERIFY(file.open(QIODevice::WriteOnly));
            QCOMPARE(file.write(cleared.bytes), cleared.bytes.size());
            file.close();
            const auto read = readSidecar(file.fileName());
            QVERIFY(read.readOk);
            QVERIFY(read.title.isEmpty() && read.caption.isEmpty() && read.copyright.isEmpty());
            QVERIFY(read.iptc[iptc::UsageTerms].isEmpty());
        }
        for (const auto &entries : {shown, french, shown + QByteArray(french).replace("Port", "Old title"),
                                    shown + QByteArray(french).replace("Port", "   ")}) {
            const auto cleared = mergeSidecar(packet("dc:title", entries), fields);
            QVERIFY2(cleared.ok, qPrintable(cleared.error + entries));
            QVERIFY(!cleared.bytes.contains("dc:title"));
        }
        const auto mixed = packet("dc:title", QByteArray(shown).replace("x-default", "X-Default") + french);
        SidecarFields edited;
        edited.title = "New title";
        const auto changed = mergeSidecar(mixed, edited);
        QVERIFY2(changed.ok, qPrintable(changed.error));
        QVERIFY(changed.bytes.contains("New title") && changed.bytes.contains("Port"));
        QVERIFY(!changed.bytes.contains("Old title"));

        // A stale list cannot approve another translation. Unread IPTC fields stay untouched.
        const auto terms = packet("xmpRights:UsageTerms", shown + french);
        const auto stale = mergeSidecar(terms, fields, {"title: fr"});
        QVERIFY(!stale.ok && !stale.unsafe && stale.bytes.isEmpty());
        QCOMPARE(stale.otherLanguages, QStringList{"usage terms: fr"});
        const auto unread = mergeSidecar(terms, SidecarFields{});
        QVERIFY(unread.ok && unread.bytes.contains("Port") && unread.bytes.contains("Old title"));

        // An invalid XML character in another field makes even an approved clear unsafe.
        auto invalid = fields;
        invalid.caption = QStringLiteral("Bad\u0001caption");
        const auto failed = mergeSidecar(packet("dc:title", shown + french), invalid);
        QVERIFY(!failed.ok && failed.unsafe && failed.bytes.isEmpty());
        QVERIFY(failed.otherLanguages.isEmpty());

        // Exiv2 drops empty entries on re-encoding, even when the empty entry isn't the default.
        const QByteArray emptyFrench = QByteArray(french).replace("Port", "");
        const QByteArray english = "<rdf:li xml:lang=\"en\">Harbour</rdf:li>";
        for (const auto &entries : {QByteArray(shown).replace("Old title", "") + french,
                                    QByteArray(shown).replace("Old title", "Old") + emptyFrench,
                                    emptyFrench + english}) {
            const auto empty = packet("dc:title", entries);
            QFile original(dir.filePath("empty.xmp"));
            QVERIFY(original.open(QIODevice::WriteOnly));
            QCOMPARE(original.write(empty), empty.size());
            original.close();
            const auto read = readSidecar(original.fileName());
            QVERIFY(!read.readOk && read.unsafe);
            const auto refused = mergeSidecar(empty, fields);
            QVERIFY(!refused.ok && refused.unsafe && refused.bytes.isEmpty());
            QVERIFY(refused.otherLanguages.isEmpty());
        }
    }

    void exiv2DropsAnEmptyDefaultLanguage() {
        Exiv2::LangAltValue alt;
        alt.value_["x-default"] = "";
        alt.value_["fr"] = "Port";
        Exiv2::XmpData xmp;
        xmp.add(Exiv2::XmpKey("Xmp.dc.title"), &alt);
        std::string encoded;
        QCOMPARE(Exiv2::XmpParser::encode(encoded, xmp), 0);
        QVERIFY(encoded.find("x-default") == std::string::npos);
        QVERIFY(encoded.find("Port") != std::string::npos);
    }

    void mergesFieldsIntoSidecarsKeepingWhatPhotoLabDoesNotManage() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString longKeyword(MetadataLimits::maxKeywordLength + 1, 'k');
        const QByteArray existing = QString(
            "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\">\n"
            " <rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">\n"
            "  <rdf:Description rdf:about=\"\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\"\n"
            "    xmlns:xmp=\"http://ns.adobe.com/xap/1.0/\" xmlns:lr=\"http://ns.adobe.com/lightroom/1.0/\"\n"
            "    xmlns:acme=\"http://example.com/acme/1.0/\" acme:Secret=\"keep me\" xmp:Rating=\"3\">\n"
            "   <dc:title><rdf:Alt><rdf:li xml:lang=\"x-default\">Old title</rdf:li><rdf:li xml:lang=\"fr\">Port</rdf:li></rdf:Alt></dc:title>\n"
            "   <dc:rights><rdf:Alt><rdf:li xml:lang=\"x-default\">Old rights</rdf:li></rdf:Alt></dc:rights>\n"
            "   <dc:creator><rdf:Seq><rdf:li>Ada</rdf:li><rdf:li>Bo</rdf:li></rdf:Seq></dc:creator>\n"
            "   <dc:subject><rdf:Bag><rdf:li>Sea</rdf:li><rdf:li>%1</rdf:li><rdf:li>Old</rdf:li></rdf:Bag></dc:subject>\n"
            "   <lr:hierarchicalSubject><rdf:Bag><rdf:li>Places|Denmark|Copenhagen</rdf:li></rdf:Bag></lr:hierarchicalSubject>\n"
            "   <acme:Notes>Unknown to Photo Lab</acme:Notes>\n"
            "  </rdf:Description>\n"
            " </rdf:RDF>\n"
            "</x:xmpmeta>\n")
            .arg(longKeyword).toUtf8();
        SidecarFields fields;
        fields.title = "Harbour at dawn";
        fields.caption = "First line\nSecond line";
        fields.creator = "Ada; Bo";
        fields.copyright = "";
        fields.capturedAt = "2024-06-15T14:30:45+02:00";
        fields.keywords = {"Quay", "Sea"};
        const auto merged = mergeSidecar(existing, fields);
        QVERIFY2(merged.ok, qPrintable(merged.error));
        QVERIFY(merged.bytes.startsWith("<?xml"));
        const QString path = dir.filePath("merged.xmp");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(merged.bytes), qint64(merged.bytes.size()));
        file.close();

        // The fields read back as written; an empty one is gone.
        const auto read = readSidecar(path);
        QVERIFY2(read.readOk, qPrintable(read.error));
        QCOMPARE(read.title, QString("Harbour at dawn"));
        QCOMPARE(read.caption, QString("First line\nSecond line"));
        QCOMPARE(read.creator, QString("Ada; Bo"));
        QCOMPARE(read.copyright, QString());
        QCOMPARE(read.keywords, (QStringList{"Quay", "Sea"}));
        QCOMPARE(read.capturedAt, QString("2024-06-15T14:30:45"));
        QCOMPARE(text(read.utcOffsetMinutes), QString("120"));
        QCOMPARE(text(read.rating), QString("3"));
        // Everything Photo Lab doesn't manage survives: unknown namespaces, the rating, another
        // language of the title, the hierarchy, and a keyword the catalog can't hold.
        const QString bytes = QString::fromUtf8(merged.bytes);
        for (const QString &kept : QStringList{"Unknown to Photo Lab", "keep me", "Port", "Places|Denmark|Copenhagen",
                                               longKeyword, "http://example.com/acme/1.0/"})
            QVERIFY2(bytes.contains(kept), qPrintable(kept.left(40)));
        QVERIFY(!bytes.contains("Old rights") && !bytes.contains("Old title") && !bytes.contains(">Old<"));
        QVERIFY(bytes.contains("MetadataDate"));

        // Fields that already read back as given are left exactly as they were.
        SidecarFields same;
        same.title = "Old title";
        same.creator = "Ada; Bo";
        same.copyright = "Old rights";
        same.keywords = {"Sea", "Old"};
        const auto unchanged = mergeSidecar(existing, same);
        QVERIFY2(unchanged.ok, qPrintable(unchanged.error));
        const QString unchangedText = QString::fromUtf8(unchanged.bytes);
        QVERIFY(unchangedText.contains("Old title") && unchangedText.contains("Port"));
        QVERIFY(unchangedText.contains(longKeyword));
        // No date given leaves the sidecar's dates alone (here, none).
        QVERIFY(!unchangedText.contains("DateTimeOriginal"));

        // A new sidecar from nothing.
        const auto fresh = mergeSidecar({}, fields);
        QVERIFY2(fresh.ok, qPrintable(fresh.error));
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(fresh.bytes);
        file.close();
        const auto freshRead = readSidecar(path);
        QVERIFY2(freshRead.readOk, qPrintable(freshRead.error));
        QCOMPARE(freshRead.title, QString("Harbour at dawn"));
        QCOMPARE(freshRead.keywords, (QStringList{"Quay", "Sea"}));

        // Malformed or empty existing bytes are refused, never replaced.
        QVERIFY(!mergeSidecar("<x:xmpmeta><rdf:RDF><unclosed></x:xmpmeta>", fields).ok);
        QVERIFY(!mergeSidecar("   ", fields).ok);
        QVERIFY(!mergeSidecar("just some text", fields).ok);
    }

    void refusesWellFormedXmlThatIsNotXmp() {
        // Exiv2 decodes these as empty XMP without an error; they are some other app's files, so they
        // read as malformed and are never merged into.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QList<QByteArray> others{
            "<?xml version=\"1.0\"?><foo>bar</foo>",
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?><settings><preset name=\"x\">important</preset></settings>",
            "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><settings>important</settings></x:xmpmeta>",
            "<?xml version=\"1.0\"?><x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><notes>keep</notes>"
            "<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\"/></x:xmpmeta>",
            // The right local names in the wrong namespaces.
            "<x:xmpmeta xmlns:x=\"urn:other\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\"/></x:xmpmeta>",
            "<rdf:RDF xmlns:rdf=\"urn:other\"/>",
            // A DTD, which could declare entities, is refused before anything is decoded.
            "<?xml version=\"1.0\"?><!DOCTYPE x:xmpmeta [<!ENTITY e \"x\">]><x:xmpmeta xmlns:x=\"adobe:ns:meta/\">"
            "<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\"/></x:xmpmeta>",
        };
        SidecarFields fields;
        fields.title = "Photo Lab";
        for (int i = 0; i < others.size(); ++i) {
            const QString path = dir.filePath(QString("other-%1.xmp").arg(i));
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(others[i]);
            file.close();
            const auto read = readSidecar(path);
            QVERIFY2(!read.readOk, others[i].constData());
            QCOMPARE(read.error, QString("The sidecar is not well-formed XMP."));
            QCOMPARE(read.sha256.size(), 64);
            QVERIFY2(!mergeSidecar(others[i], fields).ok, others[i].constData());
        }

        // The layouts real apps write still read: a bare rdf:RDF, x:xmpmeta with an xpacket wrapper
        // and comments (Lightroom, Capture One), and darktable's declaration before x:xmpmeta.
        const QList<QByteArray> xmp{
            "<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\"><rdf:Description rdf:about=\"\" "
            "xmlns:dc=\"http://purl.org/dc/elements/1.1/\"><dc:subject><rdf:Bag><rdf:li>Sea</rdf:li></rdf:Bag>"
            "</dc:subject></rdf:Description></rdf:RDF>",
            "<?xpacket begin=\"\xEF\xBB\xBF\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>\n<!-- written by an app -->\n"
            "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\" x:xmptk=\"Adobe XMP Core 7.0\">\n <!-- a comment -->\n"
            " <rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\"><rdf:Description rdf:about=\"\" "
            "xmlns:dc=\"http://purl.org/dc/elements/1.1/\"><dc:subject><rdf:Bag><rdf:li>Sea</rdf:li></rdf:Bag>"
            "</dc:subject></rdf:Description></rdf:RDF>\n</x:xmpmeta>\n<?xpacket end=\"w\"?>\n",
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<x:xmpmeta xmlns:x=\"adobe:ns:meta/\" x:xmptk=\"XMP Core 4.4.0-Exiv2\">\n"
            " <rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\"><rdf:Description rdf:about=\"\" "
            "xmlns:dc=\"http://purl.org/dc/elements/1.1/\"><dc:subject><rdf:Bag><rdf:li>Sea</rdf:li></rdf:Bag>"
            "</dc:subject></rdf:Description></rdf:RDF>\n</x:xmpmeta>\n",
        };
        for (int i = 0; i < xmp.size(); ++i) {
            const QString path = dir.filePath(QString("xmp-%1.xmp").arg(i));
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(xmp[i]);
            file.close();
            const auto read = readSidecar(path);
            QVERIFY2(read.readOk, qPrintable(QString::number(i) + ": " + read.error));
            QCOMPARE(read.keywords, QStringList{"Sea"});
            QVERIFY2(mergeSidecar(xmp[i], fields).ok, qPrintable(QString::number(i)));
        }
        // Exiv2's own encoding, which the test sidecars and Photo Lab's writes use, reads too.
        QCOMPARE(writeSidecar(dir.filePath("exiv2.xmp"), {{"Xmp.dc.subject", "Sea"}}), QString());
        QVERIFY(readSidecar(dir.filePath("exiv2.xmp")).readOk);
        const auto merged = mergeSidecar({}, fields);
        QVERIFY(merged.ok);
        QVERIFY(mergeSidecar(merged.bytes, fields).ok);
    }

    void refusesXmpThatExiv2WouldDecodeIncompletely() {
        // Exiv2 decodes each of these without an error but loses some of it, so a merge would drop
        // content: they read as not readable, with their stamp, and are never merged into.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        SidecarFields fields;
        fields.title = "Photo Lab";
        const auto sidecars = unmergeableSidecars();
        for (int i = 0; i < sidecars.size(); ++i) {
            const QString path = dir.filePath(QString("lossy-%1.xmp").arg(i));
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(sidecars[i].bytes);
            file.close();
            const auto read = readSidecar(path);
            QVERIFY2(!read.readOk, sidecars[i].bytes.constData());
            QVERIFY2(read.error == sidecars[i].error, sidecars[i].bytes.constData());
            QVERIFY(read.title.isEmpty() && read.keywords.isEmpty());
            QCOMPARE(read.sha256.size(), 64);
            const bool unsafe = sidecars[i].error.contains("merged safely");
            QCOMPARE(read.unsafe, unsafe);
            const auto merged = mergeSidecar(sidecars[i].bytes, fields);
            QVERIFY2(!merged.ok, sidecars[i].bytes.constData());
            QCOMPARE(merged.error, sidecars[i].error);
            QCOMPARE(merged.unsafe, unsafe);
            QVERIFY(merged.bytes.isEmpty());
        }
    }

    void mergedSidecarsReadBackAsTheFieldsWritten() {
        // Every field a write reports is in the file it wrote: merged into each realistic sidecar and
        // into an empty one, the result reads back as exactly the catalog's values.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        SidecarFields fields;
        fields.title = "Havn ved skumring";
        fields.caption = "First line\nSecond line";
        fields.creator = "Ann Example; Bo Eksempel";
        fields.copyright = "© 2024 Ann Example";
        fields.keywords = {"Sea", "Ærø", "Straße"};
        fields.capturedAt = "2024-06-15T14:30:45+02:00";
        auto sidecars = realisticSidecars();
        sidecars.prepend(QByteArray());
        for (int i = 0; i < sidecars.size(); ++i) {
            const auto merged = mergeSidecar(sidecars[i], fields);
            QVERIFY2(merged.ok, qPrintable(QString::number(i) + ": " + merged.error));
            const QString path = dir.filePath(QString("back-%1.xmp").arg(i));
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(merged.bytes);
            file.close();
            const auto read = readSidecar(path);
            QVERIFY2(read.readOk, qPrintable(read.error));
            QCOMPARE(read.title, fields.title);
            QCOMPARE(read.caption, fields.caption);
            QCOMPARE(read.creator, fields.creator);
            QCOMPARE(read.copyright, fields.copyright);
            QCOMPARE(QSet<QString>(read.keywords.cbegin(), read.keywords.cend()),
                     QSet<QString>(fields.keywords.cbegin(), fields.keywords.cend()));
            QCOMPARE(read.capturedAt, QString("2024-06-15T14:30:45"));
            QCOMPARE(read.utcOffsetMinutes, std::optional<int>(120));
        }
    }

    void languageTagsCompareWithoutCase() {
        // xml:lang is case-insensitive: X-Default and EN-US are kept, not refused, and a new title
        // replaces the X-Default text while keeping EN-US.
        const QByteArray sidecar =
            "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
            "<rdf:Description rdf:about=\"\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\">"
            "<dc:title><rdf:Alt><rdf:li xml:lang=\"X-Default\">Harbour</rdf:li><rdf:li xml:lang=\"EN-US\">Harbor</rdf:li>"
            "</rdf:Alt></dc:title></rdf:Description></rdf:RDF></x:xmpmeta>";
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("lang.xmp");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(sidecar);
        file.close();
        const auto read = readSidecar(path);
        QVERIFY2(read.readOk, qPrintable(read.error));
        QCOMPARE(read.title, QString("Harbour"));
        SidecarFields fields;
        fields.title = "Quay";
        const auto merged = mergeSidecar(sidecar, fields);
        QVERIFY2(merged.ok, qPrintable(merged.error));
        QVERIFY(merged.bytes.contains(">Quay<") && merged.bytes.contains(">Harbor<"));
        QVERIFY(!merged.bytes.contains(">Harbour<"));
    }

    void acceptsOnlyLineEndEscapesInAdobeXapFilters() {
        // The legacy instruction may name any of the line-end escapes, in either quote, with spaces.
        QByteArray photoMechanic;
        for (const auto &sidecar : realisticSidecars()) {
            if (sidecar.contains("adobe-xap-filters"))
                photoMechanic = sidecar;
        }
        QVERIFY(photoMechanic.contains("<?adobe-xap-filters esc=\"CRLF\"?>"));
        SidecarFields fields;
        fields.title = "Photo Lab";
        for (const QByteArray escape : {"esc='CR'", " esc = \"LF\" ", "esc=\"CRLF\""}) {
            auto sidecar = photoMechanic;
            sidecar.replace("esc=\"CRLF\"", escape);
            const auto merged = mergeSidecar(sidecar, fields);
            QVERIFY2(merged.ok, qPrintable(escape + ": " + merged.error));
        }
        // Anything else is a filter Photo Lab doesn't know.
        for (const QByteArray escape : {"esc=\"CRLF\" strip=\"yes\"", "esc=\"crlf\"", "esc=CRLF", ""}) {
            auto sidecar = photoMechanic;
            sidecar.replace("esc=\"CRLF\"", escape);
            const auto merged = mergeSidecar(sidecar, fields);
            QVERIFY2(!merged.ok && merged.unsafe, escape.constData());
        }
    }

    void readsAndMergesRealisticSidecars() {
        // Lightroom (masks, a Look, history), darktable (history attributes), digiKam (regions),
        // Capture One or Bridge (several descriptions), Photo Mechanic (an older Adobe toolkit with
        // adobe-xap-filters), and Exiv2's encoding all read and merge, and so does Photo Lab's own
        // output of each.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        SidecarFields fields;
        fields.title = "Photo Lab";
        fields.keywords = {"Quay", "Sea"};
        const auto sidecars = realisticSidecars();
        QCOMPARE(sidecars.size(), 6);
        for (int i = 0; i < sidecars.size(); ++i) {
            const QString path = dir.filePath(QString("real-%1.xmp").arg(i));
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
            file.write(sidecars[i]);
            file.close();
            const auto read = readSidecar(path);
            QVERIFY2(read.readOk, qPrintable(QString::number(i) + ": " + read.error));
            QVERIFY2(read.keywords.contains("Sea"), qPrintable(QString::number(i)));
            if (sidecars[i].contains("adobe-xap-filters"))
                QCOMPARE(read.caption, QString("Boats at dusk"));
            // darktable writes exif:DateTimeOriginal in EXIF's form, with no offset.
            if (sidecars[i].contains("xmlns:darktable")) {
                QCOMPARE(read.capturedAt, QString("2024-06-15T14:30:45"));
                QCOMPARE(text(read.utcOffsetMinutes), QString("unset"));
            }
            const auto merged = mergeSidecar(sidecars[i], fields);
            QVERIFY2(merged.ok, qPrintable(QString::number(i) + ": " + merged.error));
            // A packet wrapper stays, and none is added.
            const bool wrapped = sidecars[i].contains("<?xpacket begin");
            QCOMPARE(merged.bytes.contains("<?xpacket begin"), wrapped);
            QCOMPARE(merged.bytes.contains("<?xpacket end"), wrapped);
            QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
            file.write(merged.bytes);
            file.close();
            const auto again = readSidecar(path);
            QVERIFY2(again.readOk, qPrintable(QString::number(i) + ": " + again.error));
            QCOMPARE(again.title, QString("Photo Lab"));
            QCOMPARE(again.keywords, (QStringList{"Quay", "Sea"}));
            QCOMPARE(again.capturedAt, read.capturedAt);
            // An unchanged date keeps its form, darktable's included.
            if (sidecars[i].contains("xmlns:darktable"))
                QVERIFY(merged.bytes.contains("2024:06:15 14:30:45"));
            const auto twice = mergeSidecar(merged.bytes, fields);
            QVERIFY2(twice.ok, qPrintable(QString::number(i) + ": " + twice.error));
            QCOMPARE(twice.bytes.contains("<?xpacket begin"), wrapped);
        }
        // A new sidecar has no wrapper, as Exiv2 writes its own.
        QVERIFY(!mergeSidecar({}, fields).bytes.contains("<?xpacket"));
    }

    void writesKeepAnotherAppsSpellingsOfAKeyword() {
        // Another app wrote "Sea" and "sea"; Photo Lab counts them as one keyword, "Sea".
        QByteArray file;
        {
            QTemporaryDir dir;
            QVERIFY(dir.isValid());
            const QString path = dir.filePath("variants.xmp");
            QCOMPARE(writeSidecar(path, {{"Xmp.dc.subject", "Sea"}, {"Xmp.dc.subject", "sea"},
                                         {"Xmp.dc.subject", "Boat"}}),
                     QString());
            QFile in(path);
            QVERIFY(in.open(QIODevice::ReadOnly));
            file = in.readAll();
        }
        const auto keywordsAfter = [&](const QStringList &catalog) -> QStringList {
            SidecarFields fields;
            fields.keywords = catalog;
            const auto merged = mergeSidecar(file, fields);
            if (!merged.ok)
                return {"error: " + merged.error};
            QTemporaryDir dir;
            QFile out(dir.filePath("out.xmp"));
            if (!out.open(QIODevice::WriteOnly) || out.write(merged.bytes) != merged.bytes.size())
                return {"unwritable"};
            out.close();
            return readSidecar(out.fileName()).keywords;
        };
        // Unchanged keywords keep both spellings; another keyword added or removed keeps them too.
        QCOMPARE(keywordsAfter({"Sea", "Boat"}), (QStringList{"Sea", "sea", "Boat"}));
        QCOMPARE(keywordsAfter({"Sea", "Boat", "Quay"}), (QStringList{"Sea", "sea", "Boat", "Quay"}));
        QCOMPARE(keywordsAfter({"Sea"}), (QStringList{"Sea", "sea"}));
        // The catalog's spelling may be the library's, which the file doesn't hold: the file's
        // spellings are kept, and the catalog's isn't added.
        QCOMPARE(keywordsAfter({"SEA", "Boat"}), (QStringList{"Sea", "sea", "Boat"}));
        QCOMPARE(keywordsAfter({"SEA", "BOAT", "Quay"}), (QStringList{"Sea", "sea", "Boat", "Quay"}));
        QCOMPARE(keywordsAfter({"Boat", "sea"}), (QStringList{"Sea", "sea", "Boat"}));
        // Removing the keyword removes every spelling.
        QCOMPARE(keywordsAfter({"Boat"}), QStringList{"Boat"});
        QCOMPARE(keywordsAfter({"Quay"}), QStringList{"Quay"});
    }

    void removedKeywordsLeaveLightroomsHierarchy() {
        const QByteArray sidecar =
            "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
            "<rdf:Description rdf:about=\"\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\" "
            "xmlns:lr=\"http://ns.adobe.com/lightroom/1.0/\">"
            "<dc:subject><rdf:Bag><rdf:li>copenhagen</rdf:li><rdf:li>Denmark</rdf:li><rdf:li>Sea</rdf:li></rdf:Bag></dc:subject>"
            "<lr:hierarchicalSubject><rdf:Bag><rdf:li>Places|Denmark|Copenhagen</rdf:li><rdf:li>Places|Denmark</rdf:li>"
            "<rdf:li>COPENHAGEN</rdf:li><rdf:li>Nature|Sea</rdf:li><rdf:li>Places|Copenhagen|Nyhavn</rdf:li>"
            "</rdf:Bag></lr:hierarchicalSubject></rdf:Description></rdf:RDF></x:xmpmeta>";
        const auto hierarchy = [](const QByteArray &bytes) {
            Exiv2::XmpData xmp;
            if (Exiv2::XmpParser::decode(xmp, bytes.toStdString()) != 0)
                return QStringList{"undecodable"};
            QStringList items;
            const auto it = xmp.findKey(Exiv2::XmpKey("Xmp.lr.hierarchicalSubject"));
            if (it == xmp.end())
                return items;
            for (size_t i = 0; i < size_t(it->count()); ++i)
                items.append(QString::fromStdString(it->toString(long(i))));
            return items;
        };
        const auto hierarchyElement = [](const QByteArray &bytes) {
            const qsizetype start = bytes.indexOf("<lr:hierarchicalSubject>");
            const qsizetype end = bytes.indexOf("</lr:hierarchicalSubject>");
            return start < 0 || end < 0 ? QByteArray() : bytes.mid(start, end - start);
        };

        // Removing "Copenhagen", matched without regard to case, prunes the entries ending in it and
        // keeps those where it is only an ancestor, in order.
        SidecarFields fields;
        fields.keywords = {"Denmark", "Sea"};
        const auto pruned = mergeSidecar(sidecar, fields);
        QVERIFY2(pruned.ok, qPrintable(pruned.error));
        QCOMPARE(hierarchy(pruned.bytes), (QStringList{"Places|Denmark", "Nature|Sea", "Places|Copenhagen|Nyhavn"}));

        // A write that removes no keyword leaves the hierarchy as Exiv2 encodes it, even when
        // keywords are added.
        fields.keywords = {"copenhagen", "Denmark", "Sea", "Harbour"};
        const auto added = mergeSidecar(sidecar, fields);
        QVERIFY2(added.ok, qPrintable(added.error));
        fields.title = "Only the title";
        fields.keywords = {"copenhagen", "Denmark", "Sea"};
        const auto titled = mergeSidecar(sidecar, fields);
        QVERIFY2(titled.ok, qPrintable(titled.error));
        Exiv2::XmpData decoded;
        QCOMPARE(Exiv2::XmpParser::decode(decoded, sidecar.toStdString()), 0);
        std::string reencoded;
        QCOMPARE(Exiv2::XmpParser::encode(reencoded, decoded,
                                          Exiv2::XmpParser::omitPacketWrapper | Exiv2::XmpParser::useCompactFormat),
                 0);
        const QByteArray expected = hierarchyElement(QByteArray::fromStdString(reencoded));
        QVERIFY(!expected.isEmpty());
        QCOMPARE(hierarchyElement(added.bytes), expected);
        QCOMPARE(hierarchyElement(titled.bytes), expected);

        // Removing every keyword whose entries make up the hierarchy removes the property.
        const QByteArray single =
            "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
            "<rdf:Description rdf:about=\"\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\" "
            "xmlns:lr=\"http://ns.adobe.com/lightroom/1.0/\">"
            "<dc:subject><rdf:Bag><rdf:li>Sea</rdf:li></rdf:Bag></dc:subject>"
            "<lr:hierarchicalSubject><rdf:Bag><rdf:li>Nature|Sea</rdf:li></rdf:Bag></lr:hierarchicalSubject>"
            "</rdf:Description></rdf:RDF></x:xmpmeta>";
        const auto emptied = mergeSidecar(single, SidecarFields{});
        QVERIFY2(emptied.ok, qPrintable(emptied.error));
        QVERIFY(!emptied.bytes.contains("hierarchicalSubject"));

        // Only the pruned entries may go. In a Seq, pruning one moves the entries after it, which
        // the guard counts as a change it can't allow, so nothing is merged.
        QByteArray ordered = single;
        ordered.replace("<lr:hierarchicalSubject><rdf:Bag><rdf:li>Nature|Sea</rdf:li></rdf:Bag>",
                        "<lr:hierarchicalSubject><rdf:Seq><rdf:li>Nature|Sea</rdf:li><rdf:li>Places|Quay</rdf:li></rdf:Seq>");
        QVERIFY(ordered.contains("rdf:Seq"));
        const auto moved = mergeSidecar(ordered, SidecarFields{});
        QVERIFY(!moved.ok);
        QCOMPARE(moved.error, QString("The sidecar holds content Photo Lab can't keep, so it can't be merged safely."));
        // Without a removed keyword the same file merges, its hierarchy untouched.
        fields = SidecarFields{};
        fields.keywords = {"Sea"};
        QVERIFY(mergeSidecar(ordered, fields).ok);
    }

    // Issue #233: removing a keyword takes the entries ending in it that Photo Lab can read, and leaves each
    // kind it skips, even when nothing else is left.
    void removedKeywordsLeaveSkippedHierarchyEntries() {
        const QString deepest = QStringList(MetadataLimits::maxKeywordDepth - 1, "d").join('|') + "|Dog";
        const QString tooLong(MetadataLimits::maxKeywordLength + 1, 'a');
        const QStringList skipped{"Animals||Dog", "|Dog", "Animals|  |Dog", "Dog|", tooLong + "|Dog", "Dog|" + tooLong,
                                  "Animals|\tDog", "Animals|Dog\n", "Animals|\u0085Dog", "Ani\tmals|Dog", "d|" + deepest};
        const auto sidecar = [](const QStringList &entries) {
            QString items;
            for (const auto &entry : entries)
                items += "<rdf:li>" + entry + "</rdf:li>";
            return ("<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
                    "<rdf:Description rdf:about=\"\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\" "
                    "xmlns:lr=\"http://ns.adobe.com/lightroom/1.0/\">"
                    "<dc:subject><rdf:Bag><rdf:li>Dog</rdf:li><rdf:li>Sea</rdf:li></rdf:Bag></dc:subject>"
                    "<lr:hierarchicalSubject><rdf:Bag>" + items + "</rdf:Bag></lr:hierarchicalSubject>"
                    "</rdf:Description></rdf:RDF></x:xmpmeta>").toUtf8();
        };
        const auto hierarchy = [](const QByteArray &bytes) {
            Exiv2::XmpData xmp;
            QStringList items;
            if (Exiv2::XmpParser::decode(xmp, bytes.toStdString()) != 0)
                return QStringList{"undecodable"};
            const auto it = xmp.findKey(Exiv2::XmpKey("Xmp.lr.hierarchicalSubject"));
            for (size_t i = 0; it != xmp.end() && i < size_t(it->count()); ++i)
                items.append(QString::fromStdString(it->toString(long(i))));
            return items;
        };
        SidecarFields fields;
        fields.keywords = {"Sea"};
        for (const auto &entry : skipped) {
            for (const QStringList &readable : {QStringList{}, QStringList{"Animals|Dog", " Animals | DOG ", "Dog", deepest}}) {
                const auto merged = mergeSidecar(sidecar(QStringList{entry} + readable), fields);
                QVERIFY2(merged.ok, qPrintable(entry + ": " + merged.error));
                QCOMPARE(hierarchy(merged.bytes), QStringList{entry});
            }
        }
    }

    // Issue #236, decision 2: a Photo Lab write keeps Lightroom's lr:hierarchicalSubject exactly as it
    // was when it already holds every path the catalog has, whatever the case.
    void lightroomHierarchyRoundTripsUnchangedThroughAWrite() {
        const QByteArray sidecar =
            "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
            "<rdf:Description rdf:about=\"\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\" "
            "xmlns:lr=\"http://ns.adobe.com/lightroom/1.0/\">"
            "<dc:subject><rdf:Bag><rdf:li>Copenhagen</rdf:li><rdf:li>Sea</rdf:li></rdf:Bag></dc:subject>"
            "<lr:hierarchicalSubject><rdf:Bag><rdf:li>Places|Denmark|Copenhagen</rdf:li><rdf:li>Places|Denmark</rdf:li>"
            "<rdf:li>Nature|Sea</rdf:li></rdf:Bag></lr:hierarchicalSubject></rdf:Description></rdf:RDF></x:xmpmeta>";
        Exiv2::XmpData decoded;
        QCOMPARE(Exiv2::XmpParser::decode(decoded, sidecar.toStdString()), 0);
        std::string reencoded;
        QCOMPARE(Exiv2::XmpParser::encode(reencoded, decoded,
                                          Exiv2::XmpParser::omitPacketWrapper | Exiv2::XmpParser::useCompactFormat),
                 0);
        const auto element = [](const QByteArray &bytes) {
            const qsizetype start = bytes.indexOf("<lr:hierarchicalSubject>");
            const qsizetype end = bytes.indexOf("</lr:hierarchicalSubject>");
            return start < 0 || end < 0 ? QByteArray() : bytes.mid(start, end - start);
        };
        const QByteArray expected = element(QByteArray::fromStdString(reencoded));
        QVERIFY(!expected.isEmpty());

        SidecarFields fields;
        fields.title = "Harbour";
        fields.keywords = {"Copenhagen", "Sea"};
        // Paths the file has, in another case and order, add nothing.
        fields.hierarchy = {"nature|SEA", "Places|Denmark|copenhagen"};
        const auto written = mergeSidecar(sidecar, fields);
        QVERIFY2(written.ok, qPrintable(written.error));
        QCOMPARE(element(written.bytes), expected);
        // Writing the result again changes nothing either.
        const auto again = mergeSidecar(written.bytes, fields);
        QVERIFY2(again.ok, qPrintable(again.error));
        QCOMPARE(element(again.bytes), expected);
        // No hierarchy from the catalog leaves the file's alone too.
        fields.hierarchy = {};
        const auto flat = mergeSidecar(sidecar, fields);
        QVERIFY2(flat.ok, qPrintable(flat.error));
        QCOMPARE(element(flat.bytes), expected);
    }

    // Issue #236, decision 2: a sidecar write adds the catalog's keyword paths after the file's own.
    void sidecarWritesAddHierarchyPathsAfterTheFilesOwn() {
        const auto items = [](const QByteArray &bytes, const char *key) {
            Exiv2::XmpData xmp;
            if (Exiv2::XmpParser::decode(xmp, bytes.toStdString()) != 0)
                return QStringList{"undecodable"};
            QStringList result;
            const auto it = xmp.findKey(Exiv2::XmpKey(key));
            if (it == xmp.end())
                return result;
            for (size_t i = 0; i < size_t(it->count()); ++i)
                result.append(QString::fromStdString(it->toString(long(i))));
            return result;
        };
        const auto arrayType = [](const QByteArray &bytes) {
            Exiv2::XmpData xmp;
            if (Exiv2::XmpParser::decode(xmp, bytes.toStdString()) != 0)
                return Exiv2::invalidTypeId;
            const auto it = xmp.findKey(Exiv2::XmpKey("Xmp.lr.hierarchicalSubject"));
            return it == xmp.end() ? Exiv2::invalidTypeId : it->typeId();
        };

        // A new sidecar: the leaves in dc:subject, the paths in a Bag.
        SidecarFields fields;
        fields.keywords = {"Edmonton", "Paris", "Sea"};
        fields.hierarchy = {"Places|Canada|Edmonton", "Places|France|Paris", "Places|Texas|Paris"};
        const auto created = mergeSidecar({}, fields);
        QVERIFY2(created.ok, qPrintable(created.error));
        QCOMPARE(items(created.bytes, "Xmp.dc.subject"), (QStringList{"Edmonton", "Paris", "Sea"}));
        QCOMPARE(items(created.bytes, "Xmp.lr.hierarchicalSubject"), fields.hierarchy);
        QVERIFY(arrayType(created.bytes) == Exiv2::xmpBag);

        // Lightroom's file: its entries first, unchanged, then the ones it lacks.
        const QByteArray lightroom =
            "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
            "<rdf:Description rdf:about=\"\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\" "
            "xmlns:lr=\"http://ns.adobe.com/lightroom/1.0/\">"
            "<dc:subject><rdf:Bag><rdf:li>Sea</rdf:li></rdf:Bag></dc:subject>"
            "<lr:hierarchicalSubject><rdf:Seq><rdf:li>Nature|Sea</rdf:li><rdf:li>places|CANADA</rdf:li></rdf:Seq>"
            "</lr:hierarchicalSubject></rdf:Description></rdf:RDF></x:xmpmeta>";
        fields.keywords = {"Edmonton", "Sea"};
        fields.hierarchy = {"Places|Canada", "Places|Canada|Edmonton"};
        const auto merged = mergeSidecar(lightroom, fields);
        QVERIFY2(merged.ok, qPrintable(merged.error));
        QCOMPARE(items(merged.bytes, "Xmp.lr.hierarchicalSubject"),
                 (QStringList{"Nature|Sea", "places|CANADA", "Places|Canada|Edmonton"}));
        QVERIFY(arrayType(merged.bytes) == Exiv2::xmpSeq);
        QCOMPARE(items(merged.bytes, "Xmp.dc.subject"), (QStringList{"Edmonton", "Sea"}));
        // The result reads back with the catalog's keywords.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile file(dir.filePath("photo.xmp"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(merged.bytes);
        file.close();
        const auto read = readSidecar(file.fileName());
        QVERIFY(read.readOk);
        QCOMPARE(read.keywords, (QStringList{"Edmonton", "Sea"}));
    }

    // Issue #236, decisions 2 and 3: an export embeds the hierarchy, and dc:subject holds what it is given.
    void exportsEmbedTheKeywordHierarchy() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ExportMetadata metadata;
        metadata.keywords = {"Edmonton", "Sea", "Canada", "Places", "YEG"};
        metadata.hierarchy = {"Places|Canada|Edmonton"};
        for (const QString suffix : {"jpg", "png"}) {
            const QString source = dir.filePath("plain." + suffix);
            QCOMPARE(writeStampedPhoto(source, {}), QString());
            QFile file(source);
            QVERIFY(file.open(QIODevice::ReadOnly));
            const QByteArray encoded = file.readAll();
            file.close();
            const auto embedded = embedMetadata(encoded, metadata);
            QVERIFY2(embedded.ok, qPrintable(embedded.error));
            const QString out = dir.filePath("out." + suffix);
            QFile output(out);
            QVERIFY(output.open(QIODevice::WriteOnly));
            output.write(embedded.bytes);
            output.close();
            const auto values = embeddedMetadata(out);
            QCOMPARE(values.value("Xmp.dc.subject"), QString("Edmonton, Sea, Canada, Places, YEG"));
            QCOMPARE(values.value("Xmp.lr.hierarchicalSubject"), QString("Places|Canada|Edmonton"));
            // Flat keywords write no hierarchy, as before.
            ExportMetadata flat;
            flat.keywords = {"Sea"};
            const auto plain = embedMetadata(encoded, flat);
            QVERIFY2(plain.ok, qPrintable(plain.error));
            QVERIFY(output.open(QIODevice::WriteOnly | QIODevice::Truncate));
            output.write(plain.bytes);
            output.close();
            QVERIFY(!embeddedMetadata(out).contains("Xmp.lr.hierarchicalSubject"));
        }
        // The AVIF and JPEG XL packet holds it too.
        const auto blocks = exportMetadataBlocks(metadata);
        QVERIFY2(blocks.ok, qPrintable(blocks.error));
        QVERIFY(blocks.xmp.contains("Places|Canada|Edmonton"));
    }

    void keepsBuiltInNamespacesAfterAFileRebindsThem() {
        // A file binding crs and photoshop to other URIs once changed Exiv2's process-wide registry, so
        // the next Lightroom file was written with its Camera Raw settings in the wrong namespace.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString poison = dir.filePath("poison.xmp");
        QFile file(poison);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(namespacePoisoningSidecar());
        file.close();
        QVERIFY(readSidecar(poison).readOk);
        SidecarFields fields;
        fields.title = "Photo Lab";
        fields.keywords = {"Sea"};
        QVERIFY(mergeSidecar(namespacePoisoningSidecar(), fields).ok);
        // In that file the photoshop prefix names another namespace, so a capture time written there
        // would land under the wrong URI: the merge refuses it instead.
        fields.capturedAt = "2024-06-15T14:30:45";
        const auto rebound = mergeSidecar(namespacePoisoningSidecar(), fields);
        QVERIFY(!rebound.ok);
        QVERIFY(rebound.unsafe);
        // So would a city (issue #235).
        SidecarFields city;
        city.iptc[iptc::City] = "Copenhagen";
        city.iptcUnread = iptc::allFields & ~iptc::bit(iptc::City);
        const auto reboundCity = mergeSidecar(namespacePoisoningSidecar(), city);
        QVERIFY(!reboundCity.ok);
        QVERIFY(reboundCity.unsafe);

        const QByteArray lightroom = realisticSidecars().first();
        const auto merged = mergeSidecar(lightroom, fields);
        QVERIFY2(merged.ok, qPrintable(merged.error));
        QVERIFY(merged.bytes.contains("xmlns:crs=\"http://ns.adobe.com/camera-raw-settings/1.0/\""));
        QVERIFY(merged.bytes.contains("xmlns:photoshop=\"http://ns.adobe.com/photoshop/1.0/\""));
        QVERIFY(!merged.bytes.contains("example.org"));
        // A new sidecar after the poisoned read uses the built-in URIs too.
        QVERIFY(readSidecar(poison).readOk);
        const auto fresh = mergeSidecar({}, fields);
        QVERIFY2(fresh.ok, qPrintable(fresh.error));
        QVERIFY(fresh.bytes.contains("xmlns:photoshop=\"http://ns.adobe.com/photoshop/1.0/\""));
        QVERIFY(!fresh.bytes.contains("example.org"));
    }

    // Issue #233: lr:hierarchicalSubject comes back apart from dc:subject, in file order, each part trimmed and
    // in NFC, without the entries that hold a part no keyword can be.
    void readsKeywordHierarchyApartFromPlainKeywords() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("hierarchy.xmp");
        const auto read = [&](const QStringList &entries) {
            QList<MetadataValue> values{{"Xmp.dc.subject", "Sea"}};
            for (const auto &entry : entries)
                values.append({"Xmp.lr.hierarchicalSubject", entry});
            return writeSidecar(path, values).isEmpty() ? readSidecar(path) : SidecarRead{};
        };
        const auto nested = read({"Places|Denmark|Copenhagen", " Places | A\u030Arhus ", "Animals||Dog", "Top", "Places|Denmark",
                                  "Animals|\tDog", "Animals\n|Dog", "\u0085Animals|Dog", "Animals|Dog\u0085"});
        QVERIFY2(nested.readOk, qPrintable(nested.error));
        QCOMPARE(nested.keywords, QStringList{"Sea"});
        QCOMPARE(nested.hierarchy, (QStringList{"Places|Denmark|Copenhagen", "Places|\u00C5rhus", "Top", "Places|Denmark"}));
        const auto plain = read({});
        QVERIFY2(plain.readOk, qPrintable(plain.error));
        QCOMPARE(plain.keywords, QStringList{"Sea"});
        QVERIFY(plain.hierarchy.isEmpty());
    }

    void readSidecarReturnsTheBytesItHashed() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QCOMPARE(writeSidecar(dir.filePath("a.xmp"), {{"Xmp.dc.subject", "Sea"}}), QString());
        QByteArray bytes;
        const auto read = readSidecar(dir.filePath("a.xmp"), &bytes);
        QVERIFY(read.readOk);
        QCOMPARE(QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex()), read.sha256);
        QVERIFY(QFile::link(dir.filePath("a.xmp"), dir.filePath("link.xmp")));
        bytes = "stale";
        QVERIFY(!readSidecar(dir.filePath("link.xmp"), &bytes).readOk);
        QVERIFY(bytes.isEmpty());
    }

    void embedsExportMetadataInJpegAndPng() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ExportMetadata metadata;
        metadata.title = "Havn ved skumring";
        metadata.caption = "First line\nSecond line";
        metadata.creator = "Ann Example; Bo Eksempel";
        metadata.copyright = "© 2024 Ann Example";
        metadata.keywords = {"Sea", "Ærø", "Straße"};
        metadata.capturedAt = "2024-06-15T14:30:45.25";
        metadata.utcOffsetMinutes = -150;
        for (const QString suffix : {"jpg", "png"}) {
            const QString source = dir.filePath("plain." + suffix);
            QCOMPARE(writeStampedPhoto(source, {}), QString());
            QFile file(source);
            QVERIFY(file.open(QIODevice::ReadOnly));
            const QByteArray encoded = file.readAll();
            file.close();

            // Without a location: the fields, Orientation 1, and no GPS.
            auto embedded = embedMetadata(encoded, metadata);
            QVERIFY2(embedded.ok, qPrintable(embedded.error));
            const QString out = dir.filePath("out." + suffix);
            QFile output(out);
            QVERIFY(output.open(QIODevice::WriteOnly));
            output.write(embedded.bytes);
            output.close();
            auto values = embeddedMetadata(out);
            QCOMPARE(values.value("Exif.Image.Orientation"), QString("1"));
            QCOMPARE(values.value("Xmp.dc.title"), QString("lang=\"x-default\" Havn ved skumring"));
            QCOMPARE(values.value("Xmp.dc.description"), QString("lang=\"x-default\" First line\nSecond line"));
            QCOMPARE(values.value("Xmp.dc.rights"), QString("lang=\"x-default\" © 2024 Ann Example"));
            QCOMPARE(values.value("Xmp.dc.creator"), QString("Ann Example, Bo Eksempel"));
            QCOMPARE(values.value("Xmp.dc.subject"), QString("Sea, Ærø, Straße"));
            QCOMPARE(values.value("Exif.Photo.DateTimeOriginal"), QString("2024:06:15 14:30:45"));
            QCOMPARE(values.value("Exif.Photo.SubSecTimeOriginal"), QString("25"));
            QCOMPARE(values.value("Exif.Photo.OffsetTimeOriginal"), QString("-02:30"));
            QCOMPARE(values.value("Xmp.photoshop.DateCreated"), QString("2024-06-15T14:30:45.25-02:30"));
            for (const auto &key : values.keys())
                QVERIFY2(!key.startsWith("Exif.GPSInfo") && !key.startsWith("Iptc."), qPrintable(suffix + ": " + key));
            auto source2 = readSourceMetadata(out);
            QVERIFY(source2.readOk);
            QCOMPARE(source2.capturedAt, QString("2024-06-15T14:30:45.25"));
            QCOMPARE(source2.utcOffsetMinutes, std::optional<int>(-150));
            QVERIFY(!source2.gpsLatitude && !source2.gpsLongitude);

            // With a location, in the southern and western hemispheres.
            ExportMetadata located = metadata;
            located.gpsLatitude = -33.8800;
            located.gpsLongitude = -151.21;
            embedded = embedMetadata(encoded, located);
            QVERIFY2(embedded.ok, qPrintable(embedded.error));
            QVERIFY(output.open(QIODevice::WriteOnly | QIODevice::Truncate));
            output.write(embedded.bytes);
            output.close();
            values = embeddedMetadata(out);
            QCOMPARE(values.value("Exif.GPSInfo.GPSLatitudeRef"), QString("S"));
            QCOMPARE(values.value("Exif.GPSInfo.GPSLongitudeRef"), QString("W"));
            source2 = readSourceMetadata(out);
            QVERIFY(source2.gpsLatitude && std::abs(*source2.gpsLatitude + 33.88) < 1e-6);
            QVERIFY(source2.gpsLongitude && std::abs(*source2.gpsLongitude + 151.21) < 1e-6);

            // Empty language alternatives are absent even when the export has other XMP.
            ExportMetadata creatorOnly;
            creatorOnly.creator = "Ada";
            embedded = embedMetadata(encoded, creatorOnly);
            QVERIFY2(embedded.ok, qPrintable(embedded.error));
            QVERIFY(output.open(QIODevice::WriteOnly | QIODevice::Truncate));
            QCOMPARE(output.write(embedded.bytes), embedded.bytes.size());
            output.close();
            values = embeddedMetadata(out);
            QVERIFY(values.contains("Xmp.dc.creator"));
            QVERIFY(!values.contains("Xmp.dc.title"));
            QVERIFY(!values.contains("Xmp.dc.description"));
            QVERIFY(!values.contains("Xmp.dc.rights"));

            // Empty fields are left out: only the orientation.
            embedded = embedMetadata(encoded, ExportMetadata{});
            QVERIFY2(embedded.ok, qPrintable(embedded.error));
            QVERIFY(output.open(QIODevice::WriteOnly | QIODevice::Truncate));
            output.write(embedded.bytes);
            output.close();
            values = embeddedMetadata(out);
            values.remove("Exif.Image.Orientation");
            for (const auto &key : values.keys())
                QVERIFY2(!key.startsWith("Exif.") && !key.startsWith("Xmp.dc") && !key.startsWith("Xmp.photoshop"),
                         qPrintable(suffix + ": " + key));
        }
        // Into a file that already carries metadata: embedMetadata itself drops the EXIF (GPS
        // included), IPTC, XMP, and comment, without relying on encodePhoto to strip them first.
        for (const QString suffix : {"jpg", "png"}) {
            const QString laden = dir.filePath("private." + suffix);
            QCOMPARE(writePrivatePhoto(laden), QString());
            const auto before = embeddedMetadata(laden);
            QVERIFY(before.contains("Exif.GPSInfo.GPSLatitude"));
            QVERIFY(before.contains("Iptc.Application2.City"));
            QVERIFY(before.contains("Xmp.photoshop.City"));
            QFile file(laden);
            QVERIFY(file.open(QIODevice::ReadOnly));
            const auto embedded = embedMetadata(file.readAll(), metadata);
            QVERIFY2(embedded.ok, qPrintable(embedded.error));
            const QString out = dir.filePath("laden-out." + suffix);
            QFile output(out);
            QVERIFY(output.open(QIODevice::WriteOnly));
            output.write(embedded.bytes);
            output.close();
            const auto values = embeddedMetadata(out);
            QCOMPARE(values.value("Xmp.dc.title"), QString("lang=\"x-default\" Havn ved skumring"));
            QCOMPARE(values.value("Exif.Image.Orientation"), QString("1"));
            const QSet<QString> written{"Exif.Image.Orientation", "Xmp.dc.title", "Xmp.dc.description",
                                        "Xmp.dc.rights", "Xmp.dc.creator", "Xmp.dc.subject",
                                        "Exif.Photo.DateTimeOriginal", "Exif.Photo.SubSecTimeOriginal",
                                        "Exif.Photo.OffsetTimeOriginal", "Xmp.exif.DateTimeOriginal",
                                        "Xmp.photoshop.DateCreated"};
            QStringList leaks = leakedMetadata(out, written);
            // A PNG's plain text chunks are outside Exiv2's reach, so embedMetadata keeps them;
            // encodePhoto removes them before embedding (see exportNeverCarriesTheSourcesMetadata).
            if (suffix == "png") {
                leaks.removeAll(QString("bytes hold \"Ann Source\""));
                leaks.removeAll(QString("bytes hold \"Secret place\""));
                leaks.removeAll(QString("text chunks: Author, Secret"));
            }
            QVERIFY2(leaks.isEmpty(), qPrintable(suffix + ": " + leaks.join("; ")));
        }
        // An override's own offset wins over the source's.
        ExportMetadata override;
        override.capturedAt = "2024-06-15T09:00:00Z";
        override.utcOffsetMinutes = 120;
        const QString source = dir.filePath("plain.jpg");
        QFile file(source);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto embedded = embedMetadata(file.readAll(), override);
        QVERIFY2(embedded.ok, qPrintable(embedded.error));
        // Only JPEG and PNG can hold it.
        QVERIFY(!embedMetadata("not an image", override).ok);
    }

    void readsIptcCoreFieldsFromRealisticSidecars() {
        // Capture One's creator contact details and sublocation, Photo Mechanic's city and credit, and
        // Lightroom's city as an attribute (issue #235).
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        int checked = 0;
        for (const auto &bytes : realisticSidecars()) {
            const QString path = dir.filePath("real.xmp");
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
            file.write(bytes);
            file.close();
            const auto read = readSidecar(path);
            QVERIFY2(read.readOk, qPrintable(read.error));
            if (bytes.contains("Iptc4xmpCore:CreatorContactInfo")) {
                QCOMPARE(read.iptc[iptc::ContactCity], QString("Copenhagen"));
                QCOMPARE(read.iptc[iptc::ContactEmail], QString("ada@example.com"));
                QCOMPARE(read.iptc[iptc::Sublocation], QString("Harbour"));
                QVERIFY(read.iptc[iptc::ContactPhone].isEmpty() && read.iptc[iptc::City].isEmpty());
                ++checked;
            } else if (bytes.contains("photoshop:Credit")) {
                QCOMPARE(read.iptc[iptc::City], QString("Copenhagen"));
                QCOMPARE(read.iptc[iptc::Credit], QString("Ada"));
                ++checked;
            } else if (bytes.contains("photoshop:City=\"Copenhagen\"")) {
                QCOMPARE(read.iptc[iptc::City], QString("Copenhagen"));
                ++checked;
            } else {
                QVERIFY(read.iptc.isEmpty());
            }
        }
        QCOMPARE(checked, 3);
    }

    void iptcFieldsRoundTripThroughSidecarsKeepingUnknownFields() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        SidecarFields fields;
        fields.title = "Photo Lab";
        fields.keywords = {"Sea"};
        fields.iptc = sampleIptc();
        fields.iptcUnread = 0;
        auto sidecars = realisticSidecars();
        sidecars.prepend(QByteArray());
        // What each realistic sidecar holds that Photo Lab doesn't manage.
        const QList<QByteArray> unknown{"Select Sky", "rawprepare", "People/Ada", "000123"};
        for (int i = 0; i < sidecars.size(); ++i) {
            const auto merged = mergeSidecar(sidecars[i], fields);
            QVERIFY2(merged.ok, qPrintable(QString::number(i) + ": " + merged.error));
            const QString path = dir.filePath(QString("iptc-%1.xmp").arg(i));
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(merged.bytes);
            file.close();
            const auto read = readSidecar(path);
            QVERIFY2(read.readOk, qPrintable(read.error));
            for (int field = 0; field < iptc::FieldCount; ++field)
                QCOMPARE(read.iptc[field], fields.iptc[field]);
            for (const auto &marker : unknown)
                QCOMPARE(merged.bytes.contains(marker), sidecars[i].contains(marker));
            // Written once, a second write with the same fields changes nothing it manages.
            const auto again = mergeSidecar(merged.bytes, fields);
            QVERIFY2(again.ok, qPrintable(again.error));
        }

        // Properties around the managed ones are kept, IPTC Core's own included, and so are contact
        // fields a write doesn't change.
        const QString exiv2 = dir.filePath("exiv2.xmp");
        QCOMPARE(writeSidecar(exiv2, {{"Xmp.iptc.IntellectualGenre", "News"},
                                      {"Xmp.xmpRights.WebStatement", "https://example.com/licence"},
                                      {"Xmp.photoshop.City", "Aarhus"},
                                      {iptc::contactInfoKey, "", "Struct"},
                                      {"Xmp.iptc.CreatorContactInfo/Iptc4xmpCore:CiAdrCity", "Odense"},
                                      {"Xmp.iptc.CreatorContactInfo/Iptc4xmpCore:CiEmailWork", "bo@example.com"}}),
                 QString());
        QFile file(exiv2);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray existing = file.readAll();
        file.close();
        auto read = readSidecar(exiv2);
        QVERIFY2(read.readOk, qPrintable(read.error));
        QCOMPARE(read.iptc[iptc::City], QString("Aarhus"));
        QCOMPARE(read.iptc[iptc::ContactCity], QString("Odense"));
        SidecarFields phone;
        phone.iptc = read.iptc;
        phone.iptc[iptc::ContactPhone] = "+45 1234";
        phone.iptcUnread = 0;
        auto merged = mergeSidecar(existing, phone);
        QVERIFY2(merged.ok, qPrintable(merged.error));
        QVERIFY(merged.bytes.contains("News") && merged.bytes.contains("https://example.com/licence"));
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(merged.bytes);
        file.close();
        read = readSidecar(exiv2);
        QCOMPARE(read.iptc[iptc::ContactCity], QString("Odense"));
        QCOMPARE(read.iptc[iptc::ContactEmail], QString("bo@example.com"));
        QCOMPARE(read.iptc[iptc::ContactPhone], QString("+45 1234"));
        QCOMPARE(read.iptc[iptc::City], QString("Aarhus"));

        // A field the catalog never read is left as the file holds it, whatever the value given; one it
        // did read and holds empty is removed, and the struct goes with its last field.
        SidecarFields unread;
        unread.title = "Photo Lab";
        merged = mergeSidecar(existing, unread);
        QVERIFY2(merged.ok, qPrintable(merged.error));
        QVERIFY(merged.bytes.contains("Aarhus") && merged.bytes.contains("Odense"));
        SidecarFields cleared;
        cleared.iptcUnread = iptc::allFields & ~(iptc::bit(iptc::City) | iptc::bit(iptc::ContactCity) |
                                                  iptc::bit(iptc::ContactEmail));
        merged = mergeSidecar(existing, cleared);
        QVERIFY2(merged.ok, qPrintable(merged.error));
        QVERIFY(!merged.bytes.contains("Aarhus") && !merged.bytes.contains("Odense"));
        QVERIFY(!merged.bytes.contains("CreatorContactInfo"));
        QVERIFY(merged.bytes.contains("News") && merged.bytes.contains("https://example.com/licence"));
    }

    void refusesIptcPropertiesInFormsItCannotMergeExactly() {
        // Each managed IPTC property in a form Photo Lab doesn't write (a list for text, plain text for
        // the usage terms' language alternative, a contact field as a list, or the contact details as
        // text instead of a struct) can't be merged exactly: the sidecar reads as unsafe and is never
        // merged into. The same property in its own form reads and merges.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        SidecarFields fields;
        fields.title = "Photo Lab";
        fields.iptcUnread = 0;
        const auto check = [&](const QString &name, const QList<MetadataValue> &values, bool safe) {
            const QString path = dir.filePath(name + ".xmp");
            const QString problem = writeSidecar(path, values);
            if (!problem.isEmpty())
                return problem;
            QFile file(path);
            if (!file.open(QIODevice::ReadOnly))
                return QString("unreadable");
            const QByteArray bytes = file.readAll();
            const auto read = readSidecar(path);
            const auto merged = mergeSidecar(bytes, fields);
            if (safe && (!read.readOk || !merged.ok))
                return name + " refused: " + read.error + merged.error;
            if (!safe && (read.readOk || !read.unsafe || merged.ok || !merged.unsafe))
                return name + " was merged";
            return QString();
        };
        for (int field = 0; field < iptc::FieldCount; ++field) {
            const auto &info = iptc::fields[field];
            const QString key = QLatin1String(info.xmpKey);
            QList<MetadataValue> head;
            if (info.kind == iptc::Kind::Contact)
                head.append({iptc::contactInfoKey, "", "Struct"});
            const QList<MetadataValue> wrong{{key, "One", info.kind == iptc::Kind::LangAlt ? "XmpText" : "XmpBag"}};
            const QList<MetadataValue> right{
                {key, info.kind == iptc::Kind::LangAlt ? "lang=x-default One" : "One",
                 info.kind == iptc::Kind::LangAlt ? "LangAlt" : "XmpText"}};
            QCOMPARE(check(QString(info.key) + "-wrong", head + wrong, false), QString());
            QCOMPARE(check(QString(info.key) + "-right", head + right, true), QString());
        }
        QCOMPARE(check("contact-text", {{iptc::contactInfoKey, "Not a struct", "XmpText"}}, false), QString());
    }

    void exportsIptcCoreAsXmpOnly() {
        // Every new field goes into the embedded XMP under its IPTC Core property (issue #235), and no
        // IPTC-IIM is written (decision 2).
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ExportMetadata metadata;
        metadata.title = "Photo Lab";
        metadata.iptc = sampleIptc();
        const QString source = dir.filePath("plain.jpg");
        QCOMPARE(writeStampedPhoto(source, {}), QString());
        QFile file(source);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto embedded = embedMetadata(file.readAll(), metadata);
        QVERIFY2(embedded.ok, qPrintable(embedded.error));
        const QString out = dir.filePath("iptc.jpg");
        QFile output(out);
        QVERIFY(output.open(QIODevice::WriteOnly));
        output.write(embedded.bytes);
        output.close();

        // Exiv2 reads each back, and nothing as IPTC-IIM.
        const auto values = embeddedMetadata(out);
        for (int field = 0; field < iptc::FieldCount; ++field) {
            const QString key = QLatin1String(iptc::fields[field].xmpKey);
            const QString expected = iptc::fields[field].kind == iptc::Kind::LangAlt
                                         ? "lang=\"x-default\" " + metadata.iptc[field]
                                         : metadata.iptc[field];
            QCOMPARE(values.value(key), expected);
        }
        for (const auto &key : values.keys())
            QVERIFY2(!key.startsWith("Iptc."), qPrintable(key));

        // The packet itself: each property in its namespace, the usage terms as a language alternative,
        // and the contact details as a struct.
        const QByteArray packet = xmpPacket(embedded.bytes);
        QVERIFY(!packet.isEmpty());
        const QString text = QString::fromUtf8(packet);
        for (int field = 0; field < iptc::FieldCount; ++field) {
            const auto &info = iptc::fields[field];
            const QString prefix = prefixFor(packet, iptc::namespaceOf(field));
            QVERIFY2(!prefix.isEmpty(), info.key);
            const QString name = prefix + ':' + QLatin1String(info.local);
            const QString first = metadata.iptc[field].section('\n', 0, 0);
            const bool found = text.contains(name + '>' + first) || text.contains(name + "=\"" + first);
            QVERIFY2(found || info.kind == iptc::Kind::LangAlt, qPrintable(name));
            if (info.kind == iptc::Kind::LangAlt) {
                const auto alt = QRegularExpression(name + ">\\s*<rdf:Alt>\\s*<rdf:li xml:lang=\"x-default\">" +
                                                    QRegularExpression::escape(first))
                                     .match(text);
                QVERIFY2(alt.hasMatch(), qPrintable(text));
            }
        }
        const QString core = prefixFor(packet, iptc::coreNamespace);
        // Exiv2 writes the struct's fields as its attributes.
        const auto contact = QRegularExpression("<" + core + ":CreatorContactInfo\\s[^>]*" + core +
                                                ":CiAdrCity=\"contactCity välue\"[^>]*/>")
                                 .match(text);
        QVERIFY2(contact.hasMatch(), qPrintable(text));
        // No Photoshop IPTC-IIM resource (APP13) beside the XMP.
        QVERIFY(!embedded.bytes.contains("Photoshop 3.0"));

        // exiftool, an independent reader, finds each as an XMP IPTC Core tag and no IPTC group.
        const QString exiftool = exiftoolPath();
        if (exiftool.isEmpty()) {
            if (qEnvironmentVariableIsSet("PHOTOLAB_REQUIRE_EXIFTOOL"))
                QFAIL("exiftool isn't installed, and PHOTOLAB_REQUIRE_EXIFTOOL requires it");
            QSKIP("exiftool isn't installed");
        }
        QProcess process;
        process.start(exiftool, {"-j", "-G1", "-a", out});
        QVERIFY(process.waitForFinished(30000));
        QCOMPARE(process.exitCode(), 0);
        const auto tags = QJsonDocument::fromJson(process.readAllStandardOutput()).array().first().toObject();
        const QList<std::pair<int, QString>> expected{
            {iptc::Headline, "XMP-photoshop:Headline"},
            {iptc::Sublocation, "XMP-iptcCore:Location"},
            {iptc::City, "XMP-photoshop:City"},
            {iptc::State, "XMP-photoshop:State"},
            {iptc::Country, "XMP-photoshop:Country"},
            {iptc::JobId, "XMP-photoshop:TransmissionReference"},
            {iptc::Instructions, "XMP-photoshop:Instructions"},
            {iptc::Credit, "XMP-photoshop:Credit"},
            {iptc::Source, "XMP-photoshop:Source"},
            {iptc::UsageTerms, "XMP-xmpRights:UsageTerms"},
            {iptc::ContactAddress, "XMP-iptcCore:CreatorAddress"},
            {iptc::ContactCity, "XMP-iptcCore:CreatorCity"},
            {iptc::ContactRegion, "XMP-iptcCore:CreatorRegion"},
            {iptc::ContactPostalCode, "XMP-iptcCore:CreatorPostalCode"},
            {iptc::ContactCountry, "XMP-iptcCore:CreatorCountry"},
            {iptc::ContactPhone, "XMP-iptcCore:CreatorWorkTelephone"},
            {iptc::ContactEmail, "XMP-iptcCore:CreatorWorkEmail"},
            {iptc::ContactWebsite, "XMP-iptcCore:CreatorWorkURL"},
        };
        QCOMPARE(expected.size(), qsizetype(iptc::FieldCount));
        for (const auto &[field, tag] : expected)
            QCOMPARE(tags.value(tag).toVariant().toString(), metadata.iptc[field]);
        for (const auto &tag : tags.keys())
            QVERIFY2(!tag.startsWith("IPTC:") && !tag.startsWith("Photoshop:"), qPrintable(tag));
    }

    void exportsOnlyTheIptcFieldsItIsGiven() {
        // Without the place names (as an export without the location gives them), the rest still go out.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString source = dir.filePath("plain.jpg");
        QCOMPARE(writeStampedPhoto(source, {}), QString());
        QFile file(source);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray encoded = file.readAll();
        ExportMetadata metadata;
        metadata.iptc = sampleIptc();
        for (int field = 0; field < iptc::FieldCount; ++field) {
            if (iptc::fields[field].location)
                metadata.iptc[field].clear();
        }
        const auto embedded = embedMetadata(encoded, metadata);
        QVERIFY2(embedded.ok, qPrintable(embedded.error));
        const QString out = dir.filePath("out.jpg");
        QFile output(out);
        QVERIFY(output.open(QIODevice::WriteOnly));
        output.write(embedded.bytes);
        output.close();
        const auto values = embeddedMetadata(out);
        for (int field = 0; field < iptc::FieldCount; ++field)
            QCOMPARE(values.contains(QLatin1String(iptc::fields[field].xmpKey)), !iptc::fields[field].location);
        // Without contact details there is no struct either.
        metadata = ExportMetadata{};
        metadata.iptc[iptc::Headline] = "Only a headline";
        const auto headline = embedMetadata(encoded, metadata);
        QVERIFY2(headline.ok, qPrintable(headline.error));
        QVERIFY(!headline.bytes.contains("CreatorContactInfo"));
    }
};

QTEST_GUILESS_MAIN(MetadataTests)
#include "metadata_tests.moc"
