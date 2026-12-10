// The Exiv2 metadata library.
#include <QFile>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QtConcurrent>
#include <QtTest>
#include <cmath>
#include <numeric>
#include <vector>
#include "metadata/metadata.h"
#include "metadata_fixtures.h"

using namespace photolab_test;

namespace {
bool near(const std::optional<double> &value, double expected) {
    return value && std::abs(*value - expected) < 1e-6;
}

QString text(const std::optional<int> &value) { return value ? QString::number(*value) : QString("unset"); }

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
        QVERIFY(!metadata.gpsLatitude && !metadata.gpsLongitude);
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

    void reportsUnreadableFilesWithoutThrowing() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString complete = dir.filePath("complete.jpg");
        STAMP(complete, completeMetadata());
        QFile source(complete);
        QVERIFY(source.open(QIODevice::ReadOnly));
        const QByteArray bytes = source.readAll();

        // Cut inside the EXIF segment: whatever Exiv2 makes of it, nothing from the cut-off part survives.
        const QString truncated = dir.filePath("truncated.jpg");
        QFile cut(truncated);
        QVERIFY(cut.open(QIODevice::WriteOnly) && cut.write(bytes.left(40)) == 40);
        cut.close();
        const auto partial = readSourceMetadata(truncated);
        QVERIFY2(partial.readOk || !partial.error.isEmpty(), qPrintable(describe(partial)));
        QVERIFY2(partial.capturedAt.isEmpty() && partial.make.isEmpty() && !partial.gpsLatitude,
                 qPrintable(describe(partial)));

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
};

QTEST_GUILESS_MAIN(MetadataTests)
#include "metadata_tests.moc"
