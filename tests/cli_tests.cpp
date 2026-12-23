// The photolab command line.
#include <QColorSpace>
#include <QDir>
#include <QDirIterator>
#include <QCryptographicHash>
#include <QDateTime>
#include <QLockFile>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQmlExpression>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QUuid>
#include <QTemporaryDir>
#include <QtTest>
#include <fcntl.h>
#include <tuple>
#include <algorithm>
#include <sys/stat.h>
#include "architecturefixture.h"
#include "editor/backend.h"
#include "editor/catalog.h"
#include "editor/exportpresets.h"
#include "editor/filepicker.h"
#include "editor/importcopy.h"
#include "editor/offlinepreview.h"
#include "imaging/develop.h"
#include "imaging/lensprofile.h"
#include "imaging/photo_io.h"
#include "metadata/metadata.h"
#include "platform/theme.h"
#include "ui/photoprovider.h"

#include "metadata_fixtures.h"
#include "test_helpers.h"

using namespace photolab_test;

class CliTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { QQuickStyle::setStyle("Basic"); }

    void cliHelpIsUnchanged() {
        // The help is built from the adjustment table; it reads exactly as it
        // did when it was written by hand.
        QFile expected(QFINDTESTDATA("fixtures/help.txt"));
        QVERIFY(expected.open(QIODevice::ReadOnly));
        const QByteArray text = expected.readAll();
        const QString executable = QDir(QCoreApplication::applicationDirPath()).filePath("photolab");
        QProcess process;
        process.start(executable, {"--help"});
        QVERIFY2(process.waitForFinished(10000), qPrintable(process.errorString()));
        QCOMPARE(process.exitCode(), 0);
        QCOMPARE(process.readAllStandardOutput(), text.trimmed() + '\n');
        process.start(executable, {"--help", "--json"});
        QVERIFY2(process.waitForFinished(10000), qPrintable(process.errorString()));
        QCOMPARE(process.exitCode(), 0);
        QCOMPARE(QJsonDocument::fromJson(process.readAllStandardOutput()).object().value("help").toString(),
                 QString::fromUtf8(text));
    }

    void cliReportsVersionCommitAndCatalogSchema() {
        // bin/deploy-local reads these fields to refuse installing an older build.
        const QString executable = QDir(QCoreApplication::applicationDirPath()).filePath("photolab");
        const QString schema = QString::number(catalogSchemaVersion());
        const QRegularExpression commit("^([0-9a-f]{7,40}(-dirty)?|unknown)$");
        QProcess process;
        process.start(executable, {"--version", "--json"});
        QVERIFY2(process.waitForFinished(10000), qPrintable(process.errorString()));
        QCOMPARE(process.exitCode(), 0);
        const auto version = QJsonDocument::fromJson(process.readAllStandardOutput()).object();
        QCOMPARE(version.value("version").toString(), QString("0.1.0"));
        QVERIFY2(commit.match(version.value("commit").toString()).hasMatch(),
                 qPrintable(version.value("commit").toString()));
        QCOMPARE(version.value("catalogVersion").toInt(), catalogSchemaVersion());
        QCOMPARE(version.value("exiv2").toString(), exiv2Version());
        QVERIFY(!exiv2Version().isEmpty());

        process.start(executable, {"--version"});
        QVERIFY2(process.waitForFinished(10000), qPrintable(process.errorString()));
        QCOMPARE(process.exitCode(), 0);
        QCOMPARE(QString::fromUtf8(process.readAllStandardOutput()),
                 QString("Photo Lab 0.1.0\nCommit: %1\nCatalog schema: %2\nExiv2: %3\n")
                     .arg(version.value("commit").toString(), schema, exiv2Version()));

        process.start(executable, {"catalog-version"});
        QVERIFY2(process.waitForFinished(10000), qPrintable(process.errorString()));
        QCOMPARE(process.exitCode(), 0);
        QCOMPARE(QString::fromUtf8(process.readAllStandardOutput()), schema + '\n');
        process.start(executable, {"catalog-version", "--json"});
        QVERIFY2(process.waitForFinished(10000), qPrintable(process.errorString()));
        QCOMPARE(process.exitCode(), 0);
        QCOMPARE(QJsonDocument::fromJson(process.readAllStandardOutput()).object().value("catalogVersion").toInt(),
                 catalogSchemaVersion());
        process.start(executable, {"catalog-version", "extra"});
        QVERIFY2(process.waitForFinished(10000), qPrintable(process.errorString()));
        QCOMPARE(process.exitCode(), 1);
    }

    void cliExportScalesExposureAndChecksRanges() {
        const QString fixture = QFINDTESTDATA("fixtures/oriented-alpha.avif");
        QVERIFY(!fixture.isEmpty());
        const QString executable = QDir(QCoreApplication::applicationDirPath()).filePath("photolab");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto run = [&](const QStringList &extra) {
            QProcess process;
            process.start(executable, QStringList{"export", fixture, dir.filePath("out.png"), "--overwrite"} + extra);
            process.waitForFinished(10000);
            return process.exitCode();
        };
        QCOMPARE(run({"--exposure", "3"}), 0);
        QCOMPARE(run({"--exposure", "3.01"}), 1);
        QCOMPARE(run({"--exposure", "-3", "--contrast", "-100", "--glow", "100"}), 0);
        QCOMPARE(run({"--contrast", "101"}), 1);
        QCOMPARE(run({"--grain", "-1"}), 1);
        QCOMPARE(run({"--sharpness", "1"}), 1);
        // Point curves (issue #13).
        QCOMPARE(run({"--curve-rgb", "0:0,64:50,192:210,255:255", "--curve-blue", "0:20,255:235"}), 0);
        for (const char *bad : {"0:0", "0:0,300:5", "64:0,32:9", "a:b,255:255", "0:0;255:255"})
            QCOMPARE(run({"--curve-red", bad}), 1);
        QCOMPARE(run({"--curve-luma", "0:0,255:255"}), 1);
        // Auto tone (issue #13): an export option; the tone flags given win over it.
        const auto contents = [&] {
            QFile file(dir.filePath("out.png"));
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        };
        QCOMPARE(run({"--auto-tone"}), 0);
        const QByteArray toned = contents();
        QCOMPARE(run({}), 0);
        const QByteArray plain = contents();
        QVERIFY(!toned.isEmpty() && !plain.isEmpty() && toned != plain);
        QCOMPARE(run({"--auto-tone", "--exposure", "0", "--highlights", "0", "--shadows", "0", "--whites", "0",
                      "--blacks", "0"}), 0);
        const QByteArray overridden = contents();
        QCOMPARE(overridden, plain);
        // Auto tone judges INPUT as cropped: a dark corner of a bright photo, cropped, is lifted.
        {
            QImage scene(200, 200, QImage::Format_RGB32);
            for (int y = 0; y < 200; ++y)
                for (int x = 0; x < 200; ++x) {
                    const int g = x < 50 && y < 50 ? 10 + x : 200 + x / 8;
                    scene.setPixel(x, y, qRgb(g, g, g));
                }
            const QString input = dir.filePath("scene.png"), out = dir.filePath("corner.png");
            QVERIFY(scene.save(input));
            const auto mean = [&](const QStringList &extra) {
                QProcess process;
                process.start(executable, QStringList{"export", input, out, "--overwrite", "--crop", "0,0,50,50"} + extra);
                process.waitForFinished(10000);
                const QImage image(out);
                double sum = 0;
                for (int y = 0; y < image.height(); ++y)
                    for (int x = 0; x < image.width(); ++x)
                        sum += qGray(image.pixel(x, y));
                return process.exitCode() == 0 && !image.isNull() ? sum / (image.width() * image.height()) : -1.0;
            };
            const double plainCorner = mean({}), tonedCorner = mean({"--auto-tone"});
            QVERIFY2(plainCorner >= 0 && tonedCorner > plainCorner + 30,
                     qPrintable(QString("%1 -> %2").arg(plainCorner).arg(tonedCorner)));
        }
        QProcess check;
        check.start(executable, {"check", fixture, "--auto-tone"});
        check.waitForFinished(10000);
        QCOMPARE(check.exitCode(), 1);
    }

    // Issue #19: the detail options, with the radius in pixels, develop exactly as the editor does.
    void cliExportSharpensAndReducesNoise() {
        const QString executable = QDir(QCoreApplication::applicationDirPath()).filePath("photolab");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QImage scene(160, 100, QImage::Format_RGB32);
        for (int y = 0; y < scene.height(); ++y)
            for (int x = 0; x < scene.width(); ++x) {
                const int level = (x < 80 ? 70 : 180) + (x * 7 + y * 13) % 9 - 4;
                scene.setPixel(x, y, qRgb(level + (x % 3) * 5, level, level - (y % 3) * 5));
            }
        const QString input = dir.filePath("scene.png"), out = dir.filePath("out.png");
        QVERIFY(scene.save(input));
        const auto run = [&](const QStringList &extra) {
            QProcess process;
            process.start(executable, QStringList{"export", input, out, "--overwrite"} + extra);
            process.waitForFinished(10000);
            return process.exitCode();
        };
        QCOMPARE(run({"--sharpen-amount", "80", "--sharpen-radius", "0.5", "--sharpen-masking", "30",
                      "--noise-reduction", "40", "--color-noise-reduction", "60"}), 0);
        Adjustments edits;
        edits.values[Adjustments::SharpenAmount] = 80;
        edits.values[Adjustments::SharpenRadius] = -5;
        edits.values[Adjustments::SharpenMasking] = 30;
        edits.values[Adjustments::NoiseReduction] = 40;
        edits.values[Adjustments::ColorNoiseReduction] = 60;
        const QImage expected = developPhoto(readPhoto(input), edits).convertToFormat(QImage::Format_RGB888);
        QCOMPARE(QImage(out).convertToFormat(QImage::Format_RGB888), expected);
        QVERIFY(expected != scene.convertToFormat(QImage::Format_RGB888));
        QCOMPARE(run({"--sharpen-radius", "3"}), 0);
        for (const char *bad : {"0.4", "3.1"})
            QCOMPARE(run({"--sharpen-radius", bad}), 1);
        QCOMPARE(run({"--sharpen-amount", "151"}), 1);
        QCOMPARE(run({"--noise-reduction", "-1"}), 1);
        QCOMPARE(run({"--color-noise-reduction", "101"}), 1);
    }

    // Issue #18 slice 3: --lens-profile auto develops through the profile matching INPUT's EXIF, as
    // the editor's Apply profile does, and reports it; an unknown lens gets the manual corrections
    // only, with a note; a DNG refuses a profile.
    void cliExportAppliesTheLensProfile() {
        const QString executable = QDir(QCoreApplication::applicationDirPath()).filePath("photolab");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QImage scene(300, 200, QImage::Format_RGB32);
        for (int y = 0; y < scene.height(); ++y)
            for (int x = 0; x < scene.width(); ++x)
                scene.setPixel(x, y, (x / 12 + y / 12) % 2 ? qRgb(200, 180, 160) : qRgb(40, 60, 80));
        const QList<photolab_test::MetadataValue> camera{{"Exif.Image.Make", "Canon"},
                                                         {"Exif.Image.Model", "Canon EOS 5D Mark II"},
                                                         {"Exif.Photo.FocalLength", "50/1"},
                                                         {"Exif.Photo.FNumber", "28/10"}};
        const QString known = dir.filePath("known.png"), unknown = dir.filePath("unknown.png"), out = dir.filePath("out.png");
        QVERIFY(scene.save(known) && scene.save(unknown));
        QCOMPARE(photolab_test::stampPhoto(known, camera + QList<photolab_test::MetadataValue>{{"Exif.Photo.LensModel", "EF50mm f/1.8 II"}}),
                 QString());
        QCOMPARE(photolab_test::stampPhoto(unknown, camera + QList<photolab_test::MetadataValue>{{"Exif.Photo.LensModel", "Some Unknown 50mm f/1.8"}}),
                 QString());
        const auto run = [&](const QString &from, const QString &to, const QStringList &extra) {
            QProcess process;
            process.start(executable, QStringList{"export", from, to, "--overwrite", "--json"} + extra);
            process.waitForFinished(30000);
            return std::pair{process.exitCode(),
                             QJsonDocument::fromJson(process.readAllStandardOutput() + process.readAllStandardError()).object()};
        };
        const auto applied = run(known, out, {"--lens-profile", "auto", "--lens-distortion", "10"});
        QCOMPARE(applied.first, 0);
        const auto report = applied.second.value("lensProfile").toObject();
        QCOMPARE(report.value("model").toString(), QString("Canon EF 50mm f/1.8 MkII"));
        QCOMPARE(report.value("match").toString(), QString("exact"));
        QCOMPARE(report.value("focalLength").toDouble(), 50.0);
        QCOMPARE(report.value("aperture").toDouble(), 2.8);
        QVERIFY(!applied.second.contains("lensProfileNote"));
        Adjustments edits;
        edits.values[Adjustments::LensDistortion] = 10;
        edits.lensProfile = lensprofile::match("Canon", "Canon EOS 5D Mark II", "EF50mm f/1.8 II", 50.0, 2.8).choice;
        QVERIFY(!edits.lensProfile.isEmpty());
        const QImage expected = developPhoto(readPhoto(known), edits).convertToFormat(QImage::Format_RGB888);
        QCOMPARE(QImage(out).convertToFormat(QImage::Format_RGB888), expected);
        Adjustments manual;
        manual.values[Adjustments::LensDistortion] = 10;
        const QImage manualOnly = developPhoto(readPhoto(known), manual).convertToFormat(QImage::Format_RGB888);
        QVERIFY(expected != manualOnly);
        // none, given or not, applies no profile; given, the report says so.
        const auto none = run(known, out, {"--lens-profile", "none", "--lens-distortion", "10"});
        QCOMPARE(none.first, 0);
        QVERIFY(none.second.contains("lensProfile") && none.second.value("lensProfile").isNull());
        QCOMPARE(QImage(out).convertToFormat(QImage::Format_RGB888), manualOnly);
        QVERIFY(!run(known, out, {"--lens-distortion", "10"}).second.contains("lensProfile"));
        // An unknown lens: the manual corrections alone, and a note.
        const auto unmatched = run(unknown, out, {"--lens-profile", "auto", "--lens-distortion", "10"});
        QCOMPARE(unmatched.first, 0);
        QVERIFY(unmatched.second.value("lensProfile").isNull());
        QCOMPARE(unmatched.second.value("lensProfileNote").toString(),
                 QString("No lens profile was applied: none matches Some Unknown 50mm f/1.8."));
        QCOMPARE(QImage(out).convertToFormat(QImage::Format_RGB888), manualOnly);
        // A profile with nothing to correct at the photo's setting (only vignetting, no f-number).
        const QString flat = dir.filePath("flat.png");
        QVERIFY(scene.save(flat));
        QCOMPARE(photolab_test::stampPhoto(flat, {{"Exif.Photo.LensModel", "Canon Lens FL 135mm F3.5"}, {"Exif.Photo.FocalLength", "135/1"}}),
                 QString());
        const auto nothing = run(flat, out, {"--lens-profile", "auto"});
        QCOMPARE(nothing.first, 0);
        QVERIFY(nothing.second.value("lensProfile").isNull());
        QCOMPARE(nothing.second.value("lensProfileNote").toString(),
                 QString("No lens profile was applied: Canon Lens FL 135mm F3.5 has nothing to correct at the photo's focal "
                         "length and aperture."));
        // The text report names the profile.
        QProcess text;
        text.start(executable, {"export", known, out, "--overwrite", "--lens-profile", "auto"});
        QVERIFY(text.waitForFinished(30000));
        QCOMPARE(QString::fromUtf8(text.readAllStandardOutput()),
                 QString("300 × 200\nLens profile: Canon EF 50mm f/1.8 MkII (exact match, 50 mm, f/2.8)\n"));
        QCOMPARE(run(known, out, {"--lens-profile", "on"}).first, 1);
        // A DNG keeps the sensor data, which a profile would warp.
        const QString raw = dir.filePath("camera.dng"), dng = dir.filePath("out.dng");
        QVERIFY(writeSyntheticDng(raw));
        QCOMPARE(photolab_test::stampPhoto(raw, camera + QList<photolab_test::MetadataValue>{{"Exif.Photo.LensModel", "EF50mm f/1.8 II"}}),
                 QString());
        const auto refused = run(raw, dng, {"--lens-profile", "auto"});
        QCOMPARE(refused.first, 1);
        QVERIFY2(refused.second.value("error").toString().startsWith("A DNG can't keep a lens profile."),
                 qPrintable(refused.second.value("error").toString()));
        QVERIFY(!QFile::exists(dng));
    }

    // Issue #18 slice 1: the lens options develop exactly as the editor does, refuse values out of
    // range, auto tone judges the corrected photo, and a DNG refuses distortion and fringes but
    // records vignetting.
    void cliExportCorrectsTheLens() {
        const QString executable = QDir(QCoreApplication::applicationDirPath()).filePath("photolab");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QImage scene(160, 100, QImage::Format_RGB32);
        for (int y = 0; y < scene.height(); ++y)
            for (int x = 0; x < scene.width(); ++x)
                scene.setPixel(x, y, (x / 10 + y / 10) % 2 ? qRgb(200, 180, 160) : qRgb(40, 60, 80));
        const QString input = dir.filePath("scene.png"), out = dir.filePath("out.png");
        QVERIFY(scene.save(input));
        const auto run = [&](const QString &from, const QString &to, const QStringList &extra) {
            QProcess process;
            process.start(executable, QStringList{"export", from, to, "--overwrite", "--json"} + extra);
            process.waitForFinished(30000);
            return std::pair{process.exitCode(),
                             QJsonDocument::fromJson(process.readAllStandardOutput() + process.readAllStandardError()).object()};
        };
        QCOMPARE(run(input, out, {"--lens-distortion", "-40", "--lens-vignetting", "30", "--lens-vignetting-midpoint", "20",
                                  "--fringe-red-cyan", "50", "--fringe-blue-yellow", "-50", "--rotate", "90"}).first, 0);
        Adjustments edits;
        edits.values[Adjustments::LensDistortion] = -40;
        edits.values[Adjustments::LensVignetting] = 30;
        edits.values[Adjustments::LensVignettingMidpoint] = 20;
        edits.values[Adjustments::FringeRedCyan] = 50;
        edits.values[Adjustments::FringeBlueYellow] = -50;
        edits.rotation = 1;
        const QImage expected = developPhoto(readPhoto(input), edits).convertToFormat(QImage::Format_RGB888);
        QCOMPARE(QImage(out).convertToFormat(QImage::Format_RGB888), expected);
        QVERIFY(expected != scene.transformed(QTransform().rotate(90)).convertToFormat(QImage::Format_RGB888));
        for (const auto &bad : {QStringList{"--lens-distortion", "101"}, QStringList{"--lens-vignetting", "-101"},
                                QStringList{"--lens-vignetting-midpoint", "-1"}, QStringList{"--fringe-red-cyan", "x"}})
            QCOMPARE(run(input, out, bad).first, 1);
        QCOMPARE(run(input, out, {"--lens-distortion", "30", "--auto-tone"}).first, 0);

        const QString raw = dir.filePath("camera.dng"), dng = dir.filePath("out.dng");
        QVERIFY(writeSyntheticDng(raw));
        for (const char *flag : {"--lens-distortion", "--fringe-red-cyan", "--fringe-blue-yellow"}) {
            const auto refused = run(raw, dng, {flag, "10"});
            QCOMPARE(refused.first, 1);
            QVERIFY(refused.second.value("error").toString().startsWith("A DNG can't keep distortion or fringe corrections."));
            QVERIFY(!QFile::exists(dng));
        }
        QCOMPARE(run(raw, dng, {"--lens-vignetting", "25"}).first, 0);
        QVERIFY(readDng(dng).xmp.contains("photolab:lensVignetting=\"25\""));
        // Defringe (slice 2) develops as the editor does, and a DNG only records it.
        QImage fringed(80, 40, QImage::Format_RGB32);
        for (int y = 0; y < 40; ++y)
            for (int x = 0; x < 80; ++x)
                fringed.setPixel(x, y, x < 38 ? qRgb(20, 20, 20) : x < 41 ? QColor::fromHsv(285, 180, 170).rgb() : qRgb(235, 235, 235));
        const QString fringedInput = dir.filePath("fringed.png");
        QVERIFY(fringed.save(fringedInput));
        QCOMPARE(run(fringedInput, out, {"--defringe-purple", "80", "--defringe-purple-hue", "-10", "--defringe-green", "30",
                                         "--defringe-green-hue", "20"}).first, 0);
        Adjustments defringed;
        defringed.values[Adjustments::DefringePurple] = 80;
        defringed.values[Adjustments::DefringePurpleHue] = -10;
        defringed.values[Adjustments::DefringeGreen] = 30;
        defringed.values[Adjustments::DefringeGreenHue] = 20;
        const QImage expectedDefringe = developPhoto(readPhoto(fringedInput), defringed).convertToFormat(QImage::Format_RGB888);
        QCOMPARE(QImage(out).convertToFormat(QImage::Format_RGB888), expectedDefringe);
        QVERIFY(expectedDefringe != fringed.convertToFormat(QImage::Format_RGB888));
        for (const auto &bad : {QStringList{"--defringe-purple", "-1"}, QStringList{"--defringe-green", "101"},
                                QStringList{"--defringe-green-hue", "-101"}})
            QCOMPARE(run(fringedInput, out, bad).first, 1);
        QCOMPARE(run(raw, dng, {"--defringe-purple", "40"}).first, 0);
        QVERIFY(readDng(dng).xmp.contains("photolab:defringePurple=\"40\""));
    }

    // Issue #237: the calibration flags develop exactly as the editor does, for any photo and through a
    // camera profile, refuse values out of range, and at 0 write byte for byte the export without them
    // (JPEG, PNG, and a 16-bit TIFF). A RAW-preserving DNG records them in its XMP, under Photo Lab's
    // keys and Camera Raw's calibration names, for reference.
    void cliExportCalibrates() {
        const QString executable = QDir(QCoreApplication::applicationDirPath()).filePath("photolab");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString input = dir.filePath("chart.png"), out = dir.filePath("out.png");
        QVERIFY(calibrationChart().save(input));
        const auto run = [&](const QString &from, const QString &to, const QStringList &extra) {
            QProcess process;
            process.start(executable, QStringList{"export", from, to, "--overwrite", "--json"} + extra);
            process.waitForFinished(30000);
            return std::pair{process.exitCode(),
                             QJsonDocument::fromJson(process.readAllStandardOutput() + process.readAllStandardError()).object()};
        };
        const QStringList flags{"--shadow-tint", "-30", "--red-primary-hue", "40", "--red-primary-saturation", "-20",
                                "--green-primary-hue", "-100", "--green-primary-saturation", "60",
                                "--blue-primary-hue", "100", "--blue-primary-saturation", "-100"};
        Adjustments edits;
        edits.values[Adjustments::ShadowTint] = -30;
        edits.values[Adjustments::RedPrimaryHue] = 40;
        edits.values[Adjustments::RedPrimarySaturation] = -20;
        edits.values[Adjustments::GreenPrimaryHue] = -100;
        edits.values[Adjustments::GreenPrimarySaturation] = 60;
        edits.values[Adjustments::BluePrimaryHue] = 100;
        edits.values[Adjustments::BluePrimarySaturation] = -100;
        QCOMPARE(run(input, out, flags + QStringList{"--exposure", "0.3"}).first, 0);
        edits.values[Adjustments::Exposure] = 30;
        const QImage expected = developPhoto(readPhoto(input), edits).convertToFormat(QImage::Format_RGB888);
        QCOMPARE(QImage(out).convertToFormat(QImage::Format_RGB888), expected);
        QVERIFY(expected != calibrationChart().convertToFormat(QImage::Format_RGB888));
        for (const auto &bad : {QStringList{"--shadow-tint", "101"}, QStringList{"--red-primary-hue", "-101"},
                                QStringList{"--blue-primary-saturation", "x"}})
            QCOMPARE(run(input, out, bad).first, 1);
        QCOMPARE(run(input, out, flags + QStringList{"--auto-tone"}).first, 0);

        // At 0, the export holds exactly the bytes it did without them.
        QStringList zeros;
        for (int c = firstCalibrationControl(); c < Adjustments::Count; ++c)
            zeros << QLatin1String(adjustmentTable[c].flag) << "0";
        for (const auto &[name, extra] : {std::pair{"plain.jpg", QStringList{}}, std::pair{"plain.png", QStringList{"--contrast", "20"}},
                                          std::pair{"plain.tif", QStringList{"--bit-depth", "16", "--grain", "30", "--vibrance", "40"}}}) {
            const QString plain = dir.filePath(name), zeroed = dir.filePath(QString("zero-") + name);
            QCOMPARE(run(input, plain, extra).first, 0);
            QCOMPARE(run(input, zeroed, extra + zeros).first, 0);
            QFile a(plain), b(zeroed);
            QVERIFY(a.open(QIODevice::ReadOnly) && b.open(QIODevice::ReadOnly));
            QCOMPARE(b.readAll(), a.readAll());
        }

        // A camera RAW of the chart, through a camera profile and calibrated.
        SyntheticDng camera;
        camera.width = 128;
        camera.height = 32;
        camera.scene = calibrationCameraChart();
        const QString raw = dir.filePath("camera.dng"), dcp = dir.filePath("camera.dcp");
        QVERIFY(writeSyntheticDng(raw, camera));
        const QByteArray profileBytes = syntheticDcp({{50721, {10, {1, -0.3, -0.1, -0.4, 1.3, 0.1, -0.1, 0.2, 0.6}, {}}},
                                                      {50778, {3, {21}, {}}}});
        QVERIFY(write(dcp, profileBytes));
        QCOMPARE(run(raw, out, flags + QStringList{"--camera-profile", dcp}).first, 0);
        const ProfileRead profile = readProfile(profileBytes);
        edits.values[Adjustments::Exposure] = 0;
        QCOMPARE(QImage(out).convertToFormat(QImage::Format_RGB888),
                 developPhoto(readPhoto(raw, true, false, ExportProfile::SRgb, &profile), edits)
                     .convertToFormat(QImage::Format_RGB888));

        // A DNG records it, and at 0 holds neither its keys nor Camera Raw settings: the bytes it did
        // without them.
        const QString dng = dir.filePath("out.dng"), zeroDng = dir.filePath("zero.dng");
        QCOMPARE(run(raw, dng, {}).first, 0);
        QCOMPARE(run(raw, zeroDng, zeros).first, 0);
        QFile plainDng(dng), zeroedDng(zeroDng);
        QVERIFY(plainDng.open(QIODevice::ReadOnly) && zeroedDng.open(QIODevice::ReadOnly));
        QCOMPARE(zeroedDng.readAll(), plainDng.readAll());
        QVERIFY(!readDng(dng).xmp.contains("crs:"));
        QVERIFY(readDng(dng).xmp.contains("photolab:exposure=\"0\""));
        for (int c = firstCalibrationControl(); c < Adjustments::Count; ++c)
            QVERIFY2(!readDng(dng).xmp.contains(QByteArray("photolab:") + adjustmentTable[c].key + "="), adjustmentTable[c].key);
        // One set writes its own key, and every Camera Raw calibration setting.
        QCOMPARE(run(raw, dng, {"--shadow-tint", "-5"}).first, 0);
        for (const char *recorded : {"photolab:shadowTint=\"-5\"", "crs:ShadowTint=\"-5\"", "crs:RedHue=\"0\"",
                                     "crs:BlueSaturation=\"0\""})
            QVERIFY2(readDng(dng).xmp.contains(recorded), recorded);
        QVERIFY(!readDng(dng).xmp.contains("photolab:redPrimaryHue="));
        for (const bool metadata : {false, true}) {
            const auto written = run(raw, dng, flags + (metadata ? QStringList{"--include-metadata"} : QStringList{}));
            QVERIFY2(written.first == 0, qPrintable(written.second.value("error").toString()));
            const DngRead read = readDng(dng);
            QVERIFY(read.ok);
            for (const char *recorded : {"photolab:shadowTint=\"-30\"", "photolab:redPrimaryHue=\"40\"",
                                         "photolab:bluePrimarySaturation=\"-100\"",
                                         "xmlns:crs=\"http://ns.adobe.com/camera-raw-settings/1.0/\"",
                                         "crs:ShadowTint=\"-30\"", "crs:RedHue=\"40\"", "crs:RedSaturation=\"-20\"",
                                         "crs:GreenHue=\"-100\"", "crs:GreenSaturation=\"60\"", "crs:BlueHue=\"100\"",
                                         "crs:BlueSaturation=\"-100\""})
                QVERIFY2(read.xmp.contains(recorded), recorded);
            // Recorded, not applied: the sensor data develops as the original's.
            QCOMPARE(readPhoto(dng), readPhoto(raw));
        }
    }

    // Issue #17 slice 2: --flip mirrors exactly, --straighten crops to the largest of the photo's
    // aspect inside it, a crop past the straightened photo is refused, and a DNG refuses straighten
    // but keeps a flip.
    void cliExportStraightensAndFlips() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString executable = QDir(QCoreApplication::applicationDirPath()).filePath("photolab");
        QImage photo(60, 40, QImage::Format_RGB32);
        photo.fill(Qt::black);
        photo.setPixelColor(2, 1, Qt::red);
        const QString input = dir.filePath("photo.png"), out = dir.filePath("out.png");
        QVERIFY(photo.save(input));
        const auto run = [&](const QString &from, const QString &to, const QStringList &extra) {
            QProcess process;
            process.start(executable, QStringList{"export", from, to, "--overwrite", "--json"} + extra);
            process.waitForFinished(30000);
            return std::pair{process.exitCode(),
                             QJsonDocument::fromJson(process.readAllStandardOutput() + process.readAllStandardError()).object()};
        };
        QCOMPARE(run(input, out, {"--flip", "horizontal"}).first, 0);
        QCOMPARE(QImage(out).pixelColor(57, 1), QColor(Qt::red));
        QCOMPARE(run(input, out, {"--flip", "both"}).first, 0);
        QCOMPARE(QImage(out).pixelColor(57, 38), QColor(Qt::red));
        QCOMPARE(run(input, out, {"--flip", "vertical", "--rotate", "90"}).first, 0);
        QCOMPARE(QImage(out).size(), QSize(40, 60));
        for (const char *bad : {"sideways", "h", ""})
            QCOMPARE(run(input, out, {"--flip", bad}).first, 1);

        const auto straightened = run(input, out, {"--straighten", "5"});
        QCOMPARE(straightened.first, 0);
        const QRect expected = constrainCrop({}, QSize(60, 40), 50);
        QCOMPARE(QImage(out).size(), expected.size());
        QCOMPARE(straightened.second.value("width").toInt(), expected.width());
        QCOMPARE(run(input, out, {"--straighten", "-45"}).first, 0);
        for (const char *bad : {"45.1", "-46", "1.25", "x"})
            QCOMPARE(run(input, out, {"--straighten", bad}).first, 1);
        // A crop is measured on the straightened photo and must lie inside it.
        QCOMPARE(run(input, out, {"--straighten", "5", "--crop", "20,10,20,20"}).first, 0);
        QCOMPARE(QImage(out).size(), QSize(20, 20));
        const auto outside = run(input, out, {"--straighten", "5", "--crop", "0,0,60,40"});
        QCOMPARE(outside.first, 1);
        QCOMPARE(outside.second.value("error").toString(), QString("Crop extends past the straightened or tilted photo."));

        const QString raw = dir.filePath("camera.dng"), dng = dir.filePath("out.dng");
        QVERIFY(writeSyntheticDng(raw));
        const auto refused = run(raw, dng, {"--straighten", "2"});
        QCOMPARE(refused.first, 1);
        QVERIFY(refused.second.value("error").toString().startsWith("A DNG can't keep straighten or perspective."));
        QVERIFY(!QFile::exists(dng));
        QCOMPARE(run(raw, dng, {"--flip", "horizontal"}).first, 0);
        const DngRead flipped = readDng(dng);
        QVERIFY(flipped.ok);
        QCOMPARE(flipped.orientation, quint16(2));
        QVERIFY(flipped.xmp.contains("photolab:flipHorizontal=\"true\"") && !flipped.xmp.contains("flipVertical"));
    }

    // Issue #17 slice 3: --perspective-vertical and -horizontal correct the tilted architecture
    // fixture upright, refuse values out of range, keep a given crop inside, and a DNG refuses them.
    void cliExportCorrectsPerspective() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString executable = QDir(QCoreApplication::applicationDirPath()).filePath("photolab");
        const QSize size(480, 360);
        const auto fixture = architectureFixture(size, {28, -46, 15});
        const QString input = dir.filePath("facade.png"), out = dir.filePath("out.png");
        QVERIFY(fixture.photo.save(input));
        const auto run = [&](const QString &from, const QString &to, const QStringList &extra) {
            QProcess process;
            process.start(executable, QStringList{"export", from, to, "--overwrite", "--json"} + extra);
            process.waitForFinished(30000);
            return std::pair{process.exitCode(),
                             QJsonDocument::fromJson(process.readAllStandardOutput() + process.readAllStandardError()).object()};
        };
        const PhotoWarp solved = solveGuides(fixture.guides, QSizeF(size), {}, {true, true, true});
        const QStringList flags{"--straighten", QString::number(solved.straighten / 10.0, 'f', 1),
                                "--perspective-vertical", QString::number(solved.vertical),
                                "--perspective-horizontal", QString::number(solved.horizontal)};
        QCOMPARE(run(input, out, flags).first, 0);
        const QImage corrected(out);
        QCOMPARE(corrected.size(), constrainCrop({}, size, solved).size());
        QList<QPointF> found;
        for (const QColor &color : fixture.colors)
            found << colorCentroid(corrected, color);
        QVERIFY2(qAbs(found[0].x() - found[2].x()) < 1.5 && qAbs(found[1].x() - found[3].x()) < 1.5 &&
                     qAbs(found[0].y() - found[1].y()) < 1.5 && qAbs(found[2].y() - found[3].y()) < 1.5,
                 qPrintable(QString("%1,%2 %3,%4 %5,%6 %7,%8").arg(found[0].x()).arg(found[0].y()).arg(found[1].x())
                                .arg(found[1].y()).arg(found[2].x()).arg(found[2].y()).arg(found[3].x()).arg(found[3].y())));
        for (const char *bad : {"101", "-101", "2.5", "x", ""})
            QCOMPARE(run(input, out, {"--perspective-vertical", bad}).first, 1);
        QCOMPARE(run(input, out, {"--perspective-horizontal", "-100"}).first, 0);
        // A crop is measured on the tilted photo and must lie inside it.
        QCOMPARE(run(input, out, {"--perspective-vertical", "50", "--crop", "200,150,80,60"}).first, 0);
        QCOMPARE(QImage(out).size(), QSize(80, 60));
        const auto outside = run(input, out, {"--perspective-vertical", "50", "--crop", "0,0,480,360"});
        QCOMPARE(outside.first, 1);
        QCOMPARE(outside.second.value("error").toString(), QString("Crop extends past the straightened or tilted photo."));
        const QString raw = dir.filePath("camera.dng"), dng = dir.filePath("out.dng");
        QVERIFY(writeSyntheticDng(raw));
        const auto refused = run(raw, dng, {"--perspective-horizontal", "3"});
        QCOMPARE(refused.first, 1);
        QVERIFY(refused.second.value("error").toString().startsWith("A DNG can't keep straighten or perspective."));
        QVERIFY(!QFile::exists(dng));
    }

    // Issue #21: --glow-style takes a style's name, and with --glow-spread and --glow-warmth shapes the
    // glow; none of them does anything without --glow.
    void cliExportTakesGlowStyles() {
        const QString executable = QDir(QCoreApplication::applicationDirPath()).filePath("photolab");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QImage scene(120, 80, QImage::Format_RGB32);
        for (int y = 0; y < 80; ++y)
            for (int x = 0; x < 120; ++x)
                scene.setPixel(x, y, x >= 50 && x < 70 && y >= 30 && y < 50 ? qRgb(255, 255, 255) : qRgb(30, 30, 30));
        const QString input = dir.filePath("scene.png"), out = dir.filePath("out.png");
        QVERIFY(scene.save(input));
        QString error;
        const auto run = [&](const QStringList &extra) {
            QProcess process;
            process.start(executable, QStringList{"export", input, out, "--overwrite"} + extra);
            process.waitForFinished(10000);
            error = QString::fromUtf8(process.readAllStandardError()).trimmed();
            return process.exitCode() == 0 ? QImage(out).convertToFormat(QImage::Format_RGB32) : QImage();
        };
        const QImage plain = run({});
        const QImage glow = run({"--glow", "80"});
        QVERIFY(!plain.isNull() && glow != plain);
        QCOMPARE(run({"--glow", "80", "--glow-style", "glow"}), glow);
        QList<QImage> styled{glow};
        for (const char *style : {"bloom", "halation", "diffusion"}) {
            const QImage image = run({"--glow", "80", "--glow-style", style});
            QVERIFY2(!image.isNull() && !styled.contains(image), style);
            styled << image;
        }
        // Halation's fringe is red.
        const QRgb fringe = run({"--glow", "80", "--glow-style", "halation"}).pixel(70, 40);
        QVERIFY(qRed(fringe) > qBlue(fringe) + 10);
        const QImage spread = run({"--glow", "80", "--glow-spread", "100"});
        QVERIFY(!spread.isNull() && spread != glow);
        QVERIFY(qRed(spread.pixel(82, 40)) > qRed(glow.pixel(82, 40)));
        const QImage warm = run({"--glow", "80", "--glow-warmth", "100"});
        QVERIFY(qRed(warm.pixel(70, 40)) > qBlue(warm.pixel(70, 40)) + 10);
        QCOMPARE(run({"--glow-style", "diffusion", "--glow-spread", "50", "--glow-warmth", "-50"}), plain);
        for (const char *bad : {"Bloom", "1", "0", "mist", ""}) {
            QVERIFY2(run({"--glow", "80", "--glow-style", bad}).isNull(), bad);
            QCOMPARE(error, QString("The glow style must be glow, bloom, halation, or diffusion."));
        }
        QVERIFY(run({"--glow-spread", "101"}).isNull());
        QVERIFY(run({"--glow-warmth", "-101"}).isNull());
    }

    // Issue #21 slice 2: the grain's and vignette's refinement flags change the export, do nothing
    // without --grain or --vignette, render the same twice, and refuse values out of range.
    void cliExportTakesGrainAndVignetteRefinements() {
        const QString executable = QDir(QCoreApplication::applicationDirPath()).filePath("photolab");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QImage gray(300, 200, QImage::Format_RGB32);
        gray.fill(qRgb(140, 140, 140));
        const QString input = dir.filePath("gray.png"), out = dir.filePath("out.png");
        QVERIFY(gray.save(input));
        QString error;
        const auto run = [&](const QStringList &extra) {
            QProcess process;
            process.start(executable, QStringList{"export", input, out, "--overwrite"} + extra);
            process.waitForFinished(10000);
            error = QString::fromUtf8(process.readAllStandardError()).trimmed();
            return process.exitCode() == 0 ? QImage(out).convertToFormat(QImage::Format_RGB32) : QImage();
        };
        const QImage plain = run({});
        QVERIFY(!plain.isNull());
        const QImage vignette = run({"--vignette", "-80"});
        QVERIFY(vignette != plain);
        // A later midpoint leaves more of the frame alone; a circle darkens the wide frame's left and
        // right edges more than its top and bottom.
        const QImage later = run({"--vignette", "-80", "--vignette-midpoint", "100"});
        QVERIFY(qGreen(later.pixel(60, 40)) > qGreen(vignette.pixel(60, 40)));
        const QImage round = run({"--vignette", "-80", "--vignette-roundness", "100"});
        QVERIFY(qGreen(round.pixel(0, 100)) + 10 < qGreen(round.pixel(150, 0)));
        const QImage soft = run({"--vignette", "-80", "--vignette-feather", "100"});
        QVERIFY(!soft.isNull() && soft != vignette);
        const QImage grain = run({"--grain", "50"});
        QVERIFY(grain != plain);
        for (const auto &extra : {QStringList{"--grain-size", "80"}, QStringList{"--grain-roughness", "-100"}}) {
            const QImage refined = run(QStringList{"--grain", "50"} + extra);
            QVERIFY2(!refined.isNull() && refined != grain, qPrintable(extra.join(' ')));
            QCOMPARE(run(QStringList{"--grain", "50"} + extra), refined);
        }
        QCOMPARE(run({"--grain-size", "50", "--grain-roughness", "50", "--vignette-midpoint", "-50",
                      "--vignette-roundness", "-50", "--vignette-feather", "50"}),
                 plain);
        for (const char *flag : {"--grain-size", "--grain-roughness", "--vignette-midpoint", "--vignette-roundness",
                                 "--vignette-feather"}) {
            QVERIFY2(run({flag, "101"}).isNull(), flag);
            QVERIFY2(run({flag, "-101"}).isNull(), flag);
            QVERIFY2(!run({flag, "-100"}).isNull(), flag);
        }
    }

    // Issue #14: the color mixer's flags change one range, and --auto-tone leaves them as given.
    void cliExportMixesColors() {
        const QString executable = QDir(QCoreApplication::applicationDirPath()).filePath("photolab");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QImage swatches(40, 20, QImage::Format_RGB32);
        for (int y = 0; y < 20; ++y)
            for (int x = 0; x < 40; ++x)
                swatches.setPixel(x, y, x < 20 ? qRgb(200, 40, 40) : qRgb(40, 60, 200));
        const QString input = dir.filePath("swatches.png"), out = dir.filePath("out.png");
        QVERIFY(swatches.save(input));
        const auto run = [&](const QStringList &extra) {
            QProcess process;
            process.start(executable, QStringList{"export", input, out, "--overwrite"} + extra);
            process.waitForFinished(10000);
            return process.exitCode() == 0 ? QImage(out) : QImage();
        };
        const auto spread = [](QRgb c) {
            return std::max({qRed(c), qGreen(c), qBlue(c)}) - std::min({qRed(c), qGreen(c), qBlue(c)});
        };
        const QImage gray = run({"--red-saturation", "-100"});
        QVERIFY(!gray.isNull());
        QVERIFY(spread(gray.pixel(5, 5)) <= 1);
        QCOMPARE(gray.pixel(35, 5), qRgb(40, 60, 200));
        const QImage toned = run({"--red-saturation", "-100", "--auto-tone"});
        QVERIFY(!toned.isNull());
        QVERIFY(spread(toned.pixel(5, 5)) <= 1);
        QVERIFY(spread(toned.pixel(35, 5)) > 100);
        QVERIFY(run({"--magenta-luminance", "-101"}).isNull());
        QVERIFY(run({"--vibrance", "101"}).isNull());
        QVERIFY(!run({"--vibrance", "-100", "--aqua-hue", "100"}).isNull());
        // Sampled colors: the red swatch alone, up to four, each field checked.
        const QImage sampled = run({"--sampled-color", "0,80,78,10,0,-100,0"});
        QVERIFY(!sampled.isNull());
        QVERIFY(spread(sampled.pixel(5, 5)) <= 1);
        QCOMPARE(sampled.pixel(35, 5), qRgb(40, 60, 200));
        const QString one = "0,80,78,10,0,-100,0";
        QVERIFY(!run({"--sampled-color", one, "--sampled-color", one, "--sampled-color", one, "--sampled-color", one}).isNull());
        QVERIFY(run({"--sampled-color", one, "--sampled-color", one, "--sampled-color", one, "--sampled-color", one,
                     "--sampled-color", one}).isNull());
        for (const char *bad : {"360,80,78,10,0,0,0", "0,80,78,4,0,0,0", "0,80,78,10,0,0", "0,80,78,10,0,0,0,0",
                                "0,101,78,10,0,0,0", "a,80,78,10,0,0,0", "0,80,78,10,0,-101,0"})
            QVERIFY2(run({"--sampled-color", bad}).isNull(), bad);
        // Black and white, with a gray level.
        const QImage mono = run({"--monochrome", "1"});
        QVERIFY(!mono.isNull() && spread(mono.pixel(5, 5)) == 0 && spread(mono.pixel(35, 5)) == 0);
        const QImage darker = run({"--monochrome", "1", "--blue-gray", "-100"});
        QVERIFY(qRed(darker.pixel(35, 5)) < qRed(mono.pixel(35, 5)) - 5);
        QCOMPARE(darker.pixel(5, 5), mono.pixel(5, 5));
        QVERIFY(run({"--monochrome", "2"}).isNull());
        // Color grading: blue shadows on the dark red swatch; out-of-range values refused.
        const QImage graded = run({"--shadow-hue", "220", "--shadow-saturation", "100", "--grading-balance", "-20"});
        QVERIFY(!graded.isNull());
        QVERIFY(qBlue(graded.pixel(5, 5)) > 40 + 10);
        for (const QStringList &bad : {QStringList{"--shadow-hue", "360"}, QStringList{"--midtone-saturation", "-1"},
                                       QStringList{"--highlight-luminance", "101"}, QStringList{"--grading-blending", "-101"}})
            QVERIFY2(run(bad).isNull(), qPrintable(bad.join(' ')));
    }

    // Issue #12: --profile display-p3 reads and develops a Display P3 original in Display P3, keeping its red.
    void cliKeepsWideColorsInTheChosenProfile() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QImage image(16, 8, QImage::Format_RGB32);
        image.fill(qRgb(255, 0, 0));
        image.setColorSpace(QColorSpace(QColorSpace::DisplayP3));
        const QString input = dir.filePath("p3.png");
        QVERIFY(image.save(input));
        const QString executable = QDir(QCoreApplication::applicationDirPath()).filePath("photolab");
        const auto run = [&](const QString &output, const QStringList &extra) {
            QProcess process;
            process.start(executable, QStringList{"export", input, output} + extra);
            process.waitForFinished(20000);
            return process.exitCode();
        };
        QCOMPARE(run(dir.filePath("wide.png"), {"--profile", "display-p3"}), 0);
        const QImage wide(dir.filePath("wide.png"));
        QCOMPARE(wide.colorSpace(), QColorSpace(QColorSpace::DisplayP3));
        QVERIFY2(qRed(wide.pixel(4, 4)) >= 254 && qGreen(wide.pixel(4, 4)) <= 1 && qBlue(wide.pixel(4, 4)) <= 1,
                 qPrintable(QString::number(wide.pixel(4, 4), 16)));
        // sRGB, as before: the red clipped to sRGB's own.
        QCOMPARE(run(dir.filePath("srgb.png"), {}), 0);
        QCOMPARE(QImage(dir.filePath("srgb.png")).pixel(4, 4), qRgb(255, 0, 0));
        QCOMPARE(QImage(dir.filePath("srgb.png")).colorSpace(), QColorSpace(QColorSpace::SRgb));
    }

    // Issue #12: --bit-depth 16 writes 16-bit samples, metadata included, and only where they fit.
    void cliExportsAtSixteenBits() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString input = dir.filePath("ramp.png");
        QImage image(1024, 4, QImage::Format_RGBX64);
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x)
                image.setPixelColor(x, y, QColor::fromRgba64(quint16(x * 64), quint16(x * 32), 20000));
        QVERIFY(image.save(input));
        QVERIFY(QDir(dir.path()).mkpath("out"));
        const QString executable = QDir(QCoreApplication::applicationDirPath()).filePath("photolab");
        const auto run = [&](const QString &output, const QStringList &extra) {
            QProcess process;
            process.start(executable, QStringList{"export", input, output, "--json", "--contrast", "40"} + extra);
            process.waitForFinished(20000);
            const int exitCode = process.exitCode();
            return std::pair{exitCode, QJsonDocument::fromJson(exitCode == 0 ? process.readAllStandardOutput()
                                                                             : process.readAllStandardError())
                                           .object()};
        };
        auto [code, json] = run(dir.filePath("deep.tif"), {"--bit-depth", "16", "--include-metadata"});
        QCOMPARE(code, 0);
        const TiffRead tiff = readTiffWithLibtiff(dir.filePath("deep.tif"));
        QVERIFY(tiff.ok);
        QCOMPARE(tiff.bitsPerSample, 16);
        QCOMPARE(tiff.samplesPerPixel, 3);
        // Developed at 16 bits: more levels in a row than 8 bits can hold.
        const auto levels = [](const QString &path) {
            const QImage pixels = QImage(path).convertToFormat(QImage::Format_RGBX64);
            QSet<quint16> found;
            for (int x = 0; x < pixels.width(); ++x)
                found.insert(reinterpret_cast<const QRgba64 *>(pixels.constScanLine(0))[x].red());
            return found.size();
        };
        QVERIFY(levels(dir.filePath("deep.tif")) > 256);
        std::tie(code, json) = run(dir.filePath("out"), {"--bit-depth", "16", "--format", "png"});
        QCOMPARE(code, 0);
        QCOMPARE(QImage(dir.filePath("out/ramp-edited.png")).depth(), 64);
        QVERIFY(levels(dir.filePath("out/ramp-edited.png")) > 256);
        // Without the flag, 8 bits as before.
        std::tie(code, json) = run(dir.filePath("plain.tif"), {});
        QCOMPARE(code, 0);
        QCOMPARE(readTiffWithLibtiff(dir.filePath("plain.tif")).bitsPerSample, 8);
        std::tie(code, json) = run(dir.filePath("plain.png"), {"--bit-depth", "8"});
        QCOMPARE(code, 0);
        QCOMPARE(QImage(dir.filePath("plain.png")).depth(), 32);
        // Refused where 16 bits can't go, and for other depths; nothing is written.
        for (const QString name : {"deep.jpg", "deep.dng"}) {
            std::tie(code, json) = run(dir.filePath(name), {"--bit-depth", "16"});
            QCOMPARE(code, 1);
            QCOMPARE(json.value("error").toString(),
                     QString("--bit-depth 16 only applies to a PNG, TIFF, AVIF, or JPEG XL OUTPUT."));
            QVERIFY(!QFile::exists(dir.filePath(name)));
        }
        std::tie(code, json) = run(dir.filePath("odd.png"), {"--bit-depth", "12"});
        QCOMPARE(code, 1);
        QCOMPARE(json.value("error").toString(), QString("The bit depth must be 8 or 16."));
    }

    void cliExportWritesTiffThatLibtiffReads() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString input = dir.filePath("IMG_0001.png");
        QImage image(30, 20, QImage::Format_RGB32);
        for (int y = 0; y < 20; ++y)
            for (int x = 0; x < 30; ++x)
                image.setPixel(x, y, qRgb(x * 8, y * 12, 90));
        QVERIFY(image.save(input));
        QVERIFY(QDir(dir.path()).mkpath("out"));
        const QString executable = QDir(QCoreApplication::applicationDirPath()).filePath("photolab");
        const auto run = [&](const QString &output, const QStringList &extra) {
            QProcess process;
            process.start(executable, QStringList{"export", input, output, "--json"} + extra);
            process.waitForFinished(10000);
            const int exitCode = process.exitCode();
            return std::pair{exitCode, QJsonDocument::fromJson(exitCode == 0 ? process.readAllStandardOutput()
                                                                             : process.readAllStandardError())
                                           .object()};
        };
        const auto lossless = [&](const QString &path) {
            const TiffRead read = readTiffWithLibtiff(path);
            return read.ok && read.bitsPerSample == 8 && read.samplesPerPixel == 3 && read.photometric == 2 &&
                   !read.dng && read.pixels == image;
        };
        // A file OUTPUT ending in .tif or .tiff.
        auto [code, json] = run(dir.filePath("edited.tif"), {});
        QCOMPARE(code, 0);
        QVERIFY(lossless(dir.filePath("edited.tif")));
        std::tie(code, json) = run(dir.filePath("edited.tiff"), {"--include-metadata"});
        QCOMPARE(code, 0);
        QVERIFY(lossless(dir.filePath("edited.tiff")));
        // Into a folder with --format tif.
        std::tie(code, json) = run(dir.filePath("out"), {"--format", "tif"});
        QCOMPARE(code, 0);
        QCOMPARE(json.value("path").toString(), QDir(dir.filePath("out")).filePath("IMG_0001-edited.tif"));
        QVERIFY(lossless(json.value("path").toString()));
        // The quality is for the lossy formats only.
        std::tie(code, json) = run(dir.filePath("refused.tif"), {"--quality", "60"});
        QCOMPARE(code, 1);
        QCOMPARE(json.value("error").toString(), QString("--quality only applies to a JPEG, AVIF, or JPEG XL OUTPUT."));
        std::tie(code, json) = run(dir.filePath("out"), {"--format", "tiff"});
        QCOMPARE(code, 1);
        QCOMPARE(json.value("error").toString(), QString("The format must be jpg, png, tif, avif, or jxl."));
        QVERIFY(!QFileInfo::exists(dir.filePath("refused.tif")));
    }

    void cliExportSetsQualityAndLongEdge() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString input = dir.filePath("input.png");
        QImage image(300, 200, QImage::Format_RGB32);
        image.fill(QColor(90, 160, 60));
        QVERIFY(image.save(input));
        const QString executable = QDir(QCoreApplication::applicationDirPath()).filePath("photolab");
        const auto run = [&](const QString &output, const QStringList &extra) {
            QProcess process;
            process.start(executable, QStringList{"export", input, dir.filePath(output), "--json"} + extra);
            process.waitForFinished(10000);
            // A result goes to standard output, an error to standard error.
            const int exitCode = process.exitCode();
            return std::pair{exitCode, QJsonDocument::fromJson(exitCode == 0 ? process.readAllStandardOutput()
                                                                             : process.readAllStandardError())
                                           .object()};
        };
        const auto contents = [&](const QString &name) {
            QFile file(dir.filePath(name));
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        };
        // Without the flags, quality 95 at the full size, as before.
        auto [code, json] = run("plain.jpg", {});
        QCOMPARE(code, 0);
        QCOMPARE(jpegLuminanceDc(contents("plain.jpg")), 2);
        QCOMPARE(json.value("width").toInt(), 300);
        // The report gives the written size, after the rotation and the fit.
        std::tie(code, json) = run("fit.jpg", {"--quality", "60", "--long-edge", "150", "--rotate", "90"});
        QCOMPARE(code, 0);
        QCOMPARE(QImage::fromData(contents("fit.jpg")).size(), QSize(100, 150));
        QCOMPARE(jpegLuminanceDc(contents("fit.jpg")), 13);
        QCOMPARE(json.value("width").toInt(), 100);
        QCOMPARE(json.value("height").toInt(), 150);
        // A PNG takes the long edge, never enlarged, but not a quality.
        std::tie(code, json) = run("big.png", {"--long-edge", "4000"});
        QCOMPARE(code, 0);
        QCOMPARE(QImage(dir.filePath("big.png")).size(), QSize(300, 200));
        std::tie(code, json) = run("refused.png", {"--quality", "60"});
        QCOMPARE(code, 1);
        QCOMPARE(json.value("error").toString(), QString("--quality only applies to a JPEG, AVIF, or JPEG XL OUTPUT."));
        // Out of range or not a whole number, nothing is written.
        for (const QStringList &bad : {QStringList{"--quality", "0"}, {"--quality", "101"}, {"--quality", "9.5"},
                                       {"--long-edge", "0"}, {"--long-edge", "65536"}, {"--long-edge", "x"}}) {
            std::tie(code, json) = run("bad.jpg", bad);
            QCOMPARE(code, 1);
            QVERIFY2(json.value("error").toString().contains(bad.first() == "--quality" ? "Quality" : "Long edge"),
                     qPrintable(bad.join(' ')));
            QVERIFY(!QFileInfo::exists(dir.filePath("bad.jpg")));
        }
    }

    void cliExportSharpensByLevelAndPreset() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString config = dir.filePath("config");
        ExportOptions crisp;
        crisp.includeMetadata = false;
        crisp.sharpening = int(OutputSharpening::High);
        QCOMPARE(saveExportPresets(config + "/photolab/export-presets.json", {{"Crisp", crisp}}), QString());
        const QString input = dir.filePath("input.png");
        QImage image(60, 40, QImage::Format_RGB32);
        for (int y = 0; y < 40; ++y)
            for (int x = 0; x < 60; ++x)
                image.setPixel(x, y, x < 30 ? qRgb(60, 60, 60) : qRgb(190, 190, 190));
        QVERIFY(image.save(input));
        const QString executable = QDir(QCoreApplication::applicationDirPath()).filePath("photolab");
        auto environment = QProcessEnvironment::systemEnvironment();
        environment.insert("XDG_CONFIG_HOME", config);
        const auto run = [&](const QString &name, const QStringList &extra) {
            QProcess process;
            process.setProcessEnvironment(environment);
            process.start(executable, QStringList{"export", input, dir.filePath(name), "--json"} + extra);
            process.waitForFinished(10000);
            return std::pair{process.exitCode(), QString(process.readAllStandardError())};
        };
        // The spread across the edge: steeper with more sharpening, PNG so nothing else changes it.
        const auto spread = [&](const QString &name) {
            const QImage written(dir.filePath(name));
            int lowest = 255, highest = 0;
            for (int x = 0; x < written.width(); ++x) {
                lowest = std::min(lowest, qRed(written.pixel(x, 20)));
                highest = std::max(highest, qRed(written.pixel(x, 20)));
            }
            return highest - lowest;
        };
        QCOMPARE(run("off.png", {"--long-edge", "45"}).first, 0);
        QCOMPARE(run("standard.png", {"--long-edge", "45", "--sharpen", "standard"}).first, 0);
        QCOMPARE(run("high.png", {"--long-edge", "45", "--sharpen", "high"}).first, 0);
        QVERIFY(spread("off.png") < spread("standard.png") && spread("standard.png") < spread("high.png"));
        // The preset's sharpening applies, and a flag overrides it.
        QCOMPARE(run("preset.png", {"--long-edge", "45", "--preset", "Crisp"}).first, 0);
        QCOMPARE(spread("preset.png"), spread("high.png"));
        QCOMPARE(run("override.png", {"--long-edge", "45", "--preset", "Crisp", "--sharpen", "off"}).first, 0);
        QCOMPARE(spread("override.png"), spread("off.png"));
        // Anything else is refused, and nothing is written.
        const auto refused = run("refused.png", {"--sharpen", "max"});
        QCOMPARE(refused.first, 1);
        QVERIFY(refused.second.contains("Sharpening must be off, low, standard, or high."));
        QVERIFY(!QFileInfo::exists(dir.filePath("refused.png")));
    }

    void cliExportDrawsAWatermarkWithoutADisplay() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString config = dir.filePath("config");
        ExportOptions signedPreset;
        signedPreset.includeMetadata = false;
        signedPreset.watermark = {"© Ann", Watermark::TopRight, 10, 100};
        QCOMPARE(saveExportPresets(config + "/photolab/export-presets.json", {{"Signed", signedPreset}}), QString());
        const QString input = dir.filePath("input.png");
        QImage image(300, 200, QImage::Format_RGB32);
        image.fill(qRgb(90, 110, 130));
        QVERIFY(image.save(input));
        const QString executable = QDir(QCoreApplication::applicationDirPath()).filePath("photolab");
        // No display, as in a script on a server: export starts its own offscreen platform.
        auto environment = QProcessEnvironment::systemEnvironment();
        environment.insert("XDG_CONFIG_HOME", config);
        for (const QString name : {"QT_QPA_PLATFORM", "WAYLAND_DISPLAY", "DISPLAY"})
            environment.remove(name);
        const auto run = [&](const QString &name, const QStringList &extra) {
            QProcess process;
            process.setProcessEnvironment(environment);
            process.start(executable, QStringList{"export", input, dir.filePath(name), "--json"} + extra);
            process.waitForFinished(10000);
            return std::pair{process.exitCode(), QString(process.readAllStandardError())};
        };
        // The changed pixels' bounding box against the input.
        const auto marked = [&](const QString &name) {
            const QImage written = QImage(dir.filePath(name)).convertToFormat(QImage::Format_RGB32);
            QRect box;
            for (int y = 0; y < written.height(); ++y)
                for (int x = 0; x < written.width(); ++x)
                    if (written.pixel(x, y) != image.pixel(x, y))
                        box |= QRect(x, y, 1, 1);
            return box;
        };
        const auto result = run("plain.png", {});
        QCOMPARE(result.first, 0);
        QVERIFY(marked("plain.png").isEmpty());
        QCOMPARE(run("left.png", {"--watermark", "© Ann", "--watermark-position", "bottom-left", "--watermark-size",
                                  "8", "--watermark-opacity", "50"}).first,
                 0);
        const QRect left = marked("left.png");
        QVERIFY(!left.isEmpty());
        QVERIFY(left.right() < 150 && left.top() > 150);
        // Global flags may come before the command, and an argument Qt would take as its own is the
        // command's.
        {
            QProcess process;
            process.setProcessEnvironment(environment);
            process.start(executable, {"--json", "export", input, dir.filePath("global.png"), "--watermark", "-reverse",
                                       "--watermark-position", "bottom-left"});
            QVERIFY(process.waitForFinished(10000));
            QCOMPARE(process.exitCode(), 0);
            QVERIFY(process.readAllStandardOutput().contains("\"path\""));
        }
        QVERIFY(!marked("global.png").isEmpty());
        QVERIFY(marked("global.png").right() < 150);
        // The preset's watermark applies; flags change parts of it, and "" removes it.
        QCOMPARE(run("preset.png", {"--preset", "Signed"}).first, 0);
        const QRect preset = marked("preset.png");
        QVERIFY(preset.left() > 150 && preset.bottom() < 50);
        QCOMPARE(run("moved.png", {"--preset", "Signed", "--watermark-position", "center"}).first, 0);
        QVERIFY(std::abs(marked("moved.png").center().y() - 100) < 15);
        QCOMPARE(run("removed.png", {"--preset", "Signed", "--watermark", ""}).first, 0);
        QVERIFY(marked("removed.png").isEmpty());
        // Anything else is refused, and nothing is written.
        for (const auto &[extra, message] :
             {std::pair{QStringList{"--watermark", QString(101, 'x')}, "at most 100 characters"},
              {QStringList{"--watermark", "a\nb"}, "at most 100 characters"},
              {QStringList{"--watermark", "A", "--watermark-position", "middle"}, "position must be"},
              {QStringList{"--watermark", "A", "--watermark-size", "21"}, "size must be"},
              {QStringList{"--watermark", "A", "--watermark-opacity", "5"}, "opacity must be"},
              {QStringList{"--watermark", "A", "--watermark-opacity", "50%"}, "opacity must be"}}) {
            const auto refused = run("refused.png", extra);
            QCOMPARE(refused.first, 1);
            QVERIFY2(refused.second.contains(message), qPrintable(refused.second));
            QVERIFY(!QFileInfo::exists(dir.filePath("refused.png")));
        }
    }

    void cliExportConvertsToTheChosenProfile() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString config = dir.filePath("config");
        ExportOptions print;
        print.includeMetadata = false;
        print.colorProfile = int(ExportProfile::AdobeRgb);
        QCOMPARE(saveExportPresets(config + "/photolab/export-presets.json", {{"Print", print}}), QString());
        const QString input = dir.filePath("input.png");
        QImage image(32, 32, QImage::Format_RGB32);
        image.fill(qRgb(220, 30, 40));
        QVERIFY(image.save(input));
        const QString executable = QDir(QCoreApplication::applicationDirPath()).filePath("photolab");
        auto environment = QProcessEnvironment::systemEnvironment();
        environment.insert("XDG_CONFIG_HOME", config);
        const auto run = [&](const QString &name, const QStringList &extra) {
            QProcess process;
            process.setProcessEnvironment(environment);
            process.start(executable, QStringList{"export", input, dir.filePath(name), "--json"} + extra);
            process.waitForFinished(10000);
            return std::pair{process.exitCode(), QString(process.readAllStandardError())};
        };
        const auto space = [&](const QString &name) { return QImage(dir.filePath(name)).colorSpace(); };
        QCOMPARE(run("default.png", {}).first, 0);
        QCOMPARE(space("default.png"), QColorSpace(QColorSpace::SRgb));
        QCOMPARE(run("p3.tif", {"--profile", "display-p3"}).first, 0);
        QCOMPARE(space("p3.tif"), QColorSpace(QColorSpace::DisplayP3));
        QCOMPARE(run("adobe.jpg", {"--profile", "adobe-rgb"}).first, 0);
        QCOMPARE(space("adobe.jpg"), QColorSpace(QColorSpace::AdobeRgb));
        // The preset's profile applies, and the flag overrides it.
        QCOMPARE(run("preset.png", {"--preset", "Print"}).first, 0);
        QCOMPARE(space("preset.png"), QColorSpace(QColorSpace::AdobeRgb));
        QCOMPARE(run("override.png", {"--preset", "Print", "--profile", "srgb"}).first, 0);
        QCOMPARE(space("override.png"), QColorSpace(QColorSpace::SRgb));
        // Anything else is refused, and nothing is written.
        const auto refused = run("refused.png", {"--profile", "prophoto"});
        QCOMPARE(refused.first, 1);
        QVERIFY(refused.second.contains("The profile must be srgb, display-p3, or adobe-rgb."));
        QVERIFY(!QFileInfo::exists(dir.filePath("refused.png")));
    }

    void cliExportWritesRawDng() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString input = dir.filePath("camera.dng");
        QVERIFY(writeSyntheticDng(input));
        const QString executable = QDir(QCoreApplication::applicationDirPath()).filePath("photolab");
        auto environment = QProcessEnvironment::systemEnvironment();
        environment.insert("XDG_CONFIG_HOME", dir.filePath("config"));
        const auto run = [&](const QString &from, const QString &output, const QStringList &extra) {
            QProcess process;
            process.setProcessEnvironment(environment);
            process.start(executable, QStringList{"export", from, output, "--json"} + extra);
            process.waitForFinished(30000);
            return std::pair{process.exitCode(),
                             QJsonDocument::fromJson(process.readAllStandardOutput() + process.readAllStandardError())
                                 .object()};
        };
        // The rotation and crop become the orientation and default crop; the adjustments only XMP.
        const QString path = dir.filePath("out.DNG");
        const auto written = run(input, path, {"--rotate", "90", "--crop", "2,4,30,40", "--contrast", "20",
                                               "--curve-blue", "0:0,128:150,255:255"});
        QCOMPARE(written.first, 0);
        QCOMPARE(written.second.value("width").toInt(), 30);
        QCOMPARE(written.second.value("height").toInt(), 40);
        const DngRead out = readDng(path), in = readDng(input);
        QVERIFY(out.ok);
        QCOMPARE(out.orientation, quint16(6));
        QCOMPARE(out.defaultCrop, QRectF(4, 16, 40, 30));
        QCOMPARE(out.visibleSamples, in.visibleSamples);
        QVERIFY(out.xmp.contains("photolab:contrast=\"20\""));
        // Curves too, and only those that bend.
        QVERIFY(out.xmp.contains("photolab:curveBlue=\"0:0,128:150,255:255\""));
        // Sampled colors (issue #14) too, as the command line gives them.
        const QString sampledDng = dir.filePath("sampled.dng");
        QCOMPARE(run(input, sampledDng, {"--sampled-color", "29,79,84,10,0,-100,0", "--sampled-color", "355,70,80,20,5,0,-5"}).first, 0);
        const DngRead sampledOut = readDng(sampledDng);
        QVERIFY(sampledOut.ok && sampledOut.xmp.contains("photolab:sampledColors=\"29,79,84,10,0,-100,0;355,70,80,20,5,0,-5\""));
        QVERIFY(!out.xmp.contains("sampledColors"));
        // Auto tone's values are recorded too, the given ones as given.
        const QString toned = dir.filePath("toned.dng");
        QCOMPARE(run(input, toned, {"--auto-tone", "--shadows", "7"}).first, 0);
        const DngRead tonedOut = readDng(toned);
        QVERIFY(tonedOut.ok && tonedOut.xmp.contains("photolab:shadows=\"7\""));
        // The XMP holds exactly what Auto tone chose: typing those values in gives the same export.
        {
            QStringList given{"--shadows", "7"};
            const QRegularExpression attribute("photolab:(exposure|highlights|whites|blacks)=\"([^\"]*)\"");
            for (auto match = attribute.globalMatch(QString::fromUtf8(tonedOut.xmp)); match.hasNext();) {
                const auto found = match.next();
                // The XMP holds Exposure in hundredths of a stop, the flag in stops.
                const bool exposure = found.captured(1) == "exposure";
                given << "--" + found.captured(1)
                      << (exposure ? QString::number(found.captured(2).toInt() / 100.0) : found.captured(2));
            }
            QCOMPARE(given.size(), 10);
            QVERIFY(given != QStringList({"--shadows", "7", "--exposure", "0", "--highlights", "0", "--whites", "0",
                                          "--blacks", "0"}));
            QCOMPARE(run(input, dir.filePath("auto.png"), {"--auto-tone", "--shadows", "7"}).first, 0);
            const auto typed = run(input, dir.filePath("typed.png"), given);
            QVERIFY2(typed.first == 0, qPrintable(given.join(" ") + " " + QJsonDocument(typed.second).toJson()));
            QFile autoFile(dir.filePath("auto.png")), typedFile(dir.filePath("typed.png"));
            QVERIFY(autoFile.open(QIODevice::ReadOnly) && typedFile.open(QIODevice::ReadOnly));
            QCOMPARE(autoFile.readAll(), typedFile.readAll());
        }
        QVERIFY(!out.xmp.contains("photolab:curveRgb"));
        // The metadata flags apply as for every format; the DNG keeps its orientation and data.
        const QString located = dir.filePath("located.dng");
        QCOMPARE(run(input, located, {"--rotate", "90", "--include-location"}).first, 0);
        QCOMPARE(embeddedMetadata(located).value("Exif.Image.Orientation"), QString("6"));
        QCOMPARE(readDng(located).visibleSamples, in.visibleSamples);

        // What would render pixels or add metadata is refused, naming it, and nothing is written.
        const auto refused = run(input, dir.filePath("refused.dng"), {"--long-edge", "20", "--sharpen", "low"});
        QCOMPARE(refused.first, 1);
        QCOMPARE(refused.second.value("error").toString(),
                 QString("A DNG keeps the camera RAW data, so it can't take --long-edge or --sharpen. Leave them out."));
        for (const QStringList &one : {QStringList{"--watermark", "x"}, QStringList{"--profile", "adobe-rgb"}}) {
            const auto alone = run(input, dir.filePath("refused.dng"), one);
            QCOMPARE(alone.first, 1);
            QCOMPARE(alone.second.value("error").toString(),
                     QString("A DNG keeps the camera RAW data, so it can't take %1. Leave it out.").arg(one.first()));
        }
        QCOMPARE(run(input, dir.filePath("refused.dng"), {"--quality", "80"}).first, 1);
        QVERIFY(!QFileInfo::exists(dir.filePath("refused.dng")));

        // A photo that isn't a Bayer camera RAW.
        QImage image(8, 8, QImage::Format_RGB32);
        image.fill(Qt::gray);
        QVERIFY(image.save(dir.filePath("photo.png")));
        const auto notRaw = run(dir.filePath("photo.png"), dir.filePath("photo.dng"), {});
        QCOMPARE(notRaw.first, 1);
        QVERIFY(notRaw.second.value("error").toString().startsWith("Only a camera RAW photo from a supported Bayer sensor"));
        QVERIFY(!QFileInfo::exists(dir.filePath("photo.dng")));
        // An existing DNG is kept without --overwrite.
        QCOMPARE(run(input, path, {}).first, 1);
        QCOMPARE(run(input, path, {"--overwrite"}).first, 0);
        QCOMPARE(readDng(path).orientation, quint16(1));
    }

    void cliExportWritesAvifAndJpegXl() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString input = dir.filePath("input.png");
        QImage image(64, 48, QImage::Format_ARGB32);
        image.fill(qRgba(30, 120, 200, 160));
        QVERIFY(image.save(input));
        const QString executable = QDir(QCoreApplication::applicationDirPath()).filePath("photolab");
        auto environment = QProcessEnvironment::systemEnvironment();
        environment.insert("XDG_CONFIG_HOME", dir.filePath("config"));
        const auto run = [&](const QString &output, const QStringList &extra) {
            QProcess process;
            process.setProcessEnvironment(environment);
            process.start(executable, QStringList{"export", input, output, "--json"} + extra);
            process.waitForFinished(30000);
            return std::pair{process.exitCode(),
                             QJsonDocument::fromJson(process.readAllStandardOutput() + process.readAllStandardError())
                                 .object()};
        };
        for (const QString suffix : {"avif", "jxl"}) {
            const auto read = [&](const QString &path) {
                return suffix == "avif" ? readAvifWithLibavif(path) : readJxlWithLibjxl(path);
            };
            // A path ending in the suffix, with quality, profile, and metadata.
            const QString path = dir.filePath("out." + suffix);
            const auto written = run(path, {"--quality", "80", "--profile", "display-p3", "--include-metadata"});
            QCOMPARE(written.first, 0);
            const ModernRead decoded = read(path);
            QVERIFY(decoded.ok && decoded.alpha);
            QCOMPARE(decoded.pixels.size(), QSize(64, 48));
            QCOMPARE(QColorSpace::fromIccProfile(decoded.iccProfile), QColorSpace(QColorSpace::DisplayP3));
            QCOMPARE(embeddedMetadata(path).value("Exif.Image.Orientation"), QString("1"));
            // Into a folder with --format.
            QVERIFY(QDir(dir.path()).mkpath("folder-" + suffix));
            const auto folder = run(dir.filePath("folder-" + suffix), {"--format", suffix});
            QCOMPARE(folder.first, 0);
            QCOMPARE(folder.second.value("path").toString(),
                     QDir(dir.filePath("folder-" + suffix)).filePath("input-edited." + suffix));
            QVERIFY(read(folder.second.value("path").toString()).ok);
        }
        // Quality is for the lossy formats only.
        const auto refused = run(dir.filePath("refused.png"), {"--quality", "80"});
        QCOMPARE(refused.first, 1);
        QCOMPARE(refused.second.value("error").toString(),
                 QString("--quality only applies to a JPEG, AVIF, or JPEG XL OUTPUT."));
        QVERIFY(!QFileInfo::exists(dir.filePath("refused.png")));
        // Too large for AVIF: its own message, and nothing written.
        QImage wide(32769, 1, QImage::Format_RGB32);
        wide.fill(Qt::gray);
        const QString wideInput = dir.filePath("wide.png");
        QVERIFY(wide.save(wideInput));
        {
            QProcess process;
            process.setProcessEnvironment(environment);
            process.start(executable, {"export", wideInput, dir.filePath("wide.avif"), "--json"});
            QVERIFY(process.waitForFinished(30000));
            QCOMPARE(process.exitCode(), 1);
            QVERIFY(process.readAllStandardError().contains("AVIF holds at most 32768 pixels a side"));
            QVERIFY(!QFileInfo::exists(dir.filePath("wide.avif")));
        }
        const auto unknown = run(dir.filePath("refused.webp"), {});
        QCOMPARE(unknown.first, 1);
        QVERIFY(!QFileInfo::exists(dir.filePath("refused.webp")));
    }

    void cliExportAppliesANamedPreset() {
        // Issue #10's acceptance check: a named preset decides the size, quality, profile, and privacy
        // choices, and export keeps its overwrite protection.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString config = dir.filePath("config");
        const QString presets = config + "/photolab/export-presets.json";
        ExportOptions web;
        web.includeMetadata = true;
        web.quality = 60;
        web.longEdge = 16;
        ExportOptions located = web;
        located.includeLocation = true;
        located.longEdge = 0;
        QCOMPARE(saveExportPresets(presets, {{"Web", web}, {"With location", located}}), QString());

        const QString photo = dir.filePath("IMG_0001.jpg");
        const QString problem = writeStampedPhoto(photo, completeMetadata());
        QVERIFY2(problem.isEmpty(), qPrintable(problem));
        QCOMPARE(writeSidecar(dir.filePath("IMG_0001.xmp"), {{"Xmp.dc.title", "lang=x-default Harbour"}}), QString());
        const QString executable = QDir(QCoreApplication::applicationDirPath()).filePath("photolab");
        auto environment = QProcessEnvironment::systemEnvironment();
        environment.insert("XDG_CONFIG_HOME", config);
        const auto run = [&](const QStringList &args) {
            QProcess process;
            process.setProcessEnvironment(environment);
            process.start(executable, args);
            process.waitForFinished(10000);
            return std::tuple{process.exitCode(), QJsonDocument::fromJson(process.readAllStandardOutput()).object(),
                              process.readAllStandardError()};
        };
        const auto contents = [](const QString &path) {
            QFile file(path);
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        };

        // The preset's name ignores case. Size, quality, the sRGB profile, the metadata without GPS.
        const QString out = dir.filePath("web.jpg");
        auto [code, json, err] = run({"export", photo, out, "--preset", "web", "--json"});
        QVERIFY2(code == 0, err.constData());
        QCOMPARE(json.value("width").toInt(), 16);
        QCOMPARE(json.value("height").toInt(), 12);
        const QImage written(out);
        QCOMPARE(written.size(), QSize(16, 12));
        QCOMPARE(written.colorSpace(), QColorSpace(QColorSpace::SRgb));
        QCOMPARE(jpegLuminanceDc(contents(out)), 13);
        auto values = embeddedMetadata(out);
        QCOMPARE(values.value("Xmp.dc.title"), QString("lang=\"x-default\" Harbour"));
        for (const auto &key : values.keys())
            QVERIFY2(!key.startsWith("Exif.GPSInfo"), qPrintable(key));
        // The same export without the preset is the full size and quality 95, and larger; with the
        // same metadata, the difference is the pixels.
        const QString plain = dir.filePath("plain.jpg");
        std::tie(code, json, err) = run({"export", photo, plain});
        QCOMPARE(code, 0);
        QCOMPARE(QImage(plain).size(), QSize(32, 24));
        QCOMPARE(jpegLuminanceDc(contents(plain)), 2);
        QVERIFY(!embeddedMetadata(plain).contains("Xmp.dc.title"));
        const QString full = dir.filePath("full.jpg");
        std::tie(code, json, err) = run({"export", photo, full, "--include-metadata"});
        QCOMPARE(code, 0);
        QVERIFY2(contents(out).size() < contents(full).size(),
                 qPrintable(QString("%1 %2").arg(contents(out).size()).arg(contents(full).size())));

        // The location only from a preset that asks for it, here into a PNG, which ignores its quality.
        const QString withGps = dir.filePath("located.png");
        std::tie(code, json, err) = run({"export", photo, withGps, "--preset", "With location"});
        QVERIFY2(code == 0, err.constData());
        QCOMPARE(QImage(withGps).size(), QSize(32, 24));
        const auto source = readSourceMetadata(withGps);
        QVERIFY(source.gpsLatitude && source.gpsLongitude);

        // Flags override the preset's size and quality, and add the location.
        const QString overridden = dir.filePath("overridden.jpg");
        std::tie(code, json, err) =
            run({"export", photo, overridden, "--preset", "Web", "--long-edge", "20", "--quality", "95",
                 "--include-location"});
        QVERIFY2(code == 0, err.constData());
        QCOMPARE(QImage(overridden).size(), QSize(20, 15));
        QCOMPARE(jpegLuminanceDc(contents(overridden)), 2);
        QVERIFY(readSourceMetadata(overridden).gpsLatitude);

        // An existing destination is refused and kept, unless --overwrite.
        const QByteArray before = contents(out);
        std::tie(code, json, err) = run({"export", photo, out, "--preset", "With location"});
        QCOMPARE(code, 1);
        QVERIFY(err.contains("already exists"));
        QCOMPARE(contents(out), before);
        std::tie(code, json, err) = run({"export", photo, out, "--preset", "With location", "--overwrite"});
        QCOMPARE(code, 0);
        QCOMPARE(QImage(out).size(), QSize(32, 24));
        QVERIFY(readSourceMetadata(out).gpsLatitude);

        // An unknown preset or an unreadable file writes nothing.
        std::tie(code, json, err) = run({"export", photo, dir.filePath("unknown.jpg"), "--preset", "Print"});
        QCOMPARE(code, 1);
        QVERIFY2(err.contains("No export preset is named \"Print\"."), err.constData());
        QVERIFY(!QFileInfo::exists(dir.filePath("unknown.jpg")));
        QVERIFY(write(presets, "{not json"));
        std::tie(code, json, err) = run({"export", photo, dir.filePath("damaged.jpg"), "--preset", "Web"});
        QCOMPARE(code, 1);
        QVERIFY2(err.contains("export presets file"), err.constData());
        QVERIFY(!QFileInfo::exists(dir.filePath("damaged.jpg")));
    }

    void cliExportNamesFilesInAFolderFromATemplate() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString photo = dir.filePath("IMG_0001.jpg");
        const QString problem = writeStampedPhoto(photo, completeMetadata());
        QVERIFY2(problem.isEmpty(), qPrintable(problem));
        QCOMPARE(writeSidecar(dir.filePath("IMG_0001.xmp"), {{"Xmp.dc.title", "lang=x-default Harbour/Quay"}}), QString());
        const QString out = dir.filePath("out");
        QVERIFY(QDir().mkpath(out));
        const QString config = dir.filePath("config");
        ExportOptions dated;
        dated.nameTemplate = "{date} {title}";
        QCOMPARE(saveExportPresets(config + "/photolab/export-presets.json", {{"Dated", dated}}), QString());
        const QString executable = QDir(QCoreApplication::applicationDirPath()).filePath("photolab");
        auto environment = QProcessEnvironment::systemEnvironment();
        environment.insert("XDG_CONFIG_HOME", config);
        const auto run = [&](const QStringList &extra) {
            QProcess process;
            process.setProcessEnvironment(environment);
            process.start(executable, QStringList{"export", photo, out, "--json"} + extra);
            process.waitForFinished(10000);
            const int code = process.exitCode();
            const auto bytes = code == 0 ? process.readAllStandardOutput() : process.readAllStandardError();
            const auto object = QJsonDocument::fromJson(bytes).object();
            return std::pair{code, code == 0 ? object.value("path").toString() : object.value("error").toString()};
        };
        // The default name, then numbered rather than replaced.
        QCOMPARE(run({}), std::pair(0, QDir(out).filePath("IMG_0001-edited.jpg")));
        const QByteArray first = [&] {
            QFile file(QDir(out).filePath("IMG_0001-edited.jpg"));
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        }();
        QCOMPARE(run({"--exposure", "1"}), std::pair(0, QDir(out).filePath("IMG_0001-edited-2.jpg")));
        QFile kept(QDir(out).filePath("IMG_0001-edited.jpg"));
        QVERIFY(kept.open(QIODevice::ReadOnly));
        QCOMPARE(kept.readAll(), first);
        // --overwrite replaces the templated name instead.
        kept.close();
        QCOMPARE(run({"--overwrite", "--exposure", "1"}), std::pair(0, QDir(out).filePath("IMG_0001-edited.jpg")));
        QFile replaced(QDir(out).filePath("IMG_0001-edited.jpg"));
        QVERIFY(replaced.open(QIODevice::ReadOnly));
        QVERIFY(replaced.readAll() != first);
        // Without --json, the chosen name is printed.
        {
            QProcess process;
            process.setProcessEnvironment(environment);
            process.start(executable, {"export", photo, out});
            process.waitForFinished(10000);
            QCOMPARE(process.exitCode(), 0);
            QCOMPARE(process.readAllStandardOutput(),
                     (QDir(out).filePath("IMG_0001-edited-3.jpg") + "\n32 × 24\n").toUtf8());
        }
        // A templated name that is a symlink isn't written through, even with --overwrite.
        QVERIFY(write(dir.filePath("victim.jpg"), "keep"));
        QVERIFY(QFile::link(dir.filePath("victim.jpg"), QDir(out).filePath("linked.jpg")));
        QCOMPARE(run({"--name-template", "linked", "--overwrite"}),
                 std::pair(1, QString("The name template names a symlink, which export won't write through. Choose "
                                      "another template.")));
        QFile victim(dir.filePath("victim.jpg"));
        QVERIFY(victim.open(QIODevice::ReadOnly));
        QCOMPARE(victim.readAll(), QByteArray("keep"));
        // A folder that doesn't exist is named as such.
        {
            QProcess process;
            process.start(executable, {"export", photo, dir.filePath("absent") + "/", "--json"});
            process.waitForFinished(10000);
            QCOMPARE(process.exitCode(), 1);
            QVERIFY(QString(process.readAllStandardError()).contains("doesn't exist"));
        }
        // Tokens from what an import records: the capture date and the sidecar's title, made safe.
        QCOMPARE(run({"--name-template", "{date}_{time}-{title}", "--format", "png"}),
                 std::pair(0, QDir(out).filePath("2024-06-15_14-30-45-Harbour-Quay.png")));
        QVERIFY(!QImage(QDir(out).filePath("2024-06-15_14-30-45-Harbour-Quay.png")).isNull());
        QCOMPARE(run({"--name-template", "shot-{counter}"}), std::pair(0, QDir(out).filePath("shot-001.jpg")));
        QCOMPARE(run({"--name-template", "shot-{counter}"}), std::pair(0, QDir(out).filePath("shot-002.jpg")));
        // A preset's template, which a flag overrides.
        QCOMPARE(run({"--preset", "Dated"}), std::pair(0, QDir(out).filePath("2024-06-15 Harbour-Quay.jpg")));
        QCOMPARE(run({"--preset", "Dated", "--name-template", "{name}"}), std::pair(0, QDir(out).filePath("IMG_0001.jpg")));
        // Refusals.
        QCOMPARE(run({"--name-template", "{nam}"}).first, 1);
        QCOMPARE(run({"--name-template", "a/b"}).first, 1);
        QCOMPARE(run({"--format", "tiff"}), std::pair(1, QString("The format must be jpg, png, tif, avif, or jxl.")));
        QProcess file;
        file.setProcessEnvironment(environment);
        file.start(executable, {"export", photo, dir.filePath("single.jpg"), "--name-template", "{name}", "--json"});
        file.waitForFinished(10000);
        QCOMPARE(file.exitCode(), 1);
        QVERIFY(QString(file.readAllStandardError()).contains("--name-template needs a folder as OUTPUT."));
        QVERIFY(!QFileInfo::exists(dir.filePath("single.jpg")));
        // A template that names the original into its own folder is refused, never written over it.
        QProcess same;
        same.setProcessEnvironment(environment);
        same.start(executable, {"export", photo, dir.path(), "--name-template", "{name}", "--overwrite", "--json"});
        same.waitForFinished(10000);
        QCOMPARE(same.exitCode(), 1);
        QVERIFY(QString(same.readAllStandardError()).contains("protect the original"));
        // An unreadable sidecar is a warning when it would have named the file.
        QFile broken(dir.filePath("IMG_0001.xmp"));
        QVERIFY(broken.open(QIODevice::WriteOnly | QIODevice::Truncate) && broken.write("<not xmp") > 0);
        broken.close();
        QProcess warned;
        warned.setProcessEnvironment(environment);
        warned.start(executable, {"export", photo, out, "--name-template", "{title}", "--json"});
        warned.waitForFinished(10000);
        QCOMPARE(warned.exitCode(), 0);
        const auto report = QJsonDocument::fromJson(warned.readAllStandardOutput()).object();
        QCOMPARE(report.value("path").toString(), QDir(out).filePath("photo.jpg"));
        QVERIFY(report.value("warning").toString().contains("named without its title"));
        QVERIFY(warned.readAllStandardError().startsWith("Warning: The sidecar IMG_0001.xmp"));
        // Not when the template doesn't use it; with the metadata, both consequences are named.
        for (const QStringList &extra : {QStringList{}, QStringList{"--name-template", "{title}", "--include-metadata"}}) {
            QProcess process;
            process.setProcessEnvironment(environment);
            process.start(executable, QStringList{"export", photo, out, "--json"} + extra);
            process.waitForFinished(10000);
            QCOMPARE(process.exitCode(), 0);
            const QString text = QJsonDocument::fromJson(process.readAllStandardOutput()).object().value("warning").toString();
            if (extra.isEmpty())
                QVERIFY2(text.isEmpty(), qPrintable(text));
            else
                QVERIFY2(text.contains("named without its title") && text.contains("only the capture time was embedded"),
                         qPrintable(text));
        }
    }

    void cliExportRequiresADestination() {
        const QString fixture = QFINDTESTDATA("fixtures/oriented-alpha.avif");
        QVERIFY(!fixture.isEmpty());
        const QString executable = QDir(QCoreApplication::applicationDirPath()).filePath("photolab");
        QProcess process;
        process.start(executable, {"export", fixture, QStringLiteral(""), "--json"});
        QVERIFY2(process.waitForFinished(), qPrintable(process.errorString()));
        QCOMPARE(process.exitStatus(), QProcess::NormalExit);
        QCOMPARE(process.exitCode(), 1);
        QVERIFY(process.readAllStandardOutput().isEmpty());
        const auto error = QJsonDocument::fromJson(process.readAllStandardError()).object();
        QVERIFY(error.value("error").toString().contains("destination"));
    }

    void cliExportProtectsExistingDestinations() {
        const QString fixture = QFINDTESTDATA("fixtures/oriented-alpha.avif");
        QVERIFY(!fixture.isEmpty());
        const QString executable = QDir(QCoreApplication::applicationDirPath()).filePath("photolab");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto run = [&](const QStringList &args) {
            QProcess process;
            process.start(executable, args);
            process.waitForFinished(10000);
            return std::tuple{process.exitCode(), process.readAllStandardOutput(), process.readAllStandardError()};
        };
        const QByteArray existing("an earlier export");
        const QString output = dir.filePath("existing.png");
        const QString other = dir.filePath("other.png");
        const QString link = dir.filePath("link.png");
        for (const auto &path : {output, other}) {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly) && file.write(existing) == existing.size());
        }
        QVERIFY(QFile::link(other, link));
        const QString dangling = dir.filePath("dangling.png");
        QVERIFY(QFile::link(dir.filePath("nowhere.png"), dangling));
        const auto contents = [](const QString &path) {
            QFile file(path);
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        };

        for (const auto &target : {output, link, dangling}) {
            const auto [code, out, err] = run({"export", fixture, target, "--json"});
            QCOMPARE(code, 1);
            QVERIFY(out.isEmpty());
            QVERIFY(QJsonDocument::fromJson(err).object().value("error").toString().contains("already exists"));
        }
        QCOMPARE(contents(output), existing);
        QCOMPARE(contents(other), existing);
        QVERIFY(QFileInfo(link).isSymLink());
        QVERIFY(QFileInfo(dangling).isSymLink() && !QFileInfo::exists(dir.filePath("nowhere.png")));

        // A new export gets ordinary file permissions and leaves no staging file behind.
        const QString fresh = dir.filePath("fresh.png");
        const auto [freshCode, freshOut, freshErr] = run({"--overwrite", "export", fixture, fresh, "--json"});
        QVERIFY2(freshCode == 0, freshErr.constData());
        const auto entries = QDir(dir.path()).entryList(QDir::Files | QDir::Hidden | QDir::System);
        QVERIFY2(std::none_of(entries.cbegin(), entries.cend(), [](const QString &name) { return name.startsWith(".photolab-export"); }),
                 qPrintable(entries.join(", ")));
        QVERIFY(QFile::remove(fresh));
        const auto [newCode, newOut, newErr] = run({"export", fixture, fresh, "--json"});
        QVERIFY2(newCode == 0, newErr.constData());
        QVERIFY(!QImage(fresh).isNull());
        const mode_t mask = ::umask(0);
        ::umask(mask);
        struct stat info{};
        QVERIFY(::stat(QFile::encodeName(fresh).constData(), &info) == 0);
        QCOMPARE(info.st_mode & 0777, 0666 & ~mask);

        const auto [code, out, err] = run({"export", fixture, output, "--overwrite", "--json"});
        QVERIFY2(code == 0, err.constData());
        QCOMPARE(QJsonDocument::fromJson(out).object().value("path").toString(), output);
        QVERIFY(!QImage(output).isNull());

        const auto [copyCode, copyOut, copyErr] = run({"export", fixture, fixture, "--overwrite", "--json"});
        QCOMPARE(copyCode, 1);
        QVERIFY(copyErr.contains("protect the original"));

        const auto [checkCode, checkOut, checkErr] = run({"check", fixture, "--overwrite", "--json"});
        QCOMPARE(checkCode, 1);
        QVERIFY(checkErr.contains("only applies to export"));
    }

    void cliAcceptsJsonBeforeTheCommand() {
        const QString fixture = QFINDTESTDATA("fixtures/oriented-alpha.avif");
        QVERIFY(!fixture.isEmpty());
        const QString executable = QDir(QCoreApplication::applicationDirPath()).filePath("photolab");
        QProcess process;
        process.start(executable, {"--json", "check", fixture});
        QVERIFY2(process.waitForFinished(10000), qPrintable(process.errorString()));
        QCOMPARE(process.exitCode(), 0);
        const auto result = QJsonDocument::fromJson(process.readAllStandardOutput()).object();
        QCOMPARE(result.value("path").toString(), fixture);
        QVERIFY(result.value("width").toInt() > 0);
    }

    void cliCheckReportsMetadataAndLocationOnlyOnRequest() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString photo = dir.filePath("stamped.jpg");
        const QString problem = writeStampedPhoto(photo, completeMetadata());
        QVERIFY2(problem.isEmpty(), qPrintable(problem));
        const QString executable = QDir(QCoreApplication::applicationDirPath()).filePath("photolab");
        const auto run = [&](const QStringList &args) {
            QProcess process;
            process.start(executable, args);
            process.waitForFinished(10000);
            return std::tuple{process.exitCode(), process.readAllStandardOutput(), process.readAllStandardError()};
        };

        const auto [code, out, err] = run({"check", photo, "--json"});
        QVERIFY2(code == 0, err.constData());
        const auto result = QJsonDocument::fromJson(out).object();
        QCOMPARE(result.value("width").toInt(), 32);
        const auto metadata = result.value("metadata").toObject();
        QCOMPARE(metadata.value("capturedAt").toString(), QString("2024-06-15T14:30:45"));
        QCOMPARE(metadata.value("utcOffsetMinutes").toInt(), -180);
        QCOMPARE(metadata.value("make").toString(), QString("Photo Lab Test"));
        QCOMPARE(metadata.value("model").toString(), QString("Fixture One"));
        QCOMPARE(metadata.value("lens").toString(), QString("Test Lens 35mm F1.4"));
        QCOMPARE(metadata.value("focalLengthMm").toDouble(), 35.0);
        QVERIFY(qFuzzyCompare(metadata.value("fNumber").toDouble(), 1.4));
        QVERIFY(qFuzzyCompare(metadata.value("exposureSeconds").toDouble(), 0.004));
        QCOMPARE(metadata.value("iso").toInt(), 400);
        // Location is personal: it stays out unless asked for.
        QVERIFY2(!metadata.contains("gpsLatitude") && !metadata.contains("gpsLongitude"), out.constData());
        QVERIFY(!metadata.contains("error"));

        const auto [plainCode, plainOut, plainErr] = run({"check", photo});
        QVERIFY2(plainCode == 0, plainErr.constData());
        QCOMPARE(QString::fromUtf8(plainOut), QString("32 × 24\n"
                                                      "Captured: 2024-06-15T14:30:45-03:00\n"
                                                      "Camera: Photo Lab Test Fixture One\n"
                                                      "Lens: Test Lens 35mm F1.4\n"
                                                      "Exposure: 35 mm, f/1.4, 1/250 s, ISO 400\n"));

        const auto [locatedCode, locatedOut, locatedErr] = run({"--include-location", "check", photo, "--json"});
        QVERIFY2(locatedCode == 0, locatedErr.constData());
        const auto located = QJsonDocument::fromJson(locatedOut).object().value("metadata").toObject();
        QVERIFY(qFuzzyCompare(located.value("gpsLatitude").toDouble(), -33.88));
        QVERIFY(qFuzzyCompare(located.value("gpsLongitude").toDouble(), -151.21));
        const auto [locatedPlainCode, locatedPlainOut, locatedPlainErr] = run({"check", photo, "--include-location"});
        QVERIFY2(locatedPlainCode == 0, locatedPlainErr.constData());
        QVERIFY2(locatedPlainOut.endsWith("Location: -33.880000, -151.210000\n"), locatedPlainOut.constData());

        // A photo without metadata reports nulls, and the flag belongs to check alone.
        const QString bare = dir.filePath("bare.png");
        QImage pixels(8, 6, QImage::Format_RGB32);
        pixels.fill(Qt::gray);
        QVERIFY(pixels.save(bare));
        const auto [bareCode, bareOut, bareErr] = run({"check", bare, "--json", "--include-location"});
        QVERIFY2(bareCode == 0, bareErr.constData());
        const auto empty = QJsonDocument::fromJson(bareOut).object().value("metadata").toObject();
        for (const auto &key : {"capturedAt", "utcOffsetMinutes", "make", "model", "lens", "focalLengthMm", "fNumber",
                                "exposureSeconds", "iso", "gpsLatitude", "gpsLongitude"})
            QVERIFY2(empty.contains(key) && empty.value(key).isNull(), key);
        const auto [skillCode, skillOut, skillErr] = run({"skill", "install", "--include-location", "--json"});
        QCOMPARE(skillCode, 1);
        QVERIFY(skillErr.contains("only applies to check and export"));
        const auto [metadataCode, metadataOut, metadataErr] = run({"check", photo, "--include-metadata", "--json"});
        QCOMPARE(metadataCode, 1);
        QVERIFY(metadataErr.contains("only applies to export"));
    }

    void cliExportEmbedsMetadataOnlyWithItsFlags() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString photo = dir.filePath("IMG_0001.jpg");
        const QString problem = writeStampedPhoto(photo, completeMetadata());
        QVERIFY2(problem.isEmpty(), qPrintable(problem));
        QVERIFY(QFile::copy(photo, dir.filePath("bare.jpg")));
        QCOMPARE(writeSidecar(dir.filePath("IMG_0001.xmp"),
                              {{"Xmp.dc.title", "lang=x-default Harbour"}, {"Xmp.dc.subject", "Sea"},
                               {"Xmp.dc.subject", "Quay"}, {"Xmp.dc.creator", "Ann Example"},
                               // A nested keyword, as import reads it (issue #233).
                               {"Xmp.lr.hierarchicalSubject", "Places|Harbour|Quay"},
                               // IPTC Core fields (issue #235): a headline, and a city that is location.
                               {"Xmp.photoshop.Headline", "Boats return"}, {"Xmp.photoshop.City", "Sydney"}}),
                 QString());
        const auto snapshot = [](const QString &path) {
            QFile file(path);
            struct stat status {};
            ::stat(QFile::encodeName(path).constData(), &status);
            return std::pair{file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray(),
                             qint64(status.st_mtim.tv_sec) * 1000000000 + status.st_mtim.tv_nsec};
        };
        const auto original = snapshot(photo);
        const auto sidecar = snapshot(dir.filePath("IMG_0001.xmp"));
        const QString executable = QDir(QCoreApplication::applicationDirPath()).filePath("photolab");
        const auto run = [&](const QStringList &args) {
            QProcess process;
            process.start(executable, args);
            process.waitForFinished(10000);
            return std::tuple{process.exitCode(), process.readAllStandardOutput(), process.readAllStandardError()};
        };
        const auto contents = [](const QString &path) {
            QFile file(path);
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        };

        // By default the output is what export always wrote: no metadata at all, and the same report.
        for (const QString suffix : {"jpg", "png"}) {
            const QString plain = dir.filePath("plain." + suffix);
            const auto [code, out, err] = run({"export", photo, plain, "--rotate", "90", "--json"});
            QVERIFY2(code == 0, err.constData());
            QCOMPARE(QJsonDocument::fromJson(out).object(),
                     (QJsonObject{{"path", plain}, {"width", 24}, {"height", 32}}));
            // The same bytes as the editor test proves for the shared writer; here, nothing embedded.
            QVERIFY(!contents(plain).contains("http://ns.adobe.com/xap/1.0/"));
            for (const auto &key : embeddedMetadata(plain).keys())
                QVERIFY2(!key.startsWith("Exif.") && !key.startsWith("Xmp.") && !key.startsWith("Iptc."),
                         qPrintable(key));
        }

        // --include-metadata embeds the sidecar's fields and the capture time, without the location.
        const QString withMetadata = dir.filePath("metadata.jpg");
        const auto [code, out, err] = run({"export", photo, withMetadata, "--rotate", "90", "--include-metadata", "--json"});
        QVERIFY2(code == 0, err.constData());
        QCOMPARE(QJsonDocument::fromJson(out).object(),
                 (QJsonObject{{"path", withMetadata}, {"width", 24}, {"height", 32}}));
        auto values = embeddedMetadata(withMetadata);
        QCOMPARE(values.value("Exif.Image.Orientation"), QString("1"));
        QCOMPARE(values.value("Xmp.dc.title"), QString("lang=\"x-default\" Harbour"));
        QCOMPARE(values.value("Xmp.dc.creator"), QString("Ann Example"));
        QCOMPARE(values.value("Xmp.dc.subject"), QString("Quay, Sea, Harbour, Places"));
        QCOMPARE(values.value("Xmp.lr.hierarchicalSubject"), QString("Places|Harbour|Quay"));
        QCOMPARE(values.value("Exif.Photo.DateTimeOriginal"), QString("2024:06:15 14:30:45"));
        QCOMPARE(values.value("Exif.Photo.OffsetTimeOriginal"), QString("-03:00"));
        for (const auto &key : values.keys())
            QVERIFY2(!key.startsWith("Exif.GPSInfo") && !key.startsWith("Exif.Photo.Lens") && !key.startsWith("Iptc."),
                     qPrintable(key));
        // The headline goes out as XMP; the city is location (decision 3 on issue #235), so it doesn't.
        QCOMPARE(values.value("Xmp.photoshop.Headline"), QString("Boats return"));
        QVERIFY(!values.contains("Xmp.photoshop.City"));

        // --include-location adds the position and implies the metadata, PNG too.
        const QString located = dir.filePath("located.png");
        const auto [locatedCode, locatedOut, locatedErr] = run({"--include-location", "export", photo, located});
        QVERIFY2(locatedCode == 0, locatedErr.constData());
        const auto source = readSourceMetadata(located);
        QVERIFY(source.gpsLatitude && std::abs(*source.gpsLatitude + 33.88) < 1e-6);
        QVERIFY(source.gpsLongitude && std::abs(*source.gpsLongitude + 151.21) < 1e-6);
        QCOMPARE(embeddedMetadata(located).value("Xmp.dc.title"), QString("lang=\"x-default\" Harbour"));
        // And the place names with it.
        QCOMPARE(embeddedMetadata(located).value("Xmp.photoshop.City"), QString("Sydney"));
        QCOMPARE(embeddedMetadata(located).value("Xmp.photoshop.Headline"), QString("Boats return"));

        // Without a sidecar only the capture time is embedded.
        const QString bare = dir.filePath("bare-out.jpg");
        const auto [bareCode, bareOut, bareErr] = run({"export", dir.filePath("bare.jpg"), bare, "--include-metadata"});
        QVERIFY2(bareCode == 0, bareErr.constData());
        values = embeddedMetadata(bare);
        QVERIFY(!values.contains("Xmp.dc.title"));
        QCOMPARE(values.value("Exif.Photo.DateTimeOriginal"), QString("2024:06:15 14:30:45"));

        // An unreadable sidecar is a warning, on stderr and in the JSON, not a silent omission.
        const QString broken = dir.filePath("broken.jpg");
        QVERIFY(QFile::copy(photo, broken));
        QFile brokenSidecar(dir.filePath("broken.xmp"));
        QVERIFY(brokenSidecar.open(QIODevice::WriteOnly) && brokenSidecar.write("<not xmp") > 0);
        brokenSidecar.close();
        const auto [warnCode, warnOut, warnErr] =
            run({"export", broken, dir.filePath("warned.jpg"), "--include-metadata", "--json"});
        QVERIFY2(warnCode == 0, warnErr.constData());
        QVERIFY2(warnErr.startsWith("Warning: The sidecar broken.xmp could not be read"), warnErr.constData());
        QVERIFY(QJsonDocument::fromJson(warnOut).object().value("warning").toString().contains("broken.xmp"));

        // A refused embed writes nothing and names the flag that was given.
        const QString crowded = dir.filePath("crowded.jpg");
        QVERIFY(QFile::copy(photo, crowded));
        QList<MetadataValue> many;
        for (int i = 0; i < 400; ++i)
            many.append({"Xmp.dc.subject", QString("%1 ").arg(i) + QString(240, 'k')});
        QCOMPARE(writeSidecar(dir.filePath("crowded.xmp"), many), QString());
        const QString refused = dir.filePath("refused.jpg");
        const auto [refusedCode, refusedOut, refusedErr] = run({"export", crowded, refused, "--include-location"});
        QCOMPARE(refusedCode, 1);
        QVERIFY2(refusedErr.contains("Export again without --include-location."), refusedErr.constData());
        QVERIFY(!QFileInfo::exists(refused));

        // Neither the original nor its sidecar is written.
        QCOMPARE(snapshot(photo), original);
        QCOMPARE(snapshot(dir.filePath("IMG_0001.xmp")), sidecar);
    }

    void cliExportNeverCarriesTheSourcesMetadata() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString executable = QDir(QCoreApplication::applicationDirPath()).filePath("photolab");
        const auto run = [&](const QStringList &args) {
            QProcess process;
            process.start(executable, args);
            process.waitForFinished(10000);
            return std::tuple{process.exitCode(), process.readAllStandardOutput(), process.readAllStandardError()};
        };
        const QSet<QString> time{"Exif.Image.Orientation", "Exif.Photo.DateTimeOriginal", "Exif.Photo.OffsetTimeOriginal",
                                 "Xmp.exif.DateTimeOriginal", "Xmp.photoshop.DateCreated"};
        const QSet<QString> gps{"Exif.Image.GPSTag", "Exif.GPSInfo.GPSVersionID", "Exif.GPSInfo.GPSLatitudeRef",
                                "Exif.GPSInfo.GPSLatitude", "Exif.GPSInfo.GPSLongitudeRef", "Exif.GPSInfo.GPSLongitude"};
        for (const QString sourceSuffix : {"png", "jpg"}) {
            const QString photo = dir.filePath("private." + sourceSuffix);
            QCOMPARE(writePrivatePhoto(photo), QString());
            for (const QString suffix : {"png", "jpg"}) {
                const struct {
                    QStringList flags;
                    QSet<QString> written;
                } cases[] = {{{}, {}}, {{"--include-metadata"}, time}, {{"--include-location"}, time | gps}};
                for (const auto &c : cases) {
                    const QString out =
                        dir.filePath(QString("%1-%2.%3").arg(sourceSuffix, c.flags.join("").mid(2), suffix));
                    const auto [code, stdOut, stdErr] = run(QStringList{"export", photo, out} + c.flags);
                    QVERIFY2(code == 0, stdErr.constData());
                    const QStringList leaks = leakedMetadata(out, c.written);
                    QVERIFY2(leaks.isEmpty(), qPrintable(out + ": " + leaks.join("; ")));
                    const auto values = embeddedMetadata(out);
                    for (const auto &key : c.written)
                        QVERIFY2(values.contains(key), qPrintable(out + ": " + key));
                }
            }
        }
    }

    void cliCheckPrintsExposureAsAFractionOnlyWhenItIsOne() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString executable = QDir(QCoreApplication::applicationDirPath()).filePath("photolab");
        const QList<std::pair<QString, QString>> cases{
            {"1/250", "1/250 s"}, {"10/2500", "1/250 s"}, {"333/1000", "1/3 s"}, {"1/4", "1/4 s"},
            {"6/10", "0.6 s"},    {"3/10", "0.3 s"},      {"4/5", "0.8 s"},      {"2/1", "2 s"},
            {"25/10", "2.5 s"}};
        for (const auto &[stored, printed] : cases) {
            const QString photo = dir.filePath("exposure.jpg");
            QFile::remove(photo);
            const QString problem = writeStampedPhoto(photo, {{"Exif.Photo.ExposureTime", stored}});
            QVERIFY2(problem.isEmpty(), qPrintable(problem));
            QProcess process;
            process.start(executable, {"check", photo});
            QVERIFY(process.waitForFinished(10000));
            QCOMPARE(process.exitCode(), 0);
            QCOMPARE(QString::fromUtf8(process.readAllStandardOutput()), "32 × 24\nExposure: " + printed + "\n");
        }
    }

    // Issue #144: --camera-profile develops a camera RAW through a DCP or ICC profile.
    void cliDevelopsThroughACameraProfile() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        SyntheticDng linear;
        linear.linear = true;
        const QString input = dir.filePath("camera.dng");
        QVERIFY(writeSyntheticDng(input, linear));
        const QString executable = QDir(QCoreApplication::applicationDirPath()).filePath("photolab");
        const auto run = [&](const QString &from, const QString &to, const QStringList &extra) {
            QProcess process;
            process.start(executable, QStringList{"export", from, to, "--overwrite", "--json"} + extra);
            process.waitForFinished(30000);
            return std::pair{process.exitCode(),
                             QJsonDocument::fromJson(process.readAllStandardOutput() + process.readAllStandardError()).object()};
        };
        // A forward matrix with red and blue swapped.
        const QList<double> swapped{0.1431, 0.3851, 0.4361, 0.0606, 0.7169, 0.2225, 0.7142, 0.0971, 0.0139};
        const QString dcp = dir.filePath("swap.dcp");
        QVERIFY(write(dcp, syntheticDcp({{50721, {10, {1, 0, 0, 0, 1, 0, 0, 0, 1}, {}}}, {50778, {3, {21}, {}}},
                                          {50964, {10, swapped, {}}}})));
        const QString straight = dir.filePath("straight.dcp");
        QVERIFY(write(straight, syntheticDcp({{50721, {10, {1, 0, 0, 0, 1, 0, 0, 0, 1}, {}}}, {50778, {3, {21}, {}}},
                                             {50964, {10, {0.4361, 0.3851, 0.1431, 0.2225, 0.7169, 0.0606, 0.0139,
                                                           0.0971, 0.7142}, {}}}})));
        QCOMPARE(run(input, dir.filePath("swap.png"), {"--camera-profile", dcp}).first, 0);
        QCOMPARE(run(input, dir.filePath("straight.png"), {"--camera-profile", straight}).first, 0);
        QCOMPARE(run(input, dir.filePath("builtin.png"), {}).first, 0);
        const QImage swappedOut(dir.filePath("swap.png")), straightOut(dir.filePath("straight.png")),
            builtin(dir.filePath("builtin.png"));
        QCOMPARE(swappedOut.size(), QSize(64, 48));
        for (const QPoint at : {QPoint(5, 5), QPoint(40, 30), QPoint(63, 47)}) {
            const QRgb a = swappedOut.pixel(at), b = straightOut.pixel(at);
            QVERIFY2(qAbs(qRed(a) - qBlue(b)) <= 1 && qAbs(qGreen(a) - qGreen(b)) <= 1 && qAbs(qBlue(a) - qRed(b)) <= 1,
                     qPrintable(QString("%1 %2").arg(a, 0, 16).arg(b, 0, 16)));
        }
        QVERIFY(straightOut != builtin);

        // Refusals.
        auto refused = [&](const QString &from, const QString &to, const QStringList &extra) {
            const auto result = run(from, to, extra);
            return result.first == 1 ? result.second.value("error").toString() : QString("exit %1").arg(result.first);
        };
        QVERIFY(write(dir.filePath("text.dcp"), "not a profile"));
        QCOMPARE(refused(input, dir.filePath("a.png"), {"--camera-profile", dir.filePath("text.dcp")}),
                 QString("The camera profile must be a DNG camera profile (.dcp) or an ICC profile."));
        QVERIFY(write(dir.filePath("broken.dcp"), QByteArray("IIRC\x08\0\0\0", 8)));
        QCOMPARE(refused(input, dir.filePath("a.png"), {"--camera-profile", dir.filePath("broken.dcp")}),
                 QString("The camera profile %1 is damaged.").arg(dir.filePath("broken.dcp")));
        QCOMPARE(refused(input, dir.filePath("a.png"), {"--camera-profile", dir.filePath("missing.dcp")}),
                 QString("Could not read the camera profile %1.").arg(dir.filePath("missing.dcp")));
        QVERIFY(write(dir.filePath("gray.icc"),
                      QColorSpace(QPointF(0.3457, 0.3585), QColorSpace::TransferFunction::SRgb).iccProfile()));
        QCOMPARE(refused(input, dir.filePath("a.png"), {"--camera-profile", dir.filePath("gray.icc")}),
                 QString("Photo Lab develops only through three-color DNG camera profiles and RGB ICC profiles."));
        QImage photo(8, 8, QImage::Format_RGB32);
        photo.fill(Qt::gray);
        QVERIFY(photo.save(dir.filePath("photo.png")));
        QCOMPARE(refused(dir.filePath("photo.png"), dir.filePath("a.png"), {"--camera-profile", dcp}),
                 QString("--camera-profile applies only to a camera RAW photo."));
        QCOMPARE(refused(input, dir.filePath("a.dng"), {"--camera-profile", dcp}),
                 QString("A DNG keeps the camera RAW data, so it can't take --camera-profile. Leave it out."));
        QVERIFY(!QFileInfo::exists(dir.filePath("a.png")) && !QFileInfo::exists(dir.filePath("a.dng")));
    }

    // Issue #144, slice 5: --look applies a .cube look before the other adjustments, by --look-amount.
    void cliDevelopsThroughALook() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString executable = QDir(QCoreApplication::applicationDirPath()).filePath("photolab");
        const auto run = [&](const QString &from, const QString &to, const QStringList &extra) {
            QProcess process;
            process.start(executable, QStringList{"export", from, to, "--overwrite", "--json"} + extra);
            process.waitForFinished(30000);
            return std::pair{process.exitCode(),
                             QJsonDocument::fromJson(process.readAllStandardOutput() + process.readAllStandardError()).object()};
        };
        auto refused = [&](const QString &from, const QString &to, const QStringList &extra) {
            const auto result = run(from, to, extra);
            return result.first == 1 ? result.second.value("error").toString() : QString("exit %1").arg(result.first);
        };
        QImage photo(8, 8, QImage::Format_RGB32);
        photo.fill(QColor(200, 100, 20));
        const QString input = dir.filePath("photo.png");
        QVERIFY(photo.save(input));
        // Red and blue change places; and one that sets red to a quarter.
        QByteArray swap = "LUT_3D_SIZE 2\n", quarter = "LUT_3D_SIZE 2\n";
        for (int i = 0; i < 8; ++i) {
            swap += QByteArray::number(i >> 2 & 1) + ' ' + QByteArray::number(i >> 1 & 1) + ' ' + QByteArray::number(i & 1) + '\n';
            quarter += "0.25 " + QByteArray::number(i >> 1 & 1) + ' ' + QByteArray::number(i >> 2 & 1) + '\n';
        }
        QVERIFY(write(dir.filePath("swap.cube"), swap));
        QVERIFY(write(dir.filePath("quarter.cube"), quarter));
        QCOMPARE(run(input, dir.filePath("full.png"), {"--look", dir.filePath("swap.cube")}).first, 0);
        QCOMPARE(QImage(dir.filePath("full.png")).pixel(3, 3), qRgb(20, 100, 200));
        QCOMPARE(run(input, dir.filePath("half.png"), {"--look", dir.filePath("swap.cube"), "--look-amount", "50"}).first, 0);
        QCOMPARE(QImage(dir.filePath("half.png")).pixel(3, 3), qRgb(110, 100, 110));
        // Before the adjustments: exposure brightens the quarter the look leaves (64 to about 90).
        QCOMPARE(run(input, dir.filePath("bright.png"), {"--look", dir.filePath("quarter.cube"), "--exposure", "1"}).first, 0);
        const int red = qRed(QImage(dir.filePath("bright.png")).pixel(3, 3));
        QVERIFY2(red > 80 && red < 110, qPrintable(QString::number(red)));
        // At 16 bits too.
        QCOMPARE(run(input, dir.filePath("deep.png"), {"--look", dir.filePath("swap.cube"), "--bit-depth", "16"}).first, 0);
        const QImage deep(dir.filePath("deep.png"));
        QCOMPARE(deep.depth(), 64);
        QCOMPARE(deep.convertToFormat(QImage::Format_RGB32).pixel(3, 3), qRgb(20, 100, 200));

        // Refusals, writing nothing.
        QVERIFY(write(dir.filePath("text.cube"), "Hello\n"));
        QCOMPARE(refused(input, dir.filePath("a.png"), {"--look", dir.filePath("text.cube")}),
                 QString("The look must be a .cube file."));
        QVERIFY(write(dir.filePath("broken.cube"), "LUT_3D_SIZE 2\n0 0 0\n"));
        QCOMPARE(refused(input, dir.filePath("a.png"), {"--look", dir.filePath("broken.cube")}),
                 QString("The look %1 is damaged.").arg(dir.filePath("broken.cube")));
        QVERIFY(write(dir.filePath("1d.cube"), "LUT_1D_SIZE 2\n0 0 0\n1 1 1\n"));
        QCOMPARE(refused(input, dir.filePath("a.png"), {"--look", dir.filePath("1d.cube")}),
                 QString("Photo Lab takes only 3D .cube looks of up to 129 points a side."));
        QCOMPARE(refused(input, dir.filePath("a.png"), {"--look", dir.filePath("missing.cube")}),
                 QString("Could not read the look %1.").arg(dir.filePath("missing.cube")));
        for (const QString amount : {"0", "101", "50.5", "x"})
            QCOMPARE(refused(input, dir.filePath("a.png"), {"--look", dir.filePath("swap.cube"), "--look-amount", amount}),
                     QString("The look amount must be a whole percent from 1 to 100."));
        QCOMPARE(refused(input, dir.filePath("a.png"), {"--look-amount", "50"}), QString("--look-amount needs --look."));
        SyntheticDng raw;
        QVERIFY(writeSyntheticDng(dir.filePath("camera.dng"), raw));
        QCOMPARE(refused(dir.filePath("camera.dng"), dir.filePath("a.dng"), {"--look", dir.filePath("swap.cube")}),
                 QString("A DNG keeps the camera RAW data, so it can't take --look. Leave it out."));
        QVERIFY(!QFileInfo::exists(dir.filePath("a.png")) && !QFileInfo::exists(dir.filePath("a.dng")));
    }
};

QTEST_MAIN(CliTests)
#include "cli_tests.moc"
