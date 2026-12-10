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

#include "editor/backend.h"
#include "editor/filepicker.h"
#include "editor/importcopy.h"
#include "editor/offlinepreview.h"
#include "imaging/develop.h"
#include "imaging/photo_io.h"
#include "platform/theme.h"
#include "platform/translator.h"
#include "ui/photoprovider.h"

namespace {

class CatalogTestPicker : public FilePicker {
public:
    void openPhotos() override {}
    void openImportFolder() override {}
    void openReplacementPhoto() override { ++replacementRequests; }
    int replacementRequests = 0;
    void openImportDestination() override { ++destinationRequests; }
    int destinationRequests = 0;
    void exportPhoto(const QUrl &) override {}
    void saveCatalogBackup(const QUrl &) override {}
    void openCatalogBackup() override {}
};

bool write(const QString &path, const QByteArray &contents) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size();
}

int lines(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll().count('\n') : 0;
}

// The window's item with this objectName. What a Repeater, ListView or Loader
// makes isn't a QObject child of the window, so findChild never finds it; walk
// the items instead. Popups aren't items: find those with findChild.
QQuickItem *item(QQuickItem *from, const QString &name) {
    for (auto *child : from->childItems()) {
        if (child->objectName() == name)
            return child;
        if (auto *found = item(child, name))
            return found;
    }
    return nullptr;
}

// A hyprctl that answers with response.json beside it and counts its calls.
QString fakeHyprctl(const QString &directory) {
    const QString command = directory + "/hyprctl";
    write(command, "#!/bin/bash\necho >> '" + directory.toUtf8() + "/calls'\ncat '" + directory.toUtf8()
                       + "/response.json'\n");
    QFile::setPermissions(command, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    return command;
}

QJsonObject readCatalog(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject();
}

// The placeholders in a text, sorted: %1 to %99, and the count (%n, %Ln).
QStringList placeholders(const QString &text) {
    static const QRegularExpression placeholder("%L?(?:[1-9][0-9]?|n)");
    QStringList found;
    for (auto it = placeholder.globalMatch(text); it.hasNext();)
        found << it.next().captured();
    found.sort();
    return found;
}

// Every text the sources hand to qsTr() or tr(), and whether a call passes it
// a count. It walks the code a token at a time, so a string never hides a
// comment or the other way round, C++'s adjacent literals join, and QML's
// single quotes count. A text that isn't a literal can't be in a catalog.
QMap<QString, bool> translatables(const QString &folder, QStringList *problems) {
    QMap<QString, bool> found;
    QDirIterator sources(folder, {"*.qml", "*.js", "*.cpp", "*.h"}, QDir::Files, QDirIterator::Subdirectories);
    while (sources.hasNext()) {
        const QFileInfo info(sources.next());
        QFile file(info.filePath());
        if (!file.open(QIODevice::ReadOnly))
            continue;
        const QString code = QString::fromUtf8(file.readAll());
        qsizetype i = 0;
        auto literal = [&](QString *text) {
            const QChar quote = code[i++];
            for (; i < code.size() && code[i] != quote; ++i) {
                if (code[i] == '\\' && i + 1 < code.size()) {
                    const QChar escaped = code[++i];
                    const int digits = escaped == 'u' ? 4 : escaped == 'x' ? 2 : 0;
                    bool hex = false;
                    const ushort unit = code.mid(i + 1, digits).toUShort(&hex, 16);
                    if (digits && hex) {
                        *text += QChar(unit);
                        i += digits;
                    } else {
                        *text += escaped == 'n' ? QChar('\n') : escaped == 't' ? QChar('\t') : escaped;
                    }
                } else {
                    *text += code[i];
                }
            }
            ++i;
        };
        auto skipSpace = [&] {
            while (i < code.size() && code[i].isSpace())
                ++i;
        };
        while (i < code.size()) {
            const QChar c = code[i];
            if (code.mid(i, 2) == "//") {
                i = code.indexOf('\n', i);
                if (i < 0)
                    break;
            } else if (code.mid(i, 2) == "/*") {
                i = code.indexOf("*/", i + 2);
                if (i < 0)
                    break;
                i += 2;
            } else if (c == '"' || c == '\'') {
                QString skipped;
                literal(&skipped);
            } else if (c.isLetter() || c == '_') {
                const qsizetype start = i;
                while (i < code.size() && (code[i].isLetterOrNumber() || code[i] == '_'))
                    ++i;
                const QString word = code.mid(start, i - start);
                skipSpace();
                if ((word != "qsTr" && word != "tr") || i >= code.size() || code[i] != '(')
                    continue;
                ++i;
                skipSpace();
                if (i >= code.size() || (code[i] != '"' && code[i] != '\'')) {
                    *problems << info.fileName() + ": not a literal: " + code.mid(start, 40);
                    continue;
                }
                QString text;
                do {
                    literal(&text);
                    skipSpace();
                } while (i < code.size() && code[i] == '"');
                // The arguments after the text, to the call's closing parenthesis.
                int depth = 0, commas = 0;
                while (i < code.size()) {
                    const QChar d = code[i];
                    if (d == '"' || d == '\'') {
                        QString skipped;
                        literal(&skipped);
                        continue;
                    }
                    if (d == '(' || d == '[' || d == '{')
                        ++depth;
                    else if ((d == ')' || d == ']' || d == '}') && depth-- == 0)
                        break;
                    else if (d == ',' && depth == 0)
                        ++commas;
                    ++i;
                }
                found[text] = found.value(text) || commas >= 2;
            } else {
                ++i;
            }
        }
    }
    return found;
}

} // namespace

class PhotoLabTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { QQuickStyle::setStyle("Material"); }

    void developsExportsAndProtectsTheOriginal() {
        QTemporaryDir dir;
        QImage source(32, 20, QImage::Format_RGB32);
        source.fill(QColor(72, 82, 95));
        const auto path = dir.filePath("source.png");
        QVERIFY(source.save(path));
        Backend backend;
        QSignalSpy status(&backend, &Backend::statusChanged);
        backend.importPhotos({QUrl::fromLocalFile(path)});
        QTRY_VERIFY(!backend.busy());
        QCOMPARE(backend.name(), QString("source.png"));
        QCOMPARE(backend.dimensions(), QSize(32, 20));

        backend.adjust(Adjustments::Exposure, 50);
        backend.adjust(Adjustments::Exposure, 100);
        backend.finishAdjustment();
        QVERIFY(backend.dirty());
        QVERIFY(backend.preview().pixelColor(0, 0).red() > 72);
        backend.undo();
        QVERIFY(!backend.dirty());
        QVERIFY(!backend.canUndo());
        backend.redo();
        backend.rotate(true);
        QCOMPARE(backend.dimensions(), QSize(20, 32));

        backend.exportPhoto(QUrl::fromLocalFile(path));
        QCOMPARE(status.last().first().toInt(), 3);
        QCOMPARE(QImage(path).pixelColor(0, 0), QColor(72, 82, 95));
        const auto exportPath = dir.filePath("result.png");
        backend.exportPhoto(QUrl::fromLocalFile(exportPath));
        QTRY_VERIFY(!backend.busy());
        QCOMPARE(QImage(exportPath).size(), QSize(20, 32));
        QVERIFY(!backend.dirty());
    }

    void cropsAndRotatesAtFullResolution() {
        QTemporaryDir dir;
        QImage source(1600, 1200, QImage::Format_RGB32);
        source.fill(Qt::red);
        for (int y = 0; y < 300; ++y)
            for (int x = 0; x < 800; ++x)
                source.setPixelColor(x, y, Qt::blue);
        const auto input = dir.filePath("source.png");
        QVERIFY(source.save(input));
        Backend backend;
        backend.importPhotos({QUrl::fromLocalFile(input)});
        QTRY_VERIFY(!backend.busy());
        backend.applyCrop(QRectF(0, 0, 0.5, 0.25));
        QCOMPARE(backend.dimensions(), QSize(800, 300));
        QCOMPARE(backend.preview().size(), QSize(640, 240));

        backend.rotate(true);
        QCOMPARE(backend.dimensions(), QSize(300, 800));
        QCOMPARE(backend.cropRect(), QRectF(0.75, 0, 0.25, 0.5));
        backend.rotate(false);
        QCOMPARE(backend.cropRect(), QRectF(0, 0, 0.5, 0.25));
        backend.undo();
        QCOMPARE(backend.dimensions(), QSize(300, 800));
        backend.undo();
        QCOMPARE(backend.dimensions(), QSize(800, 300));
        backend.redo();

        const auto output = dir.filePath("crop.png");
        backend.exportPhoto(QUrl::fromLocalFile(output));
        QTRY_VERIFY(!backend.busy());
        QImage exported(output);
        QCOMPARE(exported.size(), QSize(300, 800));
        QCOMPARE(exported.pixelColor(150, 400), QColor(Qt::blue));

        backend.applyCrop(QRectF(0, 0, 1, 1));
        QCOMPARE(backend.dimensions(), QSize(1200, 1600));
        QCOMPARE(QImage(input).size(), QSize(1600, 1200));
    }

    void appliesEachEffectWithoutChangingAlpha() {
        QImage source(96, 72, QImage::Format_ARGB32);
        for (int y = 0; y < source.height(); ++y) {
            for (int x = 0; x < source.width(); ++x) {
                const int tone = (x < 48 ? 60 : 200) + (x + y) % 14;
                source.setPixelColor(x, y, QColor(tone, tone, tone, x < 5 ? 128 : 255));
            }
        }
        const QImage base = developPhoto(source, {});
        for (int control = Adjustments::Texture; control < Adjustments::Count; ++control) {
            Adjustments edits;
            edits.values[control] = 100;
            const QImage effect = developPhoto(source, edits);
            QVERIFY2(effect != base, qPrintable(QString("Control %1 did not affect pixels").arg(control)));
            QCOMPARE(effect, developPhoto(source, edits));
            QCOMPARE(effect.pixelColor(0, 0).alpha(), 128);
        }

        Adjustments vignette;
        vignette.values[Adjustments::Vignette] = -100;
        const auto darkEdges = developPhoto(source, vignette);
        QVERIFY(darkEdges.pixelColor(0, 0).red() < base.pixelColor(0, 0).red());
        QCOMPARE(darkEdges.pixelColor(48, 36), base.pixelColor(48, 36));
    }

    void exportsEffectsWithUndoAndRedo() {
        QTemporaryDir dir;
        QImage source(150, 120, QImage::Format_ARGB32);
        source.fill(QColor(120, 140, 180, 230));
        const auto input = dir.filePath("source.png");
        QVERIFY(source.save(input));
        Backend backend;
        backend.importPhotos({QUrl::fromLocalFile(input)});
        QTRY_VERIFY(!backend.busy());
        const auto before = backend.preview().pixelColor(0, 0);
        backend.adjust(Adjustments::Vignette, -100);
        backend.finishAdjustment();
        const auto edited = backend.preview().pixelColor(0, 0);
        QVERIFY(edited.red() < before.red());
        backend.undo();
        QCOMPARE(backend.preview().pixelColor(0, 0), before);
        backend.redo();
        QCOMPARE(backend.preview().pixelColor(0, 0), edited);
        const auto output = dir.filePath("effect.png");
        backend.exportPhoto(QUrl::fromLocalFile(output));
        QTRY_VERIFY(!backend.busy());
        QCOMPARE(QImage(output).pixelColor(0, 0), edited);
        QCOMPARE(QImage(input).pixelColor(0, 0), before);
    }

    void filtersAndSortsLibraryMetadata() {
        const QString zebra = "/photos/coast/Zebra.jpg";
        const QString alpha = "/photos/coast/alpha.jpg";
        const QString beta = "/photos/forest/Beta.jpg";
        PhotoListModel photos;
        photos.replace({zebra, alpha, beta}, {{4, 1, 3}, {2, -1, 3}, {5, 1, 0}});
        LibraryPhotoModel library(photos);

        library.setLibraryFilter("  .JPG ", 0, 2, -1, 2);
        QCOMPARE(library.rowCount(), 3);
        QCOMPARE(library.pathAt(0), alpha);
        QCOMPARE(library.pathAt(1), beta);
        QCOMPARE(library.sourceRowForPath(library.pathAt(0)), 1);

        library.setFolder("/photos/coast");
        library.setLibraryFilter("", 3, 1, 3, 3);
        QCOMPARE(library.rowCount(), 1);
        QCOMPARE(library.pathAt(0), zebra);
        photos.setCulling(1, {5, 1, 3});
        QCOMPARE(library.rowCount(), 2);
        QCOMPARE(library.pathAt(0), alpha);
        photos.setCulling(0, {4, -1, 3});
        QCOMPARE(library.rowCount(), 1);

        library.setFolder({});
        library.setAlbumPaths(true, {zebra, alpha});
        library.setLibraryFilter("", 0, 2, -1, 0);
        QCOMPARE(library.rowCount(), 2);
        QCOMPARE(library.pathAt(0), zebra);
        library.setLibraryFilter("", 0, 2, -1, 1);
        QCOMPARE(library.pathAt(0), alpha);
        library.setLibraryFilter("beta", 0, 2, -1, 1);
        QCOMPARE(library.rowCount(), 0);
        library.setAlbumPaths(false, {});
        QCOMPARE(library.rowCount(), 1);
        QCOMPARE(library.pathAt(0), beta);
    }

    void filtersLargeLibraryByFullFolderPath() {
        PhotoListModel photos;
        LibraryPhotoModel library(photos);
        QStringList paths;
        for (int i = 0; i < 1000; ++i) {
            const QString parent = i % 2 == 0 ? "/offline/Photos" : "/other/Photos";
            paths.append(parent + QString("/photo-%1.png").arg(i));
        }
        photos.append(paths);
        QCOMPARE(library.folders(), QStringList({"/offline/Photos", "/other/Photos"}));
        library.setFolder("/other/Photos");
        QCOMPARE(library.rowCount(), 500);
        QCOMPARE(library.pathAt(0), paths[1]);
        QCOMPARE(library.sourceRowForPath(paths[11]), 11);
        QCOMPARE(library.rowForPath(paths[11]), 5);
        QCOMPARE(library.rowForPath(paths[10]), -1);
        photos.append({"/another folder/ü.png"});
        QCOMPARE(library.folders().size(), 3);
        QCOMPARE(library.rowCount(), 500);
        photos.replace({"/replacement/image.png"});
        QCOMPARE(library.folder(), QString());
        QCOMPARE(library.rowCount(), 1);
        QCOMPARE(library.pathAt(0), QString("/replacement/image.png"));
    }

    void skipsExactReferenceDuplicates() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(QDir(dir.path()).mkdir("copies"));
        const auto photo = dir.filePath("photo.bmp");
        const auto exactCopy = dir.filePath("copies/copy.bmp");
        const auto distinct = dir.filePath("distinct.bmp");
        const auto laterCopy = dir.filePath("later-copy.bmp");
        const auto damaged = dir.filePath("damaged.bmp");
        const auto catalog = dir.filePath("catalog.sqlite3");
        QImage original(20, 12, QImage::Format_RGB32);
        original.fill(Qt::red);
        QVERIFY(original.save(photo));
        QVERIFY(QFile::copy(photo, exactCopy));
        QImage other = original;
        other.fill(Qt::blue);
        QVERIFY(other.save(distinct));
        QCOMPARE(QFileInfo(photo).size(), QFileInfo(distinct).size());
        QFile invalid(damaged);
        QVERIFY(invalid.open(QIODevice::WriteOnly));
        QCOMPARE(invalid.write("invalid photo"), 13);
        invalid.close();

        const auto fingerprint = [](const QString &path) {
            QFile file(path);
            if (!file.open(QIODevice::ReadOnly))
                return QByteArray{};
            return QCryptographicHash::hash(file.readAll(), QCryptographicHash::Sha256);
        };
        const auto originalHash = fingerprint(photo);
        {
            Backend backend;
            QSignalSpy duplicates(&backend, &Backend::importDuplicatesSkipped);
            QSignalSpy status(&backend, &Backend::statusChanged);
            backend.openCatalog(catalog);
            QTRY_VERIFY(!backend.busy());
            backend.importPhotos({QUrl::fromLocalFile(photo), QUrl::fromLocalFile(exactCopy),
                                  QUrl::fromLocalFile(distinct), QUrl::fromLocalFile(damaged)});
            QTRY_VERIFY(!backend.busy() && !backend.catalogSaving());
            QCOMPARE(backend.photoModel()->rowCount(), 2);
            QCOMPARE(backend.photoModel()->rowForPath(exactCopy), -1);
            QCOMPARE(backend.selected(), 0);
            QCOMPARE(duplicates.last().first().toInt(), 1);
            QCOMPARE(status.last().first().toInt(), 2);
            backend.adjust(Adjustments::Exposure, 25);
            backend.finishAdjustment();
            QTRY_VERIFY(!backend.catalogSaving());
            backend.importPhotos({QUrl::fromLocalFile(photo)});
            QCOMPARE(backend.photoModel()->rowCount(), 2);
            QCOMPARE(status.last().first().toInt(), 1);
        }

        Backend reopened;
        QSignalSpy duplicates(&reopened, &Backend::importDuplicatesSkipped);
        reopened.openCatalog(catalog);
        QTRY_VERIFY(reopened.sourceReady() && !reopened.busy());
        reopened.importPhotos({QUrl::fromLocalFile(exactCopy)});
        QTRY_VERIFY(!reopened.busy());
        QCOMPARE(duplicates.last().first().toInt(), 1);
        QCOMPARE(reopened.photoModel()->rowCount(), 2);
        QCOMPARE(reopened.selected(), 0);
        QCOMPARE(reopened.values().at(Adjustments::Exposure).toInt(), 25);
        QCOMPARE(fingerprint(photo), originalHash);
        QCOMPARE(fingerprint(exactCopy), originalHash);

        // An offline original cannot establish that a new path is a duplicate.
        QVERIFY(QFile::rename(photo, laterCopy));
        reopened.importPhotos({QUrl::fromLocalFile(exactCopy)});
        QTRY_VERIFY(!reopened.busy() && !reopened.catalogSaving());
        QCOMPARE(duplicates.last().first().toInt(), 0);
        QCOMPARE(reopened.photoModel()->rowCount(), 3);
        QCOMPARE(reopened.photoModel()->rowForPath(photo), 0);
        QCOMPARE(fingerprint(laterCopy), originalHash);
    }

    void scansNestedPhotoFoldersAndCopiesSelectedFilesWithPrefix() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(QDir(dir.path()).mkpath("card/DCIM"));
        QVERIFY(QDir(dir.path()).mkdir("out"));
        const auto root = dir.filePath("card");
        const auto destination = dir.filePath("out");
        const auto first = dir.filePath("card/DCIM/first.bmp");
        const auto second = dir.filePath("card/DCIM/second.bmp");
        QImage image(20, 24, QImage::Format_RGB32);
        image.fill(Qt::cyan);
        QVERIFY(image.save(first));
        image.fill(Qt::red);
        QVERIFY(image.save(second));
        QVERIFY(write(dir.filePath("card/DCIM/notes.txt"), "not a photo"));

        Backend backend;
        QSignalSpy scan(&backend, &Backend::importFolderScanned);
        backend.scanImportFolder(QUrl::fromLocalFile(root));
        QTRY_COMPARE(scan.size(), 1);
        const auto files = scan.first().first().toList();
        QCOMPARE(files.size(), 2);
        QCOMPARE(files.at(0).toMap().value("name").toString(), QString("DCIM/first.bmp"));
        QCOMPARE(files.at(1).toMap().value("name").toString(), QString("DCIM/second.bmp"));
        const auto selected = files.at(1).toMap().value("url").toUrl();
        backend.importCopies({selected}, destination, "../");
        QCOMPARE(backend.photoModel()->rowCount(), 0);
        backend.importCopies({selected}, destination, "trip-");
        QTRY_VERIFY(!backend.busy());
        QCOMPARE(backend.photoModel()->rowCount(), 1);
        const auto copied = QDir(destination).filePath("trip-second.bmp");
        QCOMPARE(backend.photoModel()->rowForPath(copied), 0);
        QCOMPARE(QImage(copied).pixelColor(0, 0), QColor(Qt::red));
        QVERIFY(QFileInfo::exists(second));
        QVERIFY(QFileInfo::exists(first));
    }

    void copiesReferencesWithoutOverwritingDestination() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(QDir(dir.path()).mkdir("copies"));
        const auto destination = dir.filePath("copies");
        const auto catalog = dir.filePath("catalog.sqlite3");
        const auto original = dir.filePath("photo.bmp");
        const auto occupied = QDir(destination).filePath("photo.bmp");
        const auto numbered = QDir(destination).filePath("photo (2).bmp");
        const auto copied = QDir(destination).filePath("photo (3).bmp");
        const auto alreadyThere = QDir(destination).filePath("existing.bmp");
        QImage image(24, 18, QImage::Format_RGB32);
        image.fill(Qt::cyan);
        QVERIFY(image.save(original));
        QVERIFY(write(occupied, "keep this file"));
        QVERIFY(write(numbered, "keep this file too"));
        image.fill(Qt::green);
        QVERIFY(image.save(alreadyThere));

        const auto hash = [](const QString &path) {
            QFile file(path);
            return file.open(QIODevice::ReadOnly) ? hashImportFile(file, [] { return false; }) : QByteArray{};
        };
        const auto originalHash = hash(original);
        const auto occupiedHash = hash(occupied);
        const auto numberedHash = hash(numbered);
        {
            Backend backend;
            QSignalSpy done(&backend, &Backend::copyImportFinished);
            QSignalSpy status(&backend, &Backend::statusChanged);
            backend.openCatalog(catalog);
            QTRY_VERIFY(!backend.busy());
            backend.importCopies({QUrl::fromLocalFile(original)}, occupied);
            QCOMPARE(status.last().first().toInt(), 9);
            QCOMPARE(backend.photoModel()->rowCount(), 0);
            backend.importCopies({QUrl::fromLocalFile(original), QUrl::fromLocalFile(alreadyThere)}, destination);
            QTRY_COMPARE(done.size(), 1);
            QTRY_VERIFY(!backend.catalogSaving());
            QCOMPARE(done.first(), QList<QVariant>({2, 0, false}));
            QCOMPARE(backend.photoModel()->rowForPath(copied), 0);
            QCOMPARE(backend.photoModel()->rowForPath(alreadyThere), 1);
            QCOMPARE(backend.photoModel()->rowForPath(original), -1);
            QCOMPARE(hash(copied), originalHash);
            QCOMPARE(hash(occupied), occupiedHash);
            QCOMPARE(hash(numbered), numberedHash);
        }

        Backend reopened;
        QSignalSpy done(&reopened, &Backend::copyImportFinished);
        QSignalSpy duplicates(&reopened, &Backend::importDuplicatesSkipped);
        reopened.openCatalog(catalog);
        QTRY_VERIFY(reopened.sourceReady() && !reopened.busy());
        QCOMPARE(reopened.photoModel()->rowForPath(copied), 0);
        reopened.importCopies({QUrl::fromLocalFile(original), QUrl::fromLocalFile(alreadyThere)}, destination);
        QTRY_COMPARE(done.size(), 1);
        QCOMPARE(done.first(), QList<QVariant>({0, 0, false}));
        QCOMPARE(duplicates.last().first().toInt(), 2);
        QCOMPARE(reopened.photoModel()->rowCount(), 2);
        QCOMPARE(hash(original), originalHash);
        const auto files = QDir(destination).entryList(QDir::Files | QDir::Hidden);
        QCOMPARE(files.size(), 4);
    }

    void reservesPathsOfOfflineCatalogCopies_data() {
        QTest::addColumn<QString>("originalName");
        QTest::newRow("same-name") << QString("photo.bmp");
        QTest::newRow("case-alias") << QString("PHOTO.BMP");
    }

    void reservesPathsOfOfflineCatalogCopies() {
        QFETCH(QString, originalName);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(QDir(dir.path()).mkdir("copies"));
        const auto destination = dir.filePath("copies");
        const auto catalog = dir.filePath("catalog.sqlite3");
        const auto firstSource = dir.filePath(originalName);
        const auto source = dir.filePath("photo.bmp");
        const auto offline = QDir(destination).filePath(originalName);
        const auto replacement = QDir(destination).filePath("photo (2).bmp");
        QImage image(24, 18, QImage::Format_RGB32);
        image.fill(Qt::cyan);
        QVERIFY(image.save(firstSource));
        {
            Backend backend;
            backend.openCatalog(catalog);
            QTRY_VERIFY(!backend.busy());
            backend.importCopies({QUrl::fromLocalFile(firstSource)}, destination);
            QTRY_VERIFY(!backend.busy() && !backend.catalogSaving());
            QCOMPARE(backend.photoModel()->rowForPath(offline), 0);
        }

        QVERIFY(QFile::remove(offline));
        image.fill(Qt::magenta);
        QVERIFY(image.save(source));
        {
            Backend backend;
            backend.openCatalog(catalog);
            QTRY_VERIFY(backend.sourceMissing() && !backend.busy());
            backend.importCopies({QUrl::fromLocalFile(source)}, destination);
            QTRY_VERIFY(!backend.busy() && !backend.catalogSaving());
            QVERIFY(backend.catalogSaveError().isEmpty());
            QVERIFY(!QFileInfo::exists(offline));
            QCOMPARE(QImage(replacement).pixelColor(0, 0), QColor(Qt::magenta));
            QCOMPARE(backend.photoModel()->rowForPath(offline), 0);
            QCOMPARE(backend.photoModel()->rowForPath(replacement), 1);
        }

        Backend reopened;
        reopened.openCatalog(catalog);
        QTRY_VERIFY(reopened.sourceReady() && !reopened.busy());
        QCOMPARE(reopened.photoModel()->rowCount(), 2);
        QCOMPARE(reopened.photoModel()->rowForPath(offline), 0);
        QCOMPARE(reopened.photoModel()->rowForPath(replacement), 1);
        QCOMPARE(reopened.originalPreview().pixelColor(0, 0), QColor(Qt::magenta));
    }

    void discardsInterruptedStagingFiles() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(QDir(dir.path()).mkdir("copies"));
        const auto destination = dir.filePath("copies");
        const auto path = dir.filePath("large.bmp");
        const auto moved = dir.filePath("moved.bmp");
        const QByteArray source(1024 * 1024, 'a');
        QVERIFY(write(path, source));

        const auto stagingHasData = [&] {
            const auto files = QDir(destination).entryInfoList(QDir::Files | QDir::Hidden);
            return !files.isEmpty() && files.first().size() > 0;
        };
        QFileInfo info(path);
        info.stat();
        // The third check is after the first chunk was written.
        int checks = 0;
        const auto cancel = [&] { return ++checks >= 3; };
        QVERIFY(copyImportFile(info, destination, {}, cancel).isEmpty());
        QVERIFY(checks >= 3);
        QVERIFY(QDir(destination).entryList(QDir::Files | QDir::Hidden).isEmpty());

        bool disconnected = false;
        const auto disconnect = [&] {
            if (!disconnected && stagingHasData())
                disconnected = QFile::rename(path, moved);
            return false;
        };
        QVERIFY(copyImportFile(info, destination, {}, disconnect).isEmpty());
        QVERIFY(disconnected);
        QVERIFY(QDir(destination).entryList(QDir::Files | QDir::Hidden).isEmpty());
        QFile preserved(moved);
        QVERIFY(preserved.open(QIODevice::ReadOnly));
        QCOMPARE(preserved.readAll(), source);
    }

    void cancellingCopyImportKeepsCompletedPhotos() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(QDir(dir.path()).mkdir("copies"));
        const auto destination = dir.filePath("copies");
        const auto catalog = dir.filePath("catalog.sqlite3");
        const auto first = dir.filePath("first.bmp");
        const auto second = dir.filePath("second.bmp");
        const auto copiedFirst = QDir(destination).filePath("first.bmp");
        const auto copiedSecond = QDir(destination).filePath("second.bmp");
        QImage small(24, 18, QImage::Format_RGB32);
        small.fill(Qt::cyan);
        QVERIFY(small.save(first));
        QImage large(4096, 3072, QImage::Format_RGB32);
        large.fill(Qt::blue);
        QVERIFY(large.save(second));

        {
            Backend backend;
            backend.openCatalog(catalog);
            QTRY_VERIFY(!backend.busy());
            connect(backend.photoModel(), &QAbstractItemModel::rowsInserted, &backend,
                    [&] { backend.cancelCopyImport(); });
            QSignalSpy done(&backend, &Backend::copyImportFinished);
            backend.importCopies({QUrl::fromLocalFile(first), QUrl::fromLocalFile(second)}, destination);
            QTRY_COMPARE(done.size(), 1);
            QTRY_VERIFY(!backend.catalogSaving());
            QCOMPARE(done.first(), QList<QVariant>({1, 0, true}));
            QCOMPARE(backend.photoModel()->rowForPath(copiedFirst), 0);
            QVERIFY(!QFileInfo::exists(copiedSecond));
            QCOMPARE(QDir(destination).entryList(QDir::Files | QDir::Hidden), QStringList{"first.bmp"});
        }

        Backend reopened;
        reopened.openCatalog(catalog);
        QTRY_VERIFY(reopened.sourceReady());
        QCOMPARE(reopened.photoModel()->rowCount(), 1);
        QCOMPARE(reopened.photoModel()->rowForPath(copiedFirst), 0);
    }

    void importsProgressivelyWithoutLoadingEveryThumbnail() {
        QTemporaryDir dir;
        QList<QUrl> urls;
        QImage source(136, 88, QImage::Format_RGB32);
        for (int i = 0; i < 20; ++i) {
            source.fill(QColor(i, 60, 120));
            const auto path = dir.filePath(QString("photo-%1.png").arg(i));
            QVERIFY(source.save(path));
            urls.append(QUrl::fromLocalFile(path));
        }

        Backend backend;
        int firstEditableCount = 0;
        connect(&backend, &Backend::changed, this, [&] {
            if (firstEditableCount == 0 && backend.sourceReady() && backend.busy())
                firstEditableCount = backend.photoModel()->rowCount();
        });
        QSignalSpy rows(backend.photoModel(), &QAbstractItemModel::rowsInserted);
        QSignalSpy resets(backend.photoModel(), &QAbstractItemModel::modelReset);
        backend.importPhotos(urls);
        QTRY_VERIFY(!backend.busy());
        QCOMPARE(firstEditableCount, 1);
        QCOMPARE(backend.photoModel()->rowCount(), urls.size());
        QCOMPARE(rows.size(), 3); // First photo, a full batch, then the remainder.
        QVERIFY(resets.isEmpty());
        QVERIFY(backend.sourceReady());
        for (int row = 0; row < urls.size(); ++row)
            QVERIFY(backend.thumbnail(row).isNull());

        backend.select(19);
        QTRY_VERIFY(backend.sourceReady());
        QCOMPARE(backend.originalPreview().pixelColor(5, 5), QColor(19, 60, 120));
    }

    void cancelsUndemandedThumbnailsAndEvictsOldEntries() {
        QTemporaryDir dir;
        const QString first = dir.filePath("first.png");
        const QString second = dir.filePath("second.png");
        const QString third = dir.filePath("third.png");
        QImage source(136, 88, QImage::Format_RGB32);
        source.fill(Qt::red);
        QVERIFY(source.save(first));
        source.fill(Qt::green);
        QVERIFY(source.save(second));
        source.fill(Qt::blue);
        QVERIFY(source.save(third));

        Backend backend(nullptr, 64); // Enough for one decoded 136 by 88 thumbnail.
        backend.importPhotos({QUrl::fromLocalFile(first), QUrl::fromLocalFile(second), QUrl::fromLocalFile(third)});
        QTRY_VERIFY(!backend.busy());
        QSignalSpy updates(&backend, &Backend::thumbnailChanged);
        backend.requestThumbnail(first);
        QVERIFY(!backend.thumbnail(0).isNull());
        backend.releaseThumbnail(first);

        backend.requestThumbnail(second);
        backend.releaseThumbnail(second);
        backend.requestThumbnail(third);
        QTRY_VERIFY(!backend.thumbnail(2).isNull());
        QCOMPARE(backend.thumbnail(2).pixelColor(5, 5), QColor(Qt::blue));
        QVERIFY(backend.thumbnail(1).isNull());
        QVERIFY(backend.thumbnail(0).isNull());
        QCOMPARE(updates.size(), 2);

        backend.releaseThumbnail(third);
        backend.requestThumbnail(second);
        QTRY_VERIFY(!backend.thumbnail(1).isNull());
        QCOMPARE(backend.thumbnail(1).pixelColor(5, 5), QColor(Qt::green));
        QVERIFY(backend.thumbnail(2).isNull());
    }

    void restoresCatalogEditsAndSelection() {
        QTemporaryDir dir;
        const QString path = dir.filePath("catalog.sqlite3");
        const auto first = dir.filePath("first.png");
        const auto second = dir.filePath("second.png");
        QImage source(24, 32, QImage::Format_ARGB32);
        source.fill(QColor(180, 120, 50));
        QVERIFY(source.save(first));
        source.fill(QColor(70, 120, 180));
        QVERIFY(source.save(second));

        auto hash = [](const QString &photo) {
            QFile file(photo);
            if (!file.open(QIODevice::ReadOnly))
                return QByteArray();
            return QCryptographicHash::hash(file.readAll(), QCryptographicHash::Sha256);
        };
        const auto firstHash = hash(first);
        const auto secondHash = hash(second);
        QVERIFY(!firstHash.isEmpty() && !secondHash.isEmpty());
        QImage expected;
        {
            Backend backend;
            backend.openCatalog(path, {QUrl::fromLocalFile(first), QUrl::fromLocalFile(second)});
            QTRY_VERIFY(!backend.busy());
            QCOMPARE(backend.photos(), QVariantList({"first.png", "second.png"}));
            backend.adjust(Adjustments::Exposure, 80);
            backend.finishAdjustment();
            backend.select(1);
            QTRY_VERIFY(backend.sourceReady());
            backend.adjust(Adjustments::Glow, 30);
            backend.finishAdjustment();
            backend.applyCrop(QRectF(0, 0, 0.5, 0.75));
            backend.rotate(true);
            backend.undo();
            backend.redo();
            expected = backend.preview();
            QVERIFY(!expected.isNull());
            QTRY_VERIFY(!backend.catalogSaving());
            QVERIFY2(backend.catalogSaveError().isEmpty(), qPrintable(backend.catalogSaveError()));
        }

        Backend reopened;
        reopened.openCatalog(path);
        QTRY_VERIFY(reopened.sourceReady());
        QCOMPARE(reopened.photos(), QVariantList({"first.png", "second.png"}));
        QCOMPARE(reopened.selected(), 1);
        QCOMPARE(reopened.values()[Adjustments::Glow].toInt(), 30);
        QCOMPARE(reopened.dimensions(), QSize(24, 12));
        QCOMPARE(reopened.preview(), expected);
        QVERIFY(!reopened.canUndo());
        reopened.importPhotos({QUrl::fromLocalFile(second)});
        QCOMPARE(reopened.photos().size(), 2);
        reopened.select(0);
        QTRY_VERIFY(reopened.sourceReady());
        QCOMPARE(reopened.values()[Adjustments::Exposure].toInt(), 80);
        QTRY_VERIFY(!reopened.catalogSaving());
        QCOMPARE(hash(first), firstHash);
        QCOMPARE(hash(second), secondHash);
    }

    void offlineCachePreservesFilesInUnownedDirectories() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(QDir(dir.path()).mkdir("existing"));
        const auto existing = dir.filePath("existing");
        const auto userPreview = QDir(existing).filePath(QString(64, 'a') + ".preview");
        QFile file(userPreview);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QVERIFY(file.resize(129 * 1024 * 1024));
        file.close();

        const auto catalog = dir.filePath("catalog.sqlite3");
        QVERIFY(QFile::link(existing, catalog + ".previews"));
        QImage image(20, 20, QImage::Format_RGB32);
        image.fill(Qt::red);
        saveOfflinePreview(catalog, "photo", {QByteArray(32, 'b'), image});
        pruneOfflinePreviews(catalog);
        QVERIFY(QFileInfo::exists(userPreview));
        QCOMPARE(QDir(existing).entryList(QDir::Files | QDir::Hidden).size(), 1);
        QVERIFY(readOfflinePreview(catalog, "photo").image.isNull());
    }

    void acceptsAChangedOriginalOnlyAfterConfirmation() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto catalog = dir.filePath("catalog.sqlite3");
        const auto source = dir.filePath("original.png");
        QImage image(40, 24, QImage::Format_RGB32);
        image.fill(Qt::cyan);
        QVERIFY(image.save(source));
        {
            Backend backend;
            backend.openCatalog(catalog, {QUrl::fromLocalFile(source)});
            QTRY_VERIFY(backend.sourceReady() && !backend.busy() && !backend.catalogSaving());
            backend.adjust(Adjustments::Exposure, 30);
            backend.finishAdjustment();
            QTRY_VERIFY(!backend.catalogSaving());
        }
        // Another app rewrites the file in place: same size, different bytes.
        image.fill(Qt::magenta);
        QVERIFY(image.save(source));
        {
            Backend backend;
            backend.openCatalog(catalog);
            QTRY_VERIFY(backend.sourceMissing() && !backend.busy());
            QVERIFY(backend.sourceChanged());
            QVERIFY(!backend.sourceReady());
            // Nothing is accepted until the user confirms.
            QTest::qWait(50);
            QVERIFY(backend.sourceMissing());
            backend.acceptChangedSource();
            QTRY_VERIFY(backend.sourceReady() && !backend.catalogTransfer());
            QVERIFY(backend.catalogTransferError().isEmpty());
            QVERIFY(!backend.sourceChanged());
            QCOMPARE(backend.values().at(Adjustments::Exposure).toInt(), 30);
        }
        {
            // The new fingerprint persists, so the file opens normally from now on.
            Backend backend;
            backend.openCatalog(catalog);
            QTRY_VERIFY(backend.sourceReady() && !backend.busy());
            QCOMPARE(backend.values().at(Adjustments::Exposure).toInt(), 30);
        }
        // A file of a different size is not offered as the same photo.
        QImage other(30, 30, QImage::Format_RGB32);
        other.fill(Qt::yellow);
        QVERIFY(other.save(source));
        {
            Backend backend;
            backend.openCatalog(catalog);
            QTRY_VERIFY(backend.sourceMissing() && !backend.busy());
            QVERIFY(!backend.sourceChanged());
            backend.acceptChangedSource();
            QTest::qWait(50);
            QVERIFY(!backend.catalogTransfer() && backend.sourceMissing());
        }
    }

    void displaysOfflinePreviewAndRelinksVerifiedOriginal_data() {
        QTest::addColumn<bool>("evictPreview");
        QTest::newRow("cached-preview") << false;
        QTest::newRow("evicted-preview") << true;
    }

    void displaysOfflinePreviewAndRelinksVerifiedOriginal() {
        QFETCH(bool, evictPreview);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto catalog = dir.filePath("catalog.sqlite3");
        const auto source = dir.filePath("original.png");
        const auto moved = dir.filePath("moved.png");
        const auto wrong = dir.filePath("wrong.png");
        const auto exported = dir.filePath("export.png");
        QImage image(40, 24, QImage::Format_RGB32);
        image.fill(Qt::cyan);
        QVERIFY(image.save(source));
        image.fill(Qt::red);
        QVERIFY(image.save(wrong));
        QString id;
        {
            Backend backend;
            backend.openCatalog(catalog, {QUrl::fromLocalFile(source)});
            QTRY_VERIFY(backend.sourceReady() && !backend.busy() && !backend.catalogSaving());
            backend.setPhotoCulling(0, 4, 1, 5);
            backend.toggleQuickCollection(0);
            backend.adjust(Adjustments::Exposure, 30);
            backend.finishAdjustment();
            QTRY_VERIFY(!backend.catalogSaving());
        }
        {
            const auto contents = loadCatalog(catalog);
            QCOMPARE(contents.photos.size(), 1);
            id = contents.photos.first().id;
        }
        if (evictPreview) {
            const auto fingerprint = readOfflinePreview(catalog, id).fingerprint;
            QCOMPARE(fingerprint.size(), 32);
            const QDir cache(catalog + ".previews");
            const auto records = cache.entryList({"*.preview"}, QDir::Files);
            QCOMPARE(records.size(), 1);
            QFile originalRecord(cache.filePath(records.first()));
            QVERIFY(originalRecord.open(QIODevice::ReadWrite));
            QVERIFY(originalRecord.setFileTime(QDateTime::currentDateTimeUtc().addDays(-1),
                                               QFileDevice::FileModificationTime));
            originalRecord.close();
            // A sparse record consumes the preview budget without writing 128 MiB.
            QFile filler(cache.filePath(QString(64, 'a') + ".preview"));
            QVERIFY(filler.open(QIODevice::WriteOnly | QIODevice::NewOnly));
            QVERIFY(filler.resize(128 * 1024 * 1024 + 32));
            filler.close();
            pruneOfflinePreviews(catalog);
            const auto pruned = readOfflinePreview(catalog, id);
            QVERIFY(pruned.image.isNull());
            QCOMPARE(pruned.fingerprint, fingerprint);
        }
        QVERIFY(QFile::rename(source, moved));
        QVERIFY(QFile::copy(wrong, source));
        {
            Backend offline;
            offline.openCatalog(catalog);
            QTRY_VERIFY(offline.sourceMissing() && !offline.busy());
            QVERIFY(!offline.sourceReady());
            QCOMPARE(offline.offlinePreviewReady(), !evictPreview);
            // A same-size file with other bytes at the saved path is offered as a changed original.
            QVERIFY(offline.sourceChanged());
            if (!evictPreview)
                QCOMPARE(offline.originalPreview().pixelColor(0, 0), QColor(Qt::cyan));
            offline.exportPhoto(QUrl::fromLocalFile(exported));
            QVERIFY(!QFileInfo::exists(exported));
            offline.relinkOriginal(QUrl::fromLocalFile(wrong));
            QTRY_VERIFY(!offline.catalogTransfer());
            QVERIFY(!offline.catalogTransferError().isEmpty());
            QCOMPARE(offline.photoModel()->rowForPath(source), 0);
            offline.relinkOriginal(QUrl::fromLocalFile(moved));
            QTRY_VERIFY(offline.sourceReady() && !offline.catalogTransfer());
            QVERIFY(offline.catalogTransferError().isEmpty());
            QCOMPARE(offline.selected(), 0);
            QCOMPARE(offline.values().at(Adjustments::Exposure).toInt(), 30);
            QCOMPARE(offline.photoModel()->rowForPath(moved), 0);
            offline.exportPhoto(QUrl::fromLocalFile(exported));
            QTRY_VERIFY(!offline.busy());
            QVERIFY(QFileInfo::exists(exported));
            QCOMPARE(QImage(moved).pixelColor(0, 0), QColor(Qt::cyan));
            QCOMPARE(QImage(source).pixelColor(0, 0), QColor(Qt::red));
        }
        const auto contents = loadCatalog(catalog);
        QCOMPARE(contents.photos.size(), 1);
        QCOMPARE(contents.photos.first().id, id);
        QCOMPARE(contents.photos.first().path, moved);
        QCOMPARE(contents.photos.first().culling.rating, 4);
        QCOMPARE(contents.photos.first().culling.flag, 1);
        QCOMPARE(contents.photos.first().culling.label, 5);
        QCOMPARE(contents.albums.first().photoIds, QStringList{id});
        QCOMPARE(contents.photos.first().edits.values[Adjustments::Exposure], 30);
    }

    void retainsCatalogRecordsForMissingOriginals() {
        QTemporaryDir dir;
        const auto catalog = dir.filePath("catalog.sqlite3");
        const auto path = dir.filePath("photo.png");
        const auto moved = dir.filePath("moved.png");
        QImage image(24, 16, QImage::Format_RGB32);
        image.fill(Qt::red);
        QVERIFY(image.save(path));
        {
            Backend backend;
            backend.openCatalog(catalog, {QUrl::fromLocalFile(path)});
            QTRY_VERIFY(backend.sourceReady());
            backend.adjust(Adjustments::Vignette, -50);
            backend.finishAdjustment();
            QTRY_VERIFY(!backend.catalogSaving());
            QVERIFY(backend.catalogSaveError().isEmpty());
        }

        QVERIFY(QFile::rename(path, moved));
        Backend reopened;
        reopened.openCatalog(catalog);
        QTRY_VERIFY(reopened.sourceMissing());
        QCOMPARE(reopened.photos().size(), 1);
        QCOMPARE(reopened.values()[Adjustments::Vignette].toInt(), -50);
        QVERIFY(QFile::rename(moved, path));
        reopened.retrySource();
        QTRY_VERIFY(reopened.sourceReady());
        QCOMPARE(reopened.values()[Adjustments::Vignette].toInt(), -50);
    }

    void retriesTheLatestEditAfterACatalogSaveFailure() {
        QTemporaryDir dir;
        const auto catalog = dir.filePath("catalog.sqlite3");
        const auto parked = dir.filePath("parked.sqlite3");
        const auto path = dir.filePath("photo.png");
        QImage image(24, 16, QImage::Format_RGB32);
        image.fill(Qt::red);
        QVERIFY(image.save(path));

        {
            Backend backend;
            backend.openCatalog(catalog, {QUrl::fromLocalFile(path)});
            QTRY_VERIFY(backend.sourceReady() && !backend.catalogSaving());
            QVERIFY(QFile::rename(catalog, parked));
            backend.adjust(Adjustments::Exposure, 30);
            backend.finishAdjustment();
            QTRY_VERIFY(!backend.catalogSaveError().isEmpty());
            backend.adjust(Adjustments::Exposure, 70);
            backend.finishAdjustment();
            QVERIFY(QFile::rename(parked, catalog));
            backend.retryCatalogSave();
            QTRY_VERIFY(!backend.catalogSaving());
            QVERIFY(backend.catalogSaveError().isEmpty());
        }

        Backend reopened;
        reopened.openCatalog(catalog);
        QTRY_VERIFY(reopened.sourceReady());
        QCOMPARE(reopened.values()[Adjustments::Exposure].toInt(), 70);
    }

    void persistsOrderedAlbumMembershipAcrossRestartAndRestore() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString catalog = dir.filePath("albums.sqlite3");
        const QString backup = dir.filePath("backup.sqlite3");
        const QString first = dir.filePath("first.png");
        const QString second = dir.filePath("second.png");
        QImage image(32, 20, QImage::Format_RGB32);
        image.fill(Qt::red);
        QVERIFY(image.save(first));
        image.fill(Qt::blue);
        QVERIFY(image.save(second));
        QString firstAlbum;
        QString secondAlbum;
        {
            Backend backend;
            backend.openCatalog(catalog, {QUrl::fromLocalFile(first), QUrl::fromLocalFile(second)});
            QTRY_VERIFY(backend.sourceReady() && backend.canBackupCatalog());
            backend.createAlbum("First album");
            backend.createAlbum("Second album");
            QCOMPARE(backend.albums().size(), 3);
            firstAlbum = backend.albums()[1].toMap().value("id").toString();
            secondAlbum = backend.albums()[2].toMap().value("id").toString();
            backend.addPhotoToAlbum(firstAlbum, 1);
            backend.addPhotoToAlbum(firstAlbum, 0);
            backend.addPhotoToAlbum(firstAlbum, 1);
            backend.addPhotoToAlbum(secondAlbum, 0);
            backend.toggleQuickCollection(0);
            backend.selectAlbum(firstAlbum);
            QCOMPARE(backend.libraryModel()->rowCount(), 2);
            QCOMPARE(backend.libraryModel()->pathAt(0), second);
            QCOMPARE(backend.libraryModel()->pathAt(1), first);
            QTRY_VERIFY(backend.canBackupCatalog());
            backend.createCatalogBackup(QUrl::fromLocalFile(backup));
            QTRY_VERIFY(!backend.catalogTransfer());
            QVERIFY2(backend.catalogTransferError().isEmpty(), qPrintable(backend.catalogTransferError()));
            backend.removePhotoFromAlbum(firstAlbum, 0);
            QCOMPARE(backend.libraryModel()->rowCount(), 1);
            backend.selectAlbum(secondAlbum);
            QCOMPARE(backend.libraryModel()->pathAt(0), first);
            QTRY_VERIFY(backend.canBackupCatalog());
        }

        {
            const auto contents = loadCatalog(catalog);
            QVERIFY2(contents.error.isEmpty(), qPrintable(contents.error));
            auto invalid = contents.albums;
            invalid[1].photoIds.append("missing-photo-id");
            QVERIFY(!saveCatalog(catalog, {}, contents.selection, invalid).isEmpty());
        }
        Backend reopened;
        reopened.openCatalog(catalog);
        QTRY_VERIFY(reopened.sourceReady() && reopened.canRestoreCatalog());
        reopened.selectAlbum(firstAlbum);
        QCOMPARE(reopened.libraryModel()->rowCount(), 1);
        QCOMPARE(reopened.libraryModel()->pathAt(0), second);
        reopened.selectAlbum(QuickCollectionId);
        QCOMPARE(reopened.libraryModel()->pathAt(0), first);
        reopened.restoreCatalogBackup(QUrl::fromLocalFile(backup));
        QTRY_VERIFY(!reopened.catalogTransfer());
        QVERIFY2(reopened.catalogTransferError().isEmpty(), qPrintable(reopened.catalogTransferError()));
        reopened.selectAlbum(firstAlbum);
        QCOMPARE(reopened.libraryModel()->rowCount(), 2);
        QCOMPARE(reopened.libraryModel()->pathAt(0), second);
        QCOMPARE(reopened.libraryModel()->pathAt(1), first);
        reopened.selectAlbum(secondAlbum);
        QCOMPARE(reopened.libraryModel()->pathAt(0), first);
        QCOMPARE(QImage(first).pixelColor(0, 0), QColor(Qt::red));
        QCOMPARE(QImage(second).pixelColor(0, 0), QColor(Qt::blue));
    }

    void retainsStacksAndReactiveSmartRulesAcrossRestore() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto catalog = dir.filePath("catalog.sqlite3");
        const auto backup = dir.filePath("collections-backup.sqlite3");
        QStringList paths;
        QList<QUrl> urls;
        QImage image(32, 20, QImage::Format_RGB32);
        for (int i = 0; i < 3; ++i) {
            image.fill(QColor(60 + i * 50, 40, 90));
            const auto path = dir.filePath(QString("photo-%1.png").arg(i));
            QVERIFY(image.save(path));
            paths.append(path);
            urls.append(QUrl::fromLocalFile(path));
        }
        QString smart;
        QString stack;
        {
            Backend backend;
            backend.openCatalog(catalog, urls);
            QTRY_VERIFY(backend.sourceReady() && backend.canBackupCatalog());
            auto *library = backend.libraryModel();
            backend.setPhotoCulling(2, 5, 1, 2);
            library->setLibraryFilter("PHOTO", 4, 2, -1, 3);
            backend.createSmartCollection("Rated photos");
            smart = backend.albums()[1].toMap().value("id").toString();
            library->setLibraryFilter({}, 0, 2, -1, 0);
            // Marking out of library order still stacks in library order with the earliest photo as cover.
            QVERIFY(backend.canCreateStack({paths[2], paths[0]}));
            QCOMPARE(backend.createStack({paths[2], paths[0]}), paths[0]);
            QCOMPARE(backend.photoStack(0).value("cover").toString(), paths[0]);
            stack = backend.photoStack(0).value("id").toString();
            QVERIFY(!stack.isEmpty());
            QVERIFY(!backend.canCreateStack({paths[0], paths[1]}));
            QCOMPARE(library->rowCount(), 2);
            backend.toggleStack(stack);
            QCOMPARE(library->rowCount(), 3);
            QCOMPARE(library->pathAt(1), paths[2]);
            QCOMPARE(library->pathAt(2), paths[1]);
            backend.toggleStack(stack);
            QCOMPARE(library->rowCount(), 2);
            backend.selectAlbum(smart);
            QCOMPARE(library->rowCount(), 1);
            QCOMPARE(library->pathAt(0), paths[2]);
            backend.setPhotoCulling(0, 4, 1, 2);
            QCOMPARE(library->rowCount(), 2);
            backend.setPhotoCulling(2, 1, 1, 2);
            QCOMPARE(library->rowCount(), 1);
            QCOMPARE(library->pathAt(0), paths[0]);
            QTRY_VERIFY(backend.canBackupCatalog());
            backend.createCatalogBackup(QUrl::fromLocalFile(backup));
            QTRY_VERIFY(!backend.catalogTransfer());
            QVERIFY2(backend.catalogTransferError().isEmpty(), qPrintable(backend.catalogTransferError()));
        }
        Backend reopened;
        reopened.openCatalog(catalog);
        QTRY_VERIFY(reopened.sourceReady() && reopened.canRestoreCatalog());
        QCOMPARE(reopened.photoStack(0).value("id").toString(), stack);
        QCOMPARE(reopened.libraryModel()->rowCount(), 2);
        reopened.unstack(stack);
        QCOMPARE(reopened.libraryModel()->rowCount(), 3);
        QTRY_VERIFY(reopened.canRestoreCatalog());
        reopened.restoreCatalogBackup(QUrl::fromLocalFile(backup));
        QTRY_VERIFY(!reopened.catalogTransfer());
        QVERIFY2(reopened.catalogTransferError().isEmpty(), qPrintable(reopened.catalogTransferError()));
        QCOMPARE(reopened.photoStack(2).value("id").toString(), stack);
        reopened.selectAlbum(smart);
        QCOMPARE(reopened.libraryModel()->rowCount(), 1);
        QCOMPARE(reopened.libraryModel()->pathAt(0), paths[0]);
        QCOMPARE(reopened.photoModel()->rowCount(), 3);
        for (const auto &path : paths)
            QVERIFY(QFileInfo::exists(path));
    }

    void backsUpAndRestoresTheCatalog() {
        QTemporaryDir dir;
        const QString catalog = dir.filePath("catalog.sqlite3");
        const QString backup = dir.filePath("before.sqlite3");
        const QString one = dir.filePath("one.png");
        const QString two = dir.filePath("two.png");
        QImage source(32, 20, QImage::Format_RGB32);
        source.fill(Qt::gray);
        QVERIFY(source.save(one));
        source.fill(Qt::blue);
        QVERIFY(source.save(two));
        QFile original(one);
        QVERIFY(original.open(QIODevice::ReadOnly));
        const QByteArray originalBytes = original.readAll();
        original.close();

        Backend backend;
        backend.openCatalog(catalog, {QUrl::fromLocalFile(one)});
        QTRY_VERIFY(backend.sourceReady() && backend.canBackupCatalog());
        backend.adjust(Adjustments::Exposure, 50);
        backend.finishAdjustment();
        backend.rotate(true);
        QTRY_VERIFY(backend.canBackupCatalog());
        const QImage backedUpPreview = backend.preview();

        QSignalSpy status(&backend, &Backend::statusChanged);
        backend.createCatalogBackup(QUrl::fromLocalFile(one));
        QCOMPARE(status.last().first().toInt(), 3);
        backend.createCatalogBackup(QUrl::fromLocalFile(catalog));
        QTRY_VERIFY(!backend.catalogTransfer());
        QVERIFY(!backend.catalogTransferError().isEmpty());

        backend.createCatalogBackup(QUrl::fromLocalFile(backup));
        QTRY_VERIFY(!backend.catalogTransfer());
        QVERIFY2(backend.catalogTransferError().isEmpty(), qPrintable(backend.catalogTransferError()));
        QCOMPARE(status.last().first().toInt(), 7);
        QFile inputBackup(backup);
        QVERIFY(inputBackup.open(QIODevice::ReadOnly));
        const auto backupBytes = inputBackup.readAll();
        inputBackup.close();

        backend.importPhotos({QUrl::fromLocalFile(two)});
        QTRY_VERIFY(backend.photos().size() == 2 && backend.canBackupCatalog());
        backend.adjust(Adjustments::Glow, 80);
        backend.finishAdjustment();
        QTRY_VERIFY(backend.canRestoreCatalog());

        const QString other = dir.filePath("invalid.sqlite3");
        QVERIFY(write(other, "not a catalog"));
        backend.restoreCatalogBackup(QUrl::fromLocalFile(other));
        QTRY_VERIFY(!backend.catalogTransfer());
        QVERIFY(!backend.catalogTransferError().isEmpty());
        QCOMPARE(backend.photos().size(), 2);
        QCOMPARE(backend.values()[Adjustments::Glow].toInt(), 80);

        const QString future = dir.filePath("future.sqlite3");
        QVERIFY(QFile::copy(backup, future));
        const QString connection = QUuid::createUuid().toString();
        {
            auto database = QSqlDatabase::addDatabase("QSQLITE", connection);
            database.setDatabaseName(future);
            QVERIFY(database.open());
            QSqlQuery query(database);
            QVERIFY(query.exec("PRAGMA user_version = 999"));
        }
        QSqlDatabase::removeDatabase(connection);
        backend.restoreCatalogBackup(QUrl::fromLocalFile(future));
        QTRY_VERIFY(!backend.catalogTransfer());
        QVERIFY(backend.catalogTransferError().contains("999"));
        QCOMPARE(backend.photos().size(), 2);
        QCOMPARE(backend.values()[Adjustments::Glow].toInt(), 80);

        QSignalSpy restored(&backend, &Backend::catalogRestored);
        backend.restoreCatalogBackup(QUrl::fromLocalFile(backup));
        QTRY_VERIFY(!backend.catalogTransfer() && backend.sourceReady());
        QVERIFY2(backend.catalogTransferError().isEmpty(), qPrintable(backend.catalogTransferError()));
        QCOMPARE(restored.size(), 1);
        QCOMPARE(status.last().first().toInt(), 8);
        QCOMPARE(backend.photos(), QVariantList({"one.png"}));
        QCOMPARE(backend.dimensions(), QSize(20, 32));
        QCOMPARE(backend.preview(), backedUpPreview);
        QVERIFY(!backend.canUndo());

        const auto previous = loadCatalog(backend.catalogRecoveryPath());
        QVERIFY2(previous.error.isEmpty(), qPrintable(previous.error));
        QCOMPARE(previous.photos.size(), 2);
        QCOMPARE(previous.photos[1].edits.values[Adjustments::Glow], 80);
        QCOMPARE(previous.selection, previous.photos[1].id);
        QVERIFY(original.open(QIODevice::ReadOnly));
        QCOMPARE(original.readAll(), originalBytes);
        QVERIFY(inputBackup.open(QIODevice::ReadOnly));
        QCOMPARE(inputBackup.readAll(), backupBytes);
    }

    void refusesToBackUpOverExistingJournalFiles() {
        QTemporaryDir dir;
        const QString catalog = dir.filePath("source.sqlite3");
        const QString backup = dir.filePath("backup.sqlite3");
        const QString alias = dir.filePath("alias.sqlite3");
        const auto source = loadCatalog(catalog);
        QVERIFY2(source.error.isEmpty(), qPrintable(source.error));
        QVERIFY(backupCatalog(catalog, backup).isEmpty());
        QFile previous(backup);
        QVERIFY(previous.open(QIODevice::ReadOnly));
        const auto previousBytes = previous.readAll();
        previous.close();

        QVERIFY(QFile::link(backup, alias));
        const auto journal = backup + "-journal";
        const QByteArray journalBytes = "journal belonging to the previous backup";
        QVERIFY(write(journal, journalBytes));
        QVERIFY(backupCatalog(catalog, backup).contains("journal files"));
        QVERIFY(backupCatalog(catalog, alias).contains("journal files"));
        QVERIFY(previous.open(QIODevice::ReadOnly));
        QCOMPARE(previous.readAll(), previousBytes);
        QFile sidecar(journal);
        QVERIFY(sidecar.open(QIODevice::ReadOnly));
        QCOMPARE(sidecar.readAll(), journalBytes);

        const QString orphan = dir.filePath("orphan.sqlite3");
        QVERIFY(write(orphan + "-wal", "orphaned write-ahead log"));
        QVERIFY(backupCatalog(catalog, orphan).contains("journal files"));
        QVERIFY(!QFileInfo::exists(orphan));
    }

    void refusesCatalogChangesAfterALoadFailure() {
        QTemporaryDir dir;
        const auto damaged = dir.filePath("damaged.sqlite3");
        const QByteArray damagedBytes = "unreadable original catalog";
        QVERIFY(write(damaged, damagedBytes));
        Backend backend;
        backend.openCatalog(damaged);
        QTRY_VERIFY(!backend.busy());
        QVERIFY(!backend.catalogLoadError().isEmpty());
        QVERIFY(backend.canRestoreCatalog());

        // Album actions must not try to write the damaged catalog or block restore.
        backend.createAlbum("Trip");
        backend.createSmartCollection("Best");
        QVERIFY(backend.createStack({}).isEmpty());
        QTest::qWait(50);
        QVERIFY(backend.albums().isEmpty());
        QVERIFY(!backend.catalogSaving());
        QVERIFY(backend.catalogSaveError().isEmpty());
        QVERIFY(backend.canRestoreCatalog());
        QFile file(damaged);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), damagedBytes);
    }

    void restoresAnUnreadableCatalogAndArchivesAllItsFiles() {
        QTemporaryDir dir;
        const auto damaged = dir.filePath("damaged.sqlite3");
        const auto backup = dir.filePath("backup.sqlite3");
        const QByteArray damagedBytes = "unreadable original catalog";
        QVERIFY(write(damaged, damagedBytes));
        {
            const auto empty = loadCatalog(backup);
            QVERIFY2(empty.error.isEmpty(), qPrintable(empty.error));
        }

        Backend backend;
        backend.openCatalog(damaged);
        QTRY_VERIFY(!backend.busy());
        QVERIFY(!backend.catalogLoadError().isEmpty());
        QVERIFY(backend.canRestoreCatalog());
        QVERIFY(!backend.canBackupCatalog());

        const QList<QByteArray> suffixes{"-journal", "-wal", "-shm"};
        for (const auto &suffix : suffixes)
            QVERIFY(write(damaged + QString::fromLatin1(suffix), "original bytes from " + suffix));

        // An external SQLite client can hold a POSIX lock even if Photo Lab
        // could not open the catalog. Refusing recovery must preserve every file.
        {
            QFile original(damaged);
            QVERIFY(original.open(QIODevice::ReadWrite));
            struct flock active{};
            active.l_type = F_WRLCK;
            active.l_whence = SEEK_SET;
            QCOMPARE(fcntl(original.handle(), F_SETLK, &active), 0);

            backend.restoreCatalogBackup(QUrl::fromLocalFile(backup));
            QTRY_VERIFY(!backend.catalogTransfer());
            QVERIFY(backend.catalogTransferError().contains("lock"));
            QCOMPARE(original.readAll(), damagedBytes);
            for (const auto &suffix : suffixes)
                QVERIFY(QFileInfo::exists(damaged + QString::fromLatin1(suffix)));
        }

        backend.restoreCatalogBackup(QUrl::fromLocalFile(backup));
        QTRY_VERIFY(!backend.catalogTransfer());
        QVERIFY2(backend.catalogTransferError().isEmpty(), qPrintable(backend.catalogTransferError()));
        QVERIFY(backend.catalogLoadError().isEmpty());
        QVERIFY(backend.canBackupCatalog());
        QVERIFY(backend.photos().isEmpty());

        QFile archived(backend.catalogRecoveryPath());
        QVERIFY(archived.open(QIODevice::ReadOnly));
        QCOMPARE(archived.readAll(), damagedBytes);
        for (const auto &suffix : suffixes) {
            const QString name = QString::fromLatin1(suffix);
            QVERIFY(!QFileInfo::exists(damaged + name));
            QFile companion(backend.catalogRecoveryPath() + name);
            QVERIFY(companion.open(QIODevice::ReadOnly));
            QCOMPARE(companion.readAll(), "original bytes from " + suffix);
        }
    }

    void migratesAnOlderCatalogAndRollsBackFailedWrites_data() {
        QTest::addColumn<int>("version");
        QTest::newRow("version-1") << 1;
        QTest::newRow("version-2") << 2;
        QTest::newRow("version-3") << 3;
        QTest::newRow("version-4") << 4;
        QTest::newRow("version-5") << 5;
    }

    void migratesAnOlderCatalogAndRollsBackFailedWrites() {
        QFETCH(int, version);
        QTemporaryDir dir;
        const auto path = dir.filePath("older.sqlite3");
        const auto photoPath = dir.filePath("photo.png");
        const QString connection = QUuid::createUuid().toString();
        {
            auto database = QSqlDatabase::addDatabase("QSQLITE", connection);
            database.setDatabaseName(path);
            QVERIFY(database.open());
            QSqlQuery query(database);
            QVERIFY(query.exec("PRAGMA application_id = 1346915394")); // PHLB
            QVERIFY(query.exec(QStringLiteral("PRAGMA user_version = %1").arg(version)));
            QVERIFY(query.exec("CREATE TABLE photos (id TEXT NOT NULL PRIMARY KEY, path TEXT NOT NULL UNIQUE, "
                               "width INTEGER NOT NULL, height INTEGER NOT NULL, recipe TEXT NOT NULL)"));
            QVERIFY(query.prepare("INSERT INTO photos VALUES ('id', ?, 32, 20, ?)"));
            query.addBindValue(photoPath);
            query.addBindValue(QString(R"({"exposure":120,"rotation":1})"));
            QVERIFY(query.exec());
            if (version >= 2) {
                QVERIFY(query.exec("ALTER TABLE photos ADD COLUMN import_order INTEGER NOT NULL DEFAULT 0"));
                QVERIFY(query.exec("UPDATE photos SET import_order = rowid"));
                QVERIFY(query.exec("CREATE UNIQUE INDEX photos_import_order ON photos(import_order)"));
                QVERIFY(query.exec("CREATE TABLE catalog_state (singleton INTEGER PRIMARY KEY CHECK(singleton = 1), "
                                   "selection TEXT NOT NULL)"));
                QVERIFY(query.exec("INSERT INTO catalog_state VALUES (1, 'id')"));
            }
            if (version >= 3) {
                QVERIFY(query.exec("ALTER TABLE photos ADD COLUMN folder TEXT NOT NULL DEFAULT ''"));
                QVERIFY(query.exec("CREATE INDEX photos_folder ON photos(folder)"));
            }
            if (version >= 4) {
                QVERIFY(query.exec("ALTER TABLE photos ADD COLUMN rating INTEGER NOT NULL DEFAULT 0"));
                QVERIFY(query.exec("ALTER TABLE photos ADD COLUMN flag INTEGER NOT NULL DEFAULT 0"));
                QVERIFY(query.exec("ALTER TABLE photos ADD COLUMN color_label INTEGER NOT NULL DEFAULT 0"));
                QVERIFY(query.exec("UPDATE photos SET rating = 4, flag = -1, color_label = 2"));
            }
            if (version >= 5) {
                QVERIFY(query.exec("CREATE TABLE albums (id TEXT PRIMARY KEY, name TEXT NOT NULL, position INTEGER NOT NULL UNIQUE)"));
                QVERIFY(query.exec("CREATE TABLE album_members (album_id TEXT NOT NULL REFERENCES albums(id) ON DELETE CASCADE, "
                                   "photo_id TEXT NOT NULL REFERENCES photos(id) ON DELETE CASCADE, position INTEGER NOT NULL, "
                                   "PRIMARY KEY (album_id, photo_id), UNIQUE (album_id, position))"));
                QVERIFY(query.exec("INSERT INTO albums VALUES ('quick-collection', '', 0), ('album', 'Existing album', 1)"));
                QVERIFY(query.exec("INSERT INTO album_members VALUES ('album', 'id', 0)"));
            }
        }
        QSqlDatabase::removeDatabase(connection);

        auto migrated = loadCatalog(path);
        QVERIFY2(migrated.error.isEmpty(), qPrintable(migrated.error));
        QCOMPARE(migrated.photos.size(), 1);
        QCOMPARE(migrated.photos[0].edits.rotation, 1);
        QCOMPARE(migrated.photos[0].edits.values[Adjustments::Exposure], 120);
        const QString initialSelection = version >= 2 ? QStringLiteral("id") : QString();
        QCOMPARE(migrated.selection, initialSelection);
        const auto locked = loadCatalog(path);
        QVERIFY(!locked.error.isEmpty());

        QCOMPARE(migrated.photos[0].culling.rating, version >= 4 ? 4 : 0);
        QCOMPARE(migrated.photos[0].culling.flag, version >= 4 ? -1 : 0);
        QCOMPARE(migrated.photos[0].culling.label, version >= 4 ? 2 : 0);
        QCOMPARE(migrated.albums.size(), version == 5 ? 2 : 1);
        QCOMPARE(migrated.albums.first().id, QuickCollectionId);
        QVERIFY(migrated.albums.first().photoIds.isEmpty());
        if (version == 5) {
            QCOMPARE(migrated.albums[1].kind, CatalogAlbum::Manual);
            QCOMPARE(migrated.albums[1].photoIds, QStringList{"id"});
        }
        auto update = migrated.photos[0];
        update.culling = {5, -1, 3};
        update.edits.values[Adjustments::Exposure] = 60;
        auto conflict = update;
        conflict.id = "other";
        QVERIFY(!saveCatalog(path, {update, conflict}, update.id).isEmpty());
        migrated.lock.reset();
        auto reopened = loadCatalog(path);
        QVERIFY2(reopened.error.isEmpty(), qPrintable(reopened.error));
        QCOMPARE(reopened.photos[0].edits.values[Adjustments::Exposure], 120);
        QCOMPARE(reopened.selection, initialSelection);
        QVERIFY(saveCatalog(path, {update}, update.id).isEmpty());
        reopened.lock.reset();
        reopened = loadCatalog(path);
        QVERIFY2(reopened.error.isEmpty(), qPrintable(reopened.error));
        QCOMPARE(reopened.photos[0].edits.values[Adjustments::Exposure], 60);
        QCOMPARE(reopened.selection, update.id);
        QCOMPARE(reopened.photos[0].culling.rating, 5);
        QCOMPARE(reopened.photos[0].culling.flag, -1);
        QCOMPARE(reopened.photos[0].culling.label, 3);
    }

    void keepsImportedFolderWhenSavingAnEdit() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("catalog.sqlite3");
        auto catalog = loadCatalog(path);
        QVERIFY2(catalog.error.isEmpty(), qPrintable(catalog.error));

        CatalogPhoto photo{QStringLiteral("id"), dir.filePath("photo.png"), QSize(32, 20), {}, dir.path()};
        QVERIFY(saveCatalog(path, {photo}, photo.id).isEmpty());
        photo.folder = QStringLiteral("");
        photo.edits.values[Adjustments::Exposure] = 60;
        QVERIFY(saveCatalog(path, {photo}, photo.id).isEmpty());
        catalog.lock.reset();

        const auto reopened = loadCatalog(path);
        QVERIFY2(reopened.error.isEmpty(), qPrintable(reopened.error));
        QCOMPARE(reopened.photos.size(), 1);
        QCOMPARE(reopened.photos[0].folder, dir.path());
        QCOMPARE(reopened.photos[0].edits.values[Adjustments::Exposure], 60);
    }

    void dropsUndersizedAndOverlappingStacksOnLoad() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("catalog.sqlite3");
        auto catalog = loadCatalog(path);
        QVERIFY2(catalog.error.isEmpty(), qPrintable(catalog.error));

        QList<CatalogPhoto> photos;
        for (int index = 0; index < 6; ++index) {
            CatalogPhoto photo{QStringLiteral("p%1").arg(index), dir.filePath(QStringLiteral("%1.png").arg(index)),
                               QSize(32, 20), {}, dir.path()};
            photo.edits.values[Adjustments::Exposure] = 10 * (index + 1);
            photos.append(photo);
        }
        auto albums = catalog.albums;
        albums[0].photoIds = {"p0", "p5"};
        CatalogAlbum smart{"smart", "Best", {}, CatalogAlbum::Smart};
        smart.filter.minimumRating = 3;
        albums.append(CatalogAlbum{"trip", "Trip", {"p1", "p2"}, CatalogAlbum::Manual});
        albums.append(CatalogAlbum{"single", "Stack", {"p0", "p1"}, CatalogAlbum::Stack});
        albums.append(smart);
        albums.append(CatalogAlbum{"first", "Stack", {"p2", "p3"}, CatalogAlbum::Stack});
        albums.append(CatalogAlbum{"shared", "Stack", {"p4", "p5"}, CatalogAlbum::Stack});
        albums.append(CatalogAlbum{"emptied", "Stack", {"p4", "p5"}, CatalogAlbum::Stack});
        QVERIFY(!saveCatalog(path, photos, "p1", albums).isEmpty());  // p4 and p5 in two stacks
        albums.removeLast();
        QVERIFY(saveCatalog(path, photos, "p1", albums).isEmpty());
        catalog.lock.reset();

        // Simulate edits outside Photo Lab: a cascade leaves "single" with one member,
        // and "shared" and a later stack both claim photos already in "first".
        const QString connection = QUuid::createUuid().toString();
        {
            auto database = QSqlDatabase::addDatabase("QSQLITE", connection);
            database.setDatabaseName(path);
            QVERIFY(database.open());
            QSqlQuery query(database);
            QVERIFY(query.exec("DELETE FROM album_members WHERE album_id = 'single' AND photo_id = 'p1'"));
            QVERIFY(query.exec("INSERT INTO album_members VALUES ('shared', 'p2', 2)"));
            QVERIFY(query.exec("INSERT INTO albums VALUES ('overlap', 'Stack', 9, 2, '')"));
            QVERIFY(query.exec("INSERT INTO album_members VALUES ('overlap', 'p3', 0)"));
            QVERIFY(query.exec("INSERT INTO album_members VALUES ('overlap', 'p4', 1)"));
        }
        QSqlDatabase::removeDatabase(connection);

        const auto checkContents = [&](const CatalogContents &contents) {
            QVERIFY2(contents.error.isEmpty(), qPrintable(contents.error));
            QCOMPARE(contents.photos.size(), photos.size());
            for (int index = 0; index < photos.size(); ++index) {
                QCOMPARE(contents.photos[index].id, photos[index].id);
                QCOMPARE(contents.photos[index].edits.values[Adjustments::Exposure], 10 * (index + 1));
            }
            QCOMPARE(contents.selection, QStringLiteral("p1"));
            QStringList ids;
            for (const auto &album : contents.albums)
                ids.append(album.id);
            QCOMPARE(ids, QStringList({QuickCollectionId, "trip", "smart", "first", "shared"}));
            QCOMPARE(contents.albums[0].photoIds, QStringList({"p0", "p5"}));
            QCOMPARE(contents.albums[1].photoIds, QStringList({"p1", "p2"}));
            QCOMPARE(contents.albums[2].filter.minimumRating, 3);
            QCOMPARE(contents.albums[3].photoIds, QStringList({"p2", "p3"}));
            QCOMPARE(contents.albums[4].photoIds, QStringList({"p4", "p5"}));
        };

        const QString backup = dir.filePath("backup.sqlite3");
        QVERIFY(backupCatalog(path, backup).isEmpty());
        auto loaded = loadCatalog(path);
        checkContents(loaded);
        QVERIFY(saveCatalog(path, loaded.photos, loaded.selection, loaded.albums).isEmpty());
        loaded.lock.reset();
        checkContents(loadCatalog(path));

        const QString target = dir.filePath("restored.sqlite3");
        QVERIFY(loadCatalog(target).error.isEmpty());
        const auto restored = restoreCatalog(target, backup, true);
        QVERIFY2(restored.error.isEmpty(), qPrintable(restored.error));
        checkContents(restored.catalog);
        checkContents(loadCatalog(target));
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

    void readsPhotosAboveQtsDefaultDecodeLimit() {
        // 9,000 × 8,000 RGB32 needs 288 MB, above Qt's default 256 MiB allocation limit.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("large.png");
        {
            QImage large(9000, 8000, QImage::Format_RGB32);
            QVERIFY(!large.isNull());
            large.fill(Qt::darkCyan);
            QVERIFY(large.save(path));
        }
        const QImage decoded = readPhoto(path);
        QCOMPARE(decoded.size(), QSize(9000, 8000));
        QVERIFY(rawPhotoExtensions().contains("nrw") && rawPhotoExtensions().contains("srw"));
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

    void exclusiveWriteNeverReplacesAFile() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QImage image(8, 6, QImage::Format_RGB32);
        image.fill(Qt::red);
        // Something appearing at the destination after any earlier check must survive the write.
        const QString path = dir.filePath("raced.jpg");
        QFile existing(path);
        QVERIFY(existing.open(QIODevice::WriteOnly) && existing.write("keep") == 4);
        existing.close();
        QVERIFY(!writePhoto(image, path, false));
        QVERIFY(existing.open(QIODevice::ReadOnly));
        QCOMPARE(existing.readAll(), QByteArray("keep"));
        QCOMPARE(QDir(dir.path()).entryList(QDir::Files | QDir::Hidden | QDir::System), QStringList{"raced.jpg"});
        QVERIFY(writePhoto(image, dir.filePath("new.jpg"), false));
        QVERIFY(!QImage(dir.filePath("new.jpg")).isNull());
    }

    void copiedAndExportedFilesGetTheUsualPermissions() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const mode_t mask = ::umask(0);
        ::umask(mask);
        QCOMPARE(newFileMode(), mode_t(0666 & ~mask));
        QImage image(6, 4, QImage::Format_RGB32);
        image.fill(Qt::green);
        const QString source = dir.filePath("source.png");
        QVERIFY(image.save(source));
        QVERIFY(QDir(dir.path()).mkdir("copies"));
        const QString copied = copyImportFile(QFileInfo(source), dir.filePath("copies"), {}, [] { return false; });
        QVERIFY(!copied.isEmpty());
        struct stat info {};
        QVERIFY(::stat(QFile::encodeName(copied).constData(), &info) == 0);
        QCOMPARE(info.st_mode & 0777, mode_t(0666 & ~mask));
    }

    void publishingNeverReplacesAnExistingName_data() {
        QTest::addColumn<photo_io_detail::PublishStep>("start");
        QTest::newRow("rename") << photo_io_detail::PublishStep::Rename;
        QTest::newRow("link") << photo_io_detail::PublishStep::Link;
        QTest::newRow("exclusive copy") << photo_io_detail::PublishStep::Copy;
    }

    void publishingNeverReplacesAnExistingName() {
        QFETCH(photo_io_detail::PublishStep, start);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QByteArray content(300 * 1024, Qt::Uninitialized);
        for (int i = 0; i < content.size(); ++i)
            content[i] = char(i * 31 % 251);
        const QString staged = dir.filePath(".staged");
        QVERIFY(write(staged, content));
        QVERIFY(::chmod(QFile::encodeName(staged).constData(), 0640) == 0);
        const auto publish = [&](const QString &target, int *error) {
            return photo_io_detail::publishWithoutReplacing(QFile::encodeName(staged), QFile::encodeName(target),
                                                            error, start);
        };

        const QString existing = dir.filePath("existing.jpg");
        QVERIFY(write(existing, "keep"));
        int error = 0;
        QVERIFY(!publish(existing, &error));
        QCOMPARE(error, EEXIST);
        QFile kept(existing);
        QVERIFY(kept.open(QIODevice::ReadOnly));
        QCOMPARE(kept.readAll(), QByteArray("keep"));

        // A dangling symlink is an existing name too; nothing may be created through it.
        const QString dangling = dir.filePath("dangling.jpg");
        const QString pointee = dir.filePath("pointee.jpg");
        QVERIFY(QFile::link(pointee, dangling));
        error = 0;
        QVERIFY(!publish(dangling, &error));
        QCOMPARE(error, EEXIST);
        QVERIFY(QFileInfo(dangling).isSymLink());
        QVERIFY(!QFileInfo::exists(pointee));
        QVERIFY(QFileInfo::exists(staged));

        const QString fresh = dir.filePath("fresh.jpg");
        error = -1;
        QVERIFY(publish(fresh, &error));
        QCOMPARE(error, 0);
        QVERIFY(!QFileInfo::exists(staged));
        QFile published(fresh);
        QVERIFY(published.open(QIODevice::ReadOnly));
        QCOMPARE(published.readAll(), content);
        struct stat status {};
        QVERIFY(::stat(QFile::encodeName(fresh).constData(), &status) == 0);
        QCOMPARE(status.st_mode & 07777, mode_t(0640));
    }

    void jpegExportFlattensAlphaOntoWhite() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QImage image(16, 16, QImage::Format_ARGB32);
        image.setColorSpace(QColorSpace::DisplayP3);
        // Fully transparent pixels whose stored RGB is pure red, with one opaque blue column.
        image.fill(qRgba(255, 0, 0, 0));
        for (int y = 0; y < image.height(); ++y)
            image.setPixel(0, y, qRgba(0, 0, 255, 255));

        const QString jpeg = dir.filePath("flat.jpg");
        QVERIFY(writePhoto(image, jpeg, false));
        const QImage flat(jpeg);
        QVERIFY(!flat.isNull());
        QVERIFY(!flat.hasAlphaChannel());
        QCOMPARE(flat.colorSpace(), QColorSpace(QColorSpace::DisplayP3));
        const QColor transparent = flat.pixelColor(12, 8);
        QVERIFY2(transparent.red() > 240 && transparent.green() > 240 && transparent.blue() > 240,
                 qPrintable(transparent.name()));
        const QColor opaque = flat.pixelColor(0, 8);
        QVERIFY2(opaque.blue() > 200 && opaque.red() < 60, qPrintable(opaque.name()));

        const QString png = dir.filePath("alpha.png");
        QVERIFY(writePhoto(image, png, false));
        const QImage kept(png);
        QVERIFY(kept.hasAlphaChannel());
        QCOMPARE(qAlpha(kept.pixel(12, 8)), 0);
        QCOMPARE(qAlpha(kept.pixel(0, 8)), 255);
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

    void importsAvifWithOrientationAndAlpha() {
        const QString fixture = QFINDTESTDATA("fixtures/oriented-alpha.avif");
        QVERIFY(!fixture.isEmpty());
        QTemporaryDir dir;
        const QString path = dir.filePath("photo.AVIF");
        QVERIFY(QFile::copy(fixture, path));

        Backend backend;
        backend.importPhotos({QUrl::fromLocalFile(path)});
        QTRY_VERIFY(!backend.busy());
        QCOMPARE(backend.dimensions(), QSize(8, 12));
        const QImage original = backend.originalPreview();
        QCOMPARE(original.pixelColor(3, 2), QColor(16, 112, 208, 128));
        QCOMPARE(original.pixelColor(3, 9), QColor(208, 48, 32));

        const auto output = dir.filePath("edit.png");
        backend.exportPhoto(QUrl::fromLocalFile(output));
        QTRY_VERIFY(!backend.busy());
        QCOMPARE(QImage(output).size(), QSize(8, 12));
        QCOMPARE(QImage(output).pixelColor(3, 2).alpha(), 128);
    }

    void themeFallsBack() {
        QTemporaryDir dir;
        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#FFD60A"));
        QCOMPARE(theme.accentForeground(), QColor("black"));
        QVERIFY(!theme.light());
        QCOMPARE(theme.radius(), 0);
    }

    void themeReadsThePalette() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("theme"));
        QVERIFY(write(dir.path() + "/theme/colors.toml", "mode = \"light\"\n"
                                                         "theme_type = \"dark\"\n"
                                                         "accent = \"#112233\"\n"
                                                         "bg = #fafafa # paper\n"
                                                         "foreground = '#202020'\n"
                                                         "color1 = \"#aa0000\"\n"));

        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#112233"));
        QCOMPARE(theme.accentForeground(), QColor("white"));
        QCOMPARE(theme.background(), QColor("#fafafa"));
        QCOMPARE(theme.foreground(), QColor("#202020"));
        QCOMPARE(theme.colors().value("red").value<QColor>(), QColor("#aa0000"));
        QVERIFY(theme.light());
    }

    void themeAsksHyprlandAgainOnlyWhenItReloads() {
        // The fake Hyprland lives outside the theme directory, whose changes
        // the Theme also follows.
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));

        // Once on start, and once more when the event socket connects.
        Theme theme(dir.path(), nullptr, command, events.fullServerName());
        QTRY_VERIFY(events.hasPendingConnections());
        QLocalSocket *hyprland = events.nextPendingConnection();
        QTRY_COMPARE(lines(hypr.filePath("calls")), 2);
        QTRY_COMPARE(theme.radius(), 4);

        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":10}"));
        QTest::qWait(300);
        QCOMPARE(lines(hypr.filePath("calls")), 2);
        // Events arrive in pieces; only a whole configreloaded line counts.
        hyprland->write("activewindow>>kitty,~\nconfigrel");
        hyprland->flush();
        QTest::qWait(100);
        QCOMPARE(lines(hypr.filePath("calls")), 2);
        hyprland->write("oaded>>\n");
        QTRY_COMPARE(theme.radius(), 10);
        QCOMPARE(lines(hypr.filePath("calls")), 3);
    }

    void themeReachesHyprlandOnceItListens() {
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        Theme theme(dir.path(), nullptr, command, hypr.filePath("events.sock"));
        QTRY_COMPARE(theme.radius(), 4);

        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":8}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));
        QTRY_VERIFY_WITH_TIMEOUT(events.hasPendingConnections(), 5000);
        QTRY_COMPARE(theme.radius(), 8);
    }

    void translatorFallsBackToEnglish() {
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("en"));
        QVERIFY(translator.translate("Main", "Save").isNull());
    }

    void translatorFollowsTheLanguageFile() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/language", "pt-BR\n"));
        QVERIFY(write(dir.path() + "/pt.json", R"({"Save": "Guardar", "Open": "Abrir"})"));
        QVERIFY(write(dir.path() + "/pt-BR.json", R"({"Save": "Salvar"})"));

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("pt-BR"));
        QCOMPARE(translator.translate("Main", "Save"), QString("Salvar"));
        QCOMPARE(translator.translate("Main", "Open"), QString("Abrir"));
        QVERIFY(translator.translate("Main", "Quit").isNull());
    }

    void translatorSeesAFirstPick() {
        // Before the first pick there is no ~/.config/omarchy to watch.
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/da.json", R"({"Save": "Gem"})"));
        Translator translator(dir.path() + "/omarchy/language", dir.path());
        QVERIFY(QDir(dir.path()).mkpath("omarchy"));
        QVERIFY(write(dir.path() + "/omarchy/language", "da\n"));
        QTRY_COMPARE(translator.translate("Main", "Save"), QString("Gem"));
    }

    void translatorPicksPluralForms() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/language", "ru\n"));
        QVERIFY(write(dir.path() + "/en.json", R"({"%n clips": {"one": "%n clip", "other": "%n clips"},
                                                   "%n files": {"one": "%n file", "other": "%n files"}})"));
        QVERIFY(write(dir.path() + "/ru.json", R"({"%n clips": {"one": "%n клип", "few": "%n клипа", "many": "%n клипов", "other": "%n клипа"}})"));

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 21), QString("%n клип"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 22), QString("%n клипа"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 25), QString("%n клипов"));
        // An untranslated counted string falls back to English, with English rules.
        QCOMPARE(translator.translate("Main", "%n files", nullptr, 21), QString("%n files"));
    }

    void englishCatalogListsEveryString() {
        // en.json is what translators work from: every text the sources
        // translate is in it, as itself or, when counted, as its English
        // plural forms, and nothing else is.
        const QString sources = QFileInfo(QFINDTESTDATA("../src/resources.qrc")).absolutePath();
        QStringList problems;
        const QMap<QString, bool> used = translatables(sources, &problems);
        const QJsonObject english = readCatalog(sources + "/ui/i18n/en.json");
        for (auto it = used.begin(); it != used.end(); ++it) {
            const QJsonValue value = english.value(it.key());
            if (value.isUndefined())
                problems << "missing from en.json: " + it.key();
            else if (it.value() && (value.toObject().keys() != QStringList{"one", "other"}
                                    || value.toObject().value("other").toString() != it.key()))
                problems << "counted, so needs its one and other forms: " + it.key();
            else if (!it.value() && value.toString() != it.key())
                problems << "should be itself: " + it.key();
        }
        for (const QString &key : english.keys())
            if (!used.contains(key))
                problems << "in en.json but no source translates it: " + key;
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void catalogsMatchTheEnglishOne() {
        // A catalog may lack a string (it shows in English meanwhile), but what
        // it has translates something in en.json, with the same placeholders,
        // and a counted string has every form its language uses.
        const QString folder = QFileInfo(QFINDTESTDATA("../src/ui/i18n/en.json")).absolutePath();
        const QJsonObject english = readCatalog(folder + "/en.json");
        QStringList problems;
        for (const QFileInfo &file : QDir(folder).entryInfoList({"*.json"}, QDir::Files)) {
            const QString code = file.completeBaseName();
            const QJsonObject catalog = readCatalog(file.filePath());
            if (catalog.isEmpty())
                problems << code + ": not a JSON object, or empty";
            // Some languages reach a form only at a million ("many" in French).
            QSet<QString> categories{"other", Translator::pluralCategory(code, 1000000)};
            for (long long n = 0; n <= 1000; ++n)
                categories << Translator::pluralCategory(code, n);
            for (auto it = catalog.begin(); it != catalog.end(); ++it) {
                const QString where = code + ": " + it.key() + ": ";
                const QJsonValue source = english.value(it.key());
                if (source.isUndefined()) {
                    problems << where + "not in en.json";
                } else if (source.isString()) {
                    if (!it.value().isString() || it.value().toString().isEmpty())
                        problems << where + "needs a translation";
                    else if (placeholders(it.value().toString()) != placeholders(it.key()))
                        problems << where + "has other placeholders than the English";
                } else {
                    const QJsonObject forms = it.value().toObject();
                    const QStringList wanted = placeholders(source.toObject().value("other").toString());
                    for (const QString &category : categories)
                        if (forms.value(category).toString().isEmpty())
                            problems << where + "needs its " + category + " form";
                    // A form other than "other" may say its number in words.
                    for (auto form = forms.begin(); form != forms.end(); ++form) {
                        const QStringList has = placeholders(form.value().toString());
                        QStringList needed = wanted;
                        if (form.key() != "other")
                            needed.removeIf([&](const QString &p) { return p.endsWith('n') && !has.contains(p); });
                        if (has != needed)
                            problems << where + form.key() + " has other placeholders than the English";
                    }
                }
            }
        }
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void windowImportsAndRelinksFolderSelection() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Translator translator(dir.filePath("language"));
        Theme theme(dir.path());
        Backend backend;
        CatalogTestPicker picker;
        backend.setPicker(&picker);

        QQmlApplicationEngine engine;
        engine.addImageProvider("photos", new PhotoProvider(backend));
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        backend.openCatalog(dir.filePath("catalog.sqlite3"));
        QTRY_VERIFY(!backend.busy() && backend.catalogLoadError().isEmpty());

        const auto card = dir.filePath("card");
        QVERIFY(QDir(dir.path()).mkpath("card/DCIM"));
        const auto skipped = dir.filePath("card/DCIM/first.bmp");
        const auto selected = dir.filePath("card/DCIM/second.bmp");
        QImage copyPhoto(30, 24, QImage::Format_RGB32);
        copyPhoto.fill(Qt::yellow);
        QVERIFY(copyPhoto.save(skipped));
        copyPhoto.fill(Qt::green);
        QVERIFY(copyPhoto.save(selected));
        auto *importDialog = window->findChild<QObject *>("importSelectionDialog");
        QVERIFY(importDialog);
        auto *confirmImport = importDialog->findChild<QObject *>("confirmImport");
        QVERIFY(confirmImport);
        emit picker.importFolderSelected(QUrl::fromLocalFile(card));
        QTRY_VERIFY(importDialog->property("opened").toBool());
        QCOMPARE(importDialog->property("selectionCount").toInt(), 2);
        QQmlExpression excludeFirst(qmlContext(importDialog), importDialog, QString("setIncluded(0, false)"));
        excludeFirst.evaluate();
        QVERIFY2(!excludeFirst.hasError(), qPrintable(excludeFirst.error().toString()));
        QCOMPARE(importDialog->property("selectionCount").toInt(), 1);
        QVERIFY(QMetaObject::invokeMethod(confirmImport, "clicked"));
        QTRY_VERIFY(!backend.busy() && !backend.catalogSaving() && !importDialog->property("visible").toBool());
        const int relinkRow = backend.photoModel()->rowForPath(selected);
        QVERIFY(relinkRow >= 0);
        QCOMPARE(backend.photoModel()->rowForPath(skipped), -1);

        QQmlExpression crop(qmlContext(window), window, QString("startCrop()"));
        crop.evaluate();
        QVERIFY2(!crop.hasError(), qPrintable(crop.error().toString()));
        QVERIFY(window->property("cropping").toBool());
        const auto moved = dir.filePath("moved-folder-photo.bmp");
        QVERIFY(QFile::rename(selected, moved));
        QTRY_VERIFY(backend.offlinePreviewReady());
        QVERIFY(!window->property("cropping").toBool());
        QVERIFY(!backend.sourceReady());
        auto *fitted = item(window->contentItem(), "fittedPhoto");
        QVERIFY(fitted && fitted->isVisible());
        QTRY_VERIFY(fitted->implicitWidth() > 0);
        auto *locate = item(window->contentItem(), "locateOriginal");
        QVERIFY(locate && locate->isVisible());
        QTRY_VERIFY(locate->property("enabled").toBool());
        QVERIFY(QMetaObject::invokeMethod(locate, "clicked"));
        QCOMPARE(picker.replacementRequests, 1);
        emit picker.replacementPhotoSelected(QUrl::fromLocalFile(moved));
        QTRY_VERIFY(backend.sourceReady() && !backend.catalogTransfer());
        QCOMPARE(backend.photoModel()->rowForPath(moved), relinkRow);

    }

    void libraryCreatesAndBrowsesAlbums() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Translator translator(dir.filePath("language"));
        Theme theme(dir.path());
        Backend backend;
        QQmlApplicationEngine engine;
        engine.addImageProvider("photos", new PhotoProvider(backend));
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        const auto photo = dir.filePath("photo.png");
        QImage image(32, 20, QImage::Format_RGB32);
        image.fill(Qt::green);
        QVERIFY(image.save(photo));
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(photo)});
        QTRY_VERIFY(backend.sourceReady() && backend.canBackupCatalog());
        auto *libraryToggle = item(window->contentItem(), "libraryToggle");
        auto *grid = item(window->contentItem(), "libraryGrid");
        QVERIFY(libraryToggle && grid);
        QVERIFY(QMetaObject::invokeMethod(libraryToggle, "clicked"));
        QTRY_VERIFY(grid->isVisible() && grid->hasActiveFocus());
        QTRY_COMPARE(grid->property("count").toInt(), 1);

        auto *newAlbum = item(window->contentItem(), "createLibraryAlbum");
        auto *createDialog = window->findChild<QObject *>("newAlbumDialog");
        QVERIFY(newAlbum && createDialog);
        QVERIFY(QMetaObject::invokeMethod(newAlbum, "clicked"));
        QTRY_VERIFY(createDialog->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_L, Qt::ControlModifier);
        QVERIFY(grid->isVisible());
        QVERIFY(createDialog->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!createDialog->property("visible").toBool() && grid->hasActiveFocus());
        QVERIFY(QMetaObject::invokeMethod(newAlbum, "clicked"));
        QTRY_VERIFY(createDialog->property("opened").toBool());
        auto *name = item(window->contentItem(), "newAlbumName");
        if (!name)
            name = window->findChild<QQuickItem *>("newAlbumName");
        QVERIFY(name);
        name->setProperty("text", "Portfolio");
        QVERIFY(QMetaObject::invokeMethod(createDialog, "accept"));
        QTRY_COMPARE(backend.albums().size(), 2);

        auto *add = item(window->contentItem(), "addLibraryPhotoToAlbum");
        auto *addDialog = window->findChild<QObject *>("addToAlbumDialog");
        QVERIFY(add && addDialog);
        QVERIFY(QMetaObject::invokeMethod(add, "clicked"));
        QTRY_VERIFY(addDialog->property("opened").toBool());
        auto *destination = window->findChild<QQuickItem *>("albumDestination");
        QVERIFY(destination);
        destination->setProperty("currentIndex", 1);
        QVERIFY(QMetaObject::invokeMethod(addDialog, "accept"));
        QTRY_VERIFY(grid->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_B);

        auto *picker = item(window->contentItem(), "libraryAlbum");
        QVERIFY(picker);
        picker->setProperty("currentIndex", 2);
        QVERIFY(QMetaObject::invokeMethod(picker, "activated", Q_ARG(int, 2)));
        QTRY_COMPARE(grid->property("count").toInt(), 1);
        QCOMPARE(backend.libraryModel()->pathAt(0), photo);

        auto *remove = item(window->contentItem(), "removeLibraryPhotoFromAlbum");
        QVERIFY(remove && remove->isVisible());
        QTRY_VERIFY(remove->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(remove, "clicked"));
        QTRY_COMPARE(grid->property("count").toInt(), 0);
        picker->setProperty("currentIndex", 1);
        QVERIFY(QMetaObject::invokeMethod(picker, "activated", Q_ARG(int, 1)));
        QTRY_COMPARE(backend.activeAlbum(), QuickCollectionId);
        QTRY_COMPARE(grid->property("count").toInt(), 1);
        QCOMPARE(backend.libraryModel()->pathAt(0), photo);
        QVERIFY(QFileInfo::exists(photo));

        auto *search = item(window->contentItem(), "librarySearch");
        QVERIFY(search);
        search->forceActiveFocus();
        QTRY_VERIFY(search->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Q);
        QTRY_COMPARE(search->property("text").toString(), QString("q"));
        QVERIFY(window->isVisible());
        QTRY_COMPARE(grid->property("count").toInt(), 0);
        QTest::keyClick(window, Qt::Key_Backspace);
        QTRY_VERIFY(search->property("text").toString().isEmpty());
        QTRY_COMPARE(grid->property("count").toInt(), 1);
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(grid->hasActiveFocus());

        auto *filterToggle = item(window->contentItem(), "libraryFilterToggle");
        auto *ratingFilter = item(window->contentItem(), "libraryRatingFilter");
        QVERIFY(filterToggle && ratingFilter);
        QTest::keyClick(window, Qt::Key_4);
        QVERIFY(QMetaObject::invokeMethod(filterToggle, "click"));
        QTRY_VERIFY(ratingFilter->isVisible());
        ratingFilter->setProperty("currentIndex", 5);
        QVERIFY(QMetaObject::invokeMethod(ratingFilter, "activated", Q_ARG(int, 5)));
        QTRY_COMPARE(grid->property("count").toInt(), 0);
        ratingFilter->setProperty("currentIndex", 4);
        QVERIFY(QMetaObject::invokeMethod(ratingFilter, "activated", Q_ARG(int, 4)));
        QTRY_COMPARE(grid->property("count").toInt(), 1);
        // Choosing a filter returns focus to the grid, so culling keys keep working.
        QTRY_VERIFY(grid->hasActiveFocus());
        // Escape closes an open dropdown and leaves the library showing.
        auto *sort = item(window->contentItem(), "librarySort");
        QVERIFY(sort);
        auto *sortPopup = sort->property("popup").value<QObject *>();
        QVERIFY(sortPopup && sort->isVisible());
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          sort->mapToScene(QPointF(sort->width() / 2, sort->height() / 2)).toPoint());
        QTRY_VERIFY(sortPopup->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!sortPopup->property("visible").toBool());
        QVERIFY(window->property("showLibrary").toBool());

        picker->setProperty("currentIndex", 0);
        QVERIFY(QMetaObject::invokeMethod(picker, "activated", Q_ARG(int, 0)));
        auto *saveSmart = item(window->contentItem(), "saveSmartCollection");
        QVERIFY(saveSmart && saveSmart->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(saveSmart, "clicked"));
        QTRY_VERIFY(createDialog->property("opened").toBool());
        name->setProperty("text", "Four stars");
        QVERIFY(QMetaObject::invokeMethod(createDialog, "accept"));
        QTRY_COMPARE(backend.albums().size(), 3);
        picker->setProperty("currentIndex", 3);
        QVERIFY(QMetaObject::invokeMethod(picker, "activated", Q_ARG(int, 3)));
        QTRY_COMPARE(grid->property("count").toInt(), 1);
        QTRY_VERIFY(!ratingFilter->isEnabled());
        QTRY_VERIFY(grid->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_3);
        QTRY_COMPARE(grid->property("count").toInt(), 0);
        QCOMPARE(backend.photoModel()->rowCount(), 1);
        QVERIFY(QFileInfo::exists(photo));
        QTRY_VERIFY(backend.canBackupCatalog());
    }

    void windowLoadsAndAnswersTheKeyboard() {
        // A temp language and theme, so the test never depends on the desktop's.
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language");
        QCoreApplication::installTranslator(&translator);
        Theme theme(dir.path());
        Backend backend;
        CatalogTestPicker picker;
        backend.setPicker(&picker);

        QQmlApplicationEngine engine;
        engine.addImageProvider("photos", new PhotoProvider(backend));
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        QImage photo(32, 20, QImage::Format_RGB32);
        photo.fill(Qt::gray);
        const auto path = dir.filePath("photo.png");
        QVERIFY(photo.save(path));
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(path)});
        QTRY_VERIFY(backend.sourceReady() && !backend.catalogSaving());

        auto *compare = item(window->contentItem(), "compare");
        QVERIFY(compare);
        QCOMPARE(compare->property("text").toString(), QString("Show original"));
        QTest::keyClick(window, Qt::Key_Space);
        QCOMPARE(compare->property("text").toString(), QString("Show edit"));
        QTest::keyClick(window, Qt::Key_R, Qt::ControlModifier);
        QCOMPARE(backend.dimensions(), QSize(20, 32));
        QTRY_VERIFY(!backend.catalogSaving());

        QTest::keyClick(window, Qt::Key_C);
        auto *crop = item(window->contentItem(), "cropOverlay");
        QVERIFY(crop);
        QTRY_VERIFY(crop->isVisible() && crop->width() > 100);
        const auto start = crop->mapToScene(QPointF(crop->width() / 4, crop->height() / 4)).toPoint();
        const auto end = crop->mapToScene(QPointF(crop->width() * 3 / 4, crop->height() * 3 / 4)).toPoint();
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, start);
        QTest::mouseMove(window, end);
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, end);
        QTest::keyClick(window, Qt::Key_Escape);
        QVERIFY(!crop->isVisible());
        QCOMPARE(backend.dimensions(), QSize(20, 32));

        QTest::keyClick(window, Qt::Key_C);
        QTRY_VERIFY(crop->isVisible());
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, start);
        QTest::mouseMove(window, end);
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, end);
        QTest::keyClick(window, Qt::Key_Return);
        QVERIFY(!crop->isVisible());
        QCOMPARE(backend.dimensions(), QSize(10, 16));

        auto *tabs = item(window->contentItem(), "adjustmentTabs");
        QVERIFY(tabs);
        QCOMPARE(tabs->property("currentIndex").toInt(), 0);
        QTest::keyClick(window, Qt::Key_E);
        QTRY_COMPARE(tabs->property("currentIndex").toInt(), 1);
        auto *grain = item(window->contentItem(), QString("adjustmentSlider%1").arg(Adjustments::Grain));
        QVERIFY(grain && grain->isVisible());
        grain->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Right);
        QCOMPARE(backend.values()[Adjustments::Grain].toInt(), 1);
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(backend.values()[Adjustments::Grain].toInt(), 0);

        auto *help = window->findChild<QObject *>("help");
        QTest::keyClick(window, '?');
        QTRY_VERIFY(help->property("opened").toBool());
        // A Material popup animates out: `opened` drops at once, `visible` after.
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!help->property("visible").toBool());

        QTRY_VERIFY(backend.canRestoreCatalog());
        emit picker.catalogBackupSourceSelected(QUrl::fromLocalFile(dir.filePath("backup.sqlite3")));
        auto *restore = window->findChild<QObject *>("restoreCatalogDialog");
        QVERIFY(restore);
        QTRY_VERIFY(restore->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!restore->property("visible").toBool());
        QVERIFY(!backend.catalogTransfer());
        QCOMPARE(backend.dimensions(), QSize(10, 16));

        // Editing shortcuts must not reach the photo behind an open dialog.
        QVERIFY(QDir(dir.path()).mkpath("card"));
        QVERIFY(photo.save(dir.filePath("card/next.png")));
        auto *blockingDialog = window->findChild<QObject *>("importSelectionDialog");
        QVERIFY(blockingDialog);
        emit picker.importFolderSelected(QUrl::fromLocalFile(dir.filePath("card")));
        QTRY_VERIFY(blockingDialog->property("opened").toBool());
        const QString compareText = compare->property("text").toString();
        const int tabIndex = tabs->property("currentIndex").toInt();
        QTest::keyClick(window, Qt::Key_Space);
        QTest::keyClick(window, Qt::Key_C);
        QTest::keyClick(window, Qt::Key_R, Qt::ControlModifier);
        QTest::keyClick(window, Qt::Key_E);
        QCOMPARE(compare->property("text").toString(), compareText);
        QVERIFY(!window->property("cropping").toBool());
        QCOMPARE(backend.dimensions(), QSize(10, 16));
        QCOMPARE(tabs->property("currentIndex").toInt(), tabIndex);
        QVERIFY(QMetaObject::invokeMethod(blockingDialog, "reject"));
        QTRY_VERIFY(!blockingDialog->property("visible").toBool());
        QCOMPARE(backend.photoModel()->rowCount(), 1);

        auto *strip = item(window->contentItem(), "filmstrip");
        QVERIFY(strip);
        QList<QUrl> roll;
        QVERIFY(QDir(dir.path()).mkdir("roll"));
        const QString folder = dir.filePath("roll");
        const int currentTile = 60;
        const QSize fullSize(1600, 1200);
        QImage largePhoto(fullSize, QImage::Format_RGB32);
        QImage rollPhoto = photo;
        for (int i = 0; i < 1000; ++i) {
            const QString extra = QDir(folder).filePath(QString("roll-%1.png").arg(i));
            QImage &fixture = i == currentTile ? largePhoto : rollPhoto;
            fixture.fill(QColor(i % 256, 60, 120));
            fixture.setPixelColor(fixture.width() - 1, fixture.height() - 1, QColor(i / 256, 0, 0));
            QVERIFY(fixture.save(extra));
            roll.append(QUrl::fromLocalFile(extra));
        }
        auto *importDialog = window->findChild<QObject *>("importSelectionDialog");
        QVERIFY(importDialog);
        emit picker.openSelected(roll.mid(0, 2));
        QTRY_VERIFY(importDialog->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!importDialog->property("visible").toBool());
        QCOMPARE(backend.photoModel()->rowCount(), 1);

        const auto duplicate = dir.filePath("duplicate.png");
        QVERIFY(QFile::copy(roll.first().toLocalFile(), duplicate));
        emit picker.openSelected(roll + QList<QUrl>{QUrl::fromLocalFile(duplicate)});
        QTRY_VERIFY(importDialog->property("opened").toBool());
        auto *confirmImport = importDialog->findChild<QObject *>("confirmImport");
        QVERIFY(confirmImport);
        QVERIFY(QMetaObject::invokeMethod(confirmImport, "clicked"));
        QTRY_VERIFY(!importDialog->property("visible").toBool());
        QTRY_VERIFY(!backend.busy());
        QCOMPARE(backend.photoModel()->rowCount(), 1 + roll.size());
        auto *operationStatus = item(window->contentItem(), "operationStatus");
        QVERIFY(operationStatus);
        QTRY_COMPARE(operationStatus->property("text").toString(), QString("Skipped exact duplicates (1)."));
        QTRY_VERIFY(!backend.thumbnail(1).isNull());
        const int last = backend.photoModel()->rowCount() - 1;
        QVERIFY(backend.thumbnail(last).isNull());
        QTRY_VERIFY(strip->property("contentWidth").toDouble() > strip->width());
        QQmlExpression showLastThumbnail(qmlContext(strip), strip,
                                         QString("positionViewAtIndex(%1, ListView.End)").arg(last));
        showLastThumbnail.evaluate();
        QVERIFY2(!showLastThumbnail.hasError(), qPrintable(showLastThumbnail.error().toString()));
        QTRY_VERIFY(!backend.thumbnail(last).isNull());
        QCOMPARE(backend.selected(), 1);

        auto *libraryToggle = item(window->contentItem(), "libraryToggle");
        auto *grid = item(window->contentItem(), "libraryGrid");
        QVERIFY(libraryToggle && grid);
        QVERIFY(QMetaObject::invokeMethod(libraryToggle, "clicked"));
        QTRY_VERIFY(grid->isVisible() && grid->hasActiveFocus());
        auto *folderPicker = item(window->contentItem(), "libraryFolder");
        QVERIFY(folderPicker);
        const int folderOption = backend.libraryModel()->folders().indexOf(folder) + 1;
        QVERIFY(folderOption > 0);
        QVERIFY(QMetaObject::invokeMethod(folderPicker, "activated", Q_ARG(int, folderOption)));
        QTRY_COMPARE(grid->property("count").toInt(), roll.size());
        backend.libraryModel()->setFolder(dir.path());
        QTRY_COMPARE(grid->property("count").toInt(), 1);
        backend.libraryModel()->setFolder(folder);
        QTRY_COMPARE(grid->property("count").toInt(), roll.size());
        // Let the grid apply its deferred position restore after changing filters.
        QCoreApplication::processEvents();
        grid->setProperty("currentIndex", currentTile - 1);
        QTest::keyClick(window, Qt::Key_Right);
        QTRY_COMPARE(grid->property("currentIndex").toInt(), currentTile);
        QTest::keyClick(window, Qt::Key_5);
        QTest::keyClick(window, Qt::Key_X);
        QCOMPARE(backend.photoCulling(currentTile + 1).value("rating").toInt(), 5);
        QCOMPARE(backend.photoCulling(currentTile + 1).value("flag").toInt(), -1);
        QCOMPARE(backend.photoCulling(1).value("rating").toInt(), 0);
        QQmlExpression centerTile(qmlContext(grid), grid,
                                 QString("positionViewAtIndex(%1, GridView.Center)").arg(currentTile));
        centerTile.evaluate();
        QVERIFY2(!centerTile.hasError(), qPrintable(centerTile.error().toString()));
        QTRY_VERIFY(!backend.thumbnail(currentTile + 1).isNull());
        backend.setPhotoCulling(currentTile + 1, 5, -1, 5);
        auto *focusedTile = qobject_cast<QQuickItem *>(grid->property("currentItem").value<QObject *>());
        QVERIFY(focusedTile);
        auto *cullingLabel = item(focusedTile, "libraryTileCulling");
        QVERIFY(cullingLabel);
        QTRY_VERIFY(cullingLabel->property("text").toString().startsWith("Rejected"));
        QVERIFY(cullingLabel->property("text").toString().contains("Purple"));
        const QRectF labelBounds = cullingLabel->mapRectToItem(focusedTile, cullingLabel->boundingRect());
        QVERIFY(focusedTile->boundingRect().contains(labelBounds));
        auto *openSurvey = item(window->contentItem(), "openPhotoSurvey");
        QVERIFY(openSurvey);
        QTRY_VERIFY(grid->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_COMPARE(openSurvey->property("text").toString(), QString("Survey (1)"));
        grid->setProperty("currentIndex", currentTile + 1);
        const auto currentGridPath = [grid] {
            const auto *current = grid->property("currentItem").value<QObject *>();
            return current ? current->property("photoPath").toString() : QString{};
        };
        QTRY_COMPARE(currentGridPath(), roll[currentTile + 1].toLocalFile());
        QTest::keyClick(window, Qt::Key_Space);
        auto *openCompare = item(window->contentItem(), "openPhotoCompare");
        QVERIFY(openCompare);
        QTRY_VERIFY(openCompare->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(openCompare, "clicked"));
        QTRY_VERIFY(!backend.compareLoading() && backend.comparePreviewAvailable(0) &&
                    backend.comparePreviewAvailable(1));
        QCOMPARE(backend.comparePreview(0).pixelColor(0, 0), QColor(currentTile, 60, 120));
        QCOMPARE(backend.comparePreview(1).pixelColor(0, 0), QColor(currentTile + 1, 60, 120));
        auto *compareLeft = item(window->contentItem(), "compareImage0");
        auto *compareRight = item(window->contentItem(), "compareImage1");
        auto *compareViewport = item(window->contentItem(), "compareViewport0");
        auto *compareZoom = item(window->contentItem(), "compareZoomIn");
        QVERIFY(compareLeft && compareRight && compareViewport && compareZoom);
        QTRY_VERIFY(compareLeft->width() > 0 && compareRight->width() > 0);
        const qreal leftFit = compareLeft->width();
        const qreal rightFit = compareRight->width();
        for (int step = 0; step < 5; ++step)
            QVERIFY(QMetaObject::invokeMethod(compareZoom, "clicked"));
        QTRY_VERIFY(compareLeft->width() > leftFit && compareRight->width() > rightFit);
        QVERIFY(qAbs(compareLeft->width() / leftFit - compareRight->width() / rightFit) < 0.01);
        const qreal leftX = compareLeft->x();
        const qreal rightX = compareRight->x();
        const QPoint compareCenter = compareViewport->mapToScene(compareViewport->boundingRect().center()).toPoint();
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, compareCenter);
        QTest::mouseMove(window, compareCenter + QPoint(25, 0));
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, compareCenter + QPoint(25, 0));
        QTRY_VERIFY(compareLeft->x() > leftX && compareRight->x() > rightX);
        QVERIFY(qAbs((compareLeft->x() - leftX) / compareLeft->width() -
                     (compareRight->x() - rightX) / compareRight->width()) < 0.01);
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(grid->isVisible() && grid->hasActiveFocus());
        QTRY_VERIFY(!backend.comparePreviewAvailable(0) && !backend.comparePreviewAvailable(1));
        grid->setProperty("currentIndex", currentTile + 2);
        QTRY_COMPARE(grid->property("currentIndex").toInt(), currentTile + 2);
        QTest::keyClick(window, Qt::Key_Space);
        QVERIFY(openSurvey->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(openSurvey, "clicked"));
        auto *survey = item(window->contentItem(), "photoSurvey");
        QVERIFY(survey);
        QTRY_COMPARE(survey->property("count").toInt(), 3);
        auto *removeSurveyPhoto = item(survey, "removeSurveyPhoto");
        QVERIFY(removeSurveyPhoto);
        QVERIFY(QMetaObject::invokeMethod(removeSurveyPhoto, "clicked"));
        QTRY_COMPARE(survey->property("count").toInt(), 2);
        QCOMPARE(backend.photoModel()->rowCount(), 1 + roll.size());
        for (int row = currentTile; row <= currentTile + 2; ++row)
            QVERIFY(QFileInfo::exists(roll[row].toLocalFile()));
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(grid->isVisible() && grid->hasActiveFocus());
        auto *stackMarked = item(window->contentItem(), "createLibraryStack");
        auto *expandStack = item(window->contentItem(), "toggleLibraryStack");
        auto *unstack = item(window->contentItem(), "unstackLibraryPhotos");
        QVERIFY(stackMarked && expandStack && unstack);
        backend.libraryModel()->setFolder({});
        QTRY_COMPARE(grid->property("count").toInt(), 1 + roll.size());
        QTRY_VERIFY(stackMarked->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(stackMarked, "clicked"));
        QTRY_COMPARE(grid->property("count").toInt(), roll.size());
        QTRY_VERIFY(expandStack->isVisible());
        QVERIFY(QMetaObject::invokeMethod(expandStack, "clicked"));
        QTRY_COMPARE(grid->property("count").toInt(), 1 + roll.size());
        QVERIFY(QMetaObject::invokeMethod(unstack, "clicked"));
        QTRY_COMPARE(grid->property("count").toInt(), 1 + roll.size());
        backend.libraryModel()->setFolder(folder);
        QTRY_COMPARE(grid->property("count").toInt(), roll.size());
        QCoreApplication::processEvents();
        grid->setProperty("currentIndex", currentTile);
        centerTile.evaluate();
        QVERIFY2(!centerTile.hasError(), qPrintable(centerTile.error().toString()));

        const auto gridOffset = [grid] {
            return grid->property("contentY").toDouble() - grid->property("originY").toDouble();
        };
        const double savedOffset = gridOffset();
        QVERIFY(backend.thumbnail(350).isNull());
        QCOMPARE(backend.selected(), 1);
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(!grid->isVisible());
        QCOMPARE(backend.selected(), currentTile + 1);
        QTRY_VERIFY(backend.sourceReady());
        QCOMPARE(backend.originalPreview().pixelColor(0, 0), QColor(currentTile, 60, 120));
        QVERIFY(backend.originalPreview().width() < fullSize.width());

        auto *zoom = item(window->contentItem(), "detailZoom");
        auto *viewport = item(window->contentItem(), "detailViewport");
        auto *detail = item(window->contentItem(), "detailPhoto");
        QVERIFY(zoom && viewport && detail);
        QVERIFY(!viewport->isVisible());
        QVERIFY(QMetaObject::invokeMethod(zoom, "clicked"));
        QTRY_VERIFY(viewport->isVisible());
        QTRY_COMPARE(qRound(detail->width() * window->effectiveDevicePixelRatio()), fullSize.width());
        QCOMPARE(backend.detailImage().size(), fullSize);
        backend.rotate(true);
        QTRY_COMPARE(backend.detailImage().size(), fullSize.transposed());
        QVERIFY(QMetaObject::invokeMethod(compare, "clicked"));
        QTRY_COMPARE(backend.detailImage().size(), fullSize);
        QTRY_COMPARE(qRound(detail->width() * window->effectiveDevicePixelRatio()), fullSize.width());
        QVERIFY(viewport->property("contentHeight").toDouble() > viewport->height());
        const QPoint center = viewport->mapToScene(QPointF(viewport->width() / 2, viewport->height() / 2)).toPoint();
        const double centeredY = viewport->property("contentY").toDouble();
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, center);
        QTest::mouseMove(window, center - QPoint(0, 40));
        QTest::mouseMove(window, center - QPoint(0, 90));
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, center - QPoint(0, 90));
        QTRY_VERIFY(viewport->property("contentY").toDouble() > centeredY);
        const QSize initialWindowSize = window->size();
        const QSize resizedWindowSize = initialWindowSize + QSize(50, 30);
        window->resize(resizedWindowSize);
        QTRY_COMPARE(window->size(), resizedWindowSize);
        QCOMPARE(qRound(detail->width() * window->effectiveDevicePixelRatio()), fullSize.width());
        window->resize(initialWindowSize);
        QTRY_COMPARE(window->size(), initialWindowSize);
        QVERIFY(QMetaObject::invokeMethod(zoom, "clicked"));
        QTRY_VERIFY(!viewport->isVisible());
        QVERIFY(backend.detailImage().isNull());

        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(grid->isVisible() && grid->hasActiveFocus());
        QTRY_COMPARE(grid->property("currentIndex").toInt(), currentTile);
        QTRY_VERIFY(qAbs(gridOffset() - savedOffset) < 2);
        QCOMPARE(backend.libraryModel()->folder(), folder);
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!grid->isVisible());

        const auto copySource = dir.filePath("new-copy.bmp");
        const auto copyDestination = dir.filePath("copies");
        QVERIFY(QDir(dir.path()).mkdir("copies"));
        QImage copyPhoto(30, 24, QImage::Format_RGB32);
        copyPhoto.fill(Qt::magenta);
        QVERIFY(copyPhoto.save(copySource));
        emit picker.openSelected({QUrl::fromLocalFile(copySource)});
        QTRY_VERIFY(importDialog->property("opened").toBool());
        auto *mode = importDialog->findChild<QObject *>("importMode");
        auto *chooseDestination = importDialog->findChild<QObject *>("chooseImportDestination");
        QVERIFY(mode && chooseDestination);
        mode->setProperty("currentIndex", 1);
        QTRY_VERIFY(!confirmImport->property("enabled").toBool());
        QVERIFY(QMetaObject::invokeMethod(chooseDestination, "clicked"));
        QCOMPARE(picker.destinationRequests, 1);
        emit picker.importDestinationSelected(QUrl::fromLocalFile(copyDestination));
        QTRY_VERIFY(confirmImport->property("enabled").toBool());
        QVERIFY(QMetaObject::invokeMethod(confirmImport, "clicked"));
        QTRY_VERIFY(!backend.busy());
        QCOMPARE(backend.photoModel()->rowForPath(QDir(copyDestination).filePath("new-copy.bmp")),
                 1 + roll.size());
        QTRY_COMPARE(operationStatus->property("text").toString(),
                     QString("Copy import complete. Photos added (1)."));
        QTRY_VERIFY(!importDialog->property("visible").toBool());

        backend.adjust(Adjustments::Exposure, 50);
        QTest::keyClick(window, Qt::Key_Q);
        QTRY_VERIFY(!window->isVisible());
        QVERIFY(!backend.catalogSaving());
        QVERIFY(backend.catalogSaveError().isEmpty());
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
        QCoreApplication::removeTranslator(&translator);
    }
};

QTEST_MAIN(PhotoLabTests)
#include "photolab_tests.moc"
