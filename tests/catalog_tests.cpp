// Catalog loading, saving, migration, backup, restore, albums, and stacks.
#include <QBuffer>
#include <QColorSpace>
#include <QDir>
#include <QDirIterator>
#include <QCryptographicHash>
#include <QDateTime>
#include <QLockFile>
#include <QMap>
#include <QFile>
#include <QJsonArray>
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
#include <QRandomGenerator>
#include <QScopeGuard>
#include <QSysInfo>
#include <QThreadPool>
#include <QTimeZone>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QUuid>
#include <QTemporaryDir>
#include <QtTest>
#include <fcntl.h>
#include <tuple>
#include <algorithm>
#include <atomic>
#include <functional>
#include <limits>
#include <cmath>
#include <utility>
#include <sys/stat.h>
#include <unistd.h>
#include "editor/backend.h"
#include "editor/catalogsettings.h"
#include "editor/exportfile.h"
#include "editor/filepicker.h"
#include "editor/importcopy.h"
#include "editor/offlinepreview.h"
#include "editor/lookstore.h"
#include "editor/profilestore.h"
#include "editor/sidecarwrite.h"
#include "imaging/editfields.h"
#include "imaging/curves.h"
#include "imaging/develop.h"
#include "imaging/photo_io.h"
#include "metadata/limits.h"
#include "metadata/metadata.h"
#include "metadata_fixtures.h"
#include "platform/theme.h"
#include "ui/photoprovider.h"

#include "test_helpers.h"

using namespace photolab_test;

namespace {
// Runs statements on a catalog through a separate connection, as another SQLite client would.
QString runSql(const QString &path, const QStringList &statements, bool foreignKeys = true) {
    const QString connection = QUuid::createUuid().toString();
    QString error;
    {
        auto database = QSqlDatabase::addDatabase("QSQLITE", connection);
        database.setDatabaseName(path);
        if (!database.open())
            error = database.lastError().text();
        QSqlQuery query(database);
        if (error.isEmpty() && !query.exec(foreignKeys ? "PRAGMA foreign_keys = ON" : "PRAGMA foreign_keys = OFF"))
            error = query.lastError().text();
        for (const auto &statement : statements) {
            if (!error.isEmpty())
                break;
            if (!query.exec(statement))
                error = statement + ": " + query.lastError().text();
        }
    }
    QSqlDatabase::removeDatabase(connection);
    return error;
}

// The first column of the first row a statement returns, or an invalid value.
QVariant sqlValue(const QString &path, const QString &statement) {
    const QString connection = QUuid::createUuid().toString();
    QVariant value;
    {
        auto database = QSqlDatabase::addDatabase("QSQLITE", connection);
        database.setDatabaseName(path);
        if (database.open()) {
            QSqlQuery query(database);
            if (query.exec(statement) && query.next())
                value = query.value(0);
        }
    }
    QSqlDatabase::removeDatabase(connection);
    return value;
}

// The statement that turns a v14 catalog back into v13's: the watch folders (issue #240) dropped.
QStringList withoutWatchFolders() {
    return {"DROP TABLE watch_folders"};
}

// The statements that turn a v14 catalog back into v12's: the watch folders dropped, then
// photo_metadata's IPTC Core columns (issue #235). A test that makes an older catalog from a current one
// runs these first.
QStringList withoutIptcColumns() {
    QStringList statements = withoutWatchFolders();
    for (const auto &field : iptc::fields)
        statements.append(QStringLiteral("ALTER TABLE photo_metadata DROP COLUMN %1").arg(QLatin1String(field.column)));
    statements.append("ALTER TABLE photo_metadata DROP COLUMN iptc_unread");
    return statements;
}

// A value for every IPTC Core field, with a line break in the multiline ones.
IptcValues sampleIptc() {
    IptcValues values;
    for (int field = 0; field < iptc::FieldCount; ++field) {
        values[field] = QStringLiteral("%1 value").arg(QLatin1String(iptc::fields[field].key));
        if (iptc::fields[field].multiline)
            values[field] += QStringLiteral("\nsecond line");
    }
    return values;
}

PhotoMetadata sampleMetadata() {
    PhotoMetadata metadata;
    metadata.title = "Harbour at dawn";
    metadata.caption = "First line\nSecond line";
    metadata.creator = "Ada Lovelace";
    metadata.copyright = "© 2024 Ada Lovelace";
    metadata.captureOverride = "2024-06-15T06:01:02.5+10:00";
    // A case-insensitive repeat and padding, which saving drops and trims.
    metadata.keywords = {"Beach", " sunset ", "beach", "Zebra", "apple"};
    metadata.sidecarSha256 = QString(64, 'a');
    metadata.sidecarSize = 1234;
    metadata.sidecarMtimeNs = Q_INT64_C(1718400000123456789);
    // Every IPTC Core field (issue #235), two of them left as the sidecar holds them.
    metadata.iptc = sampleIptc();
    metadata.iptcUnread = iptc::bit(iptc::State) | iptc::bit(iptc::ContactPhone);
    return metadata;
}

// sampleMetadata() as loading returns it: keywords deduplicated, trimmed, and sorted.
PhotoMetadata loadedSampleMetadata() {
    auto metadata = sampleMetadata();
    metadata.keywords = {"apple", "Beach", "sunset", "Zebra"};
    return metadata;
}

SourceMetadataRecord sampleSource() {
    SourceMetadataRecord source;
    source.readOk = true;
    source.capturedAt = "2024-06-15T14:30:45.042";
    source.utcOffsetMinutes = -180;
    source.make = "Photo Lab Test";
    source.model = "Fixture One";
    source.lens = "Test Lens 35mm F1.4";
    source.focalLengthMm = 35;
    source.fNumber = 1.4;
    source.exposureSeconds = 0.004;
    source.iso = 400;
    source.focalLength35mm = 56;
    source.gpsLatitude = -33.88;
    source.gpsLongitude = -151.21;
    return source;
}

QString describeKeywords(const CatalogPhoto &photo) {
    return photo.metadata ? photo.metadata->keywords.join(", ") : QStringLiteral("(no metadata)");
}

// The keyword tree's paths, as loadCatalog or Backend::keywordTree gives them (issue #236).
QStringList treePaths(const QList<CatalogKeyword> &tree) {
    QStringList paths;
    for (const auto &keyword : tree)
        paths.append(keyword.path);
    return paths;
}

QStringList treePaths(const QVariantList &tree) {
    QStringList paths;
    for (const auto &keyword : tree)
        paths.append(keyword.toMap().value("path").toString());
    return paths;
}

// The keywords the catalog holds for the photo at path.
QStringList keywordsAt(const CatalogContents &contents, const QString &path) {
    for (const auto &photo : contents.photos) {
        if (photo.path == path)
            return photo.metadata ? photo.metadata->keywords : QStringList{};
    }
    return {"(no such photo)"};
}

// Three small photos in dir, and their URLs.
QStringList writeThreePhotos(const QTemporaryDir &dir, QList<QUrl> &urls) {
    QStringList paths;
    QImage image(32, 20, QImage::Format_RGB32);
    for (int i = 0; i < 3; ++i) {
        image.fill(QColor(60 + i * 50, 40, 90));
        const auto path = dir.filePath(QString("photo-%1.png").arg(i));
        if (!image.save(path))
            return {};
        paths.append(path);
        urls.append(QUrl::fromLocalFile(path));
    }
    return paths;
}

// Issue #234: four photos stamped with real EXIF, in library order, with their URLs. "canon.jpg" and
// "nikon.jpg" state UTC offsets (Canon at 2024-06-15 00:00 UTC, Nikon 90 minutes later though on the
// previous local day), "fuji.jpg" has a local time without an offset, and "plain.png" no capture time
// or camera at all. Empty on failure.
QStringList writeStampedShoot(const QTemporaryDir &dir, QList<QUrl> &urls) {
    const QList<std::pair<QString, QList<MetadataValue>>> shoot{
        {"canon.jpg",
         {{"Exif.Image.Make", "Canon"}, {"Exif.Image.Model", "Canon EOS R5"},
          {"Exif.Photo.LensModel", "RF24-70mm F2.8 L IS USM"}, {"Exif.Photo.ISOSpeedRatings", "100"},
          {"Exif.Photo.FocalLength", "35/1"}, {"Exif.Photo.FNumber", "28/10"},
          {"Exif.Photo.DateTimeOriginal", "2024:06:15 10:00:00"}, {"Exif.Photo.OffsetTimeOriginal", "+10:00"}}},
        {"nikon.jpg",
         {{"Exif.Image.Make", "NIKON CORPORATION"}, {"Exif.Image.Model", "NIKON Z 6"},
          {"Exif.Photo.LensModel", "NIKKOR Z 50mm f/1.8 S"}, {"Exif.Photo.ISOSpeedRatings", "3200"},
          {"Exif.Photo.FocalLength", "50/1"}, {"Exif.Photo.FNumber", "18/10"},
          {"Exif.Photo.DateTimeOriginal", "2024:06:14 23:30:00"}, {"Exif.Photo.OffsetTimeOriginal", "-02:00"}}},
        {"fuji.jpg",
         {{"Exif.Image.Make", "FUJIFILM"}, {"Exif.Image.Model", "X-T4"}, {"Exif.Photo.ISOSpeedRatings", "800"},
          {"Exif.Photo.FocalLength", "23/1"}, {"Exif.Photo.FNumber", "56/10"},
          {"Exif.Photo.DateTimeOriginal", "2023:01:02 08:00:00"}}},
        {"plain.png", {}}};
    QStringList paths;
    for (const auto &[name, values] : shoot) {
        const QString path = dir.filePath(name);
        if (!writeStampedPhoto(path, values).isEmpty())
            return {};
        paths.append(path);
        urls.append(QUrl::fromLocalFile(path));
    }
    return paths;
}

// The paths of the library model's rows, in order.
QStringList shownPaths(const LibraryPhotoModel *model) {
    QStringList paths;
    for (int row = 0; row < model->rowCount(); ++row)
        paths.append(model->pathAt(row));
    return paths;
}

// The file names of paths.
QStringList fileNames(const QStringList &paths) {
    QStringList names;
    for (const auto &path : paths)
        names.append(QFileInfo(path).fileName());
    return names;
}

// Issue #234 (review of PR #259): four stamped photos, a.jpg to d.jpg, in one folder of a temporary
// directory whose desktop trash lies inside it too, with custom orders that a remove or a move to the
// trash, undone, must give back.
struct OrderScene {
    QTemporaryDir dir;
    TrashEnvironment trash{dir.path()};
    const QString catalog = dir.filePath("catalog.sqlite3");
    const QString folder = dir.filePath("photos/in");
    QStringList paths;
    QString album;

    OrderScene() {
        QDir().mkpath(folder);
        for (const QString name : {"a.jpg", "b.jpg", "c.jpg", "d.jpg"}) {
            paths.append(folder + "/" + name);
            if (!write(paths.last()).isEmpty())
                paths.clear();
        }
    }

    // A stamped photo at path, described by its name so no two have the same bytes.
    static QString write(const QString &path) {
        return writeStampedPhoto(path, {{"Exif.Image.Make", "Canon"},
                                        {"Exif.Image.ImageDescription", QFileInfo(path).fileName()}});
    }

    static QString key(Backend &backend, const QString &path) { return photoKey(backend.photoModel(), path); }
    QStringList keys(Backend &backend, const QStringList &names) const {
        QStringList result;
        for (const auto &name : names)
            result.append(key(backend, folder + "/" + name));
        return result;
    }
    // Wait until the catalog is saved, so a remove, delete, or undo may start.
    static bool settle(Backend &backend) {
        return QTest::qWaitFor([&] { return !backend.catalogSaving() && backend.canBackupCatalog(); }, 10000) &&
               backend.catalogSaveError().isEmpty();
    }

    // Opens a new catalog with the photos, then drags All Photos to d, c, b, a, the folder to b, d, a, c,
    // and a manual album "Picks" of all four to c, a, d, b. Check QTest::currentTestFailed after.
    void prepare(Backend &backend) {
        QCOMPARE(paths.size(), 4);
        QList<QUrl> urls;
        for (const auto &path : std::as_const(paths))
            urls.append(QUrl::fromLocalFile(path));
        backend.openCatalog(catalog, urls);
        QTRY_VERIFY(backend.photos().size() == 4 && backend.sourceReady() && !backend.busy());
        auto *library = backend.libraryModel();
        const auto move = [&](const QString &name, int row) {
            return backend.moveLibraryPhoto(key(backend, folder + "/" + name), row);
        };
        QVERIFY(library->setLibraryFilter({}, 0, 2, -1, LibraryFilter::CustomOrder));
        for (const auto &[name, row] : {std::pair{"d.jpg", 0}, std::pair{"c.jpg", 1}, std::pair{"b.jpg", 2}})
            QCOMPARE(move(name, row), QString());
        library->setFolder(folder);
        for (const auto &[name, row] : {std::pair{"b.jpg", 0}, std::pair{"d.jpg", 1}})
            QCOMPARE(move(name, row), QString());
        library->setFolder({});
        backend.createAlbum("Picks");
        album = backend.albums().last().toMap().value("id").toString();
        for (const auto &path : std::as_const(paths))
            backend.addPhotoToAlbum(album, library->sourceRowForKey(key(backend, path)));
        backend.selectAlbum(album);
        QVERIFY(library->setLibraryFilter({}, 0, 2, -1, LibraryFilter::LibraryOrder));
        for (const auto &[name, row] : {std::pair{"c.jpg", 0}, std::pair{"d.jpg", 2}})
            QCOMPARE(move(name, row), QString());
        backend.selectAlbum({});
        QVERIFY(settle(backend));
        check(backend, {"d.jpg", "c.jpg", "b.jpg", "a.jpg"}, {"b.jpg", "d.jpg", "a.jpg", "c.jpg"},
              {"c.jpg", "a.jpg", "d.jpg", "b.jpg"});
    }

    // Checks the file names All Photos and the folder show in custom order, and the album in its own.
    // Check QTest::currentTestFailed after.
    void check(Backend &backend, const QStringList &all, const QStringList &inFolder, const QStringList &inAlbum) {
        auto *library = backend.libraryModel();
        backend.selectAlbum({});
        library->setFolder({});
        library->setLibraryFilter({}, 0, 2, -1, LibraryFilter::CustomOrder);
        QCOMPARE(fileNames(shownPaths(library)), all);
        library->setFolder(folder);
        QCOMPARE(fileNames(shownPaths(library)), inFolder);
        library->setFolder({});
        QVERIFY(!album.isEmpty());
        backend.selectAlbum(album);
        library->setLibraryFilter({}, 0, 2, -1, LibraryFilter::LibraryOrder);
        QCOMPARE(fileNames(shownPaths(library)), inAlbum);
        backend.selectAlbum({});
        library->setLibraryFilter({}, 0, 2, -1, LibraryFilter::CustomOrder);
    }

    // The catalog's stored custom order of list (0 All Photos, 1 the folders), as file names.
    QStringList storedOrder(int list) const {
        QStringList names;
        const auto loaded = loadCatalog(catalog);
        QHash<QString, QString> pathsById;
        for (const auto &photo : loaded.photos)
            pathsById.insert(photo.id, QFileInfo(photo.path).fileName());
        for (const auto &id : list == 0 ? loaded.orders.library : loaded.orders.folders)
            names.append(pathsById.value(id));
        return names;
    }
};

// Holds a catalog's lock as another Photo Lab process would (issue #243): the lock file names a separate,
// live process (sleep) by its pid, name, and host, so QLockFile sees a holder that isn't this process.
class OtherProcessLock {
public:
    explicit OtherProcessLock(const QString &catalog) : m_lock(catalog + ".lock") {
        m_process.start("sleep", {"300"});
        if (!m_process.waitForStarted())
            return;
        QFile file(m_lock);
        if (file.open(QIODevice::WriteOnly | QIODevice::NewOnly))
            file.write(QByteArray::number(m_process.processId()) + "\nsleep\n" +
                       QSysInfo::machineHostName().toUtf8() + "\n");
    }
    ~OtherProcessLock() {
        m_process.kill();
        m_process.waitForFinished();
        QFile::remove(m_lock);
    }
    QByteArray contents() const {
        QFile file(m_lock);
        return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
    }

private:
    QString m_lock;
    QProcess m_process;
};

// A small photo of one color at path.
bool writeSwatch(const QString &path, const QColor &color) {
    QImage image(32, 20, QImage::Format_RGB32);
    image.fill(color);
    return QDir().mkpath(QFileInfo(path).absolutePath()) && image.save(path);
}

// A catalog at path holding one photo, made without a Backend, its lock released.
QString makeCatalog(const QString &path, const QString &photo) {
    const auto empty = loadCatalog(path);
    if (!empty.error.isEmpty())
        return empty.error;
    CatalogPhoto record{QUuid::createUuid().toString(QUuid::WithoutBraces), photo, QSize(32, 20), {},
                        QFileInfo(photo).absolutePath(), {}};
    return saveCatalog(path, {record}, record.id);
}

// The catalog's photos' file names, read once its lock is free.
QStringList catalogFileNames(const QString &path) {
    QStringList names;
    for (const auto &photo : loadCatalog(path).photos)
        names.append(QFileInfo(photo.path).fileName());
    return names;
}

// The settings file's JSON, as bin/deploy-local reads it.
QJsonObject settingsJson() {
    QFile file(catalogSettingsPath());
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject();
}

// Whether every save has finished, so another catalog or a backup may start.
bool catalogSettled(Backend &backend) {
    return QTest::qWaitFor([&] {
        return !backend.busy() && !backend.catalogSaving() && !backend.catalogTransfer() && backend.canBackupCatalog();
    }, 10000) && backend.catalogSaveError().isEmpty();
}
}

class CatalogTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { QQuickStyle::setStyle("Material"); }

    // Issue #243: catalogs are created, opened, and switched, each with its own photos, edits, albums, and
    // offline previews, and the recent ones listed.
    void switchesBetweenCatalogsEachWithItsOwnPhotos() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ConfigHome config(dir.filePath("config"));
        const QString first = dir.filePath("first.sqlite3"), second = dir.filePath("clients/second.sqlite3");
        const QString red = dir.filePath("photos/red.png"), blue = dir.filePath("photos/blue.png");
        QVERIFY(writeSwatch(red, Qt::red) && writeSwatch(blue, Qt::blue));
        QString redId, albumId;
        {
            Backend backend;
            CatalogTestPicker picker;
            backend.setPicker(&picker);
            backend.openStartupCatalog(first, {QUrl::fromLocalFile(red)});
            QTRY_VERIFY(backend.sourceReady() && backend.photos().size() == 1);
            QCOMPARE(backend.catalogPath(), first);
            redId = backend.photoKey();
            backend.adjust(Adjustments::Exposure, 40);
            backend.finishAdjustment();
            backend.createAlbum("First album");
            albumId = backend.albums().last().toMap().value("id").toString();
            backend.addPhotoToAlbum(albumId, 0);
            QVERIFY(catalogSettled(backend));
            QTRY_VERIFY(!readOfflinePreview(first, redId).fingerprint.isEmpty());

            // A new catalog, through the picker, beside the open one.
            backend.chooseNewCatalog();
            QCOMPARE(picker.newCatalogRequests, 1);
            QCOMPARE(QFileInfo(picker.lastNewCatalogSuggestion.toLocalFile()).absolutePath(), dir.path());
            QSignalSpy switched(&backend, &Backend::catalogSwitched);
            emit picker.newCatalogSelected(QUrl::fromLocalFile(second));
            QTRY_COMPARE(switched.size(), 1);
            QTRY_VERIFY(!backend.catalogTransfer());
            QVERIFY2(backend.catalogTransferError().isEmpty(), qPrintable(backend.catalogTransferError()));
            QCOMPARE(backend.catalogPath(), second);
            QVERIFY(backend.photos().isEmpty());
            QCOMPARE(backend.albums().size(), 1);  // The Quick Collection only.
            QVERIFY(backend.importPhotos({QUrl::fromLocalFile(blue)}));
            QTRY_VERIFY(backend.sourceReady() && backend.photos().size() == 1);
            const QString blueId = backend.photoKey();
            QCOMPARE(backend.values().at(Adjustments::Exposure).toInt(), 0);
            QVERIFY(catalogSettled(backend));
            // Offline previews live beside each catalog.
            QTRY_VERIFY(!readOfflinePreview(second, blueId).fingerprint.isEmpty());
            QVERIFY(readOfflinePreview(first, blueId).fingerprint.isEmpty());
            QVERIFY(readOfflinePreview(second, redId).fingerprint.isEmpty());
            QVERIFY(QDir(second + ".previews").exists());

            // Both are recent, the open one first; reopening the first brings back its photo, edit, and album.
            const auto recent = backend.recentCatalogs();
            QCOMPARE(recent.size(), 2);
            QCOMPARE(recent[0].toMap().value("path").toString(), second);
            QVERIFY(recent[0].toMap().value("current").toBool());
            QCOMPARE(recent[1].toMap().value("path").toString(), first);
            QVERIFY(!recent[1].toMap().value("current").toBool());
            QVERIFY(backend.openCatalogPath(first));
            QTRY_COMPARE(switched.size(), 2);
            QTRY_VERIFY(!backend.catalogTransfer() && backend.sourceReady());
            QCOMPARE(backend.catalogPath(), first);
            QCOMPARE(backend.photos(), QVariantList{"red.png"});
            QCOMPARE(backend.photoKey(), redId);
            QCOMPARE(backend.values().at(Adjustments::Exposure).toInt(), 40);
            QCOMPARE(backend.albums().size(), 2);
            backend.selectAlbum(albumId);
            QCOMPARE(backend.libraryModel()->rowCount(), 1);
            backend.selectAlbum({});
            // Opening the open catalog again does nothing.
            QVERIFY(!backend.openCatalogPath(first));
            // A file that isn't a catalog's is refused before anything starts.
            QVERIFY(!backend.openCatalogFile(QUrl::fromLocalFile(red)));
            QVERIFY(backend.catalogTransferError().contains(".sqlite3"));
            QCOMPARE(backend.catalogPath(), first);
            // The second catalog is closed: its lock is free.
            QCOMPARE(catalogFileNames(second), QStringList{"blue.png"});
        }
        QCOMPARE(catalogFileNames(first), QStringList{"red.png"});
        QCOMPARE(QImage(red).pixelColor(0, 0), QColor(Qt::red));
        QCOMPARE(QImage(blue).pixelColor(0, 0), QColor(Qt::blue));
    }

    // Issue #243: a new catalog is never made over an existing file, and a missing one isn't created by
    // Open; the open catalog stays.
    void refusesToCreateOverAFileOrOpenAMissingCatalog() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ConfigHome config(dir.filePath("config"));
        const QString first = dir.filePath("first.sqlite3"), other = dir.filePath("other.sqlite3");
        const QString red = dir.filePath("red.png");
        QVERIFY(writeSwatch(red, Qt::red));
        QVERIFY(write(other, "not a catalog"));
        Backend backend;
        backend.openStartupCatalog(first, {QUrl::fromLocalFile(red)});
        QTRY_VERIFY(backend.sourceReady());
        QVERIFY(catalogSettled(backend));
        QVERIFY(backend.createCatalogFile(QUrl::fromLocalFile(other)));
        QTRY_VERIFY(!backend.catalogTransfer());
        QVERIFY(backend.catalogTransferError().contains("already exists"));
        QCOMPARE(backend.catalogPath(), first);
        QCOMPARE(fileState(other).bytes, QByteArray("not a catalog"));
        const QString missing = dir.filePath("missing.sqlite3");
        QVERIFY(backend.openCatalogFile(QUrl::fromLocalFile(missing)));
        QTRY_VERIFY(!backend.catalogTransfer());
        QVERIFY(backend.catalogTransferError().contains("no catalog file"));
        QVERIFY(!QFileInfo::exists(missing));
        // Opening a file that isn't a catalog leaves it as it was.
        QVERIFY(backend.openCatalogFile(QUrl::fromLocalFile(other)));
        QTRY_VERIFY(!backend.catalogTransfer());
        QVERIFY(!backend.catalogTransferError().isEmpty());
        QCOMPARE(fileState(other).bytes, QByteArray("not a catalog"));
        QCOMPARE(backend.catalogPath(), first);
        QCOMPARE(backend.photos(), QVariantList{"red.png"});
        QCOMPARE(backend.recentCatalogs().size(), 1);
    }

    // Issue #243: switching waits for the open catalog's pending saves before closing it.
    void switchingWaitsForPendingSaves() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ConfigHome config(dir.filePath("config"));
        const QString first = dir.filePath("first.sqlite3"), second = dir.filePath("second.sqlite3");
        const QString red = dir.filePath("red.png");
        QVERIFY(writeSwatch(red, Qt::red));
        {
            Backend backend;
            backend.openStartupCatalog(first, {QUrl::fromLocalFile(red)});
            QTRY_VERIFY(backend.sourceReady());
            QVERIFY(catalogSettled(backend));
            // A held save occupies a pool thread, so keep one spare for the work the test waits on.
            auto *pool = QThreadPool::globalInstance();
            pool->setMaxThreadCount(pool->maxThreadCount() + 1);
            auto open = std::make_shared<std::atomic<bool>>(false);
            catalog_session_testing::setSaveHook([open] {
                while (!*open)
                    QThread::msleep(5);
            });
            const auto release = qScopeGuard([open, pool] {
                *open = true;
                catalog_session_testing::setSaveHook({});
                pool->setMaxThreadCount(pool->maxThreadCount() - 1);
            });
            backend.adjust(Adjustments::Exposure, 25);
            backend.finishAdjustment();
            QTRY_VERIFY(backend.catalogSaving());
            // Another change waits for the next save, which the switch waits for too.
            backend.adjust(Adjustments::Contrast, 35);
            backend.finishAdjustment();
            QVERIFY(backend.canSwitchCatalog());
            QVERIFY(backend.createCatalogFile(QUrl::fromLocalFile(second)));
            QVERIFY(backend.catalogTransfer());
            // Nothing else may change the catalog meanwhile, and the new one isn't opened yet.
            QVERIFY(!backend.canSwitchCatalog());
            QTest::qWait(300);
            QCOMPARE(backend.catalogPath(), first);
            QVERIFY(!QFileInfo::exists(second));
            QVERIFY(backend.catalogSaving());
            *open = true;
            QTRY_VERIFY(!backend.catalogTransfer());
            QVERIFY2(backend.catalogTransferError().isEmpty(), qPrintable(backend.catalogTransferError()));
            QCOMPARE(backend.catalogPath(), second);
            QVERIFY(backend.photos().isEmpty());
        }
        const auto saved = loadCatalog(first);
        QVERIFY2(saved.error.isEmpty(), qPrintable(saved.error));
        QCOMPARE(saved.photos.size(), 1);
        QCOMPARE(saved.photos[0].edits.values[Adjustments::Exposure], 25);
        QCOMPARE(saved.photos[0].edits.values[Adjustments::Contrast], 35);
    }

    // Issue #243: a catalog another process holds is refused with a clear message, and the open catalog
    // stays open, intact and writable.
    void refusesACatalogAnotherProcessHolds() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ConfigHome config(dir.filePath("config"));
        const QString first = dir.filePath("first.sqlite3"), held = dir.filePath("held.sqlite3");
        const QString red = dir.filePath("red.png"), blue = dir.filePath("blue.png");
        QVERIFY(writeSwatch(red, Qt::red) && writeSwatch(blue, Qt::blue));
        QCOMPARE(makeCatalog(held, blue), QString());
        const QByteArray heldBytes = fileState(held).bytes;
        {
            OtherProcessLock holder(held);
            QVERIFY(!holder.contents().isEmpty());
            Backend backend;
            backend.openStartupCatalog(first, {QUrl::fromLocalFile(red)});
            QTRY_VERIFY(backend.sourceReady());
            backend.adjust(Adjustments::Exposure, 30);
            backend.finishAdjustment();
            QVERIFY(catalogSettled(backend));
            const QByteArray lock = holder.contents();
            QVERIFY(backend.openCatalogFile(QUrl::fromLocalFile(held)));
            QTRY_VERIFY(!backend.catalogTransfer());
            const QString error = backend.catalogTransferError();
            QVERIFY2(error.contains("already open in another Photo Lab window"), qPrintable(error));
            QVERIFY2(error.contains(held) && error.contains("stays open"), qPrintable(error));
            QCOMPARE(holder.contents(), lock);
            QCOMPARE(fileState(held).bytes, heldBytes);
            // Reached through a link, it is still the same catalog, locked by its real file.
            const QString link = dir.filePath("link.sqlite3");
            QVERIFY(QFile::link(held, link));
            QVERIFY(backend.openCatalogFile(QUrl::fromLocalFile(link)));
            QTRY_VERIFY(!backend.catalogTransfer());
            QVERIFY2(backend.catalogTransferError().contains("already open in another Photo Lab window"),
                     qPrintable(backend.catalogTransferError()));
            QVERIFY(!QFileInfo::exists(link + ".lock"));
            QCOMPARE(fileState(held).bytes, heldBytes);
            // The open catalog is as it was, and still saves.
            QCOMPARE(backend.catalogPath(), first);
            QVERIFY(backend.catalogLoadError().isEmpty());
            QCOMPARE(backend.photos(), QVariantList{"red.png"});
            QCOMPARE(backend.values().at(Adjustments::Exposure).toInt(), 30);
            QVERIFY(backend.sourceReady());
            backend.adjust(Adjustments::Contrast, 15);
            backend.finishAdjustment();
            QVERIFY(catalogSettled(backend));
            QCOMPARE(backend.recentCatalogs().size(), 1);
            QCOMPARE(settingsJson().value("currentCatalog").toString(), first);
        }
        const auto saved = loadCatalog(first);
        QVERIFY2(saved.error.isEmpty(), qPrintable(saved.error));
        QCOMPARE(saved.photos.size(), 1);
        QCOMPARE(saved.photos[0].edits.values[Adjustments::Exposure], 30);
        QCOMPARE(saved.photos[0].edits.values[Adjustments::Contrast], 15);
        QCOMPARE(catalogFileNames(held), QStringList{"blue.png"});
    }

    // Issue #243: after a restart the catalog open last opens again; when it is missing, held by another
    // process, or unreadable, the default one opens instead, saying why.
    void restartReopensTheLastCatalogOrFallsBack() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ConfigHome config(dir.filePath("config"));
        const QString defaultCatalog = dir.filePath("data/photolab/catalog.sqlite3");
        const QString other = dir.filePath("clients/other.sqlite3");
        const QString red = dir.filePath("red.png"), blue = dir.filePath("blue.png");
        QVERIFY(writeSwatch(red, Qt::red) && writeSwatch(blue, Qt::blue));
        {
            Backend backend;
            backend.openStartupCatalog(defaultCatalog, {QUrl::fromLocalFile(red)});
            QTRY_VERIFY(backend.sourceReady());
            QVERIFY(catalogSettled(backend));
            QVERIFY(backend.createCatalogFile(QUrl::fromLocalFile(other)));
            QTRY_VERIFY(!backend.catalogTransfer() && backend.catalogPath() == other);
            QVERIFY(backend.importPhotos({QUrl::fromLocalFile(blue)}));
            QTRY_VERIFY(backend.sourceReady());
            QVERIFY(catalogSettled(backend));
        }
        // The settings are under XDG_CONFIG_HOME, never under the data folder.
        QCOMPARE(catalogSettingsPath(), dir.filePath("config/photolab/catalogs.json"));
        QCOMPARE(settingsJson().value("currentCatalog").toString(), other);
        QCOMPARE(settingsJson().value("recentCatalogs").toArray(), (QJsonArray{other, defaultCatalog}));
        QVERIFY(!QFileInfo::exists(dir.filePath("data/photolab/catalogs.json")));

        // Restarts with the default catalog given; checks which catalog opened, the notice, and its photos.
        const auto reopen = [&](const QString &expected, const QString &notice, const QVariantList &photos) {
            Backend backend;
            backend.openStartupCatalog(defaultCatalog);
            QTRY_VERIFY(backend.catalogEnabled() && !backend.busy());
            QCOMPARE(backend.catalogPath(), expected);
            QVERIFY2(backend.catalogLoadError().isEmpty(), qPrintable(backend.catalogLoadError()));
            if (notice.isEmpty())
                QVERIFY2(backend.catalogNotice().isEmpty(), qPrintable(backend.catalogNotice()));
            else
                QVERIFY2(backend.catalogNotice().contains(notice), qPrintable(backend.catalogNotice()));
            QCOMPARE(backend.photos(), photos);
        };
        reopen(other, {}, QVariantList{"blue.png"});
        if (QTest::currentTestFailed())
            return;
        QCOMPARE(settingsJson().value("currentCatalog").toString(), other);

        // Held by another process: the default catalog opens, and the other one is left alone.
        {
            OtherProcessLock holder(other);
            const QByteArray bytes = fileState(other).bytes;
            reopen(defaultCatalog, "already open in another Photo Lab window", QVariantList{"red.png"});
        if (QTest::currentTestFailed())
            return;
            QCOMPARE(fileState(other).bytes, bytes);
        }
        // The default catalog, being open, became the current one; the other one is still recent.
        QCOMPARE(settingsJson().value("currentCatalog").toString(), defaultCatalog);
        QCOMPARE(settingsJson().value("recentCatalogs").toArray(), (QJsonArray{defaultCatalog, other}));
        const auto remember = [](const QString &path) {
            auto settings = loadCatalogSettings(catalogSettingsPath());
            rememberCatalog(settings, path);
            return saveCatalogSettings(catalogSettingsPath(), settings);
        };

        // Unreadable: never written.
        const QString broken = dir.filePath("broken.sqlite3");
        QVERIFY(write(broken, "this is not a database, but long enough to be read as one................"));
        const auto brokenState = fileState(broken);
        QCOMPARE(remember(broken), QString());
        reopen(defaultCatalog, broken, QVariantList{"red.png"});
        if (QTest::currentTestFailed())
            return;
        QCOMPARE(fileState(broken), brokenState);

        // Missing: not created.
        const QString gone = dir.filePath("gone/gone.sqlite3");
        QCOMPARE(remember(gone), QString());
        reopen(defaultCatalog, "is missing", QVariantList{"red.png"});
        if (QTest::currentTestFailed())
            return;
        QVERIFY(!QFileInfo::exists(gone));
        QVERIFY(!QFileInfo::exists(dir.filePath("gone")));

        // Back to the other one.
        QCOMPARE(remember(other), QString());
        reopen(other, {}, QVariantList{"blue.png"});
        if (QTest::currentTestFailed())
            return;

        // A settings file that can't be read opens the default catalog and is never written over.
        QVERIFY(write(catalogSettingsPath(), "{broken"));
        reopen(defaultCatalog, "can't be read", QVariantList{"red.png"});
        if (QTest::currentTestFailed())
            return;
        QCOMPARE(fileState(catalogSettingsPath()).bytes, QByteArray("{broken"));
    }

    // Issue #243: the settings file's contents, checks, and recent list.
    void storesCatalogSettings() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("photolab/catalogs.json");
        QVERIFY(loadCatalogSettings(path).error.isEmpty());
        CatalogSettings settings;
        for (int i = 0; i < maxRecentCatalogs + 3; ++i)
            rememberCatalog(settings, dir.filePath(QStringLiteral("c%1.sqlite3").arg(i)));
        QCOMPARE(settings.recent.size(), maxRecentCatalogs);
        rememberCatalog(settings, dir.filePath("c5.sqlite3"));
        // The same file reached another way is one entry.
        rememberCatalog(settings, dir.filePath("sub/../c5.sqlite3"));
        QCOMPARE(settings.current, dir.filePath("c5.sqlite3"));
        QCOMPARE(settings.recent.first(), dir.filePath("c5.sqlite3"));
        QCOMPARE(settings.recent.count(dir.filePath("c5.sqlite3")), 1);
        QCOMPARE(settings.recent.size(), maxRecentCatalogs);
        settings.backup = {BackupInterval::Weekly, dir.path(), 3};
        const QDateTime last = QDateTime(QDate(2026, 12, 1), QTime(10, 0), QTimeZone::UTC);
        settings.lastBackups.insert(settings.current, last);
        QCOMPARE(saveCatalogSettings(path, settings), QString());
        const auto loaded = loadCatalogSettings(path);
        QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
        QCOMPARE(loaded.current, settings.current);
        QCOMPARE(loaded.recent, settings.recent);
        QVERIFY(loaded.backup == settings.backup);
        QCOMPARE(loaded.lastBackups.value(settings.current), last);

        // Schedules: off needs nothing; the others need an absolute folder; keep is 0 (all) to 999.
        QVERIFY(isValidBackupSchedule({}));
        QVERIFY(!isValidBackupSchedule({BackupInterval::Daily, {}, 0}));
        QVERIFY(!isValidBackupSchedule({BackupInterval::Daily, "relative", 0}));
        QVERIFY(!isValidBackupSchedule({BackupInterval::Daily, dir.path(), -1}));
        QVERIFY(!isValidBackupSchedule({BackupInterval::Daily, dir.path(), maxBackupKeep + 1}));
        QVERIFY(isValidBackupSchedule({BackupInterval::Daily, dir.path(), maxBackupKeep}));
        QVERIFY(!saveCatalogSettings(path, CatalogSettings{{}, {}, {BackupInterval::Daily, {}, 0}, {}, {}}).isEmpty());
        QCOMPARE(backupIntervalFromName("weekly"), std::optional{BackupInterval::Weekly});
        QCOMPARE(backupIntervalFromName("monthly"), std::nullopt);

        // When a backup is due.
        const QDateTime now = last.addDays(3);
        QVERIFY(!backupDue({}, {}, now));
        QVERIFY(backupDue({BackupInterval::EveryExit, dir.path(), 0}, now, now));
        QVERIFY(backupDue({BackupInterval::Daily, dir.path(), 0}, {}, now));
        QVERIFY(backupDue({BackupInterval::Daily, dir.path(), 0}, now.addSecs(-24 * 3600), now));
        QVERIFY(!backupDue({BackupInterval::Daily, dir.path(), 0}, now.addSecs(-24 * 3600 + 1), now));
        QVERIFY(!backupDue({BackupInterval::Weekly, dir.path(), 0}, now.addDays(-6), now));
        QVERIFY(backupDue({BackupInterval::Weekly, dir.path(), 0}, now.addDays(-7), now));
        QVERIFY(backupDue({BackupInterval::Weekly, dir.path(), 0}, {}, now));

        // A file that can't be read is reported, and no setting reads from it.
        for (const QByteArray &bad : {QByteArray("{"), QByteArray("[]"), QByteArray(R"({"version": 2})"),
                                      QByteArray(R"({"version": 1, "currentCatalog": "relative.sqlite3"})"),
                                      QByteArray(R"({"version": 1, "recentCatalogs": [3]})"),
                                      QByteArray(R"({"version": 1, "backupSchedule": {"interval": "hourly"}})"),
                                      QByteArray(R"({"version": 1, "backupSchedule": {"interval": "daily"}})"),
                                      QByteArray(R"({"version": 1, "backupSchedule": {"interval": "off", "keep": 1.5}})"),
                                      QByteArray(R"({"version": 1, "lastBackups": {"/a.sqlite3": "yesterday"}})")}) {
            QVERIFY(write(path, bad));
            const auto unreadable = loadCatalogSettings(path);
            QVERIFY2(!unreadable.error.isEmpty(), bad.constData());
            QVERIFY(unreadable.current.isEmpty() && unreadable.recent.isEmpty());
            QCOMPARE(unreadable.backup.interval, BackupInterval::Off);
        }
    }

    // Issue #243: a scheduled backup passes the manual backup's validation, keeps every older backup
    // unless a number is set, and with one removes only this catalog's oldest scheduled backups, after a
    // backup that succeeded.
    void writesScheduledBackupsAndPrunesOnlyWhenAsked() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString catalog = dir.filePath("work/catalog.sqlite3");
        QCOMPARE(makeCatalog(catalog, dir.filePath("red.png")), QString());
        const QString folder = dir.filePath("backups");
        QVERIFY(QDir().mkpath(folder));
        const QString prefix = scheduledBackupPrefix(catalog);
        // A catalog of the same name elsewhere has its own prefix.
        const QString otherPrefix = scheduledBackupPrefix(dir.filePath("other/catalog.sqlite3"));
        QVERIFY(prefix.startsWith("photolab-catalog-") && otherPrefix.startsWith("photolab-catalog-"));
        QVERIFY(prefix != otherPrefix);
        QStringList old;
        for (int i = 1; i <= 4; ++i) {
            old.append(QDir(folder).filePath(prefix + QStringLiteral("2020010%1-000000-000.sqlite3").arg(i)));
            QVERIFY(write(old.last(), "old backup"));
        }
        const QStringList unrelated{QDir(folder).filePath("notes.txt"),
                                    QDir(folder).filePath(otherPrefix + "20190101-000000-000.sqlite3"),
                                    QDir(folder).filePath(prefix + "20190101-000000-000.sqlite3.bak"),
                                    QDir(folder).filePath("my-" + prefix + "20190101-000000-000.sqlite3")};
        for (const auto &path : unrelated)
            QVERIFY(write(path, "keep me"));
        // A link and a folder named like old scheduled backups aren't backups.
        QVERIFY(QFile::link(old.first(), QDir(folder).filePath(prefix + "20180101-000000-000.sqlite3")));
        QVERIFY(QDir().mkpath(QDir(folder).filePath(prefix + "20180102-000000-000.sqlite3")));
        const auto present = [&](const QStringList &paths) {
            return std::all_of(paths.cbegin(), paths.cend(), [](const QString &path) { return QFileInfo::exists(path); });
        };
        const QDateTime now = QDateTime::currentDateTimeUtc();

        // By default nothing is ever deleted.
        const auto kept = writeScheduledBackup(catalog, {BackupInterval::Weekly, folder, 0}, now);
        QVERIFY2(kept.error.isEmpty(), qPrintable(kept.error));
        QVERIFY(QFileInfo(kept.path).fileName().startsWith(prefix));
        QCOMPARE(QFileInfo(kept.path).absolutePath(), folder);
        QVERIFY(kept.pruned.isEmpty());
        QVERIFY(present(old) && present(unrelated));
        // The backup passes the validation a manual backup and a restore use, and holds the catalog.
        QCOMPARE(validateCatalogBackup(kept.path), QString());
        QCOMPARE(catalogFileNames(kept.path), QStringList{"red.png"});
        QCOMPARE(catalogFileNames(catalog), QStringList{"red.png"});

        // A backup that fails validation writes nothing and removes nothing, even with a limit.
        QCOMPARE(runSql(catalog, {"INSERT INTO photos (id, path, width, height, recipe, import_order) "
                                  "VALUES ('bad', '/bad.png', 0, 0, '{}', 999)"}),
                 QString());
        const QStringList listed = QDir(folder).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::System);
        const auto refused = writeScheduledBackup(catalog, {BackupInterval::Weekly, folder, 1}, now.addSecs(1));
        QVERIFY(!refused.error.isEmpty());
        QVERIFY(refused.path.isEmpty() && refused.pruned.isEmpty());
        // A manual backup refuses it the same way.
        QCOMPARE(backupCatalog(catalog, dir.filePath("manual.sqlite3")), refused.error);
        QVERIFY(!QFileInfo::exists(dir.filePath("manual.sqlite3")));
        QCOMPARE(QDir(folder).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::System), listed);
        QVERIFY(present(old) && present(unrelated) && QFileInfo::exists(kept.path));
        // So does a missing folder.
        QVERIFY(!writeScheduledBackup(catalog, {BackupInterval::Weekly, dir.filePath("none"), 1}, now).error.isEmpty());
        QVERIFY(present(old));

        // With a limit of 2, after a good backup, only this catalog's oldest scheduled backups go.
        QCOMPARE(runSql(catalog, {"DELETE FROM photos WHERE id = 'bad'"}), QString());
        const auto pruned = writeScheduledBackup(catalog, {BackupInterval::Weekly, folder, 2}, now.addSecs(2));
        QVERIFY2(pruned.error.isEmpty(), qPrintable(pruned.error));
        QCOMPARE(validateCatalogBackup(pruned.path), QString());
        QCOMPARE(pruned.pruned, old);
        QVERIFY(QFileInfo::exists(kept.path) && QFileInfo::exists(pruned.path));
        for (const auto &path : old)
            QVERIFY(!QFileInfo::exists(path));
        QVERIFY(present(unrelated));
        QVERIFY(QFileInfo(QDir(folder).filePath(prefix + "20180101-000000-000.sqlite3")).isSymLink());
        QVERIFY(QFileInfo(QDir(folder).filePath(prefix + "20180102-000000-000.sqlite3")).isDir());
        for (const auto &path : unrelated)
            QCOMPARE(fileState(path).bytes, QByteArray("keep me"));
    }

    // Issue #243: the open catalog is backed up without asking when its schedule makes a backup due, and
    // the time is remembered per catalog.
    void backsUpTheOpenCatalogWhenDue() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ConfigHome config(dir.filePath("config"));
        const QString catalog = dir.filePath("catalog.sqlite3"), next = dir.filePath("next.sqlite3");
        const QString folder = dir.filePath("backups"), red = dir.filePath("red.png");
        QVERIFY(QDir().mkpath(folder));
        QVERIFY(writeSwatch(red, Qt::red));
        QVERIFY(write(QDir(folder).filePath("notes.txt"), "keep me"));
        const auto backups = [&] {
            return QDir(folder).entryList({scheduledBackupPrefix(catalog) + "*.sqlite3"}, QDir::Files, QDir::Name);
        };
        Backend backend;
        CatalogTestPicker picker;
        backend.setPicker(&picker);
        backend.openStartupCatalog(catalog, {QUrl::fromLocalFile(red)});
        QTRY_VERIFY(backend.sourceReady());
        backend.createAlbum("Album");
        QVERIFY(catalogSettled(backend));
        QSignalSpy finished(&backend, &Backend::scheduledBackupFinished);
        const auto backUp = [&] {
            const int before = finished.size();
            if (!backend.backUpCatalogIfDue())
                return QString("not due");
            if (!QTest::qWaitFor([&] { return finished.size() > before && !backend.catalogTransfer(); }, 10000))
                return QString("timeout");
            return finished.last().at(1).toString();
        };

        // Off by default.
        QCOMPARE(backend.backupSchedule().value("interval").toString(), QString("off"));
        QCOMPARE(backUp(), QString("not due"));
        QVERIFY(backups().isEmpty());

        // The folder comes from the picker; a schedule without one is refused.
        backend.chooseBackupFolder();
        QCOMPARE(picker.backupFolderRequests, 1);
        QSignalSpy folderSelected(&backend, &Backend::backupFolderSelected);
        emit picker.backupFolderSelected(QUrl::fromLocalFile(folder));
        QCOMPARE(folderSelected.size(), 1);
        QCOMPARE(folderSelected.first().first().toString(), folder);
        QCOMPARE(backend.setBackupSchedule("weekly", {}, 0), QString("invalid"));
        QCOMPARE(backend.setBackupSchedule("hourly", folder, 0), QString("invalid"));
        QCOMPARE(backend.setBackupSchedule("weekly", folder, 0), QString("saved"));
        QCOMPARE(backend.backupSchedule().value("folder").toString(), folder);

        // Due: never backed up.
        QCOMPARE(backUp(), QString());
        QCOMPARE(backups().size(), 1);
        const QString first = QDir(folder).filePath(backups().first());
        QCOMPARE(finished.last().at(0).toString(), first);
        QCOMPARE(validateCatalogBackup(first), QString());
        QCOMPARE(catalogFileNames(first), QStringList{"red.png"});
        QVERIFY(!backend.backupSchedule().value("lastBackup").toString().isEmpty());
        // Not due again within the week.
        QCOMPARE(backUp(), QString("not due"));
        // A week later it is, and the older backup stays.
        auto settings = loadCatalogSettings(catalogSettingsPath());
        settings.lastBackups.insert(catalogKey(catalog), QDateTime::currentDateTimeUtc().addDays(-8));
        QCOMPARE(saveCatalogSettings(catalogSettingsPath(), settings), QString());
        QCOMPARE(backUp(), QString());
        QCOMPARE(backups().size(), 2);
        // Every exit: always due; still nothing removed.
        QCOMPARE(backend.setBackupSchedule("exit", folder, 0), QString("saved"));
        QCOMPARE(backUp(), QString());
        QCOMPARE(backUp(), QString());
        QCOMPARE(backups().size(), 4);
        QVERIFY(backups().contains(QFileInfo(first).fileName()));
        // A limit of 2 keeps the newest two after the next good backup.
        QCOMPARE(backend.setBackupSchedule("exit", folder, 2), QString("saved"));
        const QStringList before = backups();
        QCOMPARE(backUp(), QString());
        QCOMPARE(backups().size(), 2);
        QCOMPARE(backups().first(), before.last());
        QCOMPARE(fileState(QDir(folder).filePath("notes.txt")).bytes, QByteArray("keep me"));
        // A failed backup (the folder gone) reports it.
        QVERIFY(QDir(folder).removeRecursively());
        QVERIFY(backUp().contains("doesn't exist"));
        QVERIFY(backend.catalogTransferError().contains("scheduled catalog backup failed"));

        // A backup due when switching catalogs backs up the catalog being closed, after the new one opened.
        QVERIFY(QDir().mkpath(folder));
        QCOMPARE(backend.setBackupSchedule("exit", folder, 0), QString("saved"));
        QVERIFY(backend.createCatalogFile(QUrl::fromLocalFile(next)));
        QTRY_VERIFY(!backend.catalogTransfer() && backend.catalogPath() == next);
        QVERIFY2(backend.catalogTransferError().isEmpty(), qPrintable(backend.catalogTransferError()));
        QCOMPARE(backups().size(), 1);
        QCOMPARE(finished.last().at(0).toString(), QDir(folder).filePath(backups().first()));
        QCOMPARE(validateCatalogBackup(finished.last().at(0).toString()), QString());
        // Only the catalog that was open last is kept with a time; the closed one stays recent.
        const auto last = loadCatalogSettings(catalogSettingsPath()).lastBackups;
        QCOMPARE(last.size(), 1);
        QVERIFY(last.contains(catalog));

        // A catalog opened without the settings (a screenshot's or a test's own) is never backed up by them.
        Backend plain;
        plain.openCatalog(dir.filePath("plain.sqlite3"));
        QTRY_VERIFY(plain.catalogEnabled() && !plain.busy());
        QVERIFY(catalogSettled(plain));
        QVERIFY(!plain.catalogBackupDue());
        QVERIFY(!plain.backUpCatalogIfDue());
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
        // The undo history survives the restart (issue #16): the rotation is the step to undo.
        QVERIFY(reopened.canUndo() && !reopened.canRedo());
        reopened.undo();
        QCOMPARE(reopened.dimensions(), QSize(12, 24));
        QVERIFY(reopened.canRedo());
        reopened.redo();
        QCOMPARE(reopened.preview(), expected);
        reopened.importPhotos({QUrl::fromLocalFile(second)});
        QCOMPARE(reopened.photos().size(), 2);
        reopened.select(0);
        QTRY_VERIFY(reopened.sourceReady());
        QCOMPARE(reopened.values()[Adjustments::Exposure].toInt(), 80);
        QTRY_VERIFY(!reopened.catalogSaving());
        QCOMPARE(hash(first), firstHash);
        QCOMPARE(hash(second), secondHash);
    }

    // Virtual copies (issue #16, schema v9): records sharing an original's file.
    void storesVirtualCopies() {
        QTemporaryDir dir;
        const auto catalog = dir.filePath("catalog.sqlite3");
        const auto load = [&catalog] {
            auto contents = loadCatalog(catalog);
            contents.lock.reset();
            return contents;
        };
        auto albums = load().albums;
        QVERIFY(!albums.isEmpty());
        const QString path = dir.filePath("p.png");
        Adjustments bright;
        bright.values[Adjustments::Exposure] = 80;
        CatalogPhoto original{"p", path, QSize(32, 20), bright, dir.path()};
        CatalogPhoto copy{"c", path, QSize(32, 20), {}, dir.path(), {3, 1, 2}};
        copy.copyOf = "p";
        copy.versionName = "Copy 1";
        copy.snapshots = QList<CatalogSnapshot>{{"s1", "Plain", Adjustments{}, "2026-12-12T10:00:00Z"}};
        copy.metadata = sampleMetadata();
        albums.append({"album", "Picks", {"c"}, CatalogAlbum::Manual});
        QString saved = saveCatalog(catalog, {original, copy}, "c", albums);
        QVERIFY2(saved.isEmpty(), qPrintable(saved));
        auto loaded = load();
        QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
        QCOMPARE(loaded.photos.size(), 2);
        QCOMPARE(loaded.photos[1].copyOf, QString("p"));
        QCOMPARE(loaded.photos[1].versionName, QString("Copy 1"));
        QCOMPARE(loaded.photos[1].path, path);
        QCOMPARE(loaded.photos[1].culling.rating, 3);
        QCOMPARE(loaded.albums.last().photoIds, QStringList{"c"});
        QVERIFY(loaded.photos[0].copyOf.isEmpty() && loaded.photos[0].versionName.isEmpty());
        QCOMPARE(loaded.photos[0].edits.values[Adjustments::Exposure], 80);
        QCOMPARE(loaded.photos[1].edits.values[Adjustments::Exposure], 0);

        // Only one original per file; a copy must name an original with its file and a valid name.
        CatalogPhoto twin{"t", path, QSize(32, 20), {}, dir.path()};
        QVERIFY(!saveCatalog(catalog, {twin}, "t").isEmpty());
        for (const auto &[copyOf, name, file] : {std::tuple<QString, QString, QString>{"p", "", path},
                                                  {"", "Copy 2", path}, {"missing", "Copy 2", path},
                                                  {"c", "Copy 2", path}, {"p", "Copy 2", dir.filePath("q.png")},
                                                  {"p", " ", path}}) {
            CatalogPhoto invalid{"x", file, QSize(32, 20), {}, dir.path()};
            invalid.copyOf = copyOf;
            invalid.versionName = name;
            QVERIFY2(!saveCatalog(catalog, {invalid}, "x").isEmpty(), qPrintable(copyOf + "|" + name + "|" + file));
        }
        QCOMPARE(load().photos.size(), 2);

        // A record the catalog's file can't hold refuses to load.
        QVERIFY(runSql(catalog, {"PRAGMA ignore_check_constraints = ON",
                                 "UPDATE photos SET path = 'elsewhere.png' WHERE id = 'c'"}).isEmpty());
        QVERIFY(!load().error.isEmpty());
        QVERIFY(runSql(catalog, {"PRAGMA ignore_check_constraints = ON",
                                 "UPDATE photos SET path = '" + path + "' WHERE id = 'c'"}).isEmpty());
        QVERIFY2(load().error.isEmpty(), qPrintable(load().error));

        // Removing a copy takes its history, snapshots, metadata, and album places, while its other
        // changes in the same save are dropped. (An original goes with its copies since issue #232; see
        // removesPhotosAndPutsThemBack.)
        auto removeCopy = copy;
        removeCopy.remove = true;
        removeCopy.edits.values[Adjustments::Exposure] = 40;
        saved = saveCatalog(catalog, {removeCopy}, "p", std::nullopt);
        QVERIFY2(saved.isEmpty(), qPrintable(saved));
        loaded = load();
        QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
        QCOMPARE(loaded.photos.size(), 1);
        QCOMPARE(loaded.photos[0].id, QString("p"));
        for (const QString table : {"photo_history", "snapshots", "photo_metadata", "photo_keywords", "album_members"})
            QCOMPARE(sqlValue(catalog, "SELECT count(*) FROM " + table + " WHERE photo_id = 'c'").toInt(), 0);
        // With the copy gone, the file can be a second original's no more than before.
        QVERIFY(!saveCatalog(catalog, {twin}, "t").isEmpty());
    }

    void batchPlacementMatchesSequentialImportOrders() {
        QTemporaryDir dir;
        const auto catalog = dir.filePath("catalog.sqlite3");
        QCOMPARE(loadCatalog(catalog).error, QString());
        const auto photo = [&](int number, int target = -1, bool remove = false) {
            const QString id = QString::number(number);
            CatalogPhoto record{id, dir.filePath(id + ".png"), QSize(32, 20), {}, dir.path()};
            if (target >= 0)
                record.placeBefore = QString::number(target);
            record.remove = remove;
            return record;
        };

        // Reference the old per-write suffix shift, including gaps left by deferred deletes.
        QHash<QString, qint64> orders;
        const auto check = [&](const QList<CatalogPhoto> &batch) {
            QSet<QString> removed;
            for (const auto &record : batch)
                if (record.remove)
                    removed.insert(record.id);
            for (const auto &record : batch) {
                if (removed.contains(record.id) || orders.contains(record.id))
                    continue;
                qint64 next = 1;
                if (orders.contains(record.placeBefore)) {
                    next = orders.value(record.placeBefore);
                    for (auto &order : orders)
                        if (order >= next)
                            ++order;
                } else if (!orders.isEmpty()) {
                    next = *std::max_element(orders.cbegin(), orders.cend()) + 1;
                }
                orders.insert(record.id, next);
            }
            for (const auto &id : removed)
                orders.remove(id);
            QCOMPARE(saveCatalog(catalog, batch, "2"), QString());
            QMap<qint64, QString> sorted;
            for (auto it = orders.cbegin(); it != orders.cend(); ++it)
                sorted.insert(it.value(), it.key());
            QStringList expected;
            for (auto it = sorted.cbegin(); it != sorted.cend(); ++it)
                expected << it.value() + "=" + QString::number(it.key());
            QCOMPARE(sqlValue(catalog, "SELECT group_concat(id || '=' || import_order) FROM "
                                       "(SELECT id, import_order FROM photos ORDER BY import_order)").toString(),
                     expected.join(','));
        };

        QList<CatalogPhoto> initial, removals, undo;
        for (int i = 0; i < 252; ++i) {
            initial << photo(i);
            if (i % 5 < 2) {
                removals << photo(i, -1, true);
                const int next = i - i % 5 + 2;
                undo << photo(i, next < 252 ? next : -1);
            }
        }
        QCOMPARE(sqlValue(catalog, "SELECT [unique] FROM pragma_index_list('photos') "
                                   "WHERE name = 'photos_import_order'").toInt(), 1);
        check(initial);
        check(removals);
        check(undo);

        // A path conflict after moving the suffix must roll back every move and insert.
        auto conflict = photo(501, 2);
        conflict.path = initial.first().path;
        QVERIFY(!saveCatalog(catalog, {photo(500, 0), conflict}, "2").isEmpty());
        check({});

        // Appended and inserted targets, duplicates, existing and missing ids, and a
        // target still visible during placement even though this save removes it.
        check({photo(300), photo(301, 300), photo(302, 301), photo(303, 999), photo(300, 2),
               photo(3, 2), photo(304, 4), photo(4, -1, true), photo(4, 300), photo(305, 303)});
        QRandomGenerator random(272);
        for (int round = 0; round < 12; ++round) {
            QList<CatalogPhoto> batch;
            for (int i = 0; i < 80; ++i) {
                const int id = random.bounded(400) + 3;
                const int target = random.bounded(5) ? random.bounded(420) : -1;
                batch << photo(id, target, random.bounded(5) == 0);
            }
            check(batch);
        }

        // SQLite promotes MAX + 1 to REAL at the signed integer limit.
        QCOMPARE(runSql(catalog, {"UPDATE photos SET import_order = 9223372036854775807 WHERE id = '2'"}), QString());
        QCOMPARE(saveCatalog(catalog, {photo(600, 999)}, "2"), QString());
        QCOMPARE(sqlValue(catalog, "SELECT typeof(import_order) FROM photos WHERE id = '600'").toString(),
                 QString("real"));
    }

    void undoMatchesSequentialRestorePlaces() {
        OrderScene scene;
        Backend backend;
        scene.prepare(backend);
        QVERIFY(!QTest::currentTestFailed());

        // Import after both drags so e has no saved place in either order.
        const auto extra = scene.folder + "/e.jpg";
        QCOMPARE(OrderScene::write(extra), QString());
        QVERIFY(backend.importPhotos({QUrl::fromLocalFile(extra)}));
        QTRY_VERIFY(backend.photos().size() == 5 && !backend.busy());
        QVERIFY(OrderScene::settle(backend));
        // Read the stored places directly while the backend owns the catalog.
        const auto stored = [&](int list) {
            const auto query = QString("SELECT group_concat(substr(path, -5)) FROM "
                                       "(SELECT path FROM photo_order JOIN photos ON photos.id = photo_id "
                                       "WHERE list = %1 ORDER BY position)").arg(list);
            return sqlValue(scene.catalog, query).toString().split(',', Qt::SkipEmptyParts);
        };
        const auto library = stored(0);
        const auto folder = stored(1);
        QCOMPARE(library, QStringList({"d.jpg", "c.jpg", "b.jpg", "a.jpg"}));
        QCOMPARE(folder, QStringList({"b.jpg", "d.jpg", "a.jpg", "c.jpg"}));

        const QStringList removed{"b.jpg", "c.jpg", "e.jpg"};
        QCOMPARE(backend.removePhotos(scene.keys(backend, removed)), QString());
        QVERIFY(OrderScene::settle(backend));
        const auto a = OrderScene::key(backend, scene.paths.first());
        QCOMPARE(backend.moveLibraryPhoto(a, 0), QString());
        backend.libraryModel()->setFolder(scene.folder);
        QCOMPARE(backend.moveLibraryPhoto(a, 0), QString());
        QVERIFY(OrderScene::settle(backend));
        const QStringList dragged{"a.jpg", "d.jpg"};
        QCOMPARE(stored(0), dragged);
        QCOMPARE(stored(1), dragged);

        // Old restorePlaces, using the unique file names as ids.
        const auto restore = [&](QStringList list, const QStringList &before) {
            for (qsizetype place = 0; place < before.size(); ++place) {
                const auto &id = before[place];
                if (!removed.contains(id) || list.contains(id))
                    continue;
                qsizetype at = 0;
                for (qsizetype previous = place - 1; previous >= 0; --previous) {
                    if (const auto index = list.indexOf(before[previous]); index >= 0) {
                        at = index + 1;
                        break;
                    }
                }
                list.insert(at, id);
            }
            return list;
        };
        QCOMPARE(backend.undoFileOperation(), QString());
        QVERIFY(OrderScene::settle(backend));
        QCOMPARE(stored(0), restore(dragged, library));
        QCOMPARE(stored(1), restore(dragged, folder));
        // b and c shift d twice, then e appends after d.
        QCOMPARE(sqlValue(scene.catalog, "SELECT group_concat(import_order) FROM "
                                         "(SELECT import_order FROM photos ORDER BY path)").toString(),
                 QString("1,4,5,6,7"));
    }

    void undoRunAfterDraggingSurvivors() {
        OrderScene scene;
        Backend backend;
        scene.prepare(backend);
        QVERIFY(!QTest::currentTestFailed());
        QCOMPARE(backend.removePhotos(scene.keys(backend, {"b.jpg", "c.jpg"})), QString());
        QVERIFY(OrderScene::settle(backend));
        const auto a = OrderScene::key(backend, scene.paths.first());
        QCOMPARE(backend.moveLibraryPhoto(a, 0), QString());
        backend.libraryModel()->setFolder(scene.folder);
        QCOMPARE(backend.moveLibraryPhoto(a, 0), QString());
        QVERIFY(OrderScene::settle(backend));
        QCOMPARE(backend.undoFileOperation(), QString());
        QVERIFY(OrderScene::settle(backend));
        scene.check(backend, {"a.jpg", "d.jpg", "c.jpg", "b.jpg"}, {"b.jpg", "a.jpg", "c.jpg", "d.jpg"},
                    {"c.jpg", "a.jpg", "d.jpg", "b.jpg"});
        // b and c both take d's current position in turn. The gap after a stays.
        QCOMPARE(sqlValue(scene.catalog, "SELECT group_concat(import_order) FROM "
                                         "(SELECT import_order FROM photos ORDER BY path)").toString(),
                 QString("1,4,5,6"));
    }

    // Issue #232: removing an original takes its virtual copies and everything keyed to them and leaves
    // other photos alone; a photo saved again with placeBefore goes back to its place in library order.
    void removesPhotosAndPutsThemBack() {
        QTemporaryDir dir;
        const auto catalog = dir.filePath("catalog.sqlite3");
        const auto load = [&catalog] {
            auto contents = loadCatalog(catalog);
            contents.lock.reset();
            return contents;
        };
        auto albums = load().albums;
        Adjustments bright, dark;
        bright.values[Adjustments::Exposure] = 80;
        dark.values[Adjustments::Exposure] = -30;
        CatalogPhoto first{"a", dir.filePath("a.png"), QSize(32, 20), bright, dir.path(), {4, 1, 2}};
        first.history = CatalogHistory{{Adjustments{}, bright}, 1};
        first.snapshots = QList<CatalogSnapshot>{{"s1", "Plain", Adjustments{}, "2026-12-12T10:00:00Z"}};
        first.metadata = sampleMetadata();
        SourceMetadataRecord source;
        source.readOk = true;
        source.make = "Maker";
        first.source = source;
        CatalogPhoto copy{"a2", first.path, QSize(32, 20), dark, dir.path()};
        copy.copyOf = "a";
        copy.versionName = "Copy 1";
        copy.snapshots = QList<CatalogSnapshot>{{"s2", "Dark", dark, "2026-12-12T11:00:00Z"}};
        CatalogPhoto second{"b", dir.filePath("b.png"), QSize(32, 20), dark, dir.path(), {2, 0, 0}};
        CatalogPhoto third{"c", dir.filePath("c.png"), QSize(32, 20), {}, dir.path()};
        albums.append({"album", "Picks", {"b", "a", "a2"}, CatalogAlbum::Manual});
        albums.append({"stack", "a.png", {"a", "b"}, CatalogAlbum::Stack});
        QString saved = saveCatalog(catalog, {first, copy, second, third}, "a", albums);
        QVERIFY2(saved.isEmpty(), qPrintable(saved));
        const auto before = load();
        QVERIFY2(before.error.isEmpty(), qPrintable(before.error));
        const auto ids = [](const CatalogContents &contents) {
            QStringList result;
            for (const auto &photo : contents.photos)
                result.append(photo.id);
            return result;
        };
        QCOMPARE(ids(before), (QStringList{"a", "a2", "b", "c"}));

        // The original goes with its copy, its history, snapshots, metadata, source cache, and album and
        // stack places, through the catalog's own references (no albums are written here); the other
        // photos keep everything.
        auto removal = first;
        removal.remove = true;
        removal.history.reset();
        removal.edits.values[Adjustments::Exposure] = 10;
        saved = saveCatalog(catalog, {removal}, "b");
        QVERIFY2(saved.isEmpty(), qPrintable(saved));
        auto loaded = load();
        QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
        QCOMPARE(ids(loaded), (QStringList{"b", "c"}));
        QVERIFY(loaded.photos[0].edits == dark);
        QCOMPARE(loaded.photos[0].culling.rating, 2);
        for (const QString table : {"photo_history", "snapshots", "photo_metadata", "photo_keywords", "source_metadata",
                                    "album_members"})
            QCOMPARE(sqlValue(catalog, "SELECT count(*) FROM " + table + " WHERE photo_id IN ('a', 'a2')").toInt(), 0);
        const auto picks = std::find_if(loaded.albums.cbegin(), loaded.albums.cend(),
                                        [](const CatalogAlbum &album) { return album.id == "album"; });
        QVERIFY(picks != loaded.albums.cend());
        QCOMPARE(picks->photoIds, QStringList{"b"});
        // The stack, left with one photo, is dropped.
        QVERIFY(std::none_of(loaded.albums.cbegin(), loaded.albums.cend(),
                             [](const CatalogAlbum &album) { return album.kind == CatalogAlbum::Stack; }));

        // Putting them back in library order, the original before the copy naming it: each goes before
        // the next photo that stayed, so after the one put back before it, with its id, edits, history,
        // snapshots, metadata, source cache, culling, and album and stack places.
        auto restoredCopy = copy;
        restoredCopy.placeBefore = "b";
        auto restored = first;
        restored.placeBefore = "b";
        saved = saveCatalog(catalog, {restored, restoredCopy}, "a", albums);
        QVERIFY2(saved.isEmpty(), qPrintable(saved));
        loaded = load();
        QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
        QCOMPARE(ids(loaded), (QStringList{"a", "a2", "b", "c"}));
        for (int index = 0; index < 4; ++index) {
            const auto &photo = loaded.photos[index];
            const auto &was = before.photos[index];
            QCOMPARE(photo.path, was.path);
            QVERIFY(photo.edits == was.edits);
            QVERIFY(photo.history == was.history);
            QVERIFY(photo.snapshots == was.snapshots);
            QVERIFY(photo.metadata == was.metadata);
            QVERIFY(photo.source == was.source);
            QCOMPARE(photo.culling.rating, was.culling.rating);
            QCOMPARE(photo.copyOf, was.copyOf);
            QCOMPARE(photo.versionName, was.versionName);
        }
        QCOMPARE(loaded.albums.size(), before.albums.size());
        for (int index = 0; index < loaded.albums.size(); ++index)
            QCOMPARE(loaded.albums[index].photoIds, before.albums[index].photoIds);

        // A photo already saved keeps its place, and one placed before a photo that isn't there goes last.
        auto again = second;
        again.placeBefore = "a";
        CatalogPhoto fourth{"d", dir.filePath("d.png"), QSize(32, 20), {}, dir.path()};
        fourth.placeBefore = "gone";
        saved = saveCatalog(catalog, {again, fourth}, "a");
        QVERIFY2(saved.isEmpty(), qPrintable(saved));
        QCOMPARE(ids(load()), (QStringList{"a", "a2", "b", "c", "d"}));
    }

    // Issue #232: a folder renamed or moved on disk moves every photo recorded in it, and only those.
    void movesFolderPaths() {
        QTemporaryDir dir;
        const auto catalog = dir.filePath("catalog.sqlite3");
        const auto load = [&catalog] {
            auto contents = loadCatalog(catalog);
            contents.lock.reset();
            return contents;
        };
        QVERIFY(load().error.isEmpty());
        const QString root = dir.path();
        CatalogPhoto inside{"x", root + "/trip/x.png", QSize(32, 20), {}, ""};
        CatalogPhoto nested{"y", root + "/trip/sub/y.png", QSize(32, 20), {}, ""};
        CatalogPhoto nestedCopy{"y2", nested.path, QSize(32, 20), {}, ""};
        nestedCopy.copyOf = "y";
        nestedCopy.versionName = "Copy 1";
        // A folder whose name only starts the same is another folder.
        CatalogPhoto sibling{"z", root + "/trip2/z.png", QSize(32, 20), {}, ""};
        CatalogPhoto taken{"t", root + "/taken/x.png", QSize(32, 20), {}, ""};
        CatalogPhoto emoji{"e", root + "/😀 trip/e.png", QSize(32, 20), {}, ""};
        QString saved = saveCatalog(catalog, {inside, nested, nestedCopy, sibling, taken, emoji}, "x");
        QVERIFY2(saved.isEmpty(), qPrintable(saved));
        const auto pathOf = [&](const QString &id) {
            for (const auto &photo : load().photos)
                if (photo.id == id)
                    return photo.path;
            return QString();
        };

        int moved = -1;
        saved = moveCatalogFolder(catalog, root + "/trip", root + "/2024/trip", &moved);
        QVERIFY2(saved.isEmpty(), qPrintable(saved));
        QCOMPARE(moved, 3);
        QCOMPARE(pathOf("x"), root + "/2024/trip/x.png");
        QCOMPARE(pathOf("y"), root + "/2024/trip/sub/y.png");
        QCOMPARE(pathOf("y2"), root + "/2024/trip/sub/y.png");
        QCOMPARE(pathOf("z"), root + "/trip2/z.png");
        // The folder column, empty for these photos, is set from each new path.
        QCOMPARE(sqlValue(catalog, "SELECT folder FROM photos WHERE id = 'y'").toString(), root + "/2024/trip/sub");
        QCOMPARE(sqlValue(catalog, "SELECT folder FROM photos WHERE id = 'z'").toString(), QString());

        // A move that would give an original another original's path is refused and changes nothing.
        QVERIFY(!moveCatalogFolder(catalog, root + "/2024/trip", root + "/taken").isEmpty());
        QCOMPARE(pathOf("x"), root + "/2024/trip/x.png");
        QCOMPARE(pathOf("t"), root + "/taken/x.png");

        // Names beyond the Basic Multilingual Plane compare as whole characters.
        saved = moveCatalogFolder(catalog, root + "/😀 trip", root + "/🎉 trip", &moved);
        QVERIFY2(saved.isEmpty(), qPrintable(saved));
        QCOMPARE(moved, 1);
        QCOMPARE(pathOf("e"), root + "/🎉 trip/e.png");

        // Paths must be absolute folders, without a trailing separator, and differ.
        QVERIFY(!moveCatalogFolder(catalog, "trip", root + "/elsewhere").isEmpty());
        QVERIFY(!moveCatalogFolder(catalog, root + "/2024/trip/", root + "/elsewhere").isEmpty());
        QVERIFY(!moveCatalogFolder(catalog, root + "/2024/trip", root + "/2024/trip").isEmpty());
        QCOMPARE(pathOf("x"), root + "/2024/trip/x.png");
        QVERIFY(load().error.isEmpty());
    }

    void storesHistoryAndSnapshots() {
        QTemporaryDir dir;
        const auto catalog = dir.filePath("catalog.sqlite3");
        // Each load releases the catalog's lock at once, so the next can take it.
        const auto load = [&catalog] {
            auto contents = loadCatalog(catalog);
            contents.lock.reset();
            return contents;
        };
        QVERIFY(load().error.isEmpty());
        Adjustments bright;
        bright.values[Adjustments::Exposure] = 80;
        Adjustments cropped = bright;
        cropped.crop = QRect(2, 2, 20, 10);
        CatalogPhoto photo{"p", dir.filePath("p.png"), QSize(32, 20), cropped, dir.path()};
        photo.history = CatalogHistory{{Adjustments{}, bright, cropped}, 2};
        photo.snapshots = QList<CatalogSnapshot>{{"s1", "Bright", bright, "2026-12-12T10:00:00Z"},
                                                 {"s2", "Plain", Adjustments{}, "2026-12-12T10:01:00Z"}};
        CatalogPhoto other{"o", dir.filePath("o.png"), QSize(10, 10), {}, dir.path()};
        const QString saved = saveCatalog(catalog, {photo, other}, "p");
        QVERIFY2(saved.isEmpty(), qPrintable(saved));

        auto loaded = load();
        QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
        QCOMPARE(loaded.photos.size(), 2);
        QCOMPARE(loaded.photos[0].history, photo.history);
        QCOMPARE(loaded.photos[0].snapshots, photo.snapshots);
        // A photo saved without history or snapshots has its edits alone, and none.
        QVERIFY(!loaded.photos[1].history && loaded.photos[1].snapshots->isEmpty());

        // nullopt leaves the stored history and snapshots as they were.
        CatalogPhoto edited = photo;
        edited.history.reset();
        edited.snapshots.reset();
        edited.culling.rating = 3;
        QVERIFY(saveCatalog(catalog, {edited}, "p").isEmpty());
        loaded = load();
        QCOMPARE(loaded.photos[0].history, photo.history);
        QCOMPARE(loaded.photos[0].snapshots, photo.snapshots);

        // A value replaces them; an undone step is still stored, with the step it's at.
        edited = photo;
        edited.edits = bright;
        edited.history = CatalogHistory{{Adjustments{}, bright, cropped}, 1};
        edited.snapshots = QList<CatalogSnapshot>{photo.snapshots->at(1)};
        QVERIFY(saveCatalog(catalog, {edited}, "p").isEmpty());
        loaded = load();
        QCOMPARE(loaded.photos[0].edits, bright);
        QCOMPARE(loaded.photos[0].history, edited.history);
        QCOMPARE(loaded.photos[0].snapshots, edited.snapshots);

        // Saves that would store a broken history or snapshots are refused, writing nothing.
        const auto refused = [&](CatalogPhoto bad) {
            const QString error = saveCatalog(catalog, {bad}, "p");
            return !error.isEmpty() && load().photos[0].history == edited.history;
        };
        CatalogPhoto bad = edited;
        bad.history->step = 2; // the current step must be the edits
        QVERIFY(refused(bad));
        bad = edited;
        bad.history->step = 3;
        QVERIFY(refused(bad));
        bad = edited;
        bad.history->steps.clear();
        QVERIFY(refused(bad));
        bad = edited;
        bad.history = CatalogHistory{QList<Adjustments>(CatalogHistory::maximumSteps + 1, bright), 0};
        QVERIFY(refused(bad));
        for (const QString &name : {QString(), QString("  "), QString(65, 'x'), QString("a\tb")}) {
            bad = edited;
            (*bad.snapshots)[0].name = name;
            QVERIFY2(refused(bad), qPrintable(name));
        }
        bad = edited;
        bad.snapshots->append(bad.snapshots->at(0)); // the same id twice
        QVERIFY(refused(bad));
        // Exactly the bound is accepted.
        CatalogPhoto full = edited;
        full.history = CatalogHistory{QList<Adjustments>(CatalogHistory::maximumSteps, bright), 99};
        QVERIFY(saveCatalog(catalog, {full}, "p").isEmpty());
        QCOMPARE(load().photos[0].history->steps.size(), CatalogHistory::maximumSteps);
        QVERIFY(saveCatalog(catalog, {edited}, "p").isEmpty());

        // Stored history that disagrees with the edits, or has a gap, is ignored: the edits win.
        QVERIFY(runSql(catalog, {"UPDATE photos SET history_step = 2 WHERE id = 'p'"}).isEmpty());
        loaded = load();
        QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
        QVERIFY(!loaded.photos[0].history);
        QCOMPARE(loaded.photos[0].edits, bright);
        QVERIFY(runSql(catalog, {"UPDATE photos SET history_step = 1 WHERE id = 'p'",
                                 "DELETE FROM photo_history WHERE photo_id = 'p' AND position = 0"}).isEmpty());
        loaded = load();
        QVERIFY(loaded.error.isEmpty() && !loaded.photos[0].history);
        QVERIFY(runSql(catalog, {"INSERT INTO photo_history VALUES ('p', 0, 'not json')"}).isEmpty());
        loaded = load();
        QVERIFY(loaded.error.isEmpty() && !loaded.photos[0].history);
        // A snapshot that can't be read makes the catalog invalid, like any record.
        QVERIFY(runSql(catalog, {"UPDATE snapshots SET recipe = 'not json'"}).isEmpty());
        QCOMPARE(load().error, QString("The catalog contains an invalid snapshot."));
        QVERIFY(runSql(catalog, {"UPDATE snapshots SET recipe = '{}'"}).isEmpty());
        QVERIFY(load().error.isEmpty());

        // Removing a photo removes its history and snapshots.
        QVERIFY(runSql(catalog, {"DELETE FROM photos WHERE id = 'p'"}).isEmpty());
        QCOMPARE(sqlValue(catalog, "SELECT count(*) FROM photo_history").toInt(), 0);
        QCOMPARE(sqlValue(catalog, "SELECT count(*) FROM snapshots").toInt(), 0);
    }

    void storesWhetherAPngsExifOrientationApplies() {
        QTemporaryDir dir;
        const auto catalog = dir.filePath("catalog.sqlite3");
        CatalogPhoto oriented{"oriented", dir.filePath("oriented.png"), QSize(24, 40), {}, dir.path()};
        oriented.pngExifOrientation = true;
        oriented.edits.crop = QRect(0, 0, 20, 30);
        const CatalogPhoto legacy{"legacy", dir.filePath("legacy.png"), QSize(40, 24), {}, dir.path()};
        // Loading a missing catalog creates it.
        QVERIFY(loadCatalog(catalog).error.isEmpty());
        const auto saved = saveCatalog(catalog, {oriented, legacy}, "oriented");
        QVERIFY2(saved.isEmpty(), qPrintable(saved));
        auto loaded = loadCatalog(catalog);
        QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
        QCOMPARE(loaded.photos.size(), 2);
        QVERIFY(loaded.photos[0].pngExifOrientation);
        QCOMPARE(loaded.photos[0].edits.crop, QRect(0, 0, 20, 30));
        QVERIFY(!loaded.photos[1].pngExifOrientation);
        // The flag lives in the recipe; a photo without it has no such key, as catalogs before.
        QVERIFY(sqlValue(catalog, "SELECT recipe FROM photos WHERE id = 'oriented'").toString()
                    .contains("\"pngExifOrientation\":true"));
        QVERIFY(!sqlValue(catalog, "SELECT recipe FROM photos WHERE id = 'legacy'").toString()
                     .contains("pngExifOrientation"));
        // Anything but a boolean is an invalid record. (The loaded catalog's lock goes first, so the
        // refusal is for the record, not because the catalog is open.)
        loaded.lock.reset();
        QVERIFY(runSql(catalog, {"UPDATE photos SET recipe = '{\"rotation\":0,\"pngExifOrientation\":1}' "
                                 "WHERE id = 'legacy'"}).isEmpty());
        QCOMPARE(loadCatalog(catalog).error, QString("The catalog contains an invalid photo record."));
    }

    // Issue #13: point curves are stored only when they bend, an older recipe reads as straight, and
    // an invalid curve is an invalid record.
    void storesPointCurves() {
        QTemporaryDir dir;
        const auto catalog = dir.filePath("catalog.sqlite3");
        CatalogPhoto curved{"curved", dir.filePath("curved.png"), QSize(24, 40), {}, dir.path()};
        curved.edits.curves[Adjustments::RgbCurve] = {{0, 10}, {128, 150}, {255, 240}};
        curved.edits.curves[Adjustments::BlueCurve] = {{0, 0}, {64, 80}, {255, 255}};
        // A curve still on the diagonal bends nothing and isn't stored.
        curved.edits.curves[Adjustments::GreenCurve] = {{0, 0}, {100, 100}, {255, 255}};
        const CatalogPhoto plain{"plain", dir.filePath("plain.png"), QSize(40, 24), {}, dir.path()};
        QVERIFY(loadCatalog(catalog).error.isEmpty());
        QVERIFY(saveCatalog(catalog, {curved, plain}, "curved").isEmpty());
        auto loaded = loadCatalog(catalog);
        QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
        QCOMPARE(loaded.photos[0].edits.curves[Adjustments::RgbCurve], curved.edits.curves[Adjustments::RgbCurve]);
        QCOMPARE(loaded.photos[0].edits.curves[Adjustments::BlueCurve], curved.edits.curves[Adjustments::BlueCurve]);
        QVERIFY(loaded.photos[0].edits.curves[Adjustments::GreenCurve].empty());
        QVERIFY(loaded.photos[0].edits.curves[Adjustments::RedCurve].empty());
        const QString recipe = sqlValue(catalog, "SELECT recipe FROM photos WHERE id = 'curved'").toString();
        QVERIFY2(recipe.contains("\"curves\":{\"blue\":[[0,0],[64,80],[255,255]],\"rgb\":[[0,10],[128,150],[255,240]]}"),
                 qPrintable(recipe));
        // Without curves, no key: the recipe is what it was before curves.
        QVERIFY(!sqlValue(catalog, "SELECT recipe FROM photos WHERE id = 'plain'").toString().contains("curves"));
        for (const auto &curve : loaded.photos[1].edits.curves)
            QVERIFY(curve.empty());
        // Invalid curves make an invalid record.
        loaded.lock.reset();
        for (const char *bad : {"\"curves\":[]", "\"curves\":null", "\"curves\":{\"rgb\":[[0,0],[1.5,9]]}",
                                "\"curves\":{\"rgb\":[[0,0],[1e300,9]]}",
                                "\"curves\":{\"rgb\":[[0,0],[1,1],[2,2],[3,3],[4,4],[5,5],[6,6],[7,7],[8,8],[9,9],"
                                "[10,10],[11,11],[12,12],[13,13],[14,14],[15,15],[16,16]]}", "\"curves\":{\"rgb\":[]}", "\"curves\":{\"rgb\":[[0,0]]}",
                                "\"curves\":{\"rgb\":[[10,0],[5,9]]}", "\"curves\":{\"red\":[[0,0],[256,9]]}",
                                "\"curves\":{\"red\":[[0,0],[255,\"9\"]]}", "\"curves\":{\"red\":[[0,0,1],[255,9]]}"}) {
            QVERIFY(runSql(catalog, {QString("UPDATE photos SET recipe = '{\"rotation\":0,%1}' WHERE id = 'plain'")
                                         .arg(QLatin1String(bad))}).isEmpty());
            QVERIFY2(loadCatalog(catalog).error == QString("The catalog contains an invalid photo record."), bad);
        }
        // A straight curve someone stored reads as the identity.
        QVERIFY(runSql(catalog, {"UPDATE photos SET recipe = '{\"rotation\":0,\"curves\":{\"red\":[[0,0],[9,9],[255,255]]}}' "
                                 "WHERE id = 'plain'"}).isEmpty());
        {
            const auto straight = loadCatalog(catalog);
            QVERIFY2(straight.error.isEmpty(), qPrintable(straight.error));
            QVERIFY(straight.photos[1].edits.curves[Adjustments::RedCurve].empty());
        }
        // An unknown channel is ignored, like an unknown key.
        QVERIFY(runSql(catalog, {"UPDATE photos SET recipe = '{\"rotation\":0,\"curves\":{\"luma\":[[0,0]]}}' "
                                 "WHERE id = 'plain'"}).isEmpty());
        const QString error = loadCatalog(catalog).error;
        QVERIFY2(error.isEmpty(), qPrintable(error));
    }

    // Issue #14: Vibrance and the color mixer are stored under their keys, and a recipe from before
    // them reads them as 0.
    void storesTheColorMixer() {
        QTemporaryDir dir;
        const auto catalog = dir.filePath("catalog.sqlite3");
        CatalogPhoto mixed{"mixed", dir.filePath("mixed.png"), QSize(24, 40), {}, dir.path()};
        mixed.edits.values[Adjustments::Vibrance] = 35;
        mixed.edits.values[Adjustments::RedHue] = -20;
        mixed.edits.values[Adjustments::AquaSaturation] = 60;
        mixed.edits.values[Adjustments::MagentaLuminance] = -100;
        QVERIFY(loadCatalog(catalog).error.isEmpty());
        QVERIFY(saveCatalog(catalog, {mixed}, "mixed").isEmpty());
        {
            const auto loaded = loadCatalog(catalog);
            QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
            QCOMPARE(loaded.photos[0].edits.values, mixed.edits.values);
        }
        const QString recipe = sqlValue(catalog, "SELECT recipe FROM photos").toString();
        for (const char *stored : {"\"vibrance\":35", "\"redHue\":-20", "\"aquaSaturation\":60", "\"magentaLuminance\":-100"})
            QVERIFY2(recipe.contains(QLatin1String(stored)), qPrintable(recipe));
        QVERIFY(runSql(catalog, {"UPDATE photos SET recipe = '{\"rotation\":0,\"saturation\":20}'"}).isEmpty());
        {
            const auto loaded = loadCatalog(catalog);
            QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
            Adjustments expected;
            expected.values[Adjustments::Saturation] = 20;
            QCOMPARE(loaded.photos[0].edits.values, expected.values);
        }
        // Out of range is an invalid record, as for every control.
        QVERIFY(runSql(catalog, {"UPDATE photos SET recipe = '{\"rotation\":0,\"greenHue\":101}'"}).isEmpty());
        QCOMPARE(loadCatalog(catalog).error, QString("The catalog contains an invalid photo record."));
    }

    // Issue #21: Glow's style, spread, and warmth are stored under their keys, a recipe from before them
    // reads them as 0 (Glow as it was), and one out of range is an invalid record.
    void storesGlowStyles() {
        QTemporaryDir dir;
        const auto catalog = dir.filePath("catalog.sqlite3");
        CatalogPhoto styled{"styled", dir.filePath("styled.png"), QSize(24, 40), {}, dir.path()};
        styled.edits.values[Adjustments::Glow] = 45;
        styled.edits.values[Adjustments::GlowStyle] = Adjustments::GlowStyleHalation;
        styled.edits.values[Adjustments::GlowSpread] = -35;
        styled.edits.values[Adjustments::GlowWarmth] = 80;
        QVERIFY(loadCatalog(catalog).error.isEmpty());
        QVERIFY(saveCatalog(catalog, {styled}, "styled").isEmpty());
        {
            const auto loaded = loadCatalog(catalog);
            QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
            QCOMPARE(loaded.photos[0].edits.values, styled.edits.values);
        }
        const QString recipe = sqlValue(catalog, "SELECT recipe FROM photos").toString();
        for (const char *stored : {"\"glow\":45", "\"glowStyle\":2", "\"glowSpread\":-35", "\"glowWarmth\":80"})
            QVERIFY2(recipe.contains(QLatin1String(stored)), qPrintable(recipe));
        // At 0 they aren't stored, so a build from before them reads the recipe as it was written;
        // every other control still is, at 0 too.
        CatalogPhoto plain{"plain", dir.filePath("plain.png"), QSize(24, 40), {}, dir.path()};
        plain.edits.values[Adjustments::Glow] = 45;
        QVERIFY(saveCatalog(catalog, {styled, plain}, "plain").isEmpty());
        {
            const auto loaded = loadCatalog(catalog);
            QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
            QCOMPARE(loaded.photos[1].edits.values, plain.edits.values);
        }
        const auto plainRecipe = QJsonDocument::fromJson(
            sqlValue(catalog, "SELECT recipe FROM photos WHERE id = 'plain'").toString().toUtf8()).object();
        for (const char *key : {"glowStyle", "glowSpread", "glowWarmth"})
            QVERIFY2(!plainRecipe.contains(QLatin1String(key)), key);
        QCOMPARE(plainRecipe.value("glow").toInt(), 45);
        QVERIFY(plainRecipe.contains("grain") && plainRecipe.contains("sharpenAmount") && plainRecipe.contains("exposure"));
        QCOMPARE(catalogRecipe(plain.edits).contains("glowStyle"), false);
        QVERIFY(catalogRecipe(styled.edits).contains("\"glowStyle\":2"));
        QVERIFY(runSql(catalog, {"DELETE FROM photos WHERE id = 'plain'"}).isEmpty());
        QVERIFY(runSql(catalog, {"UPDATE photos SET recipe = '{\"rotation\":0,\"glow\":30}'"}).isEmpty());
        {
            const auto loaded = loadCatalog(catalog);
            QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
            Adjustments expected;
            expected.values[Adjustments::Glow] = 30;
            QCOMPARE(loaded.photos[0].edits.values, expected.values);
        }
        for (const char *bad : {"\"glowStyle\":4", "\"glowStyle\":-1", "\"glowSpread\":101", "\"glowWarmth\":-101"}) {
            QVERIFY(runSql(catalog, {QString("UPDATE photos SET recipe = '{\"rotation\":0,%1}'").arg(QLatin1String(bad))})
                        .isEmpty());
            QVERIFY2(loadCatalog(catalog).error == QString("The catalog contains an invalid photo record."), bad);
        }
    }

    // Issue #21 slice 2: Grain's size and roughness and Vignette's midpoint, roundness, and feather are
    // stored under their keys only when set, a recipe from before them reads them as 0, and one out of
    // range is an invalid record.
    void storesGrainAndVignetteRefinements() {
        QTemporaryDir dir;
        const auto catalog = dir.filePath("catalog.sqlite3");
        CatalogPhoto refined{"refined", dir.filePath("refined.png"), QSize(24, 40), {}, dir.path()};
        refined.edits.values[Adjustments::Grain] = 30;
        refined.edits.values[Adjustments::GrainSize] = 55;
        refined.edits.values[Adjustments::GrainRoughness] = -70;
        refined.edits.values[Adjustments::Vignette] = -40;
        refined.edits.values[Adjustments::VignetteMidpoint] = 25;
        refined.edits.values[Adjustments::VignetteRoundness] = -100;
        refined.edits.values[Adjustments::VignetteFeather] = 100;
        CatalogPhoto plain{"plain", dir.filePath("plain.png"), QSize(24, 40), {}, dir.path()};
        plain.edits.values[Adjustments::Grain] = 30;
        plain.edits.values[Adjustments::Vignette] = -40;
        QVERIFY(loadCatalog(catalog).error.isEmpty());
        QVERIFY(saveCatalog(catalog, {refined, plain}, "refined").isEmpty());
        {
            const auto loaded = loadCatalog(catalog);
            QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
            QCOMPARE(loaded.photos[0].edits.values, refined.edits.values);
            QCOMPARE(loaded.photos[1].edits.values, plain.edits.values);
        }
        const QString recipe = sqlValue(catalog, "SELECT recipe FROM photos WHERE id = 'refined'").toString();
        for (const char *stored : {"\"grainSize\":55", "\"grainRoughness\":-70", "\"vignetteMidpoint\":25",
                                   "\"vignetteRoundness\":-100", "\"vignetteFeather\":100"})
            QVERIFY2(recipe.contains(QLatin1String(stored)), qPrintable(recipe));
        // At 0 they aren't stored, so a build from before them reads the recipe as it was written.
        const auto plainRecipe = QJsonDocument::fromJson(
            sqlValue(catalog, "SELECT recipe FROM photos WHERE id = 'plain'").toString().toUtf8()).object();
        for (const char *key : {"grainSize", "grainRoughness", "vignetteMidpoint", "vignetteRoundness", "vignetteFeather"})
            QVERIFY2(!plainRecipe.contains(QLatin1String(key)) && !catalogRecipe(plain.edits).contains(key), key);
        QCOMPARE(plainRecipe.value("grain").toInt(), 30);
        QCOMPARE(plainRecipe.value("vignette").toInt(), -40);
        QVERIFY(runSql(catalog, {"DELETE FROM photos WHERE id = 'plain'"}).isEmpty());
        QVERIFY(runSql(catalog, {"UPDATE photos SET recipe = '{\"rotation\":0,\"grain\":20,\"vignette\":15}'"}).isEmpty());
        {
            const auto loaded = loadCatalog(catalog);
            QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
            Adjustments expected;
            expected.values[Adjustments::Grain] = 20;
            expected.values[Adjustments::Vignette] = 15;
            QCOMPARE(loaded.photos[0].edits.values, expected.values);
        }
        for (const char *bad : {"\"grainSize\":101", "\"grainRoughness\":-101", "\"vignetteMidpoint\":-101",
                                "\"vignetteRoundness\":101", "\"vignetteFeather\":200"}) {
            QVERIFY(runSql(catalog, {QString("UPDATE photos SET recipe = '{\"rotation\":0,%1}'").arg(QLatin1String(bad))})
                        .isEmpty());
            QVERIFY2(loadCatalog(catalog).error == QString("The catalog contains an invalid photo record."), bad);
        }
    }

    // Issue #237: Calibration's seven controls are stored under their keys only when set, with no
    // version guard and no schema change; a recipe from before them reads them as 0, one without them
    // is byte for byte what it was, and one out of range is an invalid record.
    void storesCalibration() {
        QTemporaryDir dir;
        const auto catalog = dir.filePath("catalog.sqlite3");
        CatalogPhoto calibrated{"calibrated", dir.filePath("calibrated.png"), QSize(24, 40), {}, dir.path()};
        calibrated.edits.values[Adjustments::Exposure] = 25;
        calibrated.edits.values[Adjustments::ShadowTint] = -35;
        calibrated.edits.values[Adjustments::RedPrimaryHue] = 40;
        calibrated.edits.values[Adjustments::RedPrimarySaturation] = -100;
        calibrated.edits.values[Adjustments::GreenPrimaryHue] = 100;
        calibrated.edits.values[Adjustments::GreenPrimarySaturation] = 15;
        calibrated.edits.values[Adjustments::BluePrimaryHue] = -60;
        calibrated.edits.values[Adjustments::BluePrimarySaturation] = 80;
        CatalogPhoto plain{"plain", dir.filePath("plain.png"), QSize(24, 40), {}, dir.path()};
        plain.edits.values[Adjustments::Exposure] = 25;
        QVERIFY(loadCatalog(catalog).error.isEmpty());
        QVERIFY(saveCatalog(catalog, {calibrated, plain}, "calibrated").isEmpty());
        {
            const auto loaded = loadCatalog(catalog);
            QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
            QCOMPARE(loaded.photos[0].edits.values, calibrated.edits.values);
            QCOMPARE(loaded.photos[1].edits.values, plain.edits.values);
        }
        const QString recipe = sqlValue(catalog, "SELECT recipe FROM photos WHERE id = 'calibrated'").toString();
        for (const char *stored : {"\"shadowTint\":-35", "\"redPrimaryHue\":40", "\"redPrimarySaturation\":-100",
                                   "\"greenPrimaryHue\":100", "\"greenPrimarySaturation\":15",
                                   "\"bluePrimaryHue\":-60", "\"bluePrimarySaturation\":80"})
            QVERIFY2(recipe.contains(QLatin1String(stored)), qPrintable(recipe));
        // At 0 they aren't stored: the recipe is what a build from before them writes, and the keys are
        // all a calibration adds to it.
        const char *keys[] = {"shadowTint", "redPrimaryHue", "redPrimarySaturation", "greenPrimaryHue",
                              "greenPrimarySaturation", "bluePrimaryHue", "bluePrimarySaturation"};
        const QString plainText = sqlValue(catalog, "SELECT recipe FROM photos WHERE id = 'plain'").toString();
        QCOMPARE(plainText, catalogRecipe(plain.edits));
        for (const char *key : keys)
            QVERIFY2(!plainText.contains(QLatin1String(key)), key);
        auto withoutCalibration = QJsonDocument::fromJson(recipe.toUtf8()).object();
        for (const char *key : keys)
            withoutCalibration.remove(QLatin1String(key));
        QCOMPARE(withoutCalibration, QJsonDocument::fromJson(plainText.toUtf8()).object());
        // An older recipe without the keys reads them as 0.
        QVERIFY(runSql(catalog, {"DELETE FROM photos WHERE id = 'plain'"}).isEmpty());
        QVERIFY(runSql(catalog, {"UPDATE photos SET recipe = '{\"rotation\":0,\"exposure\":25,\"redHue\":10}'"}).isEmpty());
        {
            const auto loaded = loadCatalog(catalog);
            QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
            Adjustments expected;
            expected.values[Adjustments::Exposure] = 25;
            expected.values[Adjustments::RedHue] = 10;
            QCOMPARE(loaded.photos[0].edits.values, expected.values);
            for (int control = firstCalibrationControl(); control < Adjustments::Count; ++control)
                QCOMPARE(loaded.photos[0].edits.values[control], 0);
        }
        for (const char *bad : {"\"shadowTint\":101", "\"redPrimaryHue\":-101", "\"greenPrimarySaturation\":200",
                                "\"bluePrimaryHue\":\"10\""}) {
            QVERIFY(runSql(catalog, {QString("UPDATE photos SET recipe = '{\"rotation\":0,%1}'").arg(QLatin1String(bad))})
                        .isEmpty());
            QVERIFY2(loadCatalog(catalog).error == QString("The catalog contains an invalid photo record."), bad);
        }
    }

    // Issue #15: copy and paste choose between the recipe's fields, so every key a full recipe stores
    // is a field, in exactly one of the paste dialog's groups.
    void pasteFieldsCoverTheRecipe() {
        QTemporaryDir dir;
        const auto catalog = dir.filePath("catalog.sqlite3");
        CatalogPhoto full{"full", dir.filePath("full.png"), QSize(40, 24), {}, dir.path()};
        full.edits.values[Adjustments::Exposure] = 10;
        // Issue #21's refinements of Glow, Grain, and Vignette are stored only when set.
        for (int control = Adjustments::GlowStyle; control < firstDetailControl(); ++control)
            full.edits.values[control] = 1;
        // So is Calibration (issue #237).
        for (int control = firstCalibrationControl(); control < Adjustments::Count; ++control)
            full.edits.values[control] = -1;
        full.edits.curves[0] = {{0, 0}, {128, 150}, {255, 255}};
        full.edits.sampledColors = {{29, 79, 84, 10, 0, -100, 0}};
        full.edits.crop = QRect(2, 2, 20, 10);
        full.edits.cropAspect = QSize(2, 1);
        full.edits.rotation = 1;
        full.edits.straighten = 15;
        full.edits.flipHorizontal = true;
        full.edits.perspectiveVertical = 12;
        full.edits.perspectiveHorizontal = -7;
        full.edits.flipVertical = true;
        full.edits.cameraProfile = {QString(64, 'a') + ".dcp", "Neutral"};
        full.edits.look = {QString(64, 'c') + ".cube", "Teal", 40};
        full.edits.lensProfile = {"Canon", "Canon EF 24-105mm f/4L IS USM", 1, 1, 24, 4,
                                  {"rectilinear", 1.5, "ptlens", {0.01, -0.03, 0.02}, "linear", {1.0002, 0.9998}, "pa", {-0.5, 0.2, -0.1}}};
        full.pngExifOrientation = true;
        Adjustments::Mask mask;
        mask.id = "1";
        mask.name = "Linear 1";
        full.edits.masks = {mask};
        full.edits.spots = {Adjustments::Spot{}};
        QVERIFY(loadCatalog(catalog).error.isEmpty());
        QVERIFY(saveCatalog(catalog, {full}, "full").isEmpty());
        const auto recipe = QJsonDocument::fromJson(
            sqlValue(catalog, "SELECT recipe FROM photos WHERE id = 'full'").toString().toUtf8()).object();
        QStringList stored = recipe.keys();
        // Not an edit: how the original decodes.
        stored.removeAll("pngExifOrientation");
        QStringList fields = editfields::all();
        stored.sort();
        fields.sort();
        QCOMPARE(stored, fields);
        QStringList grouped;
        for (const auto &group : editfields::groups())
            grouped << group.fields;
        grouped.sort();
        QCOMPARE(grouped, fields);
    }

    // Issue #22: masks are stored as {"version": 1, "list": [...]} only when there are any, read back
    // exactly, through history and snapshots too. A recipe without them (every recipe before) stores
    // no key and reads as none; a newer version or component reads as none and is reported, keeping
    // the rest; anything else malformed is an invalid record.
    void storesMasks() {
        QTemporaryDir dir;
        const auto catalog = dir.filePath("catalog.sqlite3");
        CatalogPhoto plain{"plain", dir.filePath("plain.png"), QSize(40, 24), {}, dir.path()};
        plain.edits.values[Adjustments::Exposure] = 25;
        CatalogPhoto masked{"masked", dir.filePath("masked.png"), QSize(40, 24), {}, dir.path()};
        Adjustments::Mask linear;
        linear.id = "1";
        linear.name = "Sky – darker";
        linear.start = {0.123456789012345, -0.25};
        linear.end = {0.5, 0.6789};
        linear.local[Adjustments::Mask::LocalExposure] = -40;
        linear.local[Adjustments::Mask::LocalTint] = 7;
        Adjustments::Mask radial;
        radial.id = "2";
        radial.name = "Face";
        radial.kind = Adjustments::Mask::Radial;
        radial.invert = true;
        radial.center = {0.3, 0.7};
        radial.radiusX = 0.21;
        radial.radiusY = 0.1;
        radial.angle = -33.5;
        radial.feather = 80;
        radial.local[Adjustments::Mask::LocalSaturation] = 100;
        masked.edits.masks = {linear, radial};
        masked.edits.values[Adjustments::Contrast] = 10;
        Adjustments before = masked.edits;
        before.masks = {linear};
        masked.history = CatalogHistory{{Adjustments{}, before, masked.edits}, 2};
        masked.snapshots = QList<CatalogSnapshot>{{"s1", "One mask", before, "2026-12-14T10:00:00Z"}};
        QVERIFY(loadCatalog(catalog).error.isEmpty());
        QVERIFY(saveCatalog(catalog, {plain, masked}, "plain").isEmpty());
        // Without masks: no key, so the recipe is exactly what it was before masks.
        QCOMPARE(sqlValue(catalog, "SELECT recipe FROM photos WHERE id = 'plain'").toString(), catalogRecipe(plain.edits));
        QVERIFY(!catalogRecipe(plain.edits).contains("masks"));
        Adjustments unmasked = masked.edits;
        unmasked.masks.clear();
        QVERIFY(!catalogRecipe(unmasked).contains("masks"));
        const auto stored = QJsonDocument::fromJson(
            sqlValue(catalog, "SELECT recipe FROM photos WHERE id = 'masked'").toString().toUtf8()).object();
        const auto masks = stored.value("masks").toObject();
        QCOMPARE(masks.value("version").toInt(), 1);
        QCOMPARE(masks.value("list").toArray().size(), 2);
        const auto first = masks.value("list").toArray()[0].toObject();
        QCOMPARE(first.value("component").toObject().value("type").toString(), QString("linear"));
        QCOMPARE(first.value("local").toObject().keys(), (QStringList{"exposure", "tint"}));
        {
            const auto loaded = loadCatalog(catalog);
            QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
            for (const auto &photo : loaded.photos) {
                QVERIFY(!photo.masksUnknown);
                if (photo.id != "masked") {
                    QVERIFY(photo.edits.masks.empty());
                    continue;
                }
                QVERIFY(photo.edits == masked.edits);
                QCOMPARE(photo.edits.masks[0].start.x(), 0.123456789012345);
                QVERIFY(photo.history && photo.history->steps == masked.history->steps);
                QVERIFY(photo.snapshots && photo.snapshots->value(0).edits == before);
            }
        }
        // An old recipe, written before masks, reads as none.
        QVERIFY(runSql(catalog, {"UPDATE photos SET recipe = '{\"rotation\":0,\"exposure\":30}' WHERE id = 'plain'"}).isEmpty());
        QVERIFY(loadCatalog(catalog).error.isEmpty());
        const auto setMasks = [&](const QString &value) {
            return runSql(catalog, {QString("UPDATE photos SET recipe = '{\"rotation\":1,\"exposure\":30,\"masks\":%1}' "
                                            "WHERE id = 'plain'").arg(value)}).isEmpty();
        };
        const auto plainOf = [&](const CatalogContents &loaded) {
            for (const auto &photo : loaded.photos)
                if (photo.id == "plain")
                    return photo;
            return CatalogPhoto{};
        };
        const QString line = R"({"type":"linear","start":[0.1,0.2],"end":[0.1,0.8]})";
        const auto entry = [&](const QString &component, const QString &rest = R"("local":{"exposure":20})") {
            return QString(R"({"id":"a","name":"Mask","invert":false,"component":%1,%2})").arg(component, rest);
        };
        // Well formed.
        QVERIFY(setMasks(QString(R"({"version":1,"list":[%1]})").arg(entry(line))));
        {
            const auto loaded = loadCatalog(catalog);
            QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
            QCOMPARE(plainOf(loaded).edits.masks.size(), std::size_t(1));
            QCOMPARE(plainOf(loaded).edits.masks[0].local[Adjustments::Mask::LocalExposure], 20);
        }
        // A newer version, or a component this build doesn't know: no masks, the rest kept, reported.
        for (const QString &newer :
             {QString(R"({"version":3,"list":[{"anything":true}]})"),
              QString(R"({"version":1,"list":[%1,%2]})")
                  .arg(entry(line), entry(R"({"type":"depth","range":[]})").replace("\"a\"", "\"b\"")),
              QString(R"({"version":1,"list":[%1]})").arg(entry(R"({"type":"range","luminance":[0,1]})"))}) {
            QVERIFY(setMasks(newer));
            const auto loaded = loadCatalog(catalog);
            QVERIFY2(loaded.error.isEmpty(), qPrintable(newer));
            const auto photo = plainOf(loaded);
            QVERIFY2(photo.masksUnknown && photo.edits.masks.empty(), qPrintable(newer));
            QCOMPARE(photo.edits.rotation, 1);
            QCOMPARE(photo.edits.values[Adjustments::Exposure], 30);
            // Kept as they came, and written back so on any save (review of #211).
            const auto stored = QJsonDocument::fromJson(newer.toUtf8()).object();
            QCOMPARE(QJsonDocument::fromJson(photo.edits.unknownMasks.toUtf8()).object(), stored);
            const auto recipe = QJsonDocument::fromJson(catalogRecipe(photo.edits).toUtf8()).object();
            QCOMPARE(recipe.value("masks").toObject(), stored);
            Adjustments read;
            QVERIFY(readCatalogRecipe(catalogRecipe(photo.edits), photo.size, read));
            QVERIFY(read == photo.edits);
        }
        // Malformed: an invalid record, as for any key.
        const QStringList malformed{
            "1", "[]", R"({"list":[]})", R"({"version":"1","list":[]})", R"({"version":0,"list":[]})",
            R"({"version":1.5,"list":[]})", R"({"version":1})", R"({"version":1,"list":[]})",
            R"({"version":1,"list":{}})", QString(R"({"version":1,"list":[%1],"x":1})").arg(entry(line)),
            R"({"version":1,"list":[1]})",
            // Fields: missing, extra, of the wrong kind.
            QString(R"({"version":1,"list":[%1]})").arg(entry(line, R"("local":{"exposure":20},"x":1)")),
            QString(R"({"version":1,"list":[{"id":"a","name":"Mask","invert":false,"component":%1}]})").arg(line),
            QString(R"({"version":1,"list":[{"id":"a","name":"Mask","invert":0,"component":%1,"local":{}}]})").arg(line),
            QString(R"({"version":1,"list":[{"id":7,"name":"Mask","invert":false,"component":%1,"local":{}}]})").arg(line),
            QString(R"({"version":1,"list":[{"id":"a b","name":"Mask","invert":false,"component":%1,"local":{}}]})").arg(line),
            QString(R"({"version":1,"list":[{"id":"a","name":"","invert":false,"component":%1,"local":{}}]})").arg(line),
            QString(R"({"version":1,"list":[{"id":"a","name":" Mask","invert":false,"component":%1,"local":{}}]})").arg(line),
            QString(R"({"version":1,"list":[%1,%1]})").arg(entry(line)),
            // Local controls: unknown, out of range, fractional, zero (never written), not a number.
            QString(R"({"version":1,"list":[%1]})").arg(entry(line, R"("local":{"clarity":20})")),
            QString(R"({"version":1,"list":[%1]})").arg(entry(line, R"("local":{"exposure":101})")),
            QString(R"({"version":1,"list":[%1]})").arg(entry(line, R"("local":{"exposure":2.5})")),
            QString(R"({"version":1,"list":[%1]})").arg(entry(line, R"("local":{"exposure":0})")),
            QString(R"({"version":1,"list":[%1]})").arg(entry(line, R"("local":{"exposure":"5"})")),
            QString(R"({"version":1,"list":[%1]})").arg(entry(line, R"("local":[])")),
            // Components: no type, extra or missing geometry, out of range.
            QString(R"({"version":1,"list":[%1]})").arg(entry(R"({"start":[0.1,0.2],"end":[0.1,0.8]})")),
            QString(R"({"version":1,"list":[%1]})").arg(entry(R"({"type":"linear","start":[0.1,0.2]})")),
            QString(R"({"version":1,"list":[%1]})").arg(entry(R"({"type":"linear","start":[0.1,0.2],"end":[0.1,0.8],"feather":3})")),
            QString(R"({"version":1,"list":[%1]})").arg(entry(R"({"type":"linear","start":[0.1,0.2],"end":[0.1]})")),
            QString(R"({"version":1,"list":[%1]})").arg(entry(R"({"type":"linear","start":[0.1,0.2],"end":[0.1,0.2]})")),
            QString(R"({"version":1,"list":[%1]})").arg(entry(R"({"type":"linear","start":[5,0.2],"end":[0.1,0.8]})")),
            QString(R"({"version":1,"list":[%1]})").arg(entry(R"({"type":"radial","center":[0.5,0.5],"radiusX":0.2,"radiusY":0.2,"angle":0})")),
            QString(R"({"version":1,"list":[%1]})").arg(entry(R"({"type":"radial","center":[0.5,0.5],"radiusX":0,"radiusY":0.2,"angle":0,"feather":50})")),
            QString(R"({"version":1,"list":[%1]})").arg(entry(R"({"type":"radial","center":[0.5,0.5],"radiusX":0.2,"radiusY":0.2,"angle":200,"feather":50})")),
            QString(R"({"version":1,"list":[%1]})").arg(entry(R"({"type":"radial","center":[0.5,0.5],"radiusX":0.2,"radiusY":0.2,"angle":0,"feather":50.5})")),
            QString(R"({"version":1,"list":[%1]})").arg(entry(R"({"type":"radial","center":[0.5,0.5],"radiusX":0.2,"radiusY":0.2,"angle":0,"feather":101})")),
            // A malformed mask beside an unknown component is still malformed.
            QString(R"({"version":1,"list":[%1,%2]})")
                .arg(entry(R"({"type":"depth"})"), entry(line, R"("local":{"exposure":500})").replace("\"a\"", "\"b\""))};
        for (const QString &bad : malformed) {
            QVERIFY(setMasks(bad));
            QVERIFY2(loadCatalog(catalog).error == QString("The catalog contains an invalid photo record."), qPrintable(bad));
        }
        // More than the most masks a photo holds.
        QStringList many;
        for (int i = 0; i <= Adjustments::MaxMasks; ++i)
            many << entry(line).replace("\"a\"", QString("\"m%1\"").arg(i));
        QVERIFY(setMasks(QString(R"({"version":1,"list":[%1]})").arg(many.join(','))));
        QCOMPARE(loadCatalog(catalog).error, QString("The catalog contains an invalid photo record."));
        many.removeLast();
        QVERIFY(setMasks(QString(R"({"version":1,"list":[%1]})").arg(many.join(','))));
        QVERIFY(loadCatalog(catalog).error.isEmpty());
        // A newer version in a history step or snapshot is reported too, keeping the step.
        QVERIFY(setMasks(QString(R"({"version":1,"list":[%1]})").arg(entry(line))));
        QVERIFY(runSql(catalog, {"UPDATE snapshots SET recipe = '{\"rotation\":0,\"masks\":{\"version\":3,\"list\":[]}}'"}).isEmpty());
        {
            const auto loaded = loadCatalog(catalog);
            QVERIFY(loaded.error.isEmpty());
            for (const auto &photo : loaded.photos)
                if (photo.id == "masked")
                    QVERIFY(photo.masksUnknown && photo.snapshots->value(0).edits.masks.empty());
        }
    }

    // Issue #24: heal and clone spots are stored under "retouch" only when there are any, read back
    // exactly, and strictly; a newer version or spot type is kept as it came; at most 500.
    static Adjustments::Spot storedSpot(Adjustments::Spot::Type type, QPointF target, QPointF source, double size,
                                        int feather, int opacity) {
        Adjustments::Spot spot;
        spot.type = type;
        spot.target = target;
        spot.source = source;
        spot.size = size;
        spot.feather = feather;
        spot.opacity = opacity;
        return spot;
    }

    void storesSpots() {
        QTemporaryDir dir;
        const auto catalog = dir.filePath("catalog.sqlite3");
        CatalogPhoto plain{"plain", dir.filePath("plain.png"), QSize(40, 24), {}, dir.path()};
        plain.edits.values[Adjustments::Exposure] = 25;
        CatalogPhoto healed{"healed", dir.filePath("healed.png"), QSize(40, 24), {}, dir.path()};
        const auto heal = storedSpot(Adjustments::Spot::Heal, {0.123456789012345, 0.5}, {0, 1}, 0.0123456789, 0, 100);
        const auto clone = storedSpot(Adjustments::Spot::Clone, {1, 0}, {0.75, 0.25}, Adjustments::Spot::MaxSize, 100, 0);
        healed.edits.spots = {heal, clone};
        healed.edits.values[Adjustments::Contrast] = 10;
        Adjustments before = healed.edits;
        before.spots = {heal};
        healed.history = CatalogHistory{{Adjustments{}, before, healed.edits}, 2};
        healed.snapshots = QList<CatalogSnapshot>{{"s1", "One spot", before, "2026-12-14T10:00:00Z"}};
        QVERIFY(loadCatalog(catalog).error.isEmpty());
        QVERIFY(saveCatalog(catalog, {plain, healed}, "plain").isEmpty());
        // Without spots: no key, so the recipe is exactly what it was before them.
        QCOMPARE(sqlValue(catalog, "SELECT recipe FROM photos WHERE id = 'plain'").toString(), catalogRecipe(plain.edits));
        QVERIFY(!catalogRecipe(plain.edits).contains("retouch"));
        const auto stored = QJsonDocument::fromJson(
            sqlValue(catalog, "SELECT recipe FROM photos WHERE id = 'healed'").toString().toUtf8()).object();
        const auto retouch = stored.value("retouch").toObject();
        QCOMPARE(retouch.keys(), (QStringList{"spots", "version"}));
        QCOMPARE(retouch.value("version").toInt(), 1);
        QCOMPARE(retouch.value("spots").toArray().size(), 2);
        const auto first = retouch.value("spots").toArray()[0].toObject();
        QCOMPARE(first.keys(), (QStringList{"feather", "opacity", "size", "source", "target", "type"}));
        QCOMPARE(first.value("type").toString(), QString("heal"));
        QCOMPARE(retouch.value("spots").toArray()[1].toObject().value("type").toString(), QString("clone"));
        {
            const auto loaded = loadCatalog(catalog);
            QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
            for (const auto &photo : loaded.photos) {
                QVERIFY(!photo.retouchUnknown);
                if (photo.id != "healed") {
                    QVERIFY(photo.edits.spots.empty());
                    continue;
                }
                QVERIFY(photo.edits == healed.edits);
                QCOMPARE(photo.edits.spots[0].target.x(), 0.123456789012345);
                QCOMPARE(photo.edits.spots[0].size, 0.0123456789);
                QVERIFY(photo.history && photo.history->steps == healed.history->steps);
                QVERIFY(photo.snapshots && photo.snapshots->value(0).edits == before);
            }
        }
        const auto setRetouch = [&](const QString &value) {
            return runSql(catalog, {QString("UPDATE photos SET recipe = '{\"rotation\":1,\"exposure\":30,\"retouch\":%1}' "
                                            "WHERE id = 'plain'").arg(value)}).isEmpty();
        };
        const auto plainOf = [&](const CatalogContents &loaded) {
            for (const auto &photo : loaded.photos)
                if (photo.id == "plain")
                    return photo;
            return CatalogPhoto{};
        };
        const QString spot = R"({"type":"heal","target":[0.5,0.5],"source":[0.2,0.5],"size":0.02,"feather":50,"opacity":100})";
        const auto list = [](const QStringList &spots) { return QString(R"({"version":1,"spots":[%1]})").arg(spots.join(',')); };
        QVERIFY(setRetouch(list({spot})));
        {
            const auto loaded = loadCatalog(catalog);
            QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
            QCOMPARE(plainOf(loaded).edits.spots.size(), std::size_t(1));
            QCOMPARE(plainOf(loaded).edits.spots[0].source, QPointF(0.2, 0.5));
        }
        // A newer version, or a spot type this build doesn't know: no spots, the rest kept, reported,
        // and written back as they came.
        for (const QString &newer :
             {QString(R"({"version":2,"spots":[{"anything":true}]})"), QString(R"({"version":2,"other":1})"),
              list({spot, R"({"type":"redEye","center":[0.4,0.4],"pupil":0.01})"}),
              list({R"({"type":"petEye"})"})}) {
            QVERIFY(setRetouch(newer));
            const auto loaded = loadCatalog(catalog);
            QVERIFY2(loaded.error.isEmpty(), qPrintable(newer));
            const auto photo = plainOf(loaded);
            QVERIFY2(photo.retouchUnknown && photo.edits.spots.empty(), qPrintable(newer));
            QVERIFY(!photo.masksUnknown);
            QCOMPARE(photo.edits.rotation, 1);
            QCOMPARE(photo.edits.values[Adjustments::Exposure], 30);
            const auto value = QJsonDocument::fromJson(newer.toUtf8()).object();
            QCOMPARE(QJsonDocument::fromJson(photo.edits.unknownRetouch.toUtf8()).object(), value);
            QCOMPARE(QJsonDocument::fromJson(catalogRecipe(photo.edits).toUtf8()).object().value("retouch").toObject(), value);
            Adjustments read;
            QVERIFY(readCatalogRecipe(catalogRecipe(photo.edits), photo.size, read));
            QVERIFY(read == photo.edits);
        }
        // Malformed: an invalid record, as for any key.
        const auto with = [&](const QString &from, const QString &to) {
            QString changed = spot;
            changed.replace(from, to);
            return list({changed});
        };
        const QStringList malformed{
            "1", "[]", R"({"spots":[]})", R"({"version":"1","spots":[]})", R"({"version":0,"spots":[]})",
            R"({"version":1.5,"spots":[]})", R"({"version":1})", R"({"version":1,"spots":[]})",
            R"({"version":1,"spots":{}})", QString(R"({"version":1,"spots":[%1],"x":1})").arg(spot),
            R"({"version":1,"spots":[1]})", list({R"({"target":[0.5,0.5]})"}), list({R"({"type":7})"}),
            // Fields: missing, extra, of the wrong kind, out of range.
            with(R"(,"opacity":100)", ""), with(R"("opacity":100)", R"("opacity":100,"x":1)"),
            with("[0.5,0.5]", "[0.5]"), with("[0.5,0.5]", "[0.5,0.5,0.5]"), with("[0.5,0.5]", R"(["0.5",0.5])"),
            with("[0.5,0.5]", "[1.01,0.5]"), with("[0.5,0.5]", "[0.5,-0.01]"), with("[0.2,0.5]", "[0.2,2]"),
            with("[0.2,0.5]", R"({"x":0.2,"y":0.5})"),
            with(R"("size":0.02)", R"("size":0)"), with(R"("size":0.02)", R"("size":0.1001)"),
            with(R"("size":0.02)", R"("size":"0.02")"),
            with(R"("feather":50)", R"("feather":50.5)"), with(R"("feather":50)", R"("feather":101)"),
            with(R"("feather":50)", R"("feather":-1)"), with(R"("opacity":100)", R"("opacity":101)"),
            with(R"("opacity":100)", R"("opacity":true)"),
            // A malformed spot beside an unknown type is still malformed.
            list({R"({"type":"redEye"})", QString(spot).replace("0.02", "5")})};
        for (const QString &bad : malformed) {
            QVERIFY(setRetouch(bad));
            QVERIFY2(loadCatalog(catalog).error == QString("The catalog contains an invalid photo record."), qPrintable(bad));
        }
        // At most 500 spots.
        QStringList many;
        for (int i = 0; i <= Adjustments::MaxSpots; ++i)
            many << spot;
        QVERIFY(setRetouch(list(many)));
        QCOMPARE(loadCatalog(catalog).error, QString("The catalog contains an invalid photo record."));
        many.removeLast();
        QVERIFY(setRetouch(list(many)));
        QVERIFY(loadCatalog(catalog).error.isEmpty());
        // A newer version in a snapshot is reported too, keeping the snapshot.
        QVERIFY(runSql(catalog, {"UPDATE snapshots SET recipe = '{\"rotation\":0,\"retouch\":{\"version\":2,\"spots\":[]}}'"}).isEmpty());
        {
            const auto loaded = loadCatalog(catalog);
            QVERIFY(loaded.error.isEmpty());
            for (const auto &photo : loaded.photos)
                if (photo.id == "healed")
                    QVERIFY(photo.retouchUnknown && photo.snapshots->value(0).edits.spots.empty() &&
                            photo.snapshots->value(0).edits.hasUnknownRetouch());
        }
    }

    void storesEyeSpots() {
        // Issue #24, slice 3: red eye {"type":"redeye","target","size","pupil","darken"} and pet eye
        // {"type":"peteye","target","size","pupil","catchlight"} round trip exactly beside heal spots,
        // with no source, feather, or opacity; anything else in them is an invalid record; the writer
        // stores only what the reader accepts; the 500 spots count every type.
        Adjustments edits;
        Adjustments::Spot heal = storedSpot(Adjustments::Spot::Heal, {0.3, 0.3}, {0.4, 0.3}, 0.02, 50, 100);
        Adjustments::Spot red, pet;
        red.type = Adjustments::Spot::RedEye;
        red.target = {0.25, 0.125};
        red.size = Adjustments::Spot::MinSize;
        red.pupil = Adjustments::Spot::MinPupil;
        red.darken = 0;
        pet.type = Adjustments::Spot::PetEye;
        pet.target = {1, 0};
        pet.size = Adjustments::Spot::MaxSize;
        pet.pupil = Adjustments::Spot::MaxPupil;
        pet.catchlight = true;
        edits.spots = {red, heal, pet};
        const QString recipe = catalogRecipe(edits);
        const auto spots = QJsonDocument::fromJson(recipe.toUtf8()).object().value("retouch").toObject().value("spots").toArray();
        QCOMPARE(spots.size(), 3);
        QCOMPARE(spots[0].toObject().keys(), (QStringList{"darken", "pupil", "size", "target", "type"}));
        QCOMPARE(spots[0].toObject().value("type").toString(), QString("redeye"));
        QCOMPARE(spots[2].toObject().keys(), (QStringList{"catchlight", "pupil", "size", "target", "type"}));
        QCOMPARE(spots[2].toObject().value("type").toString(), QString("peteye"));
        QCOMPARE(spots[2].toObject().value("catchlight"), QJsonValue(true));
        Adjustments read;
        QVERIFY(readCatalogRecipe(recipe, QSize(40, 24), read));
        QVERIFY(read == edits);
        QCOMPARE(read.spots[0].darken, 0);
        QCOMPARE(read.spots[2].catchlight, true);
        // Only the type's fields count: a red eye's leftover source or catchlight isn't stored.
        Adjustments other = edits;
        other.spots[0].source = {0.9, 0.9};
        other.spots[0].catchlight = true;
        other.spots[2].darken = 7;
        QVERIFY(other == edits);
        QCOMPARE(catalogRecipe(other), recipe);
        other.spots[0].darken = 1;
        QVERIFY(!(other == edits));

        const auto readRetouch = [](const QString &retouch, Adjustments &into) {
            return readCatalogRecipe(QString(R"({"rotation":0,"retouch":%1})").arg(retouch), QSize(40, 24), into);
        };
        const QString redSpot = R"({"type":"redeye","target":[0.5,0.5],"size":0.02,"pupil":80,"darken":50})";
        const QString petSpot = R"({"type":"peteye","target":[0.5,0.5],"size":0.02,"pupil":80,"catchlight":false})";
        const auto list = [](const QString &spot) { return QString(R"({"version":1,"spots":[%1]})").arg(spot); };
        QVERIFY(readRetouch(list(redSpot), read) && read.spots.size() == 1 && read.spots[0].type == Adjustments::Spot::RedEye);
        QVERIFY(readRetouch(list(petSpot), read) && read.spots.size() == 1 && read.spots[0].type == Adjustments::Spot::PetEye);
        QVERIFY(!read.hasUnknownRetouch());
        const auto with = [](QString spot, const QString &from, const QString &to) { return spot.replace(from, to); };
        const QStringList malformed{
            with(redSpot, R"(,"darken":50)", ""), with(redSpot, R"("darken":50)", R"("darken":50,"source":[0.5,0.5])"),
            with(redSpot, R"("darken":50)", R"("darken":50,"feather":50)"),
            with(redSpot, R"("darken":50)", R"("catchlight":true)"), with(redSpot, R"("darken":50)", R"("darken":101)"),
            with(redSpot, R"("darken":50)", R"("darken":-1)"), with(redSpot, R"("darken":50)", R"("darken":50.5)"),
            with(redSpot, R"("darken":50)", R"("darken":true)"), with(redSpot, R"("pupil":80)", R"("pupil":9)"),
            with(redSpot, R"("pupil":80)", R"("pupil":101)"), with(redSpot, R"("pupil":80)", R"("pupil":"80")"),
            with(redSpot, R"("size":0.02)", R"("size":0)"), with(redSpot, R"("size":0.02)", R"("size":0.2)"),
            with(redSpot, "[0.5,0.5]", "[1.5,0.5]"), with(redSpot, "[0.5,0.5]", "[0.5]"),
            with(petSpot, R"(,"catchlight":false)", ""), with(petSpot, R"("catchlight":false)", R"("catchlight":0)"),
            with(petSpot, R"("catchlight":false)", R"("darken":50)"),
            with(petSpot, R"("catchlight":false)", R"("catchlight":false,"opacity":100)"),
            with(petSpot, R"("pupil":80)", R"("pupil":5)"),
        };
        for (const QString &bad : malformed)
            QVERIFY2(!readRetouch(list(bad), read), qPrintable(bad));

        // The writer leaves out what the reader would refuse.
        Adjustments filtered;
        auto smallPupil = red, bigPupil = pet, dark = red, off = red, small = pet;
        red.pupil = 50;
        smallPupil.pupil = Adjustments::Spot::MinPupil - 1;
        bigPupil.pupil = Adjustments::Spot::MaxPupil + 1;
        dark.darken = Adjustments::Spot::MaxDarken + 1;
        off.target = {0.5, -0.01};
        small.size = Adjustments::Spot::MinSize * 0.99;
        filtered.spots = {smallPupil, bigPupil, dark, off, small};
        QVERIFY(!catalogRecipe(filtered).contains("retouch"));
        filtered.spots.push_back(red);
        QVERIFY(readCatalogRecipe(catalogRecipe(filtered), QSize(40, 24), read));
        QCOMPARE(read.spots.size(), std::size_t(1));
        QVERIFY(read.spots[0] == red);

        // The value the probe of 9d9cba2 read as unknown, kept through a save, and refused to export
        // (docs/HANDOFF.md): this build reads it as three spots and writes it back byte for byte.
        const QString probed = R"({"spots":[{"darken":50,"pupil":80,"size":0.03,"target":[0.25,0.25],"type":"redeye"},)"
                               R"({"catchlight":true,"pupil":60,"size":0.03,"target":[0.75,0.75],"type":"peteye"},)"
                               R"({"feather":50,"opacity":100,"size":0.02,"source":[0.4,0.5],"target":[0.5,0.5],"type":"heal"}],"version":1})";
        QVERIFY(readRetouch(probed, read));
        QCOMPARE(read.spots.size(), std::size_t(3));
        QVERIFY(catalogRecipe(read).contains(QString(R"("retouch":%1)").arg(probed)));
        // At most 500 of every type together.
        QStringList many;
        for (int i = 0; i < Adjustments::MaxSpots; ++i)
            many << (i % 3 == 0 ? redSpot : i % 3 == 1 ? petSpot
                                          : R"({"type":"heal","target":[0.5,0.5],"source":[0.2,0.5],"size":0.02,"feather":50,"opacity":100})");
        QVERIFY(readRetouch(list(many.join(',')), read));
        QCOMPARE(read.spots.size(), std::size_t(Adjustments::MaxSpots));
        many << petSpot;
        QVERIFY(!readRetouch(list(many.join(',')), read));
        Adjustments lots;
        lots.spots.assign(300, heal);
        lots.spots.insert(lots.spots.end(), 300, red);
        QVERIFY(readCatalogRecipe(catalogRecipe(lots), QSize(40, 24), read));
        QCOMPARE(read.spots.size(), std::size_t(Adjustments::MaxSpots));
        QCOMPARE(read.spots.back().type, Adjustments::Spot::RedEye);
    }

    void recipesWithoutSpotsMatchTheGolden() {
        // Issue #24: a recipe without spots is byte for byte what 12b7c09, the build before them,
        // wrote (fixtures/recipes-12b7c09.txt, one recipe a line, written by that build from these
        // edits): defaults, every control, geometry and a curve, masks, a newer Photo Lab's masks,
        // and a look.
        QFile file(QFINDTESTDATA("fixtures/recipes-12b7c09.txt"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QStringList golden = QString::fromUtf8(file.readAll()).split('\n', Qt::SkipEmptyParts);
        QList<Adjustments> list;
        list.append(Adjustments{});
        {
            // Every control 12b7c09 had: Calibration (issue #237) came later, and is stored only when set.
            Adjustments a;
            for (int c = 0; c < firstCalibrationControl(); ++c)
                a.values[c] = (c * 7) % 41 - 20;
            list.append(a);
        }
        {
            Adjustments a;
            a.values[Adjustments::Exposure] = 35;
            a.rotation = 3;
            a.straighten = -120;
            a.flipHorizontal = true;
            a.perspectiveVertical = 22;
            a.crop = QRect(10, 20, 300, 200);
            a.cropAspect = QSize(3, 2);
            a.curves[0] = {QPoint(0, 0), QPoint(64, 80), QPoint(255, 255)};
            list.append(a);
        }
        {
            Adjustments a;
            Adjustments::Mask m;
            m.id = "1";
            m.name = "Sky";
            m.kind = Adjustments::Mask::Radial;
            m.center = {0.3, 0.4};
            m.radiusX = 0.2;
            m.radiusY = 0.1;
            m.angle = 12.5;
            m.local[Adjustments::Mask::LocalExposure] = 30;
            a.masks = {m};
            Adjustments::Mask b;
            b.id = "2";
            b.name = "Brush";
            b.kind = Adjustments::Mask::Brush;
            Adjustments::Mask::Stroke stroke;
            stroke.points = {{0.1, 0.2}, {0.15, 0.25}};
            b.strokes = {stroke};
            b.local[Adjustments::Mask::LocalSaturation] = -20;
            a.masks.push_back(b);
            list.append(a);
        }
        {
            Adjustments a;
            a.unknownMasks = R"({"list":[],"version":3})";
            a.values[Adjustments::Contrast] = 5;
            list.append(a);
        }
        {
            Adjustments a;
            a.look = {"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef", "Film", 70};
            list.append(a);
        }
        QCOMPARE(golden.size(), list.size());
        for (int i = 0; i < list.size(); ++i)
            QCOMPARE(catalogRecipe(list[i]), golden[i]);
    }

    void spotsSavedAreAlwaysReadable() {
        // The writer stores only what the reader accepts: a spot off the photo, too large or small,
        // or with a feather or opacity out of range is left out, and past 500 the rest are; a photo
        // left with none has no key.
        Adjustments edits;
        const auto good = storedSpot(Adjustments::Spot::Heal, {0.5, 0.5}, {0.2, 0.5}, 0.02, 50, 100);
        auto offPhoto = good, tooLarge = good, tooSmall = good, feather = good, opacity = good, notANumber = good,
             sourceOff = good;
        offPhoto.target = {1.0000001, 0.5};
        sourceOff.source = {0.5, -1e-9};
        tooLarge.size = Adjustments::Spot::MaxSize * 1.0001;
        tooSmall.size = Adjustments::Spot::MinSize * 0.999;
        notANumber.size = std::nan("");
        feather.feather = 101;
        opacity.opacity = -1;
        edits.spots = {offPhoto, sourceOff, tooLarge, tooSmall, notANumber, feather, opacity};
        QVERIFY(!catalogRecipe(edits).contains("retouch"));
        Adjustments read;
        QVERIFY(readCatalogRecipe(catalogRecipe(edits), QSize(40, 24), read));
        QVERIFY(read.spots.empty());
        edits.spots.push_back(good);
        QVERIFY(readCatalogRecipe(catalogRecipe(edits), QSize(40, 24), read));
        QCOMPARE(read.spots.size(), std::size_t(1));
        QVERIFY(read.spots[0] == good);
        edits.spots.assign(Adjustments::MaxSpots + 20, good);
        edits.spots[3].opacity = 40;
        QVERIFY(readCatalogRecipe(catalogRecipe(edits), QSize(40, 24), read));
        QCOMPARE(read.spots.size(), std::size_t(Adjustments::MaxSpots));
        QCOMPARE(read.spots[3].opacity, 40);
    }

    // Issue #18, slice 3: a lens profile is stored as an object only when applied, with its numbers
    // (maintainer decision, December 14, 2026), read back exactly (every digit of a double), and a
    // malformed one is an invalid record. A recipe without one, as every recipe before this slice,
    // reads as none, and so does one from before its numbers were stored.
    void brushMasksSavedAreAlwaysReadable() {
        // Review of #213: the writer checks the brush limits on the points as stored, on the 1e-5 grid,
        // so points off the grid that pass in memory can't round over a limit and make the catalog
        // unreadable once saved. Each step is a hair under a whole number of pieces, off the grid, and
        // the stroke grows to the pieces limit, where rounding a step up would tip the photo over it.
        // A combined mask's later part too (review of #215): the writer puts every part's points on
        // the grid, not only the first's.
        QRandomGenerator random(213);
        for (int trial = 0; trial < 40; ++trial) {
            const bool asPart = trial >= 20;
            // The same strokes again, as a part.
            if (trial == 20)
                random.seed(213);
            Adjustments edits;
            Adjustments::Mask mask;
            mask.kind = Adjustments::Mask::Brush;
            mask.id = "b";
            mask.name = "Brush";
            Adjustments::Mask::Stroke stroke;
            stroke.size = 0.001;
            stroke.points.push_back(QPointF(0.2 + random.bounded(1e-5), 0.5 + random.bounded(1e-5)));
            mask.strokes.push_back(stroke);
            if (asPart) {
                Adjustments::Mask::Part part;
                part.mode = Adjustments::Mask::Intersect;
                part.component = mask;
                mask.kind = Adjustments::Mask::Radial;
                mask.strokes.clear();
                mask.moreParts = {part};
            }
            edits.masks.push_back(mask);
            auto &points = asPart ? edits.masks[0].moreParts[0].component.strokes[0].points : edits.masks[0].strokes[0].points;
            double direction = 1;
            bool limited = false;
            while (points.size() < std::size_t(Adjustments::Mask::MaxBrushPoints)) {
                const QPointF last = points.back();
                // 2·step/size just under 100 pieces, so the stored step may round to just over it.
                const double step = stroke.size * 50 * (1 - random.bounded(2e-6));
                if (last.x() + direction * step > 0.8 || last.x() + direction * step < 0.2)
                    direction = -direction;
                points.push_back(QPointF(last.x() + direction * step, last.y() + random.bounded(4e-6)));
                if (!edits.masks[0].valid() || !edits.brushWithinLimits()) {
                    points.pop_back();
                    limited = true;
                    break;
                }
            }
            QVERIFY(limited);
            Adjustments read;
            QVERIFY2(readCatalogRecipe(catalogRecipe(edits), QSize(100, 100), read), qPrintable(QString::number(trial)));
            // The writer kept the mask: it didn't drop it to stay readable.
            QCOMPARE(read.masks.size(), std::size_t(1));
        }
        // The limits measure points on the grid themselves (8c138bc), so what putting them on the
        // grid still changes is a point within half a step past the photo's bounds: stored on the
        // bound, so the writer keeps it, in any part (review of #215).
        for (const bool asPart : {false, true}) {
            Adjustments edits;
            Adjustments::Mask mask;
            mask.kind = Adjustments::Mask::Brush;
            mask.id = "b";
            mask.name = "Brush";
            Adjustments::Mask::Stroke stroke;
            stroke.size = 0.01;
            stroke.points = {{0.5, 0.5}, {Adjustments::Mask::MaxCoordinate + 3e-6, Adjustments::Mask::MinCoordinate - 3e-6}};
            mask.strokes = {stroke};
            if (asPart) {
                Adjustments::Mask::Part part;
                part.mode = Adjustments::Mask::Subtract;
                part.component = mask;
                mask.kind = Adjustments::Mask::Linear;
                mask.strokes.clear();
                mask.moreParts = {part};
            }
            QVERIFY(!mask.valid());
            edits.masks = {mask};
            Adjustments read;
            QVERIFY(readCatalogRecipe(catalogRecipe(edits), QSize(100, 100), read));
            QCOMPARE(read.masks.size(), std::size_t(1));
            const auto &points = read.masks[0].component(asPart ? 1 : 0).strokes[0].points;
            QCOMPARE(points[1], QPointF(Adjustments::Mask::MaxCoordinate, Adjustments::Mask::MinCoordinate));
        }
    }

    void storesBrushMasks() {
        // Slice 2: a brush's strokes round trip exactly, through the record, history, and snapshots;
        // malformed strokes, and more than the points cap across the photo's masks, are an invalid
        // record. It stays mask version 1.
        // The points' format, written out here as the decision describes it: base64 of a varint count,
        // then each point's x and y on a 1e-5 grid as zigzag varint differences from the point before.
        const auto varints = [](const std::vector<qint64> &values) {
            QByteArray bytes;
            for (quint64 v : values)
                do {
                    bytes.append(char((v & 0x7f) | (v >> 7 ? 0x80 : 0)));
                    v >>= 7;
                } while (v);
            return bytes;
        };
        const auto zigzag = [](qint64 v) { return v < 0 ? -2 * v - 1 : 2 * v; };
        const auto encoded = [&](const std::vector<QPointF> &points) {
            std::vector<qint64> values{qint64(points.size())};
            qint64 x = 0, y = 0;
            for (const QPointF p : points) {
                const qint64 gx = std::llround(p.x() * 1e5), gy = std::llround(p.y() * 1e5);
                values.push_back(zigzag(gx - x));
                values.push_back(zigzag(gy - y));
                x = gx, y = gy;
            }
            return QString::fromLatin1(varints(values).toBase64());
        };
        QTemporaryDir dir;
        const auto catalog = dir.filePath("catalog.sqlite3");
        CatalogPhoto photo{"brushed", dir.filePath("brushed.png"), QSize(40, 24), {}, dir.path()};
        Adjustments::Mask brush;
        brush.id = "3";
        brush.name = "Brush 1";
        brush.kind = Adjustments::Mask::Brush;
        Adjustments::Mask::Stroke paint;
        paint.points = {{0.12345, 0.5}, {0.2, 0.54321}, {-0.5, 1.75}};
        paint.size = 0.0375;
        paint.feather = 0;
        paint.flow = 35;
        Adjustments::Mask::Stroke erase;
        erase.points = {{0.3, 0.3}};
        erase.size = 1;
        erase.feather = 100;
        erase.flow = 1;
        erase.erase = true;
        brush.strokes = {paint, erase};
        brush.local[Adjustments::Mask::LocalShadows] = 30;
        Adjustments::Mask empty = brush;
        empty.id = "4";
        empty.name = "Brush 2";
        empty.strokes.clear();
        empty.invert = true;
        photo.edits.masks = {brush, empty};
        Adjustments before = photo.edits;
        before.masks[0].strokes = {paint};
        photo.history = CatalogHistory{{Adjustments{}, before, photo.edits}, 2};
        photo.snapshots = QList<CatalogSnapshot>{{"s1", "Painted once", before, "2026-12-14T10:00:00Z"}};
        QVERIFY(loadCatalog(catalog).error.isEmpty());
        QVERIFY(saveCatalog(catalog, {photo}, "brushed").isEmpty());
        const auto stored = QJsonDocument::fromJson(
            sqlValue(catalog, "SELECT recipe FROM photos WHERE id = 'brushed'").toString().toUtf8()).object();
        QCOMPARE(stored.value("masks").toObject().value("version").toInt(), 1);
        const auto component = stored.value("masks").toObject().value("list").toArray()[0].toObject().value("component").toObject();
        QCOMPARE(component.keys(), (QStringList{"strokes", "type"}));
        QCOMPARE(component.value("type").toString(), QString("brush"));
        const auto firstStroke = component.value("strokes").toArray()[0].toObject();
        QCOMPARE(firstStroke.keys(), (QStringList{"feather", "flow", "mode", "points", "size"}));
        QCOMPARE(firstStroke.value("points").toString(), encoded(paint.points));
        QCOMPARE(firstStroke.value("mode").toString(), QString("paint"));
        QCOMPARE(component.value("strokes").toArray()[1].toObject().value("mode").toString(), QString("erase"));
        {
            const auto loaded = loadCatalog(catalog);
            QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
            const auto &read = loaded.photos.value(0);
            QVERIFY(!read.masksUnknown);
            QVERIFY(read.edits == photo.edits);
            QCOMPARE(read.edits.masks[0].strokes[0].points[0].x(), 0.12345);
            QVERIFY(read.history && read.history->steps == photo.history->steps);
            QVERIFY(read.snapshots && read.snapshots->value(0).edits == before);
        }
        const auto setMasks = [&](const QString &value) {
            return runSql(catalog, {QString("UPDATE photos SET recipe = '{\"rotation\":0,\"masks\":%1}' WHERE id = 'brushed'")
                                        .arg(value)}).isEmpty();
        };
        const auto brushOf = [](const QString &strokes, const QString &id = "a") {
            return QString(R"({"id":"%1","name":"Brush","invert":false,"component":{"type":"brush","strokes":[%2]},"local":{"exposure":20}})")
                .arg(id, strokes);
        };
        const auto strokeOf = [](const QString &points, const QString &rest = R"("size":0.05,"feather":50,"flow":100,"mode":"paint")") {
            return QString(R"({"points":%1,%2})").arg(points, rest);
        };
        const auto quoted = [](const QString &text) { return "\"" + text + "\""; };
        const auto base64 = [&](const QByteArray &bytes) { return quoted(QString::fromLatin1(bytes.toBase64())); };
        const QString twoPoints = quoted(encoded({{0.1, 0.2}, {0.3, 0.4}}));
        const QString good = strokeOf(twoPoints);
        QVERIFY(setMasks(QString(R"({"version":1,"list":[%1]})").arg(brushOf(good))));
        QVERIFY(loadCatalog(catalog).error.isEmpty());
        QVERIFY(setMasks(QString(R"({"version":1,"list":[%1]})").arg(brushOf(""))));
        QVERIFY(loadCatalog(catalog).error.isEmpty());
        const QStringList malformed{
            R"({"type":"brush"})", R"({"type":"brush","strokes":{}})", R"({"type":"brush","strokes":[],"x":1})",
            R"({"type":"brush","strokes":[1]})"};
        const QStringList badStrokes{
            // Points: not a string, not base64, not canonical base64, no points, more than the cap
            // allows, a varint cut short, one too long, one with a needless last group, a coordinate
            // past 2 or below -1, and a byte after the last point.
            strokeOf(R"([[0.1,0.2]])"), strokeOf(quoted("!!!!")),
            strokeOf(quoted(QString::fromLatin1(varints({2, 2, 2, 4, 4}).toBase64()).remove('='))),
            strokeOf(quoted(QString::fromLatin1(varints({1, 2, 2}).toBase64()) + "\\n")),
            strokeOf(base64(varints({0}))), strokeOf(base64(varints({20001, 2, 2}))),
            strokeOf(base64(varints({1, 2}) + QByteArray("\x82", 1))),
            strokeOf(base64(varints({1}) + QByteArray("\x82\x80\x80\x80\x80\x00", 6) + varints({2}))),
            strokeOf(base64(varints({1}) + QByteArray("\x82\x00", 2) + varints({2}))),
            strokeOf(base64(varints({1, zigzag(200001), 2}))), strokeOf(base64(varints({1, zigzag(-100001), 2}))),
            strokeOf(base64(varints({2, 2, 2, zigzag(300000), 0}))),
            strokeOf(base64(varints({1, 2, 2, 0}))),
            // The other fields.
            strokeOf(twoPoints, R"("size":0,"feather":50,"flow":100,"mode":"paint")"),
            strokeOf(twoPoints, R"("size":2,"feather":50,"flow":100,"mode":"paint")"),
            strokeOf(twoPoints, R"("size":"0.1","feather":50,"flow":100,"mode":"paint")"),
            strokeOf(twoPoints, R"("size":0.05,"feather":50.5,"flow":100,"mode":"paint")"),
            strokeOf(twoPoints, R"("size":0.05,"feather":101,"flow":100,"mode":"paint")"),
            strokeOf(twoPoints, R"("size":0.05,"feather":50,"flow":0,"mode":"paint")"),
            strokeOf(twoPoints, R"("size":0.05,"feather":50,"flow":101,"mode":"paint")"),
            strokeOf(twoPoints, R"("size":0.05,"feather":50,"flow":100,"mode":"smudge")"),
            strokeOf(twoPoints, R"("size":0.05,"feather":50,"flow":100)"),
            strokeOf(twoPoints, R"("size":0.05,"feather":50,"flow":100,"mode":"paint","x":1)")};
        // The edges of what is allowed read: -1 and 2, and differences the whole range across.
        QVERIFY(setMasks(QString(R"({"version":1,"list":[%1]})")
                             .arg(brushOf(strokeOf(quoted(encoded({{-1, 2}, {2, -1}, {0.5, 0.5}})))))));
        {
            const auto loaded = loadCatalog(catalog);
            QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
            QCOMPARE(loaded.photos.value(0).edits.masks[0].strokes[0].points,
                     (std::vector<QPointF>{{-1, 2}, {2, -1}, {0.5, 0.5}}));
        }
        QStringList cases;
        for (const QString &component : malformed)
            cases << QString(R"({"version":1,"list":[{"id":"a","name":"Brush","invert":false,"component":%1,"local":{}}]})").arg(component);
        for (const QString &stroke : badStrokes)
            cases << QString(R"({"version":1,"list":[%1]})").arg(brushOf(QString(good) + "," + stroke));
        for (const QString &bad : cases) {
            QVERIFY(setMasks(bad));
            QVERIFY2(loadCatalog(catalog).error == QString("The catalog contains an invalid photo record."), qPrintable(bad));
        }
        // The cap: every brush point of the photo together.
        const auto pointsOf = [&](int count) {
            std::vector<QPointF> points;
            for (int i = 0; i < count; ++i)
                points.push_back({i % 1000 / 1000.0, 0.5});
            return strokeOf(quoted(encoded(points)), R"("size":0.01,"feather":50,"flow":100,"mode":"paint")");
        };
        const int half = Adjustments::Mask::MaxBrushPoints / 2;
        QVERIFY(setMasks(QString(R"({"version":1,"list":[%1,%2]})").arg(brushOf(pointsOf(half)), brushOf(pointsOf(half), "b"))));
        {
            const auto loaded = loadCatalog(catalog);
            QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
            QCOMPARE(loaded.photos.value(0).edits.brushPoints(), Adjustments::Mask::MaxBrushPoints);
        }
        QVERIFY(setMasks(QString(R"({"version":1,"list":[%1,%2]})")
                             .arg(brushOf(pointsOf(half)), brushOf(pointsOf(half) + "," + pointsOf(1), "b"))));
        QCOMPARE(loadCatalog(catalog).error, QString("The catalog contains an invalid photo record."));
        // And the writer never stores past it.
        Adjustments over;
        Adjustments::Mask full = brush;
        full.strokes = {paint};
        full.strokes[0].points.assign(half, QPointF(0.5, 0.5));
        over.masks = {full, full, full};
        over.masks[1].id = "5";
        over.masks[2].id = "6";
        Adjustments reread;
        QVERIFY(readCatalogRecipe(catalogRecipe(over), QSize(40, 24), reread));
        QCOMPARE(reread.masks.size(), std::size_t(2));

        // The rendering work too (review of #213): long jumps at a tiny brush, too many pieces, and
        // thousands of points under the largest brush, too much coverage, are refused within the
        // points cap, by the reader and the writer alike; painting's share of each reads.
        const auto strokeAt = [&](const std::vector<QPointF> &points, double size) {
            return strokeOf(quoted(encoded(points)),
                            QString(R"("size":%1,"feather":50,"flow":100,"mode":"paint")").arg(size));
        };
        std::vector<QPointF> jumps, spot(5000, QPointF(0.5, 0.5)), painted;
        for (int i = 0; i < Adjustments::Mask::MaxBrushPoints; ++i) {
            jumps.push_back(i % 2 ? QPointF(1, 1) : QPointF(0, 0));
            // Half a radius apart, back and forth across the photo.
            painted.push_back({0.1 + 0.8 * std::abs(std::fmod(i * 0.0025 * 0.5 / 0.8, 2.0) - 1), 0.5});
        }
        for (const auto &[points, size, reads] : std::vector<std::tuple<std::vector<QPointF>, double, bool>>{
                 {jumps, 0.001, false}, {spot, 1, false}, {painted, 0.0025, true},
                 {std::vector<QPointF>(4800, QPointF(0.5, 0.5)), 0.25, true}}) {
            QVERIFY(setMasks(QString(R"({"version":1,"list":[%1]})").arg(brushOf(strokeAt(points, size)))));
            QCOMPARE(loadCatalog(catalog).error.isEmpty(), reads);
            Adjustments edits;
            edits.masks = {brush};
            edits.masks[0].strokes = {paint};
            edits.masks[0].strokes[0].points = points;
            edits.masks[0].strokes[0].size = size;
            QCOMPARE(edits.masks[0].valid(), reads);
            QVERIFY(readCatalogRecipe(catalogRecipe(edits), QSize(40, 24), reread));
            QCOMPARE(reread.masks.size(), std::size_t(reads ? 1 : 0));
        }
        // Across a photo's masks: two of 2,500 dabs of the largest brush each, together too many.
        const QString dabs = strokeAt(std::vector<QPointF>(2500, QPointF(0.5, 0.5)), 0.25);
        QVERIFY(setMasks(QString(R"({"version":1,"list":[%1,%2]})").arg(brushOf(dabs), brushOf(dabs, "b"))));
        QCOMPARE(loadCatalog(catalog).error, QString("The catalog contains an invalid photo record."));
        Adjustments heavy;
        heavy.masks = {brush, brush};
        heavy.masks[1].id = "5";
        for (auto &mask : heavy.masks) {
            mask.strokes = {paint};
            mask.strokes[0].points.assign(2500, QPointF(0.5, 0.5));
            mask.strokes[0].size = 0.25;
            QVERIFY(mask.valid());
        }
        QVERIFY(readCatalogRecipe(catalogRecipe(heavy), QSize(40, 24), reread));
        QCOMPARE(reread.masks.size(), std::size_t(1));
    }

    void storesRangeMasks() {
        // Issue #22 slice 3: luminance and color range masks round trip through the record, history,
        // and snapshots, at mask version 1, and malformed ones make the record invalid.
        QTemporaryDir dir;
        const auto catalog = dir.filePath("catalog.sqlite3");
        CatalogPhoto photo{"ranged", dir.filePath("ranged.png"), QSize(40, 24), {}, dir.path()};
        Adjustments::Mask luminance;
        luminance.id = "1";
        luminance.name = "Luminance 1";
        luminance.kind = Adjustments::Mask::Luminance;
        luminance.low = 12;
        luminance.high = 80;
        luminance.lowSmoothness = 0;
        luminance.highSmoothness = 100;
        luminance.local[Adjustments::Mask::LocalExposure] = -20;
        Adjustments::Mask color;
        color.id = "2";
        color.name = "Color 1";
        color.kind = Adjustments::Mask::Color;
        color.invert = true;
        color.samples = {{53.24, 80.09, 67.2}, {0, -128, 128}, {100, 0.01, -0.5}};
        color.amount = 0;
        color.local[Adjustments::Mask::LocalSaturation] = 40;
        Adjustments::Mask unsampled = color;
        unsampled.id = "3";
        unsampled.name = "Color 2";
        unsampled.samples.clear();
        unsampled.amount = 100;
        photo.edits.masks = {luminance, color, unsampled};
        Adjustments before = photo.edits;
        before.masks.pop_back();
        photo.history = CatalogHistory{{Adjustments{}, before, photo.edits}, 2};
        photo.snapshots = QList<CatalogSnapshot>{{"s1", "Two ranges", before, "2026-12-14T10:00:00Z"}};
        QVERIFY(loadCatalog(catalog).error.isEmpty());
        QVERIFY(saveCatalog(catalog, {photo}, "ranged").isEmpty());
        const auto list = QJsonDocument::fromJson(sqlValue(catalog, "SELECT recipe FROM photos WHERE id = 'ranged'")
                                                      .toString().toUtf8())
                              .object().value("masks").toObject().value("list").toArray();
        QCOMPARE(list[0].toObject().value("component").toObject(),
                 QJsonObject({{"type", "luminance"}, {"low", 12}, {"high", 80}, {"lowSmoothness", 0}, {"highSmoothness", 100}}));
        const auto colorComponent = list[1].toObject().value("component").toObject();
        QCOMPARE(colorComponent.keys(), (QStringList{"amount", "samples", "type"}));
        QCOMPARE(colorComponent.value("samples").toArray()[0].toArray(), (QJsonArray{53.24, 80.09, 67.2}));
        QCOMPARE(list[2].toObject().value("component").toObject().value("samples").toArray().size(), 0);
        {
            const auto loaded = loadCatalog(catalog);
            QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
            const auto &read = loaded.photos.value(0);
            QVERIFY(!read.masksUnknown);
            QVERIFY(read.edits == photo.edits);
            QVERIFY(read.history && read.history->steps == photo.history->steps);
            QVERIFY(read.snapshots && read.snapshots->value(0).edits == before);
        }
        const auto setMasks = [&](const QString &component) {
            return runSql(catalog, {QString(R"(UPDATE photos SET recipe = '{"rotation":0,"masks":{"version":1,"list":[)"
                                            R"({"id":"a","name":"Range","invert":false,"component":%1,"local":{"exposure":20}}]}}' WHERE id = 'ranged')")
                                        .arg(component)}).isEmpty();
        };
        for (const QString good : {R"({"type":"luminance","low":0,"high":0,"lowSmoothness":0,"highSmoothness":0})",
                                   R"({"type":"luminance","low":100,"high":100,"lowSmoothness":100,"highSmoothness":100})",
                                   R"({"type":"color","samples":[[0,0,0],[100,-128,128],[1,2,3],[4,5,6],[7,8,9]],"amount":100})"}) {
            QVERIFY(setMasks(good));
            QVERIFY2(loadCatalog(catalog).error.isEmpty(), qPrintable(good));
        }
        const QStringList malformed{
            // Luminance: a field missing or extra, not a whole number, off 0 to 100, low above high.
            R"({"type":"luminance","low":10,"high":90,"lowSmoothness":10})",
            R"({"type":"luminance","low":10,"high":90,"lowSmoothness":10,"highSmoothness":10,"x":1})",
            R"({"type":"luminance","low":10.5,"high":90,"lowSmoothness":10,"highSmoothness":10})",
            R"({"type":"luminance","low":"10","high":90,"lowSmoothness":10,"highSmoothness":10})",
            R"({"type":"luminance","low":-1,"high":90,"lowSmoothness":10,"highSmoothness":10})",
            R"({"type":"luminance","low":10,"high":101,"lowSmoothness":10,"highSmoothness":10})",
            R"({"type":"luminance","low":10,"high":90,"lowSmoothness":101,"highSmoothness":10})",
            R"({"type":"luminance","low":10,"high":90,"lowSmoothness":10,"highSmoothness":-5})",
            R"({"type":"luminance","low":60,"high":50,"lowSmoothness":10,"highSmoothness":10})",
            // Color: no samples key or amount, an extra key, more than 5 samples, a sample not three
            // numbers, off Lab's bounds, an amount off 0 to 100 or fractional.
            R"({"type":"color","amount":50})", R"({"type":"color","samples":[]})",
            R"({"type":"color","samples":[],"amount":50,"x":1})", R"({"type":"color","samples":{},"amount":50})",
            R"({"type":"color","samples":[[1,2,3],[1,2,3],[1,2,3],[1,2,3],[1,2,3],[1,2,3]],"amount":50})",
            R"({"type":"color","samples":[[1,2]],"amount":50})", R"({"type":"color","samples":[[1,2,3,4]],"amount":50})",
            R"({"type":"color","samples":[[1,2,"3"]],"amount":50})", R"({"type":"color","samples":[5],"amount":50})",
            R"({"type":"color","samples":[[-0.1,0,0]],"amount":50})", R"({"type":"color","samples":[[100.1,0,0]],"amount":50})",
            R"({"type":"color","samples":[[50,128.5,0]],"amount":50})", R"({"type":"color","samples":[[50,0,-129]],"amount":50})",
            R"({"type":"color","samples":[[50,0,1e999]],"amount":50})",
            R"({"type":"color","samples":[[50,0,0]],"amount":101})", R"({"type":"color","samples":[[50,0,0]],"amount":-1})",
            R"({"type":"color","samples":[[50,0,0]],"amount":50.5})"};
        for (const QString &bad : malformed) {
            QVERIFY(setMasks(bad));
            QVERIFY2(loadCatalog(catalog).error == QString("The catalog contains an invalid photo record."), qPrintable(bad));
        }
        // The writer stores only what the reader takes.
        Adjustments over;
        auto six = color;
        six.samples.assign(6, {50, 0, 0});
        auto crossed = luminance;
        crossed.id = "9";
        crossed.low = 90;
        over.masks = {six, crossed, luminance};
        Adjustments reread;
        QVERIFY(readCatalogRecipe(catalogRecipe(over), QSize(40, 24), reread));
        QCOMPARE(reread.masks.size(), std::size_t(1));
        QCOMPARE(reread.masks[0].id, QString("1"));
    }

    // A coverage map as the recipe stores it: base64 of a PNG of image.
    static QString pngBase64(const QImage &image) {
        QByteArray bytes;
        QBuffer buffer(&bytes);
        buffer.open(QIODevice::WriteOnly);
        image.save(&buffer, "PNG");
        return QString::fromLatin1(bytes.toBase64());
    }

    void storesLensBlur() {
        // Issue #25: lens blur's depth map, model, and settings round trip through the record,
        // history, and snapshots; an edit without it writes no key; and a malformed one makes the
        // record invalid.
        QTemporaryDir dir;
        const auto catalog = dir.filePath("catalog.sqlite3");
        CatalogPhoto photo{"blurred", dir.filePath("blurred.png"), QSize(40, 24), {}, dir.path()};
        QImage map(40, 24, QImage::Format_Grayscale8);
        for (int y = 0; y < map.height(); ++y)
            for (int x = 0; x < map.width(); ++x)
                map.scanLine(y)[x] = uchar(x * 6);
        const QString sha(64, 'b');
        Adjustments::LensBlur blur;
        blur.map = map;
        blur.model = "depth-anything-v2-small";
        blur.modelSha256 = sha;
        blur.amount = 70;
        blur.focus = 85;
        blur.range = 12;
        blur.transition = 40;
        QVERIFY(blur.valid());
        photo.edits.lensBlur = blur;
        photo.history = CatalogHistory{{Adjustments{}, photo.edits}, 1};
        photo.snapshots = QList<CatalogSnapshot>{{"s1", "Blurred", photo.edits, "2026-12-16T10:00:00Z"}};
        QVERIFY(loadCatalog(catalog).error.isEmpty());
        QVERIFY(saveCatalog(catalog, {photo}, "blurred").isEmpty());
        const auto stored = QJsonDocument::fromJson(sqlValue(catalog, "SELECT recipe FROM photos WHERE id = 'blurred'")
                                                        .toString().toUtf8()).object().value("lensBlur").toObject();
        QCOMPARE(stored.keys(), (QStringList{"amount", "focus", "map", "model", "modelSha256", "range", "transition"}));
        QCOMPARE(stored.value("amount").toInt(), 70);
        QCOMPARE(stored.value("focus").toInt(), 85);
        {
            const auto loaded = loadCatalog(catalog);
            QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
            const auto &read = loaded.photos.value(0);
            QVERIFY(read.edits == photo.edits);
            QCOMPARE(read.edits.lensBlur.map, map);
            QVERIFY(read.history && read.history->steps == photo.history->steps);
            QVERIFY(read.snapshots && read.snapshots->value(0).edits == photo.edits);
        }
        // No map, no key: an edit without lens blur writes the recipe it did before.
        QVERIFY(!catalogRecipe(Adjustments{}).contains("lensBlur"));
        // The same map always writes the same recipe.
        QCOMPARE(catalogRecipe(photo.edits), catalogRecipe(photo.edits));

        const QJsonObject good = QJsonDocument::fromJson(catalogRecipe(photo.edits).toUtf8()).object();
        const auto with = [&](const std::function<void(QJsonObject &)> &change) {
            QJsonObject recipe = good;
            QJsonObject value = recipe.value("lensBlur").toObject();
            change(value);
            recipe.insert("lensBlur", value);
            return QString::fromUtf8(QJsonDocument(recipe).toJson(QJsonDocument::Compact));
        };
        Adjustments back;
        QVERIFY(readCatalogRecipe(with([](QJsonObject &) {}), QSize(40, 24), back));
        QVERIFY(back.lensBlur == blur);
        QImage tooLarge(513, 4, QImage::Format_Grayscale8);
        tooLarge.fill(0);
        const QList<std::function<void(QJsonObject &)>> malformed{
            [](QJsonObject &v) { v.remove("map"); },
            [](QJsonObject &v) { v.insert("extra", 1); },
            [](QJsonObject &v) { v.insert("amount", 101); },
            [](QJsonObject &v) { v.insert("focus", -1); },
            [](QJsonObject &v) { v.insert("range", 10.5); },
            [](QJsonObject &v) { v.insert("transition", "30"); },
            [](QJsonObject &v) { v.insert("model", "bad model"); },
            [](QJsonObject &v) { v.insert("modelSha256", QString(64, 'G')); },
            [](QJsonObject &v) { v.insert("map", "not base64!"); },
            [&](QJsonObject &v) {
                QByteArray png;
                QBuffer buffer(&png);
                buffer.open(QIODevice::WriteOnly);
                tooLarge.save(&buffer, "PNG");
                v.insert("map", QString::fromLatin1(png.toBase64()));
            },
        };
        for (int i = 0; i < malformed.size(); ++i)
            QVERIFY2(!readCatalogRecipe(with(malformed[i]), QSize(40, 24), back), qPrintable(QString::number(i)));
        QJsonObject notObject = good;
        notObject.insert("lensBlur", 3);
        QVERIFY(!readCatalogRecipe(QString::fromUtf8(QJsonDocument(notObject).toJson(QJsonDocument::Compact)),
                                   QSize(40, 24), back));
    }

    void storesLensBlurBrushes() {
        // Issue #25 slice 2: the brushes' strokes are a top-level key of their own beside lensBlur,
        // written only with strokes, its points on the brush grid; they round trip, lensBlur reads as
        // it did, and a malformed key, or one without lensBlur, makes the record invalid.
        Adjustments edits;
        QImage map(40, 24, QImage::Format_Grayscale8);
        map.fill(90);
        edits.lensBlur.map = map;
        edits.lensBlur.model = "depth-anything-v2-small";
        edits.lensBlur.modelSha256 = QString(64, 'c');
        QVERIFY(!catalogRecipe(edits).contains("lensBlurBrush"));
        Adjustments::Mask::Stroke stroke;
        stroke.points = {{0.25, 0.5}, {0.300004, 0.52}};
        stroke.size = 0.05;
        stroke.feather = 40;
        stroke.flow = 80;
        Adjustments::Mask::Stroke erase = stroke;
        erase.erase = true;
        edits.lensBlur.focusBrush.strokes = {stroke, erase};
        edits.lensBlur.blurBrush.strokes = {stroke};
        QVERIFY(edits.lensBlur.valid());
        const QString recipe = catalogRecipe(edits);
        const QJsonObject object = QJsonDocument::fromJson(recipe.toUtf8()).object();
        QCOMPARE(object.value("lensBlur").toObject().size(), 7);
        const QJsonObject brush = object.value("lensBlurBrush").toObject();
        QCOMPARE(brush.keys(), (QStringList{"blur", "focus"}));
        QCOMPARE(brush.value("focus").toArray().size(), 2);
        QCOMPARE(brush.value("focus").toArray()[1].toObject().value("mode").toString(), QString("erase"));
        Adjustments back;
        QVERIFY(readCatalogRecipe(recipe, QSize(40, 24), back));
        QCOMPARE(back.lensBlur.focusBrush.strokes.size(), std::size_t(2));
        QCOMPARE(back.lensBlur.focusBrush.strokes[0].points[1], QPointF(0.3, 0.52));
        QCOMPARE(back.lensBlur.blurBrush.strokes[0].flow, 80);
        QCOMPARE(catalogRecipe(back), recipe);
        // Slice 1's reading: the same lensBlur, the brushes aside.
        QJsonObject withoutBrush = object;
        withoutBrush.remove("lensBlurBrush");
        Adjustments older;
        QVERIFY(readCatalogRecipe(QString::fromUtf8(QJsonDocument(withoutBrush).toJson(QJsonDocument::Compact)),
                                  QSize(40, 24), older));
        QVERIFY(!older.lensBlur.brushed());
        QCOMPARE(older.lensBlur.map, map);

        const auto with = [&](const std::function<void(QJsonObject &)> &change) {
            QJsonObject changed = object;
            change(changed);
            return QString::fromUtf8(QJsonDocument(changed).toJson(QJsonDocument::Compact));
        };
        const auto inBrush = [&](const std::function<void(QJsonObject &)> &change) {
            return with([&](QJsonObject &recipe) {
                QJsonObject value = recipe.value("lensBlurBrush").toObject();
                change(value);
                recipe.insert("lensBlurBrush", value);
            });
        };
        const QList<QString> malformed{
            with([](QJsonObject &r) { r.remove("lensBlur"); }),
            with([](QJsonObject &r) { r.insert("lensBlurBrush", 3); }),
            inBrush([](QJsonObject &v) { v.remove("blur"); }),
            inBrush([](QJsonObject &v) { v.insert("extra", QJsonArray{}); }),
            inBrush([](QJsonObject &v) { v.insert("focus", QJsonArray{}); v.insert("blur", QJsonArray{}); }),
            inBrush([](QJsonObject &v) { v.insert("focus", "strokes"); }),
            inBrush([](QJsonObject &v) {
                QJsonArray strokes = v.value("blur").toArray();
                QJsonObject first = strokes[0].toObject();
                first.insert("mode", "smudge");
                strokes[0] = first;
                v.insert("blur", strokes);
            }),
            inBrush([](QJsonObject &v) {
                QJsonArray strokes = v.value("blur").toArray();
                QJsonObject first = strokes[0].toObject();
                first.insert("size", 5.0);
                strokes[0] = first;
                v.insert("blur", strokes);
            }),
        };
        for (int i = 0; i < malformed.size(); ++i)
            QVERIFY2(!readCatalogRecipe(malformed[i], QSize(40, 24), back), qPrintable(QString::number(i)));
        // Past the brush's limits, across both brushes: refused.
        Adjustments::Mask::Stroke many;
        many.points.assign(std::size_t(Adjustments::Mask::MaxBrushPoints / 2 + 1), QPointF(0.5, 0.5));
        Adjustments heavy = edits;
        heavy.lensBlur.focusBrush.strokes = {many};
        heavy.lensBlur.blurBrush.strokes = {many};
        QVERIFY(heavy.lensBlur.focusBrush.valid());
        QVERIFY(!heavy.lensBlur.valid());
        // Such a brush isn't written, and the map stays.
        const QJsonObject heavyRecipe = QJsonDocument::fromJson(catalogRecipe(heavy).toUtf8()).object();
        QVERIFY(heavyRecipe.contains("lensBlur"));
        QVERIFY(!heavyRecipe.contains("lensBlurBrush"));
    }

    void storesAutoMasks() {
        // Issue #23: a subject mask's coverage map and its model round trip through the record,
        // history, and snapshots at mask version 1 (version 2 when combined), a later selection reads
        // as a newer mask, and malformed ones make the record invalid.
        QTemporaryDir dir;
        const auto catalog = dir.filePath("catalog.sqlite3");
        CatalogPhoto photo{"subject", dir.filePath("subject.png"), QSize(40, 24), {}, dir.path()};
        QImage map(40, 24, QImage::Format_Grayscale8);
        for (int y = 0; y < map.height(); ++y)
            for (int x = 0; x < map.width(); ++x)
                map.scanLine(y)[x] = uchar((x * 7 + y * 13) % 256);
        const QString sha(64, 'a');
        Adjustments::Mask subject;
        subject.id = "1";
        subject.name = "Subject 1";
        subject.kind = Adjustments::Mask::Auto;
        subject.coverage = map;
        subject.model = "isnet-general-use";
        subject.modelSha256 = sha;
        subject.local[Adjustments::Mask::LocalExposure] = 30;
        QVERIFY(subject.valid());
        photo.edits.masks = {subject};
        Adjustments before = photo.edits;
        before.masks.clear();
        photo.history = CatalogHistory{{before, photo.edits}, 1};
        photo.snapshots = QList<CatalogSnapshot>{{"s1", "Subject", photo.edits, "2026-12-15T10:00:00Z"}};
        QVERIFY(loadCatalog(catalog).error.isEmpty());
        QVERIFY(saveCatalog(catalog, {photo}, "subject").isEmpty());
        const auto masksValue = QJsonDocument::fromJson(sqlValue(catalog, "SELECT recipe FROM photos WHERE id = 'subject'")
                                                            .toString().toUtf8())
                                    .object().value("masks").toObject();
        QCOMPARE(masksValue.value("version").toInt(), 1);
        const auto component = masksValue.value("list").toArray()[0].toObject().value("component").toObject();
        QCOMPARE(component.keys(), (QStringList{"map", "model", "modelSha256", "select", "type"}));
        QCOMPARE(component.value("type").toString(), QString("auto"));
        QCOMPARE(component.value("select").toString(), QString("subject"));
        QCOMPARE(component.value("model").toString(), QString("isnet-general-use"));
        QCOMPARE(component.value("modelSha256").toString(), sha);
        {
            const auto loaded = loadCatalog(catalog);
            QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
            const auto &read = loaded.photos.value(0);
            QVERIFY(!read.masksUnknown);
            QVERIFY(read.edits == photo.edits);
            QCOMPARE(read.edits.masks[0].coverage, map);
            QCOMPARE(read.edits.masks[0].coverage.format(), QImage::Format_Grayscale8);
            QVERIFY(read.history && read.history->steps == photo.history->steps);
            QVERIFY(read.snapshots && read.snapshots->value(0).edits == photo.edits);
            // The steps and snapshot share one decoded map, not a copy each (review of #220).
            QCOMPARE(read.history->steps[1].masks[0].coverage.cacheKey(), read.edits.masks[0].coverage.cacheKey());
            QCOMPARE(read.snapshots->value(0).edits.masks[0].coverage.cacheKey(),
                     read.edits.masks[0].coverage.cacheKey());
        }
        // A subject's map at the largest size is compressed: its recipe stays a few KB (review of #220).
        {
            QImage figure(512, 341, QImage::Format_Grayscale8);
            for (int y = 0; y < figure.height(); ++y)
                for (int x = 0; x < figure.width(); ++x)
                    figure.scanLine(y)[x] = std::hypot(x - 256, (y - 170) * 1.5) < 120 ? 255 : 0;
            Adjustments large;
            large.masks = {subject};
            large.masks[0].coverage = figure;
            const QString recipe = catalogRecipe(large);
            QVERIFY2(recipe.size() < 4096, qPrintable(QString::number(recipe.size())));
            Adjustments back;
            QVERIFY(readCatalogRecipe(recipe, QSize(40, 24), back));
            QCOMPARE(back.masks[0].coverage, figure);
        }
        // The same map always writes the same recipe.
        QCOMPARE(catalogRecipe(photo.edits), catalogRecipe(photo.edits));
        // Corrected with a brush subtracted: version 2, read back the same.
        Adjustments corrected = photo.edits;
        Adjustments::Mask::Part brush;
        brush.mode = Adjustments::Mask::Subtract;
        brush.component.kind = Adjustments::Mask::Brush;
        Adjustments::Mask::Stroke stroke;
        stroke.points = {{0.2, 0.3}, {0.4, 0.3}};
        brush.component.strokes = {stroke};
        corrected.masks[0].moreParts = {brush};
        Adjustments reread;
        QVERIFY(readCatalogRecipe(catalogRecipe(corrected), QSize(40, 24), reread));
        QVERIFY(reread.masks == corrected.masks);
        QCOMPARE(QJsonDocument::fromJson(catalogRecipe(corrected).toUtf8()).object().value("masks").toObject()
                     .value("version").toInt(), 2);

        const auto setMasks = [&](const QString &component) {
            return runSql(catalog, {QString(R"(UPDATE photos SET recipe = '{"rotation":0,"masks":{"version":1,"list":[)"
                                            R"({"id":"a","name":"Subject","invert":false,"component":%1,"local":{"exposure":20}}]}}' WHERE id = 'subject')")
                                        .arg(component)}).isEmpty();
        };
        // A JSON string's quotes.
        const QString quote = QStringLiteral("\"");
        const QString png = pngBase64(map);
        const auto autoComponent = [&](const QString &select, const QString &model, const QString &hash,
                                       const QString &mapValue) {
            return QString(R"({"type":"auto","select":%1,"model":%2,"modelSha256":%3,"map":%4})")
                .arg(select, model, hash, mapValue);
        };
        const QString goodSelect = R"("subject")", goodModel = R"("isnet-general-use")",
                      goodHash = quote + sha + quote, goodMap = quote + png + quote;
        // A map of one pixel, and one at the largest size.
        QImage one(1, 1, QImage::Format_Grayscale8);
        one.fill(255);
        QImage largest(512, 300, QImage::Format_Grayscale8);
        largest.fill(7);
        for (const QString &mapValue : {goodMap, quote + pngBase64(one) + quote, quote + pngBase64(largest) + quote}) {
            QVERIFY(setMasks(autoComponent(goodSelect, goodModel, goodHash, mapValue)));
            const auto loaded = loadCatalog(catalog);
            QVERIFY2(loaded.error.isEmpty() && !loaded.photos.value(0).masksUnknown, qPrintable(mapValue.left(40)));
        }
        // The sky (slice 2) and people (slice 3) are selections this build knows, read and written
        // back as they were.
        for (const auto &[select, id] : {std::pair<QString, QString>("sky", "skyseg"),
                                         std::pair<QString, QString>("people", "u2net_human_seg")}) {
            const QString sky = autoComponent('"' + select + '"', '"' + id + '"', goodHash, goodMap);
            QVERIFY(setMasks(sky));
            const auto loaded = loadCatalog(catalog);
            QVERIFY2(loaded.error.isEmpty() && !loaded.photos.value(0).masksUnknown, qPrintable(loaded.error));
            QCOMPARE(loaded.photos.value(0).edits.masks.size(), std::size_t(1));
            const auto mask = loaded.photos.value(0).edits.masks[0];
            QCOMPARE(mask.kind, Adjustments::Mask::Auto);
            QCOMPARE(mask.select, select);
            QCOMPARE(mask.model, id);
            const auto written = QJsonDocument::fromJson(catalogRecipe(loaded.photos.value(0).edits).toUtf8())
                                     .object().value("masks").toObject().value("list").toArray().at(0).toObject()
                                     .value("component").toObject();
            QCOMPARE(written, QJsonDocument::fromJson(sky.toUtf8()).object());
        }
        // An object (slice 4) with its box, read and written back as it was.
        const auto objectComponent = [&](const QString &box) {
            return autoComponent(R"("object")", R"("mobilesam")", goodHash, goodMap).replace("}", R"(,"box":)" + box + "}");
        };
        {
            const QString object = objectComponent("[0.125,0.25,0.5,0.875]");
            QVERIFY(setMasks(object));
            const auto loaded = loadCatalog(catalog);
            QVERIFY2(loaded.error.isEmpty() && !loaded.photos.value(0).masksUnknown, qPrintable(loaded.error));
            const auto mask = loaded.photos.value(0).edits.masks[0];
            QCOMPARE(mask.select, QString("object"));
            QCOMPARE(mask.box, QRectF(QPointF(0.125, 0.25), QPointF(0.5, 0.875)));
            const auto written = QJsonDocument::fromJson(catalogRecipe(loaded.photos.value(0).edits).toUtf8())
                                     .object().value("masks").toObject().value("list").toArray().at(0).toObject()
                                     .value("component").toObject();
            QCOMPARE(written, QJsonDocument::fromJson(object.toUtf8()).object());
        }
        // A later Photo Lab's selection, even with other fields: kept as a newer mask, not an invalid record.
        for (const QString &newer : {autoComponent(R"("animals")", goodModel, goodHash, goodMap),
                                     QString(R"({"type":"auto","select":"animals","depth":[1,2],"map":{"tiles":3}})")}) {
            QVERIFY(setMasks(newer));
            const auto loaded = loadCatalog(catalog);
            QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
            QVERIFY(loaded.photos.value(0).masksUnknown && loaded.photos.value(0).edits.masks.empty());
        }
        QImage rgb(4, 4, QImage::Format_RGB32);
        rgb.fill(Qt::white);
        QImage wide(513, 4, QImage::Format_Grayscale8);
        wide.fill(0);
        QImage tall(4, 513, QImage::Format_Grayscale8);
        tall.fill(0);
        QImage sixteen = map.convertToFormat(QImage::Format_Grayscale16);
        QByteArray jpeg;
        {
            QBuffer buffer(&jpeg);
            buffer.open(QIODevice::WriteOnly);
            map.save(&buffer, "JPEG");
        }
        const QStringList malformed{
            // A field missing or extra, or not a string.
            QString(R"({"type":"auto","select":"subject","model":"m","modelSha256":%1})").arg(goodHash),
            autoComponent(goodSelect, goodModel, goodHash, goodMap).replace("}", R"(,"x":1})"),
            autoComponent("1", goodModel, goodHash, goodMap), autoComponent(goodSelect, "1", goodHash, goodMap),
            autoComponent(goodSelect, goodModel, "1", goodMap), autoComponent(goodSelect, goodModel, goodHash, "1"),
            // A model id with other characters, empty, or too long; a hash too short, uppercase, or not hex.
            autoComponent(goodSelect, R"("isnet general")", goodHash, goodMap),
            autoComponent(goodSelect, R"("")", goodHash, goodMap),
            autoComponent(goodSelect, quote + QString(65, 'm') + quote, goodHash, goodMap),
            autoComponent(goodSelect, goodModel, quote + QString(63, 'a') + quote, goodMap),
            autoComponent(goodSelect, goodModel, quote + QString(64, 'A') + quote, goodMap),
            autoComponent(goodSelect, goodModel, quote + QString(64, 'g') + quote, goodMap),
            // The map: not base64, not canonical, not a PNG, a PNG cut short, color, 16-bit, too wide or tall.
            autoComponent(goodSelect, goodModel, goodHash, R"("not base64!")"),
            autoComponent(goodSelect, goodModel, goodHash, quote + png + "\\n\""),
            autoComponent(goodSelect, goodModel, goodHash, quote + QString::fromLatin1(jpeg.toBase64()) + quote),
            autoComponent(goodSelect, goodModel, goodHash,
                          quote + QString::fromLatin1(QByteArray::fromBase64(png.toLatin1()).left(60).toBase64()) + quote),
            autoComponent(goodSelect, goodModel, goodHash, quote + pngBase64(rgb) + quote),
            autoComponent(goodSelect, goodModel, goodHash, quote + pngBase64(sixteen) + quote),
            autoComponent(goodSelect, goodModel, goodHash, quote + pngBase64(wide) + quote),
            autoComponent(goodSelect, goodModel, goodHash, quote + pngBase64(tall) + quote),
            autoComponent(goodSelect, goodModel, goodHash, R"("")"),
            // An object without its box, or a box that isn't one; a box on another selection.
            autoComponent(R"("object")", R"("mobilesam")", goodHash, goodMap), objectComponent("[0.1,0.2,0.3]"),
            objectComponent("[0.1,0.2,0.3,\"0.4\"]"), objectComponent("[0.5,0.2,0.4,0.6]"),
            objectComponent("[0.1,0.6,0.4,0.6]"), objectComponent("[-0.1,0.2,0.4,0.6]"),
            objectComponent("[0.1,0.2,1.5,0.6]"), objectComponent("{}"),
            autoComponent(goodSelect, goodModel, goodHash, goodMap).replace("}", R"(,"box":[0.1,0.2,0.3,0.4]})")};
        for (const QString &bad : malformed) {
            QVERIFY(setMasks(bad));
            QVERIFY2(loadCatalog(catalog).error == QString("The catalog contains an invalid photo record."),
                     qPrintable(bad.left(200)));
        }
        // At most four maps a photo: the writer keeps the first four masks, and the reader refuses five.
        Adjustments five;
        for (int i = 0; i < 5; ++i) {
            auto mask = subject;
            mask.id = QString::number(i + 1);
            five.masks.push_back(mask);
        }
        QVERIFY(!five.brushWithinLimits());
        QVERIFY(readCatalogRecipe(catalogRecipe(five), QSize(40, 24), reread));
        QCOMPARE(reread.masks.size(), std::size_t(4));
        QJsonObject recipe = QJsonDocument::fromJson(catalogRecipe(reread).toUtf8()).object();
        auto masksObject = recipe.value("masks").toObject();
        auto list = masksObject.value("list").toArray();
        auto extra = list[0].toObject();
        extra.insert("id", "5");
        list.append(extra);
        masksObject.insert("list", list);
        recipe.insert("masks", masksObject);
        QVERIFY(!readCatalogRecipe(QString::fromUtf8(QJsonDocument(recipe).toJson(QJsonDocument::Compact)),
                                   QSize(40, 24), reread));
    }

    // One mask of each kind (slice 4's version 1 golden and its version 2 parts).
    static std::vector<Adjustments::Mask> everyKind() {
        Adjustments::Mask linear;
        linear.id = "1";
        linear.name = "Sky";
        linear.start = {0.1, -0.25};
        linear.end = {0.5, 0.675};
        linear.local[Adjustments::Mask::LocalExposure] = -40;
        Adjustments::Mask radial;
        radial.id = "2";
        radial.name = "Face";
        radial.kind = Adjustments::Mask::Radial;
        radial.invert = true;
        radial.center = {0.3, 0.7};
        radial.radiusX = 0.21;
        radial.radiusY = 0.1;
        radial.angle = -33.5;
        radial.feather = 80;
        radial.local[Adjustments::Mask::LocalSaturation] = 100;
        Adjustments::Mask brush;
        brush.id = "3";
        brush.name = "Brush 1";
        brush.kind = Adjustments::Mask::Brush;
        Adjustments::Mask::Stroke stroke;
        stroke.points = {{0.25, 0.5}, {0.30001, 0.49999}, {0.4, 0.6}};
        stroke.size = 0.05;
        stroke.feather = 30;
        stroke.flow = 70;
        brush.strokes = {stroke};
        stroke.erase = true;
        stroke.points = {{0.3, 0.5}};
        brush.strokes.push_back(stroke);
        brush.local[Adjustments::Mask::LocalShadows] = 25;
        Adjustments::Mask luminance;
        luminance.id = "4";
        luminance.name = "Luminance 1";
        luminance.kind = Adjustments::Mask::Luminance;
        luminance.low = 12;
        luminance.high = 80;
        luminance.local[Adjustments::Mask::LocalContrast] = 10;
        Adjustments::Mask color;
        color.id = "5";
        color.name = "Color 1";
        color.kind = Adjustments::Mask::Color;
        color.samples = {{53.24, 80.09, 67.2}};
        color.amount = 30;
        color.local[Adjustments::Mask::LocalTint] = -5;
        return {linear, radial, brush, luminance, color};
    }

    void storesCombinedMasks() {
        // Issue #22 slice 4 (maintainer decision): masks with one part, none inverted on its own, are
        // written as mask version 1, byte for byte as before combining; a photo with any mask of more
        // parts, or a part inverted, is written as version 2, each mask's "parts" in place of its
        // "component". Both read back; malformed parts make the record invalid, and a part of a type
        // this build doesn't know reads as masks from a newer Photo Lab, kept as they are.
        using M = Adjustments::Mask;
        Adjustments plain;
        plain.masks = everyKind();
        // Written by the build before slice 4 (d81d9d5) for these masks.
        const QString golden = QStringLiteral(
            R"({"list":[{"component":{"end":[0.5,0.675],"start":[0.1,-0.25],"type":"linear"},"id":"1","invert":false,"local":{"exposure":-40},"name":"Sky"},)"
            R"({"component":{"angle":-33.5,"center":[0.3,0.7],"feather":80,"radiusX":0.21,"radiusY":0.1,"type":"radial"},"id":"2","invert":true,"local":{"saturation":100},"name":"Face"},)"
            R"({"component":{"strokes":[{"feather":30,"flow":70,"mode":"paint","points":"A9CGA6CNBpJOAZ6cAaKcAQ==","size":0.05},{"feather":30,"flow":70,"mode":"erase","points":"AeDUA6CNBg==","size":0.05}],"type":"brush"},"id":"3","invert":false,"local":{"shadows":25},"name":"Brush 1"},)"
            R"({"component":{"high":80,"highSmoothness":25,"low":12,"lowSmoothness":25,"type":"luminance"},"id":"4","invert":false,"local":{"contrast":10},"name":"Luminance 1"},)"
            R"({"component":{"amount":30,"samples":[[53.24,80.09,67.2]],"type":"color"},"id":"5","invert":false,"local":{"tint":-5},"name":"Color 1"}],"version":1})");
        const QString written = catalogRecipe(plain);
        QCOMPARE(QJsonDocument::fromJson(written.toUtf8()).object().value("masks").toObject(),
                 QJsonDocument::fromJson(golden.toUtf8()).object());
        QVERIFY2(written.contains("\"masks\":" + golden + ","), qPrintable(written));
        Adjustments read;
        QVERIFY(readCatalogRecipe(written, QSize(40, 24), read));
        QVERIFY(read == plain);

        // A mask of one part inverted alone is the mask inverted (review of #215): written as
        // version 1, the mask's invert flipped, and read back so.
        const auto masksOf = [](const QString &recipe) {
            return QJsonDocument::fromJson(recipe.toUtf8()).object().value("masks").toObject();
        };
        Adjustments alone = plain;
        alone.masks[3].partInvert = true;
        Adjustments folded = plain;
        folded.masks[3].invert = true;
        QCOMPARE(catalogRecipe(alone), catalogRecipe(folded));
        QCOMPARE(masksOf(catalogRecipe(alone)).value("version").toInt(), 1);
        // A part inverted in a mask of more parts is version 2, every mask with its parts.
        Adjustments inverted = plain;
        M::Part intersected;
        intersected.mode = M::Intersect;
        intersected.invert = true;
        intersected.component = plain.masks[0];
        inverted.masks[3].moreParts = {intersected};
        const auto stored = masksOf(catalogRecipe(inverted));
        QCOMPARE(stored.value("version").toInt(), 2);
        const auto list = stored.value("list").toArray();
        QCOMPARE(list.size(), 5);
        for (int i = 0; i < list.size(); ++i) {
            QCOMPARE(list[i].toObject().keys(), (QStringList{"id", "invert", "local", "name", "parts"}));
            QCOMPARE(list[i].toObject().value("parts").toArray().size(), i == 3 ? 2 : 1);
        }
        const auto golden1 = QJsonDocument::fromJson(golden.toUtf8()).object().value("list").toArray();
        QCOMPARE(list[0].toObject().value("parts").toArray()[0].toObject(),
                 QJsonObject({{"mode", "add"}, {"invert", false}, {"component", golden1[0].toObject().value("component")}}));
        QCOMPARE(list[3].toObject().value("parts").toArray()[1].toObject().value("invert"), QJsonValue(true));
        QVERIFY(readCatalogRecipe(catalogRecipe(inverted), QSize(40, 24), read));
        QVERIFY(read == inverted);
        // A hand-made version 2 mask of one inverted part reads as the mask inverted.
        QJsonObject oneInverted = stored;
        QJsonArray handList = oneInverted.value("list").toArray();
        QJsonObject fourth = handList[3].toObject();
        QJsonArray fourthParts = fourth.value("parts").toArray();
        QJsonObject onlyPart = fourthParts[0].toObject();
        onlyPart.insert("invert", true);
        fourth.insert("parts", QJsonArray{onlyPart});
        handList[3] = fourth;
        oneInverted.insert("list", handList);
        QJsonObject recipe = QJsonDocument::fromJson(catalogRecipe(plain).toUtf8()).object();
        recipe.insert("masks", oneInverted);
        QVERIFY(readCatalogRecipe(QString::fromUtf8(QJsonDocument(recipe).toJson(QJsonDocument::Compact)), QSize(40, 24), read));
        QVERIFY(read == folded);

        // Three parts of every kind, through the record, history, and snapshots.
        QTemporaryDir dir;
        const auto catalog = dir.filePath("catalog.sqlite3");
        CatalogPhoto photo{"combined", dir.filePath("combined.png"), QSize(40, 24), {}, dir.path()};
        auto masks = everyKind();
        auto mask = masks[2];
        for (const int k : {3, 4, 0, 1}) {
            M::Part part;
            part.mode = k == 3 ? M::Intersect : k == 4 ? M::Subtract : M::Add;
            part.invert = k == 1;
            part.component = masks[k];
            mask.moreParts.push_back(part);
        }
        mask.invert = true;
        photo.edits.masks = {mask, masks[1]};
        Adjustments before = plain;
        photo.history = CatalogHistory{{Adjustments{}, before, photo.edits}, 2};
        photo.snapshots = QList<CatalogSnapshot>{{"s1", "Combined", photo.edits, "2026-12-14T10:00:00Z"}};
        QVERIFY(loadCatalog(catalog).error.isEmpty());
        QVERIFY(saveCatalog(catalog, {photo}, "combined").isEmpty());
        const auto record = QJsonDocument::fromJson(
            sqlValue(catalog, "SELECT recipe FROM photos WHERE id = 'combined'").toString().toUtf8()).object();
        const auto parts = record.value("masks").toObject().value("list").toArray()[0].toObject().value("parts").toArray();
        QCOMPARE(parts.size(), 5);
        QStringList modes;
        for (const auto &part : parts)
            modes << part.toObject().value("mode").toString() + (part.toObject().value("invert").toBool() ? "!" : "") + " " +
                         part.toObject().value("component").toObject().value("type").toString();
        QCOMPARE(modes, (QStringList{"add brush", "intersect luminance", "subtract color", "add linear", "add! radial"}));
        {
            const auto loaded = loadCatalog(catalog);
            QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
            const auto &got = loaded.photos.value(0);
            QVERIFY(!got.masksUnknown);
            QVERIFY(got.edits == photo.edits);
            QVERIFY(got.history && got.history->steps == photo.history->steps);
            QVERIFY(got.snapshots && got.snapshots->value(0).edits == photo.edits);
        }

        // Malformed: a version 2 mask's parts, each part, or its component.
        const QString radial = R"({"type":"radial","center":[0.5,0.5],"radiusX":0.2,"radiusY":0.2,"angle":0,"feather":50})";
        const auto setParts = [&](const QString &parts, const QString &key = "parts") {
            return runSql(catalog, {QString(R"(UPDATE photos SET recipe = '{"rotation":0,"masks":{"version":2,"list":[)"
                                            R"({"id":"a","name":"Parts","invert":false,"%2":%1,"local":{"exposure":20}}]}}' WHERE id = 'combined')")
                                        .arg(parts, key)}).isEmpty();
        };
        const auto partOf = [&](const QString &mode, const QString &invert = "false", const QString &component = {}) {
            return QString(R"({"mode":%1,"invert":%2,"component":%3})").arg(mode, invert, component.isEmpty() ? radial : component);
        };
        for (const QString &good : {QString("[%1]").arg(partOf("\"add\"")),
                                    QString("[%1,%2,%3]").arg(partOf("\"add\"", "true"), partOf("\"subtract\""), partOf("\"intersect\"", "true")),
                                    QString("[%1,%2]").arg(partOf("\"add\""), partOf("\"add\""))}) {
            QVERIFY(setParts(good));
            const auto loaded = loadCatalog(catalog);
            QVERIFY2(loaded.error.isEmpty() && !loaded.photos.value(0).masksUnknown, qPrintable(good));
        }
        QStringList eight, nine;
        for (int i = 0; i < 9; ++i)
            (i < 8 ? eight : nine) << partOf(i ? "\"intersect\"" : "\"add\"");
        nine = eight + nine;
        QVERIFY(setParts("[" + eight.join(",") + "]"));
        QVERIFY(loadCatalog(catalog).error.isEmpty());
        const QString invalid("The catalog contains an invalid photo record.");
        const QStringList malformed{
            // No parts, more than 8, not a list, a part not an object.
            "[]", "[" + nine.join(",") + "]", "{}", partOf("\"add\""), "[1]",
            // The first part not added; a mode not known or not a string.
            QString("[%1]").arg(partOf("\"subtract\"")), QString("[%1]").arg(partOf("\"intersect\"")),
            QString("[%1,%2]").arg(partOf("\"add\""), partOf("\"xor\"")), QString("[%1]").arg(partOf("1")),
            QString("[%1]").arg(partOf("\"Add\"")),
            // Invert not a boolean; a key missing or extra; a malformed component.
            QString("[%1]").arg(partOf("\"add\"", "1")),
            QString(R"([{"mode":"add","component":%1}])").arg(radial),
            QString(R"([{"mode":"add","invert":false}])"),
            QString(R"([{"mode":"add","invert":false,"component":%1,"x":1}])").arg(radial),
            QString("[%1]").arg(partOf("\"add\"", "false", R"({"type":"radial","center":[0.5,0.5]})")),
            QString("[%1]").arg(partOf("\"add\"", "false", "[]"))};
        for (const QString &bad : malformed) {
            QVERIFY(setParts(bad));
            QVERIFY2(loadCatalog(catalog).error == invalid, qPrintable(bad));
        }
        // A version 2 mask with a "component", or a version 1 mask with "parts".
        QVERIFY(setParts(radial, "component"));
        QCOMPARE(loadCatalog(catalog).error, invalid);
        QVERIFY(runSql(catalog, {QString(R"(UPDATE photos SET recipe = '{"rotation":0,"masks":{"version":1,"list":[)"
                                         R"({"id":"a","name":"Parts","invert":false,"parts":[%1],"local":{}}]}}' WHERE id = 'combined')")
                                     .arg(partOf("\"add\""))}).isEmpty());
        QCOMPARE(loadCatalog(catalog).error, invalid);
        // A part of a type this build doesn't know: kept, as a newer Photo Lab's masks; a malformed
        // part beside it still makes the record invalid.
        const QString depth = QString("[%1,%2]").arg(partOf("\"add\""), partOf("\"intersect\"", "false", R"({"type":"depth","near":1})"));
        QVERIFY(setParts(depth));
        {
            const auto loaded = loadCatalog(catalog);
            QVERIFY(loaded.error.isEmpty());
            QVERIFY(loaded.photos.value(0).masksUnknown && loaded.photos.value(0).edits.masks.empty());
            QVERIFY(loaded.photos.value(0).edits.unknownMasks.contains("depth"));
        }
        QVERIFY(setParts(QString("[%1,%2]").arg(partOf("\"add\"", "false", R"({"type":"depth","near":1})"), partOf("\"xor\""))));
        QCOMPARE(loadCatalog(catalog).error, invalid);

        // The brush limits count every part of every mask: two parts each with over half the points
        // are refused by the reader, and the writer leaves out the mask that would pass them.
        Adjustments::Mask::Stroke many;
        many.size = 0.001;
        for (int i = 0; i < M::MaxBrushPoints / 2 + 1; ++i)
            many.points.push_back({0.1 + i * 1e-5, 0.5});
        auto half = masks[2];
        half.strokes = {many};
        QVERIFY(half.valid());
        auto twice = half;
        twice.moreParts.push_back({M::Intersect, false, half});
        QVERIFY(!twice.valid());
        Adjustments over;
        over.masks = {twice};
        QVERIFY(!catalogRecipe(over).contains("\"masks\""));
        auto withRadial = masks[1];
        withRadial.moreParts.push_back({M::Add, false, half});
        over.masks = {withRadial, half};
        over.masks[1].id = "9";
        Adjustments kept;
        QVERIFY(readCatalogRecipe(catalogRecipe(over), QSize(40, 24), kept));
        QCOMPARE(kept.masks.size(), std::size_t(1));
        QVERIFY(kept.masks[0] == withRadial);
        // Written by hand past the writer, the reader refuses them.
        Adjustments a, b;
        a.masks = {withRadial};
        b.masks = {half};
        b.masks[0].id = "9";
        const auto first = masksOf(catalogRecipe(a)).value("list").toArray();
        const auto second = masksOf(catalogRecipe(b)).value("list").toArray()[0].toObject();
        QJsonObject secondParts = second;
        secondParts.remove("component");
        secondParts.insert("parts", QJsonArray{QJsonObject{{"mode", "add"}, {"invert", false}, {"component", second.value("component")}}});
        QJsonArray both = first;
        both.append(secondParts);
        const QString handMade = QString::fromUtf8(QJsonDocument(QJsonObject{{"version", 2}, {"list", both}}).toJson(QJsonDocument::Compact));
        QVERIFY(runSql(catalog, {QString("UPDATE photos SET recipe = '{\"rotation\":0,\"masks\":%1}' WHERE id = 'combined'").arg(handMade)}).isEmpty());
        QCOMPARE(loadCatalog(catalog).error, invalid);
    }

    void storesTheLensProfile() {
        QTemporaryDir dir;
        const auto catalog = dir.filePath("catalog.sqlite3");
        CatalogPhoto plain{"plain", dir.filePath("plain.png"), QSize(40, 24), {}, dir.path()};
        CatalogPhoto profiled{"profiled", dir.filePath("profiled.png"), QSize(40, 24), {}, dir.path()};
        profiled.edits.lensProfile = {"Canon", "Canon EF-S 18-55mm f/3.5-5.6 IS STM", 1.611, 1.613, 18.3, 3.5,
                                      {"rectilinear", 1.5, "poly5", {-0.0712345678901234, 0.00123456789012345},
                                       "poly3", {1.00012345678901, 0.999876543210987, 0, 1.2e-7, -3.4e-5, 5.6e-6},
                                       "pa", {-0.912345678901234, 0.6543210987654, -0.123456789012345}}};
        profiled.edits.values[Adjustments::LensDistortion] = 12;
        QVERIFY(profiled.edits.lensProfile.valid());
        QVERIFY(loadCatalog(catalog).error.isEmpty());
        QVERIFY(saveCatalog(catalog, {plain, profiled}, "plain").isEmpty());
        QVERIFY(!sqlValue(catalog, "SELECT recipe FROM photos WHERE id = 'plain'").toString().contains("lensProfile"));
        const auto stored = QJsonDocument::fromJson(
            sqlValue(catalog, "SELECT recipe FROM photos WHERE id = 'profiled'").toString().toUtf8()).object();
        QCOMPARE(stored.value("lensProfile").toObject().value("model").toString(), QString("Canon EF-S 18-55mm f/3.5-5.6 IS STM"));
        {
            const auto loaded = loadCatalog(catalog);
            QVERIFY(loaded.error.isEmpty());
            for (const auto &photo : loaded.photos) {
                if (photo.id == "profiled") {
                    QVERIFY(photo.edits == profiled.edits);
                    QCOMPARE(photo.edits.lensProfile.focalLength, 18.3);
                    QCOMPARE(photo.edits.lensProfile.cameraCropFactor, 1.613);
                    QCOMPARE(photo.edits.lensProfile.calibration.distortion, profiled.edits.lensProfile.calibration.distortion);
                } else {
                    QVERIFY(photo.edits.lensProfile.isEmpty());
                }
            }
        }
        const QString named = R"("maker":"Canon","model":"M","cropFactor":1,"cameraCropFactor":1,"focalLength":24)";
        const QString good = named + R"(,"aperture":4,"lensType":"rectilinear","aspectRatio":1.5)";
        const QString poly3 = R"("distortion":{"model":"poly3","terms":[0.01]})";
        for (const QString &bad : {QString("\"x\""), QString("{%1}").arg(named), QString("{%1}").arg(good),
                                   QString("{%1,%2,\"x\":1}").arg(good, poly3),
                                   QString("{%1,\"aperture\":\"4\"}").arg(named),
                                   QString("{%1,\"aperture\":-1,\"lensType\":\"rectilinear\",\"aspectRatio\":1.5,%2}").arg(named, poly3),
                                   QString(R"({"maker":"Canon","model":"","cropFactor":1,"cameraCropFactor":1,"focalLength":24,"aperture":4,"lensType":"rectilinear","aspectRatio":1.5,%1})").arg(poly3),
                                   QString(R"({"maker":3,"model":"M","cropFactor":1,"cameraCropFactor":1,"focalLength":24,"aperture":4,"lensType":"rectilinear","aspectRatio":1.5,%1})").arg(poly3),
                                   // Malformed numbers: an unknown model or lens type, the wrong
                                   // number of terms, a term that isn't a number or is too large, an
                                   // empty model, an extra key, a bad aspect ratio, vignetting
                                   // without an f-number.
                                   QString(R"({%1,"distortion":{"model":"poly9","terms":[0.01]}})").arg(good),
                                   QString(R"({%1,"distortion":{"model":"poly3","terms":[0.01,0.02]}})").arg(good),
                                   QString(R"({%1,"distortion":{"model":"poly3","terms":["0.01"]}})").arg(good),
                                   QString(R"({%1,"distortion":{"model":"poly3","terms":[1e9]}})").arg(good),
                                   QString(R"({%1,"distortion":{"model":"","terms":[]}})").arg(good),
                                   QString(R"({%1,"distortion":{"model":"poly3","terms":[0.01],"x":1}})").arg(good),
                                   QString(R"({%1,"distortion":{"model":"poly3"}})").arg(good),
                                   QString(R"({%1,"tca":{"model":"linear","terms":[1]}})").arg(good),
                                   QString(R"({%1,"aperture":4,"lensType":"pinhole","aspectRatio":1.5,%2})").arg(named, poly3),
                                   QString(R"({%1,"aperture":4,"lensType":"rectilinear","aspectRatio":0,%2})").arg(named, poly3),
                                   QString(R"({%1,"aperture":4,"lensType":"rectilinear",%2})").arg(named, poly3),
                                   QString(R"({%1,"aperture":0,"lensType":"rectilinear","aspectRatio":1.5,"vignetting":{"model":"pa","terms":[-0.5,0.2,-0.1]}})").arg(named)}) {
            QVERIFY(runSql(catalog, {QString("UPDATE photos SET recipe = '{\"rotation\":0,\"lensProfile\":%1}' "
                                             "WHERE id = 'profiled'").arg(bad)}).isEmpty());
            QVERIFY2(loadCatalog(catalog).error == QString("The catalog contains an invalid photo record."),
                     qPrintable(bad));
        }
        const auto profileOf = [&] {
            const auto loaded = loadCatalog(catalog);
            [&] { QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error)); }();
            for (const auto &photo : loaded.photos)
                if (photo.id == "profiled")
                    return photo.edits.lensProfile;
            return Adjustments::LensProfileChoice{};
        };
        // No aperture recorded is 0, and valid without vignetting.
        QVERIFY(runSql(catalog, {QString("UPDATE photos SET recipe = '{\"lensProfile\":{%1,\"aperture\":0,"
                                         "\"lensType\":\"rectilinear\",\"aspectRatio\":1.5,%2}}' "
                                         "WHERE id = 'profiled'").arg(named, poly3)}).isEmpty());
        QCOMPARE(profileOf().model, QString("M"));
        // Written before the numbers were stored: read as no profile, and the rest of the edit kept.
        QVERIFY(runSql(catalog, {QString("UPDATE photos SET recipe = '{\"rotation\":1,\"lensProfile\":{%1,\"aperture\":4}}' "
                                         "WHERE id = 'profiled'").arg(named)}).isEmpty());
        QVERIFY(profileOf().isEmpty());
    }

    // Issue #144: a camera profile is stored by its id and name only when one is chosen, read back
    // exactly, and a malformed one is an invalid record. A recipe without one reads as none.
    void storesTheCameraProfile() {
        QTemporaryDir dir;
        const auto catalog = dir.filePath("catalog.sqlite3");
        CatalogPhoto plain{"plain", dir.filePath("plain.png"), QSize(40, 24), {}, dir.path()};
        CatalogPhoto chosen{"chosen", dir.filePath("chosen.png"), QSize(40, 24), {}, dir.path()};
        const QString id = QString(64, 'f') + ".icc";
        chosen.edits.cameraProfile = {id, "Studio – Ünïcode"};
        QVERIFY(loadCatalog(catalog).error.isEmpty());
        QVERIFY(saveCatalog(catalog, {plain, chosen}, "plain").isEmpty());
        QVERIFY(!sqlValue(catalog, "SELECT recipe FROM photos WHERE id = 'plain'").toString().contains("cameraProfile"));
        {
        const auto loaded = loadCatalog(catalog);
        QVERIFY(loaded.error.isEmpty());
        QCOMPARE(loaded.photos.size(), 2);
        for (const auto &photo : loaded.photos) {
            if (photo.id == "chosen") {
                QCOMPARE(photo.edits.cameraProfile.id, id);
                QCOMPARE(photo.edits.cameraProfile.name, QString("Studio – Ünïcode"));
                QVERIFY(photo.edits == chosen.edits);
                QVERIFY(!(photo.edits == plain.edits));
            } else {
                QVERIFY(photo.edits.cameraProfile.isEmpty());
            }
        }
        }
        const QString longName(maximumCameraProfileName + 1, 'n');
        for (const QString &bad : {QString("\"x\""), QString("{\"id\":\"%1\"}").arg(id),
                                   QString("{\"id\":\"%1\",\"name\":3}").arg(id),
                                   QString("{\"id\":\"%1\",\"name\":\"a\",\"x\":1}").arg(id),
                                   QString("{\"id\":\"%1.dcp\",\"name\":\"a\"}").arg(QString(64, 'F')),
                                   QString("{\"id\":\"%1.icm\",\"name\":\"a\"}").arg(QString(64, 'a')),
                                   QString("{\"id\":\"../%1.dcp\",\"name\":\"a\"}").arg(QString(61, 'a')),
                                   QString("{\"id\":\"%1\",\"name\":\"%2\"}").arg(id, longName)}) {
            QVERIFY(runSql(catalog, {QString("UPDATE photos SET recipe = '{\"rotation\":0,\"cameraProfile\":%1}' "
                                             "WHERE id = 'chosen'").arg(bad)}).isEmpty());
            QVERIFY2(loadCatalog(catalog).error == QString("The catalog contains an invalid photo record."),
                     qPrintable(bad));
        }

        // Saving writes only what loading accepts: a bad id is left out, and a long name shortened.
        const auto other = dir.filePath("other.sqlite3");
        CatalogPhoto badId = plain, longNamed = chosen;
        badId.id = "badId";
        badId.edits.cameraProfile = {"../" + id, "a"};
        longNamed.id = "longNamed";
        longNamed.edits.cameraProfile.name = longName;
        QVERIFY(loadCatalog(other).error.isEmpty());
        QVERIFY(saveCatalog(other, {badId, longNamed}, "badId").isEmpty());
        const auto reloaded = loadCatalog(other);
        QVERIFY(reloaded.error.isEmpty());
        QCOMPARE(reloaded.photos.size(), 2);
        for (const auto &photo : reloaded.photos) {
            if (photo.id == "badId") {
                QVERIFY(photo.edits.cameraProfile.isEmpty());
            } else {
                QCOMPARE(photo.edits.cameraProfile.id, id);
                QCOMPARE(photo.edits.cameraProfile.name, longName.left(maximumCameraProfileName));
            }
        }
    }

    // Issue #144, slice 4: a look is stored by its id, name, and amount only when one is chosen, read
    // back exactly, and a malformed one is an invalid record; saving writes only what loading accepts.
    void storesTheLook() {
        QTemporaryDir dir;
        const auto catalog = dir.filePath("catalog.sqlite3");
        CatalogPhoto plain{"plain", dir.filePath("plain.png"), QSize(40, 24), {}, dir.path()};
        CatalogPhoto chosen{"chosen", dir.filePath("chosen.png"), QSize(40, 24), {}, dir.path()};
        const QString id = QString(64, 'e') + ".cube";
        chosen.edits.look = {id, "Fadé film", 35};
        QVERIFY(loadCatalog(catalog).error.isEmpty());
        QVERIFY(saveCatalog(catalog, {plain, chosen}, "plain").isEmpty());
        QVERIFY(!sqlValue(catalog, "SELECT recipe FROM photos WHERE id = 'plain'").toString().contains("look"));
        {
            const auto loaded = loadCatalog(catalog);
            QVERIFY(loaded.error.isEmpty());
            for (const auto &photo : loaded.photos) {
                if (photo.id == "chosen") {
                    QCOMPARE(photo.edits.look.id, id);
                    QCOMPARE(photo.edits.look.name, QString("Fadé film"));
                    QCOMPARE(photo.edits.look.amount, 35);
                    QVERIFY(photo.edits == chosen.edits);
                } else {
                    QVERIFY(photo.edits.look.isEmpty());
                }
            }
        }
        // The amount is part of the choice; with no look, it isn't.
        Adjustments a, b;
        a.look = b.look = {id, "x", 35};
        b.look.amount = 36;
        QVERIFY(!(a == b));
        a.look = {};
        b.look = {};
        b.look.amount = 5;
        QVERIFY(a == b);

        const QString longName(maximumLookName + 1, 'n');
        for (const QString &bad : {QString("\"x\""), QString("{\"id\":\"%1\",\"name\":\"a\"}").arg(id),
                                   QString("{\"id\":\"%1\",\"name\":\"a\",\"amount\":0}").arg(id),
                                   QString("{\"id\":\"%1\",\"name\":\"a\",\"amount\":101}").arg(id),
                                   QString("{\"id\":\"%1\",\"name\":\"a\",\"amount\":50.5}").arg(id),
                                   QString("{\"id\":\"%1\",\"name\":\"a\",\"amount\":\"50\"}").arg(id),
                                   QString("{\"id\":\"%1\",\"name\":3,\"amount\":50}").arg(id),
                                   QString("{\"id\":\"%1\",\"name\":\"a\",\"amount\":50,\"x\":1}").arg(id),
                                   QString("{\"id\":\"%1.dcp\",\"name\":\"a\",\"amount\":50}").arg(QString(64, 'a')),
                                   QString("{\"id\":\"%1.CUBE\",\"name\":\"a\",\"amount\":50}").arg(QString(64, 'a')),
                                   QString("{\"id\":\"%1\",\"name\":\"%2\",\"amount\":50}").arg(id, longName)}) {
            QVERIFY(runSql(catalog, {QString("UPDATE photos SET recipe = '{\"rotation\":0,\"look\":%1}' "
                                             "WHERE id = 'chosen'").arg(bad)}).isEmpty());
            QVERIFY2(loadCatalog(catalog).error == QString("The catalog contains an invalid photo record."),
                     qPrintable(bad));
        }

        const auto other = dir.filePath("other.sqlite3");
        CatalogPhoto badId = plain, clamped = chosen;
        badId.id = "badId";
        badId.edits.look = {"../" + id, "a", 50};
        clamped.id = "clamped";
        clamped.edits.look = {id, longName, 400};
        QVERIFY(loadCatalog(other).error.isEmpty());
        QVERIFY(saveCatalog(other, {badId, clamped}, "badId").isEmpty());
        const auto reloaded = loadCatalog(other);
        QVERIFY(reloaded.error.isEmpty());
        QCOMPARE(reloaded.photos.size(), 2);
        for (const auto &photo : reloaded.photos) {
            if (photo.id == "badId") {
                QVERIFY(photo.edits.look.isEmpty());
            } else {
                QCOMPARE(photo.edits.look.name, longName.left(maximumLookName));
                QCOMPARE(photo.edits.look.amount, 100);
            }
        }
    }

    // Issue #17: a locked crop aspect is stored in lowest terms only when there is one, read back
    // exactly, and refused when malformed. Missing, it reads as a free crop.
    void storesTheCropAspect() {
        QTemporaryDir dir;
        const auto catalog = dir.filePath("catalog.sqlite3");
        CatalogPhoto locked{"locked", dir.filePath("locked.png"), QSize(40, 24), {}, dir.path()};
        locked.edits.crop = QRect(0, 0, 30, 20);
        locked.edits.cropAspect = QSize(3, 2);
        const CatalogPhoto plain{"plain", dir.filePath("plain.png"), QSize(40, 24), {}, dir.path()};
        QVERIFY(loadCatalog(catalog).error.isEmpty());
        QVERIFY(saveCatalog(catalog, {locked, plain}, "locked").isEmpty());
        {
            const auto loaded = loadCatalog(catalog);
            QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
            QCOMPARE(loaded.photos[0].edits.cropAspect, QSize(3, 2));
            QVERIFY(loaded.photos[0].edits == locked.edits);
            QVERIFY(loaded.photos[1].edits.cropAspect.isEmpty());
        }
        const QString recipe = sqlValue(catalog, "SELECT recipe FROM photos WHERE id = 'locked'").toString();
        QVERIFY2(recipe.contains("\"cropAspect\":{\"height\":2,\"width\":3}"), qPrintable(recipe));
        QVERIFY(!sqlValue(catalog, "SELECT recipe FROM photos WHERE id = 'plain'").toString().contains("cropAspect"));
        for (const QString &bad : {QString("{}"), QString("[3,2]"), QString("\"3:2\""), QString("{\"width\":6,\"height\":4}"),
                                   QString("{\"width\":0,\"height\":1}"), QString("{\"width\":-3,\"height\":2}"),
                                   QString("{\"width\":3}"), QString("{\"width\":1.5,\"height\":1}"),
                                   QString("{\"width\":100001,\"height\":1}")}) {
            QVERIFY(runSql(catalog, {QString("UPDATE photos SET recipe = '{\"rotation\":0,\"cropAspect\":%1}' "
                                             "WHERE id = 'plain'").arg(bad)}).isEmpty());
            QVERIFY2(loadCatalog(catalog).error == QString("The catalog contains an invalid photo record."), qPrintable(bad));
        }
        QVERIFY(runSql(catalog, {"UPDATE photos SET recipe = '{\"rotation\":0,\"cropAspect\":{\"width\":16,\"height\":9}}' "
                                 "WHERE id = 'plain'"}).isEmpty());
        const auto loaded = loadCatalog(catalog);
        QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
        // An aspect without a crop is a lock on the whole photo: kept for the tool, no crop.
        QCOMPARE(loaded.photos[1].edits.cropAspect, QSize(16, 9));
        QVERIFY(loaded.photos[1].edits.crop.isNull());
    }

    // Issue #17 slice 2: straighten and flips are stored only when set, read back exactly, refused
    // when malformed, and a straightened photo's crop is always inside it, however it was stored.
    void storesStraightenAndFlips() {
        QTemporaryDir dir;
        const auto catalog = dir.filePath("catalog.sqlite3");
        CatalogPhoto turned{"turned", dir.filePath("turned.png"), QSize(600, 400), {}, dir.path()};
        turned.edits.straighten = -37;
        turned.edits.flipVertical = true;
        turned.edits.crop = constrainCrop({}, QSize(600, 400), -37);
        const CatalogPhoto plain{"plain", dir.filePath("plain.png"), QSize(600, 400), {}, dir.path()};
        QVERIFY(loadCatalog(catalog).error.isEmpty());
        QVERIFY(saveCatalog(catalog, {turned, plain}, "turned").isEmpty());
        {
            const auto loaded = loadCatalog(catalog);
            QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
            QVERIFY(loaded.photos[0].edits == turned.edits);
            QVERIFY(!loaded.photos[1].edits.hasGeometry());
        }
        const QString recipe = sqlValue(catalog, "SELECT recipe FROM photos WHERE id = 'turned'").toString();
        QVERIFY2(recipe.contains("\"straighten\":-37") && recipe.contains("\"flipVertical\":true") &&
                     !recipe.contains("flipHorizontal"),
                 qPrintable(recipe));
        const QString plainRecipe = sqlValue(catalog, "SELECT recipe FROM photos WHERE id = 'plain'").toString();
        QVERIFY(!plainRecipe.contains("straighten") && !plainRecipe.contains("flip"));
        for (const QString &bad : {QString("\"straighten\":451"), QString("\"straighten\":-451"), QString("\"straighten\":\"5\""),
                                   QString("\"straighten\":1.5"), QString("\"flipHorizontal\":1"),
                                   QString("\"flipVertical\":\"true\"")}) {
            QVERIFY(runSql(catalog, {QString("UPDATE photos SET recipe = '{\"rotation\":0,%1}' WHERE id = 'plain'").arg(bad)}).isEmpty());
            QVERIFY2(loadCatalog(catalog).error == QString("The catalog contains an invalid photo record."), qPrintable(bad));
        }
        // Slice 3: perspective, stored only when set and read back; refused out of range or not a
        // whole number; and the crop kept inside the tilted photo.
        {
            const auto tilt = dir.filePath("tilt.sqlite3");
            CatalogPhoto tilted{"tilted", dir.filePath("tilted.png"), QSize(600, 400), {}, dir.path()};
            tilted.edits.perspectiveVertical = 64;
            tilted.edits.perspectiveHorizontal = -100;
            tilted.edits.crop = constrainCrop({}, tilted.size, warpOf(tilted.edits));
            QVERIFY(loadCatalog(tilt).error.isEmpty());
            QVERIFY(saveCatalog(tilt, {tilted}, "tilted").isEmpty());
            {
                const auto loaded = loadCatalog(tilt);
                QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
                QVERIFY(loaded.photos[0].edits == tilted.edits);
            }
            const QString stored = sqlValue(tilt, "SELECT recipe FROM photos WHERE id = 'tilted'").toString();
            QVERIFY(stored.contains("\"perspectiveVertical\":64") && stored.contains("\"perspectiveHorizontal\":-100"));
            for (const QString &bad : {QString("\"perspectiveVertical\":101"), QString("\"perspectiveHorizontal\":-101"),
                                       QString("\"perspectiveVertical\":2.5"), QString("\"perspectiveHorizontal\":\"3\"")}) {
                QVERIFY(runSql(tilt, {QString("UPDATE photos SET recipe = '{\"rotation\":0,%1}'").arg(bad)}).isEmpty());
                QVERIFY2(loadCatalog(tilt).error == QString("The catalog contains an invalid photo record."), qPrintable(bad));
            }
            QVERIFY(runSql(tilt, {"UPDATE photos SET recipe = '{\"rotation\":0,\"perspectiveVertical\":90,"
                                  "\"crop\":{\"x\":0,\"y\":0,\"width\":600,\"height\":400}}'"}).isEmpty());
            const auto normalized = loadCatalog(tilt);
            QVERIFY2(normalized.error.isEmpty(), qPrintable(normalized.error));
            QVERIFY(cropInsidePhoto(normalized.photos[0].edits.crop, QSize(600, 400), PhotoWarp(0, 90, 0)));
        }
        // Review of PR #170: a photo too thin for any crop inside, straightened, saves and loads.
        {
            const auto strip = dir.filePath("strip.sqlite3");
            CatalogPhoto thin{"thin", dir.filePath("thin.png"), QSize(1, 500), {}, dir.path()};
            thin.edits.straighten = 10;
            thin.edits.crop = constrainCrop({}, thin.size, 10);
            QVERIFY(loadCatalog(strip).error.isEmpty());
            QVERIFY(saveCatalog(strip, {thin}, "thin").isEmpty());
            const auto loaded = loadCatalog(strip);
            QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
            QVERIFY(loaded.photos[0].edits == thin.edits);
        }
        // Straightened with no crop, or a crop past the photo: read with the crop inside it.
        QVERIFY(runSql(catalog, {"UPDATE photos SET recipe = '{\"rotation\":0,\"straighten\":100}' WHERE id = 'plain'"}).isEmpty());
        {
            const auto loaded = loadCatalog(catalog);
            QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
            QCOMPARE(loaded.photos[1].edits.crop, constrainCrop({}, QSize(600, 400), 100));
        }
        QVERIFY(runSql(catalog, {"UPDATE photos SET recipe = '{\"rotation\":1,\"straighten\":100,"
                                 "\"crop\":{\"x\":0,\"y\":0,\"width\":400,\"height\":600}}' WHERE id = 'plain'"}).isEmpty());
        const auto loaded = loadCatalog(catalog);
        QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
        QVERIFY(cropInsidePhoto(loaded.photos[1].edits.crop, QSize(400, 600), 100));
    }

    // Issue #14: sampled colors are stored only when there are some, read back exactly, and refused
    // when malformed; Black and white is a control like the others.
    void storesSampledColors() {
        QTemporaryDir dir;
        const auto catalog = dir.filePath("catalog.sqlite3");
        CatalogPhoto sampled{"sampled", dir.filePath("sampled.png"), QSize(24, 40), {}, dir.path()};
        sampled.edits.sampledColors = {{29, 79, 84, 10, 0, -100, 0}, {355, 70, 80, 60, 100, 0, -40}};
        sampled.edits.values[Adjustments::Monochrome] = 1;
        sampled.edits.values[Adjustments::BlueGray] = -70;
        // And a grade (issue #14, third slice): controls like the others.
        sampled.edits.values[Adjustments::ShadowHue] = 359;
        sampled.edits.values[Adjustments::ShadowSaturation] = 45;
        sampled.edits.values[Adjustments::HighlightLuminance] = -20;
        sampled.edits.values[Adjustments::GradingBalance] = 30;
        const CatalogPhoto plain{"plain", dir.filePath("plain.png"), QSize(40, 24), {}, dir.path()};
        QVERIFY(loadCatalog(catalog).error.isEmpty());
        QVERIFY(saveCatalog(catalog, {sampled, plain}, "sampled").isEmpty());
        {
            const auto loaded = loadCatalog(catalog);
            QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
            QVERIFY(loaded.photos[0].edits == sampled.edits);
            QVERIFY(loaded.photos[1].edits.sampledColors.empty());
        }
        const QString recipe = sqlValue(catalog, "SELECT recipe FROM photos WHERE id = 'sampled'").toString();
        QVERIFY2(recipe.contains("\"sampledColors\":[{\"hue\":29,\"hueShift\":0,\"luminanceShift\":0,\"saturation\":79,"
                                 "\"saturationShift\":-100,\"value\":84,\"width\":10}"),
                 qPrintable(recipe));
        QVERIFY(recipe.contains("\"monochrome\":1") && recipe.contains("\"blueGray\":-70"));
        QVERIFY(recipe.contains("\"shadowHue\":359") && recipe.contains("\"gradingBalance\":30"));
        QVERIFY(!sqlValue(catalog, "SELECT recipe FROM photos WHERE id = 'plain'").toString().contains("sampledColors"));
        const QString good = "{\"hue\":29,\"saturation\":79,\"value\":84,\"width\":10,\"hueShift\":0,"
                             "\"saturationShift\":0,\"luminanceShift\":0}";
        for (const QString &bad : {QString("{}"), QString("[[]]"), QString("[%1,%1,%1,%1,%1]").arg(good),
                                   QString("[%1]").arg(QString(good).replace("\"hue\":29", "\"hue\":360")),
                                   QString("[%1]").arg(QString(good).replace("\"width\":10", "\"width\":4")),
                                   QString("[%1]").arg(QString(good).replace("\"value\":84", "\"value\":84.5")),
                                   QString("[%1]").arg(QString(good).replace("\"value\":84", "\"value\":\"84\"")),
                                   QString("[%1]").arg(QString(good).replace(",\"luminanceShift\":0", "")),
                                   QString("[%1]").arg(QString(good).replace("\"hueShift\":0", "\"hueShift\":101"))}) {
            QVERIFY(runSql(catalog, {QString("UPDATE photos SET recipe = '{\"rotation\":0,\"sampledColors\":%1}' "
                                             "WHERE id = 'plain'").arg(bad)}).isEmpty());
            QVERIFY2(loadCatalog(catalog).error == QString("The catalog contains an invalid photo record."), qPrintable(bad));
        }
        QVERIFY(runSql(catalog, {QString("UPDATE photos SET recipe = '{\"rotation\":0,\"sampledColors\":[%1]}' "
                                         "WHERE id = 'plain'").arg(good)}).isEmpty());
        {
            const auto loaded = loadCatalog(catalog);
            QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
            QCOMPARE(int(loaded.photos[1].edits.sampledColors.size()), 1);
        }
        QVERIFY(runSql(catalog, {"UPDATE photos SET recipe = '{\"rotation\":0,\"monochrome\":2}' WHERE id = 'plain'"}).isEmpty());
        QCOMPARE(loadCatalog(catalog).error, QString("The catalog contains an invalid photo record."));
        QVERIFY(runSql(catalog, {"UPDATE photos SET recipe = '{\"rotation\":0,\"shadowHue\":360}' WHERE id = 'plain'"}).isEmpty());
        QCOMPARE(loadCatalog(catalog).error, QString("The catalog contains an invalid photo record."));
    }

    void importsPngsUprightAndKeepsCatalogedOnesAsEdited() {
        QTemporaryDir dir;
        const auto catalog = dir.filePath("catalog.sqlite3");
        const auto source = dir.filePath("turned.png");
        // Red on the left, blue on the right; upright, red is on top.
        QImage image(40, 24, QImage::Format_RGB32);
        image.fill(Qt::blue);
        for (int y = 0; y < 24; ++y)
            for (int x = 0; x < 20; ++x)
                image.setPixelColor(x, y, Qt::red);
        QVERIFY(writePngWithExif(image, source, exifOrientation(6)));
        const auto exported = [&](Backend &backend, const QString &name) {
            const auto path = dir.filePath(name);
            backend.exportPhoto(QUrl::fromLocalFile(path));
            // An empty image fails the size checks that follow.
            if (!QTest::qWaitFor([&] { return QFileInfo::exists(path) && !backend.busy(); }))
                return QImage();
            return QImage(path);
        };
        const auto red = [](const QColor &color) { return color.red() > color.blue(); };
        {
            Backend backend;
            backend.openCatalog(catalog, {QUrl::fromLocalFile(source)});
            QTRY_VERIFY(backend.sourceReady() && !backend.busy() && !backend.catalogSaving());
            backend.adjust(Adjustments::Exposure, 30);
            backend.finishAdjustment();
            QTRY_VERIFY(!backend.catalogSaving());
        }
        auto loaded = loadCatalog(catalog);
        QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
        QCOMPARE(loaded.photos.first().size, QSize(24, 40));
        QVERIFY(loaded.photos.first().pngExifOrientation);
        loaded.lock.reset();
        {
            Backend backend;
            backend.openCatalog(catalog);
            QTRY_VERIFY(backend.sourceReady() && !backend.busy());
            QVERIFY(!backend.sourceChanged());
            QCOMPARE(backend.values().at(Adjustments::Exposure).toInt(), 30);
            const auto upright = exported(backend, "upright.png");
            QCOMPARE(upright.size(), QSize(24, 40));
            QVERIFY(red(upright.pixelColor(0, 0)) && !red(upright.pixelColor(0, 39)));
        }
        // A photo cataloged before Photo Lab read eXIf has its old size and no flag; it opens as it
        // was edited, and saving keeps it that way.
        QVERIFY(runSql(catalog, {"UPDATE photos SET width = 40, height = 24, "
                                 "recipe = '{\"rotation\":0,\"exposure\":30}'"}).isEmpty());
        {
            Backend backend;
            backend.openCatalog(catalog);
            QTRY_VERIFY(backend.sourceReady() && !backend.busy());
            QVERIFY(!backend.sourceMissing() && !backend.sourceChanged());
            const auto asEdited = exported(backend, "as-edited.png");
            QCOMPARE(asEdited.size(), QSize(40, 24));
            QVERIFY(red(asEdited.pixelColor(0, 0)) && !red(asEdited.pixelColor(39, 0)));
            backend.adjust(Adjustments::Exposure, 40);
            backend.finishAdjustment();
            QTRY_VERIFY(!backend.catalogSaving());
        }
        loaded = loadCatalog(catalog);
        QCOMPARE(loaded.photos.first().size, QSize(40, 24));
        QVERIFY(!loaded.photos.first().pngExifOrientation);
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
        QString keywordSmart;
        QString keyed;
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
            const auto key = [&](const QString &path) { return photoKey(backend.photoModel(), path); };
            QVERIFY(backend.canCreateStack({key(paths[2]), key(paths[0])}));
            QCOMPARE(backend.createStack({key(paths[2]), key(paths[0])}), key(paths[0]));
            QCOMPARE(backend.photoStack(0).value("cover").toString(), key(paths[0]));
            stack = backend.photoStack(0).value("id").toString();
            QVERIFY(!stack.isEmpty());
            QVERIFY(!backend.canCreateStack({key(paths[0]), key(paths[1])}));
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

            // A keyword rule matches by case-folded NFC and follows keyword changes live.
            backend.selectAlbum({});
            backend.select(1);
            QTRY_VERIFY(backend.sourceReady() && backend.selected() == 1);
            keyed = backend.metadata().value("photo").toString();
            QCOMPARE(backend.addKeyword("Beach, Ärger", keyed), QString());
            library->setLibraryFilter({}, 0, 2, -1, 0, {" beach ", "ÄRGER", "BEACH"});
            QCOMPARE(library->libraryFilter().keywords, QStringList({"beach", "ÄRGER"}));
            QCOMPARE(library->rowCount(), 1);
            backend.createSmartCollection("Beach");
            keywordSmart = backend.albums()[2].toMap().value("id").toString();
            QCOMPARE(backend.albums()[2].toMap().value("keywords").toStringList(), QStringList({"beach", "ÄRGER"}));
            library->setLibraryFilter({}, 0, 2, -1, 0);
            backend.selectAlbum(keywordSmart);
            QCOMPARE(library->rowCount(), 1);
            QCOMPARE(library->pathAt(0), paths[1]);
            QCOMPARE(backend.removeKeyword("ärger", keyed), QString());
            QCOMPARE(library->rowCount(), 0);
            QCOMPARE(backend.addKeyword("ärger", keyed), QString());
            QCOMPARE(library->rowCount(), 1);
            QCOMPARE(library->pathAt(0), paths[1]);
            // Leaving the collection drops its keyword rule.
            backend.selectAlbum({});
            QCOMPARE(library->rowCount(), 2);
            QVERIFY(library->libraryFilter().keywords.isEmpty());

            QTRY_VERIFY(backend.canBackupCatalog() && !backend.catalogSaving());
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
        // The keyword rule came back with the restore and still follows keyword changes.
        reopened.selectAlbum(keywordSmart);
        QCOMPARE(reopened.libraryModel()->libraryFilter().keywords, QStringList({"beach", "ÄRGER"}));
        QCOMPARE(reopened.libraryModel()->rowCount(), 1);
        QCOMPARE(reopened.libraryModel()->pathAt(0), paths[1]);
        QTRY_VERIFY(!reopened.catalogSaving() && reopened.canBackupCatalog());
        QCOMPARE(reopened.removeKeyword("BEACH", keyed), QString());
        QCOMPARE(reopened.libraryModel()->rowCount(), 0);
        QCOMPARE(reopened.addKeyword("beach", keyed), QString());
        QCOMPARE(reopened.libraryModel()->rowCount(), 1);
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
        // The backup carries the photo's history: undo takes back the rotation (issue #16).
        QVERIFY(backend.canUndo() && !backend.canRedo());
        backend.undo();
        QCOMPARE(backend.dimensions(), QSize(32, 20));
        backend.redo();
        QCOMPARE(backend.preview(), backedUpPreview);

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

    void refusesToRestoreWhileAnotherClientUsesTheCatalog() {
        QTemporaryDir dir;
        const QString catalog = dir.filePath("catalog.sqlite3");
        const QString backup = dir.filePath("backup.sqlite3");
        const QString one = dir.filePath("one.png");
        const QString two = dir.filePath("two.png");
        QImage source(32, 20, QImage::Format_RGB32);
        source.fill(Qt::gray);
        QVERIFY(source.save(one));
        source.fill(Qt::blue);
        QVERIFY(source.save(two));

        Backend backend;
        backend.openCatalog(catalog, {QUrl::fromLocalFile(one)});
        QTRY_VERIFY(backend.sourceReady() && backend.canBackupCatalog());
        backend.createCatalogBackup(QUrl::fromLocalFile(backup));
        QTRY_VERIFY(!backend.catalogTransfer());
        QVERIFY2(backend.catalogTransferError().isEmpty(), qPrintable(backend.catalogTransferError()));
        backend.importPhotos({QUrl::fromLocalFile(two)});
        QTRY_VERIFY(backend.photos().size() == 2 && backend.canRestoreCatalog());

        // Another SQLite client keeps the file the restore would replace open. A transaction of its
        // own that straddled the swap would land in the replaced file, so the restore must wait.
        for (const char *begin : {"BEGIN", "BEGIN IMMEDIATE"}) {
            const QString connection = QUuid::createUuid().toString();
            {
                auto database = QSqlDatabase::addDatabase("QSQLITE", connection);
                database.setDatabaseName(catalog);
                QVERIFY(database.open());
                QSqlQuery query(database);
                QVERIFY2(query.exec(begin), qPrintable(query.lastError().text()));
                QVERIFY(query.exec("SELECT count(*) FROM photos") && query.next());
                QCOMPARE(query.value(0).toInt(), 2);
                query.finish();

                backend.restoreCatalogBackup(QUrl::fromLocalFile(backup));
                QTRY_VERIFY(!backend.catalogTransfer());
                QVERIFY2(backend.catalogTransferError().contains("Another program"),
                         qPrintable(backend.catalogTransferError()));
                QCOMPARE(backend.photos().size(), 2);
                // Nothing was preserved, because nothing was replaced.
                QVERIFY(QDir(dir.filePath("catalog-recovery"))
                            .entryList(QDir::AllEntries | QDir::NoDotAndDotDot).isEmpty());

                // The other client's transaction still works on the live catalog.
                QVERIFY(query.exec("SELECT count(*) FROM photos") && query.next());
                QCOMPARE(query.value(0).toInt(), 2);
                query.finish();
                QVERIFY(query.exec("COMMIT"));
            }
            QSqlDatabase::removeDatabase(connection);
        }

        backend.restoreCatalogBackup(QUrl::fromLocalFile(backup));
        QTRY_VERIFY(!backend.catalogTransfer() && backend.sourceReady());
        QVERIFY2(backend.catalogTransferError().isEmpty(), qPrintable(backend.catalogTransferError()));
        QCOMPARE(backend.photos(), QVariantList({"one.png"}));
        QCOMPARE(loadCatalog(backend.catalogRecoveryPath()).photos.size(), 2);
    }

    void announcesThePreservedCatalogWhenARestoreFails() {
        if (geteuid() == 0)
            QSKIP("Directory permissions do not stop root.");
        QTemporaryDir dir;
        const QString library = dir.filePath("library");
        const QString catalog = library + "/catalog.sqlite3";
        const QString backup = dir.filePath("backup.sqlite3");
        const QString one = dir.filePath("one.png");
        QImage source(32, 20, QImage::Format_RGB32);
        source.fill(Qt::gray);
        QVERIFY(source.save(one));
        QVERIFY(QDir().mkpath(library + "/catalog-recovery"));
        QVERIFY(loadCatalog(backup).error.isEmpty());

        Backend backend;
        backend.openCatalog(catalog, {QUrl::fromLocalFile(one)});
        QTRY_VERIFY(backend.sourceReady() && backend.canRestoreCatalog());

        // The recovery copy can be written, but the catalog's own folder cannot take the restored file.
        const auto writable = QFile::permissions(library);
        QVERIFY(QFile::setPermissions(library, QFileDevice::ReadOwner | QFileDevice::ExeOwner));
        backend.restoreCatalogBackup(QUrl::fromLocalFile(backup));
        QTRY_VERIFY(!backend.catalogTransfer());
        QVERIFY(QFile::setPermissions(library, writable));

        const QString error = backend.catalogTransferError();
        QVERIFY(!error.isEmpty());
        QCOMPARE(backend.photos().size(), 1);
        const QString preserved = backend.catalogRecoveryPath();
        QVERIFY2(!preserved.isEmpty(), qPrintable(error));
        QVERIFY(preserved.startsWith(library + "/catalog-recovery/before-restore-"));
        QVERIFY2(error.contains(QFileInfo(preserved).absolutePath()), qPrintable(error));
        const auto previous = loadCatalog(preserved);
        QVERIFY2(previous.error.isEmpty(), qPrintable(previous.error));
        QCOMPARE(previous.photos.size(), 1);
        QCOMPARE(previous.photos[0].path, one);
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
        QTest::newRow("version-6") << 6;
        QTest::newRow("version-7") << 7;
        QTest::newRow("version-8") << 8;
        QTest::newRow("version-9") << 9;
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
            if (version >= 6) {
                QVERIFY(query.exec("ALTER TABLE albums ADD COLUMN kind INTEGER NOT NULL DEFAULT 0 CHECK(kind BETWEEN 0 AND 2)"));
                QVERIFY(query.exec("ALTER TABLE albums ADD COLUMN rule TEXT NOT NULL DEFAULT ''"));
                QVERIFY(query.exec(R"(INSERT INTO albums VALUES ('smart', 'Rated', 2, 1, )"
                                   R"('{"search":"","minimumRating":3,"flag":2,"label":-1,"order":0}'))"));
            }
            if (version >= 7) {
                // The v7 tables as that build created them, left empty.
                QVERIFY(query.exec("CREATE TABLE photo_metadata (photo_id TEXT NOT NULL PRIMARY KEY "
                                   "REFERENCES photos(id) ON DELETE CASCADE, title TEXT NOT NULL DEFAULT '', "
                                   "caption TEXT NOT NULL DEFAULT '', creator TEXT NOT NULL DEFAULT '', "
                                   "copyright TEXT NOT NULL DEFAULT '', capture_override TEXT NULL, sidecar_sha256 TEXT NULL, "
                                   "sidecar_size INTEGER NULL, sidecar_mtime_ns INTEGER NULL)"));
                QVERIFY(query.exec("CREATE TABLE keywords (id INTEGER PRIMARY KEY, name TEXT NOT NULL, "
                                   "name_key TEXT NOT NULL UNIQUE)"));
                QVERIFY(query.exec("CREATE TABLE photo_keywords (photo_id TEXT NOT NULL REFERENCES photos(id) ON DELETE CASCADE, "
                                   "keyword_id INTEGER NOT NULL REFERENCES keywords(id) ON DELETE CASCADE, "
                                   "PRIMARY KEY (photo_id, keyword_id))"));
                QVERIFY(query.exec("CREATE INDEX photo_keywords_keyword ON photo_keywords(keyword_id)"));
                QVERIFY(query.exec("CREATE TABLE source_metadata (photo_id TEXT NOT NULL PRIMARY KEY "
                                   "REFERENCES photos(id) ON DELETE CASCADE, read_ok INTEGER NOT NULL, captured_at TEXT, "
                                   "utc_offset_min INTEGER, make TEXT, model TEXT, lens TEXT, focal_mm REAL, f_number REAL, "
                                   "exposure_s REAL, iso INTEGER, gps_lat REAL, gps_lon REAL)"));
            }
            if (version >= 8) {
                // The v8 history and snapshot tables, with rows: v9 rebuilds the photos table they
                // reference with cascading deletes, and must keep them (and the album membership).
                QVERIFY(query.exec("ALTER TABLE photos ADD COLUMN history_step INTEGER NOT NULL DEFAULT 0 CHECK(history_step >= 0)"));
                QVERIFY(query.exec("CREATE TABLE photo_history (photo_id TEXT NOT NULL REFERENCES photos(id) ON DELETE CASCADE, "
                                   "position INTEGER NOT NULL CHECK(position >= 0), recipe TEXT NOT NULL, "
                                   "PRIMARY KEY (photo_id, position))"));
                QVERIFY(query.exec("CREATE TABLE snapshots (id TEXT PRIMARY KEY NOT NULL, "
                                   "photo_id TEXT NOT NULL REFERENCES photos(id) ON DELETE CASCADE, "
                                   "name TEXT NOT NULL CHECK(length(trim(name)) > 0), recipe TEXT NOT NULL, "
                                   "created_at TEXT NOT NULL, position INTEGER NOT NULL, UNIQUE (photo_id, position))"));
                QVERIFY(query.exec("UPDATE photos SET history_step = 1"));
                QVERIFY(query.exec(R"(INSERT INTO photo_history VALUES ('id', 0, '{"rotation":1}'), )"
                                   R"(('id', 1, '{"exposure":120,"rotation":1}'))"));
                QVERIFY(query.exec(R"(INSERT INTO snapshots VALUES ('s', 'id', 'Before', '{"rotation":1}', )"
                                   R"('2026-12-12T10:00:00Z', 0))"));
            }
            if (version >= 9) {
                // v9's photos table, as its migration rebuilds it, and a cached source row, which
                // v10 keeps without a 35 mm equivalent focal length.
                QVERIFY(query.exec("PRAGMA foreign_keys = OFF"));
                QVERIFY(query.exec("CREATE TABLE photos_v9 (id TEXT NOT NULL PRIMARY KEY, path TEXT NOT NULL, "
                                   "width INTEGER NOT NULL, height INTEGER NOT NULL, recipe TEXT NOT NULL, "
                                   "import_order INTEGER NOT NULL DEFAULT 0, folder TEXT NOT NULL DEFAULT '', "
                                   "rating INTEGER NOT NULL DEFAULT 0 CHECK(rating BETWEEN 0 AND 5), "
                                   "flag INTEGER NOT NULL DEFAULT 0 CHECK(flag BETWEEN -1 AND 1), "
                                   "color_label INTEGER NOT NULL DEFAULT 0 CHECK(color_label BETWEEN 0 AND 5), "
                                   "history_step INTEGER NOT NULL DEFAULT 0 CHECK(history_step >= 0), "
                                   "copy_of TEXT NULL REFERENCES photos(id) ON DELETE CASCADE, "
                                   "version_name TEXT NOT NULL DEFAULT '', "
                                   "CHECK(copy_of IS NULL OR copy_of <> id), CHECK((copy_of IS NULL) = (version_name = '')))"));
                QVERIFY(query.exec("INSERT INTO photos_v9 (id, path, width, height, recipe, import_order, folder, rating, "
                                   "flag, color_label, history_step) SELECT id, path, width, height, recipe, import_order, "
                                   "folder, rating, flag, color_label, history_step FROM photos"));
                QVERIFY(query.exec("DROP TABLE photos"));
                QVERIFY(query.exec("ALTER TABLE photos_v9 RENAME TO photos"));
                QVERIFY(query.exec("CREATE UNIQUE INDEX photos_import_order ON photos(import_order)"));
                QVERIFY(query.exec("CREATE INDEX photos_folder ON photos(folder)"));
                QVERIFY(query.exec("CREATE UNIQUE INDEX photos_original_path ON photos(path) WHERE copy_of IS NULL"));
                QVERIFY(query.exec("CREATE INDEX photos_copy_of ON photos(copy_of)"));
                QVERIFY(query.exec("INSERT INTO source_metadata (photo_id, read_ok, make, model, lens, focal_mm, f_number) "
                                   "VALUES ('id', 1, 'Canon', 'Canon EOS 80D', 'EF-S18-55mm f/3.5-5.6 IS STM', 18, 3.5)"));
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
        QCOMPARE(migrated.albums.size(), version >= 6 ? 3 : version == 5 ? 2 : 1);
        QCOMPARE(migrated.albums.first().id, QuickCollectionId);
        QVERIFY(migrated.albums.first().photoIds.isEmpty());
        if (version >= 5) {
            QCOMPARE(migrated.albums[1].kind, CatalogAlbum::Manual);
            QCOMPARE(migrated.albums[1].photoIds, QStringList{"id"});
        }
        if (version >= 6) {
            QCOMPARE(migrated.albums[2].kind, CatalogAlbum::Smart);
            QCOMPARE(migrated.albums[2].name, QString("Rated"));
            QCOMPARE(migrated.albums[2].filter.minimumRating, 3);
            // A rule saved before keyword rules has no "keywords" key and decodes without one.
            QVERIFY(migrated.albums[2].filter.keywords.isEmpty());
            QVERIFY(migrated.albums[2].filter.hasConditions());
        }
        // The v7 and v8 tables exist and start empty: no metadata, history, or snapshots are invented
        // for existing photos, whose edits alone are their history. A v8 catalog keeps its history
        // and snapshots through v9's rebuild of the photos table.
        QCOMPARE(sqlValue(path, "PRAGMA user_version").toInt(), 14);
        // v14: the watch folder table exists, empty (issue #240).
        QCOMPARE(sqlValue(path, "SELECT count(*) FROM watch_folders").toInt(), 0);
        QVERIFY(migrated.watchFolders.isEmpty());
        // v13: the IPTC Core columns exist (issue #235); no metadata row is invented for them.
        for (const auto &field : iptc::fields) {
            QVERIFY2(sqlValue(path, QStringLiteral("SELECT count(*) FROM pragma_table_info('photo_metadata') WHERE name = '%1'")
                                        .arg(QLatin1String(field.column))).toInt() == 1, field.column);
        }
        // v12: the custom order table exists, empty, so every view keeps library order (issue #234).
        QCOMPARE(sqlValue(path, "SELECT count(*) FROM photo_order").toInt(), 0);
        QVERIFY(migrated.orders.library.isEmpty() && migrated.orders.folders.isEmpty());
        // v11: the keyword tree's column and tables exist, empty (issue #236).
        QCOMPARE(sqlValue(path, "SELECT count(*) FROM pragma_table_info('keywords') WHERE name = 'parent_id'").toInt(), 1);
        for (const QString table : {"keyword_synonyms", "keyword_sets", "keyword_set_members"}) {
            const auto count = sqlValue(path, "SELECT count(*) FROM " + table);
            QVERIFY2(count.isValid() && count.toInt() == 0, qPrintable(table));
        }
        for (const QString table : {"photo_history", "snapshots"}) {
            const auto count = sqlValue(path, "SELECT count(*) FROM " + table);
            QVERIFY2(count.isValid() && count.toInt() == (version >= 8 ? (table == "snapshots" ? 1 : 2) : 0), qPrintable(table));
        }
        if (version >= 8) {
            QVERIFY(migrated.photos[0].history);
            QCOMPARE(migrated.photos[0].history->steps.size(), 2);
            QCOMPARE(migrated.photos[0].history->step, 1);
            QCOMPARE(migrated.photos[0].snapshots->size(), 1);
            QCOMPARE(migrated.photos[0].snapshots->first().name, QString("Before"));
        } else {
            QVERIFY(!migrated.photos[0].history && migrated.photos[0].snapshots && migrated.photos[0].snapshots->isEmpty());
        }
        // v9: no photo is a virtual copy, the indexes are back, and foreign keys are on again.
        QVERIFY(migrated.photos[0].copyOf.isEmpty() && migrated.photos[0].versionName.isEmpty());
        for (const QString index : {"photos_import_order", "photos_folder", "photos_original_path", "photos_copy_of"})
            QVERIFY2(sqlValue(path, "SELECT count(*) FROM sqlite_schema WHERE type = 'index' AND name = '" + index + "'").toInt() == 1,
                     qPrintable(index));
        QVERIFY(sqlValue(path, "SELECT count(*) FROM sqlite_schema WHERE name = 'photos_v9'").toInt() == 0);
        for (const QString table : {"photo_metadata", "keywords", "photo_keywords", "source_metadata"}) {
            const auto count = sqlValue(path, "SELECT count(*) FROM " + table);
            QVERIFY2(count.isValid() && count.toInt() == (table == "source_metadata" && version >= 9 ? 1 : 0),
                     qPrintable(table));
        }
        QVERIFY(!migrated.photos[0].metadata);
        // v10: the cached source row keeps its values, its 35 mm equivalent focal length unknown.
        QCOMPARE(sqlValue(path, "SELECT count(*) FROM pragma_table_info('source_metadata') WHERE name = 'focal_35mm'").toInt(), 1);
        if (version >= 9) {
            QVERIFY(migrated.photos[0].source);
            QCOMPARE(migrated.photos[0].source->model, QString("Canon EOS 80D"));
            QCOMPARE(migrated.photos[0].source->focalLengthMm, std::optional<double>(18));
            QVERIFY(!migrated.photos[0].source->focalLength35mm);
        } else {
            QVERIFY(!migrated.photos[0].source);
        }
        auto update = migrated.photos[0];
        update.culling = {5, -1, 3};
        update.edits.values[Adjustments::Exposure] = 60;
        update.history.reset(); // A save without history keeps the stored rows, which no longer agree.
        update.snapshots.reset();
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
        QVERIFY(!reopened.photos[0].metadata && bool(reopened.photos[0].source) == (version >= 9));

        // The migrated catalog takes metadata, and keeps everything else beside it.
        update.metadata = sampleMetadata();
        update.source = sampleSource();
        QVERIFY(saveCatalog(path, {update}, update.id).isEmpty());
        reopened.lock.reset();
        reopened = loadCatalog(path);
        QVERIFY2(reopened.error.isEmpty(), qPrintable(reopened.error));
        QVERIFY(reopened.photos[0].metadata == loadedSampleMetadata());
        QVERIFY(reopened.photos[0].source == sampleSource());
        QCOMPARE(reopened.photos[0].edits.values[Adjustments::Exposure], 60);
        QCOMPARE(reopened.photos[0].edits.rotation, 1);
        QCOMPARE(reopened.photos[0].culling.rating, 5);
        QCOMPARE(reopened.albums.size(), version >= 6 ? 3 : version == 5 ? 2 : 1);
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

    void roundTripsKeywordRulesAndRejectsMalformedOnes() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("catalog.sqlite3");
        auto catalog = loadCatalog(path);
        QVERIFY2(catalog.error.isEmpty(), qPrintable(catalog.error));
        const CatalogPhoto photo{"p", dir.filePath("p.png"), QSize(32, 20), {}, dir.path()};
        auto albums = catalog.albums;
        CatalogAlbum keywords{"keywords", "Beach trips", {}, CatalogAlbum::Smart};
        keywords.filter.keywords = {"Beach", "Ärger"};
        keywords.filter.order = LibraryFilter::NameAscending;
        CatalogAlbum rated{"rated", "Rated", {}, CatalogAlbum::Smart};
        rated.filter.minimumRating = 2;
        albums << keywords << rated;
        QVERIFY(saveCatalog(path, {photo}, "p", albums).isEmpty());
        catalog.lock.reset();

        // Only a rule with keywords stores the key, so other rules keep their earlier form.
        QVERIFY(sqlValue(path, "SELECT rule FROM albums WHERE id = 'keywords'").toString().contains("\"keywords\""));
        QVERIFY(!sqlValue(path, "SELECT rule FROM albums WHERE id = 'rated'").toString().contains("keywords"));
        auto loaded = loadCatalog(path);
        QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
        QCOMPARE(loaded.albums.size(), 3);
        QCOMPARE(loaded.albums[1].filter.keywords, QStringList({"Beach", "Ärger"}));
        QCOMPARE(loaded.albums[1].filter.order, int(LibraryFilter::NameAscending));
        QVERIFY(loaded.albums[1].filter.hasConditions());
        QVERIFY(loaded.albums[2].filter.keywords.isEmpty());
        loaded.lock.reset();

        // A keyword rule alone is a condition.
        LibraryFilter onlyKeywords;
        QVERIFY(!onlyKeywords.hasConditions());
        onlyKeywords.keywords = {"Beach"};
        QVERIFY(onlyKeywords.hasConditions() && onlyKeywords.isValid());

        // A keyword value that isn't an array of valid keyword strings fails the load.
        const QString prefix = R"({"search":"","minimumRating":0,"flag":2,"label":-1,"order":0,"keywords":)";
        for (const QString &keywordsValue : {QString(R"("Beach")"), QString("[1]"), QString(R"(["Beach",null])"),
                                            QString(R"({"0":"Beach"})"), QString(R"([""])"), QString(R"(["ab"])"),
                                            QString("[\"" + QString(257, 'x') + "\"]")}) {
            QVERIFY(runSql(path, {"UPDATE albums SET rule = '" + prefix + keywordsValue + "}' WHERE id = 'keywords'"}).isEmpty());
            const auto refused = loadCatalog(path);
            QVERIFY2(refused.error == "The catalog contains an invalid collection rule.", qPrintable(keywordsValue));
        }
        QVERIFY(runSql(path, {"UPDATE albums SET rule = '" + prefix + "[]}' WHERE id = 'keywords'"}).isEmpty());
        const auto empty = loadCatalog(path);
        QVERIFY2(empty.error.isEmpty(), qPrintable(empty.error));
        QVERIFY(empty.albums[1].filter.keywords.isEmpty());
    }

    void roundTripsMetadataKeywordsAndSourceThroughBackupAndRestore() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("catalog.sqlite3");
        auto catalog = loadCatalog(path);
        QVERIFY2(catalog.error.isEmpty(), qPrintable(catalog.error));

        CatalogPhoto first{"p1", dir.filePath("one.png"), QSize(32, 20), {}, dir.path()};
        first.metadata = sampleMetadata();
        first.source = sampleSource();
        CatalogPhoto second{"p2", dir.filePath("two.png"), QSize(32, 20), {}, dir.path()};
        second.metadata = PhotoMetadata{};
        second.metadata->keywords = {"BEACH", "Forest"};  // reuses the existing "Beach" keyword
        second.source = SourceMetadataRecord{};            // read failed: everything unset
        CatalogPhoto third{"p3", dir.filePath("three.png"), QSize(32, 20), {}, dir.path()};
        QVERIFY(saveCatalog(path, {first, second, third}, "p1").isEmpty());
        catalog.lock.reset();

        // Keyword names are unique case-insensitively, and the first spelling saved wins.
        QCOMPARE(sqlValue(path, "SELECT count(*) FROM keywords").toInt(), 5);
        QCOMPARE(sqlValue(path, "SELECT name FROM keywords WHERE name_key = 'beach'").toString(), QString("Beach"));
        QVERIFY(sqlValue(path, "SELECT capture_override IS NULL FROM photo_metadata WHERE photo_id = 'p2'").toBool());
        QVERIFY(sqlValue(path, "SELECT make IS NULL AND focal_mm IS NULL FROM source_metadata WHERE photo_id = 'p2'").toBool());

        PhotoMetadata secondLoaded;
        secondLoaded.keywords = {"Beach", "Forest"};
        const auto check = [&](const CatalogContents &contents) {
            QVERIFY2(contents.error.isEmpty(), qPrintable(contents.error));
            QCOMPARE(contents.photos.size(), 3);
            QVERIFY2(contents.photos[0].metadata == loadedSampleMetadata(), qPrintable(describeKeywords(contents.photos[0])));
            QVERIFY(contents.photos[0].source == sampleSource());
            QVERIFY2(contents.photos[1].metadata == secondLoaded, qPrintable(describeKeywords(contents.photos[1])));
            QVERIFY(contents.photos[1].source == SourceMetadataRecord{});
            QVERIFY(!contents.photos[2].metadata && !contents.photos[2].source);
        };
        auto loaded = loadCatalog(path);
        check(loaded);

        // Saving what was loaded changes nothing.
        QVERIFY(saveCatalog(path, loaded.photos, loaded.selection, loaded.albums).isEmpty());
        loaded.lock.reset();
        loaded = loadCatalog(path);
        check(loaded);
        loaded.lock.reset();

        // Backups carry the metadata tables, and restoring rebuilds them.
        const QString backup = dir.filePath("backup.sqlite3");
        QVERIFY(backupCatalog(path, backup).isEmpty());
        check(loadCatalog(backup));
        const QString target = dir.filePath("restored.sqlite3");
        QVERIFY(loadCatalog(target).error.isEmpty());
        auto restored = restoreCatalog(target, backup, true);
        QVERIFY2(restored.error.isEmpty(), qPrintable(restored.error));
        check(restored.catalog);
        check(loadCatalog(target));
        QCOMPARE(sqlValue(target, "SELECT count(*) FROM keywords").toInt(), 5);

        // Replacing a photo's keywords removes keywords no photo uses any more, in the same save.
        first.metadata->keywords = {"apple", "Mountains"};
        QVERIFY(saveCatalog(path, {first}, "p1").isEmpty());
        QCOMPARE(sqlValue(path, "SELECT group_concat(name, ',') FROM (SELECT name FROM keywords ORDER BY name COLLATE NOCASE)")
                     .toString(), QString("apple,Beach,Forest,Mountains"));
        loaded = loadCatalog(path);
        QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
        QCOMPARE(loaded.photos[0].metadata->keywords, QStringList({"apple", "Mountains"}));
        QCOMPARE(loaded.photos[1].metadata->keywords, QStringList({"Beach", "Forest"}));
        loaded.lock.reset();

        // Clearing every keyword and field keeps an empty row; a nullopt source keeps its row.
        first.metadata = PhotoMetadata{};
        first.source.reset();
        QVERIFY(saveCatalog(path, {first}, "p1").isEmpty());
        loaded = loadCatalog(path);
        QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
        QVERIFY(loaded.photos[0].metadata == PhotoMetadata{});
        QVERIFY(loaded.photos[0].source == sampleSource());
        QCOMPARE(sqlValue(path, "SELECT count(*) FROM keywords").toInt(), 2);
    }

    void savingWithoutMetadataKeepsTheStoredRows() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("catalog.sqlite3");
        auto catalog = loadCatalog(path);
        QVERIFY2(catalog.error.isEmpty(), qPrintable(catalog.error));
        CatalogPhoto photo{"p1", dir.filePath("one.png"), QSize(32, 20), {}, dir.path()};
        photo.metadata = sampleMetadata();
        photo.source = sampleSource();
        QVERIFY(saveCatalog(path, {photo}, "p1").isEmpty());

        // An edit or culling save from the existing queue carries no metadata.
        CatalogPhoto edit{"p1", photo.path, photo.size, {}, "", {3, 1, 2}};
        edit.edits.values[Adjustments::Exposure] = 25;
        QVERIFY(!edit.metadata && !edit.source);
        QVERIFY(saveCatalog(path, {edit}, "p1", catalog.albums).isEmpty());
        catalog.lock.reset();
        const auto loaded = loadCatalog(path);
        QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
        QCOMPARE(loaded.photos[0].edits.values[Adjustments::Exposure], 25);
        QCOMPARE(loaded.photos[0].culling.rating, 3);
        QVERIFY(loaded.photos[0].metadata == loadedSampleMetadata());
        QVERIFY(loaded.photos[0].source == sampleSource());
    }

    void keepsMetadataThroughEverySavePath() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString catalog = dir.filePath("catalog.sqlite3");
        const QString backup = dir.filePath("backup.sqlite3");
        const QString one = dir.filePath("one.png");
        const QString two = dir.filePath("two.png");
        const QString three = dir.filePath("three.png");
        const QString moved = dir.filePath("moved.png");
        QImage image(32, 20, QImage::Format_RGB32);
        for (const auto &[path, color] : {std::pair{one, Qt::red}, std::pair{two, Qt::green}, std::pair{three, Qt::blue}}) {
            image.fill(color);
            QVERIFY(image.save(path));
        }
        {
            Backend backend;
            backend.openCatalog(catalog, {QUrl::fromLocalFile(one), QUrl::fromLocalFile(two)});
            QTRY_VERIFY(backend.sourceReady() && backend.photos().size() == 2 && backend.canBackupCatalog());
        }

        // Metadata arrives through a direct save, as the later metadata slices will write it.
        {
            auto contents = loadCatalog(catalog);
            QVERIFY2(contents.error.isEmpty(), qPrintable(contents.error));
            QCOMPARE(contents.photos.size(), 2);
            for (auto &photo : contents.photos) {
                photo.metadata = sampleMetadata();
                photo.source = sampleSource();
            }
            contents.photos[1].metadata->keywords = {"Second"};
            QVERIFY(saveCatalog(catalog, contents.photos, contents.selection).isEmpty());
        }

        QString firstId;
        {
            // Every save the app makes today: an edit, culling, an album change, an import,
            // and a backup restored over the catalog.
            Backend backend;
            backend.openCatalog(catalog);
            QTRY_VERIFY(backend.sourceReady() && backend.photos().size() == 2);
            backend.select(0);
            QTRY_VERIFY(backend.sourceReady());
            backend.adjust(Adjustments::Exposure, 40);
            backend.finishAdjustment();
            backend.setPhotoCulling(1, 4, 1, 2);
            backend.toggleQuickCollection(0);
            backend.importPhotos({QUrl::fromLocalFile(three)});
            QTRY_VERIFY(backend.photos().size() == 3 && !backend.catalogSaving() && backend.canBackupCatalog());
            QVERIFY(backend.catalogSaveError().isEmpty());
            backend.createCatalogBackup(QUrl::fromLocalFile(backup));
            QTRY_VERIFY(!backend.catalogTransfer());
            QVERIFY2(backend.catalogTransferError().isEmpty(), qPrintable(backend.catalogTransferError()));
            QTRY_VERIFY(backend.canRestoreCatalog());
            backend.restoreCatalogBackup(QUrl::fromLocalFile(backup));
            QTRY_VERIFY(!backend.catalogTransfer());
            QVERIFY2(backend.catalogTransferError().isEmpty(), qPrintable(backend.catalogTransferError()));
            QTRY_VERIFY(backend.sourceReady() && !backend.catalogSaving());
            QVERIFY(backend.catalogSaveError().isEmpty());
        }

        // Relinking a moved original. Rows follow catalog order, so row 0 is the first photo.
        QString firstPath;
        {
            const auto contents = loadCatalog(catalog);
            QVERIFY2(contents.error.isEmpty(), qPrintable(contents.error));
            firstId = contents.photos[0].id;
            firstPath = contents.photos[0].path;
        }
        QVERIFY(QFile::rename(firstPath, moved));
        QVERIFY(relinkCatalogPhoto(catalog, firstId, firstPath, moved).isEmpty());

        const auto loaded = loadCatalog(catalog);
        QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
        QCOMPARE(loaded.photos.size(), 3);
        QCOMPARE(loaded.photos[0].path, moved);
        QCOMPARE(loaded.photos[0].edits.values[Adjustments::Exposure], 40);
        QCOMPARE(loaded.photos[1].culling.rating, 4);
        QCOMPARE(loaded.albums.first().photoIds, QStringList{firstId});
        QVERIFY2(loaded.photos[0].metadata == loadedSampleMetadata(), qPrintable(describeKeywords(loaded.photos[0])));
        PhotoMetadata second = loadedSampleMetadata();
        second.keywords = {"Second"};
        QVERIFY2(loaded.photos[1].metadata == second, qPrintable(describeKeywords(loaded.photos[1])));
        QVERIFY(loaded.photos[0].source == sampleSource() && loaded.photos[1].source == sampleSource());
        // Import caches the new photo's source metadata, and writes no edited metadata.
        QVERIFY(!loaded.photos[2].metadata && loaded.photos[2].source);
    }

    void savesOnePhotosSourceMetadata() {
        // Accepting a changed original replaces the photo's cached source within its transfer.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("catalog.sqlite3");
        auto catalog = loadCatalog(path);
        QVERIFY2(catalog.error.isEmpty(), qPrintable(catalog.error));
        CatalogPhoto photo{"p1", dir.filePath("one.png"), QSize(32, 20), {}, dir.path()};
        photo.metadata = sampleMetadata();
        photo.source = SourceMetadataRecord{};
        QVERIFY(saveCatalog(path, {photo}, "p1").isEmpty());
        catalog.lock.reset();

        QVERIFY(saveSourceMetadata(path, "p1", sampleSource()).isEmpty());
        SourceMetadataRecord invalid = sampleSource();
        invalid.gpsLongitude.reset();
        QCOMPARE(saveSourceMetadata(path, "p1", invalid), QString("The catalog contains invalid metadata."));
        QVERIFY(!saveSourceMetadata(path, "absent", sampleSource()).isEmpty());
        const auto loaded = loadCatalog(path);
        QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
        QCOMPARE(loaded.photos.size(), 1);
        QVERIFY(loaded.photos[0].source == sampleSource());
        QVERIFY(loaded.photos[0].metadata == loadedSampleMetadata());
        QCOMPARE(sqlValue(path, "SELECT count(*) FROM source_metadata").toInt(), 1);

        QVERIFY(isValidCaptureOverride("2024-06-15T14:30:45+02:00"));
        QVERIFY(!isValidCaptureOverride("2024-06-15 14:30:45"));
    }

    void deletingAPhotoCascadesToItsMetadata() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("catalog.sqlite3");
        auto catalog = loadCatalog(path);
        QVERIFY2(catalog.error.isEmpty(), qPrintable(catalog.error));
        CatalogPhoto first{"p1", dir.filePath("one.png"), QSize(32, 20), {}, dir.path()};
        first.metadata = sampleMetadata();
        first.source = sampleSource();
        CatalogPhoto second{"p2", dir.filePath("two.png"), QSize(32, 20), {}, dir.path()};
        second.metadata = PhotoMetadata{};
        second.metadata->keywords = {"beach"};
        QVERIFY(saveCatalog(path, {first, second}, "p2").isEmpty());
        catalog.lock.reset();

        QVERIFY2(runSql(path, {"DELETE FROM photos WHERE id = 'p1'"}).isEmpty(), "delete failed");
        for (const QString table : {"photo_metadata", "photo_keywords", "source_metadata"})
            QCOMPARE(sqlValue(path, "SELECT count(*) FROM " + table + " WHERE photo_id = 'p1'").toInt(), 0);
        QCOMPARE(sqlValue(path, "SELECT count(*) FROM photo_keywords WHERE photo_id = 'p2'").toInt(), 1);

        // The orphaned keywords don't stop the catalog loading, and the next metadata save removes them.
        auto loaded = loadCatalog(path);
        QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
        QCOMPARE(loaded.photos.size(), 1);
        QCOMPARE(loaded.photos[0].metadata->keywords, QStringList{"Beach"});
        QVERIFY(saveCatalog(path, loaded.photos, loaded.selection).isEmpty());
        QCOMPARE(sqlValue(path, "SELECT count(*) FROM keywords").toInt(), 1);
    }

    void rejectsInvalidStoredMetadata_data() {
        QTest::addColumn<QStringList>("statements");
        QTest::addColumn<bool>("foreignKeys");
        const auto keyword = [](const QString &name) {
            return QStringList{"INSERT INTO keywords(id, name, name_key) VALUES (100, " + name + ", 'k')",
                               "INSERT INTO photo_keywords VALUES ('p1', 100)"};
        };
        QTest::newRow("key not matching its name") << keyword("'Beach'") << true;
        const auto source = [](const QString &columns, const QString &values) {
            return QStringList{"INSERT INTO source_metadata(photo_id, read_ok, " + columns + ") VALUES ('p1', 1, " +
                               values + ")"};
        };
        const auto fields = [](const QString &columns, const QString &values) {
            return QStringList{"INSERT INTO photo_metadata(photo_id, " + columns + ") VALUES ('p1', " + values + ")"};
        };
        QTest::newRow("blank keyword") << keyword("'   '") << true;
        QTest::newRow("long keyword") << keyword("'" + QString(257, 'k') + "'") << true;
        QTest::newRow("control character") << keyword("'two' || char(10) || 'lines'") << true;
        QTest::newRow("offset too far east") << source("utc_offset_min", "841") << true;
        QTest::newRow("offset too far west") << source("utc_offset_min", "-841") << true;
        QTest::newRow("offset as text") << source("utc_offset_min", "'+02:00'") << true;
        QTest::newRow("exif-style capture time") << source("captured_at", "'2024:06:15 14:30:45'") << true;
        QTest::newRow("capture time with offset") << source("captured_at", "'2024-06-15T14:30:45+02:00'") << true;
        QTest::newRow("impossible capture time") << source("captured_at", "'2024-02-30T10:00:00'") << true;
        QTest::newRow("zero capture time") << source("captured_at", "'0000-00-00T00:00:00'") << true;
        QTest::newRow("loose override") << fields("capture_override", "'yesterday'") << true;
        QTest::newRow("iptc field as a blob") << fields("city", "X'41'") << true;
        QTest::newRow("contact field as a blob") << fields("contact_email", "X'41'") << true;
        QTest::newRow("override offset too far") << fields("capture_override", "'2024-06-15T14:30:45+15:00'") << true;
        QTest::newRow("infinite focal length") << source("focal_mm", "9e999") << true;
        QTest::newRow("negative exposure") << source("exposure_s", "-0.5") << true;
        QTest::newRow("f-number as text") << source("f_number", "'f/2.8'") << true;
        QTest::newRow("zero iso") << source("iso", "0") << true;
        QTest::newRow("zero 35 mm focal length") << source("focal_35mm", "0") << true;
        QTest::newRow("35 mm focal length as real") << source("focal_35mm", "50.5") << true;
        QTest::newRow("latitude past the pole") << source("gps_lat, gps_lon", "91, 0") << true;
        QTest::newRow("longitude alone") << source("gps_lon", "10") << true;
        QTest::newRow("read flag out of range") << QStringList{"INSERT INTO source_metadata(photo_id, read_ok) VALUES ('p1', 2)"} << true;
        QTest::newRow("malformed sidecar hash") << fields("sidecar_sha256", "'not-a-hash'") << true;
        QTest::newRow("negative sidecar size") << fields("sidecar_size", "-1") << true;
        QTest::newRow("metadata for a missing photo")
            << QStringList{"INSERT INTO photo_metadata(photo_id) VALUES ('ghost')"} << false;
        QTest::newRow("keyword link to a missing keyword")
            << QStringList{"INSERT INTO photo_keywords VALUES ('p1', 999)"} << false;
    }

    void rejectsInvalidStoredMetadata() {
        QFETCH(QStringList, statements);
        QFETCH(bool, foreignKeys);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("catalog.sqlite3");
        {
            auto catalog = loadCatalog(path);
            QVERIFY2(catalog.error.isEmpty(), qPrintable(catalog.error));
            CatalogPhoto photo{"p1", dir.filePath("one.png"), QSize(32, 20), {}, dir.path()};
            QVERIFY(saveCatalog(path, {photo}, "p1").isEmpty());
        }
        const QString error = runSql(path, statements, foreignKeys);
        QVERIFY2(error.isEmpty(), qPrintable(error));

        const auto loaded = loadCatalog(path);
        QCOMPARE(loaded.error, QString("The catalog contains invalid metadata."));
        // A backup with the same rows can't be restored either.
        const QString target = dir.filePath("target.sqlite3");
        QVERIFY(loadCatalog(target).error.isEmpty());
        const auto restored = restoreCatalog(target, path, true);
        QCOMPARE(restored.error, QString("The catalog contains invalid metadata."));
    }

    void refusesToSaveInvalidMetadata() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("catalog.sqlite3");
        auto catalog = loadCatalog(path);
        QVERIFY2(catalog.error.isEmpty(), qPrintable(catalog.error));
        const CatalogPhoto valid{"p1", dir.filePath("one.png"), QSize(32, 20), {}, dir.path()};
        QVERIFY(saveCatalog(path, {valid}, "p1").isEmpty());

        QList<CatalogPhoto> invalid;
        const auto withMetadata = [&](const std::function<void(PhotoMetadata &)> &change) {
            auto photo = valid;
            photo.metadata = PhotoMetadata{};
            change(*photo.metadata);
            invalid.append(photo);
        };
        const auto withSource = [&](const std::function<void(SourceMetadataRecord &)> &change) {
            auto photo = valid;
            photo.source = sampleSource();
            change(*photo.source);
            invalid.append(photo);
        };
        withMetadata([](PhotoMetadata &m) { m.keywords = {"fine", " \t "}; });
        withMetadata([](PhotoMetadata &m) { m.keywords = {QString(257, 'k')}; });
        withMetadata([](PhotoMetadata &m) { m.keywords = {QString("tab") + QChar('\t') + "inside"}; });
        withMetadata([](PhotoMetadata &m) { m.captureOverride = "2024-13-01T00:00:00"; });
        withMetadata([](PhotoMetadata &m) { m.sidecarSha256 = QString(64, 'G'); });
        withSource([](SourceMetadataRecord &s) { s.utcOffsetMinutes = 900; });
        withSource([](SourceMetadataRecord &s) { s.capturedAt = "2024-06-15 14:30:45"; });
        withSource([](SourceMetadataRecord &s) { s.exposureSeconds = std::numeric_limits<double>::quiet_NaN(); });
        withSource([](SourceMetadataRecord &s) { s.focalLengthMm = std::numeric_limits<double>::infinity(); });
        withSource([](SourceMetadataRecord &s) { s.gpsLatitude = 100; });
        withSource([](SourceMetadataRecord &s) { s.gpsLongitude.reset(); });
        withSource([](SourceMetadataRecord &s) { s.iso = 0; });
        for (int index = 0; index < invalid.size(); ++index) {
            const QString error = saveCatalog(path, {invalid[index]}, "p1");
            QVERIFY2(error == "The catalog contains invalid metadata.", qPrintable(QString("case %1: %2").arg(index).arg(error)));
        }
        QCOMPARE(sqlValue(path, "SELECT count(*) FROM photo_metadata").toInt(), 0);
        QCOMPARE(sqlValue(path, "SELECT count(*) FROM source_metadata").toInt(), 0);

        // The limits themselves are valid.
        auto edge = valid;
        edge.metadata = PhotoMetadata{};
        edge.metadata->keywords = {QString(256, 'k'), "Café ☕"};
        edge.metadata->captureOverride = "2024-06-15T14:30:45Z";
        edge.source = sampleSource();
        edge.source->utcOffsetMinutes = -840;
        edge.source->gpsLatitude = 90;
        edge.source->gpsLongitude = -180;
        QVERIFY(saveCatalog(path, {edge}, "p1").isEmpty());
        catalog.lock.reset();
        const auto loaded = loadCatalog(path);
        QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
        QVERIFY(loaded.photos[0].source == edge.source);
        QCOMPARE(loaded.photos[0].metadata->keywords.size(), 2);
    }

    void matchesKeywordsByCaseFoldedUnicode() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("catalog.sqlite3");
        auto catalog = loadCatalog(path);
        QVERIFY2(catalog.error.isEmpty(), qPrintable(catalog.error));
        const QString composed = QString::fromUtf8("Café");
        const QString decomposed = QString::fromUtf8("Café");
        QVERIFY(composed != decomposed);

        const auto photo = [&](const QString &id, const QStringList &keywords) {
            CatalogPhoto result{id, dir.filePath(id + ".png"), QSize(32, 20), {}, dir.path()};
            result.metadata = PhotoMetadata{};
            result.metadata->keywords = keywords;
            return result;
        };
        // Non-ASCII case and accent forms match across photos and within one. "ß" folds to
        // itself, not "ss", so "Straße" and "STRASSE" stay two keywords; capital "ẞ" matches "ß".
        const QList<CatalogPhoto> photos{
            photo("p1", {QString::fromUtf8("Ärger"), composed, QString::fromUtf8("Straße")}),
            photo("p2", {QString::fromUtf8("ärger"), decomposed, "STRASSE", QString::fromUtf8("STRAẞE")}),
            photo("p3", {QString::fromUtf8("ÄRGER"), QString::fromUtf8("ärger")})};
        QVERIFY(saveCatalog(path, photos, "p1").isEmpty());
        catalog.lock.reset();

        QCOMPARE(sqlValue(path, "SELECT count(*) FROM keywords").toInt(), 4);
        QCOMPARE(sqlValue(path, "SELECT name FROM keywords WHERE name_key = 'caf' || char(233)").toString(), composed);
        QCOMPARE(sqlValue(path, "SELECT count(*) FROM keywords WHERE name = 'Cafe' || char(769)").toInt(), 0);

        const auto loaded = loadCatalog(path);
        QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
        // Ordered by the folded form, in code point order; the first spelling saved is shown.
        QCOMPARE(loaded.photos[0].metadata->keywords,
                 QStringList({composed, QString::fromUtf8("Straße"), QString::fromUtf8("Ärger")}));
        QCOMPARE(loaded.photos[1].metadata->keywords,
                 QStringList({composed, "STRASSE", QString::fromUtf8("Straße"), QString::fromUtf8("Ärger")}));
        QCOMPARE(loaded.photos[2].metadata->keywords, QStringList({QString::fromUtf8("Ärger")}));
    }

    void savesEveryValueWithinTheSharedMetadataLimits() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("catalog.sqlite3");
        auto catalog = loadCatalog(path);
        QVERIFY2(catalog.error.isEmpty(), qPrintable(catalog.error));
        CatalogPhoto photo{"p1", dir.filePath("one.png"), QSize(32, 20), {}, dir.path()};
        auto highest = sampleSource();
        highest.utcOffsetMinutes = MetadataLimits::maxUtcOffsetMinutes;
        highest.focalLengthMm = MetadataLimits::maxFocalLengthMm;
        highest.fNumber = MetadataLimits::maxFNumber;
        highest.exposureSeconds = MetadataLimits::maxExposureSeconds;
        highest.iso = MetadataLimits::maxIso;
        highest.focalLength35mm = int(MetadataLimits::maxFocalLengthMm);
        highest.gpsLatitude = MetadataLimits::maxLatitude;
        highest.gpsLongitude = MetadataLimits::maxLongitude;
        auto lowest = highest;
        lowest.utcOffsetMinutes = -MetadataLimits::maxUtcOffsetMinutes;
        lowest.focalLengthMm = lowest.fNumber = lowest.exposureSeconds = std::numeric_limits<double>::min();
        lowest.iso = 1;
        lowest.focalLength35mm = 1;
        lowest.gpsLatitude = -MetadataLimits::maxLatitude;
        lowest.gpsLongitude = -MetadataLimits::maxLongitude;
        for (const auto &source : {highest, lowest}) {
            photo.source = source;
            QVERIFY(saveCatalog(path, {photo}, "p1").isEmpty());
        }

        // One step past any limit is refused.
        const QList<std::function<void(SourceMetadataRecord &)>> beyond{
            [](SourceMetadataRecord &s) { s.utcOffsetMinutes = MetadataLimits::maxUtcOffsetMinutes + 1; },
            [](SourceMetadataRecord &s) { s.focalLengthMm = std::nextafter(MetadataLimits::maxFocalLengthMm, 1e300); },
            [](SourceMetadataRecord &s) { s.fNumber = std::nextafter(MetadataLimits::maxFNumber, 1e300); },
            [](SourceMetadataRecord &s) { s.exposureSeconds = std::nextafter(MetadataLimits::maxExposureSeconds, 1e300); },
            [](SourceMetadataRecord &s) { s.iso = MetadataLimits::maxIso + 1; },
            [](SourceMetadataRecord &s) { s.focalLength35mm = int(MetadataLimits::maxFocalLengthMm) + 1; },
            [](SourceMetadataRecord &s) { s.gpsLatitude = std::nextafter(MetadataLimits::maxLatitude, 1e300); },
            [](SourceMetadataRecord &s) { s.fNumber = 0.0; }};
        for (const auto &change : beyond) {
            photo.source = highest;
            change(*photo.source);
            QCOMPARE(saveCatalog(path, {photo}, "p1"), QString("The catalog contains invalid metadata."));
        }
        catalog.lock.reset();
        const auto loaded = loadCatalog(path);
        QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
        QVERIFY(loaded.photos[0].source == lowest);
    }

    void savesAnythingTheMetadataReaderReturnsInOneBatch() {
        // Out-of-range, malformed, and unreadable files all read into records the catalog
        // accepts, so one odd file can never block a save of the whole batch.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString nul(QChar(0));
        const QList<QList<MetadataValue>> stamps{
            completeMetadata(),
            {{"Exif.Photo.FNumber", "65535/1"}, {"Exif.Photo.FocalLength", "20000/1"},
             {"Exif.Photo.ExposureTime", "2000000/1"}, {"Exif.Photo.DateTimeOriginal", "2024:01:01 00:00:00"},
             {"Exif.Photo.OffsetTimeOriginal", "+14:59"}, {"Exif.GPSInfo.GPSLatitudeRef", "N"},
             {"Exif.GPSInfo.GPSLatitude", "91/1 0/1 0/1"}, {"Exif.GPSInfo.GPSLongitudeRef", "E"},
             {"Exif.GPSInfo.GPSLongitude", "181/1 0/1 0/1"}, {"Exif.Photo.ISOSpeedRatings", "65535"},
             {"Exif.Photo.ISOSpeed", "4000000000"}},
            {{"Exif.Photo.DateTimeOriginal", "0000:00:00 00:00:00"}, {"Exif.Photo.OffsetTimeOriginal", "-14:00"}},
            {{"Exif.Photo.DateTimeOriginal", "2024:02:29 23:59:59"}, {"Exif.Photo.SubSecTimeOriginal", "123456789"},
             {"Exif.Photo.OffsetTimeOriginal", "+14:00"}, {"Exif.Image.Make", "Padded" + nul + nul}},
            {{"Xmp.photoshop.DateCreated", "2022-08-09T10:11:12.5-12:00"}},
            {{"Exif.Photo.FNumber", "1000/1"}, {"Exif.Photo.FocalLength", "10000/1"},
             {"Exif.Photo.ExposureTime", "1000000/1"}}};
        QList<CatalogPhoto> photos;
        for (int index = 0; index < stamps.size(); ++index) {
            const QString file = dir.filePath(QString("stamped-%1.jpg").arg(index));
            const QString problem = writeStampedPhoto(file, stamps[index]);
            QVERIFY2(problem.isEmpty(), qPrintable(problem));
            photos.append(CatalogPhoto{QString("p%1").arg(index), file, QSize(32, 24), {}, dir.path()});
        }
        const QString garbage = dir.filePath("garbage.jpg");
        QVERIFY(write(garbage, QByteArray("not a photo ").repeated(40)));
        photos.append(CatalogPhoto{"garbage", garbage, QSize(32, 24), {}, dir.path()});
        photos.append(CatalogPhoto{"missing", dir.filePath("missing.jpg"), QSize(32, 24), {}, dir.path()});
        for (auto &photo : photos) {
            const auto read = readSourceMetadata(photo.path);
            photo.source = SourceMetadataRecord{read.readOk, read.capturedAt, read.utcOffsetMinutes, read.make,
                                                read.model, read.lens, read.focalLengthMm, read.fNumber,
                                                read.exposureSeconds, read.iso, read.gpsLatitude, read.gpsLongitude,
                                                read.focalLength35mm};
        }
        // The out-of-range file reads as missing values, not as values the catalog would refuse.
        const auto &odd = *photos[1].source;
        QVERIFY(odd.readOk && !odd.fNumber && !odd.focalLengthMm && !odd.exposureSeconds);
        QVERIFY(!odd.utcOffsetMinutes && !odd.gpsLatitude && !odd.gpsLongitude);
        QVERIFY(photos[5].source->fNumber == MetadataLimits::maxFNumber);

        const QString path = dir.filePath("catalog.sqlite3");
        auto catalog = loadCatalog(path);
        QVERIFY2(catalog.error.isEmpty(), qPrintable(catalog.error));
        const QString error = saveCatalog(path, photos, "p0");
        QVERIFY2(error.isEmpty(), qPrintable(error));
        catalog.lock.reset();
        const auto loaded = loadCatalog(path);
        QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
        QCOMPARE(loaded.photos.size(), photos.size());
        for (int index = 0; index < photos.size(); ++index)
            QVERIFY2(loaded.photos[index].source == photos[index].source, qPrintable(photos[index].id));
    }

    // Issue #234, acceptance 1: each metadata condition matches the EXIF cached from real stamped photos,
    // conditions combine, and a photo read without the value is excluded rather than reported unread.
    void filtersTheLibraryByCachedCameraMetadata() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QList<QUrl> urls;
        const QStringList paths = writeStampedShoot(dir, urls);
        QCOMPARE(paths.size(), 4);
        Backend backend;
        backend.openCatalog(dir.filePath("catalog.sqlite3"), urls);
        QTRY_VERIFY(backend.sourceReady() && backend.canBackupCatalog());
        auto *library = backend.libraryModel();
        const auto shows = [&](const QVariantMap &conditions) {
            if (!library->setLibraryFilter({}, 0, 2, -1, 0, {}, conditions))
                return QStringList{"(refused)"};
            // Any photo still waiting for its metadata is read in the background first.
            if (!QTest::qWaitFor([&] { return library->unreadCount() == 0 && !backend.catalogSaving(); }))
                return QStringList{"(still unread)"};
            return fileNames(shownPaths(library));
        };
        QCOMPARE(shows({{"camera", "canon eos r5"}}), QStringList{"canon.jpg"});
        // The camera list offers each camera once, as make and model.
        QCOMPARE(library->cameras(), (QStringList{"Canon EOS R5", "FUJIFILM X-T4", "NIKON CORPORATION NIKON Z 6"}));
        QCOMPARE(library->lenses(), (QStringList{"NIKKOR Z 50mm f/1.8 S", "RF24-70mm F2.8 L IS USM"}));
        QCOMPARE(shows({{"camera", "NIKON CORPORATION NIKON Z 6"}}), QStringList{"nikon.jpg"});
        QCOMPARE(shows({{"lens", "nikkor z 50mm f/1.8 s"}}), QStringList{"nikon.jpg"});
        QCOMPARE(shows({{"isoMin", 200}, {"isoMax", 1600}}), QStringList{"fuji.jpg"});
        QCOMPARE(shows({{"isoMin", "800"}}), (QStringList{"nikon.jpg", "fuji.jpg"}));
        QCOMPARE(shows({{"focalMin", 30}, {"focalMax", 60}}), (QStringList{"canon.jpg", "nikon.jpg"}));
        QCOMPARE(shows({{"focalMax", 23}}), QStringList{"fuji.jpg"});
        QCOMPARE(shows({{"apertureMax", 2.8}}), (QStringList{"canon.jpg", "nikon.jpg"}));
        QCOMPARE(shows({{"apertureMin", "2"}}), (QStringList{"canon.jpg", "fuji.jpg"}));
        // A capture date is the date the camera's clock showed, whatever the offset.
        QCOMPARE(shows({{"capturedFrom", "2024-06-15"}, {"capturedTo", "2024-06-15"}}), QStringList{"canon.jpg"});
        QCOMPARE(shows({{"capturedTo", "2024-06-14"}}), (QStringList{"nikon.jpg", "fuji.jpg"}));
        QCOMPARE(shows({{"capturedFrom", "2024-01-01"}}), (QStringList{"canon.jpg", "nikon.jpg"}));
        QCOMPARE(shows({{"fileTypes", QStringList{"png"}}}), QStringList{"plain.png"});
        QCOMPARE(shows({{"fileTypes", QStringList{"jpeg", "tiff"}}}), (QStringList{"canon.jpg", "nikon.jpg", "fuji.jpg"}));
        QCOMPARE(shows({{"isoMax", 1000}, {"fileTypes", QStringList{"jpeg"}}, {"focalMin", 30}}), QStringList{"canon.jpg"});
        QCOMPARE(shows({{"camera", "Canon EOS R5"}, {"lens", "NIKKOR Z 50mm f/1.8 S"}}), QStringList{});
        // Blank values are no condition.
        QCOMPARE(shows({{"camera", " "}, {"isoMin", ""}, {"capturedFrom", QVariant()}}).size(), 4);
        // Out-of-range or malformed conditions are refused, leaving the filter as it was.
        const LibraryFilter before = library->libraryFilter();
        const QList<QVariantMap> refused{
            QVariantMap{{"isoMin", 0}}, QVariantMap{{"isoMin", 1600}, {"isoMax", 200}}, QVariantMap{{"isoMin", 1.5}},
            QVariantMap{{"apertureMax", "wide"}}, QVariantMap{{"focalMin", -35}}, QVariantMap{{"capturedFrom", "2024-02-30"}},
            QVariantMap{{"capturedFrom", "2024-06-15"}, {"capturedTo", "2024-06-14"}},
            QVariantMap{{"fileTypes", QStringList{"gif"}}}, QVariantMap{{"edited", 3}}};
        for (int index = 0; index < refused.size(); ++index) {
            QVERIFY2(!library->setLibraryFilter({}, 0, 2, -1, 0, {}, refused[index]), qPrintable(QString::number(index)));
            QVERIFY(library->libraryFilter() == before);
        }

        // Edited or not follows the photo's edits as they change.
        int canon = -1;
        for (int row = 0; row < backend.photoModel()->rowCount(); ++row)
            if (backend.photoModel()->index(row, 0).data(PhotoListModel::PathRole).toString() == paths[0])
                canon = row;
        QVERIFY(canon >= 0);
        QCOMPARE(shows({{"edited", 1}}), QStringList{});
        QCOMPARE(shows({{"edited", 0}}).size(), 4);
        backend.select(canon);
        QTRY_VERIFY(backend.sourceReady() && backend.selected() == canon);
        backend.adjust(Adjustments::Exposure, 80);
        backend.finishAdjustment();
        QTRY_COMPARE(fileNames(shownPaths(library)), (QStringList{"nikon.jpg", "fuji.jpg", "plain.png"}));
        QCOMPARE(shows({{"edited", 1}}), QStringList{"canon.jpg"});
        backend.undo();
        QTRY_COMPARE(library->rowCount(), 0);
        QCOMPARE(shows({{"edited", "0"}}).size(), 4);
        QTRY_VERIFY(!backend.catalogSaving());
        QVERIFY2(backend.catalogSaveError().isEmpty(), qPrintable(backend.catalogSaveError()));
    }

    // Issue #234, maintainer decision D2: the capture-time order puts photos whose time states a UTC
    // offset first, by true instant; then those without one, by their clock; then those with no capture
    // time. Library order breaks ties, and a capture-time override takes the file's place.
    void ordersByCaptureTimeWithUnknownTimesLast() {
        // The key itself: an offset gives the instant, never guessed when absent.
        LibraryPhotoFacts east, utc, local, none;
        east.captureOverride = "2024-06-15T10:00:00.250+10:00";
        utc.source = SourceMetadataRecord{};
        utc.source->readOk = true;
        utc.source->capturedAt = "2024-06-15T00:00:00.25";
        utc.source->utcOffsetMinutes = 0;
        local.source = utc.source;
        local.source->utcOffsetMinutes.reset();
        none.source = SourceMetadataRecord{};
        none.source->readOk = true;
        QCOMPARE(libraryCaptureKey(east).group, int(LibraryCaptureKey::Instant));
        QCOMPARE(libraryCaptureKey(east).milliseconds, libraryCaptureKey(utc).milliseconds);
        QCOMPARE(libraryCaptureKey(east).date, QDate(2024, 6, 15));
        QCOMPARE(libraryCaptureKey(local).group, int(LibraryCaptureKey::LocalTime));
        QCOMPARE(libraryCaptureKey(none).group, int(LibraryCaptureKey::None));
        QCOMPARE(libraryCaptureKey(LibraryPhotoFacts{}).group, int(LibraryCaptureKey::None));
        // An override without an offset is a local time, even when the file states one.
        LibraryPhotoFacts overridden = utc;
        overridden.captureOverride = "2020-01-01T00:00:00";
        QCOMPARE(libraryCaptureKey(overridden).group, int(LibraryCaptureKey::LocalTime));

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QList<QUrl> urls;
        const QStringList paths = writeStampedShoot(dir, urls);
        QCOMPARE(paths.size(), 4);
        const QString catalog = dir.filePath("catalog.sqlite3");
        // Imported in reverse, so library order is not capture order.
        const QList<QUrl> reversed(urls.crbegin(), urls.crend());
        const QStringList shoot{"canon.jpg", "nikon.jpg", "fuji.jpg", "plain.png"};
        {
            Backend backend;
            backend.openCatalog(catalog, reversed);
            QTRY_VERIFY(backend.sourceReady() && backend.canBackupCatalog());
            auto *library = backend.libraryModel();
            const QStringList libraryOrder = fileNames(shownPaths(library));
            QCOMPARE(libraryOrder.size(), 4);
            QVERIFY(libraryOrder != shoot);
            QVERIFY(library->setLibraryFilter({}, 0, 2, -1, LibraryFilter::CaptureTime));
            QTRY_COMPARE(library->unreadCount(), 0);
            // Nikon's clock says the 14th, but its instant is after Canon's.
            QTRY_COMPARE(fileNames(shownPaths(library)), shoot);
            const auto key = [&](const QString &name) { return photoKey(backend.photoModel(), dir.filePath(name)); };
            QCOMPARE(backend.setMetadataField("captureOverride", "2020-01-01T00:00:00Z", key("plain.png")), QString());
            QTRY_COMPARE(fileNames(shownPaths(library)), (QStringList{"plain.png", "canon.jpg", "nikon.jpg", "fuji.jpg"}));
            // Without an offset Canon's override joins the local times, after Fuji's earlier clock.
            QCOMPARE(backend.setMetadataField("captureOverride", "2024-06-15T10:00:00", key("canon.jpg")), QString());
            QTRY_COMPARE(fileNames(shownPaths(library)), (QStringList{"plain.png", "nikon.jpg", "fuji.jpg", "canon.jpg"}));
            // Equal instants, however stated, keep library order.
            const QStringList tied = libraryOrder.indexOf("canon.jpg") < libraryOrder.indexOf("nikon.jpg")
                                         ? QStringList{"plain.png", "canon.jpg", "nikon.jpg", "fuji.jpg"}
                                         : QStringList{"plain.png", "nikon.jpg", "canon.jpg", "fuji.jpg"};
            QCOMPARE(backend.setMetadataField("captureOverride", "2024-06-14T23:30:00-02:00", key("canon.jpg")), QString());
            QTRY_COMPARE(fileNames(shownPaths(library)), tied);
            QCOMPARE(backend.setMetadataField("captureOverride", "2024-06-15T01:30:00Z", key("canon.jpg")), QString());
            QTRY_COMPARE(fileNames(shownPaths(library)), tied);
            // Clearing the override gives the file's time back; no capture time at all comes last.
            QCOMPARE(backend.setMetadataField("captureOverride", "", key("plain.png")), QString());
            QCOMPARE(backend.setMetadataField("captureOverride", "", key("canon.jpg")), QString());
            QTRY_COMPARE(fileNames(shownPaths(library)), shoot);
            QTRY_VERIFY(!backend.catalogSaving());
            QVERIFY2(backend.catalogSaveError().isEmpty(), qPrintable(backend.catalogSaveError()));
        }
        // The cached metadata it sorted by is in the catalog, so a reopened library sorts at once.
        Backend reopened;
        reopened.openCatalog(catalog);
        QTRY_VERIFY(reopened.sourceReady());
        QVERIFY(reopened.libraryModel()->setLibraryFilter({}, 0, 2, -1, LibraryFilter::CaptureTime));
        QCOMPARE(reopened.libraryModel()->unreadCount(), 0);
        QCOMPARE(fileNames(shownPaths(reopened.libraryModel())), shoot);
    }

    // Issue #234, acceptance 2: a smart collection with the new conditions keeps them through a reopen
    // and a backup and restore, and follows capture-time overrides as they change.
    void smartCollectionsWithMetadataConditionsSurviveReopenAndRestore() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QList<QUrl> urls;
        const QStringList paths = writeStampedShoot(dir, urls);
        QCOMPARE(paths.size(), 4);
        const QString catalog = dir.filePath("catalog.sqlite3");
        const QString backup = dir.filePath("backup.sqlite3");
        const QVariantMap conditions{{"capturedFrom", "2024-06-15"}, {"capturedTo", "2024-06-30"},
                                     {"isoMax", 3200}, {"fileTypes", QStringList{"jpeg", "png"}}, {"edited", 0}};
        QString smart;
        QString rule;
        {
            Backend backend;
            backend.openCatalog(catalog, urls);
            QTRY_VERIFY(backend.sourceReady() && backend.canBackupCatalog());
            auto *library = backend.libraryModel();
            QVERIFY(library->setLibraryFilter({}, 0, 2, -1, LibraryFilter::CaptureTime, {}, conditions));
            QTRY_COMPARE(library->unreadCount(), 0);
            QCOMPARE(fileNames(shownPaths(library)), QStringList{"canon.jpg"});
            backend.createSmartCollection("June");
            QCOMPARE(backend.albums().size(), 2);
            const QVariantMap album = backend.albums()[1].toMap();
            smart = album.value("id").toString();
            QCOMPARE(album.value("capturedFrom").toString(), QString("2024-06-15"));
            QCOMPARE(album.value("isoMax").toInt(), 3200);
            QVERIFY(album.value("isoMin").isNull());
            QCOMPARE(album.value("fileTypes").toStringList(), (QStringList{"jpeg", "png"}));
            QCOMPARE(album.value("edited").toInt(), 0);
            QVERIFY(!album.value("unsupported").toBool());
            QVERIFY(library->setLibraryFilter({}, 0, 2, -1, 0));
            backend.selectAlbum(smart);
            QCOMPARE(fileNames(shownPaths(library)), QStringList{"canon.jpg"});
            // An override moving a photo into the dates adds it; one moving it out removes it.
            const auto key = [&](const QString &name) { return photoKey(backend.photoModel(), dir.filePath(name)); };
            // The collection sorts by capture time: stated offsets before local times.
            QCOMPARE(backend.setMetadataField("captureOverride", "2024-06-20T12:00:00", key("nikon.jpg")), QString());
            QCOMPARE(fileNames(shownPaths(library)), (QStringList{"canon.jpg", "nikon.jpg"}));
            QCOMPARE(backend.setMetadataField("captureOverride", "2024-07-01T00:00:00+02:00", key("canon.jpg")), QString());
            QCOMPARE(fileNames(shownPaths(library)), QStringList{"nikon.jpg"});
            QCOMPARE(backend.setMetadataField("captureOverride", "2024-06-16T09:00:00+09:00", key("fuji.jpg")), QString());
            QCOMPARE(fileNames(shownPaths(library)), (QStringList{"fuji.jpg", "nikon.jpg"}));
            // The PNG has no ISO, so an override alone doesn't bring it in.
            QCOMPARE(backend.setMetadataField("captureOverride", "2024-06-20T12:00:00", key("plain.png")), QString());
            QCOMPARE(fileNames(shownPaths(library)), (QStringList{"fuji.jpg", "nikon.jpg"}));
            QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog());
            QVERIFY2(backend.catalogSaveError().isEmpty(), qPrintable(backend.catalogSaveError()));
            rule = sqlValue(catalog, "SELECT rule FROM albums WHERE id = '" + smart + "'").toString();
            LibraryFilter stored;
            QCOMPARE(decodeLibraryRule(rule, stored), LibraryRuleRead::Supported);
            QVERIFY(stored == library->libraryFilter());
            QCOMPARE(stored.iso.maximum, std::optional<int>(3200));
            backend.createCatalogBackup(QUrl::fromLocalFile(backup));
            QTRY_VERIFY(!backend.catalogTransfer());
            QVERIFY2(backend.catalogTransferError().isEmpty(), qPrintable(backend.catalogTransferError()));
            // A change after the backup, which the restore undoes.
            QCOMPARE(backend.setMetadataField("captureOverride", "", key("fuji.jpg")), QString());
            QCOMPARE(fileNames(shownPaths(library)), QStringList{"nikon.jpg"});
            QTRY_VERIFY(!backend.catalogSaving());
        }
        Backend reopened;
        reopened.openCatalog(catalog);
        QTRY_VERIFY(reopened.sourceReady() && reopened.canRestoreCatalog());
        auto *library = reopened.libraryModel();
        reopened.selectAlbum(smart);
        QCOMPARE(library->libraryFilter().capturedTo, QDate(2024, 6, 30));
        QCOMPARE(library->libraryFilter().order, int(LibraryFilter::CaptureTime));
        QCOMPARE(fileNames(shownPaths(library)), QStringList{"nikon.jpg"});
        QCOMPARE(sqlValue(catalog, "SELECT rule FROM albums WHERE id = '" + smart + "'").toString(), rule);
        reopened.restoreCatalogBackup(QUrl::fromLocalFile(backup));
        QTRY_VERIFY(!reopened.catalogTransfer());
        QVERIFY2(reopened.catalogTransferError().isEmpty(), qPrintable(reopened.catalogTransferError()));
        reopened.selectAlbum(smart);
        QCOMPARE(fileNames(shownPaths(library)), (QStringList{"fuji.jpg", "nikon.jpg"}));
        QCOMPARE(sqlValue(catalog, "SELECT rule FROM albums WHERE id = '" + smart + "'").toString(), rule);
        // Still live after the restore.
        QTRY_VERIFY(!reopened.catalogSaving() && reopened.canBackupCatalog());
        QCOMPARE(reopened.setMetadataField("captureOverride", "", photoKey(reopened.photoModel(), paths[1])), QString());
        QCOMPARE(fileNames(shownPaths(library)), QStringList{"fuji.jpg"});
        QTRY_VERIFY(!reopened.catalogSaving());
    }

    // Issue #234, acceptance 2: a rule stored by an earlier build loads unchanged, gives the same
    // results, and keeps its exact bytes through saves, a reopen, and a backup and restore.
    void legacySmartRulesKeepTheirBytesAndResults() {
        // Every form an earlier build wrote reads as before and, unchanged, encodes as it did.
        for (const QString &legacy : {QStringLiteral(R"({"flag":2,"label":-1,"minimumRating":3,"order":0,"search":""})"),
                                      QStringLiteral(R"({"flag":1,"keywords":["Sea"],"label":2,"minimumRating":0,"order":3,"search":"photo"})")}) {
            LibraryFilter filter;
            QCOMPARE(decodeLibraryRule(legacy, filter), LibraryRuleRead::Supported);
            QVERIFY(!filter.needsSource() && !filter.needsCaptureTime() && filter.fileTypes.isEmpty());
            QCOMPARE(filter.edited, int(LibraryFilter::AnyEdits));
            QCOMPARE(encodeLibraryRule(filter), legacy);
        }
        LibraryFilter none;
        QCOMPARE(decodeLibraryRule(R"({"flag":2,"label":-1,"minimumRating":9,"order":0,"search":""})", none),
                 LibraryRuleRead::Invalid);
        QCOMPARE(decodeLibraryRule("not json", none), LibraryRuleRead::Invalid);
        QCOMPARE(decodeLibraryRule(R"({"version":0,"search":""})", none), LibraryRuleRead::Invalid);
        QCOMPARE(decodeLibraryRule(R"({"version":"2","search":""})", none), LibraryRuleRead::Invalid);
        QCOMPARE(decodeLibraryRule(R"({"search":"","flag":2,"label":-1,"minimumRating":0,"order":0,"iso":{}})", none),
                 LibraryRuleRead::Invalid);
        QCOMPARE(decodeLibraryRule(R"({"search":"","flag":2,"label":-1,"minimumRating":0,"order":0,"iso":{"min":1.5}})", none),
                 LibraryRuleRead::Invalid);
        // A rule this build writes reads back as written, and states no version (1 by default).
        LibraryFilter full;
        full.camera = "Canon EOS R5";
        full.lens = "RF24-70mm F2.8 L IS USM";
        full.iso = {100, 3200};
        full.focalLength = {24.0, std::nullopt};
        full.aperture = {std::nullopt, 5.6};
        full.capturedFrom = QDate(2024, 6, 1);
        full.fileTypes = {"raw", "jpeg"};
        full.edited = LibraryFilter::EditedOnly;
        full.order = LibraryFilter::CustomOrder;
        QVERIFY(full.isValid());
        const QString written = encodeLibraryRule(full);
        QVERIFY(!written.contains("version"));
        LibraryFilter read;
        QCOMPARE(decodeLibraryRule(written, read), LibraryRuleRead::Supported);
        QVERIFY(read == full);
        QCOMPARE(decodeLibraryRule(R"({"version":1,"search":"","flag":2,"label":-1,"minimumRating":0,"order":4})", read),
                 LibraryRuleRead::Supported);
        QCOMPARE(read.order, int(LibraryFilter::CaptureTime));

        // Through the application: a legacy rule in its own key order and spacing.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QList<QUrl> urls;
        const QStringList paths = writeThreePhotos(dir, urls);
        QCOMPARE(paths.size(), 3);
        const QString catalog = dir.filePath("catalog.sqlite3");
        const QString backup = dir.filePath("backup.sqlite3");
        QString smart;
        {
            Backend backend;
            backend.openCatalog(catalog, urls);
            QTRY_VERIFY(backend.sourceReady() && backend.canBackupCatalog());
            backend.setPhotoCulling(1, 4, 0, 0);
            backend.libraryModel()->setLibraryFilter({}, 3, 2, -1, 0);
            backend.createSmartCollection("Rated");
            smart = backend.albums()[1].toMap().value("id").toString();
            QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog());
        }
        const QString legacy = QStringLiteral(R"({ "search": "",  "order": 0, "minimumRating": 3, "flag": 2, "label": -1 })");
        QCOMPARE(runSql(catalog, {"UPDATE albums SET rule = '" + legacy + "' WHERE id = '" + smart + "'"}), QString());
        const auto storedRule = [&](const QString &path) {
            return sqlValue(path, "SELECT rule FROM albums WHERE id = '" + smart + "'").toString();
        };
        {
            Backend backend;
            backend.openCatalog(catalog);
            QTRY_VERIFY(backend.sourceReady() && backend.canBackupCatalog());
            backend.selectAlbum(smart);
            QCOMPARE(shownPaths(backend.libraryModel()), QStringList{paths[1]});
            QVERIFY(!backend.libraryModel()->ruleUnsupported());
            // Saves of photos, albums, and orders leave the rule's bytes alone.
            backend.setPhotoCulling(2, 5, 0, 0);
            QCOMPARE(shownPaths(backend.libraryModel()), (QStringList{paths[1], paths[2]}));
            backend.selectAlbum({});
            backend.createAlbum("Manual");
            QVERIFY(backend.libraryModel()->setLibraryFilter({}, 0, 2, -1, LibraryFilter::CustomOrder));
            QCOMPARE(backend.moveLibraryPhoto(photoKey(backend.photoModel(), paths[2]), 0), QString());
            QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog());
            QVERIFY2(backend.catalogSaveError().isEmpty(), qPrintable(backend.catalogSaveError()));
            QCOMPARE(storedRule(catalog), legacy);
            backend.createCatalogBackup(QUrl::fromLocalFile(backup));
            QTRY_VERIFY(!backend.catalogTransfer());
            QVERIFY2(backend.catalogTransferError().isEmpty(), qPrintable(backend.catalogTransferError()));
            QCOMPARE(storedRule(backup), legacy);
            backend.restoreCatalogBackup(QUrl::fromLocalFile(backup));
            QTRY_VERIFY(!backend.catalogTransfer());
            QVERIFY2(backend.catalogTransferError().isEmpty(), qPrintable(backend.catalogTransferError()));
            QCOMPARE(storedRule(catalog), legacy);
            backend.selectAlbum(smart);
            QCOMPARE(shownPaths(backend.libraryModel()), (QStringList{paths[1], paths[2]}));
            QTRY_VERIFY(!backend.catalogSaving());
        }
        QCOMPARE(storedRule(catalog), legacy);
        // A save from the catalog functions keeps it too.
        auto loaded = loadCatalog(catalog);
        QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
        QCOMPARE(loaded.albums[1].rule, legacy);
        QVERIFY(saveCatalog(catalog, loaded.photos, loaded.selection, loaded.albums, {}, loaded.keywordSets,
                            loaded.orders).isEmpty());
        loaded.lock.reset();
        QCOMPARE(storedRule(catalog), legacy);
    }

    // Issue #234, maintainer decision D3: a rule from a newer build (an unknown condition, or a newer
    // rule version) makes its collection unsupported: marked, showing nothing, and its stored rule never
    // rewritten through saves, a reopen, and a backup and restore.
    void smartRulesFromANewerBuildStayUnsupportedAndUnchanged() {
        const QStringList newer{
            QStringLiteral(R"({"flag":2,"label":-1,"minimumRating":0,"order":0,"search":"","colour":{"hue":30}})"),
            QStringLiteral(R"({"version":2,"flag":2,"label":-1,"minimumRating":0,"order":0,"search":""})"),
            QStringLiteral(R"({"flag":2,"label":-1,"minimumRating":0,"order":9,"search":""})"),
            QStringLiteral(R"({"flag":2,"label":-1,"minimumRating":0,"order":0,"search":"","fileTypes":["heif"]})"),
            QStringLiteral(R"({"flag":2,"label":-1,"minimumRating":0,"order":0,"search":"","iso":{"min":100,"step":2}})")};
        for (const auto &rule : newer) {
            LibraryFilter filter;
            filter.search = "untouched";
            QCOMPARE(decodeLibraryRule(rule, filter), LibraryRuleRead::Unsupported);
            QCOMPARE(filter.search, QString("untouched"));
        }

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QList<QUrl> urls;
        const QStringList paths = writeThreePhotos(dir, urls);
        QCOMPARE(paths.size(), 3);
        const QString catalog = dir.filePath("catalog.sqlite3");
        const QString backup = dir.filePath("backup.sqlite3");
        QStringList ids;
        {
            Backend backend;
            backend.openCatalog(catalog, urls);
            QTRY_VERIFY(backend.sourceReady() && backend.canBackupCatalog());
            for (int index = 0; index < 2; ++index) {
                backend.libraryModel()->setLibraryFilter({}, 0, 0, -1, 0);
                backend.createSmartCollection(QString("Newer %1").arg(index));
                ids.append(backend.albums().last().toMap().value("id").toString());
            }
            QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog());
        }
        for (int index = 0; index < ids.size(); ++index)
            QCOMPARE(runSql(catalog, {"UPDATE albums SET rule = '" + newer[index] + "' WHERE id = '" + ids[index] + "'"}),
                     QString());
        const auto storedRules = [&](const QString &path) {
            return QStringList{sqlValue(path, "SELECT rule FROM albums WHERE id = '" + ids[0] + "'").toString(),
                               sqlValue(path, "SELECT rule FROM albums WHERE id = '" + ids[1] + "'").toString()};
        };
        const QStringList expected = newer.mid(0, 2);
        // The catalog functions load it as unsupported, and save it back as stored.
        {
            auto loaded = loadCatalog(catalog);
            QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
            QCOMPARE(loaded.albums.size(), 3);
            for (int index = 1; index < 3; ++index) {
                QVERIFY(loaded.albums[index].ruleUnsupported);
                QCOMPARE(loaded.albums[index].rule, newer[index - 1]);
                QVERIFY(loaded.albums[index].filter == LibraryFilter{});
            }
            QVERIFY(saveCatalog(catalog, loaded.photos, loaded.selection, loaded.albums).isEmpty());
        }
        QCOMPARE(storedRules(catalog), expected);
        {
            Backend backend;
            backend.openCatalog(catalog);
            QTRY_VERIFY(backend.sourceReady() && backend.canBackupCatalog());
            auto *library = backend.libraryModel();
            for (int index = 0; index < ids.size(); ++index) {
                const QVariantMap album = backend.albums()[index + 1].toMap();
                QCOMPARE(album.value("id").toString(), ids[index]);
                QVERIFY(album.value("unsupported").toBool());
                backend.selectAlbum(ids[index]);
                QVERIFY(library->ruleUnsupported());
                QCOMPARE(library->rowCount(), 0);
                QCOMPARE(library->unreadCount(), 0);
                // Nothing in it can be reordered either.
                QVERIFY(library->setLibraryFilter({}, 0, 2, -1, LibraryFilter::CustomOrder));
                QCOMPARE(library->rowCount(), 0);
                QCOMPARE(backend.moveLibraryPhoto(photoKey(backend.photoModel(), paths[0]), 0), QString("order"));
            }
            // Leaving it shows the library again.
            backend.selectAlbum({});
            QVERIFY(!library->ruleUnsupported());
            QCOMPARE(library->rowCount(), 3);
            backend.setPhotoCulling(0, 3, 0, 0);
            backend.createAlbum("Another");
            QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog());
            QVERIFY2(backend.catalogSaveError().isEmpty(), qPrintable(backend.catalogSaveError()));
            QCOMPARE(storedRules(catalog), expected);
            backend.createCatalogBackup(QUrl::fromLocalFile(backup));
            QTRY_VERIFY(!backend.catalogTransfer());
            QVERIFY2(backend.catalogTransferError().isEmpty(), qPrintable(backend.catalogTransferError()));
            QCOMPARE(storedRules(backup), expected);
            backend.restoreCatalogBackup(QUrl::fromLocalFile(backup));
            QTRY_VERIFY(!backend.catalogTransfer());
            QVERIFY2(backend.catalogTransferError().isEmpty(), qPrintable(backend.catalogTransferError()));
            QCOMPARE(storedRules(catalog), expected);
            backend.selectAlbum(ids[1]);
            QVERIFY(library->ruleUnsupported());
            QCOMPARE(library->rowCount(), 0);
            QTRY_VERIFY(!backend.catalogSaving());
        }
        QCOMPARE(storedRules(catalog), expected);
    }

    // Issue #234, maintainer decision D1: custom orders for All Photos, a folder, and an album, by drag,
    // persist through a reopen and a backup and restore.
    void customOrdersPersistThroughReopenAndRestore() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QList<QUrl> urls;
        const QStringList paths = writeThreePhotos(dir, urls);
        QCOMPARE(paths.size(), 3);
        const QString catalog = dir.filePath("catalog.sqlite3");
        const QString backup = dir.filePath("backup.sqlite3");
        const QString folder = QFileInfo(paths[0]).absolutePath();
        QString album;
        const QStringList all{paths[2], paths[1], paths[0]};
        const QStringList inFolder{paths[1], paths[2], paths[0]};
        const QStringList inAlbum{paths[2], paths[0]};
        const auto check = [&](Backend &backend) {
            auto *library = backend.libraryModel();
            backend.selectAlbum({});
            library->setFolder({});
            QVERIFY(library->setLibraryFilter({}, 0, 2, -1, LibraryFilter::CustomOrder));
            QCOMPARE(shownPaths(library), all);
            library->setFolder(folder);
            QCOMPARE(shownPaths(library), inFolder);
            library->setFolder({});
            backend.selectAlbum(album);
            QVERIFY(library->setLibraryFilter({}, 0, 2, -1, LibraryFilter::LibraryOrder));
            QCOMPARE(shownPaths(library), inAlbum);
            backend.selectAlbum({});
        };
        {
            Backend backend;
            backend.openCatalog(catalog, urls);
            QTRY_VERIFY(backend.sourceReady() && backend.canBackupCatalog());
            auto *library = backend.libraryModel();
            const auto key = [&](const QString &path) { return photoKey(backend.photoModel(), path); };
            // Only a custom order (or a manual album's own order) can be rearranged.
            QCOMPARE(backend.moveLibraryPhoto(key(paths[2]), 0), QString("order"));
            QVERIFY(library->setLibraryFilter({}, 0, 2, -1, LibraryFilter::CustomOrder));
            QCOMPARE(shownPaths(library), paths);
            QCOMPARE(backend.moveLibraryPhoto(key(paths[2]), 0), QString());
            QCOMPARE(backend.moveLibraryPhoto("no such photo", 0), QString("missing"));
            QCOMPARE(backend.moveLibraryPhoto(key(paths[0]), 3), QString("missing"));
            QCOMPARE(shownPaths(library), (QStringList{paths[2], paths[0], paths[1]}));
            // A filtered view moves its photos among their own places, leaving the hidden one's.
            backend.setPhotoCulling(0, 2, 0, 0);
            backend.setPhotoCulling(1, 2, 0, 0);
            QVERIFY(library->setLibraryFilter({}, 2, 2, -1, LibraryFilter::CustomOrder));
            QCOMPARE(shownPaths(library), (QStringList{paths[0], paths[1]}));
            QCOMPARE(backend.moveLibraryPhoto(key(paths[1]), 0), QString());
            QCOMPARE(shownPaths(library), (QStringList{paths[1], paths[0]}));
            QVERIFY(library->setLibraryFilter({}, 0, 2, -1, LibraryFilter::CustomOrder));
            QCOMPARE(shownPaths(library), all);
            // The folder has an order of its own.
            library->setFolder(folder);
            QCOMPARE(shownPaths(library), paths);
            QCOMPARE(backend.moveLibraryPhoto(key(paths[0]), 2), QString());
            QCOMPARE(shownPaths(library), inFolder);
            library->setFolder({});
            QCOMPARE(shownPaths(library), all);
            // A manual album's order is its own, in its library order.
            backend.createAlbum("Picks");
            album = backend.albums().last().toMap().value("id").toString();
            backend.addPhotoToAlbum(album, 0);
            backend.addPhotoToAlbum(album, 2);
            backend.selectAlbum(album);
            QVERIFY(library->setLibraryFilter({}, 0, 2, -1, LibraryFilter::LibraryOrder));
            QCOMPARE(shownPaths(library), (QStringList{paths[0], paths[2]}));
            QCOMPARE(backend.moveLibraryPhoto(key(paths[2]), 0), QString());
            QCOMPARE(shownPaths(library), inAlbum);
            check(backend);
            QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog());
            QVERIFY2(backend.catalogSaveError().isEmpty(), qPrintable(backend.catalogSaveError()));
            backend.createCatalogBackup(QUrl::fromLocalFile(backup));
            QTRY_VERIFY(!backend.catalogTransfer());
            QVERIFY2(backend.catalogTransferError().isEmpty(), qPrintable(backend.catalogTransferError()));
            // A change after the backup, which the restore undoes.
            QVERIFY(library->setLibraryFilter({}, 0, 2, -1, LibraryFilter::CustomOrder));
            QCOMPARE(backend.moveLibraryPhoto(key(paths[1]), 0), QString());
            QCOMPARE(shownPaths(library), (QStringList{paths[1], paths[2], paths[0]}));
            QTRY_VERIFY(!backend.catalogSaving());
        }
        {
            const auto loaded = loadCatalog(catalog);
            QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
            QCOMPARE(loaded.orders.library.size(), 3);
            QCOMPARE(loaded.orders.folders.size(), 3);
        }
        QCOMPARE(sqlValue(catalog, "SELECT count(*) FROM photo_order").toInt(), 6);
        Backend reopened;
        reopened.openCatalog(catalog);
        QTRY_VERIFY(reopened.sourceReady() && reopened.canRestoreCatalog());
        QVERIFY(reopened.libraryModel()->setLibraryFilter({}, 0, 2, -1, LibraryFilter::CustomOrder));
        QCOMPARE(shownPaths(reopened.libraryModel()), (QStringList{paths[1], paths[2], paths[0]}));
        reopened.restoreCatalogBackup(QUrl::fromLocalFile(backup));
        QTRY_VERIFY(!reopened.catalogTransfer());
        QVERIFY2(reopened.catalogTransferError().isEmpty(), qPrintable(reopened.catalogTransferError()));
        check(reopened);
        QTRY_VERIFY(!reopened.catalogSaving() && reopened.canBackupCatalog());
    }

    // Issue #234 (review of PR #259): undoing a remove gives the photos back their places in All Photos',
    // the folders', and the albums' custom orders, and saves them, so they keep them after a reopen: for
    // one photo or several at once, removed and put back repeatedly, reordered meanwhile, or never placed.
    void undoingARemoveKeepsCustomOrdersAfterReopen() {
        OrderScene scene;
        const QStringList all{"d.jpg", "c.jpg", "b.jpg", "a.jpg"};
        const QStringList inFolder{"b.jpg", "d.jpg", "a.jpg", "c.jpg"};
        const QStringList inAlbum{"c.jpg", "a.jpg", "d.jpg", "b.jpg"};
        {
            Backend backend;
            scene.prepare(backend);
            QVERIFY(!QTest::currentTestFailed());
            // One photo.
            QCOMPARE(backend.removePhotos(scene.keys(backend, {"c.jpg"})), QString());
            scene.check(backend, {"d.jpg", "b.jpg", "a.jpg"}, {"b.jpg", "d.jpg", "a.jpg"}, {"a.jpg", "d.jpg", "b.jpg"});
            QVERIFY(OrderScene::settle(backend));
            QCOMPARE(backend.undoFileOperation(), QString());
            scene.check(backend, all, inFolder, inAlbum);
            QVERIFY(OrderScene::settle(backend));
            // Two at once.
            QCOMPARE(backend.removePhotos(scene.keys(backend, {"a.jpg", "d.jpg"})), QString());
            scene.check(backend, {"c.jpg", "b.jpg"}, {"b.jpg", "c.jpg"}, {"c.jpg", "b.jpg"});
            QVERIFY(OrderScene::settle(backend));
            QCOMPARE(backend.undoFileOperation(), QString());
            scene.check(backend, all, inFolder, inAlbum);
            QVERIFY(OrderScene::settle(backend));
            // Again, and two removes undone in turn.
            QCOMPARE(backend.removePhotos(scene.keys(backend, {"c.jpg"})), QString());
            QVERIFY(OrderScene::settle(backend));
            QCOMPARE(backend.removePhotos(scene.keys(backend, {"b.jpg"})), QString());
            scene.check(backend, {"d.jpg", "a.jpg"}, {"d.jpg", "a.jpg"}, {"a.jpg", "d.jpg"});
            QVERIFY(OrderScene::settle(backend));
            QCOMPARE(backend.undoFileOperation(), QString());
            QVERIFY(OrderScene::settle(backend));
            QCOMPARE(backend.undoFileOperation(), QString());
            scene.check(backend, all, inFolder, inAlbum);
            QVERIFY(!QTest::currentTestFailed());
            QVERIFY(OrderScene::settle(backend));
        }
        QCOMPARE(scene.storedOrder(0), all);
        QCOMPARE(scene.storedOrder(1), inFolder);
        {
            Backend backend;
            backend.openCatalog(scene.catalog);
            QTRY_VERIFY(backend.photos().size() == 4 && backend.sourceReady() && backend.canBackupCatalog());
            scene.check(backend, all, inFolder, inAlbum);
            QVERIFY(!QTest::currentTestFailed());

            // Reordered between the remove and its undo: b goes back after c, its neighbour before it.
            QCOMPARE(backend.removePhotos(scene.keys(backend, {"b.jpg"})), QString());
            QVERIFY(OrderScene::settle(backend));
            QCOMPARE(backend.moveLibraryPhoto(OrderScene::key(backend, scene.folder + "/a.jpg"), 0), QString());
            scene.check(backend, {"a.jpg", "d.jpg", "c.jpg"}, {"d.jpg", "a.jpg", "c.jpg"}, {"c.jpg", "a.jpg", "d.jpg"});
            QVERIFY(OrderScene::settle(backend));
            QCOMPARE(backend.undoFileOperation(), QString());
            scene.check(backend, {"a.jpg", "d.jpg", "c.jpg", "b.jpg"}, inFolder, inAlbum);
            QVERIFY(OrderScene::settle(backend));

            // A photo without a custom place follows the placed ones, before its remove and after its undo,
            // and gets no place from the undo; one removed with it gets its own back.
            const QString e = scene.folder + "/e.jpg";
            QCOMPARE(OrderScene::write(e), QString());
            backend.importPhotos({QUrl::fromLocalFile(e)});
            QTRY_VERIFY(backend.photos().size() == 5 && !backend.busy());
            QVERIFY(OrderScene::settle(backend));
            const QStringList allWithE{"a.jpg", "d.jpg", "c.jpg", "b.jpg", "e.jpg"};
            const QStringList folderWithE{"b.jpg", "d.jpg", "a.jpg", "c.jpg", "e.jpg"};
            scene.check(backend, allWithE, folderWithE, inAlbum);
            QCOMPARE(backend.removePhotos(scene.keys(backend, {"e.jpg"})), QString());
            QVERIFY(OrderScene::settle(backend));
            QCOMPARE(backend.undoFileOperation(), QString());
            scene.check(backend, allWithE, folderWithE, inAlbum);
            QVERIFY(OrderScene::settle(backend));
            QCOMPARE(backend.removePhotos(scene.keys(backend, {"c.jpg", "e.jpg"})), QString());
            scene.check(backend, {"a.jpg", "d.jpg", "b.jpg"}, {"b.jpg", "d.jpg", "a.jpg"}, {"a.jpg", "d.jpg", "b.jpg"});
            QVERIFY(OrderScene::settle(backend));
            QCOMPARE(backend.undoFileOperation(), QString());
            scene.check(backend, allWithE, folderWithE, inAlbum);
            QVERIFY(!QTest::currentTestFailed());
            QVERIFY(OrderScene::settle(backend));
        }
        QCOMPARE(scene.storedOrder(0), (QStringList{"a.jpg", "d.jpg", "c.jpg", "b.jpg"}));
        QCOMPARE(scene.storedOrder(1), inFolder);
        Backend backend;
        backend.openCatalog(scene.catalog);
        QTRY_VERIFY(backend.photos().size() == 5 && backend.sourceReady() && backend.canBackupCatalog());
        scene.check(backend, {"a.jpg", "d.jpg", "c.jpg", "b.jpg", "e.jpg"}, {"b.jpg", "d.jpg", "a.jpg", "c.jpg", "e.jpg"},
                    inAlbum);
        QTRY_VERIFY(!backend.catalogSaving());
    }

    // Issue #234 (review of PR #259): undoing a move to the trash, which removes the photos as a remove
    // does, gives them back their custom places in All Photos, the folder, and the album, after a reopen
    // too; the files come back from the trash.
    void undoingAMoveToTheTrashKeepsCustomOrdersAfterReopen() {
        OrderScene scene;
        const QStringList all{"d.jpg", "c.jpg", "b.jpg", "a.jpg"};
        const QStringList inFolder{"b.jpg", "d.jpg", "a.jpg", "c.jpg"};
        const QStringList inAlbum{"c.jpg", "a.jpg", "d.jpg", "b.jpg"};
        {
            Backend backend;
            scene.prepare(backend);
            QVERIFY(!QTest::currentTestFailed());
            QSignalSpy finished(&backend, &Backend::fileOperationFinished);
            const auto run = [&](const QString &started, const QString &operation) {
                if (!started.isEmpty() || !finished.wait(10000))
                    return false;
                const auto result = finished.takeFirst();
                return result.at(0).toString() == operation && result.at(1).toString().isEmpty();
            };
            QCOMPARE(scene.trash.trashedFiles(), QStringList());
            // One photo.
            QVERIFY(run(backend.deletePhotos(scene.keys(backend, {"c.jpg"})), "delete"));
            QCOMPARE(scene.trash.trashedFiles(), QStringList{"c.jpg"});
            scene.check(backend, {"d.jpg", "b.jpg", "a.jpg"}, {"b.jpg", "d.jpg", "a.jpg"}, {"a.jpg", "d.jpg", "b.jpg"});
            QVERIFY(OrderScene::settle(backend));
            QVERIFY(run(backend.undoFileOperation(), "undoDelete"));
            scene.check(backend, all, inFolder, inAlbum);
            QVERIFY(OrderScene::settle(backend));
            // Two at once.
            QVERIFY(run(backend.deletePhotos(scene.keys(backend, {"a.jpg", "d.jpg"})), "delete"));
            scene.check(backend, {"c.jpg", "b.jpg"}, {"b.jpg", "c.jpg"}, {"c.jpg", "b.jpg"});
            QVERIFY(OrderScene::settle(backend));
            QVERIFY(run(backend.undoFileOperation(), "undoDelete"));
            scene.check(backend, all, inFolder, inAlbum);
            QVERIFY(OrderScene::settle(backend));
            // Reordered between the delete and its undo: b goes back after c, its neighbour before it.
            QVERIFY(run(backend.deletePhotos(scene.keys(backend, {"b.jpg"})), "delete"));
            QVERIFY(OrderScene::settle(backend));
            QCOMPARE(backend.moveLibraryPhoto(OrderScene::key(backend, scene.folder + "/a.jpg"), 0), QString());
            QVERIFY(OrderScene::settle(backend));
            QVERIFY(run(backend.undoFileOperation(), "undoDelete"));
            scene.check(backend, {"a.jpg", "d.jpg", "c.jpg", "b.jpg"}, inFolder, inAlbum);
            QVERIFY(!QTest::currentTestFailed());
            QVERIFY(OrderScene::settle(backend));
        }
        QVERIFY(scene.trash.trashedFiles().isEmpty());
        for (const auto &path : std::as_const(scene.paths))
            QVERIFY2(QFileInfo(path).isFile(), qPrintable(path));
        QCOMPARE(scene.storedOrder(0), (QStringList{"a.jpg", "d.jpg", "c.jpg", "b.jpg"}));
        QCOMPARE(scene.storedOrder(1), inFolder);
        Backend backend;
        backend.openCatalog(scene.catalog);
        QTRY_VERIFY(backend.photos().size() == 4 && backend.sourceReady() && backend.canBackupCatalog());
        scene.check(backend, {"a.jpg", "d.jpg", "c.jpg", "b.jpg"}, inFolder, inAlbum);
        QTRY_VERIFY(!backend.catalogSaving());
    }

    // Issue #234, maintainer decision D1: a catalog from the previous schema (v11) opens, migrates to
    // v12 with empty custom orders, and keeps its photos and rules; the new orders then save.
    void migratesAVersion11CatalogAddingCustomOrders() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QList<QUrl> urls;
        const QStringList paths = writeThreePhotos(dir, urls);
        QCOMPARE(paths.size(), 3);
        const QString catalog = dir.filePath("catalog.sqlite3");
        QString rule;
        {
            Backend backend;
            backend.openCatalog(catalog, urls);
            QTRY_VERIFY(backend.sourceReady() && backend.canBackupCatalog());
            backend.setPhotoCulling(1, 4, 0, 0);
            backend.libraryModel()->setLibraryFilter({}, 3, 2, -1, 0);
            backend.createSmartCollection("Rated");
            QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog());
        }
        // Version 11 is version 12 without photo_order, and version 12 is version 13 without the IPTC columns.
        QCOMPARE(runSql(catalog, withoutIptcColumns() + QStringList{"DROP TABLE photo_order", "PRAGMA user_version = 11"}),
                 QString());
        QCOMPARE(sqlValue(catalog, "PRAGMA user_version").toInt(), 11);
        rule = sqlValue(catalog, "SELECT rule FROM albums WHERE kind = 1").toString();
        QVERIFY(!rule.isEmpty());
        {
            Backend backend;
            backend.openCatalog(catalog);
            QTRY_VERIFY(backend.sourceReady() && backend.canBackupCatalog());
            QCOMPARE(sqlValue(catalog, "PRAGMA user_version").toInt(), 14);
            QCOMPARE(sqlValue(catalog, "SELECT count(*) FROM photo_order").toInt(), 0);
            QCOMPARE(sqlValue(catalog, "SELECT rule FROM albums WHERE kind = 1").toString(), rule);
            auto *library = backend.libraryModel();
            QCOMPARE(backend.photoModel()->rowCount(), 3);
            QVERIFY(library->setLibraryFilter({}, 0, 2, -1, LibraryFilter::CustomOrder));
            QCOMPARE(shownPaths(library), paths);
            QCOMPARE(backend.moveLibraryPhoto(photoKey(backend.photoModel(), paths[2]), 0), QString());
            QTRY_VERIFY(!backend.catalogSaving());
            QVERIFY2(backend.catalogSaveError().isEmpty(), qPrintable(backend.catalogSaveError()));
        }
        const auto loaded = loadCatalog(catalog);
        QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
        QCOMPARE(loaded.orders.library.size(), 3);
        QCOMPARE(loaded.photos.size(), 3);
        QCOMPARE(sqlValue(catalog, "SELECT rule FROM albums WHERE kind = 1").toString(), rule);
    }

    // Issue #235: a v12 catalog opens as v13 with every photo's metadata intact, its IPTC fields empty
    // and marked unread, so a sidecar write leaves the sidecar's own IPTC properties alone.
    void migratesAVersion12CatalogMarkingIptcFieldsUnread() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("catalog.sqlite3");
        PhotoMetadata v12 = sampleMetadata();
        v12.iptc = {};
        v12.iptcUnread = 0;
        {
            auto catalog = loadCatalog(path);
            QVERIFY2(catalog.error.isEmpty(), qPrintable(catalog.error));
            CatalogPhoto first{"p1", dir.filePath("one.png"), QSize(32, 20), {}, dir.path()};
            first.metadata = v12;
            first.source = sampleSource();
            CatalogPhoto second{"p2", dir.filePath("two.png"), QSize(32, 20), {}, dir.path()};
            QVERIFY(saveCatalog(path, {first, second}, "p1").isEmpty());
        }
        QCOMPARE(runSql(path, withoutIptcColumns() + QStringList{"PRAGMA user_version = 12"}), QString());
        QCOMPARE(sqlValue(path, "SELECT count(*) FROM pragma_table_info('photo_metadata') WHERE name = 'city'").toInt(), 0);
        // A copy kept as a v12 backup.
        const QString backup = dir.filePath("v12-backup.sqlite3");
        QVERIFY(QFile::copy(path, backup));

        PhotoMetadata expected = loadedSampleMetadata();
        expected.iptc = {};
        expected.iptcUnread = iptc::allFields;
        const auto check = [&](const CatalogContents &contents) {
            QVERIFY2(contents.error.isEmpty(), qPrintable(contents.error));
            QCOMPARE(contents.photos.size(), 2);
            QVERIFY(contents.photos[0].metadata);
            QCOMPARE(contents.photos[0].metadata->title, expected.title);
            QCOMPARE(contents.photos[0].metadata->keywords, expected.keywords);
            QVERIFY(contents.photos[0].metadata == expected);
            QVERIFY(contents.photos[0].source == sampleSource());
            QVERIFY(!contents.photos[1].metadata);
        };
        auto loaded = loadCatalog(path);
        check(loaded);
        QCOMPARE(sqlValue(path, "PRAGMA user_version").toInt(), 14);
        for (const auto &field : iptc::fields)
            QCOMPARE(sqlValue(path, QString("SELECT %1 FROM photo_metadata").arg(QLatin1String(field.column))).toString(),
                     QString());
        QCOMPARE(sqlValue(path, "SELECT iptc_unread FROM photo_metadata").toLongLong(), qlonglong(iptc::allFields));

        // An edited field becomes the catalog's; the rest stay unread through a save and a reopen.
        loaded.photos[0].metadata->iptc[iptc::Headline] = "Harbour";
        loaded.photos[0].metadata->iptcUnread &= ~iptc::bit(iptc::Headline);
        QVERIFY(saveCatalog(path, loaded.photos, loaded.selection, loaded.albums).isEmpty());
        loaded.lock.reset();
        loaded = loadCatalog(path);
        QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
        QCOMPARE(loaded.photos[0].metadata->iptc[iptc::Headline], QString("Harbour"));
        QCOMPARE(loaded.photos[0].metadata->iptcUnread, iptc::allFields & ~iptc::bit(iptc::Headline));
        loaded.lock.reset();

        // A v12 backup restores the same way.
        const QString target = dir.filePath("restored.sqlite3");
        QVERIFY(loadCatalog(target).error.isEmpty());
        auto restored = restoreCatalog(target, backup, true);
        check(restored.catalog);
        restored.catalog.lock.reset();
        check(loadCatalog(target));
    }

    // Issue #236, acceptance 1, through the catalog: a tree built, a keyword moved and renamed, photos
    // keep their keywords (linked by id), through a reopen and a backup and restore.
    void movesAndRenamesTreeKeywordsKeepingPhotosTaggedThroughReopenAndRestore() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("catalog.sqlite3");
        auto catalog = loadCatalog(path);
        QVERIFY2(catalog.error.isEmpty(), qPrintable(catalog.error));
        CatalogPhoto first{"p1", dir.filePath("one.png"), QSize(32, 20), {}, dir.path()};
        first.metadata = PhotoMetadata{};
        first.metadata->keywords = {"Places|Canada|Edmonton", "Sea"};
        CatalogPhoto second{"p2", dir.filePath("two.png"), QSize(32, 20), {}, dir.path()};
        second.metadata = PhotoMetadata{};
        second.metadata->keywords = {" Places | France | Paris "};
        QVERIFY(saveCatalog(path, {first, second}, "p1").isEmpty());
        catalog.lock.reset();
        auto loaded = loadCatalog(path);
        QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
        QCOMPARE(treePaths(loaded.keywordTree), (QStringList{"Places", "Places|Canada", "Places|Canada|Edmonton",
                                                             "Places|France", "Places|France|Paris", "Sea"}));
        QCOMPARE(keywordsAt(loaded, first.path), (QStringList{"Places|Canada|Edmonton", "Sea"}));
        QCOMPARE(keywordsAt(loaded, second.path), QStringList{"Places|France|Paris"});
        const QVariant edmontonId = sqlValue(path, "SELECT id FROM keywords WHERE name = 'Edmonton'");
        loaded.lock.reset();

        // A move (under a parent that doesn't exist yet), a rename, and synonyms, saved with no photo.
        const QList<CatalogKeywordChange> changes{
            {CatalogKeywordChange::Move, "Places|Canada", "Places|North America", {}},
            {CatalogKeywordChange::Rename, "Places|North America|Canada|Edmonton", "Amiskwaciy", {}},
            {CatalogKeywordChange::SetSynonyms, "Places|North America|Canada|Amiskwaciy", {}, {"YEG", "yeg", "Edmonton"}}};
        QVERIFY(saveCatalog(path, {}, "p1", std::nullopt, changes).isEmpty());
        const auto check = [&](const CatalogContents &contents) {
            QVERIFY2(contents.error.isEmpty(), qPrintable(contents.error));
            QCOMPARE(treePaths(contents.keywordTree),
                     (QStringList{"Places", "Places|France", "Places|France|Paris", "Places|North America",
                                  "Places|North America|Canada", "Places|North America|Canada|Amiskwaciy", "Sea"}));
            QCOMPARE(contents.keywordTree[5].synonyms, (QStringList{"YEG", "Edmonton"}));
            QCOMPARE(keywordsAt(contents, first.path), (QStringList{"Places|North America|Canada|Amiskwaciy", "Sea"}));
            QCOMPARE(keywordsAt(contents, second.path), QStringList{"Places|France|Paris"});
        };
        check(loadCatalog(path));
        // The photo is still linked to the same keyword row.
        QCOMPARE(sqlValue(path, "SELECT keyword_id FROM photo_keywords JOIN keywords ON keywords.id = keyword_id "
                                "WHERE photo_id = 'p1' AND name = 'Amiskwaciy'"), edmontonId);

        // Saving what was loaded changes nothing; a backup and restore carry the tree.
        {
            auto again = loadCatalog(path);
            QVERIFY(saveCatalog(path, again.photos, again.selection, again.albums, {}, again.keywordSets).isEmpty());
        }
        check(loadCatalog(path));
        const QString backup = dir.filePath("backup.sqlite3");
        QVERIFY(backupCatalog(path, backup).isEmpty());
        check(loadCatalog(backup));
        const QString target = dir.filePath("restored.sqlite3");
        QVERIFY(loadCatalog(target).error.isEmpty());
        const auto restored = restoreCatalog(target, backup, true);
        QVERIFY2(restored.error.isEmpty(), qPrintable(restored.error));
        check(restored.catalog);
        check(loadCatalog(target));

        // Refused changes write nothing: a sibling's name, a move under its own child, and a name holding "|".
        for (const auto &refused : QList<CatalogKeywordChange>{
                 {CatalogKeywordChange::Rename, "Places|France", "north america", {}},
                 {CatalogKeywordChange::Move, "Places", "Places|France", {}},
                 {CatalogKeywordChange::Rename, "Places|France", "Fr|ance", {}}}) {
            QVERIFY2(!saveCatalog(path, {}, "p1", std::nullopt, {refused}).isEmpty(), qPrintable(refused.value));
            check(loadCatalog(path));
        }
        // A case-only rename is a rename.
        QVERIFY(saveCatalog(path, {}, "p1", std::nullopt, {{CatalogKeywordChange::Rename, "Sea", "SEA", {}}}).isEmpty());
        QCOMPARE(keywordsAt(loadCatalog(path), first.path), (QStringList{"Places|North America|Canada|Amiskwaciy", "SEA"}));

        // Keywords below the top level stay when no photo uses them; an unused top-level keyword goes.
        first.metadata->keywords = {"Lonely"};
        second.metadata->keywords = {};
        QVERIFY(saveCatalog(path, {first, second}, "p1").isEmpty());
        first.metadata->keywords = {};
        QVERIFY(saveCatalog(path, {first}, "p1").isEmpty());
        QCOMPARE(treePaths(loadCatalog(path).keywordTree),
                 (QStringList{"Places", "Places|France", "Places|France|Paris", "Places|North America",
                              "Places|North America|Canada", "Places|North America|Canada|Amiskwaciy"}));
    }

    // Issue #236, decision 4: the same name under two parents is two keywords.
    void keepsTheSameKeywordNameUnderTwoParents() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("catalog.sqlite3");
        auto catalog = loadCatalog(path);
        QVERIFY2(catalog.error.isEmpty(), qPrintable(catalog.error));
        const auto photo = [&](const QString &id, const QStringList &keywords) {
            CatalogPhoto result{id, dir.filePath(id + ".png"), QSize(32, 20), {}, dir.path()};
            result.metadata = PhotoMetadata{};
            result.metadata->keywords = keywords;
            return result;
        };
        QVERIFY(saveCatalog(path, {photo("p1", {"Places|France|Paris"}), photo("p2", {"Places|Texas|PARIS"}),
                                   photo("p3", {"Paris", "places|france|paris"})}, "p1").isEmpty());
        catalog.lock.reset();
        QCOMPARE(sqlValue(path, "SELECT count(*) FROM keywords WHERE name_key = 'paris'").toInt(), 3);
        const auto loaded = loadCatalog(path);
        QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
        QCOMPARE(keywordsAt(loaded, dir.filePath("p1.png")), QStringList{"Places|France|Paris"});
        QCOMPARE(keywordsAt(loaded, dir.filePath("p2.png")), QStringList{"Places|Texas|PARIS"});
        // p3's second spelling is France's Paris, by key.
        QCOMPARE(keywordsAt(loaded, dir.filePath("p3.png")), (QStringList{"Paris", "Places|France|Paris"}));
        QCOMPARE(treePaths(loaded.keywordTree), (QStringList{"Paris", "Places", "Places|France", "Places|France|Paris",
                                                             "Places|Texas", "Places|Texas|PARIS"}));
        // Two of one name under one parent are still refused by the catalog.
        QVERIFY(!runSql(path, {"INSERT INTO keywords(name, name_key, parent_id) "
                               "SELECT 'paris', 'paris', id FROM keywords WHERE name = 'France'"}).isEmpty());
        QVERIFY(!runSql(path, {"INSERT INTO keywords(name, name_key) VALUES ('PARIS', 'paris')"}).isEmpty());
    }

    // Issue #236, decision 5, as a rule: a parent matches its children at any depth.
    void keywordRulesMatchChildrenOfAParent() {
        QVERIFY(keywordMatches("Places|Canada|Edmonton", "Places"));
        QVERIFY(keywordMatches("Places|Canada|Edmonton", "canada"));
        QVERIFY(keywordMatches("Places|Canada|Edmonton", " places | CANADA "));
        QVERIFY(keywordMatches("Places|Canada|Edmonton", "Edmonton"));
        QVERIFY(keywordMatches("Places|Canada|Edmonton", "Places|Canada|Edmonton"));
        QVERIFY(!keywordMatches("Places|Canada|Edmonton", "Plac"));
        QVERIFY(!keywordMatches("Places|Canada|Edmonton", "Places|Edmonton"));
        QVERIFY(!keywordMatches("Places|Canada", "Edmonton"));
        // Top-level keywords match as before the tree.
        QVERIFY(keywordMatches("Beach", "BEACH"));
        QVERIFY(!keywordMatches("Beach", "Beaches"));
        QVERIFY(isValidKeywordPath(QString(200, 'a') + "|" + QString(200, 'b')));
        QVERIFY(!isValidKeywordPath(QString(257, 'a')));
        QVERIFY(!isValidKeywordNodeName("a|b"));
    }

    // Issue #236, decision 1: a v10 catalog migrates, keeping every keyword row and each photo's keywords.
    void migratesAVersion10CatalogKeepingEveryPhotosKeywords() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("catalog.sqlite3");
        {
            auto catalog = loadCatalog(path);
            QVERIFY2(catalog.error.isEmpty(), qPrintable(catalog.error));
            CatalogPhoto first{"p1", dir.filePath("one.png"), QSize(32, 20), {}, dir.path()};
            first.metadata = sampleMetadata();
            CatalogPhoto second{"p2", dir.filePath("two.png"), QSize(32, 20), {}, dir.path()};
            second.metadata = PhotoMetadata{};
            second.metadata->keywords = {"BEACH", "Forest"};
            QVERIFY(saveCatalog(path, {first, second}, "p1").isEmpty());
        }
        // The keyword table as v7 to v10 had it, with the v11 tables gone.
        const QString error = runSql(path, withoutIptcColumns() +
                                               QStringList{"CREATE TABLE keywords_v10 (id INTEGER PRIMARY KEY, name TEXT NOT NULL, "
                                            "name_key TEXT NOT NULL UNIQUE)",
                                            "INSERT INTO keywords_v10 SELECT id, name, name_key FROM keywords",
                                            "DROP TABLE photo_order", "DROP TABLE keyword_set_members",
                                            "DROP TABLE keyword_sets",
                                            "DROP TABLE keyword_synonyms", "DROP TABLE keywords",
                                            "ALTER TABLE keywords_v10 RENAME TO keywords", "PRAGMA user_version = 10"},
                                     false);
        QVERIFY2(error.isEmpty(), qPrintable(error));
        const QVariant beachId = sqlValue(path, "SELECT id FROM keywords WHERE name = 'Beach'");
        QVERIFY(beachId.isValid());

        auto migrated = loadCatalog(path);
        QVERIFY2(migrated.error.isEmpty(), qPrintable(migrated.error));
        QCOMPARE(sqlValue(path, "PRAGMA user_version").toInt(), 14);
        QCOMPARE(keywordsAt(migrated, dir.filePath("one.png")), loadedSampleMetadata().keywords);
        QCOMPARE(keywordsAt(migrated, dir.filePath("two.png")), (QStringList{"Beach", "Forest"}));
        // Every keyword is a top-level keyword with its id.
        QCOMPARE(treePaths(migrated.keywordTree), (QStringList{"apple", "Beach", "Forest", "sunset", "Zebra"}));
        QCOMPARE(sqlValue(path, "SELECT id FROM keywords WHERE name = 'Beach'"), beachId);
        QCOMPARE(sqlValue(path, "SELECT count(*) FROM keywords WHERE parent_id IS NOT NULL").toInt(), 0);
        QVERIFY(migrated.keywordSets.isEmpty());
        // The migrated catalog takes a tree, with a name it already holds under a parent.
        auto update = *std::find_if(migrated.photos.cbegin(), migrated.photos.cend(),
                                    [](const CatalogPhoto &photo) { return photo.id == "p2"; });
        update.metadata->keywords = {"Beach", "Places|Beach"};
        QVERIFY(saveCatalog(path, {update}, "p1").isEmpty());
        migrated.lock.reset();
        const auto reopened = loadCatalog(path);
        QVERIFY2(reopened.error.isEmpty(), qPrintable(reopened.error));
        QCOMPARE(keywordsAt(reopened, dir.filePath("two.png")), (QStringList{"Beach", "Places|Beach"}));
        QCOMPARE(keywordsAt(reopened, dir.filePath("one.png")), loadedSampleMetadata().keywords);
    }

    // Issue #236: a top-level keyword stored before v11 whose name holds "|" stays one keyword, not
    // the path "a|b": through a reload and a resave, a sidecar write, an export, and a filter.
    void keepsALegacyKeywordHoldingTheSeparatorAsOneKeyword() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("catalog.sqlite3");
        const QString photoPath = dir.filePath("one.png");
        {
            auto catalog = loadCatalog(path);
            QVERIFY2(catalog.error.isEmpty(), qPrintable(catalog.error));
            CatalogPhoto photo{"p1", photoPath, QSize(32, 20), {}, dir.path()};
            photo.metadata = PhotoMetadata{};
            photo.metadata->keywords = {"placeholder", "Sea"};
            QVERIFY(saveCatalog(path, {photo}, "p1").isEmpty());
        }
        // The keyword table as v10 had it, where a keyword could be named "a|b".
        const QString error = runSql(path, withoutIptcColumns() + QStringList{"CREATE TABLE keywords_v10 (id INTEGER PRIMARY KEY, name TEXT NOT NULL, "
                                            "name_key TEXT NOT NULL UNIQUE)",
                                            "INSERT INTO keywords_v10 SELECT id, name, name_key FROM keywords",
                                            "UPDATE keywords_v10 SET name = 'a|b', name_key = 'a|b' "
                                            "WHERE name = 'placeholder'",
                                            "DROP TABLE photo_order", "DROP TABLE keyword_set_members",
                                            "DROP TABLE keyword_sets",
                                            "DROP TABLE keyword_synonyms", "DROP TABLE keywords",
                                            "ALTER TABLE keywords_v10 RENAME TO keywords", "PRAGMA user_version = 10"},
                                     false);
        QVERIFY2(error.isEmpty(), qPrintable(error));
        const QVariant legacyId = sqlValue(path, "SELECT id FROM keywords WHERE name = 'a|b'");
        QVERIFY(legacyId.isValid());

        // In memory it is marked as one name, apart from the path "a|b".
        const QString legacy = KeywordLiteralMark + QStringLiteral("a|b");
        QVERIFY(keywordKey(legacy) != keywordKey("a|b"));
        QCOMPARE(keywordPathParts(legacy), QStringList{"a|b"});
        QCOMPARE(keywordLeaf(legacy), QString("a|b"));
        QVERIFY(keywordParent(legacy).isEmpty());
        QCOMPARE(keywordPath({"a|b"}), legacy);
        QVERIFY(isValidKeywordPath(legacy));
        QVERIFY(!isValidKeywordNodeName(legacy));

        auto migrated = loadCatalog(path);
        QVERIFY2(migrated.error.isEmpty(), qPrintable(migrated.error));
        QCOMPARE(keywordsAt(migrated, photoPath), (QStringList{legacy, "Sea"}));
        QCOMPARE(treePaths(migrated.keywordTree), (QStringList{legacy, "Sea"}));
        const auto photo = *std::find_if(migrated.photos.cbegin(), migrated.photos.cend(),
                                         [](const CatalogPhoto &each) { return each.id == "p1"; });

        // A resave keeps the one row, at the top level, with its id; nothing is split into "a" and "b".
        QVERIFY(saveCatalog(path, {photo}, "p1").isEmpty());
        migrated.lock.reset();
        auto reopened = loadCatalog(path);
        QVERIFY2(reopened.error.isEmpty(), qPrintable(reopened.error));
        QCOMPARE(keywordsAt(reopened, photoPath), (QStringList{legacy, "Sea"}));
        QCOMPARE(sqlValue(path, "SELECT id FROM keywords WHERE name = 'a|b' AND parent_id IS NULL"), legacyId);
        QCOMPARE(sqlValue(path, "SELECT count(*) FROM keywords WHERE name_key IN ('a', 'b')").toInt(), 0);
        reopened.lock.reset();

        // A sidecar write keeps dc:subject "a|b" as Lightroom wrote it and adds no hierarchy for it.
        const QByteArray lightroom =
            "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
            "<rdf:Description rdf:about=\"\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\">"
            "<dc:subject><rdf:Bag><rdf:li>a|b</rdf:li><rdf:li>Sea</rdf:li></rdf:Bag></dc:subject>"
            "</rdf:Description></rdf:RDF></x:xmpmeta>";
        const QString sidecar = sidecarPathFor(photoPath);
        {
            QFile file(sidecar);
            QVERIFY(file.open(QIODevice::WriteOnly));
            QCOMPARE(file.write(lightroom), lightroom.size());
        }
        const auto before = readSidecar(sidecar);
        QVERIFY2(before.readOk, qPrintable(before.error));
        const auto written = writeSidecarFile(photoPath, *photo.metadata, before.sha256);
        QVERIFY2(written.status == SidecarWrite::Written, qPrintable(written.reason));
        QByteArray bytes;
        const auto after = readSidecar(sidecar, &bytes);
        QVERIFY2(after.readOk, qPrintable(after.error));
        QCOMPARE(after.keywords, (QStringList{"a|b", "Sea"}));
        QVERIFY(!bytes.contains("hierarchicalSubject"));

        // An export names it once, with no parent and no hierarchy.
        const auto exported = exportMetadataFor(*photo.metadata, std::nullopt, false, {});
        QCOMPARE(exported.keywords, (QStringList{"a|b", "Sea"}));
        QVERIFY(exported.hierarchy.isEmpty());

        // A filter on a part of the name doesn't match it; one on the keyword does.
        QVERIFY(!keywordMatches(legacy, "b"));
        QVERIFY(!keywordMatches(legacy, "a"));
        QVERIFY(keywordMatches(legacy, legacy));
        // The path "a|b" is a different keyword: "b" matches it, and it has a parent.
        QVERIFY(keywordMatches("a|b", "b"));
        QCOMPARE(keywordParent("a|b"), QString("a"));
    }

    // Issue #236: once "b" moves under "a", the path "a|b" is that child, not a legacy top-level keyword
    // named "a|b". Photos keep both through a save and a reload.
    void keepsAMovedKeywordApartFromALegacyKeywordSpelledTheSame() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("catalog.sqlite3");
        const QString firstPath = dir.filePath("one.png");
        const QString secondPath = dir.filePath("two.png");
        {
            auto catalog = loadCatalog(path);
            QVERIFY2(catalog.error.isEmpty(), qPrintable(catalog.error));
            CatalogPhoto first{"p1", firstPath, QSize(32, 20), {}, dir.path()};
            first.metadata = PhotoMetadata{};
            first.metadata->keywords = {"placeholder", "a", "b"};
            CatalogPhoto second{"p2", secondPath, QSize(32, 20), {}, dir.path()};
            second.metadata = PhotoMetadata{};
            second.metadata->keywords = {"b"};
            QVERIFY(saveCatalog(path, {first, second}, "p1").isEmpty());
        }
        // The keyword table as v10 had it, with top-level "a", "b", and "a|b".
        const QString error = runSql(path, withoutIptcColumns() + QStringList{"CREATE TABLE keywords_v10 (id INTEGER PRIMARY KEY, name TEXT NOT NULL, "
                                            "name_key TEXT NOT NULL UNIQUE)",
                                            "INSERT INTO keywords_v10 SELECT id, name, name_key FROM keywords",
                                            "UPDATE keywords_v10 SET name = 'a|b', name_key = 'a|b' "
                                            "WHERE name = 'placeholder'",
                                            "DROP TABLE photo_order", "DROP TABLE keyword_set_members",
                                            "DROP TABLE keyword_sets",
                                            "DROP TABLE keyword_synonyms", "DROP TABLE keywords",
                                            "ALTER TABLE keywords_v10 RENAME TO keywords", "PRAGMA user_version = 10"},
                                     false);
        QVERIFY2(error.isEmpty(), qPrintable(error));
        const QVariant legacyId = sqlValue(path, "SELECT id FROM keywords WHERE name = 'a|b'");
        const QVariant aId = sqlValue(path, "SELECT id FROM keywords WHERE name = 'a'");
        const QVariant bId = sqlValue(path, "SELECT id FROM keywords WHERE name = 'b'");
        QVERIFY(legacyId.isValid() && aId.isValid() && bId.isValid());
        const QString legacy = KeywordLiteralMark + QStringLiteral("a|b");

        auto migrated = loadCatalog(path);
        QVERIFY2(migrated.error.isEmpty(), qPrintable(migrated.error));
        QCOMPARE(keywordsAt(migrated, firstPath), (QStringList{legacy, "a", "b"}));
        QCOMPARE(keywordsAt(migrated, secondPath), QStringList{"b"});

        // Move "b" under "a" and save the photos as the move leaves them in memory.
        QList<CatalogPhoto> photos = migrated.photos;
        for (auto &photo : photos)
            photo.metadata->keywords[photo.metadata->keywords.indexOf("b")] = QStringLiteral("a|b");
        const QList<CatalogKeywordChange> changes{{CatalogKeywordChange::Move, "b", "a", {}}};
        QVERIFY(saveCatalog(path, photos, "p1", std::nullopt, changes).isEmpty());
        migrated.lock.reset();

        const auto check = [&](const CatalogContents &contents) {
            QVERIFY2(contents.error.isEmpty(), qPrintable(contents.error));
            QCOMPARE(treePaths(contents.keywordTree), (QStringList{legacy, "a", "a|b"}));
            QCOMPARE(keywordsAt(contents, firstPath), (QStringList{legacy, "a", "a|b"}));
            QCOMPARE(keywordsAt(contents, secondPath), QStringList{"a|b"});
        };
        auto reopened = loadCatalog(path);
        check(reopened);
        // Each keeps its row: the legacy one at the top level, "b" under "a".
        QCOMPARE(sqlValue(path, "SELECT id FROM keywords WHERE name = 'a|b' AND parent_id IS NULL"), legacyId);
        QCOMPARE(sqlValue(path, "SELECT parent_id FROM keywords WHERE id = " + bId.toString()), aId);
        QCOMPARE(sqlValue(path, "SELECT count(*) FROM photo_keywords WHERE photo_id = 'p2'").toInt(), 1);
        QCOMPARE(sqlValue(path, "SELECT keyword_id FROM photo_keywords WHERE photo_id = 'p2'"), bId);
        QVERIFY(!sqlValue(path, "SELECT group_concat(name, '') FROM keywords").toString().contains(KeywordLiteralMark));

        // A resave of what was loaded changes nothing.
        const auto second = *std::find_if(reopened.photos.cbegin(), reopened.photos.cend(),
                                          [](const CatalogPhoto &each) { return each.id == "p2"; });
        QVERIFY(saveCatalog(path, reopened.photos, reopened.selection).isEmpty());
        reopened.lock.reset();
        check(loadCatalog(path));

        // p2's export carries the hierarchy, not the legacy name.
        const auto exported = exportMetadataFor(*second.metadata, std::nullopt, false, {});
        QVERIFY(exported.keywords.contains("b"));
        QVERIFY(exported.hierarchy.contains("a|b"));
    }

    // Issue #236: keyword sets persist, keep their keywords in the tree, and go with a backup.
    void storesKeywordSetsThroughReopenAndBackup() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("catalog.sqlite3");
        auto catalog = loadCatalog(path);
        QVERIFY2(catalog.error.isEmpty(), qPrintable(catalog.error));
        const QList<CatalogKeywordSet> sets{{"s1", "Trip", {"Places|Canada|Edmonton", "Sea", "sea"}},
                                            {"s2", "Unused", {"Lonely"}}};
        QVERIFY(saveCatalog(path, {}, {}, std::nullopt, {}, sets).isEmpty());
        // A set must have a name and valid keywords.
        QVERIFY(!saveCatalog(path, {}, {}, std::nullopt, {}, QList<CatalogKeywordSet>{{"s3", "  ", {"Sea"}}}).isEmpty());
        QVERIFY(!saveCatalog(path, {}, {}, std::nullopt, {}, QList<CatalogKeywordSet>{{"s3", "Bad", {"a\tb"}}}).isEmpty());
        catalog.lock.reset();
        const QList<CatalogKeywordSet> expected{{"s1", "Trip", {"Places|Canada|Edmonton", "Sea"}},
                                                {"s2", "Unused", {"Lonely"}}};
        auto loaded = loadCatalog(path);
        QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
        QCOMPARE(loaded.keywordSets, expected);
        // A set keeps an otherwise unused top-level keyword, even through a metadata save.
        CatalogPhoto photo{"p1", dir.filePath("one.png"), QSize(32, 20), {}, dir.path()};
        photo.metadata = PhotoMetadata{};
        QVERIFY(saveCatalog(path, {photo}, "p1").isEmpty());
        loaded.lock.reset();
        loaded = loadCatalog(path);
        QVERIFY(treePaths(loaded.keywordTree).contains("Lonely"));
        const QString backup = dir.filePath("backup.sqlite3");
        QVERIFY(backupCatalog(path, backup).isEmpty());
        QCOMPARE(loadCatalog(backup).keywordSets, expected);
        // Replacing the sets drops the one left out, and its unused keyword.
        loaded.lock.reset();
        QVERIFY(saveCatalog(path, {}, {}, std::nullopt, {}, QList<CatalogKeywordSet>{expected[0]}).isEmpty());
        loaded = loadCatalog(path);
        QCOMPARE(loaded.keywordSets, QList<CatalogKeywordSet>{expected[0]});
        QVERIFY(!treePaths(loaded.keywordTree).contains("Lonely"));
    }

    // Issue #236, acceptance 1, in the app: build a tree, move and rename keywords; photos keep them
    // through a restart and a backup and restore.
    void buildsMovesAndRenamesTheKeywordTreeAcrossRestartAndRestore() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto catalog = dir.filePath("catalog.sqlite3");
        const auto backup = dir.filePath("tree-backup.sqlite3");
        QList<QUrl> urls;
        const QStringList paths = writeThreePhotos(dir, urls);
        QCOMPARE(paths.size(), 3);
        const QStringList tree{"Places", "Places|France", "Places|France|Paris", "Places|North America",
                               "Places|North America|Canada", "Places|North America|Canada|Amiskwaciy", "Sea"};
        {
            Backend backend;
            backend.openCatalog(catalog, urls);
            QTRY_VERIFY(backend.sourceReady() && backend.canBackupCatalog());
            const auto key = [&](const QString &path) { return photoKey(backend.photoModel(), path); };
            QCOMPARE(backend.createKeyword("Places|Canada"), QString());
            // Typed in another case, it takes the tree's spelling.
            QCOMPARE(backend.addKeyword("places|canada|Edmonton", key(paths[0])), QString());
            QCOMPARE(backend.addKeyword("Places | France | Paris, Sea", key(paths[1])), QString());
            QCOMPARE(treePaths(backend.keywordTree()),
                     (QStringList{"Places", "Places|Canada", "Places|Canada|Edmonton", "Places|France",
                                  "Places|France|Paris", "Sea"}));
            QCOMPARE(backend.moveKeyword("Places|Canada", "Places|North America"), QString());
            QCOMPARE(backend.renameKeyword("Places|North America|Canada|Edmonton", "Amiskwaciy"), QString());
            // Refused: under its own child, a sibling's name, a name holding "|", an unknown keyword.
            QCOMPARE(backend.moveKeyword("Places", "Places|France"), QString("invalid"));
            QCOMPARE(backend.renameKeyword("Places|France", "NORTH AMERICA"), QString("taken"));
            QCOMPARE(backend.renameKeyword("Places|France", "Fr|ance"), QString("invalid"));
            QCOMPARE(backend.renameKeyword("Nowhere", "Somewhere"), QString("missing"));
            QCOMPARE(treePaths(backend.keywordTree()), tree);
            const int row = backend.photoModel()->rowForKey(key(paths[0]));
            backend.select(row);
            QTRY_VERIFY(backend.sourceReady() && backend.selected() == row);
            QCOMPARE(backend.keywords(), QStringList{"Places|North America|Canada|Amiskwaciy"});
            QTRY_VERIFY(backend.canBackupCatalog() && !backend.catalogSaving());
            backend.createCatalogBackup(QUrl::fromLocalFile(backup));
            QTRY_VERIFY(!backend.catalogTransfer());
            QVERIFY2(backend.catalogTransferError().isEmpty(), qPrintable(backend.catalogTransferError()));
        }
        // A restart: the tree and each photo's keywords are as left.
        {
            const auto reopened = loadCatalog(catalog);
            QVERIFY2(reopened.error.isEmpty(), qPrintable(reopened.error));
            QCOMPARE(treePaths(reopened.keywordTree), tree);
            QCOMPARE(keywordsAt(reopened, paths[0]), QStringList{"Places|North America|Canada|Amiskwaciy"});
            QCOMPARE(keywordsAt(reopened, paths[1]), (QStringList{"Places|France|Paris", "Sea"}));
            QCOMPARE(keywordsAt(reopened, paths[2]), QStringList{});
        }
        Backend reopened;
        reopened.openCatalog(catalog);
        QTRY_VERIFY(reopened.sourceReady() && reopened.canRestoreCatalog());
        QCOMPARE(treePaths(reopened.keywordTree()), tree);
        // A change after the backup, which the restore undoes.
        QCOMPARE(reopened.renameKeyword("Places|France", "Frankrig"), QString());
        QTRY_VERIFY(!reopened.catalogSaving() && reopened.canRestoreCatalog());
        reopened.restoreCatalogBackup(QUrl::fromLocalFile(backup));
        QTRY_VERIFY(!reopened.catalogTransfer());
        QVERIFY2(reopened.catalogTransferError().isEmpty(), qPrintable(reopened.catalogTransferError()));
        QCOMPARE(treePaths(reopened.keywordTree()), tree);
        const int row = reopened.photoModel()->rowForKey(photoKey(reopened.photoModel(), paths[1]));
        reopened.select(row);
        QTRY_VERIFY(reopened.sourceReady() && reopened.selected() == row);
        QCOMPARE(reopened.keywords(), (QStringList{"Places|France|Paris", "Sea"}));
    }

    // Issue #236, acceptance 2 and decision 5: a keyword filter or smart collection on a parent matches
    // photos tagged with its children, and follows tree changes.
    void parentKeywordFiltersAndSmartCollectionsMatchChildren() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto catalog = dir.filePath("catalog.sqlite3");
        QList<QUrl> urls;
        const QStringList paths = writeThreePhotos(dir, urls);
        QCOMPARE(paths.size(), 3);
        QString places;
        {
            Backend backend;
            backend.openCatalog(catalog, urls);
            QTRY_VERIFY(backend.sourceReady() && backend.canBackupCatalog());
            const auto key = [&](const QString &path) { return photoKey(backend.photoModel(), path); };
            QCOMPARE(backend.addKeyword("Places|Canada|Edmonton", key(paths[0])), QString());
            QCOMPARE(backend.addKeyword("Places|France|Paris", key(paths[1])), QString());
            QCOMPARE(backend.addKeyword("Paris, Sea", key(paths[2])), QString());
            auto *library = backend.libraryModel();
            const auto matching = [&](const QStringList &keywords) {
                library->setLibraryFilter({}, 0, 2, -1, 0, keywords);
                QStringList found;
                for (int row = 0; row < library->rowCount(); ++row)
                    found.append(QFileInfo(library->pathAt(row)).fileName());
                found.sort();
                return found;
            };
            QCOMPARE(matching({"Places"}), (QStringList{"photo-0.png", "photo-1.png"}));
            QCOMPARE(matching({"canada"}), QStringList{"photo-0.png"});
            QCOMPARE(matching({"Places|France"}), QStringList{"photo-1.png"});
            QCOMPARE(matching({"Paris"}), (QStringList{"photo-1.png", "photo-2.png"}));
            QCOMPARE(matching({"France|Paris"}), QStringList{"photo-1.png"});
            QCOMPARE(matching({"Places", "Sea"}), QStringList{});
            QCOMPARE(matching({"Plac"}), QStringList{});

            // A smart collection on the parent, which follows keyword and tree changes live.
            library->setLibraryFilter({}, 0, 2, -1, 0, {"Places"});
            backend.createSmartCollection("Places");
            places = backend.albums()[1].toMap().value("id").toString();
            library->setLibraryFilter({}, 0, 2, -1, 0);
            backend.selectAlbum(places);
            QCOMPARE(library->rowCount(), 2);
            QCOMPARE(backend.addKeyword("Places|Texas|Paris", key(paths[2])), QString());
            QCOMPARE(library->rowCount(), 3);
            QCOMPARE(backend.moveKeyword("Places|Canada", ""), QString());
            QCOMPARE(library->rowCount(), 2);
            QCOMPARE(backend.moveKeyword("Canada", "Places|Elsewhere"), QString());
            QCOMPARE(library->rowCount(), 3);
            QTRY_VERIFY(backend.canBackupCatalog() && !backend.catalogSaving());
        }
        Backend reopened;
        reopened.openCatalog(catalog);
        QTRY_VERIFY(reopened.sourceReady() && reopened.canRestoreCatalog());
        reopened.selectAlbum(places);
        QCOMPARE(reopened.libraryModel()->rowCount(), 3);
        reopened.selectAlbum({});
        reopened.libraryModel()->setLibraryFilter({}, 0, 2, -1, 0, {"Elsewhere"});
        QCOMPARE(reopened.libraryModel()->rowCount(), 1);
        QCOMPARE(reopened.libraryModel()->pathAt(0), paths[0]);
    }

    // Issue #236: a keyword set adds its keywords to a photo with one call, follows renames, and persists.
    void keywordSetsAddTheirKeywordsInOneStepAndPersist() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto catalog = dir.filePath("catalog.sqlite3");
        QList<QUrl> urls;
        const QStringList paths = writeThreePhotos(dir, urls);
        QCOMPARE(paths.size(), 3);
        QString trip;
        {
            Backend backend;
            backend.openCatalog(catalog, urls);
            QTRY_VERIFY(backend.sourceReady() && backend.canBackupCatalog());
            const auto key = [&](const QString &path) { return photoKey(backend.photoModel(), path); };
            QCOMPARE(backend.createKeywordSet("  ", "Sea"), QString("invalid"));
            QCOMPARE(backend.createKeywordSet("Empty", " , "), QString("invalid"));
            QCOMPARE(backend.createKeywordSet("Bad", "a|"), QString("invalid"));
            trip = backend.createKeywordSet(" Trip ", "Places|Canada|Edmonton, Sea, SEA");
            QVERIFY(!trip.isEmpty() && trip != "invalid" && trip != "readOnly");
            QCOMPARE(backend.keywordSets().size(), 1);
            QCOMPARE(backend.keywordSets()[0].toMap().value("name").toString(), QString("Trip"));
            QCOMPARE(backend.keywordSets()[0].toMap().value("keywords").toStringList(),
                     (QStringList{"Places|Canada|Edmonton", "Sea"}));
            QCOMPARE(backend.applyKeywordSet("nope", key(paths[0])), QString("missing"));
            QCOMPARE(backend.applyKeywordSet(trip, key(paths[0])), QString());
            // Applying again adds nothing.
            QCOMPARE(backend.applyKeywordSet(trip, key(paths[0])), QString());
            const int row = backend.photoModel()->rowForKey(key(paths[0]));
            backend.select(row);
            QTRY_VERIFY(backend.sourceReady() && backend.selected() == row);
            QCOMPARE(backend.keywords(), (QStringList{"Places|Canada|Edmonton", "Sea"}));
            // A set follows a rename of its keyword.
            QCOMPARE(backend.renameKeyword("Sea", "Ocean"), QString());
            QCOMPARE(backend.keywordSets()[0].toMap().value("keywords").toStringList(),
                     (QStringList{"Places|Canada|Edmonton", "Ocean"}));
            QTRY_VERIFY(backend.canBackupCatalog() && !backend.catalogSaving());
        }
        const auto reopened = loadCatalog(catalog);
        QVERIFY2(reopened.error.isEmpty(), qPrintable(reopened.error));
        QCOMPARE(reopened.keywordSets,
                 (QList<CatalogKeywordSet>{{trip, "Trip", {"Places|Canada|Edmonton", "Ocean"}}}));
        QCOMPARE(keywordsAt(reopened, paths[0]), (QStringList{"Ocean", "Places|Canada|Edmonton"}));
    }

    void refusesACatalogNewerThanThisBuild() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("catalog.sqlite3");
        {
            auto catalog = loadCatalog(path);
            QVERIFY2(catalog.error.isEmpty(), qPrintable(catalog.error));
            CatalogPhoto photo{"p1", dir.filePath("one.png"), QSize(32, 20), {}, dir.path()};
            photo.metadata = sampleMetadata();
            QVERIFY(saveCatalog(path, {photo}, "p1").isEmpty());
        }
        QCOMPARE(catalogSchemaVersion(), 14);
        QVERIFY(runSql(path, {"PRAGMA user_version = 15"}).isEmpty());

        const auto loaded = loadCatalog(path);
        QCOMPARE(loaded.error, QString("Unsupported catalog version 15."));
        QVERIFY(!backupCatalog(path, dir.filePath("backup.sqlite3")).isEmpty());
        const QString target = dir.filePath("target.sqlite3");
        QVERIFY(loadCatalog(target).error.isEmpty());
        QCOMPARE(restoreCatalog(target, path, true).error, QString("Unsupported catalog version 15."));
        // The newer catalog is left exactly as it was.
        QCOMPARE(sqlValue(path, "PRAGMA user_version").toInt(), 15);
        QCOMPARE(sqlValue(path, "SELECT count(*) FROM photo_keywords").toInt(), 4);
    }

    // Issue #240, decision 1: watch folders live in the catalog, in order, with their mode, a copy's
    // destination, date folders, and template, and the presets they apply, through a reopen and a
    // backup and restore.
    void savesWatchFoldersThroughReopenAndRestore() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("catalog.sqlite3");
        const QList<CatalogWatchFolder> watches{
            {"w1", dir.filePath("tether"), false, {}, false, {}, "Bright", {}},
            {"w2", dir.filePath("card"), true, dir.filePath("photos"), true, "{date}-{name}", {}, "Agency"}};
        {
            auto catalog = loadCatalog(path);
            QVERIFY2(catalog.error.isEmpty(), qPrintable(catalog.error));
            QVERIFY(catalog.watchFolders.isEmpty());
            QCOMPARE(saveCatalog(path, {}, {}, std::nullopt, {}, std::nullopt, std::nullopt, watches), QString());
            // A save that doesn't carry them leaves them alone.
            CatalogPhoto photo{"p1", dir.filePath("one.png"), QSize(32, 20), {}, dir.path()};
            QCOMPARE(saveCatalog(path, {photo}, "p1"), QString());
        }
        auto loaded = loadCatalog(path);
        QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
        QCOMPARE(loaded.watchFolders, watches);
        loaded.lock.reset();

        // Invalid watches are refused, and nothing is written: renaming belongs to copies only
        // (decision 4), a copy needs an absolute destination, and a template must be valid.
        const QList<QList<CatalogWatchFolder>> invalid{
            {{"w3", dir.filePath("x"), false, {}, false, "{name}", {}, {}}},
            {{"w3", dir.filePath("x"), false, dir.filePath("y"), false, {}, {}, {}}},
            {{"w3", dir.filePath("x"), true, "relative", false, {}, {}, {}}},
            {{"w3", dir.filePath("x"), true, dir.filePath("y"), false, "{unknown}", {}, {}}},
            {{"w3", "relative", false, {}, false, {}, {}, {}}},
            {{{}, dir.filePath("x"), false, {}, false, {}, {}, {}}}};
        for (const auto &list : invalid)
            QCOMPARE(saveCatalog(path, {}, {}, std::nullopt, {}, std::nullopt, std::nullopt, list),
                     QString("A watch folder is invalid."));
        QCOMPARE(loadCatalog(path).watchFolders, watches);
        // A row no build would write fails the load.
        QCOMPARE(runSql(path, {"UPDATE watch_folders SET destination = 'relative' WHERE id = 'w2'"}), QString());
        QCOMPARE(loadCatalog(path).error, QString("The catalog contains an invalid watch folder."));
        QCOMPARE(runSql(path, {QString("UPDATE watch_folders SET destination = '%1' WHERE id = 'w2'")
                                   .arg(dir.filePath("photos"))}), QString());

        const QString backup = dir.filePath("backup.sqlite3");
        QCOMPARE(backupCatalog(path, backup), QString());
        const QString target = dir.filePath("target.sqlite3");
        QVERIFY(loadCatalog(target).error.isEmpty());
        auto restored = restoreCatalog(target, backup, true);
        QVERIFY2(restored.error.isEmpty(), qPrintable(restored.error));
        QCOMPARE(restored.catalog.watchFolders, watches);
        restored.catalog.lock.reset();
        QCOMPARE(loadCatalog(target).watchFolders, watches);
    }

    // Issue #240, decision 1: a v13 catalog opens as v14 with an empty watch folder table and every
    // photo intact, and a v13 backup restores and upgrades the same way.
    void migratesAVersion13CatalogAndRestoresAVersion13Backup() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("catalog.sqlite3");
        {
            auto catalog = loadCatalog(path);
            QVERIFY2(catalog.error.isEmpty(), qPrintable(catalog.error));
            CatalogPhoto first{"p1", dir.filePath("one.png"), QSize(32, 20), {}, dir.path()};
            first.metadata = sampleMetadata();
            first.source = sampleSource();
            CatalogPhoto second{"p2", dir.filePath("two.png"), QSize(32, 20), {}, dir.path()};
            QCOMPARE(saveCatalog(path, {first, second}, "p2"), QString());
        }
        QCOMPARE(runSql(path, withoutWatchFolders() + QStringList{"PRAGMA user_version = 13"}), QString());
        QCOMPARE(sqlValue(path, "SELECT count(*) FROM sqlite_schema WHERE name = 'watch_folders'").toInt(), 0);
        const QString backup = dir.filePath("v13-backup.sqlite3");
        QVERIFY(QFile::copy(path, backup));

        const auto check = [&](const CatalogContents &contents) {
            QVERIFY2(contents.error.isEmpty(), qPrintable(contents.error));
            QCOMPARE(contents.photos.size(), 2);
            QCOMPARE(contents.selection, QString("p2"));
            QVERIFY(contents.photos[0].metadata);
            QVERIFY(*contents.photos[0].metadata == loadedSampleMetadata());
            QVERIFY(contents.photos[0].source == sampleSource());
            QVERIFY(contents.watchFolders.isEmpty());
        };
        auto loaded = loadCatalog(path);
        check(loaded);
        QCOMPARE(sqlValue(path, "PRAGMA user_version").toInt(), 14);
        QCOMPARE(sqlValue(path, "SELECT count(*) FROM watch_folders").toInt(), 0);
        // The upgraded catalog stores watch folders.
        const QList<CatalogWatchFolder> watches{{"w1", dir.filePath("in"), false, {}, false, {}, {}, {}}};
        QCOMPARE(saveCatalog(path, loaded.photos, loaded.selection, std::nullopt, {}, std::nullopt, std::nullopt, watches),
                 QString());
        loaded.lock.reset();
        QCOMPARE(loadCatalog(path).watchFolders, watches);

        // Restoring the v13 backup over it gives the backup's photos and no watch folders.
        auto restored = restoreCatalog(path, backup, true);
        QVERIFY2(restored.error.isEmpty(), qPrintable(restored.error));
        check(restored.catalog);
        restored.catalog.lock.reset();
        check(loadCatalog(path));
        QCOMPARE(sqlValue(path, "PRAGMA user_version").toInt(), 14);
        // The backup itself is untouched.
        QCOMPARE(sqlValue(backup, "PRAGMA user_version").toInt(), 13);
    }
};

QTEST_MAIN(CatalogTests)
#include "catalog_tests.moc"
