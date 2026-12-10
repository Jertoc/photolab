// Catalog loading, saving, migration, backup, restore, albums, and stacks.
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
#include <QSqlError>
#include <QSqlQuery>
#include <QUuid>
#include <QTemporaryDir>
#include <QtTest>
#include <fcntl.h>
#include <tuple>
#include <algorithm>
#include <sys/stat.h>
#include <unistd.h>
#include "editor/backend.h"
#include "editor/filepicker.h"
#include "editor/importcopy.h"
#include "editor/offlinepreview.h"
#include "imaging/develop.h"
#include "imaging/photo_io.h"
#include "platform/theme.h"
#include "platform/translator.h"
#include "ui/photoprovider.h"

#include "test_helpers.h"

using namespace photolab_test;

class CatalogTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { QQuickStyle::setStyle("Material"); }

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
};

QTEST_MAIN(CatalogTests)
#include "catalog_tests.moc"
