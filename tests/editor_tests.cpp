// The editor backend: library filters, photo metadata, import and copy import, offline originals, thumbnails, and undo.
#include <QScopeGuard>
#include <QBuffer>
#include <QColorSpace>
#include <QDir>
#include <QDirIterator>
#include <QCryptographicHash>
#include <QDateTime>
#include <QLockFile>
#include <QFile>
#include <QImageReader>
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
#include <QMutex>
#include <QSemaphore>
#include <QElapsedTimer>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QSqlRecord>
#include <QSqlError>
#include <QUuid>
#include <QTemporaryDir>

#include <thread>
#include <QtTest>
#include <fcntl.h>
#include <tuple>
#include <atomic>
#include <QThread>
#include <QThreadPool>
#include <QXmlStreamReader>
#include <memory>
#include <algorithm>
#include <sys/stat.h>
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>
#include "editor/backend.h"
#include "editor/exportname.h"
#include "editor/editpresets.h"
#include "editor/exportpresets.h"
#include "editor/catalogsession.h"
#include "editor/collections.h"
#include "editor/editsession.h"
#include "editor/filepicker.h"
#include "editor/fingerprintcache.h"
#include "editor/importcontroller.h"
#include "editor/importcopy.h"
#include "editor/importplan.h"
#include "editor/watchfolders.h"
#include "editor/metadatacontroller.h"
#include "editor/offlineoriginals.h"
#include "editor/offlinepreview.h"
#include "editor/originalcheck.h"
#include "editor/boundedcache.h"
#include "editor/lookstore.h"
#include "editor/profilestore.h"
#include "imaging/editfields.h"
#include "imaging/upright.h"
#include "architecturefixture.h"
#include "editor/photolibrary.h"
#include "editor/sidecarwrite.h"
#include "editor/thumbnailcache.h"
#include "metadata/metadata.h"
#include <unistd.h>
#include "imaging/develop.h"
#include "editor/storedpreview.h"
#include "metadata/limits.h"
#include "imaging/photo_io.h"
#include "platform/theme.h"
#include "ui/photoprovider.h"

#include "imaging/lensprofile.h"
#include "imaging/rawdng.h"
#include "imaging/masks.h"
#include "imaging/spotview.h"
#include "metadata_fixtures.h"
#include "test_helpers.h"

using namespace photolab_test;

// Issue #298: these stand in for the C library's calls that list a folder, so that a test can change files right
// before a worker thread lists one, or make that listing fail partway. While no test does, they only pass on.
namespace folder_listing {
QByteArray folder;
std::function<void()> beforeWorkerLists;
int entriesBeforeError = -1; // On any thread, once folder is listed; -1 for no error.
QByteArray unseen; // The name of a file that such a listing doesn't come to before its error.
std::atomic<DIR *> failing{nullptr};
std::atomic<int> entriesLeft{0};

// Applies to the folder at path while it lives.
struct Scope {
    explicit Scope(const QString &path) {
        reset();
        folder = QFile::encodeName(path);
    }
    ~Scope() {
        reset();
        folder.clear();
    }
    // Listings of the folder work as usual again.
    static void reset() {
        beforeWorkerLists = {};
        entriesBeforeError = -1;
        unseen.clear();
        failing = nullptr;
        entriesLeft = 0;
    }
};
}
extern "C" DIR *opendir(const char *path) {
    static const auto real = reinterpret_cast<DIR *(*)(const char *)>(::dlsym(RTLD_NEXT, "opendir"));
    using namespace folder_listing;
    const bool ours = !folder.isEmpty() && folder == path;
    if (ours && beforeWorkerLists && QThread::currentThread() != QCoreApplication::instance()->thread())
        beforeWorkerLists();
    DIR *entries = real(path);
    if (ours && entries && entriesBeforeError >= 0) {
        entriesLeft = entriesBeforeError;
        failing = entries;
    }
    return entries;
}
extern "C" struct dirent *readdir(DIR *entries) {
    static const auto real = reinterpret_cast<struct dirent *(*)(DIR *)>(::dlsym(RTLD_NEXT, "readdir"));
    if (folder_listing::failing == entries && folder_listing::entriesLeft-- <= 0) {
        errno = EIO;
        return nullptr;
    }
    struct dirent *entry = real(entries);
    if (folder_listing::failing == entries && entry && folder_listing::unseen == entry->d_name)
        entry = real(entries);
    return entry;
}

// Issue #298: this stands in for Qt's move to the trash, so that a test can act right after a file went there, before
// Photo Lab looks at it. afterMove gets the file's path and what Qt says about where the trash holds it.
namespace trash_move {
std::function<void(const QString &path, QString *trashPath)> afterMove;
}
bool QFile::moveToTrash(const QString &fileName, QString *pathInTrash) {
    using Move = bool (*)(const QString &, QString *);
    static const auto real = reinterpret_cast<Move>(::dlsym(RTLD_NEXT, "_ZN5QFile11moveToTrashERK7QStringPS0_"));
    if (!real(fileName, pathInTrash))
        return false;
    if (trash_move::afterMove)
        trash_move::afterMove(fileName, pathInTrash);
    return true;
}

// Issue #298: this stands in for unlink, for Qt too, so that a test can see every name that goes, and act right before.
namespace name_removal {
std::function<void(const QString &path)> before;
}
extern "C" int unlink(const char *path) noexcept {
    if (name_removal::before)
        name_removal::before(QFile::decodeName(path));
    return ::unlinkat(AT_FDCWD, path, 0);
}

namespace {
// A distinct value for the IPTC field named key (issue #235), with a second line in a multiline one.
QString iptcValue(const char *key) {
    const int field = iptc::fieldIndex(QString::fromLatin1(key));
    return QString("%1 value").arg(QLatin1String(key)) + (iptc::fields[field].multiline ? "\nsecond line" : "");
}

// Issue #273: records each overlay EditSession makes (edit_session_testing::setOverlayHook) with
// whether it ran on the GUI thread, and while closed holds those made on a worker there. Waits are
// bounded so a mistake fails rather than hangs. A held worker gives its pool slot back, so renders
// and 1:1 loads still run.
struct OverlayGate {
    std::mutex lock;
    std::condition_variable opened;
    bool open = true;
    int held = 0;
    QStringList onWorkers, onGui;

    void enter(const char *what) {
        if (QThread::currentThread() == QCoreApplication::instance()->thread()) {
            std::lock_guard locked(lock);
            onGui.append(QString::fromLatin1(what));
            return;
        }
        QThreadPool::globalInstance()->releaseThread();
        {
            std::unique_lock locked(lock);
            onWorkers.append(QString::fromLatin1(what));
            ++held;
            opened.wait_for(locked, std::chrono::seconds(10), [&] { return open; });
            --held;
        }
        QThreadPool::globalInstance()->reserveThread();
    }
    void setOpen(bool value) {
        {
            std::lock_guard locked(lock);
            open = value;
        }
        opened.notify_all();
    }
    int waiting() {
        std::lock_guard locked(lock);
        return held;
    }
    QStringList workers() {
        std::lock_guard locked(lock);
        return onWorkers;
    }
    QStringList gui() {
        std::lock_guard locked(lock);
        return onGui;
    }
};

// Three photos and a CollectionsController whose callbacks and signals are logged in events.
struct CollectionsFixture {
    const QString a = "/photos/a.jpg", b = "/photos/b.jpg", c = "/photos/c.jpg";
    PhotoLibrary library;
    bool writable = true;
    bool transfer = false;
    QStringList events;
    std::function<void()> onDirty;
    CollectionsController collections{
        library, {[this] { return writable; }, [this] { return transfer; },
                  [this] {
                      events << "dirty";
                      if (onDirty)
                          onDirty();
                  },
                  [this](int row) { events << QString("photo %1").arg(row); }}};

    CollectionsFixture() {
        QList<PhotoLibrary::Photo> photos;
        for (const auto &path : {a, b, c}) {
            PhotoLibrary::Photo photo;
            photo.path = path;
            photo.id = QFileInfo(path).baseName();
            photos.append(photo);
        }
        library.replace(photos, -1);
        QObject::connect(&collections, &CollectionsController::albumsChanged, [this] { events << "albumsChanged"; });
        QObject::connect(&collections, &CollectionsController::photoCullingChanged,
                         [this](int row) { events << QString("culling %1").arg(row); });
    }

    // The library model's paths in display order.
    QStringList visible() {
        QStringList paths;
        auto &model = library.libraryModel();
        for (int row = 0; row < model.rowCount(); ++row)
            paths.append(model.pathAt(row));
        return paths;
    }
};

// Photos on disk for removing, deleting, and renaming them (issue #232): two photos in a folder of a
// temporary directory, whose desktop trash (HOME and XDG_DATA_HOME) lies inside it too.
struct FilesFixture {
    // Before every photo's name, for photos in a trash that isn't this test's own.
    const QString prefix;
    QTemporaryDir dir;
    TrashEnvironment trash{dir.path()};
    const QString catalog = dir.filePath("catalog.sqlite3");
    const QString folder = dir.filePath("photos/in");
    const QString a = folder + "/" + prefix + "a.png";
    const QString b = folder + "/" + prefix + "b.png";
    const QString sidecar = folder + "/" + prefix + "a.xmp";

    explicit FilesFixture(const QString &names = {}) : prefix(names) {
        QDir().mkpath(folder);
        QImage image(40, 20, QImage::Format_RGB32);
        image.fill(QColor(120, 120, 120));
        image.save(a);
        image.fill(QColor(30, 60, 90));
        image.save(b);
    }

    static QList<QUrl> urls(const QStringList &paths) {
        QList<QUrl> result;
        for (const auto &path : paths)
            result.append(QUrl::fromLocalFile(path));
        return result;
    }

    // The key of the first library photo (the original) of the file at path, or empty.
    static QString key(Backend &backend, const QString &path) {
        auto *model = backend.photoModel();
        for (int row = 0; row < model->rowCount(); ++row)
            if (model->data(model->index(row, 0), PhotoListModel::PathRole).toString() == path)
                return model->data(model->index(row, 0), PhotoListModel::KeyRole).toString();
        return {};
    }

    // The path of the photo with key, or empty.
    static QString path(Backend &backend, const QString &key) {
        auto *model = backend.photoModel();
        const int row = backend.libraryModel()->sourceRowForKey(key);
        return row < 0 ? QString() : model->data(model->index(row, 0), PhotoListModel::PathRole).toString();
    }

    // Opens the photo with key and waits for its original (or its offline state).
    static void open(Backend &backend, const QString &key) {
        backend.select(backend.libraryModel()->sourceRowForKey(key));
        QTRY_VERIFY(backend.photoKey() == key &&
                    (backend.sourceReady() || backend.sourceMissing() || backend.sourceChanged()));
    }

    struct Scene {
        QString a, b, copy, album;
    };
    // Opens the catalog with a and b imported, then gives a edits in two steps, a snapshot, and a
    // keyword; when copy, a virtual copy of a with its own edits; an album "Picks" of b, a, and the copy
    // in that order; a stack of a and b; b its own edits; and a a sidecar. Check
    // QTest::currentTestFailed after.
    void prepare(Backend &backend, Scene &scene, bool copy) {
        backend.openCatalog(catalog, urls({a, b}));
        QTRY_VERIFY(backend.photos().size() == 2 && backend.sourceReady() && !backend.busy());
        scene.a = key(backend, a);
        scene.b = key(backend, b);
        QVERIFY(!scene.a.isEmpty() && !scene.b.isEmpty());
        open(backend, scene.a);
        backend.adjust(Adjustments::Exposure, 100);
        backend.finishAdjustment();
        backend.adjust(Adjustments::Contrast, 30);
        backend.finishAdjustment();
        QCOMPARE(backend.saveSnapshot("Bright"), QString("saved"));
        QCOMPARE(backend.addKeyword("sea", scene.a), QString());
        // Every IPTC Core field (issue #235).
        for (const auto &field : iptc::fields)
            QCOMPARE(backend.setMetadataField(field.key, iptcValue(field.key), scene.a), QString());
        if (copy) {
            QVERIFY(backend.createVirtualCopy());
            QTRY_VERIFY(backend.sourceReady() && backend.isVirtualCopy());
            scene.copy = backend.photoKey();
            backend.adjust(Adjustments::Exposure, -100);
            backend.finishAdjustment();
        }
        backend.createAlbum("Picks");
        scene.album = backend.albums().last().toMap().value("id").toString();
        for (const auto &member : {scene.b, scene.a, scene.copy})
            if (!member.isEmpty())
                backend.addPhotoToAlbum(scene.album, backend.libraryModel()->sourceRowForKey(member));
        QVERIFY(!backend.createStack({scene.a, scene.b}).isEmpty());
        open(backend, scene.b);
        backend.adjust(Adjustments::Exposure, -50);
        backend.finishAdjustment();
        QVERIFY(write(sidecar, "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"/>\n"));
        QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog());
        QVERIFY2(backend.catalogSaveError().isEmpty(), qPrintable(backend.catalogSaveError()));
    }

    // Checks that every photo of the scene is in the library with what prepare gave it, a at aPath, by
    // default its first path. Check QTest::currentTestFailed after.
    void checkScene(Backend &backend, const Scene &scene, const QString &aPath = {}) {
        QStringList expected{scene.a, scene.b};
        if (!scene.copy.isEmpty())
            expected.append(scene.copy);
        // Photos a test added later come after the scene's.
        QCOMPARE(keys(backend).mid(0, expected.size()), expected);
        QCOMPARE(path(backend, scene.a), aPath.isEmpty() ? a : aPath);
        open(backend, scene.a);
        QVERIFY(backend.sourceReady());
        QCOMPARE(backend.values()[Adjustments::Exposure].toInt(), 100);
        QCOMPARE(backend.values()[Adjustments::Contrast].toInt(), 30);
        QCOMPARE(backend.historySteps().size(), 3);
        QCOMPARE(backend.snapshots().size(), 1);
        QCOMPARE(backend.keywords(), QStringList{"sea"});
        for (const auto &field : iptc::fields)
            QCOMPARE(backend.metadata().value(field.key).toString(), iptcValue(field.key));
        QCOMPARE(backend.photoStack(backend.libraryModel()->sourceRowForKey(scene.a)).value("size").toInt(), 2);
        if (!scene.copy.isEmpty()) {
            open(backend, scene.copy);
            QVERIFY(backend.isVirtualCopy());
            QCOMPARE(backend.values()[Adjustments::Exposure].toInt(), -100);
        }
        open(backend, scene.b);
        QCOMPARE(backend.values()[Adjustments::Exposure].toInt(), -50);
        QStringList members{scene.b, scene.a};
        if (!scene.copy.isEmpty())
            members.append(scene.copy);
        QCOMPARE(albumKeys(backend, "Picks"), members);
    }

    // Every photo key in library order.
    static QStringList keys(Backend &backend) {
        QStringList result;
        auto *model = backend.photoModel();
        for (int row = 0; row < model->rowCount(); ++row)
            result.append(model->data(model->index(row, 0), PhotoListModel::KeyRole).toString());
        return result;
    }

    // The keys of the album named name, in its order; the library shows all photos again after.
    static QStringList albumKeys(Backend &backend, const QString &name) {
        QString id;
        for (const auto &album : backend.albums())
            if (album.toMap().value("name") == name)
                id = album.toMap().value("id").toString();
        if (id.isEmpty())
            return {"(no album)"};
        backend.selectAlbum(id);
        QStringList result;
        for (int row = 0; row < backend.libraryModel()->rowCount(); ++row)
            result.append(backend.libraryModel()->keyAt(row));
        backend.selectAlbum({});
        return result;
    }

    // Rows of the catalog's table naming photo, read once no Backend holds the catalog.
    int rows(const QString &table, const QString &photo) const {
        const QString name = QUuid::createUuid().toString();
        int count = -1;
        {
            auto database = QSqlDatabase::addDatabase("QSQLITE", name);
            database.setDatabaseName(catalog);
            if (database.open()) {
                QSqlQuery query(database);
                if (query.exec(QString("SELECT count(*) FROM %1 WHERE %2 = '%3'")
                                   .arg(table, table == "photos" ? "id" : "photo_id", photo)) &&
                    query.next())
                    count = query.value(0).toInt();
            }
        }
        QSqlDatabase::removeDatabase(name);
        return count;
    }
};

// Three photos, a, b, and c, and a's sidecar in an open catalog, for moving them to the trash and undoing it
// (issue #298), with the settings folder inside the temporary directory too.
struct TrashedFixture : FilesFixture {
    const QByteArray config = qgetenv("XDG_CONFIG_HOME");
    const bool hadConfig = qEnvironmentVariableIsSet("XDG_CONFIG_HOME");
    const QString c = folder + "/" + prefix + "c.png";
    QString trashFolder = trash.trash();
    QString aKey, bKey, cKey;
    std::unique_ptr<Backend> backend;

    explicit TrashedFixture(const QString &names = {}) : FilesFixture(names) {
        qputenv("XDG_CONFIG_HOME", QFile::encodeName(dir.filePath("config")));
    }
    ~TrashedFixture() {
        backend.reset();
        hadConfig ? qputenv("XDG_CONFIG_HOME", config) : qunsetenv("XDG_CONFIG_HOME");
    }

    QString files() const { return trashFolder + "/files"; }
    QString info() const { return trashFolder + "/info"; }

    // Imports the photos, with pair also a RAW+JPEG pair with a sidecar. Check QTest::currentTestFailed
    // after.
    void prepare(bool pair = false) {
        QImage image(40, 20, QImage::Format_RGB32);
        image.fill(Qt::darkCyan);
        QVERIFY(image.save(c));
        QVERIFY(write(sidecar, "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"/>\n"));
        QStringList paths{a, b, c};
        if (pair) {
            image.fill(Qt::darkGreen);
            paths += {folder + "/" + prefix + "pair.dng", folder + "/" + prefix + "pair.jpg"};
            QVERIFY(writeSyntheticDng(paths[3]) && image.save(paths[4], "JPEG"));
            QVERIFY(write(folder + "/" + prefix + "pair.xmp", "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"/>\n\n"));
        }
        backend = std::make_unique<Backend>();
        backend->openCatalog(catalog, urls(paths));
        QTRY_VERIFY(backend->photos().size() == paths.size() && backend->sourceReady() && !backend->busy());
        aKey = key(*backend, a);
        bKey = key(*backend, b);
        cKey = key(*backend, c);
        QVERIFY(settle());
    }

    bool settle() {
        return QTest::qWaitFor([this] { return !backend->catalogSaving() && backend->canBackupCatalog(); }, 10000) &&
               backend->catalogSaveError().isEmpty();
    }
    // Moves the photos to the trash, or undoes that, to the end, and returns whether it worked.
    bool trashPhotos(const QStringList &keys) {
        return run([&] { return startTrash(*backend, keys); });
    }
    bool undoTrash() {
        return run([&] { return backend->undoFileOperation(); });
    }
    bool run(const std::function<QString()> &start) {
        QSignalSpy finished(backend.get(), &Backend::fileOperationFinished);
        const QString refusal = start();
        const QString error = !refusal.isEmpty()                                ? refusal
                              : finished.isEmpty() && !finished.wait(10000) ? QString("no end")
                                                                                : finished.first().at(1).toString();
        if (!error.isEmpty())
            qWarning("%s", qPrintable(error));
        return error.isEmpty() && settle();
    }

    // Whether path got back the name it had before it went to the trash, which keeps its own.
    bool linkBack(const QString &path) const {
        return ::link(QFile::encodeName(files() + "/" + QFileInfo(path).fileName()).constData(),
                      QFile::encodeName(path).constData()) == 0;
    }
    // What contents(trashFolder) holds once only these files' entries are left of it, from an earlier one.
    QMap<QString, QByteArray> entriesOf(const QStringList &paths, const QMap<QString, QByteArray> &trashed) const {
        QMap<QString, QByteArray> result;
        for (const auto &path : paths)
            for (const auto &entry : {files() + "/" + QFileInfo(path).fileName(),
                                      info() + "/" + QFileInfo(path).fileName() + ".trashinfo"})
                if (trashed.contains(entry))
                    result.insert(entry, trashed[entry]);
        return result;
    }
    // Why Undo refuses while the photos' folder is a link to another one.
    static QString anotherFolder(const QString &folder, const QString &name) {
        return "The folder “" + folder + "” is a link that doesn't seem to lead to the folder “" + name +
               "” was in, so “" + name + "” can't be put back. Try again when the original folder is back.";
    }
    static QString extraEntry(const QString &path) {
        return "An extra entry for “" + QFileInfo(path).fileName() +
               "” was left in the trash, as the file itself was in its folder.";
    }

    static QStringList names(const QString &folder) {
        return QDir(folder).entryList(QDir::Files | QDir::Hidden, QDir::Name);
    }
    // Every file under folder with its bytes.
    static QMap<QString, QByteArray> contents(const QString &folder) {
        QMap<QString, QByteArray> result;
        QDirIterator files(folder, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
        while (files.hasNext()) {
            const QString path = files.next();
            result.insert(path, fileState(path).bytes);
        }
        return result;
    }
};

// Another drive's trash, a folder at its top, here /dev/shm, a filesystem in memory. Only one this makes is
// used, for files with names only this run uses, and only those go again after.
struct DriveTrash {
    const QString folder = QString("/dev/shm/.Trash-%1").arg(::getuid());
    QStringList names;
    bool made = false;

    // Makes it, or returns why it can't be used. here is a folder on the first drive.
    QString make(const QString &here) {
        struct stat first {}, second {};
        if (::stat(QFile::encodeName(here).constData(), &first) != 0 || ::stat("/dev/shm", &second) != 0 ||
            first.st_dev == second.st_dev || ::access("/dev/shm", W_OK) != 0)
            return "Needs a second filesystem at /dev/shm.";
        made = !photofiles::pathTaken("/dev/shm/.Trash") && ::mkdir(QFile::encodeName(folder).constData(), 0700) == 0;
        return made ? QString() : "/dev/shm has a trash of its own, which this test leaves alone.";
    }
    ~DriveTrash() {
        if (!made)
            return;
        for (const auto &name : std::as_const(names)) {
            QFile::remove(folder + "/files/" + name);
            QFile::remove(folder + "/info/" + name + ".trashinfo");
        }
        for (const QString inside : {"/files", "/info", ""})
            QDir().rmdir(folder + inside);
    }
};

// A CatalogSession on a temporary catalog whose signals are logged in events.
struct SessionFixture {
    QTemporaryDir dir;
    PhotoLibrary library;
    CatalogSession session{library};
    QStringList events;
    bool gate = true;
    int albumReads = 0;
    QStringList restoredIds;

    SessionFixture() {
        session.setTransferGate([this] { return gate; });
        session.setAlbumsProvider([this] {
            ++albumReads;
            return QList<CatalogAlbum>{{QuickCollectionId, "Quick Collection", {}}};
        });
        QObject::connect(&session, &CatalogSession::loaded, [this] { session.setBusy(false); });
        QObject::connect(&session, &CatalogSession::busyChanged, [this] { events << "busy"; });
        QObject::connect(&session, &CatalogSession::catalogAvailabilityChanged, [this] { events << "availability"; });
        QObject::connect(&session, &CatalogSession::catalogChanged,
                         [this] { events << (session.saving() ? "changed saving" : "changed"); });
        QObject::connect(&session, &CatalogSession::statusChanged,
                         [this](int status) { events << QString("status %1").arg(status); });
        QObject::connect(&session, &CatalogSession::restored, [this](const CatalogContents &catalog) {
            events << "restored";
            for (const auto &photo : catalog.photos)
                restoredIds << photo.id;
        });
        QObject::connect(&session, &CatalogSession::catalogRestored, [this] { events << "catalogRestored"; });
        QObject::connect(&session, &CatalogSession::transferFinished, [this] { events << "transferFinished"; });
    }

    QString path() const { return dir.filePath("catalog.sqlite3"); }
    // Opens the catalog and waits until it is no longer busy, then clears the events.
    bool open() {
        session.open(path());
        const bool opened = QTest::qWaitFor([this] { return !session.busy(); });
        events.clear();
        return opened;
    }
    static CatalogPhoto photo(const QString &id) {
        return {id, "/photos/" + id + ".jpg", QSize(4, 3), {}, "/photos", {}};
    }
    // The saved photo ids in import order.
    QStringList savedIds() const {
        QStringList ids;
        {
            auto database = QSqlDatabase::addDatabase("QSQLITE", "session-test");
            database.setDatabaseName(path());
            if (database.open()) {
                QSqlQuery query("SELECT id FROM photos ORDER BY import_order", database);
                while (query.next())
                    ids << query.value(0).toString();
            }
        }
        QSqlDatabase::removeDatabase("session-test");
        return ids;
    }
};

// An ImportController on a library with one photo and an unopened catalog session, whose signals
// and the session's busy changes are logged in events.
struct ImportFixture {
    QTemporaryDir dir;
    PhotoLibrary library;
    CatalogSession session{library};
    ImportController import{library, session};
    QStringList events;
    QList<QPair<int, QImage>> firstPhotos;
    QString existing;

    ImportFixture() {
        existing = image("existing.png", Qt::cyan);
        PhotoLibrary::Photo photo;
        photo.path = existing;
        photo.size = QSize(40, 24);
        library.replace({photo}, 0);
        QObject::connect(&session, &CatalogSession::busyChanged,
                         [this] { events << (session.busy() ? "busy" : "idle"); });
        QObject::connect(&import, &ImportController::statusChanged,
                         [this](int status) { events << QString("status %1").arg(status); });
        QObject::connect(&import, &ImportController::importDuplicatesSkipped,
                         [this](int count) { events << QString("duplicates %1").arg(count); });
        QObject::connect(&import, &ImportController::copyImportChanged, [this] {
            events << QString("copy %1%2").arg(import.copyActive() ? "active" : "idle",
                                               import.copyCancelling() ? " cancelling" : "");
        });
        QObject::connect(&import, &ImportController::copyImportFinished,
                         [this](int completed, int failed, bool cancelled) {
                             events << QString("finished %1 %2 %3").arg(completed).arg(failed).arg(int(cancelled));
                         });
        QObject::connect(&import, &ImportController::importFolderScanned,
                         [this](const QVariantList &files) { events << QString("scanned %1").arg(files.size()); });
        QObject::connect(&import, &ImportController::importDestinationSelected,
                         [this](const QString &path) { events << "destination " + QFileInfo(path).fileName(); });
        QObject::connect(&import, &ImportController::firstPhotoReady,
                         [this](int row, const QImage &preview) {
                             events << QString("first %1").arg(row);
                             firstPhotos.append({row, preview});
                         });
    }

    // Saves a 40x24 photo of color under the temporary folder and returns its path.
    QString image(const QString &name, const QColor &color) {
        QImage photo(40, 24, QImage::Format_RGB32);
        photo.fill(color);
        const QString path = dir.filePath(name);
        QDir().mkpath(QFileInfo(path).absolutePath());
        return photo.save(path) ? QFileInfo(path).canonicalFilePath() : QString();
    }
    QUrl url(const QString &name) const { return QUrl::fromLocalFile(dir.filePath(name)); }
    // Waits until the session is no longer busy, then returns and clears the events.
    QStringList finish() {
        if (!QTest::qWaitFor([this] { return !session.busy(); }))
            events << "timed out";
        return std::exchange(events, {});
    }
};

// OfflineOriginals over a real catalog session and thumbnail cache. Its signals and the session's
// transfer results are logged in events; a finished transfer reloads the preview, as Backend does.
struct OriginalsFixture {
    QTemporaryDir dir;
    PhotoLibrary library;
    CatalogSession session{library};
    ThumbnailCache thumbnails{library, [this] { return session.path(); },
                              [this] { return !session.transfer() && !originals.loading(); }, 1024};
    OfflineOriginals originals{library, session, thumbnails};
    CatalogTestPicker picker;
    QStringList events;

    OriginalsFixture() {
        session.setTransferGate([] { return true; });
        session.setAlbumsProvider([] { return QList<CatalogAlbum>{}; });
        originals.setPicker(&picker);
        QObject::connect(&session, &CatalogSession::loaded, [this] { session.setBusy(false); });
        QObject::connect(&session, &CatalogSession::statusChanged,
                         [this](int status) { events << QString("status %1").arg(status); });
        QObject::connect(&session, &CatalogSession::transferFinished, [this] {
            events << "transferFinished";
            originals.loadSelectedPreview();
        });
        QObject::connect(&originals, &OfflineOriginals::sourceUpdated, [this] {
            events << (originals.originalPreview().isNull() ? "updated blank" : "updated");
        });
        QObject::connect(&originals, &OfflineOriginals::relinked, [this] { events << "relinked"; });
    }

    QString catalog() const { return dir.filePath("catalog.sqlite3"); }
    // Saves a 40x24 photo of color and returns its canonical path.
    QString image(const QString &name, const QColor &color) {
        QImage photo(40, 24, QImage::Format_RGB32);
        photo.fill(color);
        const QString path = dir.filePath(name);
        return photo.save(path) ? QFileInfo(path).canonicalFilePath() : QString();
    }
    // Rewrites path in place with color, with a later modification time as a real later edit has.
    static bool rewrite(const QString &path, const QColor &color) {
        QImage photo(40, 24, QImage::Format_RGB32);
        photo.fill(color);
        QFile file(path);
        return photo.save(path) && file.open(QIODevice::ReadWrite) &&
               file.setFileTime(QDateTime::currentDateTimeUtc().addSecs(30), QFileDevice::FileModificationTime);
    }
    // Opens the catalog holding paths, each with a verified fingerprint and offline preview, with
    // nothing selected.
    bool open(const QStringList &paths) {
        session.open(catalog());
        if (!QTest::qWaitFor([this] { return !session.busy(); }))
            return false;
        QList<PhotoLibrary::Photo> photos;
        for (const auto &path : paths) {
            PhotoLibrary::Photo photo;
            photo.path = path;
            photo.id = QFileInfo(path).baseName();
            photo.size = QImage(path).size();
            session.enqueue({photo.id, photo.path, photo.size, {}, QFileInfo(path).absolutePath(), {}});
            cacheOriginal(catalog(), photo.id, QFileInfo(path), QImage(path));
            photos.append(photo);
        }
        library.replace(photos, -1);
        session.queueSave();
        const bool saved = QTest::qWaitFor([this] { return !session.saving(); });
        events.clear();
        return saved;
    }
    // Selects row without a preview and waits for its preview worker.
    bool show(int row) {
        originals.select(row, {});
        originals.loadSelectedPreview();
        return QTest::qWaitFor([this] { return !originals.loading(); });
    }
    // Waits for the transfer and preview worker in progress to finish, then returns and clears the events.
    QStringList finish() {
        if (!QTest::qWaitFor([this] { return !session.transfer() && !originals.loading(); }))
            events << "timed out";
        return std::exchange(events, {});
    }
};

// An OriginalsFixture with a MetadataController wired as Backend wires it, counting metadataChanged.
struct MetadataFixture : OriginalsFixture {
    MetadataController metadata{library, session};
    int changes = 0;
    mutable int snapshots = 0;

    MetadataFixture() {
        QObject::connect(&originals, &OfflineOriginals::originalLoaded, &metadata, &MetadataController::originalLoaded);
        QObject::connect(&metadata, &MetadataController::metadataChanged, [this] { ++changes; });
        QObject::connect(&session, &CatalogSession::transferFinished, &metadata, &MetadataController::transferFinished);
    }
    // Waits for the source read and the catalog save in progress.
    bool settle() {
        return QTest::qWaitFor([this] { return !metadata.reading() && !session.saving() && !originals.loading(); });
    }
    // The catalog file's contents now, read from a snapshot since the session holds its lock.
    CatalogContents contents() const {
        const QString snapshot = dir.filePath(QString("snapshot-%1.sqlite3").arg(++snapshots));
        const QString error = backupCatalog(catalog(), snapshot);
        if (!error.isEmpty())
            return {{}, {}, {}, error, {}};
        return loadCatalog(snapshot);
    }
    // The photo's row as the catalog file holds it now.
    CatalogPhoto stored(const QString &id) const {
        for (const auto &photo : contents().photos) {
            if (photo.id == id)
                return photo;
        }
        return {};
    }
};

// A MetadataFixture on an open, empty catalog with an ImportController, for imports that read
// sidecars. Photos go in the "shoot" folder, apart from the catalog and its previews.
struct SidecarFixture : MetadataFixture {
    ImportController import{library, session};
    QStringList notes;

    SidecarFixture() {
        QObject::connect(&import, &ImportController::importSidecarNotes, [this](int unreadable, int differing) {
            notes << QString("unreadable %1 differing %2").arg(unreadable).arg(differing);
        });
    }
    QString shoot(const QString &name = {}) const { return dir.filePath("shoot/" + name); }
    bool start() { return QDir().mkpath(shoot()) && open({}); }
    // Writes a small photo, by the name's suffix, and returns its canonical path. Its name is stamped
    // into it, so no two photos are byte duplicates.
    QString photo(const QString &name, QList<MetadataValue> values = {}) {
        values.append({"Exif.Image.ImageDescription", name});
        const QString problem = writeStampedPhoto(shoot(name), values);
        return problem.isEmpty() ? QFileInfo(shoot(name)).canonicalFilePath() : QString();
    }
    static bool writeBytes(const QString &path, const QByteArray &bytes) {
        QFile file(path);
        return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
    }
    // Imports paths by reference and waits for the import and its save.
    bool importPaths(const QStringList &paths) {
        QList<QUrl> urls;
        for (const auto &path : paths)
            urls << QUrl::fromLocalFile(path);
        import.importPhotos(urls);
        return finishImport();
    }
    // Waits for the import, then saves: the first photo of an import waits for its owner to select
    // it, which Backend does and this fixture doesn't.
    bool finishImport() {
        if (!QTest::qWaitFor([this] { return !session.busy(); }))
            return false;
        session.queueSave();
        return QTest::qWaitFor([this] { return !session.saving(); });
    }
    int row(const QString &name) const {
        for (int i = 0; i < library.count(); ++i) {
            if (QFileInfo(library.photo(i).path).fileName() == name)
                return i;
        }
        return -1;
    }
    // The Info tab's view of the photo named name.
    QVariantMap shown(const QString &name) {
        library.setSelected(row(name));
        return metadata.metadata();
    }
    // The catalog key of the photo named name, which the metadata actions take.
    QString key(const QString &name) const { return library.photo(row(name)).id; }
};

// A sidecar another app wrote, with a field in a namespace Photo Lab doesn't know.
QByteArray foreignSidecar(const QString &title, const QString &keyword = "Sea") {
    return QString("<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
                   "<rdf:Description rdf:about=\"\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\" "
                   "xmlns:acme=\"http://example.com/acme/1.0/\" acme:Kept=\"yes\">"
                   "<dc:title><rdf:Alt><rdf:li xml:lang=\"x-default\">%1</rdf:li></rdf:Alt></dc:title>"
                   "<dc:subject><rdf:Bag><rdf:li>%2</rdf:li></rdf:Bag></dc:subject>"
                   "<acme:Notes>Unknown field</acme:Notes></rdf:Description></rdf:RDF></x:xmpmeta>")
        .arg(title, keyword)
        .toUtf8();
}

// A sidecar in Lightroom Classic's form (realisticSidecars, not a file Lightroom wrote) with rating as
// its xmp:Rating attribute's text, or without the attribute when rating is null.
QByteArray lightroomSidecar(const QByteArray &rating) {
    QByteArray bytes = realisticSidecars().first();
    return bytes.replace("   xmp:Rating=\"3\"\n", rating.isNull() ? QByteArray() : "   xmp:Rating=\"" + rating + "\"\n");
}

// A sidecar in Lightroom Classic's form (hand-made, as lightroomSidecar) with these plain keywords in
// dc:subject and these entries, as XML text, in lr:hierarchicalSubject; without that property when nested is empty.
QByteArray keywordSidecar(const QStringList &plain, const QStringList &nested) {
    const auto bag = [](const QStringList &items) {
        return "<rdf:Bag><rdf:li>" + items.join("</rdf:li><rdf:li>").toUtf8() + "</rdf:li></rdf:Bag>";
    };
    QByteArray bytes = realisticSidecars().first();
    bytes.replace("<rdf:Bag><rdf:li>Sea</rdf:li><rdf:li>Copenhagen</rdf:li></rdf:Bag>", bag(plain));
    const QByteArray property = "   <lr:hierarchicalSubject><rdf:Bag><rdf:li>Places|Denmark|Copenhagen</rdf:li></rdf:Bag>"
                                "</lr:hierarchicalSubject>\n";
    return bytes.replace(property, nested.isEmpty() ? QByteArray()
                                                    : "   <lr:hierarchicalSubject>" + bag(nested) + "</lr:hierarchicalSubject>\n");
}

// The entries of a sidecar's lr:hierarchicalSubject as its text holds them, in file order, apart from readSidecar.
QStringList hierarchyEntries(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {"unreadable"};
    const QByteArray bytes = file.readAll();
    const qsizetype start = bytes.indexOf("<lr:hierarchicalSubject>");
    const qsizetype end = bytes.indexOf("</lr:hierarchicalSubject>");
    if (start < 0 || end < 0)
        return {};
    static const QRegularExpression item("<rdf:li>([^<]*)</rdf:li>");
    QStringList items;
    for (const auto &match : item.globalMatch(QString::fromUtf8(bytes.mid(start, end - start)))) {
        QXmlStreamReader text("<li>" + match.captured(1) + "</li>");
        text.readNextStartElement();
        items.append(text.readElementText());
    }
    return items;
}

// The paths of a library's keyword tree, in its order.
QStringList treePaths(const QList<CatalogKeyword> &tree) {
    QStringList paths;
    for (const auto &keyword : tree)
        paths.append(keyword.path);
    return paths;
}

// Names in folder that a sidecar write left behind as temporary files.
QStringList stagedLeftovers(const QString &folder) {
    return QDir(folder).entryList({".photolab-sidecar-*"}, QDir::AllEntries | QDir::Hidden | QDir::System);
}

// Every entry of folder with its bytes (a symlink's target text) and modification time in
// nanoseconds, not following symlinks, so a test can prove an import changed nothing there.
QMap<QString, QPair<QByteArray, qint64>> folderSnapshot(const QString &folder) {
    QMap<QString, QPair<QByteArray, qint64>> entries;
    for (const auto &name : QDir(folder).entryList(QDir::AllEntries | QDir::System | QDir::Hidden | QDir::NoDotAndDotDot)) {
        const QString path = QDir(folder).filePath(name);
        struct stat status {};
        if (::lstat(QFile::encodeName(path).constData(), &status) != 0)
            continue;
        QByteArray bytes;
        if (S_ISLNK(status.st_mode)) {
            bytes = QFile::encodeName(QFileInfo(path).symLinkTarget());
        } else if (S_ISREG(status.st_mode)) {
            QFile file(path);
            if (file.open(QIODevice::ReadOnly))
                bytes = file.readAll();
        }
        entries.insert(name, {bytes, qint64(status.st_mtim.tv_sec) * 1000000000 + status.st_mtim.tv_nsec});
    }
    return entries;
}

QString sha256Of(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly)
        ? QString::fromLatin1(QCryptographicHash::hash(file.readAll(), QCryptographicHash::Sha256).toHex())
        : QString();
}

qint64 mtimeNsOf(const QString &path) {
    struct stat status {};
    return ::stat(QFile::encodeName(path).constData(), &status) == 0
        ? qint64(status.st_mtim.tv_sec) * 1000000000 + status.st_mtim.tv_nsec : -1;
}

// Counts source reads and answers them from a function, until it goes out of scope.
struct SourceReader {
    std::shared_ptr<std::atomic<int>> reads = std::make_shared<std::atomic<int>>(0);
    explicit SourceReader(std::function<SourceMetadataRecord(const QString &)> answer) {
        metadata_controller_testing::setSourceReader([reads = reads, answer](const QString &path) {
            ++*reads;
            return answer(path);
        });
    }
    ~SourceReader() { metadata_controller_testing::setSourceReader({}); }
};

SourceMetadataRecord cameraRecord(const QString &make) {
    SourceMetadataRecord record;
    record.readOk = true;
    record.make = make;
    record.model = make + " One";
    record.capturedAt = "2024-06-15T14:30:45";
    record.fNumber = 2.8;
    record.exposureSeconds = 0.004;
    record.gpsLatitude = 55.676098;
    record.gpsLongitude = 12.568337;
    return record;
}

// An OriginalsFixture with an EditSession wired as Backend wires it. Its signals, and each catalog save
// it starts, are logged in edits.
struct EditFixture : OriginalsFixture {
    EditSession edit{library, session, originals};
    QStringList edits;
    bool wasSaving = false;

    EditFixture() {
        session.setTransferGate([this] { return edit.activeControl() < 0; });
        edit.setPicker(&picker);
        QObject::connect(&originals, &OfflineOriginals::sourceUpdated, [this] { edit.refresh(); });
        QObject::connect(&edit, &EditSession::changed, [this] { edits << "changed"; });
        QObject::connect(&edit, &EditSession::detailChanged, [this] { edits << "detail"; });
        QObject::connect(&edit, &EditSession::compareChanged, [this] { edits << "compare"; });
        QObject::connect(&edit, &EditSession::activeControlChanged,
                         [this] { edits << QString("active %1").arg(edit.activeControl()); });
        QObject::connect(&edit, &EditSession::statusChanged,
                         [this](int status) { edits << QString("status %1").arg(status); });
        QObject::connect(&session, &CatalogSession::catalogChanged, [this] {
            if (session.saving() && !wasSaving)
                edits << "save";
            wasSaving = session.saving();
        });
    }

    // Opens a catalog of 40x24 photos named after their colors, and selects the first with its
    // preview loaded.
    bool start(const QList<QColor> &colors) {
        QStringList paths;
        for (const auto &color : colors)
            paths << image(color.name().mid(1) + ".png", color);
        if (!open(paths) || !show(0) || !originals.sourceReady())
            return false;
        const bool idle = QTest::qWaitFor([this] { return !session.saving(); });
        wasSaving = false;
        edits.clear();
        return idle;
    }
    QStringList take() { return std::exchange(edits, {}); }
    const PhotoLibrary::Photo &photo() const { return library.selectedPhoto(); }
};
} // namespace

// Export options that only choose what is embedded.
ExportOptions embedding(bool metadata, bool location) {
    ExportOptions options;
    options.includeMetadata = metadata;
    options.includeLocation = location;
    return options;
}

class EditorTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { QQuickStyle::setStyle("Basic"); }

    // Issue #18, slice 3: a pasted lens profile is evaluated at each photo's own focal length and
    // aperture, and goes only onto photos whose own lens matches the same profile; the others keep
    // theirs and are counted. Exporting a photo whose profile left the database warns.
    void pastesTheLensProfileForEachPhotosLens() {
        QTemporaryDir dir;
        QImage photo(120, 80, QImage::Format_RGB32);
        photo.fill(qRgb(120, 130, 140));
        const QList<MetadataValue> camera{{"Exif.Image.Make", "Canon"}, {"Exif.Image.Model", "Canon EOS 5D Mark II"}};
        const QList<QPair<QString, QList<MetadataValue>>> files{
            {"wide.png", {{"Exif.Photo.LensModel", "EF24-105mm f/4L IS USM"}, {"Exif.Photo.FocalLength", "24/1"}, {"Exif.Photo.FNumber", "4/1"}}},
            {"long.png", {{"Exif.Photo.LensModel", "EF24-105mm f/4L IS USM"}, {"Exif.Photo.FocalLength", "105/1"}, {"Exif.Photo.FNumber", "56/10"}}},
            {"other.png", {{"Exif.Photo.LensModel", "EF50mm f/1.8 II"}, {"Exif.Photo.FocalLength", "50/1"}, {"Exif.Photo.FNumber", "2/1"}}},
            {"bare.png", {}}};
        QList<QUrl> urls;
        for (const auto &[name, values] : files) {
            QVERIFY(photo.save(dir.filePath(name)));
            if (!values.isEmpty())
                QCOMPARE(stampPhoto(dir.filePath(name), camera + values), QString());
            urls << QUrl::fromLocalFile(dir.filePath(name));
        }
        Backend backend;
        CatalogTestPicker picker;
        backend.setPicker(&picker);
        backend.openCatalog(dir.filePath("catalog.sqlite3"), urls);
        QTRY_VERIFY(!backend.busy() && backend.shownPhotoCount() == 4);
        QHash<QString, QString> keys;
        QHash<QString, int> rows;
        for (int row = 0; row < 4; ++row) {
            backend.select(row);
            QTRY_VERIFY(backend.sourceReady() && !backend.busy());
            keys.insert(backend.name(), backend.photoKey());
            rows.insert(backend.name(), row);
        }
        const auto open = [&](const QString &name) {
            backend.select(rows.value(name));
            [&] { QTRY_VERIFY(backend.sourceReady() && !backend.busy()); }();
        };
        open("wide.png");
        QVERIFY(backend.applyLensProfile());
        QCOMPARE(backend.lensProfile().value("text").toString(),
                 QString("Profile: Canon EF 24-105mm f/4L IS USM, at 24 mm, f/4"));
        QVERIFY(backend.copySettings());
        QCOMPARE(backend.pasteSettings({keys.value("long.png"), keys.value("other.png"), keys.value("bare.png")}, {"lens"}), 1);
        QCOMPARE(backend.lastPasteLensProfileSkipped(), 2);
        open("long.png");
        QCOMPARE(backend.lensProfile().value("text").toString(),
                 QString("Profile: Canon EF 24-105mm f/4L IS USM, at 105 mm, f/5.6"));
        // The long photo's own numbers, not the wide one's.
        SourceMetadataRecord longExif;
        longExif.readOk = true;
        longExif.make = "Canon";
        longExif.model = "Canon EOS 5D Mark II";
        longExif.lens = "EF24-105mm f/4L IS USM";
        longExif.focalLengthMm = 105;
        longExif.fNumber = 5.6;
        const auto wide = lensprofile::match("Canon", "Canon EOS 5D Mark II", "EF24-105mm f/4L IS USM", 24.0, 4.0).choice;
        const auto own = EditSession::lensProfileFor(longExif, wide);
        QVERIFY(own);
        QVERIFY(*own == lensprofile::match("Canon", "Canon EOS 5D Mark II", "EF24-105mm f/4L IS USM", 105.0, 5.6).choice);
        QVERIFY(!(own->calibration == wide.calibration));
        open("other.png");
        QCOMPARE(backend.lensProfile().value("state").toString(), QString("match"));
        QCOMPARE(backend.lensProfile().value("name").toString(), QString("Canon EF 50mm f/1.8 MkII"));
        // A photo keeps its own profile when the copied one isn't for its lens, but other groups
        // still reach it.
        QVERIFY(backend.applyLensProfile());
        open("wide.png");
        backend.adjust(Adjustments::LensDistortion, 20);
        backend.finishAdjustment();
        QVERIFY(backend.copySettings());
        QCOMPARE(backend.pasteSettings({keys.value("other.png")}, {"lens"}), 1);
        QCOMPARE(backend.lastPasteLensProfileSkipped(), 1);
        open("other.png");
        QCOMPARE(backend.lensProfile().value("text").toString(), QString("Profile: Canon EF 50mm f/1.8 MkII, at 50 mm, f/2"));
        QCOMPARE(backend.values().at(Adjustments::LensDistortion).toInt(), 20);
        // Pasting no profile removes it, as pasting the sliders at 0 does.
        open("bare.png");
        QVERIFY(backend.copySettings());
        QCOMPARE(backend.pasteSettings({keys.value("long.png")}, {"lens"}), 1);
        QCOMPARE(backend.lastPasteLensProfileSkipped(), 0);
        open("long.png");
        QCOMPARE(backend.lensProfile().value("state").toString(), QString("match"));
    }

    // Issue #18: a camera Lensfun doesn't know, read with its 35 mm equivalent focal length, matches
    // exactly, the calibration for its crop factor; without the tag it stays a loose guess.
    void matchesAnUnknownCameraByIts35mmFocalLength() {
        QTemporaryDir dir;
        QImage photo(60, 40, QImage::Format_RGB32);
        photo.fill(qRgb(120, 130, 140));
        const QList<MetadataValue> exif{{"Exif.Image.Make", "Nobody"}, {"Exif.Image.Model", "Unknown Camera 1"},
                                        {"Exif.Photo.LensModel", "EF24-105mm f/4L IS USM"}, {"Exif.Photo.FocalLength", "24/1"},
                                        {"Exif.Photo.FNumber", "4/1"}};
        QVERIFY(photo.save(dir.filePath("tagged.png")) && photo.save(dir.filePath("untagged.png")));
        QCOMPARE(stampPhoto(dir.filePath("tagged.png"), exif + QList<MetadataValue>{{"Exif.Photo.FocalLengthIn35mmFilm", "38"}}),
                 QString());
        QCOMPARE(stampPhoto(dir.filePath("untagged.png"), exif), QString());
        Backend backend;
        CatalogTestPicker picker;
        backend.setPicker(&picker);
        backend.openCatalog(dir.filePath("catalog.sqlite3"),
                            {QUrl::fromLocalFile(dir.filePath("tagged.png")), QUrl::fromLocalFile(dir.filePath("untagged.png"))});
        QTRY_VERIFY(!backend.busy() && backend.shownPhotoCount() == 2);
        QHash<QString, QVariantMap> seen;
        for (int row = 0; row < 2; ++row) {
            backend.select(row);
            QTRY_VERIFY(backend.sourceReady() && !backend.busy() && !backend.lensProfile().isEmpty());
            seen.insert(backend.name(), backend.lensProfile());
        }
        QCOMPARE(seen.value("tagged.png").value("text").toString(), QString("Profile for this lens: Canon EF 24-105mm f/4L IS USM"));
        QCOMPARE(seen.value("untagged.png").value("text").toString(),
                 QString("Closest profile (loose match): Canon EF 24-105mm f/4L IS USM"));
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

    void detailViewAndExportShareDetail() {
        // Issue #19: sharpening and noise reduction are measured in the original's pixels, so the 1:1
        // view shows exactly what export writes, and the half-size preview shows them at its scale.
        QTemporaryDir dir;
        QImage source(2560, 1600, QImage::Format_RGB32);
        for (int y = 0; y < source.height(); ++y)
            for (int x = 0; x < source.width(); ++x) {
                const int level = ((x / 40 + y / 40) % 2 ? 170 : 80) + int((x * 7 + y * 13) % 11) - 5;
                source.setPixel(x, y, qRgb(level + (x % 3) * 4, level, level - (y % 3) * 4));
            }
        const auto input = dir.filePath("source.png");
        QVERIFY(source.save(input));
        Backend backend;
        backend.importPhotos({QUrl::fromLocalFile(input)});
        QTRY_VERIFY(backend.sourceReady() && !backend.busy());
        const QImage unedited = backend.preview();
        QCOMPARE(unedited.size(), QSize(1280, 800));
        Adjustments edits;
        edits.values[Adjustments::SharpenAmount] = 120;
        edits.values[Adjustments::SharpenRadius] = 5;
        edits.values[Adjustments::NoiseReduction] = 40;
        edits.values[Adjustments::ColorNoiseReduction] = 30;
        for (const auto control : {Adjustments::SharpenAmount, Adjustments::SharpenRadius, Adjustments::NoiseReduction,
                                   Adjustments::ColorNoiseReduction})
            backend.adjust(control, edits.values[control]);
        backend.finishAdjustment();
        QTRY_VERIFY(!backend.busy());
        // The preview is half the original's size, so the radii are halved; the base isn't rebuilt.
        QCOMPARE(backend.preview(), applyEffects(unedited, edits, 0.5));
        QVERIFY(backend.preview() != applyEffects(unedited, edits, 1.0));
        // A stored preview (the side view, Compare) is scaled the same way.
        const QImage half = source.scaled(1280, 800, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        QCOMPARE(developPreview(half, source.size(), edits), applyEffects(developBasePhoto(half, edits), edits, 0.5));

        backend.setDetailZoom(true, false);
        QTRY_VERIFY(backend.detailReady());
        const QImage detail = backend.detailImage().convertToFormat(QImage::Format_RGB888);
        // The photo as read from its file, which also carries its color space.
        QCOMPARE(detail, developPhoto(readPhoto(input), edits).convertToFormat(QImage::Format_RGB888));
        QVERIFY(detail != source.convertToFormat(QImage::Format_RGB888));
        const auto output = dir.filePath("detail.png");
        backend.exportPhoto(QUrl::fromLocalFile(output));
        QTRY_VERIFY(!backend.busy());
        QCOMPARE(QImage(output).convertToFormat(QImage::Format_RGB888), detail);
    }

    void lensCorrectionsReachPreviewDetailAndExport() {
        // Issue #18: a lens slider rebuilds the base preview, the 1:1 view and export develop the same
        // correction, and a color is sampled where the corrected photo shows it.
        QTemporaryDir dir;
        QImage source(400, 300, QImage::Format_RGB32);
        source.fill(qRgb(128, 128, 128));
        // Full Distortion (barrel) takes the point shown at (360, 150) from about (350, 150): a red
        // patch there is shown, corrected, under the sample.
        for (int y = 145; y < 156; ++y)
            for (int x = 345; x < 356; ++x)
                source.setPixel(x, y, qRgb(220, 40, 40));
        const auto input = dir.filePath("source.png");
        QVERIFY(source.save(input));
        Backend backend;
        backend.importPhotos({QUrl::fromLocalFile(input)});
        QTRY_VERIFY(backend.sourceReady() && !backend.busy());
        const QImage unedited = backend.preview();
        Adjustments edits;
        edits.values[Adjustments::LensDistortion] = 100;
        backend.adjust(Adjustments::LensDistortion, 100);
        backend.finishAdjustment();
        QTRY_VERIFY(!backend.busy());
        QVERIFY(backend.preview() != unedited);
        QCOMPARE(backend.preview(), developPhoto(unedited, edits));
        QCOMPARE(backend.sampleColor(0.9, 0.5), int(EditSession::ColorPick::Added));
        // Without the correction the sample there is the gray around the patch.
        backend.adjust(Adjustments::LensDistortion, 0);
        backend.finishAdjustment();
        QTRY_VERIFY(!backend.busy());
        QCOMPARE(backend.sampleColor(0.9, 0.5), int(EditSession::ColorPick::TooGray));
        backend.adjust(Adjustments::LensDistortion, 100);
        backend.adjust(Adjustments::LensVignetting, 40);
        backend.adjust(Adjustments::FringeRedCyan, 30);
        backend.finishAdjustment();
        QTRY_VERIFY(!backend.busy());
        edits.values[Adjustments::LensVignetting] = 40;
        edits.values[Adjustments::FringeRedCyan] = 30;
        backend.setDetailZoom(true, false);
        QTRY_VERIFY(backend.detailReady());
        const QImage detail = backend.detailImage().convertToFormat(QImage::Format_RGB888);
        QCOMPARE(detail, developPhoto(readPhoto(input), edits).convertToFormat(QImage::Format_RGB888));
        const auto output = dir.filePath("lens.png");
        backend.exportPhoto(QUrl::fromLocalFile(output));
        QTRY_VERIFY(!backend.busy());
        QCOMPARE(QImage(output).convertToFormat(QImage::Format_RGB888), detail);
    }

    void defringeRunsWithTheEffects() {
        // Issue #18 slice 2: a defringe slider changes the preview without developing the base again,
        // and the 1:1 view shows what export writes.
        QTemporaryDir dir;
        QImage source(400, 200, QImage::Format_RGB32);
        for (int y = 0; y < 200; ++y)
            for (int x = 0; x < 400; ++x)
                source.setPixel(x, y, x < 198 ? qRgb(20, 20, 20) : x < 202 ? QColor::fromHsv(285, 180, 170).rgb()
                                                                           : qRgb(235, 235, 235));
        const auto input = dir.filePath("fringed.png");
        QVERIFY(source.save(input));
        Backend backend;
        backend.importPhotos({QUrl::fromLocalFile(input)});
        QTRY_VERIFY(backend.sourceReady() && !backend.busy());
        const QImage unedited = backend.preview();
        Adjustments edits;
        edits.values[Adjustments::DefringePurple] = 100;
        backend.adjust(Adjustments::DefringePurple, 100);
        backend.finishAdjustment();
        QTRY_VERIFY(!backend.busy());
        QVERIFY(backend.preview() != unedited);
        QCOMPARE(backend.preview(), applyEffects(unedited, edits, 1.0));
        QVERIFY(!rebuildsBase(Adjustments::DefringePurple) && !rebuildsBase(Adjustments::DefringeGreenHue));
        QVERIFY(rebuildsBase(Adjustments::LensDistortion) && rebuildsBase(Adjustments::FringeBlueYellow));
        backend.setDetailZoom(true, false);
        QTRY_VERIFY(backend.detailReady());
        const QImage detail = backend.detailImage().convertToFormat(QImage::Format_RGB888);
        QCOMPARE(detail, developPhoto(readPhoto(input), edits).convertToFormat(QImage::Format_RGB888));
        const auto output = dir.filePath("defringed.png");
        backend.exportPhoto(QUrl::fromLocalFile(output));
        QTRY_VERIFY(!backend.busy());
        QCOMPARE(QImage(output).convertToFormat(QImage::Format_RGB888), detail);
    }

    void pickersSeeTheLookBeforeTheLens() {
        // Issue #18 review: developing applies a look, then the lens correction. Vignetting is a gain
        // in linear light and a look isn't linear, so the pickers must see them in that order: a
        // neutral picked in a corner comes out neutral there.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray previous = qgetenv("XDG_DATA_HOME");
        const bool hadPrevious = qEnvironmentVariableIsSet("XDG_DATA_HOME");
        const auto restore = qScopeGuard([&] {
            hadPrevious ? qputenv("XDG_DATA_HOME", previous) : qunsetenv("XDG_DATA_HOME");
        });
        qputenv("XDG_DATA_HOME", dir.filePath("data").toUtf8());
        QImage gray(64, 48, QImage::Format_RGB32);
        gray.fill(qRgb(128, 128, 128));
        QVERIFY(gray.save(dir.filePath("gray.png")));
        // Red set to a quarter whatever it was: far from linear.
        QByteArray quarter = "LUT_3D_SIZE 2\n";
        for (int i = 0; i < 8; ++i)
            quarter += "0.25 " + QByteArray::number(i >> 1 & 1) + ' ' + QByteArray::number(i >> 2 & 1) + '\n';
        QVERIFY(write(dir.filePath("quarter.cube"), quarter));
        Backend backend;
        CatalogTestPicker picker;
        backend.setPicker(&picker);
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(dir.filePath("gray.png"))});
        QTRY_VERIFY(backend.sourceReady() && !backend.busy());
        backend.addLookFrom(QUrl::fromLocalFile(dir.filePath("quarter.cube")));
        QTRY_VERIFY(!backend.lookId().isEmpty());
        QVERIFY(backend.setLookAmount(50));
        backend.adjust(Adjustments::LensVignetting, 60);
        backend.finishAdjustment();
        QTRY_VERIFY(!backend.busy());
        // Wait for the look to be read and shown.
        QTRY_VERIFY(qRed(backend.preview().pixel(32, 24)) < qGreen(backend.preview().pixel(32, 24)) - 10);
        QCOMPARE(backend.sampleWhiteBalance(0.05, 0.06), 0);
        QTRY_VERIFY(!backend.busy());
        const QImage shown = backend.preview().convertToFormat(QImage::Format_ARGB32);
        double sums[3] = {0, 0, 0};
        const int cx = int(0.05 * shown.width()), cy = int(0.06 * shown.height());
        for (int y = cy - 2; y <= cy + 2; ++y)
            for (int x = cx - 2; x <= cx + 2; ++x) {
                sums[0] += qRed(shown.pixel(x, y));
                sums[1] += qGreen(shown.pixel(x, y));
                sums[2] += qBlue(shown.pixel(x, y));
            }
        const double r = sums[0] / 25, g = sums[1] / 25, b = sums[2] / 25;
        QVERIFY2(std::abs(r - g) <= 3 && std::abs(b - g) <= 3,
                 qPrintable(QString("%1 %2 %3").arg(r).arg(g).arg(b)));
    }

    void scopesFollowCropGradingAndUndo() {
        // Issue #20: the scopes read the edited, cropped preview, follow crop, grading, and undo, and
        // the clipping overlay never reaches an export.
        QTemporaryDir dir;
        QImage source(200, 100, QImage::Format_RGB32);
        for (int y = 0; y < 100; ++y)
            for (int x = 0; x < 200; ++x)
                source.setPixel(x, y, x < 50 ? qRgb(255, 255, 255) : qRgb(110 + x / 4, 110 + x / 4, 110 + x / 4));
        const auto input = dir.filePath("source.png");
        QVERIFY(source.save(input));
        Backend backend;
        backend.importPhotos({QUrl::fromLocalFile(input)});
        QTRY_VERIFY(backend.sourceReady() && !backend.busy());
        const auto scopes = [&] { return backend.scopes(); };
        const auto middleCell = [&] {
            constexpr int middle = ScopeReading::ScopeSide / 2;
            return scopes().value("vectorscope").toList().value(middle * ScopeReading::ScopeSide + middle).toDouble();
        };
        QCOMPARE(scopes().value("highlights").toDouble(), 0.25);
        QCOMPARE(scopes().value("shadows").toDouble(), 0.0);
        QCOMPARE(middleCell(), 1.0);
        QCOMPARE(scopes().value("red").toList().size(), ScopeReading::Bins);
        QCOMPARE(scopes().value("vectorscope").toList().size(), ScopeReading::ScopeSide * ScopeReading::ScopeSide);
        // The overlay is the preview's size and marks the white quarter.
        const QImage overlay = backend.clippingImage().convertToFormat(QImage::Format_ARGB32);
        QCOMPARE(overlay.size(), backend.preview().size());
        QVERIFY(qAlpha(overlay.pixel(5, 50)) == 255 && qAlpha(overlay.pixel(150, 50)) == 0);

        // Cropping the white quarter away clears the warning; undo brings it back.
        backend.applyCrop(QRectF(0.5, 0, 0.5, 1));
        QTRY_COMPARE(scopes().value("highlights").toDouble(), 0.0);
        backend.undo();
        QTRY_COMPARE(scopes().value("highlights").toDouble(), 0.25);
        // Grading the midtones toward blue moves the grays right of the middle (Cb up), and undo
        // brings them back.
        const auto meanColumn = [&] {
            const QVariantList cells = scopes().value("vectorscope").toList();
            double weight = 0, sum = 0;
            for (int i = 0; i < cells.size(); ++i) {
                weight += cells[i].toDouble();
                sum += cells[i].toDouble() * (i % ScopeReading::ScopeSide);
            }
            return weight ? sum / weight : -1.0;
        };
        constexpr int middle = ScopeReading::ScopeSide / 2;
        backend.adjust(Adjustments::MidtoneHue, 220);
        backend.adjust(Adjustments::MidtoneSaturation, 80);
        backend.finishAdjustment();
        QVERIFY2(meanColumn() > middle + 2, qPrintable(QString::number(meanColumn())));
        QVERIFY(middleCell() < 0.5);
        backend.undo();
        QCOMPARE(middleCell(), 1.0);
        QCOMPARE(meanColumn(), double(middle));

        // A curve that sends the darker grays to black clips shadows. The overlay, asked for through
        // the photo provider as the view does, changes neither the preview nor the export: the
        // exported shadows are black, not the overlay's blue, and match an export made before.
        QVERIFY(backend.setCurve(Adjustments::RgbCurve, {QVariantList{0, 0}, QVariantList{170, 0}, QVariantList{255, 255}}));
        QVERIFY2(scopes().value("shadows").toDouble() > 0.4, qPrintable(QString::number(scopes().value("shadows").toDouble())));
        const auto exported = [&](const QString &name) {
            const auto path = dir.filePath(name);
            backend.exportPhoto(QUrl::fromLocalFile(path));
            [&] { QTRY_VERIFY(!backend.busy()); }();
            return QImage(path).convertToFormat(QImage::Format_RGB32);
        };
        const QImage before = exported("before.png");
        const QImage preview = backend.preview();
        PhotoProvider provider(backend);
        QSize size;
        const QImage served = provider.requestImage(QString("clipping/%1").arg(backend.revision()), &size, {});
        QCOMPARE(size, preview.size());
        QCOMPARE(served.convertToFormat(QImage::Format_ARGB32).pixel(150 * preview.width() / 200, 50 * preview.height() / 100),
                 qRgb(40, 110, 255));
        QCOMPARE(backend.preview(), preview);
        const QImage after = exported("after.png");
        QVERIFY(!after.isNull());
        QCOMPARE(after, before);
        QCOMPARE(after.pixel(100, 50), qRgb(0, 0, 0));
        QCOMPARE(after.pixel(10, 50), qRgb(255, 255, 255));
    }

    void exportsAtAChosenQualityAndSize() {
        QTemporaryDir dir;
        QImage source(150, 120, QImage::Format_RGB32);
        source.fill(QColor(120, 140, 180));
        const auto input = dir.filePath("source.png");
        QVERIFY(source.save(input));
        Backend backend;
        backend.importPhotos({QUrl::fromLocalFile(input)});
        QTRY_VERIFY(backend.sourceReady() && !backend.busy());
        QSignalSpy status(&backend, &Backend::statusChanged);
        const auto exported = [&](const QString &name, bool metadata, int quality, int longEdge) {
            const auto path = dir.filePath(name);
            backend.exportPhoto(QUrl::fromLocalFile(path), metadata, false, quality, longEdge);
            if (!QTest::qWaitFor([&] { return !backend.busy(); }))
                return QByteArray();
            QFile file(path);
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        };
        // The defaults write what export always wrote.
        const auto standard = exported("standard.jpg", false, 95, 0);
        QCOMPARE(QImage::fromData(standard).size(), QSize(150, 120));
        QCOMPARE(jpegLuminanceDc(standard), 2);
        QCOMPARE(status.last().first().toInt(), 4);
        // With and without the metadata, the choices apply.
        for (const bool metadata : {false, true}) {
            const auto small = exported(QString("small-%1.jpg").arg(metadata), metadata, 60, 100);
            QCOMPARE(QImage::fromData(small).size(), QSize(100, 80));
            QCOMPARE(jpegLuminanceDc(small), 13);
            QCOMPARE(status.last().first().toInt(), 4);
        }
        QCOMPARE(QImage::fromData(exported("larger.png", true, 95, 4000)).size(), QSize(150, 120));
        // Out of range, nothing is written and the export reports failure.
        for (const auto &[quality, longEdge] : {std::pair{0, 0}, {101, 0}, {95, -1}, {95, 65536}}) {
            const auto name = QString("refused-%1-%2.jpg").arg(quality).arg(longEdge);
            QVERIFY(exported(name, true, quality, longEdge).isEmpty());
            QVERIFY(!QFileInfo::exists(dir.filePath(name)));
            QCOMPARE(status.last().first().toInt(), 5);
        }
        // Through the chooser, too, before it opens.
        CatalogTestPicker picker;
        backend.setPicker(&picker);
        backend.exportCurrent(true, false, 101, 0);
        QCOMPARE(picker.exportRequests, 0);
        QCOMPARE(status.last().first().toInt(), 5);
        backend.exportCurrent(true, false, 100, 65535);
        QCOMPARE(picker.exportRequests, 1);
    }

    void sharpensExportsAtTheirFinalSize() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QImage rendered(120, 80, QImage::Format_RGB32);
        for (int y = 0; y < 80; ++y)
            for (int x = 0; x < 120; ++x)
                rendered.setPixel(x, y, (x / 10 + y / 10) % 2 ? qRgb(200, 180, 60) : qRgb(40, 70, 150));
        rendered.setColorSpace(QColorSpace::SRgb);
        // Resized first, then sharpened: exactly what a lossless file holds.
        ExportOptions options;
        options.longEdge = 45;
        options.sharpening = int(OutputSharpening::Standard);
        QCOMPARE(writeExport(rendered, dir.filePath("sharp.png"), false, std::nullopt, options), ExportResult::Written);
        const QImage expected = sharpenForOutput(fitLongEdge(rendered, 45), OutputSharpening::Standard);
        QCOMPARE(QImage(dir.filePath("sharp.png")).convertToFormat(QImage::Format_RGB32).pixel(10, 10),
                 expected.pixel(10, 10));
        const QImage written = QImage(dir.filePath("sharp.png")).convertToFormat(QImage::Format_RGB32);
        QCOMPARE(written.size(), expected.size());
        for (int y = 0; y < expected.height(); ++y)
            for (int x = 0; x < expected.width(); ++x)
                QCOMPARE(written.pixel(x, y), expected.pixel(x, y));
        QVERIFY(expected != fitLongEdge(rendered, 45).convertToFormat(QImage::Format_RGB32));
        // Out of range, nothing is written.
        options.sharpening = 4;
        QCOMPARE(writeExport(rendered, dir.filePath("refused.png"), false, std::nullopt, options),
                 ExportResult::WriteFailed);
        QVERIFY(!QFileInfo::exists(dir.filePath("refused.png")));

        // Through the desktop export, which passes the choice on.
        const QString input = dir.filePath("source.png");
        QVERIFY(rendered.save(input));
        Backend backend;
        backend.importPhotos({QUrl::fromLocalFile(input)});
        QTRY_VERIFY(backend.sourceReady() && !backend.busy());
        const auto exported = [&](const QString &name, int sharpening) {
            backend.exportPhoto(QUrl::fromLocalFile(dir.filePath(name)), false, false, 95, 0, sharpening);
            if (!QTest::qWaitFor([&] { return !backend.busy(); }))
                return QImage();
            return QImage(dir.filePath(name)).convertToFormat(QImage::Format_RGB32);
        };
        const QImage off = exported("off.png", 0), high = exported("high.png", 3);
        QVERIFY(!off.isNull() && !high.isNull());
        QCOMPARE(off.pixel(9, 5), rendered.pixel(9, 5));
        QVERIFY(qBlue(high.pixel(9, 5)) > qBlue(off.pixel(9, 5)));
        QCOMPARE(high.pixel(5, 5), off.pixel(5, 5));
        // And through the batch, into a folder.
        CatalogTestPicker picker;
        backend.setPicker(&picker);
        QSignalSpy finished(&backend, &Backend::batchExportFinished);
        QVERIFY(QDir(dir.path()).mkpath("soft") && QDir(dir.path()).mkpath("sharp"));
        for (const auto &[folder, level] : {std::pair{"soft", 0}, {"sharp", 3}}) {
            backend.chooseBatchExportFolder(false, false, 100, 0, "{counter}", level);
            backend.exportToFolder(QUrl::fromLocalFile(dir.filePath(folder)));
            QTRY_VERIFY(!backend.busy() && !finished.isEmpty());
            QCOMPARE(finished.takeLast().first().toInt(), 1);
        }
        const QImage batchSoft(dir.filePath("soft/001.jpg")), batchSharp(dir.filePath("sharp/001.jpg"));
        QVERIFY(qBlue(batchSharp.pixel(9, 5)) > qBlue(batchSoft.pixel(9, 5)) + 10);
    }

    void watermarksExportsAfterSharpening() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QImage rendered(240, 160, QImage::Format_RGB32);
        for (int y = 0; y < 160; ++y)
            for (int x = 0; x < 240; ++x)
                rendered.setPixel(x, y, (x / 10 + y / 10) % 2 ? qRgb(200, 180, 60) : qRgb(40, 70, 150));
        rendered.setColorSpace(QColorSpace::SRgb);
        // Resized, sharpened, then watermarked: exactly what a lossless file holds, so the text itself
        // is never sharpened.
        ExportOptions options;
        options.longEdge = 200;
        options.sharpening = int(OutputSharpening::High);
        options.watermark = {"© Ann Example", Watermark::BottomLeft, 8, 80};
        QCOMPARE(writeExport(rendered, dir.filePath("marked.png"), false, std::nullopt, options),
                 ExportResult::Written);
        const QImage expected = applyWatermark(
            sharpenForOutput(fitLongEdge(rendered, 200), OutputSharpening::High), options.watermark);
        const QImage written = QImage(dir.filePath("marked.png")).convertToFormat(QImage::Format_RGB32);
        QCOMPARE(written.size(), expected.size());
        int differing = 0;
        for (int y = 0; y < expected.height(); ++y)
            for (int x = 0; x < expected.width(); ++x)
                differing += written.pixel(x, y) != expected.pixel(x, y);
        QCOMPARE(differing, 0);
        const QImage plain = sharpenForOutput(fitLongEdge(rendered, 200), OutputSharpening::High);
        QVERIFY(expected != plain);
        // Sharpening after drawing would differ.
        QVERIFY(expected != sharpenForOutput(applyWatermark(fitLongEdge(rendered, 200), options.watermark),
                                             OutputSharpening::High));
        // An invalid watermark writes nothing.
        options.watermark.size = 21;
        QCOMPARE(writeExport(rendered, dir.filePath("refused.png"), false, std::nullopt, options),
                 ExportResult::WriteFailed);
        QVERIFY(!QFileInfo::exists(dir.filePath("refused.png")));

        // The desktop and batch exports pass the watermark on: only the bottom-left corner changes.
        const QString input = dir.filePath("source.png");
        QVERIFY(rendered.save(input));
        Backend backend;
        backend.importPhotos({QUrl::fromLocalFile(input)});
        QTRY_VERIFY(backend.sourceReady() && !backend.busy());
        const QVariantMap mark{{"text", "© Ann"}, {"position", int(Watermark::BottomLeft)}, {"size", 10}};
        const auto differences = [](const QImage &a, const QImage &b) {
            QRect box;
            for (int y = 0; y < a.height(); ++y)
                for (int x = 0; x < a.width(); ++x)
                    if (a.pixel(x, y) != b.pixel(x, y))
                        box |= QRect(x, y, 1, 1);
            return box;
        };
        backend.exportPhoto(QUrl::fromLocalFile(dir.filePath("plain.png")), false, false, 95, 0, 0);
        QTRY_VERIFY(!backend.busy());
        backend.exportPhoto(QUrl::fromLocalFile(dir.filePath("signed.png")), false, false, 95, 0, 0, mark);
        QTRY_VERIFY(!backend.busy());
        const QRect desktop = differences(QImage(dir.filePath("plain.png")).convertToFormat(QImage::Format_RGB32),
                                          QImage(dir.filePath("signed.png")).convertToFormat(QImage::Format_RGB32));
        QVERIFY(!desktop.isEmpty());
        QVERIFY2(desktop.right() < 120 && desktop.top() > 100,
                 qPrintable(QString("%1,%2 %3x%4").arg(desktop.x()).arg(desktop.y()).arg(desktop.width()).arg(desktop.height())));
        CatalogTestPicker picker;
        backend.setPicker(&picker);
        QSignalSpy finished(&backend, &Backend::batchExportFinished);
        QVERIFY(QDir(dir.path()).mkpath("plain") && QDir(dir.path()).mkpath("signed"));
        for (const auto &[folder, watermark] : {std::pair{"plain", QVariantMap{}}, {"signed", mark}}) {
            backend.chooseBatchExportFolder(false, false, 95, 0, "{counter}", 0, watermark);
            backend.exportToFolder(QUrl::fromLocalFile(dir.filePath(folder)));
            QTRY_VERIFY(!backend.busy() && !finished.isEmpty());
            QCOMPARE(finished.takeLast().first().toInt(), 1);
        }
        const QImage batchPlain(dir.filePath("plain/001.jpg")), batchSigned(dir.filePath("signed/001.jpg"));
        QVERIFY(!batchPlain.isNull() && !batchSigned.isNull());
        // JPEG blocks can spread a change by up to 16 pixels; the top right stays as it was.
        int strongest = 0;
        for (int y = 110; y < 160; ++y)
            for (int x = 0; x < 100; ++x)
                strongest = std::max(strongest, std::abs(qRed(batchPlain.pixel(x, y)) - qRed(batchSigned.pixel(x, y))));
        QVERIFY(strongest > 40);
        for (int y = 0; y < 60; ++y)
            for (int x = 140; x < 240; ++x)
                QCOMPARE(batchSigned.pixel(x, y), batchPlain.pixel(x, y));
        // An invalid watermark is refused before the folder chooser opens.
        QSignalSpy status(&backend, &Backend::statusChanged);
        backend.chooseBatchExportFolder(false, false, 95, 0, "{counter}", 0, {{"text", "A"}, {"opacity", 5}});
        QVERIFY(!status.isEmpty());
        QCOMPARE(status.last().first().toInt(), 5);
    }

    void exportsInTheChosenColorProfile() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        // Saturated colors, where the profiles differ most, and a grey that stays grey, in bands aligned
        // to JPEG's 16-pixel blocks so its loss stays within each.
        QImage rendered(96, 32, QImage::Format_ARGB32);
        for (int y = 0; y < 32; ++y)
            for (int x = 0; x < 96; ++x)
                rendered.setPixel(x, y, x < 32 ? qRgb(220, 30, 40) : x < 64 ? qRgb(30, 200, 60) : qRgb(128, 128, 128));
        rendered.setColorSpace(QColorSpace::SRgb);
        const QColorSpace spaces[] = {QColorSpace(QColorSpace::SRgb), QColorSpace(QColorSpace::DisplayP3),
                                      QColorSpace(QColorSpace::AdobeRgb)};
        ExportMetadata metadata;
        metadata.title = "Profiled";
        for (const QString suffix : {"jpg", "png", "tif"})
            for (int profile = 0; profile <= maximumExportProfile; ++profile)
                for (const bool embed : {false, true}) {
                    const QString name = QString("p%1-%2.%3").arg(profile).arg(embed).arg(suffix);
                    const QString path = dir.filePath(name);
                    ExportOptions options;
                    options.colorProfile = profile;
                    QCOMPARE(writeExport(rendered, path, false,
                                         embed ? std::optional<ExportMetadata>(metadata) : std::nullopt, options),
                             ExportResult::Written);
                    // The file carries exactly Qt's profile for the choice, metadata or not.
                    const QImage read(path);
                    QVERIFY2(!read.isNull(), qPrintable(name));
                    QCOMPARE(read.colorSpace(), spaces[profile]);
                    QCOMPARE(read.colorSpace().iccProfile(), spaces[profile].iccProfile());
                    if (suffix == "tif")
                        QCOMPARE(readTiffWithLibtiff(path).iccProfile, spaces[profile].iccProfile());
                    // The colors are the same ones, converted: back in sRGB they match within rounding
                    // (and JPEG's loss).
                    const QImage back = read.convertedToColorSpace(QColorSpace::SRgb).convertToFormat(QImage::Format_RGB32);
                    const int tolerance = suffix == "jpg" ? 4 : 2;
                    for (const QPoint point : {QPoint(16, 16), QPoint(48, 16), QPoint(80, 16)}) {
                        const QRgb a = rendered.pixel(point), b = back.pixel(point);
                        QVERIFY2(std::abs(qRed(a) - qRed(b)) <= tolerance && std::abs(qGreen(a) - qGreen(b)) <= tolerance &&
                                     std::abs(qBlue(a) - qBlue(b)) <= tolerance,
                                 qPrintable(QString("%1 %2 %3").arg(name).arg(a, 8, 16).arg(b, 8, 16)));
                    }
                    // Another profile stores different numbers for the saturated red.
                    if (profile != 0 && suffix != "jpg")
                        QVERIFY(read.convertToFormat(QImage::Format_RGB32).pixel(16, 16) != rendered.pixel(16, 16));
                }
        // Alpha is flattened onto white in sRGB before any conversion, so a half-transparent pixel holds
        // the same color in every profile.
        QImage soft(32, 32, QImage::Format_ARGB32);
        soft.fill(qRgba(20, 210, 40, 140));
        soft.setColorSpace(QColorSpace::SRgb);
        QVERIFY(writePhoto(soft, dir.filePath("soft-srgb.png"), false));
        for (int profile = 0; profile <= maximumExportProfile; ++profile) {
            const QString path = dir.filePath(QString("soft-%1.tif").arg(profile));
            QVERIFY(writePhoto(soft, path, false, 95, ExportProfile(profile)));
            const QRgb flat = QImage(dir.filePath("soft-0.tif")).pixel(16, 16);
            const QRgb back = QImage(path).convertedToColorSpace(QColorSpace::SRgb).pixel(16, 16);
            QVERIFY2(std::abs(qRed(flat) - qRed(back)) <= 2 && std::abs(qGreen(flat) - qGreen(back)) <= 2 &&
                         std::abs(qBlue(flat) - qBlue(back)) <= 2,
                     qPrintable(QString("%1 %2 %3").arg(profile).arg(flat, 8, 16).arg(back, 8, 16)));
        }
        // sRGB is what every export wrote before the choice existed (checked against the base build
        // by review; here the default and the explicit choice agree).
        for (const QString suffix : {"jpg", "png", "tif"})
            QCOMPARE(encodePhotoBytes(rendered, "x." + suffix, 90, ExportProfile::SRgb),
                     encodePhotoBytes(rendered, "x." + suffix, 90));
        // Out of range, nothing is written.
        ExportOptions bad;
        bad.colorProfile = 3;
        QCOMPARE(writeExport(rendered, dir.filePath("refused.png"), false, std::nullopt, bad), ExportResult::WriteFailed);
        QVERIFY(!QFileInfo::exists(dir.filePath("refused.png")));
        QVERIFY(encodePhotoBytes(rendered, "x.png", 90, ExportProfile(3)).isEmpty());

        // The desktop and batch exports pass the choice on.
        const QString input = dir.filePath("source.png");
        QVERIFY(rendered.save(input));
        Backend backend;
        backend.importPhotos({QUrl::fromLocalFile(input)});
        QTRY_VERIFY(backend.sourceReady() && !backend.busy());
        backend.exportPhoto(QUrl::fromLocalFile(dir.filePath("desktop.png")), false, false, 95, 0, 0, {}, 1);
        QTRY_VERIFY(!backend.busy());
        QCOMPARE(QImage(dir.filePath("desktop.png")).colorSpace(), spaces[1]);
        CatalogTestPicker picker;
        backend.setPicker(&picker);
        QSignalSpy finished(&backend, &Backend::batchExportFinished);
        QVERIFY(QDir(dir.path()).mkpath("batch"));
        backend.chooseBatchExportFolder(false, false, 95, 0, "{counter}", 0, {}, 2);
        backend.exportToFolder(QUrl::fromLocalFile(dir.filePath("batch")));
        QTRY_VERIFY(!backend.busy() && !finished.isEmpty());
        QCOMPARE(finished.takeLast().first().toInt(), 1);
        QCOMPARE(QImage(dir.filePath("batch/001.jpg")).colorSpace(), spaces[2]);
    }

    void exportsTiffThatAnotherDecoderReads() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        // A rendered image with detail, so lossless means every pixel, and one transparent pixel.
        QImage rendered(37, 23, QImage::Format_ARGB32);
        for (int y = 0; y < rendered.height(); ++y)
            for (int x = 0; x < rendered.width(); ++x)
                rendered.setPixel(x, y, qRgba(x * 7, y * 11, (x * y) % 256, 255));
        rendered.setPixel(3, 4, qRgba(0, 0, 0, 0));
        rendered.setColorSpace(QColorSpace::SRgb);
        // Text a decoder kept from a source, which an export must never carry.
        rendered.setText("Description", "SECRET description");
        rendered.setText("Artist", "SECRET artist");
        QImage expected = rendered.convertToFormat(QImage::Format_RGB32);
        expected.setPixel(3, 4, qRgb(255, 255, 255));
        const QByteArray srgb = QColorSpace(QColorSpace::SRgb).iccProfile();
        const auto checkLayout = [&](const TiffRead &read) {
            QVERIFY(read.ok);
            QCOMPARE(read.size, QSize(37, 23));
            // A rendered 8-bit RGB image, never raw or RAW-preserving DNG data.
            QCOMPARE(read.bitsPerSample, 8);
            QCOMPARE(read.samplesPerPixel, 3);
            QCOMPARE(read.photometric, 2);
            QCOMPARE(read.compression, 5);
            QVERIFY(!read.dng);
            QCOMPARE(read.directories, 1);
            QCOMPARE(read.iccProfile, srgb);
            int differing = 0;
            QString first;
            for (int y = 0; y < expected.height(); ++y)
                for (int x = 0; x < expected.width(); ++x)
                    if (read.pixels.pixel(x, y) != expected.pixel(x, y) && differing++ == 0)
                        first = QString("(%1,%2) %3 vs %4").arg(x).arg(y).arg(read.pixels.pixel(x, y), 0, 16)
                                    .arg(expected.pixel(x, y), 0, 16);
            QVERIFY2(differing == 0, qPrintable(QString("%1 pixels differ, first %2").arg(differing).arg(first)));
        };

        // Without metadata: lossless, by libtiff and by Qt alike, for either suffix.
        for (const QString name : {"plain.tif", "plain.TIFF"}) {
            QCOMPARE(writeExport(rendered, dir.filePath(name), false, std::nullopt, ExportOptions{}), ExportResult::Written);
            checkLayout(readTiffWithLibtiff(dir.filePath(name)));
            if (QTest::currentTestFailed())
                return;
            QCOMPARE(QImage(dir.filePath(name)).convertToFormat(QImage::Format_RGB32), expected);
            // Only the layout and the orientation: nothing else in the first directory or anywhere.
            static const QSet<QString> allowed{
                "Exif.Image.ImageWidth", "Exif.Image.ImageLength", "Exif.Image.BitsPerSample",
                "Exif.Image.Compression", "Exif.Image.PhotometricInterpretation", "Exif.Image.StripOffsets",
                "Exif.Image.SamplesPerPixel", "Exif.Image.RowsPerStrip", "Exif.Image.StripByteCounts",
                "Exif.Image.XResolution", "Exif.Image.YResolution", "Exif.Image.PlanarConfiguration",
                "Exif.Image.ResolutionUnit", "Exif.Image.InterColorProfile", "Exif.Image.Orientation"};
            for (const auto &key : embeddedMetadata(dir.filePath(name)).keys())
                QVERIFY2(allowed.contains(key), qPrintable(key));
            QFile file(dir.filePath(name));
            QVERIFY(file.open(QIODevice::ReadOnly));
            QVERIFY(!file.readAll().contains("SECRET"));
        }
        // The quality doesn't apply; the long edge does.
        ExportOptions smaller;
        smaller.quality = 10;
        smaller.longEdge = 20;
        QCOMPARE(writeExport(rendered, dir.filePath("small.tif"), false, std::nullopt, smaller), ExportResult::Written);
        QCOMPARE(readTiffWithLibtiff(dir.filePath("small.tif")).size, QSize(20, 12));

        // With metadata and the location, embedded by Exiv2 without touching a pixel.
        ExportMetadata metadata;
        metadata.title = "Havn ved skumring";
        metadata.keywords = {"Sea", "Ærø"};
        metadata.capturedAt = "2024-06-15T14:30:45";
        metadata.gpsLatitude = 55.68;
        metadata.gpsLongitude = 12.57;
        QCOMPARE(writeExport(rendered, dir.filePath("meta.tif"), false, metadata, ExportOptions{}), ExportResult::Written);
        checkLayout(readTiffWithLibtiff(dir.filePath("meta.tif")));
        {
            QFile file(dir.filePath("meta.tif"));
            QVERIFY(file.open(QIODevice::ReadOnly));
            QVERIFY(!file.readAll().contains("SECRET"));
        }
        if (QTest::currentTestFailed())
            return;
        const auto values = embeddedMetadata(dir.filePath("meta.tif"));
        QCOMPARE(values.value("Xmp.dc.title"), QString("lang=\"x-default\" Havn ved skumring"));
        QCOMPARE(values.value("Xmp.dc.subject"), QString("Sea, Ærø"));
        QCOMPARE(values.value("Exif.Image.Orientation"), QString("1"));
        const auto source = readSourceMetadata(dir.filePath("meta.tif"));
        QVERIFY(source.readOk);
        QCOMPARE(source.capturedAt, QString("2024-06-15T14:30:45"));
        QVERIFY(source.gpsLatitude && std::abs(*source.gpsLatitude - 55.68) < 1e-6);
        // Nothing existing is replaced, in TIFF as in the others.
        QCOMPARE(writeExport(rendered, dir.filePath("meta.tif"), false, std::nullopt, ExportOptions{}),
                 ExportResult::WriteFailed);
    }

    void exportsARawPhotoAsDng() {
        QTemporaryDir dir;
        const QString source = dir.filePath("camera.dng");
        QVERIFY(writeSyntheticDng(source));
        QImage image(8, 8, QImage::Format_RGB32);
        image.fill(Qt::gray);
        QVERIFY(image.save(dir.filePath("photo.png")));
        Backend backend;
        backend.importPhotos({QUrl::fromLocalFile(source), QUrl::fromLocalFile(dir.filePath("photo.png"))});
        QTRY_VERIFY(!backend.busy() && backend.photoModel()->rowCount() == 2);
        QSignalSpy status(&backend, &Backend::statusChanged);
        const auto exportTo = [&](const QString &name, bool metadata, int longEdge = 0) {
            status.clear();
            backend.exportPhoto(QUrl::fromLocalFile(dir.filePath(name)), metadata, false, 95, longEdge);
            [&] { QTRY_VERIFY(!backend.busy() && !status.isEmpty()); }();
            return status.last().first().toInt();
        };
        backend.select(0);
        QTRY_VERIFY(backend.sourceReady() && !backend.busy());
        const int raw = backend.name().startsWith("camera") ? 0 : 1;
        backend.select(raw);
        QTRY_VERIFY(backend.sourceReady() && !backend.busy());
        backend.rotate(true);
        // A long edge renders pixels, so it's refused, writing nothing.
        QCOMPARE(exportTo("refused.dng", true, 100), 18);
        QVERIFY(!QFileInfo::exists(dir.filePath("refused.dng")));
        // With the metadata, as the dialog does by default, and without.
        for (const bool metadata : {true, false}) {
            const QString name = metadata ? "with.dng" : "without.dng";
            QCOMPARE(exportTo(name, metadata), 4);
            const DngRead out = readDng(dir.filePath(name));
            QVERIFY(out.ok);
            QCOMPARE(out.orientation, quint16(6));
            QCOMPARE(out.visibleSamples, readDng(source).visibleSamples);
            QCOMPARE(embeddedMetadata(dir.filePath(name)).value("Exif.Image.Orientation"), QString("6"));
        }
        // 16 bits (issue #12): a TIFF of the RAW holds 16-bit samples, developed from a 16-bit decode;
        // a DNG or a JPEG drops it rather than refuse, since the name is chosen after the options.
        const auto deepTo = [&](const QString &name, int profile = 1) {
            status.clear();
            backend.exportPhoto(QUrl::fromLocalFile(dir.filePath(name)), true, false, 95, 0, 0, {}, profile, true);
            [&] { QTRY_VERIFY(!backend.busy() && !status.isEmpty()); }();
            return status.last().first().toInt();
        };
        QCOMPARE(deepTo("deep.tif"), 4);
        const TiffRead deep = readTiffWithLibtiff(dir.filePath("deep.tif"));
        QCOMPARE(deep.bitsPerSample, 16);
        QCOMPARE(deep.size, QSize(48, 64));
        // Developed from the 16-bit decode, not an 8-bit one padded: more than 256 levels. In sRGB,
        // since converting to Display P3 at 16 bits spreads 8-bit levels by itself.
        QCOMPARE(deepTo("deep-srgb.tif", 0), 4);
        {
            const QImage pixels = QImage(dir.filePath("deep-srgb.tif")).convertToFormat(QImage::Format_RGBX64);
            QSet<quint16> levels;
            for (int y = 0; y < pixels.height(); ++y)
                for (int x = 0; x < pixels.width(); ++x)
                    levels.insert(reinterpret_cast<const QRgba64 *>(pixels.constScanLine(y))[x].green());
            QVERIFY2(levels.size() > 256, qPrintable(QString::number(levels.size())));
        }
        QCOMPARE(QImage(dir.filePath("deep.tif")).colorSpace(), QColorSpace(QColorSpace::DisplayP3));
        QCOMPARE(deepTo("deep.jpg"), 4);
        QCOMPARE(QImage(dir.filePath("deep.jpg")).depth(), 32);
        status.clear();
        backend.exportPhoto(QUrl::fromLocalFile(dir.filePath("deep.dng")), false, false, 95, 0, 0, {}, 0, true);
        QTRY_VERIFY(!backend.busy() && !status.isEmpty());
        QCOMPARE(status.last().first().toInt(), 4);
        QCOMPARE(readDng(dir.filePath("deep.dng")).visibleSamples, readDng(source).visibleSamples);
        // A photo that isn't a Bayer RAW.
        backend.select(1 - raw);
        QTRY_VERIFY(backend.sourceReady() && !backend.busy());
        QCOMPARE(exportTo("photo.dng", false), 19);
        QVERIFY(!QFileInfo::exists(dir.filePath("photo.dng")));
    }

    void dngSkipsUnreadableSourceExif() {
        QTemporaryDir dir;
        const QString source = dir.filePath("camera.dng");
        QVERIFY(writeSyntheticDng(source));
        const auto dng = encodeRawDng(source, {}, readPhoto(source).size());
        QCOMPARE(dng.status, RawDngStatus::Written);
        const QString missing = dir.filePath("missing.crw");
        const auto unchanged = embedDngMetadata(dng.bytes, missing, std::nullopt);
        QVERIFY2(unchanged.ok, qPrintable(unchanged.error));
        QCOMPARE(unchanged.bytes, dng.bytes);

        ExportMetadata metadata;
        metadata.title = "Harbour";
        const auto embedded = embedDngMetadata(dng.bytes, missing, metadata);
        QVERIFY2(embedded.ok, qPrintable(embedded.error));
        QVERIFY(sameRawDngData(dng.bytes, embedded.bytes));
        const QString path = dir.filePath("export.dng");
        QVERIFY(SidecarFixture::writeBytes(path, embedded.bytes));
        QCOMPARE(embeddedMetadata(path).value("Xmp.dc.title"), QString("lang=\"x-default\" Harbour"));
    }

    void dngKeepsCameraExif_data() {
        QTest::addColumn<bool>("external");
        QTest::newRow("Exiv2") << false;
        QTest::newRow("exiftool") << true;
    }

    void dngKeepsCameraExif() {
        QFETCH(bool, external);
        const QString exiftool = exiftoolPath();
        if (external && exiftool.isEmpty()) {
            if (qEnvironmentVariableIsSet("PHOTOLAB_REQUIRE_EXIFTOOL"))
                QFAIL("exiftool isn't installed, and PHOTOLAB_REQUIRE_EXIFTOOL requires it");
            QSKIP("exiftool isn't installed");
        }
        QTemporaryDir dir;
        const QString source = dir.filePath("camera.dng");
        QVERIFY(writeSyntheticDng(source));
        const QList<MetadataValue> fields{
            {"Exif.Image.Make", "NIKON CORPORATION"}, {"Exif.Image.Model", "NIKON Test Camera"},
            {"Exif.Photo.ISOSpeedRatings", "100"}, {"Exif.Photo.LensModel", "Test Prime"},
            {"Exif.Photo.FNumber", "56/10"}, {"Exif.Photo.ExposureTime", "13/10"},
            {"Exif.Photo.FocalLength", "850/10"}};
        QCOMPARE(stampPhoto(source, fields), QString());
        const auto original = embeddedMetadata(source);
        const QSize size = readPhoto(source).size();
        QVERIFY(!size.isEmpty());
        for (const bool withMetadata : {false, true}) {
            std::optional<ExportMetadata> metadata;
            if (withMetadata)
                metadata.emplace().title = "Harbour";
            const QString path = dir.filePath(withMetadata ? "with.dng" : "without.dng");
            QCOMPARE(writeRawDngExport(source, path, {}, size, false, metadata, nullptr), ExportResult::Written);
            if (!external) {
                const auto exported = embeddedMetadata(path);
                for (const auto &field : fields) {
                    QCOMPARE(original.value(field.key), field.value);
                    QCOMPARE(exported.value(field.key), original.value(field.key));
                }
                continue;
            }
            QProcess process;
            process.start(exiftool, {"-T", "-n", "-IFD0:Make", "-IFD0:Model", "-ExifIFD:ISO",
                                     "-ExifIFD:LensModel", "-ExifIFD:FNumber", "-ExifIFD:ExposureTime",
                                     "-ExifIFD:FocalLength", source, path});
            QVERIFY(process.waitForFinished());
            QCOMPARE(process.exitCode(), 0);
            const auto rows = process.readAllStandardOutput().trimmed().split('\n');
            QCOMPARE(rows.size(), 2);
            QVERIFY(!rows.first().split('\t').contains("-"));
            QCOMPARE(rows.last(), rows.first());
            process.start(exiftool, {"-s3", "-validate", path});
            QVERIFY(process.waitForFinished());
            QCOMPARE(process.exitCode(), 0);
            QCOMPARE(process.readAllStandardOutput().trimmed(), QByteArray("OK"));
        }

        // Canon CameraSettings identify a 50 mm f/1.8 without a standard LensModel.
        for (const bool blank : {false, true}) {
            const QString raw = dir.filePath(blank ? "blank.dng" : "missing.dng");
            QVERIFY(writeSyntheticDng(raw));
            QList<MetadataValue> canon{{"Exif.Image.Make", "Canon"}, {"Exif.CanonCs.LensType", "1"},
                                       {"Exif.CanonCs.Lens", "50 50 1"}, {"Exif.CanonCs.MaxAperture", "54"}};
            if (blank)
                canon.append(MetadataValue{"Exif.Photo.LensModel", "   "});
            QCOMPARE(stampPhoto(raw, canon), QString());
            QCOMPARE(embeddedMetadata(raw).contains("Exif.Photo.LensModel"), blank);
            const QString lens = readSourceMetadata(raw).lens;
            QCOMPARE(lens, QStringLiteral("Canon EF 50mm f/1.8"));
            const QString path = dir.filePath(blank ? "blank-out.dng" : "missing-out.dng");
            std::optional<ExportMetadata> metadata;
            if (blank)
                metadata.emplace().title = "Harbour";
            QCOMPARE(writeRawDngExport(raw, path, {}, size, false, metadata, nullptr), ExportResult::Written);
            const auto exported = embeddedMetadata(path);
            QCOMPARE(exported.value("Exif.Photo.LensModel"), lens);
            QVERIFY(!exported.contains("Exif.Photo.MakerNote"));
            QVERIFY(!exported.contains("Exif.CanonCs.LensType"));
            if (external) {
                QProcess process;
                process.start(exiftool, {"-s3", "-ExifIFD:LensModel", path});
                QVERIFY(process.waitForFinished());
                QCOMPARE(process.exitCode(), 0);
                QCOMPARE(process.readAllStandardOutput().trimmed(), lens.toUtf8());
            }
        }
    }

    void embedsMetadataInADngKeepingItsData() {
        QTemporaryDir dir;
        const QString source = dir.filePath("camera.dng");
        QVERIFY(writeSyntheticDng(source));
        const QImage developed = readPhoto(source);
        Adjustments edits;
        edits.rotation = 1;
        edits.crop = QRect(2, 4, 30, 40);
        edits.values[Adjustments::Contrast] = 30;
        ExportMetadata metadata;
        metadata.title = "Harbour";
        metadata.creator = "A. Person";
        metadata.keywords = {"boats", "sea"};
        metadata.capturedAt = "2026-05-01T10:20:30+02:00";
        metadata.gpsLatitude = 55.5;
        metadata.gpsLongitude = 12.25;
        for (const bool location : {true, false}) {
            ExportMetadata given = metadata;
            if (!location)
                given.gpsLatitude = given.gpsLongitude = std::nullopt;
            const QString path = dir.filePath(location ? "located.dng" : "plain.dng");
            QSize size;
            QCOMPARE(writeRawDngExport(source, path, edits, developed.size(), false, given, nullptr, &size),
                     ExportResult::Written);
            QCOMPARE(size, QSize(30, 40));
            const auto values = embeddedMetadata(path);
            QCOMPARE(values.value("Xmp.dc.title"), QString("lang=\"x-default\" Harbour"));
            QCOMPARE(values.value("Exif.Photo.DateTimeOriginal"), QString("2026:05:01 10:20:30"));
            QCOMPARE(values.value("Exif.Image.Orientation"), QString("6"));
            QCOMPARE(values.contains("Exif.GPSInfo.GPSLatitude"), location);
            // The DNG's own tags, recorded adjustments, and sensor data are as written without metadata.
            const DngRead out = readDng(path), in = readDng(source);
            QVERIFY(out.ok);
            QCOMPARE(out.visibleSamples, in.visibleSamples);
            QCOMPARE(out.black, in.black);
            QCOMPARE(out.matrix, in.matrix);
            QCOMPARE(out.orientation, quint16(6));
            QCOMPARE(out.defaultCrop, QRectF(4, 16, 40, 30));
            QVERIFY(out.xmp.contains("contrast=\"30\""));
            QCOMPARE(readPhoto(path), developed.transformed(QTransform().rotate(90)));
        }
        // A changed original isn't exported.
        QFileInfo before(source);
        before.stat();
        QTest::qWait(20);
        SyntheticDng changed;
        changed.black = {70, 70, 70, 70};
        QVERIFY(writeSyntheticDng(source, changed));
        QCOMPARE(writeRawDngExport(source, dir.filePath("changed.dng"), {}, developed.size(), false, std::nullopt,
                                   &before),
                 ExportResult::WriteFailed);
        QVERIFY(!QFileInfo::exists(dir.filePath("changed.dng")));
    }

    void exportsAvifAndJpegXlThatTheirLibrariesRead() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        // Flat bands, aligned to the codecs' blocks, so lossy coding stays close inside each, a
        // transparent and a half-transparent band, and text a decoder kept from a source.
        QImage rendered(96, 64, QImage::Format_ARGB32);
        for (int y = 0; y < 64; ++y)
            for (int x = 0; x < 96; ++x)
                rendered.setPixel(x, y, y >= 32 ? qRgba(40, 90, 200, x < 48 ? 0 : 128)
                                        : x < 32 ? qRgb(220, 30, 40)
                                        : x < 64 ? qRgb(30, 200, 60)
                                                 : qRgb(128, 128, 128));
        rendered.setColorSpace(QColorSpace::SRgb);
        rendered.setText("Description", "SECRET description");
        const QColorSpace spaces[] = {QColorSpace(QColorSpace::SRgb), QColorSpace(QColorSpace::DisplayP3),
                                      QColorSpace(QColorSpace::AdobeRgb)};
        const auto close = [](QRgb a, QRgb b, int tolerance) {
            return std::abs(qRed(a) - qRed(b)) <= tolerance && std::abs(qGreen(a) - qGreen(b)) <= tolerance &&
                   std::abs(qBlue(a) - qBlue(b)) <= tolerance && std::abs(qAlpha(a) - qAlpha(b)) <= tolerance;
        };
        ExportMetadata metadata;
        metadata.title = "Havn ved skumring";
        metadata.keywords = {"Sea", "Ærø"};
        metadata.capturedAt = "2024-06-15T14:30:45";
        metadata.gpsLatitude = 55.68;
        metadata.gpsLongitude = 12.57;
        for (const QString suffix : {"avif", "jxl"})
            for (const int profile : {0, 2})
                for (const int quality : {95, 100})
                    for (const bool embed : {false, true}) {
                        const QString name = QString("p%1-q%2-m%3.%4").arg(profile).arg(quality).arg(embed).arg(suffix);
                        const QString path = dir.filePath(name);
                        ExportOptions options;
                        options.colorProfile = profile;
                        options.quality = quality;
                        QCOMPARE(writeExport(rendered, path, false,
                                             embed ? std::optional<ExportMetadata>(metadata) : std::nullopt, options),
                                 ExportResult::Written);
                        const ModernRead read = suffix == "avif" ? readAvifWithLibavif(path) : readJxlWithLibjxl(path);
                        QVERIFY2(read.ok, qPrintable(name));
                        QCOMPARE(read.pixels.size(), QSize(96, 64));
                        QCOMPARE(read.depth, 8);
                        // Transparency is kept, and the profile is Qt's for the choice: its exact bytes,
                        // except in lossy JPEG XL, which stores the color space in its own form and
                        // gives back an equivalent profile.
                        QVERIFY(read.alpha);
                        if (suffix == "jxl" && quality < 100)
                            QCOMPARE(QColorSpace::fromIccProfile(read.iccProfile), spaces[profile]);
                        else
                            QCOMPARE(read.iccProfile, spaces[profile].iccProfile());
                        // The samples are the rendered colors in that profile: exact in lossless JPEG XL,
                        // close otherwise.
                        QImage expected = rendered.convertToFormat(QImage::Format_ARGB32);
                        expected.convertToColorSpace(spaces[profile]);
                        const bool lossless = suffix == "jxl" && quality == 100;
                        for (const QPoint point : {QPoint(16, 16), QPoint(48, 16), QPoint(80, 16), QPoint(16, 48),
                                                   QPoint(80, 48)}) {
                            const QRgb want = expected.pixel(point);
                            const QRgb got = qRgba(read.pixels.pixelColor(point).red(), read.pixels.pixelColor(point).green(),
                                                   read.pixels.pixelColor(point).blue(), read.pixels.pixelColor(point).alpha());
                            if (qAlpha(want) == 0) {
                                QCOMPARE(qAlpha(got), 0);
                                continue;
                            }
                            QVERIFY2(close(want, got, lossless ? 0 : 6),
                                     qPrintable(QString("%1 at %2,%3: %4 %5").arg(name).arg(point.x()).arg(point.y())
                                                    .arg(want, 8, 16).arg(got, 8, 16)));
                        }
                        // Nothing from the source, and with metadata exactly what export embeds.
                        QFile file(path);
                        QVERIFY(file.open(QIODevice::ReadOnly));
                        QVERIFY(!file.readAll().contains("SECRET"));
                        const auto values = embeddedMetadata(path);
                        if (!embed) {
                            QVERIFY2(values.isEmpty(), qPrintable(QStringList(values.keys()).join(", ")));
                            continue;
                        }
                        QCOMPARE(values.value("Xmp.dc.title"), QString("lang=\"x-default\" Havn ved skumring"));
                        QCOMPARE(values.value("Xmp.dc.subject"), QString("Sea, Ærø"));
                        QCOMPARE(values.value("Exif.Image.Orientation"), QString("1"));
                        const auto source = readSourceMetadata(path);
                        QVERIFY(source.readOk);
                        QCOMPARE(source.capturedAt, QString("2024-06-15T14:30:45"));
                        QVERIFY(source.gpsLatitude && std::abs(*source.gpsLatitude - 55.68) < 1e-6);
                    }
        // The check refuses a file that doesn't hold what was asked, and a lower quality is smaller.
        for (const QString suffix : {"avif", "jxl"}) {
            QFile bare(dir.filePath("p0-q95-m0." + suffix));
            QVERIFY(bare.open(QIODevice::ReadOnly));
            QVERIFY(!checkExportMetadata(bare.readAll(), metadata).ok);
        }
        QVERIFY(!checkExportMetadata(QByteArray("not an image"), metadata).ok);
        for (const QString suffix : {"avif", "jxl"}) {
            ExportOptions small;
            small.quality = 30;
            QCOMPARE(writeExport(rendered, dir.filePath("small." + suffix), false, std::nullopt, small),
                     ExportResult::Written);
            QVERIFY(QFileInfo(dir.filePath("small." + suffix)).size() <
                    QFileInfo(dir.filePath("p0-q95-m0." + suffix)).size());
        }
        // Metadata is only for the formats whose encoder writes it.
        for (const QString suffix : {"jpg", "png", "tif"})
            QVERIFY(encodePhotoBytes(rendered, "x." + suffix, 90, ExportProfile::SRgb, {QByteArray("Exif"), {}}).isEmpty());
        // Nothing existing is replaced.
        QCOMPARE(writeExport(rendered, dir.filePath("p0-q95-m0.avif"), false, std::nullopt, ExportOptions{}),
                 ExportResult::WriteFailed);

        // An opaque photo, rendered as ARGB32 like every export, stores no alpha channel, and odd widths
        // (padded rows) and a single pixel come back exactly in lossless JPEG XL.
        for (const QSize size : {QSize(333, 7), QSize(1, 1)}) {
            QImage opaque(size, QImage::Format_ARGB32);
            for (int y = 0; y < size.height(); ++y)
                for (int x = 0; x < size.width(); ++x)
                    opaque.setPixel(x, y, qRgb((x * 7) % 256, (y * 40) % 256, (x + y) % 256));
            opaque.setColorSpace(QColorSpace::SRgb);
            ExportOptions exact;
            exact.quality = 100;
            const QString jxl = dir.filePath(QString("opaque-%1.jxl").arg(size.width()));
            const QString avif = dir.filePath(QString("opaque-%1.avif").arg(size.width()));
            QCOMPARE(writeExport(opaque, jxl, false, std::nullopt, exact), ExportResult::Written);
            QCOMPARE(writeExport(opaque, avif, false, std::nullopt, exact), ExportResult::Written);
            const ModernRead readJxl = readJxlWithLibjxl(jxl), readAvif = readAvifWithLibavif(avif);
            QVERIFY(readJxl.ok && readAvif.ok);
            QVERIFY(!readJxl.alpha && !readAvif.alpha);
            QCOMPARE(readAvif.pixels.size(), size);
            int differing = 0;
            for (int y = 0; y < size.height(); ++y)
                for (int x = 0; x < size.width(); ++x) {
                    const QColor got = readJxl.pixels.pixelColor(x, y);
                    differing += qRgb(got.red(), got.green(), got.blue()) != (opaque.pixel(x, y) | 0xff000000u);
                }
            QCOMPARE(differing, 0);
        }
        // AVIF holds at most 32768 pixels a side, so a wider export fails as too large, writes nothing,
        // and the same image fits once the long edge limits it; JPEG XL has no such limit.
        const QImage wide(32769, 2, QImage::Format_RGB32);
        QVERIFY(!fitsExportFormat(wide.size(), "x.avif") && fitsExportFormat(wide.size(), "x.jxl"));
        QVERIFY(fitsExportFormat(QSize(32768, 2), "x.avif"));
        QVERIFY(!fitsExportFormat(QSize(16385, 16384), "x.avif"));
        QCOMPARE(writeExport(wide, dir.filePath("wide.avif"), false, std::nullopt, ExportOptions{}),
                 ExportResult::TooLarge);
        QVERIFY(!QFileInfo::exists(dir.filePath("wide.avif")));
        QVERIFY(encodePhotoBytes(wide, "x.avif").isEmpty());
        ExportOptions limited;
        limited.longEdge = 32768;
        QCOMPARE(writeExport(wide, dir.filePath("wide.avif"), false, std::nullopt, limited), ExportResult::Written);
        // The desktop export reports it as its own status.
        QImage wideSource(32769, 2, QImage::Format_RGB32);
        wideSource.fill(Qt::gray);
        QVERIFY(wideSource.save(dir.filePath("wide.png")));
        Backend backend;
        backend.importPhotos({QUrl::fromLocalFile(dir.filePath("wide.png"))});
        QTRY_VERIFY(backend.sourceReady() && !backend.busy());
        QSignalSpy status(&backend, &Backend::statusChanged);
        backend.exportPhoto(QUrl::fromLocalFile(dir.filePath("desktop-wide.avif")), false, false, 95, 0);
        QTRY_VERIFY(!backend.busy() && !status.isEmpty());
        QCOMPARE(status.last().first().toInt(), 17);
        QVERIFY(!QFileInfo::exists(dir.filePath("desktop-wide.avif")));
    }

    // Issue #15 acceptance: only the chosen fields paste onto two photos of different sizes and crops, each
    // keeps its own crop when Crop isn't chosen, Undo paste reverts the batch as one operation (skipping
    // a photo edited since), each photo's own undo steps over it, and the pasted edits are saved.
    void pastesChosenSettingsOntoMarkedPhotos() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QStringList paths{dir.filePath("source.png"), dir.filePath("wide.png"), dir.filePath("tall.png")};
        const QList<QSize> sizes{QSize(400, 200), QSize(600, 300), QSize(300, 500)};
        for (int i = 0; i < 3; ++i) {
            QImage image(sizes[i], QImage::Format_RGB32);
            image.fill(QColor(90 + 30 * i, 120, 150));
            QVERIFY(image.save(paths[i]));
        }
        const QString catalog = dir.filePath("catalog.sqlite3");
        const auto value = [](Backend &backend, Adjustments::Control control) {
            return backend.values().at(control).toInt();
        };
        const auto selectPath = [](Backend &backend, const QString &path) {
            const int row = backend.photoModel()->rowForPath(path);
            if (row < 0)
                return false;
            backend.select(row);
            return true;
        };
        const auto set = [](Backend &backend, Adjustments::Control control, int to) {
            backend.adjust(control, to);
            backend.finishAdjustment();
        };
        const QRectF wideCrop(0.1, 0.2, 0.5, 0.6), tallCrop(0.3, 0.1, 0.4, 0.3);
        {
            Backend backend;
            backend.openCatalog(catalog, {QUrl::fromLocalFile(paths[0]), QUrl::fromLocalFile(paths[1]),
                                          QUrl::fromLocalFile(paths[2])});
            QTRY_VERIFY(backend.photoModel()->rowCount() == 3 && !backend.busy());
            // The targets' own edits: a crop and a saturation each.
            QVERIFY(selectPath(backend, paths[1]));
            QTRY_VERIFY(backend.sourceReady());
            backend.applyCrop(wideCrop);
            set(backend, Adjustments::Saturation, 25);
            QVERIFY(selectPath(backend, paths[2]));
            QTRY_VERIFY(backend.sourceReady());
            backend.applyCrop(tallCrop);
            set(backend, Adjustments::Saturation, -10);
            set(backend, Adjustments::Grain, 12);
            // The source: tone, a grade, color, effects, and a crop of its own.
            QVERIFY(selectPath(backend, paths[0]));
            QTRY_VERIFY(backend.sourceReady());
            QVERIFY(!backend.hasCopiedSettings());
            QCOMPARE(backend.pasteSettings({photoKey(backend.photoModel(), paths[1])}, {"tone"}), -1);  // Nothing copied yet.
            set(backend, Adjustments::Exposure, 70);
            set(backend, Adjustments::Shadows, 30);
            set(backend, Adjustments::ShadowHue, 210);
            set(backend, Adjustments::ShadowSaturation, 50);
            set(backend, Adjustments::Saturation, 60);
            set(backend, Adjustments::Grain, 40);
            backend.applyCrop(QRectF(0.25, 0.25, 0.5, 0.5));
            QVERIFY(backend.copySettings());
            QVERIFY(backend.hasCopiedSettings());

            QCOMPARE(backend.pasteSettings({photoKey(backend.photoModel(), paths[1]), photoKey(backend.photoModel(), paths[2]), photoKey(backend.photoModel(), paths[1])}, {"tone", "colorGrading"}), 2);
            QCOMPARE(backend.pastedCount(), 2);
            for (const int i : {1, 2}) {
                QVERIFY(selectPath(backend, paths[i]));
                QTRY_VERIFY(backend.sourceReady());
                QCOMPARE(value(backend, Adjustments::Exposure), 70);
                QCOMPARE(value(backend, Adjustments::Shadows), 30);
                QCOMPARE(value(backend, Adjustments::ShadowHue), 210);
                QCOMPARE(value(backend, Adjustments::ShadowSaturation), 50);
                QCOMPARE(value(backend, Adjustments::Saturation), i == 1 ? 25 : -10);
                QCOMPARE(value(backend, Adjustments::Grain), i == 1 ? 0 : 12);
                const QRectF own = i == 1 ? wideCrop : tallCrop;
                QVERIFY2(qAbs(backend.cropRect().x() - own.x()) < 0.01 && qAbs(backend.cropRect().width() - own.width()) < 0.01 &&
                         qAbs(backend.cropRect().y() - own.y()) < 0.01 && qAbs(backend.cropRect().height() - own.height()) < 0.01,
                         qPrintable(QString("photo %1 lost its crop").arg(i)));
            }
            // The tall photo is edited after the paste: Undo paste reverts the wide one and keeps the tall.
            set(backend, Adjustments::Contrast, 15);
            const auto undone = backend.undoPaste();
            QCOMPARE(undone.value("reverted").toInt(), 1);
            QCOMPARE(undone.value("skipped").toInt(), 1);
            QCOMPARE(backend.pastedCount(), 0);
            QCOMPARE(value(backend, Adjustments::Exposure), 70);
            QCOMPARE(value(backend, Adjustments::Contrast), 15);
            QVERIFY(selectPath(backend, paths[1]));
            QTRY_VERIFY(backend.sourceReady());
            QCOMPARE(value(backend, Adjustments::Exposure), 0);
            QCOMPARE(value(backend, Adjustments::Saturation), 25);

            // The open photo is a target too, and its own undo steps over the paste; the crop pastes as
            // fractions when chosen.
            QCOMPARE(backend.pasteToCurrent({"tone", "crop"}), 1);
            QCOMPARE(value(backend, Adjustments::Exposure), 70);
            QVERIFY(qAbs(backend.cropRect().x() - 0.25) < 0.01 && qAbs(backend.cropRect().width() - 0.5) < 0.01);
            backend.undo();
            QCOMPARE(value(backend, Adjustments::Exposure), 0);
            QVERIFY(qAbs(backend.cropRect().x() - wideCrop.x()) < 0.01);
            backend.redo();
            QCOMPARE(value(backend, Adjustments::Exposure), 70);
            // Undo paste finds the photo as the paste left it again, so reverts it.
            QCOMPARE(backend.undoPaste().value("reverted").toInt(), 1);
            QCOMPARE(value(backend, Adjustments::Exposure), 0);
            // A last paste onto a photo that isn't open, to be found saved.
            QTRY_VERIFY(!backend.catalogSaving());
            QCOMPARE(backend.pasteSettings({photoKey(backend.photoModel(), paths[1])}, {"effects"}), 1);
            // Saved now, not only when something else saves or the session closes.
            QVERIFY(backend.catalogSaving());
            const auto savedRecipe = [&] {
                QString recipe;
                {
                    auto database = QSqlDatabase::addDatabase("QSQLITE", "paste-test");
                    database.setDatabaseName(catalog);
                    if (database.open()) {
                        QSqlQuery query(database);
                        query.prepare("SELECT recipe FROM photos WHERE path = ?");
                        query.addBindValue(paths[1]);
                        if (query.exec() && query.next())
                            recipe = query.value(0).toString();
                    }
                }
                QSqlDatabase::removeDatabase("paste-test");
                return recipe;
            };
            QTRY_VERIFY2(savedRecipe().contains("\"grain\":40"), qPrintable(savedRecipe()));
            QTRY_VERIFY(!backend.catalogSaving());
        }
        Backend reopened;
        reopened.openCatalog(catalog, {});
        QTRY_VERIFY(reopened.photoModel()->rowCount() == 3 && !reopened.busy());
        QVERIFY(selectPath(reopened, paths[1]));
        QTRY_VERIFY(reopened.sourceReady());
        QCOMPARE(value(reopened, Adjustments::Grain), 40);
        QCOMPARE(value(reopened, Adjustments::Exposure), 0);
        QCOMPARE(value(reopened, Adjustments::Saturation), 25);
        QVERIFY(selectPath(reopened, paths[2]));
        QTRY_VERIFY(reopened.sourceReady());
        QCOMPARE(value(reopened, Adjustments::Exposure), 70);
        QCOMPARE(value(reopened, Adjustments::Contrast), 15);
        // Nothing of the last session's paste is left to undo.
        QCOMPARE(reopened.pastedCount(), 0);
    }

    // Issue #22's acceptance in the editor: a mask added, moved by its handle, and given a local
    // exposure; undo, redo, and reset; the preview, 1:1 view, and export agree; the photo turned,
    // flipped, straightened, and cropped keeps the mask and its handle on the landmark it was put on,
    // also after the catalog is reopened; paste carries masks and presets don't.
    void masksEditAlignAndReopen() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        // A ramp with a red landmark at a quarter of each side.
        QImage source(480, 320, QImage::Format_RGB32);
        for (int y = 0; y < source.height(); ++y)
            for (int x = 0; x < source.width(); ++x) {
                const int tone = 70 + 60 * x / source.width() + 30 * y / source.height();
                source.setPixel(x, y, qRgb(tone, tone, tone));
            }
        for (int y = 72; y < 88; ++y)
            for (int x = 112; x < 128; ++x)
                source.setPixel(x, y, qRgb(230, 20, 20));
        const QString input = dir.filePath("masked.png"), other = dir.filePath("other.png");
        QVERIFY(source.save(input));
        QVERIFY(source.mirrored(true, false).save(other));
        const QString catalog = dir.filePath("catalog.sqlite3");
        const auto near = [](const QVariant &point, QPointF expected, double tolerance) {
            const QPointF p = point.toPointF();
            return std::hypot(p.x() - expected.x(), p.y() - expected.y()) < tolerance;
        };
        // The red landmark's center in an image, as fractions of it.
        const auto landmark = [](const QImage &image) {
            const QImage rgb = image.convertToFormat(QImage::Format_RGB32);
            double sx = 0, sy = 0, n = 0;
            for (int y = 0; y < rgb.height(); ++y)
                for (int x = 0; x < rgb.width(); ++x) {
                    const QRgb p = rgb.pixel(x, y);
                    if (qRed(p) > 150 && qGreen(p) < 90) {
                        sx += x + 0.5;
                        sy += y + 0.5;
                        ++n;
                    }
                }
            return n ? QPointF(sx / n / rgb.width(), sy / n / rgb.height()) : QPointF(-1, -1);
        };
        {
            Backend backend;
            backend.openCatalog(catalog, {QUrl::fromLocalFile(input), QUrl::fromLocalFile(other)});
            QTRY_VERIFY(backend.photoModel()->rowCount() == 2 && !backend.busy());
            backend.select(backend.photoModel()->rowForPath(input));
            QTRY_VERIFY(backend.sourceReady());
            const QImage unedited = backend.preview();
            QVERIFY(backend.masks().isEmpty() && !backend.masksUnknown());
            QCOMPARE(backend.addMask(1), 0);
            QCOMPARE(backend.masks().size(), 1);
            QCOMPARE(backend.masks()[0].toMap().value("name").toString(), QString("Radial 1"));
            QCOMPARE(backend.masks()[0].toMap().value("kind").toString(), QString("radial"));
            // Placed in the middle of the photo as shown.
            auto shape = backend.maskShape(0);
            QVERIFY(near(shape.value("handles").toList()[0], {0.5, 0.5}, 1e-4));
            QVERIFY(near(shape.value("handles").toList()[1], {0.75, 0.5}, 1e-3));
            QCOMPARE(shape.value("outlines").toList().size(), 2);
            QCOMPARE(backend.historySteps().size(), 2);
            // A drag of the center onto the landmark is one step.
            for (const double t : {0.4, 0.3, 0.25})
                QVERIFY(backend.moveMaskHandle(0, 0, t, t));
            backend.finishAdjustment();
            QCOMPARE(backend.historySteps().size(), 3);
            QVERIFY(near(backend.maskShape(0).value("handles").toList()[0], {0.25, 0.25}, 1e-4));
            QVERIFY(near(backend.maskShape(0).value("handles").toList()[0], landmark(unedited), 0.01));
            // Its radius, shortened by its handle, and a local exposure dragged: one step each.
            QVERIFY(backend.moveMaskHandle(0, 1, 0.35, 0.25));
            backend.finishAdjustment();
            for (const int v : {10, 30, 50})
                QVERIFY(backend.setMaskLocal(0, Adjustments::Mask::LocalExposure, v));
            backend.finishAdjustment();
            QCOMPARE(backend.historySteps().size(), 5);
            QCOMPARE(backend.masks()[0].toMap().value("local").toList()[0].toInt(), 50);
            QVERIFY(!backend.setMaskLocal(0, Adjustments::Mask::LocalExposure, 101));
            QVERIFY(!backend.setMaskLocal(1, Adjustments::Mask::LocalExposure, 10));
            QVERIFY(!backend.moveMaskHandle(0, 3, 0.5, 0.5));
            QVERIFY(backend.renameMask(0, "  Landmark "));
            QCOMPARE(backend.masks()[0].toMap().value("name").toString(), QString("Landmark"));
            QVERIFY(!backend.renameMask(0, "   "));
            QCOMPARE(backend.historySteps().size(), 6);
            QCOMPARE(backend.historySteps().last().toMap().value("groups").toStringList(), QStringList{"Masks"});
            // The preview changed around the landmark only.
            QVERIFY(backend.preview() != unedited);
            QCOMPARE(qGreen(backend.preview().pixel(backend.preview().width() - 2, backend.preview().height() - 2)),
                     qGreen(unedited.pixel(unedited.width() - 2, unedited.height() - 2)));
            // Undo, redo, and reset.
            backend.undo();
            QCOMPARE(backend.masks()[0].toMap().value("name").toString(), QString("Radial 1"));
            backend.redo();
            QCOMPARE(backend.masks()[0].toMap().value("name").toString(), QString("Landmark"));
            QVERIFY(backend.setMaskInvert(0, true));
            QVERIFY(backend.masks()[0].toMap().value("invert").toBool());
            backend.undo();
            QVERIFY(backend.resetMask(0));
            QCOMPARE(backend.masks()[0].toMap().value("local").toList()[0].toInt(), 0);
            QCOMPARE(backend.preview(), unedited);
            backend.undo();
            QCOMPARE(backend.masks()[0].toMap().value("local").toList()[0].toInt(), 50);
            backend.reset();
            QVERIFY(backend.masks().isEmpty());
            backend.undo();
            QCOMPARE(backend.masks().size(), 1);
            // A second mask, and removing it.
            QCOMPARE(backend.addMask(0), 1);
            QCOMPARE(backend.masks()[1].toMap().value("name").toString(), QString("Linear 1"));
            QVERIFY(backend.removeMask(1));
            QCOMPARE(backend.masks().size(), 1);
            QVERIFY(!backend.removeMask(1));

            // Turned, flipped, straightened, and cropped: the handle and the overlay stay on the
            // landmark, wherever it is shown.
            backend.rotate(true);
            backend.applyCropGeometry(QRectF(0.05, 0.05, 0.85, 0.9), 0, 0,
                                      {{"straighten", 60}, {"flipHorizontal", true}, {"vertical", 15}});
            QTRY_VERIFY(!backend.busy());
            const QPointF shown = landmark(backend.preview());
            QVERIFY(shown.x() > 0);
            QVERIFY2(near(backend.maskShape(0).value("handles").toList()[0], shown, 0.02),
                     qPrintable(QString("%1,%2 not %3,%4")
                                    .arg(backend.maskShape(0).value("handles").toList()[0].toPointF().x())
                                    .arg(backend.maskShape(0).value("handles").toList()[0].toPointF().y())
                                    .arg(shown.x()).arg(shown.y())));
            const QImage overlay = backend.maskOverlay(0);
            QCOMPARE(overlay.size(), backend.preview().size());
            QCOMPARE(qAlpha(overlay.pixel(overlay.width() - 2, overlay.height() - 2)), 0);
            {
                // The overlay is turned and cropped as the outlines are, which map the mask's points
                // another way: half way through the fade (between the outer and inner outlines) the
                // overlay's weight crosses one half within 2 px, all round the mask.
                const auto shape = backend.maskShape(0);
                const auto outer = shape.value("outlines").toList()[0].toList();
                const auto inner = shape.value("outlines").toList()[1].toList();
                QCOMPARE(outer.size(), inner.size());
                const QSizeF size = overlay.size();
                const auto alphaAt = [&](QPointF p) {
                    const int x = int(std::floor(p.x())), y = int(std::floor(p.y()));
                    return overlay.rect().contains(x, y) ? qAlpha(overlay.pixel(x, y)) : -1;
                };
                int checked = 0;
                for (int i = 0; i < outer.size(); ++i) {
                    const QPointF a = outer[i].toPointF(), b = inner[i].toPointF();
                    const QPointF mid((a.x() + b.x()) / 2 * size.width(), (a.y() + b.y()) / 2 * size.height());
                    QPointF out(a.x() * size.width() - b.x() * size.width(), a.y() * size.height() - b.y() * size.height());
                    const double length = std::hypot(out.x(), out.y());
                    if (length < 4 || !QRectF(QPointF(8, 8), size - QSizeF(16, 16)).contains(mid))
                        continue;
                    out /= length;
                    // Where along the line through mid, outward, the weight drops below a half.
                    double crossing = 99;
                    for (double t = -6; t <= 6; t += 0.25) {
                        const int alpha = alphaAt(mid + out * t);
                        if (alpha >= 0 && alpha < 64) {
                            crossing = t;
                            break;
                        }
                    }
                    QVERIFY2(std::abs(crossing) <= 2, qPrintable(QString("point %1: crossing at %2 px").arg(i).arg(crossing)));
                    ++checked;
                }
                QVERIFY2(checked > 20, qPrintable(QString::number(checked)));
                // And the full-weight core sits round the landmark, which the render moved.
                double sx = 0, sy = 0, n = 0;
                for (int y = 0; y < overlay.height(); ++y)
                    for (int x = 0; x < overlay.width(); ++x)
                        if (qAlpha(overlay.pixel(x, y)) >= 126)
                            sx += x + 0.5, sy += y + 0.5, ++n;
                QVERIFY(n > 0);
                QVERIFY2(std::hypot(sx / n - shown.x() * size.width(), sy / n - shown.y() * size.height()) < 2,
                         qPrintable(QString("core %1,%2 landmark %3,%4").arg(sx / n).arg(sy / n)
                                        .arg(shown.x() * size.width()).arg(shown.y() * size.height())));
            }
            // Moving the handle on the turned photo still lands where it is put.
            QVERIFY(backend.moveMaskHandle(0, 0, shown.x(), shown.y()));
            backend.finishAdjustment();
            QVERIFY(near(backend.maskShape(0).value("handles").toList()[0], shown, 1e-4));

            // The 1:1 view and export develop what the preview shows.
            backend.setDetailZoom(true, false);
            QTRY_VERIFY(backend.detailReady());
            const auto output = dir.filePath("masked-export.png");
            backend.exportPhoto(QUrl::fromLocalFile(output));
            QTRY_VERIFY(!backend.busy());
            const QImage exported = QImage(output).convertToFormat(QImage::Format_RGB888);
            QCOMPARE(exported, backend.detailImage().convertToFormat(QImage::Format_RGB888));
            QVERIFY(near(landmark(exported), shown, 0.02));

            // Paste: the Masks group carries them; presets leave them out.
            QVERIFY(backend.copySettings());
            QCOMPARE(backend.pasteSettings({photoKey(backend.photoModel(), other)}, {"tone"}), 0);
            QCOMPARE(backend.pasteSettings({photoKey(backend.photoModel(), other)}, {"masks"}), 1);
            QVERIFY(makeEditPreset("Toned", {"tone"}, QSize(480, 320), Adjustments{}));
            QVERIFY(!makeEditPreset("Masked", {"tone", "masks"}, QSize(480, 320), Adjustments{}));
            QTRY_VERIFY(!backend.catalogSaving());
        }
        // Reopened: the mask, its handle, and the edited region are where they were.
        {
            Backend reopened;
            reopened.openCatalog(catalog, {});
            QTRY_VERIFY(reopened.photoModel()->rowCount() == 2 && !reopened.busy());
            reopened.select(reopened.photoModel()->rowForPath(input));
            QTRY_VERIFY(reopened.sourceReady());
            QCOMPARE(reopened.masks().size(), 1);
            QCOMPARE(reopened.masks()[0].toMap().value("name").toString(), QString("Landmark"));
            const QPointF shown = landmark(reopened.preview());
            QVERIFY(near(reopened.maskShape(0).value("handles").toList()[0], shown, 0.02));
            reopened.select(reopened.photoModel()->rowForPath(other));
            QTRY_VERIFY(reopened.sourceReady());
            QCOMPARE(reopened.masks().size(), 1);
            QTRY_VERIFY(!reopened.catalogSaving());
        }
        // Masks from a newer Photo Lab read as none, and the photo says so.
        {
            auto database = QSqlDatabase::addDatabase("QSQLITE", "masks-test");
            database.setDatabaseName(catalog);
            QVERIFY(database.open());
            QSqlQuery query(database);
            QVERIFY(query.exec("UPDATE photos SET recipe = '{\"rotation\":0,\"masks\":{\"version\":3,\"list\":[]}}' "
                               "WHERE copy_of IS NULL"));
            query.finish();
            database.close();
        }
        QSqlDatabase::removeDatabase("masks-test");
        Backend newer;
        newer.openCatalog(catalog, {});
        QTRY_VERIFY(newer.photoModel()->rowCount() == 2 && !newer.busy());
        newer.select(newer.photoModel()->rowForPath(input));
        QTRY_VERIFY(newer.sourceReady());
        QVERIFY(newer.masks().isEmpty() && newer.masksUnknown());
    }

    // Heal and clone spots (issue #24): placing one takes the dust out with a source found nearby;
    // moving its source or target, and its other settings, are undo steps; it follows the photo
    // through turns, flips, straighten, perspective, and crop, into the export and back on reopening.
    void spotsHealEditAndFollowThePhoto() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        // A grainy ramp with a dark speck of dust at a quarter of each side.
        QImage source(480, 320, QImage::Format_RGB32);
        for (int y = 0; y < source.height(); ++y)
            for (int x = 0; x < source.width(); ++x) {
                const int tone = 80 + 60 * x / source.width() + 30 * y / source.height() + int((x * 7 + y * 13) % 9) - 4;
                const bool dust = std::hypot(x + 0.5 - 120, y + 0.5 - 80) < 5;
                source.setPixel(x, y, dust ? qRgb(10, 10, 10) : qRgb(tone, tone, tone));
            }
        const QString input = dir.filePath("dusty.png"), other = dir.filePath("other.png");
        QVERIFY(source.save(input));
        QVERIFY(source.mirrored(true, false).save(other));
        const QString catalog = dir.filePath("catalog.sqlite3");
        const auto near = [](const QVariant &point, QPointF expected, double tolerance) {
            const QPointF p = point.toPointF();
            return std::hypot(p.x() - expected.x(), p.y() - expected.y()) < tolerance;
        };
        // The dust's center in an image, as fractions of it; (-1, -1) when there is none.
        const auto dust = [](const QImage &image) {
            const QImage rgb = image.convertToFormat(QImage::Format_RGB32);
            double sx = 0, sy = 0, n = 0;
            for (int y = 0; y < rgb.height(); ++y)
                for (int x = 0; x < rgb.width(); ++x)
                    if (qRed(rgb.pixel(x, y)) < 45)
                        sx += x + 0.5, sy += y + 0.5, ++n;
            return n ? QPointF(sx / n / rgb.width(), sy / n / rgb.height()) : QPointF(-1, -1);
        };
        const double size = 0.03;
        {
            Backend backend;
            backend.openCatalog(catalog, {QUrl::fromLocalFile(input), QUrl::fromLocalFile(other)});
            QTRY_VERIFY(backend.photoModel()->rowCount() == 2 && !backend.busy());
            backend.select(backend.photoModel()->rowForPath(input));
            QTRY_VERIFY(backend.sourceReady());
            const QImage unedited = backend.preview();
            QVERIFY(near(dust(unedited), {0.25, 0.25}, 0.01));
            QVERIFY(backend.spots().isEmpty() && !backend.retouchUnknown());
            QCOMPARE(backend.addSpot(0.25, 0.25, size, 0), 0);
            QCOMPARE(backend.spots().size(), 1);
            const auto spot = backend.spots()[0].toMap();
            QCOMPARE(spot.value("type").toString(), QString("heal"));
            QCOMPARE(spot.value("size").toDouble(), size);
            QCOMPARE(spot.value("feather").toInt(), 50);
            QCOMPARE(spot.value("opacity").toInt(), 100);
            QCOMPARE(backend.historySteps().size(), 2);
            QCOMPARE(backend.historySteps().last().toMap().value("groups").toStringList(), QStringList{"Retouch"});
            // The dust is gone; the source is beside it, at least the spot's width away, on the same
            // part of the ramp (within a few of its levels).
            QCOMPARE(dust(backend.preview()), QPointF(-1, -1));
            auto shape = backend.spotShapes()[0].toMap();
            QVERIFY(near(shape.value("target"), {0.25, 0.25}, 1e-4));
            const QPointF found = shape.value("source").toPointF();
            const double radius = size * 0.5 * std::hypot(480.0, 320.0);
            const double apart = std::hypot((found.x() - 0.25) * 480, (found.y() - 0.25) * 320);
            QVERIFY2(apart >= 2 * radius && apart < 12 * radius, qPrintable(QString::number(apart)));
            QVERIFY(shape.value("outline").toList().size() == 33 && shape.value("sourceOutline").toList().size() == 33);
            // The healed spot matches its surroundings.
            const QImage healed = backend.preview();
            const auto meanAround = [](const QImage &image, QPoint at, double from, double to) {
                double sum = 0, n = 0;
                for (int y = at.y() - int(to) - 1; y <= at.y() + int(to) + 1; ++y)
                    for (int x = at.x() - int(to) - 1; x <= at.x() + int(to) + 1; ++x) {
                        const double d = std::hypot(x + 0.5 - at.x(), y + 0.5 - at.y());
                        if (d >= from && d < to)
                            sum += qRed(image.pixel(x, y)), ++n;
                    }
                return sum / n;
            };
            const QPoint at(healed.width() / 4, healed.height() / 4);
            QVERIFY2(std::abs(meanAround(healed, at, 0, 5) - meanAround(healed, at, 10, 14)) < 4,
                     qPrintable(QString("%1 %2").arg(meanAround(healed, at, 0, 5)).arg(meanAround(healed, at, 10, 14))));
            // Away from the spot, nothing changed.
            QCOMPARE(healed.pixel(healed.width() - 3, healed.height() - 3), unedited.pixel(unedited.width() - 3, unedited.height() - 3));

            // A drag of the source is one step; undo and redo put it back and forth.
            for (const double t : {0.5, 0.55, 0.6})
                QVERIFY(backend.moveSpot(0, true, t, 0.6));
            backend.finishAdjustment();
            QCOMPARE(backend.historySteps().size(), 3);
            QVERIFY(near(backend.spotShapes()[0].toMap().value("source"), {0.6, 0.6}, 1e-4));
            const QImage moved = backend.preview();
            QVERIFY(moved != healed);
            backend.undo();
            QVERIFY(near(backend.spotShapes()[0].toMap().value("source"), found, 1e-6));
            QCOMPARE(backend.preview(), healed);
            backend.redo();
            QVERIFY(near(backend.spotShapes()[0].toMap().value("source"), {0.6, 0.6}, 1e-4));
            QCOMPARE(backend.preview(), moved);
            backend.undo();
            // Size, feather, and opacity drags, and the type: one step each; bad values refused.
            for (const double v : {0.02, 0.025, 0.035})
                QVERIFY(backend.setSpotSize(0, v));
            backend.finishAdjustment();
            for (const int v : {10, 20, 30})
                QVERIFY(backend.setSpotFeather(0, v));
            backend.finishAdjustment();
            for (const int v : {90, 60})
                QVERIFY(backend.setSpotOpacity(0, v));
            backend.finishAdjustment();
            QVERIFY(backend.setSpotType(0, 1));
            QCOMPARE(backend.historySteps().size(), 6);
            QCOMPARE(backend.spots()[0].toMap(),
                     (QVariantMap{{"type", "clone"}, {"size", 0.035}, {"feather", 30}, {"opacity", 60}}));
            QVERIFY(!backend.setSpotSize(0, Adjustments::Spot::MaxSize * 1.01));
            QVERIFY(!backend.setSpotSize(0, 0));
            QVERIFY(!backend.setSpotFeather(0, 101));
            QVERIFY(!backend.setSpotOpacity(0, -1));
            QVERIFY(!backend.setSpotType(0, 2));
            QVERIFY(!backend.setSpotType(1, 0));
            QVERIFY(!backend.moveSpot(1, false, 0.5, 0.5));
            QCOMPARE(backend.addSpot(0.5, 0.5, 0.2, 0), -1);
            QCOMPARE(backend.addSpot(0.5, 0.5, size, 4), -1);
            QCOMPARE(backend.historySteps().size(), 6);
            for (int i = 0; i < 4; ++i)
                backend.undo();
            QCOMPARE(backend.preview(), healed);
            // A second spot, and deleting it.
            QCOMPARE(backend.addSpot(0.7, 0.7, size, 1), 1);
            QCOMPARE(backend.spots()[1].toMap().value("type").toString(), QString("clone"));
            QVERIFY(backend.removeSpot(1));
            QVERIFY(!backend.removeSpot(1));
            QCOMPARE(backend.spots().size(), 1);
            QCOMPARE(backend.preview(), healed);
            // Reset takes them; undo brings them back.
            backend.reset();
            QVERIFY(backend.spots().isEmpty());
            backend.undo();
            QCOMPARE(backend.spots().size(), 1);

            // Turned, flipped, straightened, tilted, and cropped: the spot stays on the dust,
            // wherever it is shown, and a target moved there lands where it is put.
            backend.rotate(true);
            backend.applyCropGeometry(QRectF(0.05, 0.05, 0.85, 0.9), 0, 0,
                                      {{"straighten", 60}, {"flipHorizontal", true}, {"vertical", 15}});
            QTRY_VERIFY(!backend.busy());
            QCOMPARE(dust(backend.preview()), QPointF(-1, -1));
            QVERIFY(backend.setSpotOpacity(0, 0));
            backend.finishAdjustment();
            const QPointF shown = dust(backend.preview());
            QVERIFY(shown.x() > 0);
            QVERIFY2(near(backend.spotShapes()[0].toMap().value("target"), shown, 0.02),
                     qPrintable(QString("%1,%2 not %3,%4")
                                    .arg(backend.spotShapes()[0].toMap().value("target").toPointF().x())
                                    .arg(backend.spotShapes()[0].toMap().value("target").toPointF().y())
                                    .arg(shown.x()).arg(shown.y())));
            backend.undo();
            QCOMPARE(dust(backend.preview()), QPointF(-1, -1));
            QVERIFY(backend.moveSpot(0, false, shown.x() + 0.1, shown.y()));
            backend.finishAdjustment();
            QVERIFY(near(backend.spotShapes()[0].toMap().value("target"), {shown.x() + 0.1, shown.y()}, 1e-3));
            QVERIFY(near(dust(backend.preview()), shown, 0.02));
            QVERIFY(backend.moveSpot(0, false, shown.x(), shown.y()));
            backend.finishAdjustment();
            QCOMPARE(dust(backend.preview()), QPointF(-1, -1));

            // The 1:1 view and the export develop what the preview shows.
            backend.setDetailZoom(true, false);
            QTRY_VERIFY(backend.detailReady());
            const auto output = dir.filePath("healed-export.png");
            backend.exportPhoto(QUrl::fromLocalFile(output));
            QTRY_VERIFY(!backend.busy());
            const QImage exported = QImage(output).convertToFormat(QImage::Format_RGB888);
            QCOMPARE(exported, backend.detailImage().convertToFormat(QImage::Format_RGB888));
            QCOMPARE(dust(exported), QPointF(-1, -1));

            // Paste: the Retouch group carries them; presets leave them out.
            QVERIFY(backend.copySettings());
            QCOMPARE(backend.pasteSettings({photoKey(backend.photoModel(), other)}, {"tone"}), 0);
            QCOMPARE(backend.pasteSettings({photoKey(backend.photoModel(), other)}, {"retouch"}), 1);
            QCOMPARE(backend.lastPasteRetouchSkipped(), 0);
            QVERIFY(!makeEditPreset("Healed", {"tone", "retouch"}, QSize(480, 320), Adjustments{}));
            QTRY_VERIFY(!backend.catalogSaving());
        }
        // Reopened: the spot is where it was, and the dust stays gone.
        {
            Backend reopened;
            reopened.openCatalog(catalog, {});
            QTRY_VERIFY(reopened.photoModel()->rowCount() == 2 && !reopened.busy());
            reopened.select(reopened.photoModel()->rowForPath(input));
            QTRY_VERIFY(reopened.sourceReady());
            QCOMPARE(reopened.spots().size(), 1);
            QCOMPARE(dust(reopened.preview()), QPointF(-1, -1));
            reopened.select(reopened.photoModel()->rowForPath(other));
            QTRY_VERIFY(reopened.sourceReady());
            QCOMPARE(reopened.spots().size(), 1);
            QTRY_VERIFY(!reopened.catalogSaving());
        }
        // At 500 spots, the most a photo keeps, another is refused with status 32.
        {
            QStringList many;
            for (int i = 0; i < Adjustments::MaxSpots; ++i)
                many << R"({"type":"clone","target":[0.9,0.9],"source":[0.8,0.9],"size":0.01,"feather":50,"opacity":100})";
            auto database = QSqlDatabase::addDatabase("QSQLITE", "spots-test");
            database.setDatabaseName(catalog);
            QVERIFY(database.open());
            QSqlQuery query(database);
            QVERIFY(query.exec(QString(R"(UPDATE photos SET recipe = '{"rotation":0,"retouch":{"version":1,"spots":[%1]}}')")
                                   .arg(many.join(','))));
            query.finish();
            database.close();
        }
        QSqlDatabase::removeDatabase("spots-test");
        Backend full;
        full.openCatalog(catalog, {});
        QTRY_VERIFY(full.photoModel()->rowCount() == 2 && !full.busy());
        full.select(full.photoModel()->rowForPath(input));
        QTRY_VERIFY(full.sourceReady());
        QCOMPARE(full.spots().size(), Adjustments::MaxSpots);
        QSignalSpy status(&full, &Backend::statusChanged);
        QCOMPARE(full.addSpot(0.25, 0.25, size, 0), -1);
        QCOMPARE(status.size(), 1);
        QCOMPARE(status.last().first().toInt(), 32);
        QCOMPARE(full.spots().size(), Adjustments::MaxSpots);
        QVERIFY(full.removeSpot(0));
        QCOMPARE(full.addSpot(0.25, 0.25, size, 0), Adjustments::MaxSpots - 1);
        QTRY_VERIFY(!full.catalogSaving());
    }

    void eyeSpotsEditAndFollowThePhoto() {
        // Issue #24, slice 3: a red eye and a pet eye placed on the photo neutralize their pupils, have
        // no source, take their own settings, each change one step; the correction follows the photo
        // turned, reopened, and exported.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QImage source(600, 400, QImage::Format_RGB32);
        source.fill(qRgb(200, 150, 120));
        const auto drawEye = [&](QPointF center, QRgb pupil) {
            for (int y = 0; y < 400; ++y)
                for (int x = 0; x < 600; ++x) {
                    const double d = std::hypot(x + 0.5 - center.x(), y + 0.5 - center.y());
                    if (d < 8)
                        source.setPixel(x, y, pupil);
                    else if (d < 16)
                        source.setPixel(x, y, qRgb(110, 70, 40));
                }
        };
        drawEye({150, 100}, qRgb(210, 40, 45));
        drawEye({450, 300}, qRgb(60, 220, 120));
        const QString input = dir.filePath("eyes.png"), catalog = dir.filePath("catalog.sqlite3");
        QVERIFY(source.save(input));
        // The color at a point of an image, as fractions.
        const auto at = [](const QImage &image, QPointF p) {
            return image.pixel(std::clamp(int(p.x() * image.width()), 0, image.width() - 1),
                               std::clamp(int(p.y() * image.height()), 0, image.height() - 1));
        };
        const auto neutral = [](QRgb c, int tolerance = 3) {
            return std::abs(qRed(c) - qGreen(c)) <= tolerance && std::abs(qRed(c) - qBlue(c)) <= tolerance;
        };
        const double size = 22 / (0.5 * std::hypot(600.0, 400.0));
        {
            Backend backend;
            backend.openCatalog(catalog, {QUrl::fromLocalFile(input)});
            QTRY_VERIFY(backend.photoModel()->rowCount() == 1 && !backend.busy());
            backend.select(0);
            QTRY_VERIFY(backend.sourceReady());
            QVERIFY(!neutral(at(backend.preview(), {0.25, 0.25})));
            QCOMPARE(backend.addSpot(0.25, 0.25, size, 2, 50, 100, 85, 50), 0);
            QCOMPARE(backend.addSpot(0.75, 0.75, size, 3, 50, 100, 50, 50, false), 1);
            QCOMPARE(backend.historySteps().size(), 3);
            QCOMPARE(backend.spots()[0].toMap(),
                     (QVariantMap{{"type", "redeye"}, {"size", backend.spots()[0].toMap().value("size")}, {"pupil", 85}, {"darken", 50}}));
            QCOMPARE(backend.spots()[1].toMap().value("type").toString(), QString("peteye"));
            QCOMPARE(backend.spots()[1].toMap().value("catchlight").toBool(), false);
            const auto shape = backend.spotShapes()[0].toMap();
            QCOMPARE(shape.value("type").toString(), QString("redeye"));
            QVERIFY(!shape.contains("source") && !shape.contains("sourceOutline"));
            QCOMPARE(shape.value("pupilOutline").toList().size(), 33);
            QCOMPARE(backend.spotShapes()[1].toMap().value("type").toString(), QString("peteye"));
            // The pupils: neutral and dark; the skin around them as it was.
            QVERIFY(neutral(at(backend.preview(), {0.25, 0.25})));
            QVERIFY(qRed(at(backend.preview(), {0.25, 0.25})) < 40);
            QVERIFY(neutral(at(backend.preview(), {0.75, 0.75})));
            QVERIFY(qGreen(at(backend.preview(), {0.75, 0.75})) < 45);
            QCOMPARE(at(backend.preview(), {0.25, 0.32}), at(backend.preview(), {0.5, 0.5}));
            // Their own settings: one step a drag; none of heal's, and no source.
            QVERIFY(!backend.moveSpot(0, true, 0.3, 0.3));
            QVERIFY(!backend.setSpotFeather(0, 10));
            QVERIFY(!backend.setSpotOpacity(1, 10));
            QVERIFY(!backend.setSpotCatchlight(0, true));
            QVERIFY(!backend.setSpotDarken(1, 10));
            QVERIFY(!backend.setSpotPupil(0, Adjustments::Spot::MinPupil - 1));
            QVERIFY(!backend.setSpotDarken(0, 101));
            QVERIFY(!backend.setSpotType(0, 0));
            QVERIFY(!backend.setSpotType(1, 1));
            QCOMPARE(backend.addSpot(0.5, 0.5, size, 2, 50, 100, 5), -1);
            QCOMPARE(backend.historySteps().size(), 3);
            for (const int v : {70, 60})
                QVERIFY(backend.setSpotPupil(0, v));
            backend.finishAdjustment();
            for (const int v : {60, 90})
                QVERIFY(backend.setSpotDarken(0, v));
            backend.finishAdjustment();
            QVERIFY(backend.setSpotCatchlight(1, true));
            QCOMPARE(backend.historySteps().size(), 6);
            QCOMPARE(backend.spots()[0].toMap().value("pupil").toInt(), 60);
            QCOMPARE(backend.spots()[0].toMap().value("darken").toInt(), 90);
            QVERIFY(backend.setSpotType(1, 2));
            QCOMPARE(backend.spots()[1].toMap().value("type").toString(), QString("redeye"));
            backend.undo();
            QCOMPARE(backend.spots()[1].toMap().value("type").toString(), QString("peteye"));
            QCOMPARE(backend.spots()[1].toMap().value("catchlight").toBool(), true);
            // Moving the eye's circle carries the correction.
            QVERIFY(backend.moveSpot(0, false, 0.5, 0.5));
            backend.finishAdjustment();
            QVERIFY(!neutral(at(backend.preview(), {0.25, 0.25})));
            backend.undo();
            QVERIFY(neutral(at(backend.preview(), {0.25, 0.25})));
            // Turned: the circles and the correction follow.
            backend.rotate(true);
            QTRY_VERIFY(!backend.busy());
            const QPointF turned = backend.spotShapes()[0].toMap().value("target").toPointF();
            QVERIFY2(std::hypot(turned.x() - 0.75, turned.y() - 0.25) < 0.01, qPrintable(QString("%1,%2").arg(turned.x()).arg(turned.y())));
            QVERIFY(neutral(at(backend.preview(), turned)));
            QVERIFY(qRed(at(backend.preview(), turned)) < 40);
            const QString output = dir.filePath("export.png");
            backend.exportPhoto(QUrl::fromLocalFile(output));
            QTRY_VERIFY(!backend.busy());
            const QImage exported(output);
            QCOMPARE(exported.size(), QSize(400, 600));
            QVERIFY(neutral(at(exported, turned)) && qRed(at(exported, turned)) < 40);
            QVERIFY(!neutral(at(exported, {0.5, 0.5}), 20));
            QTRY_VERIFY(!backend.catalogSaving());
        }
        // Reopened: the same spots and the same correction.
        Backend reopened;
        reopened.openCatalog(catalog, {});
        QTRY_VERIFY(reopened.photoModel()->rowCount() == 1 && !reopened.busy());
        reopened.select(0);
        QTRY_VERIFY(reopened.sourceReady());
        QCOMPARE(reopened.spots().size(), 2);
        QCOMPARE(reopened.spots()[0].toMap().value("darken").toInt(), 90);
        QCOMPARE(reopened.spots()[1].toMap().value("catchlight").toBool(), true);
        const QPointF turned = reopened.spotShapes()[0].toMap().value("target").toPointF();
        QVERIFY(neutral(at(reopened.preview(), turned)) && qRed(at(reopened.preview(), turned)) < 40);
    }

    void catchlightTurnsWithThePhotoInPreviewAndExport() {
        // PR #218 re-review: a pet eye's catchlight is fixed to the photo, up and to the left of the
        // pupil as captured. Turned or flipped, the preview (whose base develops without the geometry)
        // and the export show it where the turn or flip takes that place, alike.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QImage source(600, 400, QImage::Format_RGB32);
        source.fill(qRgb(200, 150, 120));
        const QPointF pupil(240, 160);
        for (int y = 0; y < 400; ++y)
            for (int x = 0; x < 600; ++x)
                if (std::hypot(x + 0.5 - pupil.x(), y + 0.5 - pupil.y()) < 14)
                    source.setPixel(x, y, qRgb(60, 220, 120));
        const QString input = dir.filePath("pet.png");
        QVERIFY(source.save(input));
        // The middle of the bright pixels near a point given as fractions, as fractions.
        const auto catchlight = [](const QImage &image, QPointF near) {
            QPointF sum;
            int count = 0;
            const QPointF at(near.x() * image.width(), near.y() * image.height());
            for (int y = int(at.y()) - 20; y <= int(at.y()) + 20; ++y)
                for (int x = int(at.x()) - 20; x <= int(at.x()) + 20; ++x)
                    if (x >= 0 && y >= 0 && x < image.width() && y < image.height() &&
                        std::hypot(x + 0.5 - at.x(), y + 0.5 - at.y()) < 14 && qGreen(image.pixel(x, y)) > 200) {
                        sum += QPointF(x + 0.5, y + 0.5);
                        ++count;
                    }
            return count ? QPointF(sum.x() / count / image.width(), sum.y() / count / image.height()) : QPointF(-1, -1);
        };
        Backend backend;
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(input)});
        QTRY_VERIFY(backend.photoModel()->rowCount() == 1 && !backend.busy());
        backend.select(0);
        QTRY_VERIFY(backend.sourceReady());
        const double size = 30 / (0.5 * std::hypot(600.0, 400.0));
        QCOMPARE(backend.addSpot(0.4, 0.4, size, 3, 50, 100, 60, 50, true), 0);
        // Up and to the left in the photo as captured: 0.35 of the 18-pixel pupil both ways.
        const QPointF captured = pupil + QPointF(-0.35, -0.35) * 18;
        struct Step { QString what; int rotation; bool flipH; };
        int exports = 0;
        for (const Step &step : {Step{"none", 0, false}, Step{"flipped", 0, true}, Step{"flipped and turned", 1, true},
                                 Step{"turned", 1, false}}) {
            if (step.what == "flipped")
                backend.applyCropGeometry(QRectF(0, 0, 1, 1), 0, 0, {{"flipHorizontal", true}});
            if (step.what == "flipped and turned")
                backend.rotate(true);
            if (step.what == "turned")
                backend.applyCropGeometry(QRectF(0, 0, 1, 1), 0, 0, {});
            QTRY_VERIFY(!backend.busy());
            // The edits' own geometry: a quarter turn of a flipped photo swaps its flips.
            Adjustments geometry;
            geometry.rotation = step.rotation;
            geometry.flipHorizontal = backend.flipHorizontal();
            geometry.flipVertical = backend.flipVertical();
            QCOMPARE(geometry.flipHorizontal || geometry.flipVertical, step.flipH);
            const QSizeF shownSize = step.rotation % 2 ? QSizeF(400, 600) : QSizeF(600, 400);
            const QPointF expectedPixels = masks::orientTransform(QSizeF(600, 400), geometry).map(captured);
            const QPointF expected(expectedPixels.x() / shownSize.width(), expectedPixels.y() / shownSize.height());
            const QPointF middle = backend.spotShapes()[0].toMap().value("target").toPointF();
            const QPointF inPreview = catchlight(backend.preview(), middle);
            const QString output = dir.filePath(QString("export%1.png").arg(exports++));
            backend.exportPhoto(QUrl::fromLocalFile(output));
            QTRY_VERIFY(!backend.busy());
            const QImage exported(output);
            QCOMPARE(QSizeF(exported.size()), shownSize);
            const QPointF inExport = catchlight(exported, middle);
            const auto near = [](QPointF a, QPointF b) { return std::hypot(a.x() - b.x(), a.y() - b.y()) < 0.004; };
            QVERIFY2(near(inPreview, expected) && near(inExport, expected),
                     qPrintable(QString("%1: preview %2,%3, export %4,%5, expected %6,%7")
                                    .arg(step.what).arg(inPreview.x()).arg(inPreview.y()).arg(inExport.x())
                                    .arg(inExport.y()).arg(expected.x()).arg(expected.y())));
        }
        QTRY_VERIFY(!backend.catalogSaving());
    }

    void picksAndTheSourceSearchSeeSpotsRight() {
        // Issue #24 review: the white balance and color pickers read the photo as it shows, healed,
        // on a turned photo too; and the search for a new spot's source looks at the photo without
        // the spots it has, so an earlier spot doesn't steer it.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        // A gray ramp with grain and a red speck at a quarter of each side.
        QImage source(480, 320, QImage::Format_RGB32);
        for (int y = 0; y < source.height(); ++y)
            for (int x = 0; x < source.width(); ++x) {
                const int tone = 70 + 110 * x / source.width() + int((x * 7 + y * 13) % 9) - 4;
                const bool speck = std::hypot(x + 0.5 - 120, y + 0.5 - 80) < 5;
                source.setPixel(x, y, speck ? qRgb(220, 30, 30) : qRgb(tone, tone, tone));
            }
        const QString input = dir.filePath("speck.png");
        QVERIFY(source.save(input));
        // The red speck's center, as fractions of the image; (-1, -1) when there is none.
        const auto speck = [](const QImage &image) {
            const QImage rgb = image.convertToFormat(QImage::Format_RGB32);
            double sx = 0, sy = 0, n = 0;
            for (int y = 0; y < rgb.height(); ++y)
                for (int x = 0; x < rgb.width(); ++x)
                    if (qRed(rgb.pixel(x, y)) - qGreen(rgb.pixel(x, y)) > 60)
                        sx += x + 0.5, sy += y + 0.5, ++n;
            return n ? QPointF(sx / n / rgb.width(), sy / n / rgb.height()) : QPointF(-1, -1);
        };
        Backend backend;
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(input)});
        QTRY_VERIFY(backend.photoModel()->rowCount() == 1 && !backend.busy());
        backend.select(0);
        QTRY_VERIFY(backend.sourceReady());
        backend.rotate(true);
        QTRY_VERIFY(!backend.busy());
        const QPointF at = speck(backend.preview());
        QVERIFY(at.x() > 0);
        const int steps = int(backend.historySteps().size());
        // Unhealed, the speck is a color, and white balance moves to neutralize it.
        QCOMPARE(backend.sampleColor(at.x(), at.y()), int(EditSession::ColorPick::Added));
        backend.undo();
        QCOMPARE(backend.sampleWhiteBalance(at.x(), at.y()), int(EditSession::NeutralPick::Balanced));
        QCOMPARE(int(backend.historySteps().size()), steps + 1);
        backend.undo();
        // Healed, the pick reads the gray there, as the preview shows it.
        QCOMPARE(backend.addSpot(at.x(), at.y(), 0.03, 0), 0);
        QCOMPARE(speck(backend.preview()), QPointF(-1, -1));
        QCOMPARE(int(backend.historySteps().size()), steps + 1);
        QCOMPARE(backend.sampleColor(at.x(), at.y()), int(EditSession::ColorPick::TooGray));
        QCOMPARE(backend.sampleWhiteBalance(at.x(), at.y()), int(EditSession::NeutralPick::Balanced));
        QCOMPARE(int(backend.historySteps().size()), steps + 1);
        backend.undo();

        // A spot's source found alone, then with a large clone over the same place first: the same.
        const QPointF target(0.7, 0.5);
        QCOMPARE(backend.addSpot(target.x(), target.y(), 0.03, 0), 0);
        const QPointF alone = backend.spotShapes()[0].toMap().value("source").toPointF();
        backend.undo();
        QCOMPARE(backend.addSpot(target.x(), target.y(), 0.08, 1), 0);
        // Turned clockwise, the ramp runs down the shown photo: the clone brings a much darker part.
        QVERIFY(backend.moveSpot(0, true, 0.5, 0.1));
        backend.finishAdjustment();
        QCOMPARE(backend.addSpot(target.x(), target.y(), 0.03, 0), 1);
        const QPointF after = backend.spotShapes()[1].toMap().value("source").toPointF();
        QVERIFY2(std::hypot(after.x() - alone.x(), after.y() - alone.y()) < 1e-9,
                 qPrintable(QString("%1,%2 not %3,%4").arg(after.x()).arg(after.y()).arg(alone.x()).arg(alone.y())));
    }

    void spotViewIsDisplayOnlyAndSeesTheHealedPhoto() {
        // Issue #24, slice 2: Visualize spots is the spot view of the preview as shown, or of the 1:1
        // image, at the threshold asked for; asking for it changes neither the edit, the history, the
        // preview, nor the export; a healed speck is gone from it. At 1:1 an edit keeps the last image
        // shown until its own is ready, and another photo or mode doesn't.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QImage source(960, 640, QImage::Format_RGB32);
        for (int y = 0; y < source.height(); ++y)
            for (int x = 0; x < source.width(); ++x) {
                const int tone = 70 + 110 * x / source.width() + int((x * 7 + y * 13) % 5) - 2;
                const bool speck = std::hypot(x + 0.5 - 240, y + 0.5 - 160) < 5;
                source.setPixel(x, y, speck ? qRgb(15, 15, 15) : qRgb(tone, tone, tone));
            }
        const QString input = dir.filePath("speck.png"), other = dir.filePath("other.png");
        QVERIFY(source.save(input));
        QVERIFY(source.mirrored(true, false).save(other));
        Backend backend;
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(input), QUrl::fromLocalFile(other)});
        QTRY_VERIFY(backend.photoModel()->rowCount() == 2 && !backend.busy());
        backend.select(backend.photoModel()->rowForPath(input));
        QTRY_VERIFY(backend.sourceReady());
        // Over the speck, as fractions of the shown photo: the view's brightest gray.
        const auto brightest = [](const QImage &view, QPointF at) {
            int most = 0;
            const QPoint c(int(at.x() * view.width()), int(at.y() * view.height()));
            for (int y = c.y() - 8; y <= c.y() + 8; ++y)
                for (int x = c.x() - 8; x <= c.x() + 8; ++x)
                    most = std::max(most, qRed(view.pixel(x, y)));
            return most;
        };
        const auto exported = [&](const QString &name) {
            const QString path = dir.filePath(name);
            backend.exportPhoto(QUrl::fromLocalFile(path));
            [&] { QTRY_VERIFY(!backend.busy()); }();
            return QImage(path).convertToFormat(QImage::Format_RGB32);
        };
        // An effect after the crop: the view is of the photo as shown, with it.
        backend.adjust(Adjustments::Vignette, -60);
        backend.finishAdjustment();
        const QImage before = exported("before.png");
        const int steps = int(backend.historySteps().size());
        const int revision = backend.revision();
        const QImage preview = backend.preview();
        for (const int threshold : {0, 50, 100}) {
            const QImage view = backend.spotView(threshold);
            QCOMPARE(view, spotview::visualize(preview, threshold));
            QVERIFY(brightest(view, {0.25, 0.25}) > 230);
        }
        QCOMPARE(backend.spotView(50), backend.spotView(50));
        QCOMPARE(int(backend.historySteps().size()), steps);
        QCOMPARE(backend.revision(), revision);
        QCOMPARE(backend.preview(), preview);
        QCOMPARE(exported("after.png"), before);

        // Healed, the speck is gone from the view.
        QCOMPARE(backend.addSpot(0.25, 0.25, 0.02, 0), 0);
        QVERIFY2(brightest(backend.spotView(50), {0.25, 0.25}) < 180,
                 qPrintable(QString::number(brightest(backend.spotView(50), {0.25, 0.25}))));
        QCOMPARE(backend.spotView(50), spotview::visualize(backend.preview(), 50));

        // At 1:1, of the full-size image.
        backend.setDetailZoom(true, false);
        QTRY_VERIFY(backend.detailReady());
        QCOMPARE(backend.detailSpotView(30), spotview::visualize(backend.detailImage(), 30));
        QVERIFY(brightest(backend.detailSpotView(30), {0.25, 0.25}) < 180);
        // An edit keeps the image shown, then shows its own.
        const QImage healedDetail = backend.detailImage();
        const int shown = backend.detailRevision();
        QVERIFY(backend.setSpotOpacity(0, 0));
        backend.finishAdjustment();
        QVERIFY(backend.detailReady());
        QCOMPARE(backend.detailRevision(), shown);
        QCOMPARE(backend.detailImage(), healedDetail);
        QTRY_VERIFY(backend.detailRevision() > shown);
        QVERIFY(backend.detailImage() != healedDetail);
        QVERIFY(brightest(backend.detailSpotView(30), {0.25, 0.25}) > 230);
        QCOMPARE(int(backend.historySteps().size()), steps + 2);
        // Another mode or photo shows nothing until its image is ready.
        backend.setDetailZoom(true, true);
        QVERIFY(!backend.detailReady());
        QTRY_VERIFY(backend.detailReady());
        backend.setDetailZoom(true, false);
        QTRY_VERIFY(backend.detailReady());
        backend.select(backend.photoModel()->rowForPath(other));
        QVERIFY(!backend.detailReady());
        QTRY_VERIFY(backend.sourceReady() && backend.detailReady());
        QTRY_VERIFY(!backend.catalogSaving());
    }

    void detailKeepsAnImageOnlyForItsFrame() {
        // PR #217 review: at 1:1 an edit keeps the last image shown while the next develops only when
        // it keeps the photo's frame. A turn, the crop and straighten, their undo, the lens
        // distortion, a paste of the rotation, or a snapshot clears it at once, so nothing can be
        // placed on an image of another frame; so do a flip, a perspective, and the lens profile's
        // removal. The 1:1 spot view follows its threshold, and is let go when not shown.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QImage source(960, 640, QImage::Format_RGB32);
        for (int y = 0; y < source.height(); ++y)
            for (int x = 0; x < source.width(); ++x)
                // A checkered corner, with edges between the thresholds below.
                source.setPixel(x, y, x < 200 && y < 200 && (x / 4 + y / 4) % 2 ? qRgb(90, 110, 150)
                                                                                  : qRgb(60 + x / 8, 80 + y / 8, 120));
        const QString input = dir.filePath("a.png"), other = dir.filePath("b.png");
        QVERIFY(source.save(input));
        QVERIFY(source.mirrored(true, false).save(other));
        const QString catalog = dir.filePath("catalog.sqlite3");
        {
            Backend importer;
            importer.openCatalog(catalog, {QUrl::fromLocalFile(input), QUrl::fromLocalFile(other)});
            QTRY_VERIFY(importer.photoModel()->rowCount() == 2 && !importer.busy());
            QTRY_VERIFY(!importer.catalogSaving());
        }
        {
            // The photo with a lens profile of explicit coefficients, so no Lensfun match is needed.
            Adjustments profiled;
            profiled.lensProfile = {"Canon", "Canon EF-S 18-55mm f/3.5-5.6 IS STM", 1.611, 1.613, 18.3, 0,
                                    {"rectilinear", 1.5, "poly3", {-0.08}, "", {}, "", {}}};
            QVERIFY(profiled.lensProfile.valid());
            auto database = QSqlDatabase::addDatabase("QSQLITE", "detail-frame");
            database.setDatabaseName(catalog);
            QVERIFY(database.open());
            QSqlQuery query(database);
            QVERIFY(query.exec(QString("UPDATE photos SET recipe = '%1' WHERE path = '%2'").arg(catalogRecipe(profiled), input)));
            query.finish();
            database.close();
        }
        QSqlDatabase::removeDatabase("detail-frame");
        Backend backend;
        backend.openCatalog(catalog, {});
        QTRY_VERIFY(backend.photoModel()->rowCount() == 2 && !backend.busy());
        backend.select(backend.photoModel()->rowForPath(other));
        QTRY_VERIFY(backend.sourceReady());
        backend.rotate(true);
        backend.rotate(true);
        QVERIFY(backend.copySettings());
        backend.select(backend.photoModel()->rowForPath(input));
        QTRY_VERIFY(backend.sourceReady());
        const QString key = backend.photoKey();
        backend.setDetailZoom(true, false);
        QTRY_VERIFY(backend.detailReady() && !backend.detailDeveloping());
        QCOMPARE(backend.detailImage().size(), QSize(960, 640));
        // A tone change keeps the image, developing the next.
        backend.adjust(Adjustments::Exposure, 30);
        backend.finishAdjustment();
        QVERIFY(backend.detailReady() && backend.detailDeveloping());
        QTRY_VERIFY(!backend.detailDeveloping());
        QVERIFY(backend.detailReady());
        // Each change of frame clears it until its own image is ready.
        const auto cleared = [&](const QString &what, QSize size) {
            QVERIFY2(!backend.detailReady() && !backend.detailDeveloping(), qPrintable(what));
            [&] { QTRY_VERIFY(backend.detailReady() && !backend.detailDeveloping()); }();
            // An empty size: any, as a perspective crops in.
            QVERIFY2(size.isEmpty() || backend.detailImage().size() == size, qPrintable(what));
        };
        backend.rotate(true);
        cleared("turn", {640, 960});
        // Turned, a tone change keeps it again.
        backend.adjust(Adjustments::Exposure, 20);
        backend.finishAdjustment();
        QVERIFY(backend.detailReady() && backend.detailDeveloping());
        QTRY_VERIFY(!backend.detailDeveloping());
        QCOMPARE(backend.saveSnapshot("turned"), QString("saved"));
        backend.applyCropGeometry(QRectF(0.1, 0.1, 0.8, 0.8), 0, 0, {{"straighten", 40}});
        QVERIFY(!backend.detailReady());
        QTRY_VERIFY(backend.detailReady());
        const QSize cropped = backend.detailImage().size();
        QVERIFY(cropped.width() < 640);
        backend.undo();
        cleared("undo of the crop and straighten", {640, 960});
        backend.redo();
        cleared("redo", cropped);
        // The crop alone, the same straighten.
        backend.applyCropGeometry(QRectF(0.2, 0.2, 0.6, 0.6), 0, 0, {{"straighten", 40}});
        QVERIFY(!backend.detailReady());
        QTRY_VERIFY(backend.detailReady());
        QVERIFY(backend.detailImage().size() != cropped);
        QVERIFY(backend.restoreSnapshot(0));
        cleared("snapshot", {640, 960});
        backend.adjust(Adjustments::LensDistortion, 40);
        backend.finishAdjustment();
        cleared("lens distortion", {640, 960});
        QCOMPARE(backend.pasteSettings({key}, {"rotation"}), 1);
        // The other photo's half turn.
        cleared("pasted rotation", {960, 640});
        // The 1:1 spot view follows the threshold and the image.
        const QImage detail = backend.detailImage();
        QCOMPARE(backend.detailSpotView(30), spotview::visualize(detail, 30));
        QCOMPARE(backend.detailSpotView(80), spotview::visualize(detail, 80));
        QVERIFY(spotview::visualize(detail, 30) != spotview::visualize(detail, 80));
        QVERIFY(!backend.spotView(50).isNull());
        QVERIFY(backend.spotViewsHeld());
        backend.releaseSpotViews();
        QVERIFY(!backend.spotViewsHeld());
        QCOMPARE(backend.detailSpotView(80), spotview::visualize(detail, 80));
        backend.applyCropGeometry(QRectF(0, 0, 1, 1), 0, 0, {{"flipHorizontal", true}});
        cleared("flip", {960, 640});
        backend.applyCropGeometry(QRectF(0, 0, 1, 1), 0, 0, {{"flipHorizontal", true}, {"flipVertical", true}});
        cleared("vertical flip", {960, 640});
        // A crop well inside, so the perspectives below keep it: only they change.
        backend.applyCropGeometry(QRectF(0.3, 0.3, 0.4, 0.4), 0, 0, {{"flipHorizontal", true}, {"flipVertical", true}});
        cleared("crop", {});
        const QSize inside = backend.detailImage().size();
        backend.applyCropGeometry(QRectF(0.3, 0.3, 0.4, 0.4), 0, 0, {{"flipHorizontal", true}, {"flipVertical", true}, {"vertical", 20}});
        cleared("vertical perspective", {});
        backend.applyCropGeometry(QRectF(0.3, 0.3, 0.4, 0.4), 0, 0,
                                  {{"flipHorizontal", true}, {"flipVertical", true}, {"vertical", 20}, {"horizontal", 20}});
        cleared("horizontal perspective", {});
        QCOMPARE(backend.detailImage().size(), inside);
        QVERIFY(backend.removeLensProfile());
        cleared("lens profile", {});
        QTRY_VERIFY(!backend.catalogSaving());
    }

    // Spots from a newer Photo Lab (a newer version or spot type) are kept as they came through every
    // save, can't be edited or added beside, aren't pasted, and refuse every export: single, DNG, and
    // batch. A photo with spots can't be exported as a DNG of its RAW.
    void newerSpotsAreKeptAndRefuseExport() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString raw = dir.filePath("camera.dng"), png = dir.filePath("photo.png"), other = dir.filePath("other.png");
        QVERIFY(writeSyntheticDng(raw));
        QImage image(64, 48, QImage::Format_RGB32);
        image.fill(qRgb(90, 100, 110));
        QVERIFY(image.save(png));
        image.fill(qRgb(110, 100, 90));
        QVERIFY(image.save(other));
        const QString catalog = dir.filePath("catalog.sqlite3");
        {
            Backend backend;
            backend.openCatalog(catalog, {QUrl::fromLocalFile(raw), QUrl::fromLocalFile(png), QUrl::fromLocalFile(other)});
            QTRY_VERIFY(backend.photoModel()->rowCount() == 3 && !backend.busy());
            // The RAW with a spot of this build's: no DNG.
            backend.select(backend.photoModel()->rowForPath(raw));
            QTRY_VERIFY(backend.sourceReady() && !backend.busy());
            QCOMPARE(backend.addSpot(0.3, 0.3, 0.05, 0), 0);
            QSignalSpy status(&backend, &Backend::statusChanged);
            backend.exportPhoto(QUrl::fromLocalFile(dir.filePath("spotted.dng")), false);
            QTRY_VERIFY(!backend.busy() && !status.isEmpty());
            QCOMPARE(status.last().first().toInt(), 30);
            QVERIFY(!QFileInfo::exists(dir.filePath("spotted.dng")));
            backend.select(backend.photoModel()->rowForPath(other));
            QTRY_VERIFY(backend.sourceReady());
            QCOMPARE(backend.addSpot(0.5, 0.5, 0.05, 1), 0);
            QTRY_VERIFY(!backend.catalogSaving());
        }
        Adjustments spotted;
        spotted.spots = {Adjustments::Spot{}};
        QCOMPARE(int(writeRawDngExport(raw, dir.filePath("direct.dng"), spotted, QSize(64, 48), false, std::nullopt,
                                       nullptr, nullptr)),
                 int(ExportResult::DngRetouched));
        QVERIFY(encodeRawDng(raw, spotted, QSize(64, 48)).status != RawDngStatus::Written);
        // Lens blur (issue #25) likewise, at any Amount above 0.
        Adjustments blurred;
        blurred.lensBlur.map = QImage(8, 6, QImage::Format_Grayscale8);
        blurred.lensBlur.map.fill(0);
        blurred.lensBlur.model = "test";
        blurred.lensBlur.modelSha256 = QString(64, 'a');
        QCOMPARE(int(writeRawDngExport(raw, dir.filePath("blurred.dng"), blurred, QSize(64, 48), false, std::nullopt,
                                       nullptr, nullptr)),
                 int(ExportResult::DngBlurred));
        QVERIFY(encodeRawDng(raw, blurred, QSize(64, 48)).status != RawDngStatus::Written);
        QVERIFY(!QFileInfo::exists(dir.filePath("blurred.dng")));
        // With its brushes (slice 2) too.
        Adjustments::Mask::Stroke stroke;
        stroke.points = {{0.5, 0.5}};
        blurred.lensBlur.focusBrush.strokes = {stroke};
        QVERIFY(blurred.lensBlur.valid());
        QCOMPARE(int(writeRawDngExport(raw, dir.filePath("brushed.dng"), blurred, QSize(64, 48), false, std::nullopt,
                                       nullptr, nullptr)),
                 int(ExportResult::DngBlurred));
        QVERIFY(encodeRawDng(raw, blurred, QSize(64, 48)).status != RawDngStatus::Written);
        const auto sql = [&](const QString &statement) {
            QStringList rows;
            {
                auto database = QSqlDatabase::addDatabase("QSQLITE", "newer-spots");
                database.setDatabaseName(catalog);
                if (!database.open())
                    return QStringList{"not opened"};
                QSqlQuery query(database);
                if (!query.exec(statement))
                    rows << "failed: " + query.lastError().text();
                while (query.next())
                    rows << query.value(0).toString();
                query.finish();
                database.close();
            }
            QSqlDatabase::removeDatabase("newer-spots");
            return rows;
        };
        const QString newer = R"({"version":2,"spots":[{"type":"heal","future":true}]})";
        QVERIFY(sql(QString("UPDATE photos SET recipe = '{\"rotation\":0,\"retouch\":%1}' WHERE path != '%2'")
                        .arg(newer, other)).isEmpty());
        const auto kept = [](const QStringList &recipes) {
            return !recipes.isEmpty() && std::all_of(recipes.cbegin(), recipes.cend(), [](const QString &recipe) {
                return recipe.contains(R"("retouch":{"spots":[{"future":true,"type":"heal"}],"version":2})");
            });
        };
        const QString id = QString("(SELECT id FROM photos WHERE path = '%1')").arg(png);
        {
            Backend backend;
            CatalogTestPicker picker;
            backend.setPicker(&picker);
            backend.openCatalog(catalog, {});
            QTRY_VERIFY(backend.photoModel()->rowCount() == 3 && !backend.busy());
            const int row = backend.photoModel()->rowForPath(png);
            backend.select(row);
            QTRY_VERIFY(backend.sourceReady());
            QVERIFY(backend.spots().isEmpty() && backend.retouchUnknown());
            QVERIFY(!backend.masksUnknown());
            // Editing them, or adding beside them, is refused.
            QCOMPARE(backend.addSpot(0.5, 0.5, 0.05, 0), -1);
            QVERIFY(!backend.removeSpot(0));
            QVERIFY(backend.spots().isEmpty() && backend.retouchUnknown());
            // A global edit, undo, redo, a snapshot, and reset keep them.
            backend.adjust(Adjustments::Exposure, 50);
            backend.finishAdjustment();
            backend.undo();
            backend.redo();
            QVERIFY(backend.retouchUnknown());
            QVERIFY(!backend.saveSnapshot("Kept").isEmpty());
            backend.reset();
            QVERIFY(backend.retouchUnknown());
            QCOMPARE(backend.values()[Adjustments::Exposure].toInt(), 0);
            backend.undo();
            // Paste: not copied onto another photo, nor replaced by another's.
            const QString otherKey = photoKey(backend.photoModel(), other), ownKey = photoKey(backend.photoModel(), png);
            QVERIFY(backend.copySettings());
            QCOMPARE(backend.pasteSettings({otherKey}, {"retouch"}), 0);
            QCOMPARE(backend.lastPasteRetouchSkipped(), 1);
            QCOMPARE(backend.pasteSettings({otherKey}, {"tone", "retouch"}), 1);
            QCOMPARE(backend.lastPasteRetouchSkipped(), 1);
            backend.select(backend.photoModel()->rowForPath(other));
            QTRY_VERIFY(backend.sourceReady());
            QCOMPARE(backend.spots().size(), 1);
            QVERIFY(!backend.retouchUnknown());
            QVERIFY(backend.copySettings());
            QCOMPARE(backend.pasteSettings({ownKey}, {"color", "retouch"}), 0);
            QCOMPARE(backend.lastPasteRetouchSkipped(), 1);

            // Every export refuses them, writing nothing.
            QSignalSpy status(&backend, &Backend::statusChanged);
            const auto exportTo = [&](const QString &name) {
                status.clear();
                backend.exportPhoto(QUrl::fromLocalFile(dir.filePath(name)), false);
                [&] { QTRY_VERIFY(!backend.busy() && !status.isEmpty()); }();
                return status.last().first().toInt();
            };
            backend.select(row);
            QTRY_VERIFY(backend.sourceReady() && !backend.busy());
            QCOMPARE(exportTo("out.png"), 31);
            QCOMPARE(exportTo("out.jpg"), 31);
            backend.select(backend.photoModel()->rowForPath(raw));
            QTRY_VERIFY(backend.sourceReady() && !backend.busy());
            QVERIFY(backend.retouchUnknown());
            QCOMPARE(exportTo("raw.dng"), 31);
            QCOMPARE(exportTo("raw.tif"), 31);
            for (const QString name : {"out.png", "out.jpg", "raw.dng", "raw.tif"})
                QVERIFY(!QFileInfo::exists(dir.filePath(name)));
            QVERIFY(QDir(dir.path()).mkpath("batch"));
            QSignalSpy finished(&backend, &Backend::batchExportFinished);
            backend.chooseBatchExportFolder(false, false, 95, 0, "{name}", 0, {}, 0, "png", false);
            backend.exportToFolder(QUrl::fromLocalFile(dir.filePath("batch")));
            QTRY_VERIFY(!backend.busy() && !finished.isEmpty());
            QAbstractItemModel *queue = backend.batchQueue();
            QCOMPARE(queue->rowCount(), 3);
            int refused = 0;
            for (int r = 0; r < queue->rowCount(); ++r) {
                const QModelIndex index = queue->index(r, 0);
                if (index.data(BatchQueueModel::ReasonRole).toInt() == int(BatchExport::JobReason::RetouchUnknown)) {
                    QCOMPARE(index.data(BatchQueueModel::StateRole).toInt(), int(BatchExport::JobState::Failed));
                    ++refused;
                }
            }
            QCOMPARE(refused, 2);
            QCOMPARE(QDir(dir.filePath("batch")).entryList(QDir::Files).size(), 1);
            QTRY_VERIFY(!backend.catalogSaving());
        }
        QVERIFY2(kept(sql("SELECT recipe FROM photos WHERE path = '" + png + "'")),
                 qPrintable(sql("SELECT recipe FROM photos").join("\n")));
        QVERIFY(kept(sql("SELECT recipe FROM photo_history WHERE photo_id = " + id)));
        QVERIFY(kept(sql("SELECT recipe FROM snapshots WHERE photo_id = " + id)));
        Adjustments edits;
        edits.unknownRetouch = newer;
        QCOMPARE(int(writeRawDngExport(raw, dir.filePath("direct.dng"), edits, QSize(64, 48), false, std::nullopt,
                                       nullptr, nullptr)),
                 int(ExportResult::RetouchUnknown));
        QVERIFY(!QFileInfo::exists(dir.filePath("direct.dng")));
    }

    // Masks from a newer Photo Lab (review of #211) are kept as they came through every save: a rating
    // and a label, an edit, undo and redo, a snapshot saved and restored, Reset, paste of other groups,
    // and reopening. This build can't edit them, and paste neither copies them nor replaces them.
    void newerMasksAreKeptThroughEverySave() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QImage source(64, 48, QImage::Format_RGB32);
        source.fill(qRgb(90, 100, 110));
        const QString input = dir.filePath("newer.png"), other = dir.filePath("other.png");
        QVERIFY(source.save(input));
        source.fill(qRgb(110, 100, 90));
        QVERIFY(source.save(other));
        const QString catalog = dir.filePath("catalog.sqlite3");
        {
            Backend backend;
            backend.openCatalog(catalog, {QUrl::fromLocalFile(input), QUrl::fromLocalFile(other)});
            QTRY_VERIFY(backend.photoModel()->rowCount() == 2 && !backend.busy());
            backend.select(backend.photoModel()->rowForPath(other));
            QTRY_VERIFY(backend.sourceReady());
            QCOMPARE(backend.addMask(1), 0);
            QVERIFY(backend.setMaskLocal(0, 0, 40));
            backend.finishAdjustment();
            QTRY_VERIFY(!backend.catalogSaving());
        }
        const auto sql = [&](const QString &statement) {
            QStringList rows;
            {
                auto database = QSqlDatabase::addDatabase("QSQLITE", "newer-masks");
                database.setDatabaseName(catalog);
                if (!database.open())
                    return QStringList{"not opened"};
                QSqlQuery query(database);
                if (!query.exec(statement))
                    rows << "failed: " + query.lastError().text();
                while (query.next())
                    rows << query.value(0).toString();
                query.finish();
                database.close();
            }
            QSqlDatabase::removeDatabase("newer-masks");
            return rows;
        };
        const QString newer = R"({"version":3,"list":[{"id":"x","future":true}]})";
        QVERIFY(sql(QString("UPDATE photos SET recipe = '{\"rotation\":0,\"masks\":%1}' WHERE path = '%2'")
                        .arg(newer, input)).isEmpty());
        // Every recipe of the photo, and that it still holds the newer masks.
        const auto kept = [](const QStringList &recipes) {
            return !recipes.isEmpty() && std::all_of(recipes.cbegin(), recipes.cend(), [](const QString &recipe) {
                return recipe.contains(R"("masks":{"list":[{"future":true,"id":"x"}],"version":3})");
            });
        };
        const QString id = QString("(SELECT id FROM photos WHERE path = '%1')").arg(input);
        {
            Backend backend;
            backend.openCatalog(catalog, {});
            QTRY_VERIFY(backend.photoModel()->rowCount() == 2 && !backend.busy());
            const int row = backend.photoModel()->rowForPath(input);
            backend.select(row);
            QTRY_VERIFY(backend.sourceReady());
            QVERIFY(backend.masks().isEmpty() && backend.masksUnknown());
            const QImage plain = backend.preview();

            // A rating and a label save the record.
            backend.setPhotoCulling(row, 3, 0, 0);
            QTRY_VERIFY(!backend.catalogSaving());
            backend.setPhotoCulling(row, 3, 0, 2);
            QTRY_VERIFY(!backend.catalogSaving());
            QVERIFY2(kept(sql("SELECT recipe FROM photos WHERE path = '" + input + "'")),
                     qPrintable(sql("SELECT recipe FROM photos").join("\n")));

            // Editing them, or adding beside them, is refused.
            QCOMPARE(backend.addMask(0), -1);
            QVERIFY(!backend.setMaskLocal(0, 0, 10));
            QVERIFY(backend.masks().isEmpty() && backend.masksUnknown());

            // A global edit, undo, and redo keep them; they don't render.
            backend.adjust(Adjustments::Exposure, 50);
            backend.finishAdjustment();
            QVERIFY(backend.masksUnknown());
            backend.undo();
            QVERIFY(backend.masksUnknown());
            QCOMPARE(backend.preview(), plain);
            backend.redo();
            QVERIFY(backend.masksUnknown());

            // A snapshot, restored after another edit.
            QVERIFY(!backend.saveSnapshot("Kept").isEmpty());
            backend.adjust(Adjustments::Contrast, 30);
            backend.finishAdjustment();
            QVERIFY(backend.restoreSnapshot(0));
            QVERIFY(backend.masksUnknown());
            QCOMPARE(backend.values()[Adjustments::Contrast].toInt(), 0);

            // Reset takes every edit this build knows, and keeps the masks.
            backend.reset();
            QVERIFY(backend.masksUnknown());
            QCOMPARE(backend.values()[Adjustments::Exposure].toInt(), 0);
            backend.undo();
            QCOMPARE(backend.values()[Adjustments::Exposure].toInt(), 50);

            // Paste: the masks aren't copied onto another photo, which keeps its own, nor replaced by
            // another's; the other groups paste as usual.
            const QString otherKey = photoKey(backend.photoModel(), other), ownKey = photoKey(backend.photoModel(), input);
            QVERIFY(backend.copySettings());
            QCOMPARE(backend.pasteSettings({otherKey}, {"masks"}), 0);
            QCOMPARE(backend.lastPasteMasksSkipped(), 1);
            QCOMPARE(backend.pasteSettings({otherKey}, {"tone", "masks"}), 1);
            QCOMPARE(backend.lastPasteMasksSkipped(), 1);
            backend.select(backend.photoModel()->rowForPath(other));
            QTRY_VERIFY(backend.sourceReady());
            QCOMPARE(backend.masks().size(), 1);
            QVERIFY(!backend.masksUnknown());
            QCOMPARE(backend.values()[Adjustments::Exposure].toInt(), 50);
            backend.adjust(Adjustments::Saturation, 20);
            backend.finishAdjustment();
            QVERIFY(backend.copySettings());
            QCOMPARE(backend.pasteSettings({ownKey}, {"color", "masks"}), 1);
            QCOMPARE(backend.lastPasteMasksSkipped(), 1);
            backend.select(row);
            QTRY_VERIFY(backend.sourceReady());
            QVERIFY(backend.masks().isEmpty() && backend.masksUnknown());
            QCOMPARE(backend.values()[Adjustments::Saturation].toInt(), 20);
            QTRY_VERIFY(!backend.catalogSaving());
        }
        // The record, every history step, and the snapshot hold them as they came.
        QVERIFY2(kept(sql("SELECT recipe FROM photos WHERE path = '" + input + "'")),
                 qPrintable(sql("SELECT recipe FROM photos").join("\n")));
        QVERIFY2(kept(sql("SELECT recipe FROM photo_history WHERE photo_id = " + id)),
                 qPrintable(sql("SELECT recipe FROM photo_history WHERE photo_id = " + id).join("\n")));
        QVERIFY(kept(sql("SELECT recipe FROM snapshots WHERE photo_id = " + id)));
        QCOMPARE(sql("SELECT rating FROM photos WHERE path = '" + input + "'"), QStringList{"3"});
        Backend reopened;
        reopened.openCatalog(catalog, {});
        QTRY_VERIFY(reopened.photoModel()->rowCount() == 2 && !reopened.busy());
        reopened.select(reopened.photoModel()->rowForPath(input));
        QTRY_VERIFY(reopened.sourceReady());
        QVERIFY(reopened.masks().isEmpty() && reopened.masksUnknown());
        QTRY_VERIFY(!reopened.catalogSaving());
    }

    // A photo with masks from a newer Photo Lab isn't exported without them (maintainer decision,
    // December 14, 2026): single export to any format, a DNG of the RAW, and batch export refuse it
    // with the reason, writing nothing.
    void newerMasksRefuseExport() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString raw = dir.filePath("camera.dng"), png = dir.filePath("photo.png");
        QVERIFY(writeSyntheticDng(raw));
        QImage image(64, 48, QImage::Format_RGB32);
        image.fill(qRgb(90, 100, 110));
        QVERIFY(image.save(png));
        const QString catalog = dir.filePath("catalog.sqlite3");
        {
            Backend backend;
            backend.openCatalog(catalog, {QUrl::fromLocalFile(raw), QUrl::fromLocalFile(png)});
            QTRY_VERIFY(backend.photoModel()->rowCount() == 2 && !backend.busy());
            QTRY_VERIFY(!backend.catalogSaving());
        }
        {
            auto database = QSqlDatabase::addDatabase("QSQLITE", "newer-masks-export");
            database.setDatabaseName(catalog);
            QVERIFY(database.open());
            QSqlQuery query(database);
            QVERIFY(query.exec(R"(UPDATE photos SET recipe = '{"masks":{"version":3,"list":[{"id":"x"}]}}')"));
            query.finish();
            database.close();
        }
        QSqlDatabase::removeDatabase("newer-masks-export");
        Backend backend;
        CatalogTestPicker picker;
        backend.setPicker(&picker);
        backend.openCatalog(catalog, {});
        QTRY_VERIFY(backend.photoModel()->rowCount() == 2 && !backend.busy());
        QSignalSpy status(&backend, &Backend::statusChanged);
        const auto exportTo = [&](const QString &name) {
            status.clear();
            backend.exportPhoto(QUrl::fromLocalFile(dir.filePath(name)), false);
            [&] { QTRY_VERIFY(!backend.busy() && !status.isEmpty()); }();
            return status.last().first().toInt();
        };
        backend.select(backend.photoModel()->rowForPath(png));
        QTRY_VERIFY(backend.sourceReady() && !backend.busy());
        QVERIFY(backend.masksUnknown());
        QCOMPARE(exportTo("out.png"), 28);
        QCOMPARE(exportTo("out.jpg"), 28);
        QVERIFY(!QFileInfo::exists(dir.filePath("out.png")) && !QFileInfo::exists(dir.filePath("out.jpg")));
        backend.select(backend.photoModel()->rowForPath(raw));
        QTRY_VERIFY(backend.sourceReady() && !backend.busy());
        QVERIFY(backend.masksUnknown());
        QCOMPARE(exportTo("raw.dng"), 28);
        QCOMPARE(exportTo("raw.tif"), 28);
        QVERIFY(!QFileInfo::exists(dir.filePath("raw.dng")) && !QFileInfo::exists(dir.filePath("raw.tif")));

        // Batch export: each fails with its reason.
        QVERIFY(QDir(dir.path()).mkpath("batch"));
        QSignalSpy finished(&backend, &Backend::batchExportFinished);
        backend.chooseBatchExportFolder(false, false, 95, 0, "{name}", 0, {}, 0, "png", false);
        backend.exportToFolder(QUrl::fromLocalFile(dir.filePath("batch")));
        QTRY_VERIFY(!backend.busy() && !finished.isEmpty());
        QCOMPARE(finished.last().at(0).toInt(), 0);
        QCOMPARE(finished.last().at(2).toInt(), 2);
        QAbstractItemModel *queue = backend.batchQueue();
        QCOMPARE(queue->rowCount(), 2);
        for (int row = 0; row < queue->rowCount(); ++row) {
            const QModelIndex index = queue->index(row, 0);
            QCOMPARE(index.data(BatchQueueModel::StateRole).toInt(), int(BatchExport::JobState::Failed));
            QCOMPARE(index.data(BatchQueueModel::ReasonRole).toInt(), int(BatchExport::JobReason::MasksUnknown));
        }
        QVERIFY(QDir(dir.filePath("batch")).entryList(QDir::Files).isEmpty());

        // The writer refuses too, whoever calls it.
        Adjustments edits;
        edits.unknownMasks = R"({"list":[],"version":3})";
        QCOMPARE(int(writeRawDngExport(raw, dir.filePath("direct.dng"), edits, QSize(64, 48), false, std::nullopt,
                                       nullptr, nullptr)),
                 int(ExportResult::MasksUnknown));
        QVERIFY(!QFileInfo::exists(dir.filePath("direct.dng")));
        QTRY_VERIFY(!backend.catalogSaving());
    }

    // The editor's preview caches mask layers, so moving a mask doesn't develop them again; nothing
    // else does (review of #211).
    void previewCachesMaskLayers() {
        QTemporaryDir dir;
        QImage image(120, 80, QImage::Format_RGB32);
        image.fill(qRgb(90, 100, 110));
        const QString png = dir.filePath("photo.png");
        QVERIFY(image.save(png));
        Backend backend;
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(png)});
        QTRY_VERIFY(backend.sourceReady() && !backend.busy());
        masks::clearCache();
        QCOMPARE(backend.addMask(1), 0);
        QVERIFY(backend.setMaskLocal(0, 0, 40));
        backend.finishAdjustment();
        // The preview renders on a worker (issue #244).
        QTRY_VERIFY(!backend.previewRendering());
        QCOMPARE(masks::cachedLayerCount(), 1);
        QVERIFY(backend.moveMaskHandle(0, 0, 0.3, 0.4));
        backend.finishAdjustment();
        QTRY_VERIFY(!backend.previewRendering());
        QCOMPARE(masks::cachedLayerCount(), 1);
        masks::clearCache();
        QTRY_VERIFY(!backend.catalogSaving());
    }

    // Slice 2 of issue #22: brush strokes painted on the photo as shown, each one undo step, kept a
    // quarter of the brush's width apart, aligned with the photo through its turns, geometry, crop,
    // and reopening, and the points cap stopping a stroke.
    void combinedMasksEditPaintAndUndo() {
        // Issue #22 slice 4: a brush limited to a color range, on a turned photo. Painting goes to the
        // brush part, picking to the color part, handles to a radial part; each change is one undo
        // step; the preview and overlay show the combined weight; it reopens as it was left.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QImage source(480, 320, QImage::Format_RGB32);
        source.fill(qRgb(110, 110, 110));
        for (int y = 220; y < 260; ++y)
            for (int x = 66; x < 126; ++x)
                source.setPixel(x, y, qRgb(220, 30, 30));
        for (int y = 40; y < 80; ++y)
            for (int x = 330; x < 390; ++x)
                source.setPixel(x, y, qRgb(220, 30, 30));
        for (int y = 160; y < 192; ++y)
            for (int x = 330; x < 390; ++x)
                source.setPixel(x, y, qRgb(30, 50, 210));
        const QString input = dir.filePath("combined.png");
        QVERIFY(source.save(input));
        const QString catalog = dir.filePath("catalog.sqlite3");
        const auto at = [](const QImage &image, QPointF f) {
            return image.pixel(std::clamp(int(f.x() * image.width()), 0, image.width() - 1),
                               std::clamp(int(f.y() * image.height()), 0, image.height() - 1));
        };
        // Where the source's points show once turned a quarter clockwise.
        const auto shown = [&](double x, double y) { return QPointF(1 - (y + 0.5) / 320, (x + 0.5) / 480); };
        const QPointF redLow = shown(96, 240), redHigh = shown(360, 60), blue = shown(360, 176), gray = shown(120, 128);
        const auto parts = [](Backend &backend) { return backend.masks()[0].toMap().value("parts").toList(); };
        const auto partOf = [&](Backend &backend, int p) { return parts(backend)[p].toMap(); };
        QImage left;
        QVariantList kept;
        {
            Backend backend;
            backend.openCatalog(catalog, {QUrl::fromLocalFile(input)});
            QTRY_VERIFY(backend.sourceReady() && !backend.busy());
            backend.rotate(true);
            QTRY_VERIFY(!backend.busy());
            const QImage unedited = backend.preview();
            QVERIFY(qRed(at(unedited, redLow)) > 180 && qBlue(at(unedited, blue)) > 180);

            QCOMPARE(backend.addMask(2), 0);
            QVERIFY(backend.setMaskLocal(0, 0, 80));
            backend.finishAdjustment();
            QCOMPARE(parts(backend).size(), 1);
            QCOMPARE(partOf(backend, 0).value("mode").toString(), QString("add"));
            // Paint across the top quarter of the shown photo: the gray and the low red there, not
            // the high red nor the blue.
            QCOMPARE(backend.beginBrushStroke(0, 0.05, 0.25, 0.2, 0, 100, false), 0);
            for (double x = 0.1; x <= 0.95; x += 0.05)
                QCOMPARE(backend.extendBrushStroke(x, 0.25), 0);
            backend.finishAdjustment();
            const int painted = backend.historySteps().size();
            QVERIFY(qGreen(at(backend.preview(), gray)) > qGreen(at(unedited, gray)) + 20);
            QCOMPARE(at(backend.preview(), redHigh), at(unedited, redHigh));

            // Intersect with a color range: one step, the new part chosen; picking goes to it.
            QCOMPARE(backend.addMaskPart(0, 4, 2), 1);
            QCOMPARE(backend.historySteps().size(), painted + 1);
            QCOMPARE(partOf(backend, 1).value("mode").toString(), QString("intersect"));
            QCOMPARE(partOf(backend, 1).value("kind").toString(), QString("color"));
            // Nothing picked yet: the intersection is empty.
            QCOMPARE(backend.preview(), unedited);
            QCOMPARE(backend.sampleMaskColor(0, redLow.x(), redLow.y(), false, 0), -1);
            QCOMPARE(backend.beginBrushStroke(0, 0.5, 0.5, 0.2, 0, 100, false, 1), -1);
            QCOMPARE(backend.sampleMaskColor(0, redLow.x(), redLow.y(), false, 1), 0);
            QCOMPARE(backend.historySteps().size(), painted + 2);
            QCOMPARE(partOf(backend, 1).value("samples").toList().size(), 1);
            QCOMPARE(partOf(backend, 0).value("strokes").toInt(), 1);
            // Only the red the brush covered is brighter.
            const QImage limited = backend.preview();
            QVERIFY(qGreen(at(limited, redLow)) > qGreen(at(unedited, redLow)) + 20);
            QCOMPARE(at(limited, redHigh), at(unedited, redHigh));
            QCOMPARE(at(limited, gray), at(unedited, gray));
            QCOMPARE(at(limited, blue), at(unedited, blue));
            const QImage overlay = backend.maskOverlay(0);
            QVERIFY(qAlpha(at(overlay, redLow)) > 120);
            QCOMPARE(qAlpha(at(overlay, redHigh)), 0);
            QCOMPARE(qAlpha(at(overlay, gray)), 0);
            // Painting goes on into the brush part; the color part's handles are none.
            QCOMPARE(backend.beginBrushStroke(0, 0.05, 0.75, 0.2, 0, 100, false, 0), 0);
            QCOMPARE(backend.extendBrushStroke(0.95, 0.75), 0);
            backend.finishAdjustment();
            QCOMPARE(partOf(backend, 0).value("strokes").toInt(), 2);
            QVERIFY(qGreen(at(backend.preview(), redHigh)) > qGreen(at(unedited, redHigh)) + 20);
            backend.undo();
            QCOMPARE(partOf(backend, 0).value("strokes").toInt(), 1);
            QVERIFY(backend.maskShape(0, 1).value("handles").toList().isEmpty());
            QCOMPARE(backend.maskShape(0, 1).value("kind").toString(), QString("color"));

            // The color part inverted: the painted grays and blue, not the red.
            QVERIFY(backend.setMaskPartInvert(0, 1, true));
            QVERIFY(partOf(backend, 1).value("invert").toBool());
            QVERIFY(!backend.masks()[0].toMap().value("invert").toBool());
            QCOMPARE(at(backend.preview(), redLow), at(unedited, redLow));
            QVERIFY(qGreen(at(backend.preview(), gray)) > qGreen(at(unedited, gray)) + 20);
            backend.undo();
            QVERIFY(!partOf(backend, 1).value("invert").toBool());
            QCOMPARE(backend.preview(), limited);

            // A radial part subtracted, its handles its own; moving its center onto the low red
            // takes the red out.
            QCOMPARE(backend.addMaskPart(0, 1, 1), 2);
            QCOMPARE(partOf(backend, 2).value("mode").toString(), QString("subtract"));
            QCOMPARE(backend.maskShape(0, 2).value("handles").toList().size(), 3);
            QCOMPARE(backend.maskShape(0, 2).value("kind").toString(), QString("radial"));
            QVERIFY(backend.setMaskFeather(0, 0, 2));
            backend.finishAdjustment();
            QVERIFY(backend.moveMaskHandle(0, 0, redLow.x(), redLow.y(), 2));
            QVERIFY(backend.moveMaskHandle(0, 1, redLow.x() + 0.1, redLow.y(), 2));
            backend.finishAdjustment();
            QCOMPARE(at(backend.preview(), redLow), at(unedited, redLow));
            QVERIFY(!backend.moveMaskHandle(0, 0, 0.5, 0.5, 1));
            QVERIFY(!backend.setMaskFeather(0, 10, 1));
            QVERIFY(!backend.setMaskAmount(0, 10, 2));
            QVERIFY(backend.setMaskAmount(0, 60, 1));
            backend.finishAdjustment();
            // A slider drag on one part, then on another, is two steps, not one.
            QCOMPARE(backend.addMaskPart(0, 1, 0), 3);
            const int beforeFeathers = backend.historySteps().size();
            QVERIFY(backend.setMaskFeather(0, 20, 2));
            QVERIFY(backend.setMaskFeather(0, 30, 3));
            backend.finishAdjustment();
            QCOMPARE(backend.historySteps().size(), beforeFeathers + 2);
            backend.undo();
            QCOMPARE(partOf(backend, 2).value("feather").toInt(), 20);
            QCOMPARE(partOf(backend, 3).value("feather").toInt(), 50);
            backend.redo();
            QVERIFY(backend.removeMaskPart(0, 3));
            QCOMPARE(parts(backend).size(), 3);
            // Refused: no such part, a mode or kind off the list.
            QCOMPARE(backend.addMaskPart(0, 5, 0), -1);
            QCOMPARE(backend.addMaskPart(0, 0, 3), -1);
            QCOMPARE(backend.addMaskPart(1, 0, 0), -1);
            QVERIFY(!backend.setMaskPartInvert(0, 3, true));
            QVERIFY(!backend.removeMaskPart(0, 3));
            left = backend.preview();
            kept = backend.masks();
            QCOMPARE(kept[0].toMap().value("parts").toList().size(), 3);
            QTRY_VERIFY(!backend.catalogSaving());
        }
        {
            // Reopened as left.
            Backend backend;
            backend.openCatalog(catalog, {});
            QTRY_VERIFY(backend.photoModel()->rowCount() == 1 && !backend.busy());
            backend.select(0);
            QTRY_VERIFY(backend.sourceReady() && !backend.busy());
            QCOMPARE(backend.masks(), kept);
            QCOMPARE(backend.preview(), left);
            // Removing the first part makes the next the first, added; the last part stays.
            const int steps = backend.historySteps().size();
            QVERIFY(backend.removeMaskPart(0, 0));
            QCOMPARE(parts(backend).size(), 2);
            QCOMPARE(partOf(backend, 0).value("kind").toString(), QString("color"));
            QCOMPARE(partOf(backend, 0).value("mode").toString(), QString("add"));
            QCOMPARE(partOf(backend, 1).value("mode").toString(), QString("subtract"));
            QVERIFY(backend.removeMaskPart(0, 1));
            QVERIFY(!backend.removeMaskPart(0, 0));
            QCOMPARE(parts(backend).size(), 1);
            QCOMPARE(backend.historySteps().size(), steps + 2);
            backend.undo();
            backend.undo();
            QCOMPARE(backend.masks(), kept);
            // Review of #215: removing the first part carries the next one's invert over; a mask
            // left with one inverted part takes the invert as its own, rendering the same, as the
            // part not inverted with the mask inverted; undo brings the parts back.
            QVERIFY(backend.setMaskPartInvert(0, 1, true));
            QVERIFY(backend.removeMaskPart(0, 0));
            QVERIFY(partOf(backend, 0).value("invert").toBool());
            QCOMPARE(partOf(backend, 0).value("kind").toString(), QString("color"));
            QVERIFY(backend.removeMaskPart(0, 1));
            QCOMPARE(parts(backend).size(), 1);
            QVERIFY(!partOf(backend, 0).value("invert").toBool());
            QVERIFY(backend.masks()[0].toMap().value("invert").toBool());
            const QImage folded = backend.preview();
            const QVariantList foldedMasks = backend.masks();
            QVERIFY(folded != left);
            backend.undo();
            backend.undo();
            backend.undo();
            QCOMPARE(backend.masks(), kept);
            QVERIFY(backend.removeMaskPart(0, 0));
            QVERIFY(backend.removeMaskPart(0, 1));
            QVERIFY(backend.setMaskInvert(0, true));
            QCOMPARE(backend.masks(), foldedMasks);
            QCOMPARE(backend.preview(), folded);
            backend.undo();
            backend.undo();
            backend.undo();
            QCOMPARE(backend.masks(), kept);
            // Up to Mask::MaxParts parts.
            for (int p = 3; p < Adjustments::Mask::MaxParts; ++p)
                QCOMPARE(backend.addMaskPart(0, p % 5, p % 3), p);
            QCOMPARE(backend.addMaskPart(0, 0, 0), -1);
            QTRY_VERIFY(!backend.catalogSaving());
        }
    }

    void rangeMasksSampleAndFollowTheContent() {
        // Issue #22 slice 3: a color range sampled where a red patch is shown, on a turned,
        // straightened, flipped, and cropped photo, adjusts that patch and not the blue one or the
        // grays, in the preview and its overlay, and again after reopening; a luminance range's
        // sliders; each change one undo step.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QImage source(480, 320, QImage::Format_RGB32);
        for (int y = 0; y < source.height(); ++y)
            for (int x = 0; x < source.width(); ++x) {
                const int tone = 70 + 60 * x / source.width() + 30 * y / source.height();
                source.setPixel(x, y, qRgb(tone, tone, tone));
            }
        // Off the diagonal, so turning and flipping moves them away from where they were.
        for (int y = 220; y < 260; ++y)
            for (int x = 66; x < 126; ++x)
                source.setPixel(x, y, qRgb(220, 30, 30));
        for (int y = 160; y < 192; ++y)
            for (int x = 330; x < 390; ++x)
                source.setPixel(x, y, qRgb(30, 50, 210));
        const QString input = dir.filePath("ranged.png");
        QVERIFY(source.save(input));
        const QString catalog = dir.filePath("catalog.sqlite3");
        // The center of an image's pixels matching, as fractions of it.
        const auto centerOf = [](const QImage &image, const std::function<bool(QRgb)> &matches) {
            const QImage rgb = image.convertToFormat(QImage::Format_RGB32);
            double sx = 0, sy = 0, n = 0;
            for (int y = 0; y < rgb.height(); ++y)
                for (int x = 0; x < rgb.width(); ++x)
                    if (matches(rgb.pixel(x, y)))
                        sx += x + 0.5, sy += y + 0.5, ++n;
            return n > 20 ? QPointF(sx / n / rgb.width(), sy / n / rgb.height()) : QPointF(-1, -1);
        };
        const auto red = [](QRgb p) { return qRed(p) > 150 && qGreen(p) < 90 && qBlue(p) < 90; };
        const auto blue = [](QRgb p) { return qBlue(p) > 150 && qRed(p) < 90; };
        const auto at = [](const QImage &image, QPointF f) {
            return image.pixel(std::clamp(int(f.x() * image.width()), 0, image.width() - 1),
                               std::clamp(int(f.y() * image.height()), 0, image.height() - 1));
        };
        QVariantList samples;
        QPointF redShown;
        {
            Backend backend;
            backend.openCatalog(catalog, {QUrl::fromLocalFile(input)});
            QTRY_VERIFY(backend.sourceReady() && !backend.busy());
            backend.rotate(true);
            backend.applyCropGeometry(QRectF(0.05, 0.05, 0.85, 0.9), 0, 0,
                                      {{"straighten", 40}, {"flipHorizontal", true}, {"vertical", 10}});
            QTRY_VERIFY(!backend.busy());
            const QImage unedited = backend.preview();
            redShown = centerOf(unedited, red);
            const QPointF blueShown = centerOf(unedited, blue);
            QVERIFY(redShown.x() > 0 && blueShown.x() > 0);
            const QPointF gray(0.5, 0.9);
            QVERIFY(!red(at(unedited, gray)) && !blue(at(unedited, gray)));

            QCOMPARE(backend.addMask(4), 0);
            QCOMPARE(backend.masks()[0].toMap().value("kind").toString(), QString("color"));
            QCOMPARE(backend.masks()[0].toMap().value("name").toString(), QString("Color 1"));
            QVERIFY(backend.masks()[0].toMap().value("samples").toList().isEmpty());
            QVERIFY(backend.maskShape(0).value("handles").toList().isEmpty());
            QVERIFY(!backend.moveMaskHandle(0, 0, 0.5, 0.5));
            QVERIFY(backend.setMaskLocal(0, 0, 80));
            backend.finishAdjustment();
            // No samples: nothing selected.
            QCOMPARE(backend.preview(), unedited);
            const int steps = backend.historySteps().size();
            QCOMPARE(backend.sampleMaskColor(0, redShown.x(), redShown.y(), false), 0);
            QCOMPARE(backend.historySteps().size(), steps + 1);
            samples = backend.masks()[0].toMap().value("samples").toList();
            QCOMPARE(samples.size(), 1);
            const auto sample = samples[0].toMap();
            QVERIFY2(sample.value("a").toDouble() > 40 && sample.value("b").toDouble() > 20,
                     qPrintable(QString("%1 %2").arg(sample.value("a").toDouble()).arg(sample.value("b").toDouble())));
            QVERIFY(red(sample.value("color").value<QColor>().rgb()));
            // The red patch brighter; the blue one and the grays as they were.
            const QImage picked = backend.preview();
            QVERIFY(qGreen(at(picked, redShown)) > qGreen(at(unedited, redShown)) + 20);
            QCOMPARE(at(picked, blueShown), at(unedited, blueShown));
            QCOMPARE(at(picked, gray), at(unedited, gray));
            const QImage overlay = backend.maskOverlay(0);
            QCOMPARE(overlay.size(), picked.size());
            QVERIFY(qAlpha(at(overlay, redShown)) > 120);
            QCOMPARE(qAlpha(at(overlay, blueShown)), 0);
            QCOMPARE(qAlpha(at(overlay, gray)), 0);
            // Shift-click adds the blue; a click picks the red alone again; each one step.
            QCOMPARE(backend.sampleMaskColor(0, blueShown.x(), blueShown.y(), true), 0);
            QCOMPARE(backend.masks()[0].toMap().value("samples").toList().size(), 2);
            QVERIFY(qAlpha(at(backend.maskOverlay(0), blueShown)) > 120);
            QCOMPARE(backend.sampleMaskColor(0, redShown.x(), redShown.y(), false), 0);
            QCOMPARE(backend.masks()[0].toMap().value("samples").toList().size(), 1);
            QCOMPARE(backend.historySteps().size(), steps + 3);
            backend.undo();
            QCOMPARE(backend.masks()[0].toMap().value("samples").toList().size(), 2);
            QVERIFY(backend.removeMaskSample(0, 1));
            QCOMPARE(backend.masks()[0].toMap().value("samples").toList(), samples);
            QCOMPARE(backend.preview(), picked);
            QVERIFY(!backend.removeMaskSample(0, 1));
            // Refused: off the photo, a sixth sample, a mask that isn't a color range.
            QCOMPARE(backend.sampleMaskColor(0, -3, -3, true), -1);
            for (int i = 0; i < 4; ++i)
                QCOMPARE(backend.sampleMaskColor(0, gray.x(), gray.y(), true), 0);
            QCOMPARE(backend.sampleMaskColor(0, gray.x(), gray.y(), true), 1);
            QCOMPARE(backend.masks()[0].toMap().value("samples").toList().size(), 5);
            for (int i = 0; i < 4; ++i)
                backend.undo();
            QCOMPARE(backend.masks()[0].toMap().value("samples").toList(), samples);
            // Amount: one step a drag.
            QVERIFY(backend.setMaskAmount(0, 70));
            QVERIFY(backend.setMaskAmount(0, 80));
            backend.finishAdjustment();
            QCOMPARE(backend.masks()[0].toMap().value("amount").toInt(), 80);
            QVERIFY(!backend.setMaskAmount(0, 101));
            backend.undo();
            QCOMPARE(backend.masks()[0].toMap().value("amount").toInt(), 50);
            QCOMPARE(backend.masks()[0].toMap().value("samples").toList(), samples);

            // A luminance range: its sliders, Low never above High, one step a drag.
            QCOMPARE(backend.addMask(3), 1);
            QCOMPARE(backend.masks()[1].toMap().value("name").toString(), QString("Luminance 1"));
            QCOMPARE(backend.sampleMaskColor(1, redShown.x(), redShown.y(), false), -1);
            QVERIFY(!backend.setMaskAmount(1, 20));
            QVERIFY(!backend.setMaskRange(0, 0, 20));
            QVERIFY(backend.setMaskRange(1, 0, 60));
            QVERIFY(backend.setMaskRange(1, 0, 70));
            backend.finishAdjustment();
            QVERIFY(backend.setMaskRange(1, 3, 0));
            backend.finishAdjustment();
            backend.undo();
            QCOMPARE(backend.masks()[1].toMap().value("highSmoothness").toInt(), 25);
            QCOMPARE(backend.masks()[1].toMap().value("low").toInt(), 70);
            backend.undo();
            QCOMPARE(backend.masks()[1].toMap().value("low").toInt(), 50);
            backend.redo();
            backend.redo();
            QVERIFY(!backend.setMaskRange(1, 1, 69));
            QVERIFY(!backend.setMaskRange(1, 0, 101));
            QVERIFY(!backend.setMaskRange(1, 2, -1));
            QVERIFY(!backend.setMaskRange(1, 4, 10));
            const auto range = backend.masks()[1].toMap();
            QCOMPARE(range.value("low").toInt(), 70);
            QCOMPARE(range.value("high").toInt(), 100);
            QCOMPARE(range.value("highSmoothness").toInt(), 0);
            QTRY_VERIFY(!backend.catalogSaving());
        }
        // Reopened: the same sample, and the same patch selected.
        Backend reopened;
        reopened.openCatalog(catalog, {});
        QTRY_VERIFY(reopened.sourceReady() && !reopened.busy());
        QCOMPARE(reopened.masks().size(), 2);
        QCOMPARE(reopened.masks()[0].toMap().value("samples").toList(), samples);
        const QImage overlay = reopened.maskOverlay(0);
        QVERIFY(qAlpha(at(overlay, redShown)) > 120);
        QCOMPARE(qAlpha(at(overlay, QPointF(0.5, 0.9))), 0);
        QTRY_VERIFY(!reopened.catalogSaving());
    }

    void brushStrokesPaintAlignAndReopen() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QImage source(480, 320, QImage::Format_RGB32);
        for (int y = 0; y < source.height(); ++y)
            for (int x = 0; x < source.width(); ++x) {
                const int tone = 70 + 60 * x / source.width() + 30 * y / source.height();
                source.setPixel(x, y, qRgb(tone, tone, tone));
            }
        for (int y = 72; y < 88; ++y)
            for (int x = 112; x < 128; ++x)
                source.setPixel(x, y, qRgb(230, 20, 20));
        const QString input = dir.filePath("brushed.png");
        QVERIFY(source.save(input));
        const QString catalog = dir.filePath("catalog.sqlite3");
        const auto landmark = [](const QImage &image) {
            const QImage rgb = image.convertToFormat(QImage::Format_RGB32);
            double sx = 0, sy = 0, n = 0;
            for (int y = 0; y < rgb.height(); ++y)
                for (int x = 0; x < rgb.width(); ++x) {
                    const QRgb p = rgb.pixel(x, y);
                    if (qRed(p) > 150 && qGreen(p) < 90)
                        sx += x + 0.5, sy += y + 0.5, ++n;
                }
            return n ? QPointF(sx / n / rgb.width(), sy / n / rgb.height()) : QPointF(-1, -1);
        };
        // The overlay's full-weight pixels' center, as fractions of it.
        const auto core = [](const QImage &overlay) {
            double sx = 0, sy = 0, n = 0;
            for (int y = 0; y < overlay.height(); ++y)
                for (int x = 0; x < overlay.width(); ++x)
                    if (qAlpha(overlay.pixel(x, y)) >= 126)
                        sx += x + 0.5, sy += y + 0.5, ++n;
            return n ? QPointF(sx / n / overlay.width(), sy / n / overlay.height()) : QPointF(-1, -1);
        };
        const auto apart = [](QPointF a, QPointF b, QSize size) {
            return std::hypot((a.x() - b.x()) * size.width(), (a.y() - b.y()) * size.height());
        };
        // Runs statements on the catalog, returning the last one's first value.
        const auto sql = [&](const QStringList &statements) {
            QVariant value;
            {
                auto database = QSqlDatabase::addDatabase("QSQLITE", "brush-test");
                database.setDatabaseName(catalog);
                if (database.open()) {
                    QSqlQuery query(database);
                    for (const auto &statement : statements)
                        if (!query.exec(statement))
                            value = "failed: " + query.lastError().text();
                    if (query.next())
                        value = query.value(0);
                    query.finish();
                    database.close();
                }
            }
            QSqlDatabase::removeDatabase("brush-test");
            return value;
        };
        // A mask's strokes as stored, read back by the catalog's reader (their points are base64).
        const auto storedStrokes = [&](int mask) {
            Adjustments stored;
            const QString recipe = sql({QString("SELECT recipe FROM photos WHERE path = '%1'").arg(input)}).toString();
            if (!readCatalogRecipe(recipe, source.size(), stored) || int(stored.masks.size()) <= mask)
                return std::vector<Adjustments::Mask::Stroke>{};
            return stored.masks[std::size_t(mask)].strokes;
        };
        // A photo's recipe with one brush mask of a stroke, in place of its history.
        const auto storeBrush = [&](const std::vector<QPointF> &points, double size) {
            Adjustments edits;
            Adjustments::Mask mask;
            mask.id = "1";
            mask.name = "Brush 1";
            mask.kind = Adjustments::Mask::Brush;
            mask.local[Adjustments::Mask::LocalExposure] = 20;
            Adjustments::Mask::Stroke stroke;
            stroke.points = points;
            stroke.size = size;
            mask.strokes = {stroke};
            edits.masks = {mask};
            return sql({"DELETE FROM photo_history", "DELETE FROM snapshots",
                        QString("UPDATE photos SET recipe = '%1', history_step = 0").arg(catalogRecipe(edits))}).isNull();
        };
        QPointF shownLandmark;
        {
            Backend backend;
            backend.openCatalog(catalog, {QUrl::fromLocalFile(input)});
            QTRY_VERIFY(backend.sourceReady() && !backend.busy());
            const QImage unedited = backend.preview();
            QCOMPARE(backend.addMask(2), 0);
            QCOMPARE(backend.masks()[0].toMap().value("name").toString(), QString("Brush 1"));
            QCOMPARE(backend.masks()[0].toMap().value("kind").toString(), QString("brush"));
            QCOMPARE(backend.masks()[0].toMap().value("strokes").toInt(), 0);
            QVERIFY(backend.maskShape(0).value("handles").toList().isEmpty());
            QVERIFY(!backend.moveMaskHandle(0, 0, 0.5, 0.5));
            QVERIFY(backend.setMaskLocal(0, 0, 60));
            backend.finishAdjustment();
            // No strokes: nothing painted.
            QCOMPARE(backend.preview(), unedited);

            // One stroke from the landmark to the right: one step, however many points it takes.
            const int steps = backend.historySteps().size();
            const double size = 0.04;  // 11.5 px of 288 px's half diagonal
            QCOMPARE(backend.beginBrushStroke(0, 0.25, 0.25, size, 40, 100, false), 0);
            for (double x = 0.25; x <= 0.6; x += 0.002)
                QCOMPARE(backend.extendBrushStroke(x, 0.25 + (x - 0.25) / 4), 0);
            backend.finishAdjustment();
            QCOMPARE(backend.historySteps().size(), steps + 1);
            QCOMPARE(backend.masks()[0].toMap().value("strokes").toInt(), 1);
            QCOMPARE(backend.historySteps().last().toMap().value("groups").toStringList(), QStringList{"Masks"});
            // Extending after the stroke ended adds nothing.
            QCOMPARE(backend.extendBrushStroke(0.7, 0.7), -1);
            QTRY_VERIFY(!backend.catalogSaving());
            auto strokes = storedStrokes(0);
            QCOMPARE(strokes.size(), 1);
            const auto &points = strokes[0].points;
            const double spacing = size * 0.5 * std::hypot(480.0, 320.0) / 2;
            QVERIFY2(points.size() > 10 && points.size() < 40, qPrintable(QString::number(points.size())));
            for (std::size_t i = 1; i < points.size(); ++i)
                QVERIFY2(apart(points[i - 1], points[i], QSize(480, 320)) >= spacing - 0.01,
                         qPrintable(QString::number(apart(points[i - 1], points[i], QSize(480, 320)))));
            QCOMPARE(strokes[0].feather, 40);
            const QImage painted = backend.preview();
            const QSize shownSize = painted.size();
            // Brighter on the stroke, the same far from it.
            const QPoint on(int(0.4 * shownSize.width()), int((0.25 + 0.15 / 4) * shownSize.height()));
            QVERIFY(qGreen(painted.pixel(on)) > qGreen(unedited.pixel(on)) + 20);
            const QPoint away(int(0.8 * shownSize.width()), int(0.8 * shownSize.height()));
            QCOMPARE(painted.pixel(away), unedited.pixel(away));

            // Erase over the middle of it: one more step, and that part is as it was.
            QCOMPARE(backend.beginBrushStroke(0, 0.4, 0.2, 0.05, 0, 100, true), 0);
            QCOMPARE(backend.extendBrushStroke(0.4, 0.35), 0);
            backend.finishAdjustment();
            QCOMPARE(backend.historySteps().size(), steps + 2);
            QCOMPARE(qAlpha(backend.maskOverlay(0).pixel(on)), 0);
            QCOMPARE(backend.preview().pixel(on), unedited.pixel(on));
            backend.undo();
            QVERIFY(qAlpha(backend.maskOverlay(0).pixel(on)) > 100);
            QCOMPARE(backend.preview(), painted);
            backend.redo();
            QCOMPARE(backend.preview().pixel(on), unedited.pixel(on));
            backend.undo();
            // Reset mask keeps the strokes and takes the local adjustments; global Reset takes the mask.
            QVERIFY(backend.resetMask(0));
            QCOMPARE(backend.masks()[0].toMap().value("strokes").toInt(), 1);
            QCOMPARE(backend.preview(), unedited);
            backend.undo();
            QCOMPARE(backend.preview(), painted);
            backend.reset();
            QVERIFY(backend.masks().isEmpty());
            backend.undo();
            QCOMPARE(backend.preview(), painted);
            // Refused: a gradient, a bad size or flow, a photo with no such mask.
            QCOMPARE(backend.addMask(1), 1);
            QCOMPARE(backend.beginBrushStroke(1, 0.5, 0.5, 0.05, 50, 100, false), -1);
            QCOMPARE(backend.beginBrushStroke(0, 0.5, 0.5, 0, 50, 100, false), -1);
            QCOMPARE(backend.beginBrushStroke(0, 0.5, 0.5, 0.05, 50, 0, false), -1);
            QCOMPARE(backend.beginBrushStroke(5, 0.5, 0.5, 0.05, 50, 100, false), -1);
            QVERIFY(backend.removeMask(1));

            // Turned, flipped, straightened, tilted, and cropped: a dot painted where the landmark is
            // shown lands on it, and its outline is round it.
            backend.rotate(true);
            backend.applyCropGeometry(QRectF(0.05, 0.05, 0.85, 0.9), 0, 0,
                                      {{"straighten", 60}, {"flipHorizontal", true}, {"vertical", 15}});
            QTRY_VERIFY(!backend.busy());
            shownLandmark = landmark(backend.preview());
            QVERIFY(shownLandmark.x() > 0);
            QCOMPARE(backend.addMask(2), 1);
            QVERIFY(backend.setMaskLocal(1, 0, -50));
            QCOMPARE(backend.beginBrushStroke(1, shownLandmark.x(), shownLandmark.y(), 0.03, 20, 100, false), 0);
            backend.finishAdjustment();
            const QImage overlay = backend.maskOverlay(1);
            QCOMPARE(overlay.size(), backend.preview().size());
            const QPointF dot = core(overlay);
            QVERIFY2(apart(dot, shownLandmark, overlay.size()) < 1.5,
                     qPrintable(QString("%1,%2 not %3,%4").arg(dot.x()).arg(dot.y()).arg(shownLandmark.x()).arg(shownLandmark.y())));
            const auto outline = backend.brushOutline(shownLandmark.x(), shownLandmark.y(), 0.03);
            QCOMPARE(outline.size(), 49);
            QPointF middle;
            for (const auto &p : outline.mid(1))
                middle += p.toPointF() / 48;
            QVERIFY(apart(middle, shownLandmark, overlay.size()) < 1.5);
            // The outline's radius matches the dot's painted edge.
            double radius = 0;
            for (const auto &p : outline.mid(1))
                radius += apart(p.toPointF(), shownLandmark, overlay.size()) / 48;
            int edge = 0;
            for (int y = 0; y < overlay.height(); ++y)
                for (int x = 0; x < overlay.width(); ++x)
                    if (qAlpha(overlay.pixel(x, y)) > 0)
                        ++edge;
            QVERIFY2(std::abs(std::sqrt(edge / M_PI) - radius) < 2.5,
                     qPrintable(QString("%1 %2").arg(std::sqrt(edge / M_PI)).arg(radius)));
            // The 1:1 view and the export develop what the preview shows.
            backend.setDetailZoom(true, false);
            QTRY_VERIFY(backend.detailReady());
            const auto output = dir.filePath("brushed-export.png");
            backend.exportPhoto(QUrl::fromLocalFile(output));
            QTRY_VERIFY(!backend.busy());
            const QImage exported = QImage(output).convertToFormat(QImage::Format_RGB888);
            QCOMPARE(exported, backend.detailImage().convertToFormat(QImage::Format_RGB888));
            backend.setDetailZoom(false, false);
            QTRY_VERIFY(!backend.catalogSaving());
        }
        // Reopened: the strokes, and the dot on the landmark.
        {
            Backend reopened;
            reopened.openCatalog(catalog, {});
            QTRY_VERIFY(reopened.sourceReady() && !reopened.busy());
            QCOMPARE(reopened.masks().size(), 2);
            QCOMPARE(reopened.masks()[0].toMap().value("strokes").toInt(), 1);
            const QImage overlay = reopened.maskOverlay(1);
            QVERIFY(apart(core(overlay), shownLandmark, overlay.size()) < 1.5);
            QTRY_VERIFY(!reopened.catalogSaving());
        }
        // The cap: a photo one point short of it takes one more stroke's first point, and no more.
        {
            std::vector<QPointF> points;
            for (int i = 0; i < Adjustments::Mask::MaxBrushPoints - 1; ++i)
                points.push_back({(i % 100) / 100.0, 0.5});
            QVERIFY(storeBrush(points, 0.01));
        }
        {
            Backend full;
            full.openCatalog(catalog, {});
            QTRY_VERIFY(full.sourceReady() && !full.busy());
            QCOMPARE(full.masks().size(), 1);
            QSignalSpy status(&full, &Backend::statusChanged);
            QCOMPARE(full.beginBrushStroke(0, 0.3, 0.3, 0.05, 50, 100, false), 0);
            QCOMPARE(full.extendBrushStroke(0.6, 0.6), 1);
            QCOMPARE(status.size(), 1);
            QCOMPARE(status.first().first().toInt(), 29);
            // The stroke has ended: the rest of the drag adds nothing, and the next stroke is refused too.
            QCOMPARE(full.extendBrushStroke(0.7, 0.7), -1);
            full.finishAdjustment();
            QCOMPARE(full.masks()[0].toMap().value("strokes").toInt(), 2);
            QCOMPARE(full.beginBrushStroke(0, 0.3, 0.3, 0.05, 50, 100, false), 1);
            QCOMPARE(full.masks()[0].toMap().value("strokes").toInt(), 2);
            QTRY_VERIFY(!full.catalogSaving());
        }
        // The rendering work's limit the same way (review of #213): a photo of 4,797 dabs of the
        // largest brush, just under it, takes a dab more but not a long jump.
        QVERIFY(storeBrush(std::vector<QPointF>(4797, QPointF(0.5, 0.5)), 0.25));
        Backend heavy;
        heavy.openCatalog(catalog, {});
        QTRY_VERIFY(heavy.sourceReady() && !heavy.busy());
        QCOMPARE(heavy.masks().size(), 1);
        QSignalSpy heavyStatus(&heavy, &Backend::statusChanged);
        QCOMPARE(heavy.beginBrushStroke(0, 0.3, 0.3, 0.25, 50, 100, false), 0);
        QCOMPARE(heavy.extendBrushStroke(0.9, 0.9), 1);
        QCOMPARE(heavyStatus.size(), 1);
        QCOMPARE(heavyStatus.first().first().toInt(), 29);
        heavy.finishAdjustment();
        QTRY_VERIFY(!heavy.catalogSaving());
    }

    // Issue #14's acceptance: a grade saved and reopened gives the same preview, and the export
    // matches it, after Exposure changes. The comparison is the documented one: every channel within 3
    // levels and on average within 1, after scaling the export to the preview's size.
    void reopensAGradeThatMatchesTheExport() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        // A smooth color field: brightness across, hue down.
        QImage source(1800, 1200, QImage::Format_RGB32);
        for (int y = 0; y < source.height(); ++y)
            for (int x = 0; x < source.width(); ++x)
                source.setPixel(x, y, QColor::fromHsvF(y / 1200.0 * 0.9, 0.5, 0.1 + 0.85 * x / 1800.0).rgb());
        const QString path = dir.filePath("field.png");
        QVERIFY(source.save(path));
        const QString catalog = dir.filePath("catalog.sqlite3");
        const auto comparesToExport = [&](Backend &backend, const QString &name) {
            QSignalSpy status(&backend, &Backend::statusChanged);
            backend.exportPhoto(QUrl::fromLocalFile(dir.filePath(name)), false);
            QTRY_VERIFY(!backend.busy() && !status.isEmpty());
            QCOMPARE(status.last().first().toInt(), 4);
            const QImage preview = backend.preview().convertToFormat(QImage::Format_RGB32);
            const QImage exported = QImage(dir.filePath(name))
                                        .scaled(preview.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                                        .convertToFormat(QImage::Format_RGB32);
            int worst = 0;
            double total = 0;
            for (int y = 0; y < preview.height(); ++y)
                for (int x = 0; x < preview.width(); ++x) {
                    const QRgb a = preview.pixel(x, y), b = exported.pixel(x, y);
                    const int d[3] = {qAbs(qRed(a) - qRed(b)), qAbs(qGreen(a) - qGreen(b)), qAbs(qBlue(a) - qBlue(b))};
                    worst = std::max({worst, d[0], d[1], d[2]});
                    total += d[0] + d[1] + d[2];
                }
            const double mean = total / (3.0 * preview.width() * preview.height());
            QVERIFY2(worst <= 3 && mean <= 1, qPrintable(QString("worst %1, mean %2").arg(worst).arg(mean)));
        };
        const std::vector<std::pair<Adjustments::Control, int>> grade{
            {Adjustments::ShadowHue, 200}, {Adjustments::ShadowSaturation, 60}, {Adjustments::ShadowLuminance, 10},
            {Adjustments::MidtoneHue, 100}, {Adjustments::MidtoneSaturation, 20},
            {Adjustments::HighlightHue, 35}, {Adjustments::HighlightSaturation, 70}, {Adjustments::HighlightLuminance, -15},
            {Adjustments::GradingBlending, 40}, {Adjustments::GradingBalance, -25}};
        QImage graded;
        {
            Backend backend;
            backend.openCatalog(catalog, {QUrl::fromLocalFile(path)});
            QTRY_VERIFY(backend.sourceReady() && !backend.busy());
            const QImage plain = backend.preview();
            for (const auto &[control, value] : grade) {
                backend.adjust(control, value);
                backend.finishAdjustment();
            }
            QVERIFY(backend.preview() != plain);
            // Exposure changes after the grade, and the grade follows the new brightness.
            const QImage beforeExposure = backend.preview();
            backend.adjust(Adjustments::Exposure, 60);
            backend.finishAdjustment();
            QVERIFY(backend.preview() != beforeExposure);
            comparesToExport(backend, "graded.png");
            graded = backend.preview();
            QTRY_VERIFY(!backend.catalogSaving());
        }
        {
            Backend reopened;
            reopened.openCatalog(catalog);
            QTRY_VERIFY(reopened.sourceReady() && !reopened.busy());
            for (const auto &[control, value] : grade)
                QCOMPARE(reopened.values()[control].toInt(), value);
            QCOMPARE(reopened.values()[Adjustments::Exposure].toInt(), 60);
            QCOMPARE(reopened.preview(), graded);
            comparesToExport(reopened, "reopened.png");
            QCOMPARE(QImage(dir.filePath("reopened.png")), QImage(dir.filePath("graded.png")));
            // Exposure changed again after reopening still matches.
            reopened.adjust(Adjustments::Exposure, -40);
            reopened.finishAdjustment();
            comparesToExport(reopened, "darker.png");
            QTRY_VERIFY(!reopened.catalogSaving());
        }
    }

    // Issue #13: the eyedropper sets white balance as one undo step, the preview agrees with the export
    // within the documented tolerance, and the new controls are saved.
    void picksWhiteBalanceAndExportsWhatThePreviewShows() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        // A warm-cast gray ramp, with a black band at the top that's too dark to judge.
        QImage source(1800, 1200, QImage::Format_RGB32);
        for (int y = 0; y < source.height(); ++y)
            for (int x = 0; x < source.width(); ++x) {
                const double level = 0.35 + 0.5 * x / source.width();
                source.setPixel(x, y, y < 100 ? qRgb(2, 2, 2)
                                              : qRgb(int(255 * level), int(235 * level), int(190 * level)));
            }
        const QString path = dir.filePath("cast.png");
        QVERIFY(source.save(path));
        const auto hash = [&] {
            QFile file(path);
            return file.open(QIODevice::ReadOnly) ? QCryptographicHash::hash(file.readAll(), QCryptographicHash::Sha256)
                                                  : QByteArray();
        };
        const QByteArray before = hash();
        const QString catalog = dir.filePath("catalog.sqlite3");
        {
            Backend backend;
            backend.openCatalog(catalog, {QUrl::fromLocalFile(path)});
            QTRY_VERIFY(backend.sourceReady() && !backend.busy());
            const auto value = [&](Adjustments::Control control) { return backend.values()[control].toInt(); };
            // Too dark: nothing changes.
            QCOMPARE(backend.sampleWhiteBalance(0.5, 0.02), 1);
            QCOMPARE(value(Adjustments::Temperature), 0);
            QVERIFY(!backend.canUndo());
            // A neutral point: both sliders move, and the preview there is neutral.
            QCOMPARE(backend.sampleWhiteBalance(0.5, 0.6), 0);
            QVERIFY(value(Adjustments::Temperature) < 0);
            QVERIFY(value(Adjustments::Tint) != 0);
            const QRgb centre = backend.preview().pixel(backend.preview().width() / 2, backend.preview().height() * 3 / 5);
            QVERIFY2(std::max({qRed(centre), qGreen(centre), qBlue(centre)}) -
                             std::min({qRed(centre), qGreen(centre), qBlue(centre)}) <= 2,
                     qPrintable(QString::number(centre, 16)));
            const int temperature = value(Adjustments::Temperature), tint = value(Adjustments::Tint);
            // One undo step takes both back; redo restores both.
            backend.undo();
            QCOMPARE(value(Adjustments::Temperature), 0);
            QCOMPARE(value(Adjustments::Tint), 0);
            QVERIFY(!backend.canUndo());
            backend.redo();
            QCOMPARE(value(Adjustments::Temperature), temperature);
            QCOMPARE(value(Adjustments::Tint), tint);
            backend.adjust(Adjustments::Whites, 30);
            backend.finishAdjustment();
            backend.adjust(Adjustments::Blacks, -40);
            backend.finishAdjustment();
            // And moderate curves, so the comparison covers them (issue #13, second slice).
            QVERIFY(backend.setCurve(Adjustments::RgbCurve, {QVariantList{0, 8}, QVariantList{120, 150}, QVariantList{255, 245}}));
            QVERIFY(backend.setCurve(Adjustments::GreenCurve, {QVariantList{0, 0}, QVariantList{128, 110}, QVariantList{255, 255}}));
            backend.finishAdjustment();

            // The preview agrees with the export, scaled to the preview's size: every channel within
            // 3 levels away from hard edges, and on average within 1.
            QSignalSpy status(&backend, &Backend::statusChanged);
            backend.exportPhoto(QUrl::fromLocalFile(dir.filePath("out.png")), false);
            QTRY_VERIFY(!backend.busy() && !status.isEmpty());
            QCOMPARE(status.last().first().toInt(), 4);
            const QImage preview = backend.preview().convertToFormat(QImage::Format_RGB32);
            const QImage exported = QImage(dir.filePath("out.png"))
                                        .scaled(preview.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                                        .convertToFormat(QImage::Format_RGB32);
            int worst = 0;
            double total = 0;
            for (int y = 0; y < preview.height(); ++y)
                for (int x = 0; x < preview.width(); ++x) {
                    const QRgb a = preview.pixel(x, y), b = exported.pixel(x, y);
                    const int d[3] = {qAbs(qRed(a) - qRed(b)), qAbs(qGreen(a) - qGreen(b)), qAbs(qBlue(a) - qBlue(b))};
                    // Not on the row where the black band meets the ramp: there the preview curves an
                    // already scaled edge and the export scales a curved one, which even a moderate
                    // curve pulls apart by a few more levels.
                    if (qAbs((y + 0.5) * source.height() / preview.height() - 100) > 2)
                        worst = std::max({worst, d[0], d[1], d[2]});
                    total += d[0] + d[1] + d[2];
                }
            const double mean = total / (3.0 * preview.width() * preview.height());
            QVERIFY2(worst <= 3 && mean <= 1, qPrintable(QString("worst %1, mean %2").arg(worst).arg(mean)));
            QTRY_VERIFY(!backend.catalogSaving());
        }
        // Saved with the photo, and the original untouched.
        {
            Backend reopened;
            reopened.openCatalog(catalog);
            QTRY_VERIFY(reopened.sourceReady());
            QVERIFY(reopened.values()[Adjustments::Temperature].toInt() < 0);
            QCOMPARE(reopened.values()[Adjustments::Whites].toInt(), 30);
            QCOMPARE(reopened.values()[Adjustments::Blacks].toInt(), -40);
            reopened.reset();
            for (const auto control : {Adjustments::Temperature, Adjustments::Tint, Adjustments::Whites, Adjustments::Blacks})
                QCOMPARE(reopened.values()[control].toInt(), 0);
            QTRY_VERIFY(!reopened.catalogSaving());
        }
        QCOMPARE(hash(), before);
    }

    // Issue #13, third slice: Auto tone is one undo step, ends a drag, keeps the other settings, and
    // judges the photo as shown: a crop to the dark half gets more exposure than one to the bright half.
    // Issue #14: a color mixer control redevelops the preview, as a Develop control does, with undo,
    // and the export matches it.
    void mixesColorsWithUndo() {
        QTemporaryDir dir;
        QImage source(150, 120, QImage::Format_RGB32);
        source.fill(QColor(200, 40, 40));
        const auto input = dir.filePath("red.png");
        QVERIFY(source.save(input));
        Backend backend;
        backend.importPhotos({QUrl::fromLocalFile(input)});
        QTRY_VERIFY(!backend.busy());
        const auto before = backend.preview().pixelColor(5, 5);
        backend.adjust(Adjustments::RedSaturation, -60);
        backend.adjust(Adjustments::RedSaturation, -100);
        backend.finishAdjustment();
        const auto gray = backend.preview().pixelColor(5, 5);
        QVERIFY(qAbs(gray.red() - gray.green()) <= 1 && qAbs(gray.green() - gray.blue()) <= 1);
        backend.adjust(Adjustments::Vibrance, 40);
        backend.finishAdjustment();
        backend.undo();
        QCOMPARE(backend.values()[Adjustments::Vibrance].toInt(), 0);
        backend.undo();
        QCOMPARE(backend.values()[Adjustments::RedSaturation].toInt(), 0);
        QCOMPARE(backend.preview().pixelColor(5, 5), before);
        backend.redo();
        QCOMPARE(backend.preview().pixelColor(5, 5), gray);
        const auto output = dir.filePath("gray.png");
        backend.exportPhoto(QUrl::fromLocalFile(output));
        QTRY_VERIFY(!backend.busy());
        QCOMPARE(QImage(output).pixelColor(5, 5), gray);
    }

    // Issue #14: sampling a color adds a range around it as the mixer sees it; its sliders are
    // gestures; removing, undo, and reset work; the export matches the preview.
    void samplesColorsWithUndo() {
        QTemporaryDir dir;
        QImage source(200, 100, QImage::Format_RGB32);
        for (int y = 0; y < 100; ++y)
            for (int x = 0; x < 200; ++x)
                source.setPixel(x, y, x < 100 ? (y < 50 ? qRgb(214, 126, 44) : qRgb(128, 128, 128)) : qRgb(56, 61, 150));
        const auto input = dir.filePath("swatches.png");
        QVERIFY(source.save(input));
        Backend backend;
        backend.importPhotos({QUrl::fromLocalFile(input)});
        QTRY_VERIFY(!backend.busy());
        const auto preview = [&](double x, double y) {
            return backend.preview().pixelColor(int(x * backend.preview().width()), int(y * backend.preview().height()));
        };
        const QColor orange = preview(0.25, 0.25), blue = preview(0.75, 0.5);
        // Gray is refused, an orange point is added at its hue.
        QCOMPARE(backend.sampleColor(0.25, 0.75), 1);
        QVERIFY(backend.sampledColors().isEmpty());
        QVERIFY(!backend.canUndo());
        QCOMPARE(backend.sampleColor(0.25, 0.25), 0);
        QCOMPARE(backend.sampledColors().size(), 1);
        const auto first = backend.sampledColors()[0].toMap();
        QCOMPARE(first.value("hue").toInt(), 29);
        QCOMPARE(first.value("width").toInt(), 10);
        QCOMPARE(first.value("saturationShift").toInt(), 0);
        QCOMPARE(first.value("color").value<QColor>().hue(), 29);
        // The sample is taken after the photo's tone: brighter with exposure.
        backend.adjust(Adjustments::Exposure, 50);
        backend.finishAdjustment();
        QCOMPARE(backend.sampleColor(0.25, 0.25), 0);
        QVERIFY(backend.sampledColors()[1].toMap().value("value").toInt() > first.value("value").toInt());
        backend.undo();
        backend.undo();
        QCOMPARE(backend.sampledColors().size(), 1);
        // A drag is one step; bad fields and values change nothing.
        QVERIFY(!backend.setSampledColor(0, 0, 100));
        QVERIFY(!backend.setSampledColor(0, 5, -101));
        QVERIFY(!backend.setSampledColor(1, 5, -50));
        QVERIFY(backend.setSampledColor(0, 5, -50));
        QVERIFY(backend.setSampledColor(0, 5, -100));
        backend.finishAdjustment();
        const QColor grayed = preview(0.25, 0.25);
        QVERIFY(qAbs(grayed.red() - grayed.blue()) <= 2);
        QCOMPARE(preview(0.75, 0.5), blue);
        backend.undo();
        QCOMPARE(backend.sampledColors()[0].toMap().value("saturationShift").toInt(), 0);
        QCOMPARE(preview(0.25, 0.25), orange);
        backend.redo();
        QCOMPARE(preview(0.25, 0.25), grayed);
        const auto output = dir.filePath("sampled.png");
        backend.exportPhoto(QUrl::fromLocalFile(output));
        QTRY_VERIFY(!backend.busy());
        QCOMPARE(QImage(output).pixelColor(50, 25), grayed);
        // Four at most.
        for (int i = 0; i < 3; ++i)
            QCOMPARE(backend.sampleColor(0.75, 0.5), 0);
        QCOMPARE(backend.sampleColor(0.75, 0.5), 2);
        QCOMPARE(backend.sampledColors().size(), 4);
        // Removing is a step.
        QVERIFY(!backend.removeSampledColor(4));
        QVERIFY(backend.removeSampledColor(0));
        QCOMPARE(backend.sampledColors().size(), 3);
        QCOMPARE(preview(0.25, 0.25), orange);
        backend.undo();
        QCOMPARE(preview(0.25, 0.25), grayed);
        backend.reset();
        QVERIFY(backend.sampledColors().isEmpty());
        // Black and white, with a gray level.
        backend.adjust(Adjustments::Monochrome, 1);
        backend.finishAdjustment();
        const QColor monoBlue = preview(0.75, 0.5);
        QVERIFY(monoBlue.red() == monoBlue.green() && monoBlue.green() == monoBlue.blue());
        backend.adjust(Adjustments::BlueGray, -100);
        backend.finishAdjustment();
        QVERIFY(preview(0.75, 0.5).red() < monoBlue.red() - 5);
        // The sample sees colors before black and white and Saturation, so it still finds orange.
        QCOMPARE(backend.sampleColor(0.25, 0.25), 0);
        backend.adjust(Adjustments::Monochrome, 0);
        backend.adjust(Adjustments::Saturation, -100);
        backend.finishAdjustment();
        // And before color grading (issue #14, third slice).
        backend.adjust(Adjustments::MidtoneHue, 220);
        backend.adjust(Adjustments::MidtoneSaturation, 100);
        backend.adjust(Adjustments::ShadowHue, 220);
        backend.adjust(Adjustments::ShadowSaturation, 100);
        backend.finishAdjustment();
        QCOMPARE(backend.sampleColor(0.25, 0.25), 0);
        for (const auto &color : backend.sampledColors())
            QCOMPARE(color.toMap().value("hue").toInt(), 29);
    }

    void autoTonesAsOneStep() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QImage source(400, 200, QImage::Format_RGB32);
        for (int y = 0; y < 200; ++y)
            for (int x = 0; x < 400; ++x) {
                const int v = x < 200 ? 20 + x / 8 : 150 + (x - 200) / 4;
                source.setPixel(x, y, qRgb(v, v, v));
            }
        const QString path = dir.filePath("halves.png");
        QVERIFY(source.save(path));
        Backend backend;
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(path)});
        QTRY_VERIFY(backend.sourceReady() && !backend.busy());
        const auto value = [&](Adjustments::Control c) { return backend.values()[c].toInt(); };
        backend.adjust(Adjustments::Saturation, 25);
        backend.finishAdjustment();
        // During a drag: the drag ends, and Auto tone is its own step.
        backend.adjust(Adjustments::Exposure, 120);
        QVERIFY(backend.autoTone());
        QVERIFY(value(Adjustments::Exposure) != 120);
        QCOMPARE(value(Adjustments::Saturation), 25);
        // The drag ended: moving Exposure again is a new step, not part of the old drag or Auto tone.
        const int toned = value(Adjustments::Exposure);
        backend.adjust(Adjustments::Exposure, toned + 10);
        backend.finishAdjustment();
        backend.undo();
        QCOMPARE(value(Adjustments::Exposure), toned);
        backend.undo();
        QCOMPARE(value(Adjustments::Exposure), 120);
        backend.undo();
        QCOMPARE(value(Adjustments::Exposure), 0);
        QCOMPARE(value(Adjustments::Saturation), 25);
        // The shown crop decides.
        backend.applyCrop(QRectF(0, 0, 0.5, 1));
        QVERIFY(backend.autoTone());
        const int dark = value(Adjustments::Exposure);
        backend.undo();
        backend.undo();
        backend.applyCrop(QRectF(0.5, 0, 0.5, 1));
        QVERIFY(backend.autoTone());
        QVERIFY2(dark > value(Adjustments::Exposure) + 100, qPrintable(QString("%1 vs %2").arg(dark).arg(value(Adjustments::Exposure))));
        QTRY_VERIFY(!backend.catalogSaving());
    }

    // Issue #241: each Upright mode sets Straighten and the perspective as one undo step, from the
    // photo's lines as measured before any warp, so the same photo always gives the same values
    // whatever mode came before. Nothing else changes but the crop kept inside the warped photo;
    // the stored recipe gains no key, and the mode isn't stored.
    void editSessionUprightsAsOneStep() {
        EditFixture f;
        const QSize size(600, 400);
        const auto fixture = architectureFixture(size, {-37, 42, 18});
        const QString path = f.dir.filePath("facade.png");
        QVERIFY(fixture.photo.save(path));
        QVERIFY(f.open({QFileInfo(path).canonicalFilePath()}) && f.show(0) && f.originals.sourceReady());
        QTRY_VERIFY(!f.session.saving());
        const auto storedRecipe = [&] {
            QJsonObject recipe;
            {
                auto database = QSqlDatabase::addDatabase("QSQLITE", "upright-test");
                database.setDatabaseName(f.catalog());
                if (database.open()) {
                    QSqlQuery query("SELECT recipe FROM photos", database);
                    if (query.next())
                        recipe = QJsonDocument::fromJson(query.value(0).toByteArray()).object();
                }
            }
            QSqlDatabase::removeDatabase("upright-test");
            return recipe;
        };
        f.edit.adjust(Adjustments::Exposure, 20);
        f.edit.finishAdjustment();
        QTRY_VERIFY(!f.session.saving());
        const QStringList keysBefore = storedRecipe().keys();
        QVERIFY(keysBefore.contains("exposure"));
        const Adjustments unwarped = f.photo().edits();
        // A drag in progress ends first, as its own step.
        f.edit.adjust(Adjustments::Contrast, 15);
        QMap<int, PhotoWarp> first;
        // (Full and Auto agree on this facade, so they don't follow each other: the same values again
        // are no step, as below.)
        for (const auto mode : {upright::Mode::Full, upright::Mode::Level, upright::Mode::Auto, upright::Mode::Vertical,
                                upright::Mode::Full, upright::Mode::Level, upright::Mode::Vertical, upright::Mode::Auto}) {
            const Adjustments before = f.photo().edits();
            const auto steps = f.photo().history.size();
            f.take();
            QVERIFY(f.edit.autoUpright(mode));
            QCOMPARE(f.edit.activeControl(), -1);
            QCOMPARE(f.photo().history.size(), steps + 1);
            QCOMPARE(f.photo().step, int(steps));
            QVERIFY(!f.take().join(" ").contains("status"));
            const Adjustments after = f.photo().edits();
            const PhotoWarp warp = warpOf(after);
            // The values the imaging solve gives the same pixels; the same each time.
            const auto solved = upright::solve(upright::measuredPhoto(f.originals.developedPreview(), unwarped), mode);
            QVERIFY(solved);
            QCOMPARE(warp, *solved);
            if (first.contains(int(mode)))
                QCOMPARE(warp, first[int(mode)]);
            first[int(mode)] = warp;
            if (mode == upright::Mode::Level)
                QVERIFY(warp.vertical == 0 && warp.horizontal == 0 && warp.straighten != 0);
            if (mode == upright::Mode::Vertical)
                QVERIFY(warp.horizontal == 0 && warp.vertical != 0);
            if (mode == upright::Mode::Full || mode == upright::Mode::Auto)
                QVERIFY(warp.vertical != 0 && warp.horizontal != 0);
            // Only Straighten and the perspective, and the crop kept inside the warped photo.
            QVERIFY(cropInsidePhoto(after.crop, size, warp));
            Adjustments rest = after;
            rest.straighten = before.straighten;
            rest.perspectiveVertical = before.perspectiveVertical;
            rest.perspectiveHorizontal = before.perspectiveHorizontal;
            rest.crop = before.crop;
            QVERIFY(rest == before);
            QCOMPARE(after.values[Adjustments::Contrast], 15);
            QVERIFY(f.edit.historyChanges().last() == QStringList{"geometry"} ||
                    f.edit.historyChanges().last() == (QStringList{"geometry", "crop"}));
            // One undo step back, one redo step forward.
            f.edit.undo();
            QVERIFY(f.photo().edits() == before);
            f.edit.redo();
            QVERIFY(f.photo().edits() == after);
        }
        // The same values again change nothing, so add no step.
        const auto steps = f.photo().history.size();
        QVERIFY(f.edit.autoUpright(upright::Mode::Auto));
        QVERIFY(f.edit.autoUpright(upright::Mode::Full));
        QCOMPARE(f.photo().history.size(), steps);
        QTRY_VERIFY(!f.session.saving());
        // No key but the existing ones it set, and nothing of the mode.
        const QJsonObject recipe = storedRecipe();
        QCOMPARE(recipe.value("straighten").toInt(), first[int(upright::Mode::Auto)].straighten);
        QCOMPARE(recipe.value("perspectiveVertical").toInt(), first[int(upright::Mode::Auto)].vertical);
        QCOMPARE(recipe.value("perspectiveHorizontal").toInt(), first[int(upright::Mode::Auto)].horizontal);
        const QStringList set{"contrast", "straighten", "perspectiveVertical", "perspectiveHorizontal", "crop"};
        for (const QString &key : recipe.keys())
            QVERIFY2(keysBefore.contains(key) || set.contains(key), qPrintable(key));
        QVERIFY(!QJsonDocument(recipe).toJson().contains("pright"));

        // A flipped photo: its lines are measured flipped, so the warp mirrors.
        f.edit.applyCrop(QRectF(0, 0, 1, 1), {}, EditSession::Geometry{0, true, false, 0, 0});
        QVERIFY(f.edit.autoUpright(upright::Mode::Full));
        const PhotoWarp unflipped = first[int(upright::Mode::Full)], mirrored = warpOf(f.photo().edits());
        QVERIFY2(qAbs(mirrored.straighten + unflipped.straighten) <= 1 && qAbs(mirrored.vertical - unflipped.vertical) <= 1 &&
                     qAbs(mirrored.horizontal + unflipped.horizontal) <= 1,
                 qPrintable(QString("%1/%2/%3").arg(mirrored.straighten).arg(mirrored.vertical).arg(mirrored.horizontal)));
        QVERIFY(f.photo().edits().flipHorizontal);
        QTRY_VERIFY(!f.session.saving());
    }

    // Issue #241: a photo without usable lines (one color, a smooth gradient, noise) changes nothing
    // in any mode, pushes no undo step, and says why (status 45); a mode out of range is refused.
    void uprightChangesNothingWithoutLines() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QSize size(600, 400);
        QImage flat(size, QImage::Format_RGB32);
        flat.fill(QColor(90, 110, 140));
        QImage gradient(size, QImage::Format_RGB32);
        QImage noise(size, QImage::Format_RGB32);
        QRandomGenerator random(241);
        for (int y = 0; y < size.height(); ++y)
            for (int x = 0; x < size.width(); ++x) {
                const int v = 40 + 180 * x / size.width();
                gradient.setPixel(x, y, qRgb(v, 200 - v / 2, 120));
                noise.setPixel(x, y, qRgb(random.bounded(256), random.bounded(256), random.bounded(256)));
            }
        QList<QUrl> urls;
        for (const auto &[name, image] : {std::pair{"flat.png", flat}, std::pair{"gradient.png", gradient},
                                          std::pair{"noise.png", noise}}) {
            QVERIFY(image.save(dir.filePath(name)));
            urls << QUrl::fromLocalFile(dir.filePath(name));
        }
        Backend backend;
        backend.openCatalog(dir.filePath("catalog.sqlite3"), urls);
        QTRY_VERIFY(backend.sourceReady() && !backend.busy());
        QSignalSpy status(&backend, &Backend::statusChanged);
        for (int row = 0; row < 3; ++row) {
            backend.select(row);
            QTRY_VERIFY(backend.sourceReady() && !backend.busy());
            backend.adjust(Adjustments::Exposure, 10);
            backend.finishAdjustment();
            const QVariantList values = backend.values();
            const bool canUndo = backend.canUndo();
            const int step = backend.historyStep();
            for (int mode = 0; mode < 4; ++mode) {
                status.clear();
                QVERIFY(!backend.autoUpright(mode));
                QCOMPARE(status.count(), 1);
                QCOMPARE(status.first().first().toInt(), 45);
                QCOMPARE(backend.values(), values);
                QCOMPARE(backend.straighten(), 0);
                QCOMPARE(backend.perspectiveVertical(), 0);
                QCOMPARE(backend.perspectiveHorizontal(), 0);
                QCOMPARE(backend.canUndo(), canUndo);
                QCOMPARE(backend.historyStep(), step);
            }
            status.clear();
            QVERIFY(!backend.autoUpright(-1));
            QVERIFY(!backend.autoUpright(4));
            QCOMPARE(status.count(), 0);
            QCOMPARE(backend.historyStep(), step);
        }
        QTRY_VERIFY(!backend.catalogSaving());
    }

    // Issue #13, second slice: a curve drag is one undo step, curves save with the photo, and reset
    // straightens them.
    void editsPointCurvesAsGestures() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QImage source(64, 48, QImage::Format_RGB32);
        source.fill(qRgb(100, 100, 100));
        const QString path = dir.filePath("gray.png");
        QVERIFY(source.save(path));
        const QString catalog = dir.filePath("catalog.sqlite3");
        const auto point = [](int x, int y) { return QVariant(QVariantList{x, y}); };
        const auto curve = [](Backend &backend, int c) {
            QList<QPoint> points;
            for (const QVariant &p : backend.curves()[c].toList())
                points << QPoint(p.toList()[0].toInt(), p.toList()[1].toInt());
            return points;
        };
        {
            Backend backend;
            backend.openCatalog(catalog, {QUrl::fromLocalFile(path)});
            QTRY_VERIFY(backend.sourceReady() && !backend.busy());
            QCOMPARE(backend.curves().size(), 4);
            QVERIFY(curve(backend, 0).isEmpty());
            QCOMPARE(backend.curveSamples(0, 3), (QVariantList{0.0, 0.5, 1.0}));
            // Invalid curves change nothing.
            QVERIFY(!backend.setCurve(0, {point(0, 0)}));
            QVERIFY(!backend.setCurve(0, {point(10, 0), point(5, 9)}));
            QVERIFY(!backend.setCurve(0, {point(0, 0), point(300, 9)}));
            QVERIFY(!backend.setCurve(4, {point(0, 0), point(255, 255)}));
            // Only numbers within 0..255: nothing wraps or truncates into range.
            QVERIFY(!backend.setCurve(0, {point(0, 0), QVariant(QVariantList{4294967396.0, 200}), point(255, 255)}));
            QVERIFY(!backend.setCurve(0, {point(0, 0), QVariant(QVariantList{1e300, 200}), point(255, 255)}));
            QVERIFY(!backend.setCurve(0, {point(0, 0), QVariant(QVariantList{QString("100"), 200}), point(255, 255)}));
            QVERIFY(!backend.setCurve(0, {point(0, 0), QVariant(QVariantList{-0.6, 200}), point(255, 255)}));
            QVERIFY(!backend.canUndo());
            // A straight curve isn't an edit: no undo step and nothing to save, but the points placed
            // on the line stay, to be pulled later. A drag that bends and straightens it again folds
            // back, its points kept.
            QVERIFY(backend.setCurve(0, {point(0, 0), point(255, 255)}));
            backend.finishAdjustment();
            QVERIFY(!backend.canUndo() && !backend.dirty());
            QVERIFY(backend.setCurve(0, {point(0, 0), point(128, 128), point(255, 255)}));
            backend.finishAdjustment();
            QVERIFY(!backend.canUndo() && !backend.dirty());
            QCOMPARE(curve(backend, 0), (QList<QPoint>{{0, 0}, {128, 128}, {255, 255}}));
            QVERIFY(backend.setCurve(0, {point(0, 0), point(128, 180), point(255, 255)}));
            QVERIFY(backend.canUndo() && backend.dirty());
            QVERIFY(backend.setCurve(0, {point(0, 0), point(64, 64), point(255, 255)}));
            backend.finishAdjustment();
            QVERIFY(!backend.canUndo() && !backend.dirty());
            QCOMPARE(curve(backend, 0), (QList<QPoint>{{0, 0}, {64, 64}, {255, 255}}));
            // A point on the line after a real edit: undo takes back that edit, not a curve step that
            // changed nothing.
            backend.adjust(Adjustments::Exposure, 20);
            backend.finishAdjustment();
            QVERIFY(backend.setCurve(0, {point(0, 0), point(64, 64), point(128, 128), point(255, 255)}));
            backend.undo();
            QCOMPARE(backend.values()[Adjustments::Exposure].toInt(), 0);
            QVERIFY(!backend.canUndo());
            // Reset clears points left on a straight curve, in place: nothing to undo.
            QVERIFY(backend.setCurve(0, {point(0, 0), point(64, 64), point(255, 255)}));
            backend.finishAdjustment();
            backend.reset();
            QVERIFY(curve(backend, 0).isEmpty());
            QVERIFY(!backend.canUndo() && !backend.dirty());
            // The map form QML may send works too.
            QVERIFY(backend.setCurve(0, {QVariantMap{{"x", 0}, {"y", 0}}, QVariantMap{{"x", 255}, {"y", 250}}}));
            backend.finishAdjustment();
            QCOMPARE(curve(backend, 0), (QList<QPoint>{{0, 0}, {255, 250}}));
            backend.undo();
            QVERIFY(!backend.canUndo());
            // A drag: adding a point and moving it is one step; the gray brightens.
            const int before = qRed(backend.preview().pixel(5, 5));
            QVERIFY(backend.setCurve(0, {point(0, 0), point(100, 120), point(255, 255)}));
            QVERIFY(backend.setCurve(0, {point(0, 0), point(100, 140), point(255, 255)}));
            QVERIFY(backend.setCurve(0, {point(0, 0), point(100, 160), point(255, 255)}));
            backend.finishAdjustment();
            QCOMPARE(curve(backend, 0), (QList<QPoint>{{0, 0}, {100, 160}, {255, 255}}));
            QVERIFY(qRed(backend.preview().pixel(5, 5)) > before + 40);
            QVERIFY(qAbs(backend.curveSamples(0, 256)[100].toDouble() - 160 / 255.0) < 1e-3);
            // The Blue curve is its own step, and a slider between them ends the curve's gesture.
            QVERIFY(backend.setCurve(3, {point(0, 0), point(128, 64), point(255, 255)}));
            backend.adjust(Adjustments::Exposure, 20);
            QVERIFY(backend.setCurve(3, {point(0, 0), point(128, 32), point(255, 255)}));
            backend.finishAdjustment();
            QVERIFY(qBlue(backend.preview().pixel(5, 5)) < qRed(backend.preview().pixel(5, 5)));
            backend.undo();
            QCOMPARE(curve(backend, 3), (QList<QPoint>{{0, 0}, {128, 64}, {255, 255}}));
            QCOMPARE(backend.values()[Adjustments::Exposure].toInt(), 20);
            backend.undo();
            QCOMPARE(backend.values()[Adjustments::Exposure].toInt(), 0);
            backend.undo();
            QVERIFY(curve(backend, 3).isEmpty());
            QCOMPARE(curve(backend, 0), (QList<QPoint>{{0, 0}, {100, 160}, {255, 255}}));
            backend.undo();
            QVERIFY(curve(backend, 0).isEmpty());
            QVERIFY(!backend.canUndo());
            backend.redo();
            backend.redo();
            QTRY_VERIFY(!backend.catalogSaving());
        }
        {
            Backend reopened;
            reopened.openCatalog(catalog);
            QTRY_VERIFY(reopened.sourceReady());
            QCOMPARE(curve(reopened, 0), (QList<QPoint>{{0, 0}, {100, 160}, {255, 255}}));
            QCOMPARE(curve(reopened, 3), (QList<QPoint>{{0, 0}, {128, 64}, {255, 255}}));
            // Straightening a curve, as Reset curve does, and resetting everything.
            QVERIFY(reopened.setCurve(3, {}));
            reopened.finishAdjustment();
            QVERIFY(curve(reopened, 3).isEmpty());
            reopened.reset();
            QVERIFY(curve(reopened, 0).isEmpty());
            QTRY_VERIFY(!reopened.catalogSaving());
        }
    }

    // Issue #13: the eyedropper samples where the click lands in the photo as shown, rotated and cropped.
    void picksWhiteBalanceWhereTheShownPhotoIs() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QRgb warm = qRgb(200, 180, 140), cool = qRgb(140, 170, 210);
        QImage source(400, 200, QImage::Format_RGB32);
        for (int y = 0; y < 200; ++y)
            for (int x = 0; x < 400; ++x)
                source.setPixel(x, y, x < 200 ? warm : cool);
        const QString path = dir.filePath("halves.png");
        QVERIFY(source.save(path));
        Backend backend;
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(path)});
        QTRY_VERIFY(backend.sourceReady() && !backend.busy());
        const auto expected = [](QRgb c) {
            return *neutralWhiteBalance(qRed(c) / 255.0, qGreen(c) / 255.0, qBlue(c) / 255.0);
        };
        const auto picked = [&](double x, double y) {
            if (backend.sampleWhiteBalance(x, y) != 0)
                return QPoint(999, 999);
            return QPoint(backend.values()[Adjustments::Temperature].toInt(), backend.values()[Adjustments::Tint].toInt());
        };
        const auto as = [](WhiteBalance b) { return QPoint(b.temperature, b.tint); };
        QCOMPARE(picked(0.25, 0.5), as(expected(warm)));
        QCOMPARE(picked(0.75, 0.5), as(expected(cool)));
        // Turned a quarter right, the warm left half is on top; a quarter left, at the bottom.
        backend.rotate(true);
        QCOMPARE(picked(0.5, 0.25), as(expected(warm)));
        QCOMPARE(picked(0.5, 0.75), as(expected(cool)));
        backend.rotate(false);
        backend.rotate(false);
        QCOMPARE(picked(0.5, 0.25), as(expected(cool)));
        QCOMPARE(picked(0.5, 0.75), as(expected(warm)));
        // Turned upside down, the left of the shown photo is the cool half.
        backend.rotate(false);
        QCOMPARE(picked(0.25, 0.5), as(expected(cool)));
        // Cropped to the shown photo's right half, which is now the warm one: its left quarter is warm.
        backend.applyCrop(QRectF(0.5, 0, 0.5, 1));
        QCOMPARE(picked(0.1, 0.5), as(expected(warm)));

        // A pick during a slider drag ends the drag first: the balance is its own undo step, and the
        // drag's next move starts a new one rather than folding into it.
        backend.reset();
        backend.adjust(Adjustments::Exposure, 40);
        const QPoint balance = picked(0.1, 0.5);
        QVERIFY(balance != QPoint(999, 999) && balance != QPoint(0, 0));
        backend.adjust(Adjustments::Exposure, 60);
        backend.finishAdjustment();
        backend.undo();
        QCOMPARE(backend.values()[Adjustments::Exposure].toInt(), 40);
        QCOMPARE(backend.values()[Adjustments::Temperature].toInt(), balance.x());
        backend.undo();
        QCOMPARE(backend.values()[Adjustments::Exposure].toInt(), 40);
        QCOMPARE(backend.values()[Adjustments::Temperature].toInt(), 0);

        // Transparent pixels, whatever color they hold, don't count.
        QImage holes(100, 100, QImage::Format_ARGB32);
        for (int y = 0; y < 100; ++y)
            for (int x = 0; x < 100; ++x)
                holes.setPixel(x, y, x % 2 ? qRgba(255, 0, 0, 0) : cool);
        QVERIFY(holes.save(dir.filePath("holes.png")));
        backend.importPhotos({QUrl::fromLocalFile(dir.filePath("holes.png"))});
        QTRY_VERIFY(!backend.busy() && backend.photos().size() == 2);
        backend.select(backend.photos().indexOf(QVariant("holes.png")));
        QTRY_VERIFY(backend.sourceReady() && !backend.busy());
        QCOMPARE(picked(0.5, 0.5), as(expected(cool)));
    }

    // Issue #12: the desktop export, single and batch, reads and develops in a wider chosen profile.
    void desktopExportKeepsWideColors() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("src") && QDir(dir.path()).mkpath("batch"));
        QImage image(16, 8, QImage::Format_RGB32);
        image.fill(qRgb(0, 255, 0));
        image.setColorSpace(QColorSpace(QColorSpace::AdobeRgb));
        QVERIFY(image.save(dir.filePath("src/adobe.png")));
        Backend backend;
        CatalogTestPicker picker;
        backend.setPicker(&picker);
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(dir.filePath("src/adobe.png"))});
        QTRY_VERIFY(backend.sourceReady() && !backend.busy() && backend.shownPhotoCount() == 1);
        backend.select(0);
        QTRY_VERIFY(backend.sourceReady() && !backend.busy());
        const auto kept = [](const QString &path) {
            const QImage read(path);
            const QRgb p = read.pixel(4, 4);
            return read.colorSpace() == QColorSpace(QColorSpace::AdobeRgb) && qRed(p) <= 1 && qGreen(p) >= 254 &&
                   qBlue(p) <= 1;
        };
        QSignalSpy status(&backend, &Backend::statusChanged);
        backend.exportPhoto(QUrl::fromLocalFile(dir.filePath("single.png")), false, false, 95, 0, 0, {}, 2);
        QTRY_VERIFY(!backend.busy() && !status.isEmpty());
        QCOMPARE(status.last().first().toInt(), 4);
        QVERIFY(kept(dir.filePath("single.png")));
        QSignalSpy finished(&backend, &Backend::batchExportFinished);
        backend.chooseBatchExportFolder(false, false, 95, 0, "{name}", 0, {}, 2, "png");
        backend.exportToFolder(QUrl::fromLocalFile(dir.filePath("batch")));
        QTRY_VERIFY(!backend.busy() && !finished.isEmpty());
        QCOMPARE(finished.takeLast().first().toInt(), 1);
        QVERIFY(kept(dir.filePath("batch/adobe.png")));
    }

    // Issue #12: Export shown reads and develops each photo at 16 bits when asked, and a JPEG batch at 8.
    void batchExportsAtSixteenBits() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("src") && QDir(dir.path()).mkpath("deep") && QDir(dir.path()).mkpath("jpeg"));
        SyntheticDng synthetic;
        synthetic.width = 128;
        synthetic.height = 64;
        QVERIFY(writeSyntheticDng(dir.filePath("src/c.dng"), synthetic));
        Backend backend;
        CatalogTestPicker picker;
        backend.setPicker(&picker);
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(dir.filePath("src/c.dng"))});
        QTRY_VERIFY(backend.sourceReady() && !backend.busy() && backend.shownPhotoCount() == 1);
        QSignalSpy finished(&backend, &Backend::batchExportFinished);
        backend.chooseBatchExportFolder(false, false, 95, 0, "{name}", 0, {}, 0, "tif", true);
        backend.exportToFolder(QUrl::fromLocalFile(dir.filePath("deep")));
        QTRY_VERIFY(!backend.busy() && !finished.isEmpty());
        QCOMPARE(finished.takeLast().first().toInt(), 1);
        QCOMPARE(readTiffWithLibtiff(dir.filePath("deep/c.tif")).bitsPerSample, 16);
        // From the RAW's 16-bit decode: more levels than an 8-bit one has.
        const QImage pixels = QImage(dir.filePath("deep/c.tif")).convertToFormat(QImage::Format_RGBX64);
        QSet<quint16> levels;
        for (int y = 0; y < pixels.height(); ++y)
            for (int x = 0; x < pixels.width(); ++x)
                levels.insert(reinterpret_cast<const QRgba64 *>(pixels.constScanLine(y))[x].green());
        QVERIFY2(levels.size() > 256, qPrintable(QString::number(levels.size())));
        // JPEG can't hold it, so the batch still writes.
        backend.chooseBatchExportFolder(false, false, 95, 0, "{name}", 0, {}, 0, "jpg", true);
        backend.exportToFolder(QUrl::fromLocalFile(dir.filePath("jpeg")));
        QTRY_VERIFY(!backend.busy() && !finished.isEmpty());
        QCOMPARE(finished.takeLast().first().toInt(), 1);
        QVERIFY(!QImage(dir.filePath("jpeg/c.jpg")).isNull());
    }

    void exportQueueRetriesOnlyUnfinishedPhotos() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("src") && QDir(dir.path()).mkpath("out"));
        const auto photo = [&](const QString &name, QSize size, QColor color) {
            QImage image(size, QImage::Format_RGB32);
            image.fill(color);
            return image.save(dir.filePath("src/" + name));
        };
        // A mixed-format selection: JPEG, PNG, a camera RAW, one whose original goes offline, and one
        // too wide for AVIF.
        QVERIFY(photo("a.jpg", QSize(40, 30), Qt::red) && photo("b.png", QSize(40, 30), Qt::blue));
        QVERIFY(writeSyntheticDng(dir.filePath("src/c.dng")));
        QVERIFY(photo("d.png", QSize(40, 30), Qt::green) && photo("wide.png", QSize(32769, 2), Qt::gray));
        const QStringList names{"a.jpg", "b.png", "c.dng", "d.png", "wide.png"};
        QList<QUrl> urls;
        for (const QString &name : names)
            urls << QUrl::fromLocalFile(dir.filePath("src/" + name));
        Backend backend;
        CatalogTestPicker picker;
        backend.setPicker(&picker);
        backend.openCatalog(dir.filePath("catalog.sqlite3"), urls);
        QTRY_VERIFY(backend.sourceReady() && !backend.busy() && backend.shownPhotoCount() == 5);
        const auto hash = [&](const QString &path) {
            QFile file(dir.filePath(path));
            return file.open(QIODevice::ReadOnly) ? QCryptographicHash::hash(file.readAll(), QCryptographicHash::Sha256)
                                                  : QByteArray();
        };
        QHash<QString, QByteArray> originals;
        for (const QString &name : names)
            originals[name] = hash("src/" + name);
        // An existing output with a name the export would take.
        QVERIFY(write(dir.filePath("out/a.avif"), "keep"));

        QAbstractItemModel *queue = backend.batchQueue();
        const auto job = [&](const QString &name) {
            for (int row = 0; row < queue->rowCount(); ++row) {
                const QModelIndex index = queue->index(row, 0);
                if (index.data(BatchQueueModel::NameRole).toString() == name)
                    return QVariantList{index.data(BatchQueueModel::StateRole), index.data(BatchQueueModel::ReasonRole),
                                        index.data(BatchQueueModel::OutputRole)};
            }
            return QVariantList();
        };
        using State = BatchExport::JobState;
        using Reason = BatchExport::JobReason;
        const auto is = [](State state, Reason reason = Reason::None, const QString &output = {}) {
            return QVariantList{int(state), int(reason), output};
        };
        QSignalSpy finished(&backend, &Backend::batchExportFinished);

        // Cancelled after the first photo: the rest aren't started.
        backend.chooseBatchExportFolder(false, false, 95, 0, "{name}", 0, {}, 0, "avif");
        backend.exportToFolder(QUrl::fromLocalFile(dir.filePath("out")));
        QVERIFY(backend.batchExportActive());
        QCOMPARE(queue->rowCount(), 5);
        backend.cancelBatchExport();
        QTRY_VERIFY(!finished.isEmpty() && !backend.busy());
        QCOMPARE(finished.takeLast(), (QVariantList{1, 0, 0, true}));
        const QStringList shown = [&] {
            QStringList order;
            for (int row = 0; row < queue->rowCount(); ++row)
                order << queue->index(row, 0).data(BatchQueueModel::NameRole).toString();
            return order;
        }();
        const QString first = shown.first();
        QCOMPARE(job(first).first().toInt(), int(State::Written));
        for (const QString &name : shown.mid(1))
            QCOMPARE(job(name), is(State::NotStarted));
        QVERIFY(backend.batchExportCanRetry());

        // Retrying runs only the unfinished photos, each with a specific reason when it isn't written.
        QVERIFY(QFile::rename(dir.filePath("src/d.png"), dir.filePath("d-away.png")));
        backend.retryBatchExport();
        QTRY_VERIFY(!finished.isEmpty() && !backend.busy());
        QCOMPARE(backend.batchExportTotal(), 4);
        QCOMPARE(finished.takeLast(), (QVariantList{2, 1, 1, false}));
        QCOMPARE(job("a.jpg"), is(State::Written, Reason::None, "a-2.avif"));
        QCOMPARE(job("b.png"), is(State::Written, Reason::None, "b.avif"));
        QCOMPARE(job("c.dng"), is(State::Written, Reason::None, "c.avif"));
        QCOMPARE(job("d.png"), is(State::Skipped, Reason::Offline));
        QCOMPARE(job("wide.png"), is(State::Failed, Reason::TooLarge));

        // Back online, the next retry writes it, and nothing written before is written again.
        QVERIFY(QFile::rename(dir.filePath("d-away.png"), dir.filePath("src/d.png")));
        backend.retryBatchExport();
        QTRY_VERIFY(!finished.isEmpty() && !backend.busy());
        QCOMPARE(backend.batchExportTotal(), 2);
        QCOMPARE(finished.takeLast(), (QVariantList{1, 0, 1, false}));
        QCOMPARE(job("d.png"), is(State::Written, Reason::None, "d.avif"));
        QCOMPARE(QDir(dir.filePath("out")).entryList(QDir::Files),
                 (QStringList{"a-2.avif", "a.avif", "b.avif", "c.avif", "d.avif"}));
        // The existing output and every original are unchanged.
        QCOMPARE(hash("out/a.avif"), QCryptographicHash::hash("keep", QCryptographicHash::Sha256));
        for (const QString &name : names)
            QCOMPARE(hash("src/" + name), originals[name]);

        // Retrying while the export runs is refused.
        QSignalSpy status(&backend, &Backend::statusChanged);
        QVERIFY(QDir(dir.path()).mkpath("again"));
        backend.chooseBatchExportFolder(false, false, 95, 0, "{name}", 0, {}, 0, "png");
        backend.exportToFolder(QUrl::fromLocalFile(dir.filePath("again")));
        QVERIFY(backend.batchExportActive());
        backend.retryBatchExport();
        QCOMPARE(status.last().first().toInt(), 16);
        QTRY_VERIFY(!finished.isEmpty() && !backend.busy());
        QCOMPARE(finished.takeLast(), (QVariantList{5, 0, 0, false}));
        QVERIFY(!backend.batchExportCanRetry());
        // A folder that's gone is reported; clearing forgets the jobs.
        QVERIFY(QDir(dir.filePath("again")).removeRecursively());
        QVERIFY(QFile::rename(dir.filePath("src/d.png"), dir.filePath("d-away.png")));
        backend.chooseBatchExportFolder(false, false, 95, 0, "{name}", 0, {}, 0, "avif");
        backend.exportToFolder(QUrl::fromLocalFile(dir.path()));
        QTRY_VERIFY(!finished.isEmpty() && !backend.busy());
        finished.clear();
        QVERIFY(backend.batchExportCanRetry());
        QVERIFY(QDir(dir.path()).mkpath("gone"));
        QVERIFY(QFile::rename(dir.filePath("d-away.png"), dir.filePath("src/d.png")));
        backend.clearBatchQueue();
        QCOMPARE(queue->rowCount(), 0);
        QVERIFY(!backend.batchExportCanRetry());
        backend.chooseBatchExportFolder(false, false, 95, 0, "{name}", 0, {}, 0, "avif");
        backend.exportToFolder(QUrl::fromLocalFile(dir.filePath("gone")));
        QTRY_VERIFY(!finished.isEmpty() && !backend.busy());
        QVERIFY(backend.batchExportCanRetry());
        QVERIFY(QDir(dir.filePath("gone")).removeRecursively());
        backend.retryBatchExport();
        QCOMPARE(status.last().first().toInt(), 21);
        QVERIFY(!backend.busy());
        // Restoring a backup replaces the library, so the queue of the old one is cleared.
        QVERIFY(backend.batchExportCanRetry() && queue->rowCount() == 5);
        backend.createCatalogBackup(QUrl::fromLocalFile(dir.filePath("backup.sqlite3")));
        QTRY_VERIFY(!backend.catalogTransfer() && !backend.busy());
        backend.restoreCatalogBackup(QUrl::fromLocalFile(dir.filePath("backup.sqlite3")));
        QTRY_VERIFY(!backend.catalogTransfer() && !backend.busy() && backend.sourceReady());
        QVERIFY2(backend.catalogTransferError().isEmpty(), qPrintable(backend.catalogTransferError()));
        QCOMPARE(queue->rowCount(), 0);
        QVERIFY(!backend.batchExportCanRetry());
    }

    void exportsTheShownPhotosIntoAFolder() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("one") && QDir(dir.path()).mkpath("two") && QDir(dir.path()).mkpath("three"));
        QVERIFY(QDir(dir.path()).mkpath("out"));
        const auto photo = [&](const QString &path, QColor color) {
            QImage image(40, 30, QImage::Format_RGB32);
            image.fill(color);
            return image.save(dir.filePath(path));
        };
        QVERIFY(photo("one/IMG.jpg", Qt::red) && photo("two/IMG.jpg", Qt::blue) && photo("three/other.png", Qt::green));
        Backend backend;
        CatalogTestPicker picker;
        backend.setPicker(&picker);
        // In a catalog, which also reserves the originals' paths.
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(dir.filePath("one/IMG.jpg")),
                                                             QUrl::fromLocalFile(dir.filePath("two/IMG.jpg")),
                                                             QUrl::fromLocalFile(dir.filePath("three/other.png"))});
        QTRY_VERIFY(backend.sourceReady() && !backend.busy() && backend.shownPhotoCount() == 3);
        QCOMPARE(backend.batchExportNameExample("{name}-web"), QString("IMG-web.jpg"));
        QCOMPARE(backend.batchExportNameExample("{counter}"), QString("001.jpg"));
        QCOMPARE(backend.batchExportNameExample("{name}", "avif"), QString("IMG.avif"));
        QVERIFY(backend.batchExportNameExample("{name}", "dng").isEmpty());
        QVERIFY(backend.batchExportNameExample("{nam}").isEmpty());
        // An edit not yet exported.
        backend.adjust(Adjustments::Exposure, 30);
        backend.finishAdjustment();
        QVERIFY(backend.dirty());

        QSignalSpy status(&backend, &Backend::statusChanged);
        QSignalSpy finished(&backend, &Backend::batchExportFinished);
        const auto run = [&](const QString &folder, const QString &nameTemplate, int longEdge = 0,
                             bool metadata = false) {
            const int requests = picker.exportFolderRequests;
            backend.chooseBatchExportFolder(metadata, false, 95, longEdge, nameTemplate);
            if (picker.exportFolderRequests != requests + 1)
                return QVariantList();
            backend.exportToFolder(QUrl::fromLocalFile(folder));
            if (!QTest::qWaitFor([&] { return !backend.busy() && !finished.isEmpty(); }))
                return QVariantList();
            return finished.takeLast();
        };
        const auto colorOf = [&](const QString &path) {
            const QImage image(dir.filePath(path));
            return image.pixelColor(image.width() / 2, image.height() / 2);
        };
        const auto near = [](QColor a, QColor b) {
            return std::abs(a.red() - b.red()) < 40 && std::abs(a.green() - b.green()) < 40 &&
                   std::abs(a.blue() - b.blue()) < 40;
        };

        // In the order shown, named in the folder without replacing what is there, at the chosen size.
        QVERIFY(write(dir.filePath("out/IMG-edited.jpg"), "taken"));
        QCOMPARE(run(dir.filePath("out"), defaultNameTemplate, 20), (QVariantList{3, 0, 0, false}));
        QFile taken(dir.filePath("out/IMG-edited.jpg"));
        QVERIFY(taken.open(QIODevice::ReadOnly));
        QCOMPARE(taken.readAll(), QByteArray("taken"));
        QCOMPARE(QImage(dir.filePath("out/IMG-edited-2.jpg")).size(), QSize(20, 15));
        QVERIFY(near(colorOf("out/IMG-edited-3.jpg"), Qt::blue));
        QVERIFY(QFileInfo::exists(dir.filePath("out/other-edited.jpg")));
        // The red photo carries its edit, so it's brighter than the source's red alone allows.
        QVERIFY(colorOf("out/IMG-edited-2.jpg").red() > 200);
        QVERIFY(!backend.dirty());
        QVERIFY(!backend.batchExportActive() && backend.batchExportDone() == 3 && backend.batchExportTotal() == 3);

        // A photo whose original is gone is skipped and the rest continue; a missing original's path
        // isn't taken, even in its own folder.
        QVERIFY(QFile::remove(dir.filePath("three/other.png")));
        QVERIFY(QFile::rename(dir.filePath("one/IMG.jpg"), dir.filePath("one-away.jpg")));
        QCOMPARE(run(dir.filePath("one"), "{name}"), (QVariantList{1, 2, 0, false}));
        QVERIFY(!QFileInfo::exists(dir.filePath("one/IMG.jpg")));
        QVERIFY(near(colorOf("one/IMG-2.jpg"), Qt::blue));
        // Nor through a symlink to its folder, or a relative folder.
        QVERIFY(QFile::link(dir.filePath("one"), dir.filePath("link")));
        QCOMPARE(run(dir.filePath("link"), "{name}"), (QVariantList{1, 2, 0, false}));
        QVERIFY(!QFileInfo::exists(dir.filePath("one/IMG.jpg")));
        QVERIFY(near(colorOf("one/IMG-3.jpg"), Qt::blue));
        // A relative folder is refused even where it names a real one.
        {
            const QString previous = QDir::currentPath();
            const auto back = qScopeGuard([&] { QDir::setCurrent(previous); });
            QVERIFY(QDir::setCurrent(dir.path()));
            QVERIFY(QFileInfo(QUrl("file:out").toLocalFile()).isDir());
            backend.chooseBatchExportFolder(false, false, 95, 0, "{name}");
            backend.exportToFolder(QUrl("file:out"));
            QCOMPARE(status.last().first().toInt(), 15);
        }
        // A folder the catalog recorded that is now a symlink still keeps the original's name free.
        QVERIFY(QDir(dir.path()).rename("one", "one-real"));
        QVERIFY(QFile::link(dir.filePath("one-real"), dir.filePath("one")));
        QCOMPARE(run(dir.filePath("one-real"), "{name}"), (QVariantList{1, 2, 0, false}));
        QVERIFY(!QFileInfo::exists(dir.filePath("one-real/IMG.jpg")));
        QVERIFY(QFile::remove(dir.filePath("one")));
        QVERIFY(QDir(dir.path()).rename("one-real", "one"));
        QVERIFY(QFile::rename(dir.filePath("one-away.jpg"), dir.filePath("one/IMG.jpg")));

        // The batch takes the output sharpening with the other choices, checked before the chooser.
        {
            const int requests = picker.exportFolderRequests;
            backend.chooseBatchExportFolder(false, false, 95, 0, "{counter}", 4);
            QCOMPARE(picker.exportFolderRequests, requests);
            QCOMPARE(status.last().first().toInt(), 5);
        }

        // {counter} counts on in the folder, with the metadata embedded when asked.
        QVERIFY(QDir(dir.path()).mkpath("counted"));
        QCOMPARE(backend.setMetadataField("title", "Batch harbour"), QString());
        QCOMPARE(run(dir.filePath("counted"), "{counter}", 0, true), (QVariantList{2, 1, 0, false}));
        QCOMPARE(QDir(dir.filePath("counted")).entryList(QDir::Files), (QStringList{"001.jpg", "002.jpg"}));
        QVERIFY(near(colorOf("counted/002.jpg"), Qt::blue));
        const auto bytes = [&](const QString &path) {
            QFile file(dir.filePath(path));
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        };
        QVERIFY(bytes("counted/001.jpg").contains("Batch harbour"));
        QVERIFY(!bytes("counted/002.jpg").contains("Batch harbour"));


        // Cancelling stops after the photo being written.
        QVERIFY(QDir(dir.path()).mkpath("cancelled"));
        backend.chooseBatchExportFolder(false, false, 95, 0, "{counter}");
        backend.exportToFolder(QUrl::fromLocalFile(dir.filePath("cancelled")));
        QVERIFY(backend.batchExportActive() && backend.busy());
        backend.cancelBatchExport();
        QVERIFY(backend.batchExportCancelling());
        QTRY_VERIFY(!finished.isEmpty());
        QCOMPARE(finished.takeLast(), (QVariantList{1, 0, 0, true}));
        QCOMPARE(QDir(dir.filePath("cancelled")).entryList(QDir::Files), QStringList{"001.jpg"});
        QVERIFY(!backend.busy());

        // Refusals: invalid choices before the folder chooser, and a folder that isn't one.
        const int requests = picker.exportFolderRequests;
        backend.chooseBatchExportFolder(false, false, 0, 0, defaultNameTemplate);
        backend.chooseBatchExportFolder(false, false, 95, 0, "{nam}");
        QCOMPARE(picker.exportFolderRequests, requests);
        QCOMPARE(status.last().first().toInt(), 5);
        backend.chooseBatchExportFolder(false, false, 95, 0, defaultNameTemplate);
        backend.exportToFolder(QUrl::fromLocalFile(dir.filePath("absent")));
        QCOMPARE(status.last().first().toInt(), 15);
        QVERIFY(!backend.busy() && finished.isEmpty());
        // The folder answer counts once.
        backend.exportToFolder(QUrl::fromLocalFile(dir.filePath("out")));
        QVERIFY(!backend.busy() && finished.isEmpty());
    }

    void namesExportsFromATemplateWithoutCollisions() {
        QVERIFY(isValidNameTemplate("{name}-edited") && isValidNameTemplate("plain"));
        QVERIFY(isValidNameTemplate("{date}_{time} {title} {counter}"));
        for (const QString bad : {"", "{nam}", "{name", "name}", "{{name}}", "a/b", "{}"})
            QVERIFY2(!isValidNameTemplate(bad), qPrintable(bad));
        QVERIFY(isValidNameTemplate(QString(200, 'x')) && !isValidNameTemplate(QString(201, 'x')));

        const ExportNameFields fields{"IMG_0001", "2024-06-15T14:30:45.5+10:00", "Harbour at dawn"};
        QCOMPARE(expandNameTemplate(defaultNameTemplate, fields), QString("IMG_0001-edited"));
        QCOMPARE(expandNameTemplate("{date}_{time} {title}", fields), QString("2024-06-15_14-30-45 Harbour at dawn"));
        QCOMPARE(expandNameTemplate("{name}-{counter}", fields, 7), QString("IMG_0001-007"));
        QCOMPARE(expandNameTemplate("{name}-{counter}", fields, 1234), QString("IMG_0001-1234"));
        QCOMPARE(expandNameTemplate("{nam}", fields), QString());
        // Unknown values are empty, and what is left is trimmed; nothing left is "photo".
        QCOMPARE(expandNameTemplate("{date}-{name}", {"IMG", {}, {}}), QString("IMG"));
        QCOMPARE(expandNameTemplate("{title}", {"IMG", {}, {}}), QString("photo"));
        QCOMPARE(expandNameTemplate("{title}", {"IMG", {}, "..."}), QString("photo"));
        // A title can't make a path, a hidden file, or a broken name.
        QCOMPARE(expandNameTemplate("{title}", {"IMG", {}, "../etc/passwd"}), QString("etc-passwd"));
        QCOMPARE(expandNameTemplate("{title}", {"IMG", {}, QString("a\nb\\c") + QChar(0x202e) + "d"}),
                 QString("a b-c-d"));
        const QString emoji = QString::fromUtf8("Sea \xF0\x9F\x8C\x8A");
        QCOMPARE(expandNameTemplate("{title}", {"IMG", {}, emoji}), emoji);
        // At most 200 UTF-8 bytes, never half a character.
        const QString wide = expandNameTemplate("{title}", {"IMG", {}, QString(150, QChar(0x6d77))});
        QCOMPARE(wide.toUtf8().size(), 198);
        const QString emojis = expandNameTemplate("{title}", {"IMG", {}, QString::fromUtf8(QByteArray(
                                                                              "\xF0\x9F\x8C\x8A").repeated(60))});
        QCOMPARE(emojis.toUtf8().size(), 200);
        QVERIFY(!emojis.back().isHighSurrogate());
        // The cap never cuts the counter, which stays where the template puts it.
        const ExportNameFields longTitle{"IMG", {}, QString(70, QChar(0x5199))};
        const QString counted = expandNameTemplate("{title}-{counter}", longTitle, 12);
        QVERIFY(counted.endsWith("-012"));
        QVERIFY(counted.toUtf8().size() <= 200);
        // A joiner alone isn't a name, and one isn't left at an edge.
        QCOMPARE(expandNameTemplate("{title}", {"IMG", {}, QString(QChar(0x200d))}), QString("photo"));
        QCOMPARE(expandNameTemplate("photo{title}", {"IMG", {}, QString(QChar(0x200d))}), QString("photo"));
        QVERIFY(expandNameTemplate("{counter} {title}", {"IMG", {}, QString(300, 'a')}, 9999).startsWith("9999 a"));
        // Characters removable drives refuse, invisible ones, and a typed private-use character that
        // isn't a counter; an emoji sequence's joiner stays.
        QCOMPARE(expandNameTemplate("{title}", {"IMG", {}, "What? <a|b> \"c\": *"}), QString("What- -a-b- -c"));
        QCOMPARE(expandNameTemplate("{title}", {"IMG", {}, QString("a") + QChar(0x200b) + QChar(0x200e) + "b"}),
                 QString("a--b"));
        QCOMPARE(expandNameTemplate(QString("x") + QChar(0xe000) + "{counter}", {"IMG", {}, QString(QChar(0xe000))}, 5),
                 QString("x-005"));
        const QString family = QString::fromUtf8("\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9");
        QCOMPARE(expandNameTemplate("{title}", {"IMG", {}, family}), family);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QCOMPARE(availableExportPath(dir.path(), defaultNameTemplate, fields, "jpg"),
                 dir.filePath("IMG_0001-edited.jpg"));
        QVERIFY(write(dir.filePath("IMG_0001-edited.jpg"), "x"));
        QVERIFY(write(dir.filePath("IMG_0001-edited-2.jpg"), "x"));
        QCOMPARE(availableExportPath(dir.path(), defaultNameTemplate, fields, "jpg"),
                 dir.filePath("IMG_0001-edited-3.jpg"));
        // Another suffix is another name.
        QCOMPARE(availableExportPath(dir.path(), defaultNameTemplate, fields, "png"),
                 dir.filePath("IMG_0001-edited.png"));
        // With {counter}, the first free number; a dangling symlink counts as taken.
        QVERIFY(write(dir.filePath("IMG_0001-001.jpg"), "x"));
        QVERIFY(QFile::link(dir.filePath("missing"), dir.filePath("IMG_0001-002.jpg")));
        QCOMPARE(availableExportPath(dir.path(), "{name}-{counter}", fields, "jpg"), dir.filePath("IMG_0001-003.jpg"));
        QVERIFY(availableExportPath(dir.path(), "{nam}", fields, "jpg").isEmpty());
        // A long name still counts on.
        const QString first = availableExportPath(dir.path(), "{title}-{counter}", longTitle, "jpg");
        QVERIFY(first.endsWith("-001.jpg"));
        QVERIFY(write(first, "x"));
        QVERIFY(availableExportPath(dir.path(), "{title}-{counter}", longTitle, "jpg").endsWith("-002.jpg"));
    }

    // Issue #15: edit presets keep only their groups' fields, round-trip exactly, and a malformed store
    // or preset file is refused whole.
    // Issue #144: camera profiles are copied into a store, named by their contents' hash.
    void storesCameraProfilesByTheirContents() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray previous = qgetenv("XDG_DATA_HOME");
        const bool hadPrevious = qEnvironmentVariableIsSet("XDG_DATA_HOME");
        const auto restore = qScopeGuard([&] {
            hadPrevious ? qputenv("XDG_DATA_HOME", previous) : qunsetenv("XDG_DATA_HOME");
        });
        qputenv("XDG_DATA_HOME", dir.filePath("data").toUtf8());
        const QString store = dir.filePath("data/photolab/profiles");
        QCOMPARE(cameraProfileStorePath(), store);
        QVERIFY(storedCameraProfiles().isEmpty());
        QVERIFY(QDir().mkpath(dir.filePath("in")));

        const QByteArray dcpBytes = syntheticDcp({{50708, {2, {}, "Testmaker Bayer 1"}},
                                                  {50721, {10, {1, 0, 0, 0, 1, 0, 0, 0, 1}, {}}},
                                                  {50936, {2, {}, "Zeta neutral"}}});
        QVERIFY(write(dir.filePath("in/camera.dcp"), dcpBytes));
        const auto imported = importCameraProfile(dir.filePath("in/camera.dcp"));
        QCOMPARE(int(imported.status), int(ProfileStatus::Read));
        QVERIFY(!imported.failedToWrite);
        const QString dcpId =
            QString::fromLatin1(QCryptographicHash::hash(dcpBytes, QCryptographicHash::Sha256).toHex()) + ".dcp";
        QCOMPARE(imported.profile.id, dcpId);
        QVERIFY(isCameraProfileId(dcpId));
        QCOMPARE(imported.profile.name, QString("Zeta neutral"));
        QCOMPARE(imported.profile.cameraModel, QString("Testmaker Bayer 1"));
        QFile stored(QDir(store).filePath(dcpId));
        QVERIFY(stored.open(QIODevice::ReadOnly));
        QCOMPARE(stored.readAll(), dcpBytes);
        // The same profile again, from anywhere, is the same entry.
        QVERIFY(write(dir.filePath("in/copy.dcp"), dcpBytes));
        QCOMPARE(importCameraProfile(dir.filePath("in/copy.dcp")).profile.id, dcpId);
        QCOMPARE(QDir(store).entryList({"*.dcp", "*.icc"}, QDir::Files).size(), 1);

        // An ICC profile, named by its description; without one, by its file name.
        QColorSpace wide(QColorSpace::AdobeRgb);
        wide.setDescription("Alpha studio");
        QVERIFY(write(dir.filePath("in/studio.icc"), wide.iccProfile()));
        const auto icc = importCameraProfile(dir.filePath("in/studio.icc"));
        QCOMPARE(int(icc.status), int(ProfileStatus::Read));
        QVERIFY(icc.profile.id.endsWith(".icc"));
        QCOMPARE(icc.profile.name, QString("Alpha studio"));
        QCOMPARE(int(icc.profile.kind), int(ProfileKind::Icc));
        const QByteArray unnamedDcp = syntheticDcp({{50721, {10, {2, 0, 0, 0, 1, 0, 0, 0, 1}, {}}}});
        QVERIFY(write(dir.filePath("in/Mid  light.dcp"), unnamedDcp));
        QCOMPARE(importCameraProfile(dir.filePath("in/Mid  light.dcp")).profile.name, QString("Mid light"));
        // Added again under another file name, it keeps the first.
        QVERIFY(write(dir.filePath("in/other.dcp"), unnamedDcp));
        QCOMPARE(importCameraProfile(dir.filePath("in/other.dcp")).profile.name, QString("Mid light"));

        // Listed by name.
        const auto listed = storedCameraProfiles();
        QCOMPARE(listed.size(), 3);
        QCOMPARE(listed[0].name, QString("Alpha studio"));
        QCOMPARE(listed[1].name, QString("Mid light"));
        QCOMPARE(listed[2].id, dcpId);

        // What isn't a profile Photo Lab can use is refused, and nothing is written.
        QVERIFY(write(dir.filePath("in/notes.txt"), "not a profile"));
        QCOMPARE(int(importCameraProfile(dir.filePath("in/notes.txt")).status), int(ProfileStatus::NotProfile));
        QVERIFY(write(dir.filePath("in/gray.icc"),
                      QColorSpace(QPointF(0.3457, 0.3585), QColorSpace::TransferFunction::SRgb).iccProfile()));
        QCOMPARE(int(importCameraProfile(dir.filePath("in/gray.icc")).status), int(ProfileStatus::Unsupported));
        QCOMPARE(int(importCameraProfile(dir.filePath("in/missing.dcp")).status), int(ProfileStatus::Unreadable));
        QCOMPARE(QDir(store).entryList({"*.dcp", "*.icc"}, QDir::Files).size(), 3);

        // Loading checks the contents against the id.
        QCOMPARE(int(loadCameraProfile(dcpId).status), int(ProfileStatus::Read));
        QCOMPARE(loadCameraProfile(dcpId).camera.name, QString("Zeta neutral"));
        QCOMPARE(int(loadCameraProfile(QString(64, '0') + ".dcp").status), int(ProfileStatus::Unreadable));
        QCOMPARE(int(loadCameraProfile("../in/camera.dcp").status), int(ProfileStatus::Unreadable));
        QVERIFY(write(QDir(store).filePath(dcpId), unnamedDcp));
        QCOMPARE(int(loadCameraProfile(dcpId).status), int(ProfileStatus::Unreadable));
        QCOMPARE(storedCameraProfiles().size(), 2);
        // Adding it again repairs it.
        QCOMPARE(importCameraProfile(dir.filePath("in/camera.dcp")).profile.id, dcpId);
        QCOMPARE(int(loadCameraProfile(dcpId).status), int(ProfileStatus::Read));

        // A store that can't be written.
        QVERIFY(write(dir.filePath("blocked"), "a file"));
        const auto blocked = importCameraProfile(dir.filePath("in/camera.dcp"), dir.filePath("blocked/profiles"));
        QCOMPARE(int(blocked.status), int(ProfileStatus::Read));
        QVERIFY(blocked.failedToWrite);
    }

    // Red against blue over a whole image: its sign tells a camera profile that swaps them.
    static double redOverBlue(const QImage &image) {
        const QImage rgb = image.convertToFormat(QImage::Format_RGB888);
        double sum = 0;
        for (int y = 0; y < rgb.height(); ++y)
            for (int x = 0; x < rgb.width(); ++x) {
                const QColor c = rgb.pixelColor(x, y);
                sum += c.red() - c.blue();
            }
        return rgb.isNull() ? 0 : sum / (rgb.width() * rgb.height());
    }
    // A DCP for the synthetic DNG whose forward matrix swaps red and blue, so it can't be missed.
    static QByteArray swappingDcp() {
        const QList<double> swapped{0.1430804, 0.3850649, 0.4360747, 0.0606169, 0.7168786, 0.2225045,
                                    0.7141733, 0.0971045, 0.0139322};
        return syntheticDcp({{50708, {2, {}, "Testmaker Bayer 1"}},
                             {50721, {10, {1, 0, 0, 0, 1, 0, 0, 0, 1}, {}}},
                             {50778, {3, {21}, {}}},
                             {50936, {2, {}, "Swapped <b>test</b>"}},
                             {50964, {10, swapped, {}}}});
    }

    // Issue #144, slice 3b: the open RAW develops through its chosen profile in the preview and in
    // both exports; a missing profile shows the built-in color under a notice and isn't exported.
    // Issue #144, slice 4: a look is chosen from the store for any photo, applied before the
    // adjustments by its amount in the editor and exports, undone like any step, copied by paste, and
    // when the store loses it, shown without it under a notice and refused for export.
    void developsAndExportsThroughTheLook() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray previous = qgetenv("XDG_DATA_HOME");
        const bool hadPrevious = qEnvironmentVariableIsSet("XDG_DATA_HOME");
        const auto restore = qScopeGuard([&] {
            hadPrevious ? qputenv("XDG_DATA_HOME", previous) : qunsetenv("XDG_DATA_HOME");
        });
        qputenv("XDG_DATA_HOME", dir.filePath("data").toUtf8());
        QVERIFY(QDir().mkpath(dir.filePath("src")) && QDir().mkpath(dir.filePath("out")));
        for (const QString name : {"a", "b"}) {
            QImage png(8, 8, QImage::Format_RGB32);
            // Different, or the second is taken for the first.
            png.fill(QColor(200, 100, name == QString("a") ? 20 : 30));
            QVERIFY(png.save(dir.filePath("src/" + name + ".png")));
        }
        // Red and blue change places.
        QByteArray cube = "TITLE \"Swap <b>look</b>\"\nLUT_3D_SIZE 2\n";
        for (int i = 0; i < 8; ++i)
            cube += QByteArray::number(i >> 2 & 1) + ' ' + QByteArray::number(i >> 1 & 1) + ' ' + QByteArray::number(i & 1) + '\n';
        QVERIFY(write(dir.filePath("swap.cube"), cube));
        const auto imported = importLook(dir.filePath("swap.cube"));
        QCOMPARE(int(imported.status), int(CubeStatus::Read));
        const QString id = imported.look.id;

        Backend backend;
        CatalogTestPicker picker;
        backend.setPicker(&picker);
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(dir.filePath("src/a.png")),
                                                              QUrl::fromLocalFile(dir.filePath("src/b.png"))});
        QTRY_VERIFY(!backend.busy() && backend.shownPhotoCount() == 2);
        backend.select(0);
        QTRY_VERIFY(backend.sourceReady() && !backend.busy());
        QVERIFY(backend.lookAvailable());
        QTRY_COMPARE(backend.looks().size(), 1);
        QCOMPARE(backend.looks().first().toMap().value("name").toString(), QString("Swap <b>look</b>"));
        // Only a look in the store, and an amount only with a look.
        QVERIFY(!backend.setLook(QString(64, 'a') + ".cube"));
        QVERIFY(!backend.setLook("../swap.cube"));
        QVERIFY(!backend.setLookAmount(50));
        const double before = redOverBlue(backend.preview());
        QVERIFY2(before > 100, qPrintable(QString::number(before)));

        QSignalSpy status(&backend, &Backend::statusChanged);
        const auto exportTo = [&](const QString &name) {
            status.clear();
            backend.exportPhoto(QUrl::fromLocalFile(dir.filePath(name)), false);
            [&] { QTRY_VERIFY(!backend.busy() && !status.isEmpty()); }();
            return status.last().first().toInt();
        };
        QVERIFY(backend.setLook(id));
        // Not read yet, the table is read on a worker, not while the window waits: for a moment
        // the photo shows without it.
        QVERIFY(redOverBlue(backend.preview()) > 100);
        QCOMPARE(backend.lookId(), id);
        QCOMPARE(backend.lookName(), QString("Swap <b>look</b>"));
        QCOMPARE(backend.lookAmount(), 100);
        QVERIFY(!backend.lookMissing());
        QTRY_VERIFY2(redOverBlue(backend.preview()) < -100, qPrintable(QString::number(redOverBlue(backend.preview()))));
        QCOMPARE(exportTo("out/looked.png"), 4);
        QCOMPARE(QImage(dir.filePath("out/looked.png")).pixel(3, 3), qRgb(20, 100, 200));
        // Before the adjustments: a look that sets red to a quarter, brightened by exposure after,
        // ends above a quarter; brightened first, it would stay at a quarter.
        QByteArray quarter = "LUT_3D_SIZE 2\n";
        for (int i = 0; i < 8; ++i)
            quarter += "0.25 " + QByteArray::number(i >> 1 & 1) + ' ' + QByteArray::number(i >> 2 & 1) + '\n';
        QVERIFY(write(dir.filePath("quarter.cube"), quarter));
        // Added as the picker adds it, which lists it and chooses it.
        backend.addLookFrom(QUrl::fromLocalFile(dir.filePath("quarter.cube")));
        QTRY_VERIFY(!backend.lookId().isEmpty() && backend.lookId() != id);
        backend.adjust(Adjustments::Exposure, 100);
        backend.finishAdjustment();
        QCOMPARE(exportTo("out/brightened.png"), 4);
        const QColor brightened = QImage(dir.filePath("out/brightened.png")).pixelColor(3, 3);
        // In linear light: a quarter (64) doubled is about 90.
        QVERIFY2(brightened.red() > 80, qPrintable(brightened.name()));
        backend.undo();
        backend.undo();
        QCOMPARE(backend.lookId(), id);
        // An amount of 50 mixes halfway; a drag of several steps is one undo step.
        const int steps = backend.historyStep();
        QVERIFY(backend.setLookAmount(70));
        QVERIFY(backend.setLookAmount(50));
        backend.finishAdjustment();
        QCOMPARE(backend.historyStep(), steps + 1);
        QCOMPARE(backend.lookAmount(), 50);
        QTRY_VERIFY2(qAbs(redOverBlue(backend.preview())) < 3, qPrintable(QString::number(redOverBlue(backend.preview()))));
        QVERIFY(!backend.setLookAmount(0) && !backend.setLookAmount(101));
        // Choosing it again keeps the amount.
        QVERIFY(backend.setLook(id));
        QCOMPARE(backend.lookAmount(), 50);
        backend.undo();
        QCOMPARE(backend.lookAmount(), 100);
        QTRY_VERIFY(redOverBlue(backend.preview()) < -100);
        // White balance follows the look, so its picker judges the photo through it: the swapped
        // blue is warmed, where the orange original would be cooled.
        const auto temperature = [&] { return backend.values().at(Adjustments::Temperature).toInt(); };
        QVERIFY(backend.sampleWhiteBalance(0.5, 0.5) == 0);
        const int throughLook = temperature();
        backend.undo();
        QVERIFY(backend.setLook(""));
        QVERIFY(backend.sampleWhiteBalance(0.5, 0.5) == 0);
        const int without = temperature();
        QVERIFY2(throughLook * without < 0, qPrintable(QString("%1 %2").arg(throughLook).arg(without)));
        backend.undo();
        backend.undo();
        QCOMPARE(backend.lookId(), id);
        // Paste copies it to another photo, with the group's own box only.
        QVERIFY(backend.copySettings());
        backend.select(1);
        QTRY_VERIFY(backend.sourceReady() && !backend.busy());
        QVERIFY(backend.lookId().isEmpty());
        QVERIFY(backend.pasteToCurrent({"tone"}) >= 0);
        QVERIFY(backend.lookId().isEmpty());
        QVERIFY(backend.pasteToCurrent({"look"}) > 0);
        QCOMPARE(backend.lookId(), id);
        QTRY_VERIFY(redOverBlue(backend.preview()) < -100);
        // None clears it.
        QVERIFY(backend.setLook(""));
        QVERIFY(backend.lookId().isEmpty());
        QTRY_VERIFY(redOverBlue(backend.preview()) > 100);
        QVERIFY(backend.pasteToCurrent({"look"}) > 0);

        // The store loses it: shown without it, under the notice, and neither export writes it so.
        QVERIFY(QFile::remove(QDir(lookStorePath()).filePath(id)));
        backend.select(0);
        QTRY_VERIFY(backend.sourceReady() && !backend.busy());
        QVERIFY(backend.lookMissing());
        QCOMPARE(backend.lookId(), id);
        QTRY_VERIFY(redOverBlue(backend.preview()) > 100);
        QCOMPARE(exportTo("out/missing.png"), 26);
        QVERIFY(!QFileInfo::exists(dir.filePath("out/missing.png")));
        QVERIFY(!backend.setLook(id));
        QSignalSpy finished(&backend, &Backend::batchExportFinished);
        backend.chooseBatchExportFolder(false, false, 95, 0, "{name}", 0, {}, 0, "png", false);
        backend.exportToFolder(QUrl::fromLocalFile(dir.filePath("out")));
        QTRY_VERIFY(!backend.busy() && !finished.isEmpty());
        QCOMPARE(finished.last().at(0).toInt(), 0);
        QCOMPARE(finished.last().at(2).toInt(), 2);
        // Added again, it comes back without choosing it again.
        QSignalSpy added(&backend, &Backend::lookAdded);
        // A stored file changed in place isn't the look: once developed, it shows as missing too.
        QVERIFY(write(QDir(lookStorePath()).filePath(id), cube + "# changed\n"));
        backend.select(1);
        QTRY_VERIFY(backend.sourceReady() && !backend.busy());
        QTRY_VERIFY(backend.lookMissing());
        QTRY_VERIFY(redOverBlue(backend.preview()) > 100);
        QVERIFY(!backend.setLook(id));
        // Compare and the side pane's Reference, showing photos with it, render without it.
        const QString keyB = backend.photoKey();
        backend.select(0);
        QTRY_VERIFY(backend.sourceReady() && !backend.busy());
        const QString keyA = backend.photoKey();
        backend.setCompareKeys({keyA, keyB});
        QTRY_VERIFY(!backend.compareLoading() && backend.comparePreviewAvailable(1));
        QVERIFY(redOverBlue(backend.comparePreview(1)) > 100);
        QVERIFY(backend.setReference(keyB));
        QVERIFY(backend.setSideView(2));
        QTRY_VERIFY(backend.sideReady());
        QVERIFY(redOverBlue(backend.sidePreview()) > 100);
        backend.addLookFrom(QUrl::fromLocalFile(dir.filePath("swap.cube")));
        QTRY_COMPARE(added.size(), 1);
        QCOMPARE(added.first().at(0).toInt(), int(Looks::Added::Added));
        QVERIFY(added.first().at(2).toBool());
        QVERIFY(!backend.lookMissing());
        QTRY_VERIFY(redOverBlue(backend.preview()) < -100);
        // Added back, they render with it again.
        QTRY_VERIFY(!backend.compareLoading() && redOverBlue(backend.comparePreview(1)) < -100);
        QTRY_VERIFY(backend.sideReady() && redOverBlue(backend.sidePreview()) < -100);
        // A look the Reference doesn't use, added (and chosen for the open photo), leaves it alone.
        QTRY_VERIFY(!backend.compareLoading());
        QVERIFY(write(dir.filePath("other.cube"), "TITLE \"Other\"\n" + cube.mid(cube.indexOf("LUT_3D_SIZE"))));
        added.clear();
        QSignalSpy side(&backend, &Backend::sideChanged);
        backend.addLookFrom(QUrl::fromLocalFile(dir.filePath("other.cube")));
        QTRY_COMPARE(added.size(), 1);
        QVERIFY(added.first().at(2).toBool());
        QVERIFY(backend.sideReady());
        QCOMPARE(side.size(), 0);
        backend.undo();
        QCOMPARE(backend.lookId(), id);
        backend.setCompareKeys({});
        QVERIFY(backend.setSideView(0));
        QCOMPARE(exportTo("out/back.png"), 4);
        // A batch export develops each photo through its own look, by its amount.
        QVERIFY(backend.setLookAmount(50));
        backend.finishAdjustment();
        QVERIFY(QDir().mkpath(dir.filePath("batch")));
        finished.clear();
        backend.chooseBatchExportFolder(false, false, 95, 0, "{name}", 0, {}, 0, "png", false);
        backend.exportToFolder(QUrl::fromLocalFile(dir.filePath("batch")));
        QTRY_VERIFY(!backend.busy() && !finished.isEmpty());
        QCOMPARE(finished.last().at(0).toInt(), 2);
        QCOMPARE(QImage(dir.filePath("batch/a.png")).pixel(3, 3), qRgb(110, 100, 110));
        QCOMPARE(QImage(dir.filePath("batch/b.png")).pixel(3, 3), qRgb(30, 100, 200));
    }

    void developsAndExportsThroughTheCameraProfile() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray previous = qgetenv("XDG_DATA_HOME");
        const bool hadPrevious = qEnvironmentVariableIsSet("XDG_DATA_HOME");
        const auto restore = qScopeGuard([&] {
            hadPrevious ? qputenv("XDG_DATA_HOME", previous) : qunsetenv("XDG_DATA_HOME");
        });
        qputenv("XDG_DATA_HOME", dir.filePath("data").toUtf8());
        QVERIFY(QDir().mkpath(dir.filePath("src")) && QDir().mkpath(dir.filePath("out")));
        QVERIFY(writeSyntheticDng(dir.filePath("src/camera.dng")));
        QImage png(8, 8, QImage::Format_RGB32);
        png.fill(Qt::gray);
        QVERIFY(png.save(dir.filePath("src/photo.png")));
        const QByteArray dcp = swappingDcp();
        QVERIFY(write(dir.filePath("swapped.dcp"), dcp));
        const auto imported = importCameraProfile(dir.filePath("swapped.dcp"));
        QCOMPARE(int(imported.status), int(ProfileStatus::Read));
        const QString id = imported.profile.id;

        Backend backend;
        CatalogTestPicker picker;
        backend.setPicker(&picker);
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(dir.filePath("src/camera.dng")),
                                                              QUrl::fromLocalFile(dir.filePath("src/photo.png"))});
        QTRY_VERIFY(!backend.busy() && backend.shownPhotoCount() == 2);
        const int raw = [&] {
            for (int row = 0; row < 2; ++row) {
                backend.select(row);
                if (backend.name().startsWith("camera"))
                    return row;
            }
            return -1;
        }();
        QVERIFY(raw >= 0);
        const int other = 1 - raw;
        backend.select(other);
        QTRY_VERIFY(backend.sourceReady() && !backend.busy());
        // Only a RAW takes a profile, and only one in the store.
        QVERIFY(!backend.setCameraProfile(id));
        backend.select(raw);
        QTRY_VERIFY(backend.sourceReady() && !backend.busy());
        QVERIFY(!backend.setCameraProfile(QString(64, 'a') + ".dcp"));
        QVERIFY(!backend.setCameraProfile("../swapped.dcp"));
        const QImage builtIn = backend.preview().convertToFormat(QImage::Format_RGB888);
        QVERIFY(!builtIn.isNull());
        const double before = redOverBlue(builtIn);
        QVERIFY2(qAbs(before) > 5, qPrintable(QString::number(before)));

        QSignalSpy status(&backend, &Backend::statusChanged);
        const auto exportTo = [&](const QString &name) {
            status.clear();
            backend.exportPhoto(QUrl::fromLocalFile(dir.filePath(name)), false);
            [&] { QTRY_VERIFY(!backend.busy() && !status.isEmpty()); }();
            return status.last().first().toInt();
        };
        QCOMPARE(exportTo("out/built-in.png"), 4);
        // Choosing it reads the RAW through it once, not a second time over the first read.
        static std::atomic<int> rawOpens{0};
        static RawCameraObserver keeper = nullptr;
        keeper = setRawCameraObserver([](const QString &path, const QFileInfo &before, const QString &camera) {
            ++rawOpens;
            if (keeper)
                keeper(path, before, camera);
        });
        const auto unobserve = qScopeGuard([] { setRawCameraObserver(keeper); });
        rawOpens = 0;
        QVERIFY(backend.setCameraProfile(id));
        QCOMPARE(backend.cameraProfileName(), QString("Swapped <b>test</b>"));
        // The preview is read again through the profile: red and blue change places.
        QTRY_VERIFY2(redOverBlue(backend.preview()) * before < 0, qPrintable(QString::number(redOverBlue(backend.preview()))));
        QTest::qWait(200);
        QCOMPARE(rawOpens.load(), 1);
        QVERIFY(!backend.cameraProfileMissing() && !backend.cameraProfileFailed());
        // Before, unedited, is in the built-in color; a snapshot with the profile is as restoring it shows.
        QVERIFY(!backend.saveSnapshot("Profiled").isEmpty());
        QVERIFY(backend.toggleSideView(1));
        QTRY_VERIFY(backend.sideReady());
        QVERIFY(redOverBlue(backend.sidePreview()) * before > 0);
        QVERIFY(backend.setBefore(1, 0));
        QTRY_VERIFY(backend.sideReady() && redOverBlue(backend.sidePreview()) * before < 0);
        QVERIFY(backend.setSideView(0));
        QCOMPARE(exportTo("out/profiled.png"), 4);
        const double exportedBefore = redOverBlue(QImage(dir.filePath("out/built-in.png")));
        const double exportedAfter = redOverBlue(QImage(dir.filePath("out/profiled.png")));
        QVERIFY2(exportedBefore * before > 0 && exportedAfter * before < 0,
                 qPrintable(QString("%1 %2").arg(exportedBefore).arg(exportedAfter)));
        // Exactly the profile's develop, which the edit leaves alone.
        const ProfileRead read = loadCameraProfile(id);
        const QImage expected = readPhoto(dir.filePath("src/camera.dng"), true, false, ExportProfile::SRgb, &read)
                                    .convertToFormat(QImage::Format_RGB888);
        QCOMPARE(QImage(dir.filePath("out/profiled.png")).convertToFormat(QImage::Format_RGB888), expected);
        // The full-resolution view and Compare develop through it too; the original's own pixels don't.
        backend.setDetailZoom(true, false);
        QTRY_VERIFY(backend.detailReady());
        QVERIFY(redOverBlue(backend.detailImage()) * before < 0);
        backend.setDetailZoom(true, true);
        QTRY_VERIFY(backend.detailReady());
        QVERIFY(redOverBlue(backend.detailImage()) * before > 0);
        backend.setDetailZoom(false, false);
        const QString rawKey = backend.photoKey();
        backend.select(other);
        QTRY_VERIFY(backend.sourceReady() && !backend.busy());
        backend.setCompareKeys({rawKey, backend.photoKey()});
        QTRY_VERIFY(!backend.compareLoading() && backend.comparePreviewAvailable(0));
        QVERIFY(redOverBlue(backend.comparePreview(0)) * before < 0);
        backend.setCompareKeys({});
        backend.select(raw);
        QTRY_VERIFY(backend.sourceReady() && !backend.busy());
        // A DNG keeps the sensor data, so it can't carry the profile.
        QCOMPARE(exportTo("out/refused.dng"), 23);
        QVERIFY(!QFileInfo::exists(dir.filePath("out/refused.dng")));
        // The choice is an undoable step, and the built-in color comes back with undo.
        backend.undo();
        QTRY_VERIFY(redOverBlue(backend.preview()) * before > 0);
        backend.redo();
        QTRY_VERIFY(redOverBlue(backend.preview()) * before < 0);

        // The store loses the profile: the photo shows in the built-in color with the notice, and
        // neither export writes it in that color instead.
        QVERIFY(QFile::remove(QDir(cameraProfileStorePath()).filePath(id)));
        backend.select(other);
        QTRY_VERIFY(backend.sourceReady() && !backend.busy());
        QVERIFY(!backend.cameraProfileMissing());
        backend.select(raw);
        QTRY_VERIFY(backend.sourceReady() && !backend.busy());
        QTRY_VERIFY(backend.cameraProfileMissing());
        QVERIFY(!backend.cameraProfileFailed());
        QVERIFY(redOverBlue(backend.preview()) * before > 0);
        QCOMPARE(exportTo("out/missing.png"), 24);
        QVERIFY(!QFileInfo::exists(dir.filePath("out/missing.png")));
        QSignalSpy finished(&backend, &Backend::batchExportFinished);
        backend.chooseBatchExportFolder(false, false, 95, 0, "{name}", 0, {}, 0, "png", false);
        backend.exportToFolder(QUrl::fromLocalFile(dir.filePath("out")));
        QTRY_VERIFY(!backend.busy() && !finished.isEmpty());
        QCOMPARE(finished.last().at(0).toInt(), 1);
        QCOMPARE(finished.last().at(2).toInt(), 1);
        QVERIFY(QFileInfo::exists(dir.filePath("out/photo.png")));
        QVERIFY(!QFileInfo::exists(dir.filePath("out/camera.png")));
        // Adding the profile again and choosing it brings it back, without opening the photo again.
        QCOMPARE(int(importCameraProfile(dir.filePath("swapped.dcp")).status), int(ProfileStatus::Read));
        QVERIFY(backend.setCameraProfile(id));
        QTRY_VERIFY(redOverBlue(backend.preview()) * before < 0);
        QVERIFY(!backend.cameraProfileMissing());
        // A stored file that changes in place is no longer the profile, though read before.
        const QString stored = QDir(cameraProfileStorePath()).filePath(id);
        QVERIFY(!chosenCameraProfile({id, {}}).missing);
        QVERIFY(write(stored, dcp + QByteArray(1, '\0')));
        QFile touched(stored);
        QVERIFY(touched.open(QIODevice::ReadWrite) &&
                touched.setFileTime(QDateTime::currentDateTime().addSecs(60), QFileDevice::FileModificationTime));
        touched.close();
        QVERIFY(chosenCameraProfile({id, {}}).missing);
        QVERIFY(write(stored, dcp));
        QVERIFY(!chosenCameraProfile({id, {}}).missing);
        // Clearing it returns to LibRaw's matrix.
        QVERIFY(backend.setCameraProfile(""));
        QTRY_VERIFY(redOverBlue(backend.preview()) * before > 0);
        // A step of its own, even chosen while a slider is held: undoing the next slider leaves it.
        backend.adjust(Adjustments::Exposure, 10);
        QVERIFY(backend.setCameraProfile(id));
        QTRY_VERIFY(redOverBlue(backend.preview()) * before < 0);
        backend.adjust(Adjustments::Exposure, 20);
        backend.finishAdjustment();
        backend.undo();
        QVERIFY(redOverBlue(backend.preview()) * before < 0);
        // A history step with the profile, seen from an edit without it, is read through it.
        const int profiledStep = backend.historyStep();
        backend.undo();
        QTRY_VERIFY(redOverBlue(backend.preview()) * before > 0);
        QVERIFY(backend.toggleSideView(1));
        QVERIFY(backend.setBefore(2, profiledStep));
        QTRY_VERIFY(backend.sideReady() && redOverBlue(backend.sidePreview()) * before < 0);

        // Slice 5c: removed from the store, the open photo and the side pane develop in the built-in
        // color at once, the photo with the notice; adding it back restores both.
        backend.redo();
        QTRY_VERIFY(redOverBlue(backend.preview()) * before < 0);
        QVERIFY(!backend.removeCameraProfile("../swapped.dcp"));
        QVERIFY(!backend.removeCameraProfile(QString(64, 'a')));
        QVERIFY(backend.removeCameraProfile(id));
        QVERIFY(!QFileInfo::exists(stored));
        QTRY_VERIFY(backend.cameraProfileMissing());
        QTRY_VERIFY(redOverBlue(backend.preview()) * before > 0);
        QTRY_VERIFY(backend.sideReady() && redOverBlue(backend.sidePreview()) * before > 0);
        QCOMPARE(backend.cameraProfileId(), id);
        QTRY_VERIFY(backend.cameraProfiles().isEmpty());
        // Removing what isn't there is no failure.
        QVERIFY(backend.removeCameraProfile(id));
        QSignalSpy added(&backend, &Backend::cameraProfileAdded);
        backend.addCameraProfileFrom(QUrl::fromLocalFile(dir.filePath("swapped.dcp")));
        QTRY_COMPARE(added.size(), 1);
        QTRY_VERIFY(!backend.cameraProfileMissing());
        QTRY_VERIFY(redOverBlue(backend.preview()) * before < 0);
        QTRY_VERIFY(backend.sideReady() && redOverBlue(backend.sidePreview()) * before < 0);
        // The RAW as the Reference beside another photo: removing and adding the profile back
        // renders the pane again each time, though the open photo doesn't use it.
        backend.select(other);
        QTRY_VERIFY(backend.sourceReady() && !backend.busy());
        QVERIFY(backend.setReference(rawKey));
        QVERIFY(backend.setSideView(2));
        QTRY_VERIFY(backend.sideReady() && redOverBlue(backend.sidePreview()) * before < 0);
        QVERIFY(backend.removeCameraProfile(id));
        QTRY_VERIFY(backend.sideReady() && redOverBlue(backend.sidePreview()) * before > 0);
        added.clear();
        backend.addCameraProfileFrom(QUrl::fromLocalFile(dir.filePath("swapped.dcp")));
        QTRY_COMPARE(added.size(), 1);
        QTRY_VERIFY(backend.sideReady() && redOverBlue(backend.sidePreview()) * before < 0);
    }

    // Issue #144, slice 3c: profiles are added from a file and chosen for the open RAW when they're
    // for its camera; pasting a profile reaches only RAWs from the camera it was made for.
    void addsAndPastesCameraProfilesByCamera() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray previous = qgetenv("XDG_DATA_HOME");
        const bool hadPrevious = qEnvironmentVariableIsSet("XDG_DATA_HOME");
        const auto restore = qScopeGuard([&] {
            hadPrevious ? qputenv("XDG_DATA_HOME", previous) : qunsetenv("XDG_DATA_HOME");
        });
        qputenv("XDG_DATA_HOME", dir.filePath("data").toUtf8());
        QVERIFY(QDir().mkpath(dir.filePath("src")));
        SyntheticDng otherCamera;
        otherCamera.camera = "Othermaker Mark II";
        // The same camera, different photos (an identical file would be skipped as a duplicate).
        SyntheticDng sameCamera;
        sameCamera.width = 80;
        QVERIFY(writeSyntheticDng(dir.filePath("src/a.dng")) && writeSyntheticDng(dir.filePath("src/a2.dng"), sameCamera) &&
                writeSyntheticDng(dir.filePath("src/b.dng"), otherCamera));
        QImage png(8, 8, QImage::Format_RGB32);
        png.fill(Qt::gray);
        QVERIFY(png.save(dir.filePath("src/c.png")));
        QVERIFY(write(dir.filePath("swapped.dcp"), swappingDcp()));
        // The same, without the swap: each row of the forward matrix reversed.
        QByteArray plain = syntheticDcp({{50708, {2, {}, "Testmaker Bayer 1"}},
                                         {50721, {10, {1, 0, 0, 0, 1, 0, 0, 0, 1}, {}}},
                                         {50778, {3, {21}, {}}},
                                         {50936, {2, {}, "Plain"}},
                                         {50964, {10, {0.4360747, 0.3850649, 0.1430804, 0.2225045, 0.7168786,
                                                       0.0606169, 0.0139322, 0.0971045, 0.7141733}, {}}}});
        QVERIFY(write(dir.filePath("plain.dcp"), plain));
        QByteArray elsewhere = swappingDcp();
        elsewhere.replace("Testmaker Bayer 1", "Othermaker Mark II");
        QVERIFY(write(dir.filePath("elsewhere.dcp"), elsewhere));
        QVERIFY(write(dir.filePath("bad.dcp"), "not a profile"));
        QVERIFY(write(dir.filePath("srgb.icc"), QColorSpace(QColorSpace::SRgb).iccProfile()));

        Backend backend;
        CatalogTestPicker picker;
        backend.setPicker(&picker);
        backend.openCatalog(dir.filePath("catalog.sqlite3"),
                            {QUrl::fromLocalFile(dir.filePath("src/a.dng")), QUrl::fromLocalFile(dir.filePath("src/a2.dng")),
                             QUrl::fromLocalFile(dir.filePath("src/b.dng")), QUrl::fromLocalFile(dir.filePath("src/c.png"))});
        QTRY_VERIFY(!backend.busy() && backend.shownPhotoCount() == 4);
        QHash<QString, QString> keys;
        QHash<QString, int> rows;
        for (int row = 0; row < 4; ++row) {
            backend.select(row);
            QTRY_VERIFY(backend.sourceReady() && !backend.busy());
            keys.insert(backend.name(), backend.photoKey());
            rows.insert(backend.name(), row);
            // Only a RAW offers a profile.
            QCOMPARE(backend.cameraProfileAvailable(), !backend.name().endsWith(".png"));
        }
        const auto open = [&](const QString &name) {
            backend.select(rows.value(name));
            [&] { QTRY_VERIFY(backend.sourceReady() && !backend.busy()); }();
        };
        open("a.dng");
        QCOMPARE(backend.photoCamera(), QString("Testmaker Bayer 1"));
        const double builtIn = redOverBlue(backend.preview());
        QVERIFY(qAbs(builtIn) > 5);
        backend.addCameraProfile();
        QCOMPARE(picker.cameraProfileRequests, 1);
        QSignalSpy added(&backend, &Backend::cameraProfileAdded);
        // Listed by the time it's announced, so the picker never shows it as missing.
        QStringList listedWhenAdded;
        connect(&backend, &Backend::cameraProfileAdded, &backend, [&](int, const QString &name) {
            for (const QVariant &profile : backend.cameraProfiles())
                if (profile.toMap().value("name").toString() == name)
                    listedWhenAdded << name;
        });
        const auto add = [&](const QString &file) {
            added.clear();
            backend.addCameraProfileFrom(QUrl::fromLocalFile(dir.filePath(file)));
            [&] { QTRY_VERIFY(!added.isEmpty() && !backend.addingCameraProfile()); }();
            return added.last();
        };
        // Added and chosen, for this camera.
        QList<QVariant> result = add("swapped.dcp");
        QCOMPARE(result.at(0).toInt(), 0);
        QCOMPARE(result.at(1).toString(), QString("Swapped <b>test</b>"));
        QVERIFY(result.at(3).toBool());
        const QString swappedId = backend.cameraProfileId();
        QVERIFY(isCameraProfileId(swappedId));
        QTRY_VERIFY(redOverBlue(backend.preview()) * builtIn < 0);
        QTRY_COMPARE(backend.cameraProfiles().size(), 1);
        QCOMPARE(listedWhenAdded, QStringList{"Swapped <b>test</b>"});
        const int swappedStep = backend.historyStep();
        // Refused, naming why; stored but not chosen when it's for another camera.
        QCOMPARE(add("bad.dcp").at(0).toInt(), 1);
        result = add("elsewhere.dcp");
        QCOMPARE(result.at(0).toInt(), 0);
        QCOMPARE(result.at(2).toString(), QString("Othermaker Mark II"));
        QVERIFY(!result.at(3).toBool());
        QCOMPARE(backend.cameraProfileId(), swappedId);
        QTRY_COMPARE(backend.cameraProfiles().size(), 2);
        // Another profile for this camera: the Before of the step with the first is still read
        // through the first, not the one the edit has now.
        QVERIFY(add("plain.dcp").at(3).toBool());
        QTRY_VERIFY(redOverBlue(backend.preview()) * builtIn > 0);
        QVERIFY(backend.cameraProfileId() != swappedId);
        QVERIFY(backend.toggleSideView(1));
        QVERIFY(backend.setBefore(2, swappedStep));
        QTRY_VERIFY(backend.sideReady() && redOverBlue(backend.sidePreview()) * builtIn < 0);
        QVERIFY(backend.setSideView(0));

        // Pasted only onto RAWs from its camera: a2, not b or the PNG.
        QVERIFY(backend.setCameraProfile(swappedId));
        QVERIFY(backend.copySettings());
        const QStringList targets{keys.value("a2.dng"), keys.value("b.dng"), keys.value("c.png")};
        QCOMPARE(backend.pasteSettings(targets, {"cameraProfile"}), 1);
        QCOMPARE(backend.lastPasteProfileSkipped(), 2);
        open("a2.dng");
        QCOMPARE(backend.cameraProfileId(), swappedId);
        QTRY_VERIFY(redOverBlue(backend.preview()) * builtIn < 0);
        open("b.dng");
        QVERIFY(backend.cameraProfileId().isEmpty());
        // A photo that already has it isn't skipped, or changed.
        open("a.dng");
        QCOMPARE(backend.pasteSettings(targets, {"cameraProfile"}), 0);
        QCOMPARE(backend.lastPasteProfileSkipped(), 2);
        // A DCP goes by its own camera, whatever photo it was copied from.
        open("a2.dng");
        QVERIFY(backend.setCameraProfile(""));
        open("b.dng");
        QVERIFY(backend.setCameraProfile(swappedId));
        QVERIFY(backend.copySettings());
        QCOMPARE(backend.pasteSettings({keys.value("a2.dng")}, {"cameraProfile"}), 1);
        QCOMPARE(backend.lastPasteProfileSkipped(), 0);
        // Pasted onto the photo from another camera that already has it, it is neither skipped nor
        // changed.
        QCOMPARE(backend.pasteSettings({keys.value("b.dng")}, {"cameraProfile"}), 0);
        QCOMPARE(backend.lastPasteProfileSkipped(), 0);
        QVERIFY(backend.setCameraProfile(""));
        // Other groups still reach every photo.
        open("a.dng");
        backend.adjust(Adjustments::Exposure, 30);
        backend.finishAdjustment();
        QVERIFY(backend.copySettings());
        QCOMPARE(backend.pasteSettings(targets, {"cameraProfile", "tone"}), 3);
        QCOMPARE(backend.lastPasteProfileSkipped(), 2);
        // An ICC profile belongs to the camera of the photo it was copied from.
        const auto icc = importCameraProfile(dir.filePath("srgb.icc"));
        QCOMPARE(int(icc.status), int(ProfileStatus::Read));
        QVERIFY(backend.setCameraProfile(icc.profile.id));
        QVERIFY(backend.copySettings());
        QCOMPARE(backend.pasteSettings(targets, {"cameraProfile"}), 1);
        QCOMPARE(backend.lastPasteProfileSkipped(), 2);
        // And so does the built-in color: it clears a2's, not b's.
        open("b.dng");
        QVERIFY(backend.setCameraProfile(""));
        open("a.dng");
        QVERIFY(backend.setCameraProfile(""));
        QVERIFY(backend.copySettings());
        QCOMPARE(backend.pasteSettings({keys.value("a2.dng")}, {"cameraProfile"}), 1);
        open("a2.dng");
        QVERIFY(backend.cameraProfileId().isEmpty());
        // Every target matched, so nothing was skipped.
        QCOMPARE(backend.lastPasteProfileSkipped(), 0);
    }

    // A relinked RAW develops through its profile again once the relink finishes (review of #185).
    void relinkedRawKeepsItsCameraProfile() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray previous = qgetenv("XDG_DATA_HOME");
        const bool hadPrevious = qEnvironmentVariableIsSet("XDG_DATA_HOME");
        const auto restore = qScopeGuard([&] {
            hadPrevious ? qputenv("XDG_DATA_HOME", previous) : qunsetenv("XDG_DATA_HOME");
        });
        qputenv("XDG_DATA_HOME", dir.filePath("data").toUtf8());
        const QString path = dir.filePath("camera.dng"), moved = dir.filePath("moved.dng");
        QVERIFY(writeSyntheticDng(path));
        QVERIFY(write(dir.filePath("swapped.dcp"), swappingDcp()));
        const QString id = importCameraProfile(dir.filePath("swapped.dcp")).profile.id;
        QVERIFY(!id.isEmpty());
        const double builtIn = redOverBlue(readPhoto(path));
        QVERIFY(qAbs(builtIn) > 5);
        const QString catalog = dir.filePath("catalog.sqlite3");
        {
            Backend backend;
            backend.openCatalog(catalog, {QUrl::fromLocalFile(path)});
            QTRY_VERIFY(backend.sourceReady() && !backend.busy());
            QVERIFY(backend.setCameraProfile(id));
            QTRY_VERIFY(redOverBlue(backend.preview()) * builtIn < 0);
            QTRY_VERIFY(!backend.catalogSaving());
        }
        QVERIFY(QFile::rename(path, moved));
        Backend backend;
        backend.openCatalog(catalog);
        QTRY_VERIFY(backend.sourceMissing());
        backend.relinkOriginal(QUrl::fromLocalFile(moved));
        QTRY_VERIFY(backend.sourceReady() && !backend.busy());
        QTRY_VERIFY(redOverBlue(backend.preview()) * builtIn < 0);
        QVERIFY(!backend.cameraProfileMissing());
        // Another profile chosen while the first is being read: that read is dropped when it lands,
        // and the current one read after it.
        QByteArray other = swappingDcp();
        other.replace("Swapped", "Swapper");
        QVERIFY(write(dir.filePath("other.dcp"), other));
        const QString otherId = importCameraProfile(dir.filePath("other.dcp")).profile.id;
        QVERIFY(!otherId.isEmpty() && otherId != id);
        QVERIFY(backend.setCameraProfile(""));
        QTRY_VERIFY(redOverBlue(backend.preview()) * builtIn > 0);
        QVERIFY(backend.setCameraProfile(id));
        QVERIFY(backend.setCameraProfile(otherId));
        QTRY_VERIFY(redOverBlue(backend.preview()) * builtIn < 0);
    }

    // Issue #144, slice 5: caches drop their oldest entry when full, not everything; a RAW's camera
    // is kept from readPhoto's own open; and a develop may defer reading a look it hasn't cached.
    void cachesKeepCamerasAndLooksCheaply() {
        BoundedCache<int> cache(2);
        cache.insert("a", 1);
        cache.insert("b", 2);
        cache.insert("a", 3);  // Replaced: keeps its age.
        cache.insert("c", 4);
        QCOMPARE(cache.size(), 2);
        QVERIFY(!cache.find("a"));
        QCOMPARE(*cache.find("b"), 2);
        QCOMPARE(*cache.find("c"), 4);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString raw = dir.filePath("camera.dng");
        QVERIFY(writeSyntheticDng(raw));
        QVERIFY(!knownCameraModel(raw).has_value());
        QVERIFY(!readPhoto(raw, true).isNull());
        QCOMPARE(knownCameraModel(raw).value_or("not kept"), QString("Testmaker Bayer 1"));

        QByteArray cube = "LUT_3D_SIZE 2\n";
        for (int i = 0; i < 8; ++i)
            cube += QByteArray::number(i & 1) + ' ' + QByteArray::number(i >> 1 & 1) + ' ' + QByteArray::number(i >> 2 & 1) + '\n';
        QVERIFY(write(dir.filePath("in.cube"), cube));
        const QString store = dir.filePath("looks");
        const auto imported = importLook(dir.filePath("in.cube"), store);
        QCOMPARE(int(imported.status), int(CubeStatus::Read));
        const Adjustments::LookChoice choice{imported.look.id, "x", 100};
        QVERIFY(!lookReady(choice, store));
        {
            const DeferLookReads deferred;
            QVERIFY(!deferred.skipped());
            const ChosenLook look = chosenLook(choice, store);
            QVERIFY(!look.lut && !look.missing);
            QVERIFY(!lookReady(choice, store));
            // Another thread reading it meanwhile doesn't undo that this develop went without it.
            // (A thread of its own: a pool task waited for may run on the waiting thread instead.)
            std::thread([&] { chosenLook(choice, store); }).join();
            QVERIFY(lookReady(choice, store));
            QVERIFY(deferred.skipped());
            {
                // A nested scope's skip is its own.
                const DeferLookReads inner;
                QVERIFY(chosenLook(choice, store).lut);
                QVERIFY(!inner.skipped());
            }
            // Once an inner scope ends, the scope enclosing it defers again.
            QVERIFY(write(dir.filePath("other.cube"), "TITLE \"Other\"\n" + cube));
            const auto other = importLook(dir.filePath("other.cube"), store);
            QCOMPARE(int(other.status), int(CubeStatus::Read));
            const DeferLookReads probe;
            {
                const DeferLookReads inner;
            }
            QVERIFY(!chosenLook({other.look.id, "y", 100}, store).lut);
            QVERIFY(probe.skipped());
        }
        QVERIFY(chosenLook(choice, store).lut);
        QVERIFY(lookReady(choice, store));
        {
            // Once read, a deferred develop has it.
            const DeferLookReads deferred;
            QVERIFY(chosenLook(choice, store).lut);
        }
        QVERIFY(lookReady({}, store) && lookReady({QString(64, 'f') + ".cube", "gone", 100}, store));
    }

    // Issue #144, slice 5c: removing takes a look or profile out of its store with the name it was
    // added under, and nothing else; a name that isn't a store id is refused.
    void removesLooksAndProfilesFromTheirStores() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QByteArray cube = "LUT_3D_SIZE 2\n";
        for (int i = 0; i < 8; ++i)
            cube += QByteArray::number(i & 1) + ' ' + QByteArray::number(i >> 1 & 1) + ' ' + QByteArray::number(i >> 2 & 1) + '\n';
        QVERIFY(write(dir.filePath("Untitled film.cube"), cube));
        QVERIFY(write(dir.filePath("other.cube"), "TITLE \"Other\"\n" + cube));
        const QString looks = dir.filePath("looks");
        const QString id = importLook(dir.filePath("Untitled film.cube"), looks).look.id;
        const QString other = importLook(dir.filePath("other.cube"), looks).look.id;
        QVERIFY(QFileInfo::exists(QDir(looks).filePath(id + ".name")));
        QCOMPARE(storedLooks(looks).size(), 2);
        QVERIFY(!removeLook("../other.cube", looks));
        QVERIFY(!removeLook(id + ".name", looks));
        QVERIFY(removeLook(id, looks));
        QCOMPARE(QDir(looks).entryList(QDir::Files), QStringList{other});
        QVERIFY(lookFileMissing({id, "x", 100}, looks));
        QVERIFY(removeLook(id, looks));
        QVERIFY(QFileInfo::exists(dir.filePath("Untitled film.cube")));
        // Added again, it is the same look, under the same name.
        QCOMPARE(importLook(dir.filePath("Untitled film.cube"), looks).look.name, QString("Untitled film"));

        QVERIFY(write(dir.filePath("swapped.dcp"), swappingDcp()));
        const QString profiles = dir.filePath("profiles");
        const QString profile = importCameraProfile(dir.filePath("swapped.dcp"), profiles).profile.id;
        QVERIFY(!profile.isEmpty());
        QVERIFY(!removeCameraProfile(id, profiles));
        QVERIFY(removeCameraProfile(profile, profiles));
        QVERIFY(QDir(profiles).entryList(QDir::Files).isEmpty());
        QVERIFY(chosenCameraProfile({profile, {}}, profiles).missing);
    }

    // Issue #144, slice 4: looks are stored by their contents, named by their title or the file they
    // came from, refused with a reason, and read back only while unchanged; paste copies them.
    void storesLooksByTheirContents() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray previous = qgetenv("XDG_DATA_HOME");
        const bool hadPrevious = qEnvironmentVariableIsSet("XDG_DATA_HOME");
        const auto restore = qScopeGuard([&] {
            hadPrevious ? qputenv("XDG_DATA_HOME", previous) : qunsetenv("XDG_DATA_HOME");
        });
        qputenv("XDG_DATA_HOME", dir.filePath("data").toUtf8());
        const QString store = dir.filePath("data/photolab/looks");
        QCOMPARE(lookStorePath(), store);
        QVERIFY(storedLooks().isEmpty());
        QVERIFY(QDir().mkpath(dir.filePath("in")));
        const auto table = [](const QByteArray &title, float lift) {
            QByteArray text = title.isEmpty() ? QByteArray() : "TITLE \"" + title + "\"\n";
            text += "LUT_3D_SIZE 2\n";
            for (int i = 0; i < 8; ++i)
                text += QByteArray::number((i & 1) * (1 - lift) + lift) + ' ' +
                        QByteArray::number((i >> 1 & 1) * (1 - lift) + lift) + ' ' +
                        QByteArray::number((i >> 2 & 1) * (1 - lift) + lift) + '\n';
            return text;
        };
        const QByteArray titled = table("Zeta fade", 0.1f);
        QVERIFY(write(dir.filePath("in/fade.cube"), titled));
        const auto imported = importLook(dir.filePath("in/fade.cube"));
        QCOMPARE(int(imported.status), int(CubeStatus::Read));
        QVERIFY(!imported.failedToWrite);
        const QString id =
            QString::fromLatin1(QCryptographicHash::hash(titled, QCryptographicHash::Sha256).toHex()) + ".cube";
        QCOMPARE(imported.look.id, id);
        QVERIFY(isLookId(id));
        QCOMPARE(imported.look.name, QString("Zeta fade"));
        QCOMPARE(imported.look.size, 2);
        QVERIFY(write(dir.filePath("in/copy.cube"), titled));
        QCOMPARE(importLook(dir.filePath("in/copy.cube")).look.id, id);
        QCOMPARE(QDir(store).entryList({"*.cube"}, QDir::Files).size(), 1);
        // Untitled: named by the file it was first added from, kept when added again from another.
        const QByteArray untitled = table({}, 0.2f);
        QVERIFY(write(dir.filePath("in/Alpha warm.cube"), untitled));
        const QString untitledId = importLook(dir.filePath("in/Alpha warm.cube")).look.id;
        QVERIFY(write(dir.filePath("in/renamed.cube"), untitled));
        QCOMPARE(importLook(dir.filePath("in/renamed.cube")).look.name, QString("Alpha warm"));
        // Listed by name.
        const auto listed = storedLooks();
        QCOMPARE(listed.size(), 2);
        QCOMPARE(listed[0].name, QString("Alpha warm"));
        QCOMPARE(listed[1].name, QString("Zeta fade"));
        QCOMPARE(storedLook(untitledId)->name, QString("Alpha warm"));
        // Refused with readCube's reason, writing nothing.
        QVERIFY(write(dir.filePath("in/notes.cube"), "Hello\n"));
        QCOMPARE(int(importLook(dir.filePath("in/notes.cube")).status), int(CubeStatus::NotCube));
        QVERIFY(write(dir.filePath("in/1d.cube"), "LUT_1D_SIZE 2\n0 0 0\n1 1 1\n"));
        QCOMPARE(int(importLook(dir.filePath("in/1d.cube")).status), int(CubeStatus::Unsupported));
        QCOMPARE(int(importLook(dir.filePath("in/absent.cube")).status), int(CubeStatus::Unreadable));
        QCOMPARE(QDir(store).entryList({"*.cube"}, QDir::Files).size(), 2);
        // Chosen looks: read and kept; missing when gone, unknown, or changed in place.
        const ChosenLook chosen = chosenLook({id, "Zeta fade", 40});
        QVERIFY(!chosen.missing && chosen.lut && chosen.lut->size == 2);
        QCOMPARE(chosen.amount, 40);
        QVERIFY(chosenLook({}).lut == nullptr && !chosenLook({}).missing);
        QVERIFY(chosenLook({QString(64, 'a') + ".cube", "x", 50}).missing);
        QVERIFY(chosenLook({"../in/fade.cube", "x", 50}).missing);
        QVERIFY(write(QDir(store).filePath(id), titled + "# changed\n"));
        QVERIFY(chosenLook({id, "Zeta fade", 40}).missing);
        QCOMPARE(int(loadLook(id).status), int(CubeStatus::Unreadable));
        QVERIFY(!storedLook(id));
        // Adding it again repairs it.
        QCOMPARE(int(importLook(dir.filePath("in/fade.cube")).status), int(CubeStatus::Read));
        QVERIFY(!chosenLook({id, "Zeta fade", 40}).missing);
        // An unwritable store says so.
        QVERIFY(write(dir.filePath("blocked"), "file"));
        QVERIFY(importLook(dir.filePath("in/fade.cube"), dir.filePath("blocked/looks")).failedToWrite);

        // Paste copies it, amount and all, and only with its own group, which presets can't hold.
        Adjustments source, target;
        source.look = {id, "Zeta fade", 40};
        const auto pasted = editfields::apply(target, QSize(10, 10), source, QSize(10, 10), editfields::fieldsOf({"look"}));
        QVERIFY(pasted.look == source.look);
        QCOMPARE(pasted.look.amount, 40);
        QVERIFY(editfields::apply(target, QSize(10, 10), source, QSize(10, 10), editfields::fieldsOf({"tone"})).look.isEmpty());
        for (const auto &group : editfields::groups())
            if (QLatin1String(group.key) == QLatin1String("look"))
                QVERIFY(!group.inPresets);
    }

    // Issue #144: a camera profile is copied by paste like any field.
    void pasteCopiesTheCameraProfile() {
        Adjustments source, target;
        source.cameraProfile = {QString(64, 'b') + ".dcp", "B"};
        target.values[Adjustments::Exposure] = 20;
        const auto pasted = editfields::apply(target, QSize(10, 10), source, QSize(10, 10), editfields::fieldsOf({"cameraProfile"}));
        QVERIFY(pasted.cameraProfile == source.cameraProfile);
        QCOMPARE(pasted.values[Adjustments::Exposure], 20);
        QVERIFY(editfields::apply(target, QSize(10, 10), source, QSize(10, 10), editfields::fieldsOf({"tone"})).cameraProfile.isEmpty());
        QVERIFY(!(pasted == target));
        bool inPresets = true;
        for (const auto &group : editfields::groups())
            if (QLatin1String(group.key) == QLatin1String("cameraProfile"))
                inPresets = group.inPresets;
        QVERIFY(!inPresets);
    }

    // Issue #21: Glow's style, spread, and warmth go with Glow in edit presets and the Effects paste
    // group, and stay out of the others.
    void glowStylesTravelWithTheEffects() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Adjustments edits;
        edits.values[Adjustments::Exposure] = 20;
        edits.values[Adjustments::Glow] = 50;
        edits.values[Adjustments::GlowStyle] = Adjustments::GlowStyleDiffusion;
        edits.values[Adjustments::GlowSpread] = 40;
        edits.values[Adjustments::GlowWarmth] = -60;
        const auto effects = editfields::fieldsOf({"effects"});
        for (const char *key : {"glow", "glowStyle", "glowSpread", "glowWarmth"})
            QVERIFY2(effects.contains(key), key);
        const Adjustments pasted = editfields::apply({}, QSize(40, 30), edits, QSize(40, 30), effects);
        for (const auto control : {Adjustments::Glow, Adjustments::GlowStyle, Adjustments::GlowSpread, Adjustments::GlowWarmth})
            QCOMPARE(pasted.values[control], edits.values[control]);
        QCOMPARE(pasted.values[Adjustments::Exposure], 0);
        const Adjustments toned = editfields::apply({}, QSize(40, 30), edits, QSize(40, 30), editfields::fieldsOf({"tone"}));
        QCOMPARE(toned.values[Adjustments::GlowStyle], 0);

        const auto preset = makeEditPreset("Mist", {"effects"}, QSize(40, 30), edits);
        QVERIFY(preset);
        const QString path = dir.filePath("edit-presets.json");
        QVERIFY(saveEditPresets(path, {*preset}).isEmpty());
        const auto loaded = loadEditPresets(path);
        QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
        QCOMPARE(loaded.presets.size(), 1);
        for (const auto control : {Adjustments::Glow, Adjustments::GlowStyle, Adjustments::GlowSpread, Adjustments::GlowWarmth})
            QCOMPARE(loaded.presets[0].edits.values[control], edits.values[control]);
        QCOMPARE(loaded.presets[0].edits.values[Adjustments::Exposure], 0);
        const auto shared = dir.filePath("mist.json");
        QVERIFY(writeEditPresetFile(shared, *preset).isEmpty());
        const auto read = readEditPresetFile(shared);
        QVERIFY(read.preset && read.preset->edits.values == preset->edits.values);
        // A preset whose glow has no style, spread, or warmth holds none of their keys, so a build
        // from before them, which refuses a preset with a key it doesn't know, still reads the file.
        const auto presetFile = [&] {
            QFile file(path);
            return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString();
        };
        QVERIFY(presetFile().contains("\"glowStyle\"") && presetFile().contains("\"glowWarmth\""));
        Adjustments plainGlow;
        plainGlow.values[Adjustments::Glow] = 50;
        const auto plainPreset = makeEditPreset("Plain", {"effects"}, QSize(40, 30), plainGlow);
        QVERIFY(plainPreset && saveEditPresets(path, {*plainPreset}).isEmpty());
        const QString plainFile = presetFile();
        QVERIFY(plainFile.contains("\"glow\"") && plainFile.contains("\"grain\""));
        for (const char *key : {"glowStyle", "glowSpread", "glowWarmth"})
            QVERIFY2(!plainFile.contains(QLatin1String(key)), key);
        const auto plainLoaded = loadEditPresets(path);
        QVERIFY(plainLoaded.error.isEmpty() && plainLoaded.presets.size() == 1);
        QVERIFY(plainLoaded.presets[0].edits.values == plainGlow.values);
        const auto toneOnly = makeEditPreset("Tone", {"tone"}, QSize(40, 30), edits);
        QVERIFY(toneOnly);
        QCOMPARE(toneOnly->edits.values[Adjustments::GlowStyle], 0);
    }

    // Issue #21 slice 2: Grain's size and roughness and Vignette's midpoint, roundness, and feather go
    // with their controls in edit presets and the Effects paste group, and a preset that doesn't use
    // them holds none of their keys.
    void grainAndVignetteRefinementsTravelWithTheEffects() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const std::array refinements{Adjustments::GrainSize, Adjustments::GrainRoughness, Adjustments::VignetteMidpoint,
                                     Adjustments::VignetteRoundness, Adjustments::VignetteFeather};
        const std::array keys{"grainSize", "grainRoughness", "vignetteMidpoint", "vignetteRoundness", "vignetteFeather"};
        Adjustments edits;
        edits.values[Adjustments::Exposure] = 20;
        edits.values[Adjustments::Grain] = 35;
        edits.values[Adjustments::Vignette] = -45;
        for (std::size_t i = 0; i < refinements.size(); ++i)
            edits.values[refinements[i]] = int(i) * 30 - 60;
        edits.values[Adjustments::VignetteMidpoint] = 15;  // Not 0.
        const auto effects = editfields::fieldsOf({"effects"});
        for (const char *key : keys)
            QVERIFY2(effects.contains(key), key);
        const Adjustments pasted = editfields::apply({}, QSize(40, 30), edits, QSize(40, 30), effects);
        for (const auto control : refinements)
            QCOMPARE(pasted.values[control], edits.values[control]);
        QCOMPARE(pasted.values[Adjustments::Exposure], 0);
        const Adjustments toned = editfields::apply({}, QSize(40, 30), edits, QSize(40, 30), editfields::fieldsOf({"tone"}));
        for (const auto control : refinements)
            QCOMPARE(toned.values[control], 0);

        const auto preset = makeEditPreset("Film", {"effects"}, QSize(40, 30), edits);
        QVERIFY(preset);
        const QString path = dir.filePath("edit-presets.json");
        QVERIFY(saveEditPresets(path, {*preset}).isEmpty());
        const auto loaded = loadEditPresets(path);
        QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
        QCOMPARE(loaded.presets.size(), 1);
        for (const auto control : refinements)
            QCOMPARE(loaded.presets[0].edits.values[control], edits.values[control]);
        const auto shared = dir.filePath("film.json");
        QVERIFY(writeEditPresetFile(shared, *preset).isEmpty());
        const auto read = readEditPresetFile(shared);
        QVERIFY(read.preset && read.preset->edits.values == preset->edits.values);
        const auto presetFile = [&] {
            QFile file(path);
            return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString();
        };
        for (const char *key : keys)
            QVERIFY2(presetFile().contains(QString("\"%1\"").arg(QLatin1String(key))), key);
        Adjustments plain;
        plain.values[Adjustments::Grain] = 35;
        plain.values[Adjustments::Vignette] = -45;
        const auto plainPreset = makeEditPreset("Plain", {"effects"}, QSize(40, 30), plain);
        QVERIFY(plainPreset && saveEditPresets(path, {*plainPreset}).isEmpty());
        const QString plainFile = presetFile();
        QVERIFY(plainFile.contains("\"grain\"") && plainFile.contains("\"vignette\""));
        for (const char *key : keys)
            QVERIFY2(!plainFile.contains(QString("\"%1\"").arg(QLatin1String(key))), key);
        const auto plainLoaded = loadEditPresets(path);
        QVERIFY(plainLoaded.error.isEmpty() && plainLoaded.presets.size() == 1);
        QVERIFY(plainLoaded.presets[0].edits.values == plain.values);
    }

    // Issue #237: Calibration is its own paste group, in edit presets; a preset or paste without it
    // holds none of its keys. In the editor its controls are undoable steps, paste and presets carry
    // them, they survive reopening the catalog, Pick neutral judges through them, and on a color chart
    // the preview and the export both move the primaries while the grays stay within a level, for a
    // PNG and for a camera RAW with and without a camera profile, the preview agreeing with the export.
    void calibrationTravelsThroughTheEditor() {
        const QStringList keys{"shadowTint", "redPrimaryHue", "redPrimarySaturation", "greenPrimaryHue",
                               "greenPrimarySaturation", "bluePrimaryHue", "bluePrimarySaturation"};
        const auto group = std::find_if(editfields::groups().cbegin(), editfields::groups().cend(),
                                        [](const editfields::Group &g) { return QLatin1String(g.key) == "calibration"; });
        QVERIFY(group != editfields::groups().cend());
        QCOMPARE(group->fields, keys);
        QVERIFY(group->inPresets);
        QCOMPARE(QString(group->label), QString("Calibration"));
        Adjustments source;
        source.values[Adjustments::Exposure] = 20;
        for (int c = firstCalibrationControl(); c < Adjustments::Count; ++c)
            source.values[c] = c * 3 % 200 - 100;
        const Adjustments pasted = editfields::apply({}, QSize(40, 30), source, QSize(40, 30), editfields::fieldsOf({"calibration"}));
        for (int c = firstCalibrationControl(); c < Adjustments::Count; ++c)
            QCOMPARE(pasted.values[c], source.values[c]);
        QCOMPARE(pasted.values[Adjustments::Exposure], 0);
        const Adjustments toned = editfields::apply({}, QSize(40, 30), source, QSize(40, 30), editfields::fieldsOf({"tone", "color"}));
        for (int c = firstCalibrationControl(); c < Adjustments::Count; ++c)
            QCOMPARE(toned.values[c], 0);
        QTemporaryDir files;
        QVERIFY(files.isValid());
        const auto preset = makeEditPreset("Matched", {"calibration"}, QSize(40, 30), source);
        QVERIFY(preset);
        QVERIFY(saveEditPresets(files.filePath("presets.json"), {*preset}).isEmpty());
        const auto loaded = loadEditPresets(files.filePath("presets.json"));
        QVERIFY2(loaded.error.isEmpty() && loaded.presets.size() == 1, qPrintable(loaded.error));
        QVERIFY(loaded.presets[0].edits.values == pasted.values);
        const auto tonePreset = makeEditPreset("Tone", {"tone"}, QSize(40, 30), source);
        QVERIFY(tonePreset && saveEditPresets(files.filePath("tone.json"), {*tonePreset}).isEmpty());
        QFile toneFile(files.filePath("tone.json"));
        QVERIFY(toneFile.open(QIODevice::ReadOnly));
        const QByteArray toneText = toneFile.readAll();
        for (const QString &key : keys)
            QVERIFY2(!toneText.contains(key.toUtf8()), qPrintable(key));

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray previousConfig = qgetenv("XDG_CONFIG_HOME"), previousData = qgetenv("XDG_DATA_HOME");
        const bool hadConfig = qEnvironmentVariableIsSet("XDG_CONFIG_HOME"), hadData = qEnvironmentVariableIsSet("XDG_DATA_HOME");
        const auto restore = qScopeGuard([&] {
            hadConfig ? qputenv("XDG_CONFIG_HOME", previousConfig) : qunsetenv("XDG_CONFIG_HOME");
            hadData ? qputenv("XDG_DATA_HOME", previousData) : qunsetenv("XDG_DATA_HOME");
        });
        qputenv("XDG_CONFIG_HOME", dir.filePath("config").toUtf8());
        qputenv("XDG_DATA_HOME", dir.filePath("data").toUtf8());
        QVERIFY(QDir().mkpath(dir.filePath("src")) && QDir().mkpath(dir.filePath("out")));
        const QString chartPath = dir.filePath("src/chart.png"), otherPath = dir.filePath("src/other.png"),
                      rawPath = dir.filePath("src/camera.dng");
        QVERIFY(calibrationChart().save(chartPath));
        QImage other(40, 30, QImage::Format_RGB32);
        other.fill(QColor(120, 90, 60));
        QVERIFY(other.save(otherPath));
        SyntheticDng camera;
        camera.width = 128;
        camera.height = 32;
        camera.scene = calibrationCameraChart();
        QVERIFY(writeSyntheticDng(rawPath, camera));
        QVERIFY(write(dir.filePath("camera.dcp"),
                      syntheticDcp({{50708, {2, {}, "Testmaker Bayer 1"}},
                                    {50721, {10, {1, -0.3, -0.1, -0.4, 1.3, 0.1, -0.1, 0.2, 0.6}, {}}},
                                    {50778, {3, {21}, {}}},
                                    {50936, {2, {}, "Calibration test"}}})));
        const auto imported = importCameraProfile(dir.filePath("camera.dcp"));
        QCOMPARE(int(imported.status), int(ProfileStatus::Read));
        const QString catalog = dir.filePath("catalog.sqlite3");
        const auto value = [](Backend &backend, Adjustments::Control control) { return backend.values().at(control).toInt(); };
        const auto set = [](Backend &backend, Adjustments::Control control, int to) {
            backend.adjust(control, to);
            backend.finishAdjustment();
        };
        const auto selectPath = [](Backend &backend, const QString &path) {
            const int row = backend.photoModel()->rowForPath(path);
            if (row < 0)
                return false;
            backend.select(row);
            return QTest::qWaitFor([&] { return backend.sourceReady() && !backend.busy(); }, 10000);
        };
        const auto exportTo = [&](Backend &backend, const QString &name) {
            QSignalSpy status(&backend, &Backend::statusChanged);
            backend.exportPhoto(QUrl::fromLocalFile(dir.filePath("out/" + name)), false);
            const bool done = QTest::qWaitFor([&] { return !backend.busy() && !status.isEmpty(); }, 20000);
            const int code = done ? status.last().first().toInt() : -1;
            return code == 4 ? QImage(dir.filePath("out/" + name)) : QImage();
        };
        // The preview and the export of the photo, before and after calibrating it by control.
        const auto previewAndExport = [&](Backend &backend, Adjustments::Control control, int to, const QString &tag) {
            set(backend, control, 0);
            QTest::qWait(50);
            const QImage previewBefore = backend.preview(), exportBefore = exportTo(backend, tag + "-before.png");
            set(backend, control, to);
            QTest::qWait(50);
            const QImage previewAfter = backend.preview(), exportAfter = exportTo(backend, tag + "-after.png");
            if (previewBefore.isNull() || exportBefore.isNull() || previewAfter.isNull() || exportAfter.isNull())
                return QString("%1: nothing to compare").arg(tag);
            for (const auto &[name, why] : {std::pair{"preview", calibrationMoves(previewBefore, previewAfter, control, to)},
                                            std::pair{"export", calibrationMoves(exportBefore, exportAfter, control, to)}})
                if (!why.isEmpty())
                    return QString("%1 %2: %3").arg(tag, name, why);
            // The preview agrees with the export, patch by patch, within 2 levels.
            for (int i = 0; i < 16; ++i) {
                const auto a = chartPatch(previewAfter, i), b = chartPatch(exportAfter, i);
                for (int ch = 0; ch < 3; ++ch)
                    if (qAbs(a[ch] - b[ch]) > 2)
                        return QString("%1: patch %2's preview %3 and export %4").arg(tag).arg(i).arg(a[ch]).arg(b[ch]);
            }
            return QString();
        };
        {
            Backend backend;
            CatalogTestPicker picker;
            backend.setPicker(&picker);
            backend.openCatalog(catalog, {QUrl::fromLocalFile(chartPath), QUrl::fromLocalFile(otherPath),
                                          QUrl::fromLocalFile(rawPath)});
            QTRY_VERIFY(backend.photoModel()->rowCount() == 3 && !backend.busy());
            QVERIFY(backend.pasteGroups().contains(QVariantMap{{"key", "calibration"}, {"label", "Calibration"}, {"inPresets", true}}));
            QVERIFY(selectPath(backend, chartPath));
            // Each control is a step: undo and redo move it.
            set(backend, Adjustments::RedPrimaryHue, 60);
            QCOMPARE(value(backend, Adjustments::RedPrimaryHue), 60);
            backend.undo();
            QCOMPARE(value(backend, Adjustments::RedPrimaryHue), 0);
            backend.redo();
            QCOMPARE(value(backend, Adjustments::RedPrimaryHue), 60);
            set(backend, Adjustments::RedPrimaryHue, 0);
            // Preview and export, every primary control at -100 and 100.
            for (int c = Adjustments::RedPrimaryHue; c <= Adjustments::BluePrimarySaturation; ++c)
                for (const int to : {-100, 100}) {
                    const QString why = previewAndExport(backend, Adjustments::Control(c), to, QString("png-%1-%2").arg(c).arg(to));
                    QVERIFY2(why.isEmpty(), qPrintable(why));
                }
            for (int c = firstCalibrationControl(); c < Adjustments::Count; ++c)
                set(backend, Adjustments::Control(c), 0);
            // Pick neutral judges through the calibration: a gray picked under a magenta Shadows tint is
            // given a greener Tint, and without one stays as it is.
            QCOMPARE(backend.sampleWhiteBalance((5 + 0.5) / 8, 0.25), 0);
            QCOMPARE(value(backend, Adjustments::Tint), 0);
            set(backend, Adjustments::ShadowTint, 100);
            QCOMPARE(backend.sampleWhiteBalance((5 + 0.5) / 8, 0.25), 0);
            QVERIFY2(value(backend, Adjustments::Tint) < -20, qPrintable(QString::number(value(backend, Adjustments::Tint))));
            backend.undo();
            QCOMPARE(value(backend, Adjustments::Tint), 0);
            // Paste and presets carry the Calibration group, and nothing else when only it is chosen.
            set(backend, Adjustments::Exposure, 40);
            for (int c = firstCalibrationControl(); c < Adjustments::Count; ++c)
                set(backend, Adjustments::Control(c), source.values[c]);
            QVERIFY(backend.copySettings());
            QCOMPARE(backend.pasteSettings({photoKey(backend.photoModel(), otherPath)}, {"calibration"}), 1);
            QCOMPARE(backend.saveEditPreset("Matched", {"calibration"}), QString("saved"));
            QVERIFY(selectPath(backend, otherPath));
            for (int c = firstCalibrationControl(); c < Adjustments::Count; ++c)
                QCOMPARE(value(backend, Adjustments::Control(c)), source.values[c]);
            QCOMPARE(value(backend, Adjustments::Exposure), 0);
            backend.undo();
            for (int c = firstCalibrationControl(); c < Adjustments::Count; ++c)
                QCOMPARE(value(backend, Adjustments::Control(c)), 0);
            QCOMPARE(backend.applyEditPresetToCurrent("Matched"), 1);
            for (int c = firstCalibrationControl(); c < Adjustments::Count; ++c)
                QCOMPARE(value(backend, Adjustments::Control(c)), source.values[c]);
            QCOMPARE(value(backend, Adjustments::Exposure), 0);

            // The camera RAW of the chart, in its built-in color and through its camera profile.
            QVERIFY(selectPath(backend, rawPath));
            const double builtInGray = chartPatch(backend.preview(), 3)[1];
            for (const auto &[c, to] : {std::pair{Adjustments::RedPrimaryHue, 100}, std::pair{Adjustments::GreenPrimarySaturation, -100},
                                        std::pair{Adjustments::BluePrimaryHue, -100}}) {
                const QString why = previewAndExport(backend, c, to, QString("raw-%1").arg(c));
                QVERIFY2(why.isEmpty(), qPrintable(why));
            }
            QVERIFY(backend.setCameraProfile(imported.profile.id));
            // The preview is read again through the profile, which develops brighter than the built-in color.
            QTRY_VERIFY(chartPatch(backend.preview(), 3)[1] > builtInGray + 5);
            QTRY_VERIFY(!backend.busy());
            for (const auto &[c, to] : {std::pair{Adjustments::RedPrimaryHue, 100}, std::pair{Adjustments::GreenPrimarySaturation, -100},
                                        std::pair{Adjustments::BluePrimaryHue, -100}, std::pair{Adjustments::BluePrimarySaturation, 100}}) {
                const QString why = previewAndExport(backend, c, to, QString("profiled-%1").arg(c));
                QVERIFY2(why.isEmpty(), qPrintable(why));
            }
            QTRY_VERIFY(!backend.catalogSaving());
        }
        // Reopened, the catalog keeps every value.
        Backend reopened;
        reopened.openCatalog(catalog);
        QTRY_VERIFY(reopened.photoModel()->rowCount() == 3 && !reopened.busy());
        QVERIFY(selectPath(reopened, chartPath));
        for (int c = firstCalibrationControl(); c < Adjustments::Count; ++c)
            QCOMPARE(value(reopened, Adjustments::Control(c)), source.values[c]);
        QCOMPARE(value(reopened, Adjustments::Exposure), 40);
        QVERIFY(selectPath(reopened, rawPath));
        QCOMPARE(value(reopened, Adjustments::BluePrimarySaturation), 100);
    }

    void editPresetsAreStoredPerUserAndRefuseMalformedFiles() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray previous = qgetenv("XDG_CONFIG_HOME");
        const bool hadPrevious = qEnvironmentVariableIsSet("XDG_CONFIG_HOME");
        const auto restore = qScopeGuard([&] {
            hadPrevious ? qputenv("XDG_CONFIG_HOME", previous) : qunsetenv("XDG_CONFIG_HOME");
        });
        qputenv("XDG_CONFIG_HOME", dir.path().toUtf8());
        const QString path = dir.filePath("photolab/edit-presets.json");
        QCOMPARE(editPresetsPath(), path);
        QVERIFY(loadEditPresets(path).presets.isEmpty() && loadEditPresets(path).error.isEmpty());

        Adjustments edits;
        edits.values[Adjustments::Exposure] = 40;
        edits.values[Adjustments::Grain] = 25;
        edits.values[Adjustments::ShadowHue] = 200;
        edits.curves[1] = {{0, 0}, {100, 140}, {255, 255}};
        edits.sampledColors = {{29, 79, 84, 10, 0, -100, 0}};
        edits.rotation = 1;
        edits.crop = QRect(20, 40, 100, 200);  // In the turned 300×400 frame of a 400×300 photo.
        QVERIFY(!makeEditPreset("  ", {"tone"}, QSize(400, 300), edits));
        QVERIFY(!makeEditPreset("Look", {}, QSize(400, 300), edits));
        QVERIFY(!makeEditPreset("Look", {"tone", "nonsense"}, QSize(400, 300), edits));
        // A camera profile belongs to one camera (issue #144): no preset holds it.
        QVERIFY(!makeEditPreset("Look", {"tone", "cameraProfile"}, QSize(400, 300), edits));
        QVERIFY(!makeEditPreset("Look", {"cameraProfile"}, QSize(400, 300), edits));
        QVERIFY(!makeEditPreset("Look", {"tone", "look"}, QSize(400, 300), edits));
        QVERIFY(!makeEditPreset("Look", {"tone", "tone"}, QSize(400, 300), edits));
        // Groups are put in order, and only their fields are kept.
        const auto look = makeEditPreset(" Look ", {"crop", "curves", "tone"}, QSize(400, 300), edits);
        QVERIFY(look);
        QCOMPARE(look->name, QString("Look"));
        QCOMPARE(look->groups, (QStringList{"tone", "curves", "crop"}));
        QCOMPARE(look->edits.values[Adjustments::Exposure], 40);
        QCOMPARE(look->edits.values[Adjustments::Grain], 0);
        QCOMPARE(look->edits.values[Adjustments::ShadowHue], 0);
        QVERIFY(look->edits.curves == edits.curves && look->edits.sampledColors.empty());
        // A crop without its rotation keeps its pixels in the turned frame, which becomes the size.
        QCOMPARE(look->size, QSize(300, 400));
        QCOMPARE(look->edits.rotation, 0);
        QCOMPARE(look->edits.crop, edits.crop);
        const auto turned = makeEditPreset("Turned", {"rotation", "crop", "sampledColors"}, QSize(400, 300), edits);
        QVERIFY(turned);
        QCOMPARE(turned->size, QSize(400, 300));
        QCOMPARE(turned->edits.rotation, 1);
        QCOMPARE(turned->edits.crop, edits.crop);
        QVERIFY(turned->edits.sampledColors == edits.sampledColors);

        QVERIFY(!saveEditPresets(path, {*look, *look}).isEmpty());  // Duplicate names.
        auto renamed = *look;
        renamed.name = "LOOK";
        QVERIFY(!saveEditPresets(path, {*look, renamed}).isEmpty());  // Duplicates ignoring case.
        QVERIFY(saveEditPresets(path, {*look, *turned}).isEmpty());
        const auto loaded = loadEditPresets(path);
        QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
        QCOMPARE(loaded.presets.size(), 2);
        for (int i = 0; i < 2; ++i) {
            const auto &expected = i == 0 ? *look : *turned;
            QCOMPARE(loaded.presets[i].name, expected.name);
            QCOMPARE(loaded.presets[i].groups, expected.groups);
            QCOMPARE(loaded.presets[i].size, expected.size);
            QVERIFY(loaded.presets[i].edits == expected.edits);
        }
        QCOMPARE(findEditPreset(loaded.presets, "turned")->name, QString("Turned"));
        QVERIFY(!findEditPreset(loaded.presets, "Other"));
        // The file holds only the groups' keys, and saving what was read writes the same bytes.
        QFile stored(path);
        QVERIFY(stored.open(QIODevice::ReadOnly));
        const QByteArray bytes = stored.readAll();
        stored.close();
        const auto recipe = QJsonDocument::fromJson(bytes).object()["presets"].toArray()[0].toObject()["recipe"].toObject();
        QStringList keys = recipe.keys();
        QCOMPARE(keys, (QStringList{"blacks", "contrast", "crop", "curves", "exposure", "highlights", "shadows", "whites"}));
        QVERIFY(saveEditPresets(path, loaded.presets).isEmpty());
        QVERIFY(stored.open(QIODevice::ReadOnly));
        QCOMPARE(stored.readAll(), bytes);
        stored.close();

        // Each malformed store is refused whole.
        const auto presetJson = [&](const QString &name, const QString &groups, const QString &size, const QString &recipe) {
            return QString(R"({"name":"%1","groups":%2,"size":%3,"recipe":%4})").arg(name, groups, size, recipe);
        };
        const QString good = presetJson("Good", R"(["tone"])", R"({"width":10,"height":10})", R"({"exposure":20})");
        const QStringList broken{
            "not json",
            R"({"version":2,"presets":[]})",
            R"({"version":1,"presets":{}})",
            QString(R"({"version":1,"presets":[%1,%2]})").arg(good, presetJson("GOOD", R"(["tone"])", R"({"width":10,"height":10})", "{}")),
            QString(R"({"version":1,"presets":[%1]})").arg(presetJson("Bad", R"(["tone","nope"])", R"({"width":10,"height":10})", "{}")),
            QString(R"({"version":1,"presets":[%1]})").arg(presetJson("Camera", R"(["cameraProfile"])", R"({"width":10,"height":10})", "{}")),
            QString(R"({"version":1,"presets":[%1]})").arg(presetJson("Bad", R"([])", R"({"width":10,"height":10})", "{}")),
            QString(R"({"version":1,"presets":[%1]})").arg(presetJson("Bad", R"(["tone"])", R"({"width":0,"height":10})", "{}")),
            QString(R"({"version":1,"presets":[%1]})").arg(presetJson("Bad", R"(["tone"])", R"({"width":10.5,"height":10})", "{}")),
            QString(R"({"version":1,"presets":[%1]})").arg(presetJson("Bad", R"(["tone"])", R"({"width":10,"height":10})", R"({"exposure":1000})")),
            QString(R"({"version":1,"presets":[%1]})").arg(presetJson("Bad", R"(["crop"])", R"({"width":10,"height":10})", R"({"crop":{"x":5,"y":0,"width":6,"height":4}})")),
            QString(R"({"version":1,"presets":[%1]})").arg(presetJson("Bad", R"(["tone"])", R"({"width":10,"height":10})", R"({"grain":5})")),
            QString(R"({"version":1,"presets":[%1]})").arg(presetJson("Tab\\there", R"(["tone"])", R"({"width":10,"height":10})", "{}")),
            QString(R"({"version":1,"presets":[%1]})").arg(good) + QString(1024 * 1024, ' '),
        };
        for (const QString &contents : broken) {
            QVERIFY(write(path, contents.toUtf8()));
            const auto refused = loadEditPresets(path);
            QVERIFY2(!refused.error.isEmpty() && refused.presets.isEmpty(), qPrintable(contents.left(200)));
        }
        QVERIFY(write(path, QString(R"({"version":1,"presets":[%1]})").arg(good).toUtf8()));
        QCOMPARE(loadEditPresets(path).presets.size(), 1);

        // One preset as its own file.
        const QString file = dir.filePath("shared/look.json");
        QVERIFY(writeEditPresetFile(file, *turned).isEmpty());
        const auto read = readEditPresetFile(file);
        QVERIFY(read.error.isEmpty() && read.preset);
        QVERIFY(read.preset->edits == turned->edits && read.preset->size == turned->size && read.preset->groups == turned->groups);
        QFile shared(file);
        QVERIFY(shared.open(QIODevice::ReadOnly));
        const auto root = QJsonDocument::fromJson(shared.readAll()).object();
        QCOMPARE(root["type"].toString(), QString("photolab-edit-preset"));
        QCOMPARE(root["version"].toInt(), 1);
        const QStringList notPresets{"[]", R"({"type":"something","version":1,"preset":{}})",
                                     QString(R"({"type":"photolab-edit-preset","version":2,"preset":%1})").arg(good)};
        for (const QString &contents : notPresets) {
            QVERIFY(write(file, contents.toUtf8()));
            QCOMPARE(readEditPresetFile(file).error, QString("notPreset"));
        }
        QVERIFY(write(file, (QString(R"({"type":"photolab-edit-preset","version":1,"preset":%1})").arg(good) +
                             QString(1024 * 1024, ' ')).toUtf8()));
        QCOMPARE(readEditPresetFile(file).error, QString("tooLarge"));
        QVERIFY(write(file, QString(R"({"type":"photolab-edit-preset","version":1,"preset":%1})")
                                .arg(presetJson("Bad", R"(["tone"])", R"({"width":10,"height":10})", R"({"grain":5})")).toUtf8()));
        QCOMPARE(readEditPresetFile(file).error, QString("invalid"));
        QVERIFY(!readEditPresetFile(dir.filePath("missing.json")).preset);

        // A store that can't be read is never written over.
        const QByteArray damaged = R"({"version":9,"presets":[]})";
        QVERIFY(write(path, damaged));
        Backend backend;
        QVERIFY(!backend.editPresetsReadable());
        QCOMPARE(backend.deleteEditPreset("Good"), QString("unreadable"));
        // Nor is a preset exported from it reported as a bad destination.
        QSignalSpy finished(&backend, &Backend::editPresetFileFinished);
        CatalogTestPicker picker;
        backend.setPicker(&picker);
        emit picker.editPresetDestinationSelected(QUrl::fromLocalFile(dir.filePath("out.json")));
        QCOMPARE(finished.last()[0].toString(), QString("unreadable"));
        QFile kept(path);
        QVERIFY(kept.open(QIODevice::ReadOnly));
        QCOMPARE(kept.readAll(), damaged);
    }

    // Issue #15 acceptance: a preset saved in one catalog and user's settings, exported, imported in a
    // fresh one, and applied in another catalog to a photo of another size gives the chosen fields (the
    // crop by fraction) and keeps the rest; exporting it again writes the same bytes.
    void roundTripsAnEditPresetBetweenCatalogs() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray previous = qgetenv("XDG_CONFIG_HOME");
        const bool hadPrevious = qEnvironmentVariableIsSet("XDG_CONFIG_HOME");
        const auto restore = qScopeGuard([&] {
            hadPrevious ? qputenv("XDG_CONFIG_HOME", previous) : qunsetenv("XDG_CONFIG_HOME");
        });
        const auto photo = [&](const QString &name, QSize size) {
            QImage image(size, QImage::Format_RGB32);
            for (int y = 0; y < size.height(); ++y)
                for (int x = 0; x < size.width(); ++x)
                    image.setPixel(x, y, QColor::fromHsv(x * 359 / size.width(), 180, 200).rgb());
            const QString path = dir.filePath(name);
            return image.save(path) ? path : QString();
        };
        const QString source = photo("source.png", QSize(400, 300)), target = photo("target.png", QSize(600, 900));
        QVERIFY(!source.isEmpty() && !target.isEmpty());
        const QString exported = dir.filePath("shared/warm.json"), again = dir.filePath("shared/again.json");
        QVariantList curves, sampled;
        {
            qputenv("XDG_CONFIG_HOME", dir.filePath("config-a").toUtf8());
            {
                // Saving needs an open photo.
                Backend empty;
                QCOMPARE(empty.saveEditPreset("Warm look", {"tone"}), QString("noPhoto"));
            }
            Backend backend;
            CatalogTestPicker picker;
            backend.setPicker(&picker);
            backend.openCatalog(dir.filePath("a.sqlite3"), {QUrl::fromLocalFile(source)});
            QTRY_VERIFY(backend.sourceReady() && !backend.busy());
            backend.adjust(Adjustments::Exposure, 60);
            backend.adjust(Adjustments::Highlights, -30);
            backend.finishAdjustment();
            backend.adjust(Adjustments::Grain, 35);
            backend.finishAdjustment();
            QVERIFY(backend.setCurve(0, {QVariantList{0, 0}, QVariantList{128, 160}, QVariantList{255, 255}}));
            QCOMPARE(backend.sampleColor(0.1, 0.5), 0);
            backend.applyCrop(QRectF(0.2, 0.1, 0.5, 0.6));
            curves = backend.curves();
            sampled = backend.sampledColors();
            QCOMPARE(backend.saveEditPreset("  ", {"tone"}), QString("invalidName"));
            QCOMPARE(backend.saveEditPreset("Warm look", {"nonsense"}), QString("invalid"));
            QCOMPARE(backend.saveEditPreset("Warm look", {"tone", "curves", "sampledColors", "crop"}), QString("saved"));
            QCOMPARE(backend.editPresets().size(), 1);
            QCOMPARE(backend.editPresets()[0].toMap()["groups"].toStringList(),
                     (QStringList{"tone", "curves", "sampledColors", "crop"}));
            QSignalSpy finished(&backend, &Backend::editPresetFileFinished);
            backend.chooseEditPresetExport("warm LOOK");
            QCOMPARE(picker.presetExportRequests, 1);
            QVERIFY(picker.lastPresetSuggestion.toLocalFile().endsWith("/Warm look.json"));
            emit picker.editPresetDestinationSelected(QUrl::fromLocalFile(exported));
            QCOMPARE(finished.size(), 1);
            QCOMPARE(finished.last()[0].toString(), QString("exported"));
            QVERIFY(QFileInfo::exists(exported));
            QTRY_VERIFY(!backend.catalogSaving());
        }
        qputenv("XDG_CONFIG_HOME", dir.filePath("config-b").toUtf8());
        Backend backend;
        CatalogTestPicker picker;
        backend.setPicker(&picker);
        backend.openCatalog(dir.filePath("b.sqlite3"), {QUrl::fromLocalFile(target)});
        QTRY_VERIFY(backend.sourceReady() && !backend.busy());
        backend.adjust(Adjustments::Grain, 7);
        backend.finishAdjustment();
        backend.adjust(Adjustments::Saturation, 20);
        backend.finishAdjustment();
        QVERIFY(backend.editPresets().isEmpty());
        QCOMPARE(backend.applyEditPresetToCurrent("Warm look"), -1);
        QSignalSpy finished(&backend, &Backend::editPresetFileFinished);
        backend.chooseEditPresetImport();
        QCOMPARE(picker.presetImportRequests, 1);
        emit picker.editPresetSourceSelected(QUrl::fromLocalFile(exported));
        QCOMPARE(finished.last()[0].toString(), QString("imported"));
        QCOMPARE(finished.last()[1].toString(), QString("Warm look"));
        QCOMPARE(backend.editPresets().size(), 1);
        // Importing it again would replace it, so it's refused.
        emit picker.editPresetSourceSelected(QUrl::fromLocalFile(exported));
        QCOMPARE(finished.last()[0].toString(), QString("exists"));
        QVERIFY(write(dir.filePath("broken.json"), "{}"));
        emit picker.editPresetSourceSelected(QUrl::fromLocalFile(dir.filePath("broken.json")));
        QCOMPARE(finished.last()[0].toString(), QString("notPreset"));
        QCOMPARE(backend.editPresets().size(), 1);

        QCOMPARE(backend.applyEditPresetToCurrent("warm look"), 1);
        const auto value = [&](Adjustments::Control control) { return backend.values().at(control).toInt(); };
        QCOMPARE(value(Adjustments::Exposure), 60);
        QCOMPARE(value(Adjustments::Highlights), -30);
        QCOMPARE(value(Adjustments::Grain), 7);
        QCOMPARE(value(Adjustments::Saturation), 20);
        QCOMPARE(backend.curves(), curves);
        QCOMPARE(backend.sampledColors(), sampled);
        const QRectF crop = backend.cropRect();
        QVERIFY2(qAbs(crop.x() - 0.2) < 0.01 && qAbs(crop.y() - 0.1) < 0.01 && qAbs(crop.width() - 0.5) < 0.01 &&
                 qAbs(crop.height() - 0.6) < 0.01, qPrintable(QString("%1 %2 %3 %4").arg(crop.x()).arg(crop.y()).arg(crop.width()).arg(crop.height())));
        // Undo paste takes a preset back too.
        QCOMPARE(backend.undoPaste().value("reverted").toInt(), 1);
        QCOMPARE(value(Adjustments::Exposure), 0);
        QCOMPARE(value(Adjustments::Saturation), 20);

        // Exported again from here: the same bytes.
        backend.chooseEditPresetExport("Warm look");
        emit picker.editPresetDestinationSelected(QUrl::fromLocalFile(again));
        QCOMPARE(finished.last()[0].toString(), QString("exported"));
        QFile first(exported), second(again);
        QVERIFY(first.open(QIODevice::ReadOnly) && second.open(QIODevice::ReadOnly));
        QCOMPARE(second.readAll(), first.readAll());
        // A destination without a pending export does nothing but report.
        emit picker.editPresetDestinationSelected(QUrl::fromLocalFile(dir.filePath("stray.json")));
        QCOMPARE(finished.last()[0].toString(), QString("exportFailed"));
        QVERIFY(!QFileInfo::exists(dir.filePath("stray.json")));
        QCOMPARE(backend.deleteEditPreset("WARM LOOK"), QString("deleted"));
        QCOMPARE(backend.deleteEditPreset("Warm look"), QString("missing"));
        QVERIFY(backend.editPresets().isEmpty());
        QTRY_VERIFY(!backend.catalogSaving());
    }

    // Issue #15: an import can apply an edit preset to each new photo, as its first undo step, saved;
    // photos already in the library are untouched, and a preset that's gone refuses the import.
    // Issue #16's first acceptance criterion: two saved versions survive a restart, with the history,
    // and switching between them creates no copy of the original.
    void keepsHistoryAndSnapshotsAcrossARestart() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(QDir().mkpath(dir.filePath("in")));
        QImage image(40, 20, QImage::Format_RGB32);
        image.fill(QColor(90, 120, 150));
        const QString path = dir.filePath("in/photo.png");
        QVERIFY(image.save(path));
        const QString catalog = dir.filePath("catalog.sqlite3");
        const auto folder = [&] { return QDir(dir.filePath("in")).entryList(QDir::Files | QDir::Hidden); };
        QImage warm, cool;
        {
            Backend backend;
            backend.openCatalog(catalog, {QUrl::fromLocalFile(path)});
            QTRY_VERIFY(backend.sourceReady());
            QCOMPARE(backend.saveSnapshot("Warm"), QString("saved")); // of the unedited photo
            backend.adjust(Adjustments::Warmth, 60);
            backend.finishAdjustment();
            QCOMPARE(backend.renameSnapshot(0, "Original"), QString("renamed"));
            QCOMPARE(backend.saveSnapshot(" warm "), QString("saved"));
            warm = backend.preview();
            QCOMPARE(backend.saveSnapshot("WARM"), QString("exists"));
            QCOMPARE(backend.saveSnapshot("   "), QString("invalidName"));
            QCOMPARE(backend.saveSnapshot(QString(65, 'x')), QString("invalidName"));
            QCOMPARE(backend.renameSnapshot(0, "Warm"), QString("exists"));
            QCOMPARE(backend.renameSnapshot(5, "Other"), QString("missing"));
            backend.adjust(Adjustments::Warmth, -60);
            backend.finishAdjustment();
            backend.rotate(true);
            QCOMPARE(backend.saveSnapshot("Cool"), QString("saved"));
            cool = backend.preview();
            QCOMPARE(backend.saveSnapshot("Scratch"), QString("saved"));
            QVERIFY(backend.deleteSnapshot(3));
            QVERIFY(!backend.deleteSnapshot(3));
            backend.adjust(Adjustments::Exposure, 40);
            backend.finishAdjustment();
            backend.undo(); // An undone step is kept, to redo after the restart.
            QCOMPARE(backend.historyStep(), 3);
            QCOMPARE(backend.historySteps().size(), 5);
            QTRY_VERIFY(!backend.catalogSaving());
            QVERIFY2(backend.catalogSaveError().isEmpty(), qPrintable(backend.catalogSaveError()));
        }
        {
            Backend backend;
            backend.openCatalog(catalog);
            QTRY_VERIFY(backend.sourceReady());
            QCOMPARE(backend.preview(), cool);
            QCOMPARE(backend.historyStep(), 3);
            const auto steps = backend.historySteps();
            QCOMPARE(steps.size(), 5);
            QCOMPARE(steps[0].toMap()["groups"].toStringList(), QStringList());
            QCOMPARE(steps[1].toMap()["groups"].toStringList(), QStringList{"Color"});
            QCOMPARE(steps[3].toMap()["groups"].toStringList(), QStringList{"Rotation"});
            QCOMPARE(steps[4].toMap()["groups"].toStringList(), QStringList{"Tone"});
            QVERIFY(backend.canUndo() && backend.canRedo());
            QStringList names;
            for (const auto &snapshot : backend.snapshots())
                names.append(snapshot.toMap()["name"].toString());
            QCOMPARE(names, QStringList({"Original", "warm", "Cool"}));
            QVERIFY(!backend.snapshots()[0].toMap()["createdAt"].toString().isEmpty());

            // Switching between the versions: each restore is a new step, and Undo takes it back.
            QVERIFY(backend.restoreSnapshot(1));
            QCOMPARE(backend.preview(), warm);
            QCOMPARE(backend.dimensions(), QSize(40, 20));
            QCOMPARE(backend.historyStep(), 4);
            QCOMPARE(backend.historySteps().size(), 5); // The undone step was replaced.
            QVERIFY(backend.restoreSnapshot(2));
            QCOMPARE(backend.preview(), cool);
            QVERIFY(backend.restoreSnapshot(0));
            QCOMPARE(backend.values()[Adjustments::Warmth].toInt(), 0);
            backend.undo();
            QCOMPARE(backend.preview(), cool);
            QVERIFY(!backend.restoreSnapshot(3));
            // A step can be chosen directly.
            QVERIFY(backend.goToHistoryStep(1));
            QCOMPARE(backend.preview(), warm);
            QVERIFY(!backend.goToHistoryStep(99) && !backend.goToHistoryStep(-1));
            QCOMPARE(backend.historyStep(), 1);
            QTRY_VERIFY(!backend.catalogSaving());
        }
        {
            Backend backend;
            backend.openCatalog(catalog);
            QTRY_VERIFY(backend.sourceReady());
            QCOMPARE(backend.preview(), warm);
            QCOMPARE(backend.historyStep(), 1);
            QCOMPARE(backend.snapshots().size(), 3);

            // History is bounded: the oldest steps go, the snapshots stay.
            for (int i = 1; i <= CatalogHistory::maximumSteps + 5; ++i) {
                backend.adjust(Adjustments::Exposure, i);
                backend.finishAdjustment();
            }
            QCOMPARE(backend.historySteps().size(), CatalogHistory::maximumSteps);
            QCOMPARE(backend.historyStep(), CatalogHistory::maximumSteps - 1);
            QTRY_VERIFY(!backend.catalogSaving());
        }
        Backend backend;
        backend.openCatalog(catalog);
        QTRY_VERIFY(backend.sourceReady());
        QCOMPARE(backend.historySteps().size(), CatalogHistory::maximumSteps);
        QCOMPARE(backend.values()[Adjustments::Exposure].toInt(), CatalogHistory::maximumSteps + 5);
        for (int i = 0; i < CatalogHistory::maximumSteps - 1; ++i)
            backend.undo();
        QVERIFY(!backend.canUndo());
        QCOMPARE(backend.values()[Adjustments::Exposure].toInt(), 6);
        QCOMPARE(backend.snapshots().size(), 3);
        // The original is untouched and alone: versions are recipes in the catalog, not files.
        QCOMPARE(folder(), QStringList{"photo.png"});
        QImage reread(path);
        QCOMPARE(reread.convertToFormat(QImage::Format_RGB32), image);
        QTRY_VERIFY(!backend.catalogSaving());
    }

    // Issue #16's second acceptance criterion: a virtual copy is a second version of the same file,
    // with its own edits that survive a restart, and each version exports as edited.
    void virtualCopiesAreVersionsOfOneFile() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(QDir().mkpath(dir.filePath("in")));
        QImage image(40, 20, QImage::Format_RGB32);
        image.fill(QColor(120, 120, 120));
        const QString path = dir.filePath("in/photo.png");
        QVERIFY(image.save(path));
        QFile original(path);
        QVERIFY(original.open(QIODevice::ReadOnly));
        const QByteArray originalBytes = original.readAll();
        original.close();
        const QString catalog = dir.filePath("catalog.sqlite3");
        const auto folder = [&] { return QDir(dir.filePath("in")).entryList(QDir::Files | QDir::Hidden); };
        QString originalKey, copyKey;
        {
            Backend backend;
            backend.openCatalog(catalog, {QUrl::fromLocalFile(path)});
            QTRY_VERIFY(backend.sourceReady());
            originalKey = backend.libraryModel()->keyAt(0);
            backend.adjust(Adjustments::Exposure, 100);
            backend.finishAdjustment();
            QCOMPARE(backend.saveSnapshot("Bright"), QString("saved"));
            QVERIFY(!backend.isVirtualCopy());
            QVERIFY(backend.createVirtualCopy());
            // The copy opens with the original's edits, its own history, and no snapshots.
            QTRY_VERIFY(backend.sourceReady());
            QCOMPARE(backend.selected(), 1);
            QVERIFY(backend.isVirtualCopy());
            QCOMPARE(backend.versionName(), QString("Copy 1"));
            QCOMPARE(backend.values()[Adjustments::Exposure].toInt(), 100);
            QVERIFY(!backend.canUndo());
            QVERIFY(backend.snapshots().isEmpty());
            copyKey = backend.libraryModel()->keyAt(1);
            QVERIFY(copyKey != originalKey);
            QCOMPARE(backend.libraryModel()->pathAt(1), path);
            QCOMPARE(backend.libraryModel()->data(backend.libraryModel()->index(1, 0), PhotoListModel::NameRole).toString(),
                     QString("photo.png · Copy 1"));
            backend.adjust(Adjustments::Exposure, -100);
            backend.finishAdjustment();
            backend.setPhotoCulling(1, 4, 1, 2);
            // A copy can't write the file's sidecar.
            QCOMPARE(backend.writeSidecar(copyKey), QString("virtualCopy"));
            QCOMPARE(backend.loadSidecar(copyKey), QString("virtualCopy"));
            // Copies of the original and of the copy both name the original, with the next free number.
            QCOMPARE(backend.createVirtualCopies({originalKey, copyKey, copyKey}), 2);
            QCOMPARE(backend.photos().size(), 4);
            QCOMPARE(backend.libraryModel()->data(backend.libraryModel()->index(3, 0), PhotoListModel::NameRole).toString(),
                     QString("photo.png · Copy 3"));
            QCOMPARE(backend.createVirtualCopies({"unknown"}), 0);
            // The library model shows a copy's culling at once, for the stars and the filter.
            const auto *model = backend.photoModel();
            QCOMPARE(model->data(model->index(2, 0), PhotoListModel::RatingRole).toInt(), 0);
            QCOMPARE(model->data(model->index(3, 0), PhotoListModel::RatingRole).toInt(), 4);
            QCOMPARE(model->data(model->index(3, 0), PhotoListModel::FlagRole).toInt(), 1);
            QTRY_VERIFY(!backend.catalogSaving());
            QVERIFY2(backend.catalogSaveError().isEmpty(), qPrintable(backend.catalogSaveError()));
        }
        QImage originalExport, copyExport;
        QString thirdKey;
        {
            Backend backend;
            backend.openCatalog(catalog);
            QTRY_VERIFY(backend.sourceReady());
            QCOMPARE(backend.photos().size(), 4);
            // The first copy was open, with its own edits, culling, and history.
            QCOMPARE(backend.selected(), 1);
            QVERIFY(backend.isVirtualCopy());
            QCOMPARE(backend.versionName(), QString("Copy 1"));
            QCOMPARE(backend.values()[Adjustments::Exposure].toInt(), -100);
            QCOMPARE(backend.photoCulling(1).value("rating").toInt(), 4);
            QVERIFY(backend.canUndo());
            backend.exportPhoto(QUrl::fromLocalFile(dir.filePath("copy.png")), false);
            QTRY_VERIFY(!backend.busy());
            copyExport = QImage(dir.filePath("copy.png"));
            backend.select(0);
            QTRY_VERIFY(backend.sourceReady());
            QVERIFY(!backend.isVirtualCopy());
            QCOMPARE(backend.values()[Adjustments::Exposure].toInt(), 100);
            QCOMPARE(backend.snapshots().size(), 1);
            QCOMPARE(backend.photoCulling(0).value("rating").toInt(), 0);
            backend.exportPhoto(QUrl::fromLocalFile(dir.filePath("original.png")), false);
            QTRY_VERIFY(!backend.busy());
            originalExport = QImage(dir.filePath("original.png"));

            // Removing a copy: it leaves its album and a stack it made with the original, which,
            // left with one photo, goes; the original can't be removed this way.
            QVERIFY(!backend.removeVirtualCopy(originalKey));
            // A backup holds the copies; restoring it brings back one removed since.
            QTRY_VERIFY(!backend.catalogSaving());
            backend.createCatalogBackup(QUrl::fromLocalFile(dir.filePath("backup.sqlite3")));
            QTRY_VERIFY(QFileInfo::exists(dir.filePath("backup.sqlite3")) && backend.canBackupCatalog());
            QVERIFY(backend.catalogTransferError().isEmpty());
            QVERIFY(backend.removeVirtualCopy(QString()) == false);
            backend.select(1);
            QTRY_VERIFY(backend.sourceReady());
            QVERIFY(backend.removeVirtualCopy(copyKey));
            QTRY_VERIFY(backend.sourceReady() && !backend.catalogSaving());
            QCOMPARE(backend.photos().size(), 3);
            backend.restoreCatalogBackup(QUrl::fromLocalFile(dir.filePath("backup.sqlite3")));
            QTRY_VERIFY(backend.photos().size() == 4 && backend.canBackupCatalog());
            QVERIFY2(backend.catalogTransferError().isEmpty(), qPrintable(backend.catalogTransferError()));
            QCOMPARE(backend.libraryModel()->sourceRowForKey(copyKey), 1);
            backend.select(0);
            QTRY_VERIFY(backend.sourceReady());
            thirdKey = backend.libraryModel()->keyAt(3);
            backend.createAlbum("Picks");
            const QString album = backend.albums().last().toMap().value("id").toString();
            backend.addPhotoToAlbum(album, 2);
            backend.addPhotoToAlbum(album, 3);
            QVERIFY(!backend.createStack({originalKey, thirdKey}).isEmpty());
            QVERIFY(!backend.photoStack(0).isEmpty());
            backend.select(3);
            QTRY_VERIFY(backend.sourceReady());
            // Only the copy named, and only while it's open.
            QVERIFY(!backend.removeVirtualCopy(copyKey));
            QCOMPARE(backend.photos().size(), 4);
            QVERIFY(backend.removeVirtualCopy(thirdKey));
            QTRY_VERIFY(backend.sourceReady());
            QCOMPARE(backend.selected(), 0);
            QCOMPARE(backend.photos().size(), 3);
            QCOMPARE(backend.libraryModel()->sourceRowForKey(thirdKey), -1);
            QVERIFY(backend.photoStack(0).isEmpty());
            QTRY_VERIFY(!backend.catalogSaving());
            QVERIFY2(backend.catalogSaveError().isEmpty(), qPrintable(backend.catalogSaveError()));
        }
        // The two versions export differently from one file: brighter and darker than it.
        QVERIFY(!originalExport.isNull() && !copyExport.isNull());
        QCOMPARE(originalExport.size(), QSize(40, 20));
        QCOMPARE(copyExport.size(), QSize(40, 20));
        const int source = QColor(image.pixel(10, 10)).red();
        QVERIFY2(QColor(originalExport.pixel(10, 10)).red() > source + 40, "the original's +1 EV");
        QVERIFY2(QColor(copyExport.pixel(10, 10)).red() < source - 30, "the copy's -1 EV");

        Backend backend;
        backend.openCatalog(catalog);
        QTRY_VERIFY(backend.sourceReady());
        QCOMPARE(backend.photos().size(), 3);
        QCOMPARE(backend.libraryModel()->sourceRowForKey(thirdKey), -1);
        QVERIFY(backend.photoStack(0).isEmpty());
        const auto albums = backend.albums();
        const auto picks = std::find_if(albums.cbegin(), albums.cend(),
                                        [](const QVariant &album) { return album.toMap().value("name") == "Picks"; });
        QVERIFY(picks != albums.cend());
        backend.selectAlbum(picks->toMap().value("id").toString());
        QTRY_COMPARE(backend.libraryModel()->rowCount(), 1);
        QCOMPARE(backend.libraryModel()->keyAt(0), backend.photoModel()->data(backend.photoModel()->index(2, 0), PhotoListModel::KeyRole).toString());
        // The original file is untouched and alone: versions are records in the catalog.
        QCOMPARE(folder(), QStringList{"photo.png"});
        QVERIFY(original.open(QIODevice::ReadOnly));
        QCOMPARE(original.readAll(), originalBytes);
        QTRY_VERIFY(!backend.catalogSaving());
    }

    // A virtual copy shares its original's file: relinking it or accepting it changed moves both.
    void virtualCopiesFollowTheirFile() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QImage image(40, 20, QImage::Format_RGB32);
        image.fill(QColor(120, 120, 120));
        const QString path = dir.filePath("photo.png");
        const QString moved = dir.filePath("moved.png");
        QVERIFY(image.save(path));
        const QString catalog = dir.filePath("catalog.sqlite3");
        {
            Backend backend;
            backend.openCatalog(catalog, {QUrl::fromLocalFile(path)});
            QTRY_VERIFY(backend.sourceReady());
            QVERIFY(backend.createVirtualCopy());
            QTRY_VERIFY(backend.sourceReady());
            backend.select(0);
            QTRY_VERIFY(backend.sourceReady());
            QTRY_VERIFY(!backend.catalogSaving());
        }
        QVERIFY(QFile::rename(path, moved));
        {
            Backend backend;
            backend.openCatalog(catalog);
            QTRY_VERIFY(backend.sourceMissing());
            QCOMPARE(backend.selected(), 0);
            backend.relinkOriginal(QUrl::fromLocalFile(moved));
            QTRY_VERIFY(backend.sourceReady());
            QVERIFY(backend.catalogTransferError().isEmpty());
            backend.select(1);
            QTRY_VERIFY(backend.sourceReady());
            QVERIFY(backend.isVirtualCopy());
            QCOMPARE(backend.libraryModel()->pathAt(1), moved);
            QTRY_VERIFY(!backend.catalogSaving());
        }
        // The same file, rewritten at its size, is accepted once for both.
        image.fill(QColor(30, 60, 90));
        QVERIFY(image.save(moved));
        {
            Backend backend;
            backend.openCatalog(catalog);
            QTRY_VERIFY(backend.sourceChanged());
            QCOMPARE(backend.selected(), 1);
            backend.acceptChangedSource();
            QTRY_VERIFY(backend.sourceReady());
            QVERIFY(backend.catalogTransferError().isEmpty());
            backend.select(0);
            QTRY_VERIFY(backend.sourceReady() || backend.sourceChanged() || backend.sourceMissing());
            QVERIFY(backend.sourceReady());
            QTRY_VERIFY(!backend.catalogSaving());
        }
        Backend backend;
        backend.openCatalog(catalog);
        QTRY_VERIFY(backend.sourceReady() || backend.sourceChanged() || backend.sourceMissing());
        QVERIFY(backend.sourceReady());
        QCOMPARE(backend.libraryModel()->pathAt(0), moved);
        QCOMPARE(backend.libraryModel()->pathAt(1), moved);
    }

    // A copy made after its original's preview was evicted from the offline cache still has the
    // original's fingerprint, so a file changed since then is changed for the copy too.
    void virtualCopiesKeepAnEvictedFingerprint() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QImage image(40, 20, QImage::Format_RGB32);
        image.fill(QColor(120, 120, 120));
        const QString path = dir.filePath("photo.png");
        QVERIFY(image.save(path));
        const QString catalog = dir.filePath("catalog.sqlite3");
        QString id;
        {
            Backend backend;
            backend.openCatalog(catalog, {QUrl::fromLocalFile(path)});
            QTRY_VERIFY(backend.sourceReady());
            id = backend.libraryModel()->keyAt(0);
            QTRY_VERIFY(!backend.catalogSaving());
        }
        // Evict the preview as the cache does: keep the 32-byte digest alone.
        const QString record = catalog + ".previews/" +
                               QCryptographicHash::hash(id.toUtf8(), QCryptographicHash::Sha256).toHex() + ".preview";
        QFile preview(record);
        QVERIFY(preview.open(QIODevice::ReadWrite));
        QVERIFY(preview.resize(32));
        preview.close();
        image.fill(QColor(30, 60, 90));
        QVERIFY(image.save(path));

        Backend backend;
        backend.openCatalog(catalog);
        QTRY_VERIFY(backend.sourceChanged());
        QCOMPARE(backend.createVirtualCopies({id}), 1);
        backend.select(1);
        QTRY_VERIFY(backend.sourceChanged() || backend.sourceReady());
        QVERIFY(backend.isVirtualCopy());
        QVERIFY(backend.sourceChanged());
        QTRY_VERIFY(!backend.catalogSaving());
    }

    // Issue #16 slice 3: the pane beside the edit shows a fixed Before of the open photo, rendered as
    // the main preview would render that state, or a reference photo pinned for the session.
    void sidePaneShowsBeforeAndAReference() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QImage gray(40, 20, QImage::Format_RGB32);
        gray.fill(QColor(120, 120, 120));
        QImage teal(30, 30, QImage::Format_RGB32);
        teal.fill(QColor(20, 140, 150));
        const QString first = dir.filePath("first.png");
        const QString second = dir.filePath("second.png");
        QVERIFY(gray.save(first) && teal.save(second));
        Backend backend;
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(first), QUrl::fromLocalFile(second)});
        QTRY_VERIFY(backend.sourceReady() && backend.photos().size() == 2);
        backend.select(0);
        QTRY_VERIFY(backend.sourceReady());
        const QString firstKey = backend.libraryModel()->keyAt(0);
        const QString secondKey = backend.libraryModel()->keyAt(1);
        const QImage unedited = backend.preview();
        // A side pane renders off the UI thread; wait for the one now asked for.
        const auto sideImage = [&] {
            [&] { QTRY_VERIFY(backend.sideShown() && backend.sideReady() && !backend.sideLoading()); }();
            return backend.sidePreview();
        };

        // Nothing shows until asked, and the pane stays out of the backend's own signals.
        QCOMPARE(backend.sideView(), 0);
        QVERIFY(!backend.sideShown());
        QVERIFY(!backend.setSideView(2)); // no reference pinned
        QVERIFY(!backend.setBefore(1, 0)); // no snapshot

        backend.adjust(Adjustments::Exposure, 100);
        backend.finishAdjustment();
        QCOMPARE(backend.saveSnapshot("Bright"), QString("saved"));
        const QImage bright = backend.preview();
        backend.adjust(Adjustments::Exposure, -60);
        backend.finishAdjustment();
        QVERIFY(backend.preview() != bright);

        // Before defaults to unedited: the photo as the main preview shows it without edits.
        QVERIFY(backend.toggleSideView(1));
        QCOMPARE(backend.sideView(), 1);
        QCOMPARE(sideImage(), unedited);
        QCOMPARE(backend.sideLabel(), QString("Before: unedited"));
        // A snapshot: pixel for pixel what restoring it shows.
        QVERIFY(backend.setBefore(1, 0));
        QCOMPARE(backend.sideLabel(), QString("Before: snapshot “Bright”"));
        QCOMPARE(sideImage(), bright);
        // Editing changes only the edit; Before stays as it was, without another render.
        const int revision = backend.sideRevision();
        backend.adjust(Adjustments::Contrast, 40);
        backend.finishAdjustment();
        QCOMPARE(backend.sideRevision(), revision);
        QCOMPARE(backend.sidePreview(), bright);
        // A history step, numbered from 1 for people.
        QVERIFY(backend.setBefore(2, 1));
        QCOMPARE(backend.sideLabel(), QString("Before: history step 2"));
        QCOMPARE(sideImage(), bright);
        QVERIFY(!backend.setBefore(2, 99));
        // A step is fixed when chosen: at the 100-step bound every new step renumbers the rest, and a
        // drag replaces the newest, yet the pane keeps what was chosen, without another render.
        for (int value = 1; backend.historySteps().size() < CatalogHistory::maximumSteps; ++value) {
            backend.adjust(Adjustments::Shadows, value);
            backend.finishAdjustment();
        }
        QVERIFY(backend.setBefore(2, CatalogHistory::maximumSteps - 1));
        const QImage chosen = sideImage();
        const int fixed = backend.sideRevision();
        for (const int value : {10, 20, 30}) {
            backend.adjust(Adjustments::Contrast, value);
            QCOMPARE(backend.sideRevision(), fixed);
        }
        backend.finishAdjustment();
        backend.adjust(Adjustments::Exposure, 5);
        backend.finishAdjustment();
        QCOMPARE(backend.sideRevision(), fixed);
        QCOMPARE(backend.sidePreview(), chosen);
        QCOMPARE(backend.sideLabel(), QString("Before: history step 100"));
        // A deleted snapshot stays as it was chosen too.
        QCOMPARE(backend.saveSnapshot("Passing"), QString("saved"));
        const QImage passing = backend.preview();
        QVERIFY(backend.setBefore(1, 1));
        QCOMPARE(sideImage(), passing);
        QVERIFY(backend.deleteSnapshot(1));
        backend.adjust(Adjustments::Shadows, 0); // Leaves only Exposure and Contrast for the copy below.
        backend.finishAdjustment();
        QCOMPARE(backend.sideLabel(), QString("Before: snapshot “Passing”"));
        QCOMPARE(backend.sidePreview(), passing);
        // Choices made in quick succession: only the last one's result is kept.
        QVERIFY(backend.setBefore(0));
        QVERIFY(backend.setBefore(1, 0));
        QCOMPARE(sideImage(), bright);
        // A choice is for the open photo: another photo starts from unedited, even where the same
        // step exists.
        QVERIFY(backend.setBefore(2, 0));
        QCOMPARE(backend.sideLabel(), QString("Before: history step 1"));
        backend.select(1);
        QTRY_VERIFY(backend.sourceReady());
        QCOMPARE(backend.sideLabel(), QString("Before: unedited"));
        backend.select(0);
        QTRY_VERIFY(backend.sourceReady());
        QCOMPARE(backend.sideLabel(), QString("Before: unedited"));

        // Another version of the file: its own edits.
        QVERIFY(backend.createVirtualCopy());
        QTRY_VERIFY(backend.sourceReady());
        const QString copyKey = backend.photoKey();
        backend.adjust(Adjustments::Exposure, 0);
        backend.adjust(Adjustments::Contrast, 0);
        backend.finishAdjustment();
        const QImage copyPreview = backend.preview();
        QCOMPARE(copyPreview, unedited);
        // A different open photo starts Before from unedited again.
        QCOMPARE(backend.sideLabel(), QString("Before: unedited"));
        QVERIFY(backend.setBefore(3, firstKey));
        QCOMPARE(backend.sideLabel(), QString("Before: the original version"));
        QCOMPARE(backend.versions().size(), 1);
        backend.select(0);
        QTRY_VERIFY(backend.sourceReady());
        const QImage firstEdit = backend.preview();
        QVERIFY(!backend.setBefore(3, secondKey)); // another file
        QVERIFY(backend.setBefore(3, copyKey));
        QCOMPARE(backend.sideLabel(), QString("Before: version “Copy 1”"));
        QCOMPARE(sideImage(), copyPreview);

        // Pinning a reference: the open photo itself shows nothing beside it.
        QVERIFY(backend.pinReference());
        QCOMPARE(backend.referenceKey(), firstKey);
        QVERIFY(backend.toggleSideView(2));
        QCOMPARE(backend.sideView(), 2);
        QVERIFY(!backend.sideShown());
        backend.select(1);
        QTRY_VERIFY(backend.sourceReady());
        QCOMPARE(backend.sideLabel(), QString("Reference: first.png"));
        QCOMPARE(sideImage(), firstEdit);
        // The reference follows its own edits, such as a paste onto it.
        QVERIFY(backend.copySettings());
        QVERIFY(backend.pasteSettings({firstKey}, {"tone"}) > 0);
        QTRY_VERIFY(backend.sideReady() && backend.sidePreview() != firstEdit);
        // Removing the pinned photo unpins it and closes the pane.
        backend.select(2);
        QTRY_VERIFY(backend.sourceReady());
        QVERIFY(backend.pinReference());
        QCOMPARE(backend.referenceKey(), copyKey);
        QVERIFY(backend.removeVirtualCopy(copyKey));
        QTRY_VERIFY(backend.sourceReady());
        QVERIFY(backend.referenceKey().isEmpty());
        QCOMPARE(backend.sideView(), 0);
        QVERIFY(!backend.sideShown());

        // A restored catalog starts with no pane and nothing pinned.
        QVERIFY(backend.pinReference());
        QVERIFY(backend.setSideView(1));
        QTRY_VERIFY(!backend.catalogSaving());
        backend.createCatalogBackup(QUrl::fromLocalFile(dir.filePath("backup.sqlite3")));
        QTRY_VERIFY(QFileInfo::exists(dir.filePath("backup.sqlite3")) && backend.canBackupCatalog());
        backend.restoreCatalogBackup(QUrl::fromLocalFile(dir.filePath("backup.sqlite3")));
        QTRY_VERIFY(backend.canBackupCatalog() && backend.sourceReady());
        QVERIFY(backend.catalogTransferError().isEmpty());
        QCOMPARE(backend.sideView(), 0);
        QVERIFY(backend.referenceKey().isEmpty());
    }

    void appliesAnEditPresetOnImport() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray previous = qgetenv("XDG_CONFIG_HOME");
        const bool hadPrevious = qEnvironmentVariableIsSet("XDG_CONFIG_HOME");
        const auto restore = qScopeGuard([&] {
            hadPrevious ? qputenv("XDG_CONFIG_HOME", previous) : qunsetenv("XDG_CONFIG_HOME");
        });
        qputenv("XDG_CONFIG_HOME", dir.filePath("config").toUtf8());
        Adjustments look;
        look.values[Adjustments::Exposure] = 55;
        look.values[Adjustments::Grain] = 40;  // Not in the preset's groups.
        look.crop = QRect(100, 50, 200, 100);  // The middle quarter of a 400×200 photo.
        const auto preset = makeEditPreset("Bright", {"tone", "crop"}, QSize(400, 200), look);
        QVERIFY(preset);
        QVERIFY(saveEditPresets(editPresetsPath(), {*preset}).isEmpty());

        const auto photo = [&](const QString &folder, const QString &name, QSize size, QColor color) {
            QDir().mkpath(dir.filePath(folder));
            QImage image(size, QImage::Format_RGB32);
            image.fill(color);
            const QString path = dir.filePath(folder + "/" + name);
            return image.save(path) ? path : QString();
        };
        const QString existing = photo("in", "existing.png", QSize(300, 300), Qt::gray);
        const QString first = photo("in", "first.png", QSize(800, 600), Qt::red);
        const QString second = photo("in", "second.png", QSize(600, 900), Qt::blue);
        const QString copied = photo("in", "copied.png", QSize(500, 500), Qt::green);
        QVERIFY(!existing.isEmpty() && !first.isEmpty() && !second.isEmpty() && !copied.isEmpty());
        QVERIFY(QDir().mkpath(dir.filePath("copies")));
        const QString catalog = dir.filePath("catalog.sqlite3");
        const auto selectPath = [](Backend &backend, const QString &path) {
            const int row = backend.photoModel()->rowForPath(path);
            if (row >= 0)
                backend.select(row);
            return row >= 0;
        };
        const auto checkPresetApplied = [&](Backend &backend, const QString &path) {
            if (!selectPath(backend, path))
                return QString("not in the library: ") + path;
            if (!QTest::qWaitFor([&] { return backend.sourceReady(); }))
                return QString("not ready");
            const QRectF crop = backend.cropRect();
            if (backend.values().at(Adjustments::Exposure).toInt() != 55 || backend.values().at(Adjustments::Grain).toInt() != 0 ||
                qAbs(crop.x() - 0.25) > 0.01 || qAbs(crop.y() - 0.25) > 0.01 || qAbs(crop.width() - 0.5) > 0.01 ||
                qAbs(crop.height() - 0.5) > 0.01)
                return QString("preset not applied to ") + path;
            return QString();
        };
        QString copyPath;
        {
            Backend backend;
            backend.openCatalog(catalog, {QUrl::fromLocalFile(existing)});
            QTRY_VERIFY(backend.sourceReady() && !backend.busy());
            backend.adjust(Adjustments::Exposure, -20);
            backend.finishAdjustment();
            // A preset that isn't there refuses the import.
            QVERIFY(!backend.importPhotos({QUrl::fromLocalFile(first)}, "Missing"));
            QTest::qWait(50);
            QCOMPARE(backend.photoModel()->rowCount(), 1);
            // Referenced in place, with the preset; the photo already there, imported again, is skipped.
            QVERIFY(backend.importPhotos({QUrl::fromLocalFile(first), QUrl::fromLocalFile(second),
                                          QUrl::fromLocalFile(existing)}, "bright"));
            QTRY_VERIFY(!backend.busy() && backend.photoModel()->rowCount() == 3);
            for (const QString &path : {first, second}) {
                const QString problem = checkPresetApplied(backend, path);
                QVERIFY2(problem.isEmpty(), qPrintable(problem));
                // One undo step back to unedited.
                QVERIFY(backend.canUndo());
                backend.undo();
                QCOMPARE(backend.values().at(Adjustments::Exposure).toInt(), 0);
                QCOMPARE(backend.cropRect(), QRectF(0, 0, 1, 1));
                QVERIFY(!backend.canUndo());
                backend.redo();
                QCOMPARE(backend.values().at(Adjustments::Exposure).toInt(), 55);
            }
            QVERIFY(selectPath(backend, existing));
            QTRY_VERIFY(backend.sourceReady());
            QCOMPARE(backend.values().at(Adjustments::Exposure).toInt(), -20);
            QCOMPARE(backend.cropRect(), QRectF(0, 0, 1, 1));
            // Copied, with the preset.
            QVERIFY(backend.importCopies({QUrl::fromLocalFile(copied)}, dir.filePath("copies"), "", "Bright"));
            QTRY_VERIFY(!backend.busy() && backend.photoModel()->rowCount() == 4);
            const auto copies = QDir(dir.filePath("copies")).entryList(QDir::Files);
            QCOMPARE(copies.size(), 1);
            copyPath = QDir(dir.filePath("copies")).filePath(copies.first());
            const QString problem = checkPresetApplied(backend, copyPath);
            QVERIFY2(problem.isEmpty(), qPrintable(problem));
            // Without a preset, an import is as it was.
            const QString plain = photo("in", "plain.png", QSize(200, 200), Qt::yellow);
            QVERIFY(backend.importPhotos({QUrl::fromLocalFile(plain)}));
            QTRY_VERIFY(!backend.busy() && backend.photoModel()->rowCount() == 5);
            QVERIFY(selectPath(backend, plain));
            QTRY_VERIFY(backend.sourceReady());
            QCOMPARE(backend.values().at(Adjustments::Exposure).toInt(), 0);
            QVERIFY(!backend.canUndo());
            QTRY_VERIFY(!backend.catalogSaving());
        }
        // Saved with the photos.
        Backend reopened;
        reopened.openCatalog(catalog, {});
        QTRY_VERIFY(!reopened.busy() && reopened.photoModel()->rowCount() == 5);
        for (const QString &path : {first, second, copyPath}) {
            const QString problem = checkPresetApplied(reopened, path);
            QVERIFY2(problem.isEmpty(), qPrintable(problem));
        }
    }

    // Issue #235: metadata presets in one per-user JSON file, each holding only the fields it sets, a
    // field set empty on purpose kept apart from one it doesn't set.
    void metadataPresetsAreStoredPerUserAndRefuseMalformedFiles() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray previous = qgetenv("XDG_CONFIG_HOME");
        const bool hadPrevious = qEnvironmentVariableIsSet("XDG_CONFIG_HOME");
        const auto restore = qScopeGuard([&] {
            hadPrevious ? qputenv("XDG_CONFIG_HOME", previous) : qunsetenv("XDG_CONFIG_HOME");
        });
        qputenv("XDG_CONFIG_HOME", dir.path().toUtf8());
        const QString path = dir.filePath("photolab/metadata-presets.json");
        QCOMPARE(metadataPresetsPath(), path);
        QVERIFY(loadMetadataPresets(path).presets.isEmpty() && loadMetadataPresets(path).error.isEmpty());

        // A name, at least one field, and only fields a preset holds: never the capture-time override.
        QVERIFY(!makeMetadataPreset("  ", {{"city", "Aarhus"}}));
        QVERIFY(!makeMetadataPreset("Agency", {}));
        QVERIFY(!makeMetadataPreset("Agency", {{"captureOverride", "2024-06-15 14:30"}}));
        QVERIFY(!makeMetadataPreset("Agency", {{"keywords", "Sea"}}));
        QVERIFY(!makeMetadataPreset("Agency", {{"city", "Aarhus"}, {"lens", "50 mm"}}));
        QCOMPARE(metadataPresetFields().size(), qsizetype(4 + iptc::FieldCount));
        // Values are cleaned as the Info tab cleans them; an empty one is kept, to clear that field.
        const auto agency = makeMetadataPreset(" Agency ", {{"creator", " Ada "}, {"credit", "Agency\nwire"},
                                                            {"usageTerms", "Editorial\r\nonly "}, {"city", ""}});
        QVERIFY(agency);
        QCOMPARE(agency->name, QString("Agency"));
        QCOMPARE(agency->fields, (QMap<QString, QString>{{"city", ""}, {"creator", "Ada"}, {"credit", "Agency wire"},
                                                         {"usageTerms", "Editorial\nonly"}}));
        const auto studio = makeMetadataPreset("Studio", {{"headline", "News"}});
        QVERIFY(studio);
        QVERIFY(!saveMetadataPresets(path, {*agency, *agency}).isEmpty());
        auto renamed = *agency;
        renamed.name = "AGENCY";
        QVERIFY(!saveMetadataPresets(path, {*agency, renamed}).isEmpty());
        QVERIFY(saveMetadataPresets(path, {*agency, *studio}).isEmpty());
        const auto loaded = loadMetadataPresets(path);
        QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
        QCOMPARE(loaded.presets.size(), 2);
        QCOMPARE(loaded.presets[0].name, QString("Agency"));
        QCOMPARE(loaded.presets[0].fields, agency->fields);
        QCOMPARE(loaded.presets[1].fields, studio->fields);
        QCOMPARE(findMetadataPreset(loaded.presets, "agency")->name, QString("Agency"));
        QVERIFY(!findMetadataPreset(loaded.presets, "Other"));
        // The file: {"version": 1, "presets": [{"name", "fields": {key: value}}]}, an empty value for a
        // field cleared on purpose, and no key for one left alone. Saving what was read writes the same bytes.
        QFile stored(path);
        QVERIFY(stored.open(QIODevice::ReadOnly));
        const QByteArray bytes = stored.readAll();
        stored.close();
        const auto root = QJsonDocument::fromJson(bytes).object();
        QCOMPARE(root["version"].toInt(), 1);
        const auto fields = root["presets"].toArray()[0].toObject()["fields"].toObject();
        QCOMPARE(fields.keys(), (QStringList{"city", "creator", "credit", "usageTerms"}));
        QVERIFY(fields["city"].isString() && fields["city"].toString().isEmpty());
        QVERIFY(!fields.contains("state"));
        QVERIFY(saveMetadataPresets(path, loaded.presets).isEmpty());
        QVERIFY(stored.open(QIODevice::ReadOnly));
        QCOMPARE(stored.readAll(), bytes);
        stored.close();
        // Applying sets only the preset's fields, an empty one by clearing it, and makes each IPTC field it
        // sets the catalog's own.
        PhotoMetadata metadata;
        metadata.title = "Kept";
        metadata.iptc[iptc::City] = "Aarhus";
        metadata.iptc[iptc::State] = "Jutland";
        metadata.iptcUnread = iptc::allFields;
        QVERIFY(applyMetadataPreset(metadata, *agency));
        QCOMPARE(metadata.title, QString("Kept"));
        QCOMPARE(metadata.creator, QString("Ada"));
        QCOMPARE(metadata.iptc[iptc::City], QString());
        QCOMPARE(metadata.iptc[iptc::State], QString("Jutland"));
        QCOMPARE(metadata.iptc[iptc::Credit], QString("Agency wire"));
        QCOMPARE(metadata.iptcUnread, iptc::allFields & ~(iptc::bit(iptc::City) | iptc::bit(iptc::Credit) |
                                                          iptc::bit(iptc::UsageTerms)));
        QVERIFY(!applyMetadataPreset(metadata, *agency));

        // Each malformed store is refused whole.
        const QString good = R"({"name":"Good","fields":{"city":"Aarhus"}})";
        const QStringList broken{
            "not json",
            R"({"version":2,"presets":[]})",
            R"({"version":1,"presets":{}})",
            QString(R"({"version":1,"presets":[%1,{"name":"GOOD","fields":{"city":""}}]})").arg(good),
            R"({"version":1,"presets":[{"name":"Bad","fields":{}}]})",
            R"({"version":1,"presets":[{"name":"Bad","fields":{"lens":"50 mm"}}]})",
            R"({"version":1,"presets":[{"name":"Bad","fields":{"captureOverride":"2024-06-15T14:30:00"}}]})",
            R"({"version":1,"presets":[{"name":"Bad","fields":{"city":5}}]})",
            R"({"version":1,"presets":[{"name":"Bad","fields":{"city":" padded "}}]})",
            R"({"version":1,"presets":[{"name":"Bad","fields":{"city":"two\nlines"}}]})",
            R"({"version":1,"presets":[{"name":"Tab\there","fields":{"city":"Aarhus"}}]})",
            R"({"version":1,"presets":[{"name":"Bad"}]})",
            QString(R"({"version":1,"presets":[%1]})").arg(good) + QString(1024 * 1024, ' '),
        };
        for (const QString &contents : broken) {
            QVERIFY(write(path, contents.toUtf8()));
            const auto refused = loadMetadataPresets(path);
            QVERIFY2(!refused.error.isEmpty() && refused.presets.isEmpty(), qPrintable(contents.left(200)));
        }
        QVERIFY(write(path, QString(R"({"version":1,"presets":[%1]})").arg(good).toUtf8()));
        QCOMPARE(loadMetadataPresets(path).presets.size(), 1);

        // Through the backend: saved, replaced by name ignoring case, and deleted.
        {
            Backend backend;
            QVERIFY(backend.metadataPresetsReadable());
            QCOMPARE(backend.metadataPresets().size(), 1);
            QSignalSpy changed(&backend, &Backend::metadataPresetsChanged);
            QCOMPARE(backend.saveMetadataPreset("Studio", {{"headline", "News"}, {"state", ""}}), QString("saved"));
            QCOMPARE(changed.size(), 1);
            QCOMPARE(backend.saveMetadataPreset("  ", {{"headline", "News"}}), QString("invalidName"));
            QCOMPARE(backend.saveMetadataPreset("Empty", {}), QString("invalid"));
            QCOMPARE(backend.saveMetadataPreset("Number", {{"city", 5}}), QString("invalid"));
            QCOMPARE(backend.saveMetadataPreset("Override", {{"captureOverride", "2024-06-15 14:30"}}), QString("invalid"));
            QCOMPARE(backend.saveMetadataPreset("good", {{"country", "Denmark"}}), QString("saved"));
            const auto presets = backend.metadataPresets();
            QCOMPARE(presets.size(), 2);
            QCOMPARE(presets[0].toMap().value("name").toString(), QString("good"));
            QCOMPARE(presets[0].toMap().value("fields").toMap(), (QVariantMap{{"country", "Denmark"}}));
            QCOMPARE(presets[1].toMap().value("fields").toMap(), (QVariantMap{{"headline", "News"}, {"state", ""}}));
            QCOMPARE(backend.metadataPresetFieldKeys(), metadataPresetFields());
            QCOMPARE(backend.deleteMetadataPreset("STUDIO"), QString("deleted"));
            QCOMPARE(backend.deleteMetadataPreset("Studio"), QString("missing"));
            QCOMPARE(loadMetadataPresets(path).presets.size(), 1);
        }

        // A store that can't be read is never written over.
        const QByteArray damaged = R"({"version":9,"presets":[]})";
        QVERIFY(write(path, damaged));
        Backend backend;
        QVERIFY(!backend.metadataPresetsReadable());
        QCOMPARE(backend.saveMetadataPreset("New", {{"city", "Aarhus"}}), QString("unreadable"));
        QCOMPARE(backend.deleteMetadataPreset("Good"), QString("unreadable"));
        QCOMPARE(backend.applyMetadataPreset("Good", {"anything"}), -1);
        QFile kept(path);
        QVERIFY(kept.open(QIODevice::ReadOnly));
        QCOMPARE(kept.readAll(), damaged);
    }

    // Issue #235: a metadata preset applied to marked photos, on a reference import, and on a copy import
    // sets only its fields, over a sidecar's, and the result is saved.
    void appliesAMetadataPresetToMarkedPhotosAndOnImport() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray previous = qgetenv("XDG_CONFIG_HOME");
        const bool hadPrevious = qEnvironmentVariableIsSet("XDG_CONFIG_HOME");
        const auto restore = qScopeGuard([&] {
            hadPrevious ? qputenv("XDG_CONFIG_HOME", previous) : qunsetenv("XDG_CONFIG_HOME");
        });
        qputenv("XDG_CONFIG_HOME", dir.filePath("config").toUtf8());
        const auto preset = makeMetadataPreset(
            "Agency", {{"city", "Copenhagen"}, {"credit", ""}, {"headline", "News"}, {"contactEmail", "desk@example.com"}});
        QVERIFY(preset);
        QVERIFY(saveMetadataPresets(metadataPresetsPath(), {*preset}).isEmpty());

        const auto photo = [&](const QString &folder, const QString &name, QColor color) {
            QDir().mkpath(dir.filePath(folder));
            QImage image(40, 30, QImage::Format_RGB32);
            image.fill(color);
            const QString path = dir.filePath(folder + "/" + name);
            return image.save(path) ? path : QString();
        };
        const QString a = photo("in", "a.png", Qt::red);
        const QString b = photo("in", "b.png", Qt::green);
        const QString read = photo("in", "read.png", Qt::blue);
        const QString plain = photo("in", "plain.png", Qt::yellow);
        const QString copied = photo("in", "copied.png", Qt::cyan);
        QVERIFY(!a.isEmpty() && !b.isEmpty() && !read.isEmpty() && !plain.isEmpty() && !copied.isEmpty());
        // Sidecars another app wrote, through Exiv2.
        const QList<MetadataValue> sidecar{{"Xmp.dc.title", "lang=x-default From sidecar"},
                                           {"Xmp.photoshop.City", "Aarhus"},
                                           {"Xmp.photoshop.State", "Jutland"},
                                           {"Xmp.photoshop.Credit", "Bo"}};
        QCOMPARE(writeSidecar(dir.filePath("in/read.xmp"), sidecar), QString());
        QCOMPARE(writeSidecar(dir.filePath("in/copied.xmp"), sidecar), QString());
        QVERIFY(QDir().mkpath(dir.filePath("copies")));
        const QString catalog = dir.filePath("catalog.sqlite3");
        const auto shown = [](Backend &backend, const QString &path) {
            const int row = backend.photoModel()->rowForPath(path);
            if (row < 0)
                return QVariantMap{{"missing", true}};
            backend.select(row);
            return backend.metadata();
        };
        // What the preset gives, over the other fields a photo had.
        const auto checkPreset = [](const QVariantMap &metadata, const QVariantMap &others) {
            QVariantMap expected{{"city", "Copenhagen"}, {"credit", ""}, {"headline", "News"},
                                 {"contactEmail", "desk@example.com"}};
            expected.insert(others);
            for (auto it = expected.cbegin(); it != expected.cend(); ++it) {
                if (metadata.value(it.key()).toString() != it.value().toString())
                    return QString("%1 is \"%2\"").arg(it.key(), metadata.value(it.key()).toString());
            }
            for (const auto &key : metadataPresetFields()) {
                if (!expected.contains(key) && !metadata.value(key).toString().isEmpty())
                    return QString("%1 was set").arg(key);
            }
            return QString();
        };
        const QVariantMap aOthers{{"title", "A title"}, {"state", "Funen"}};
        const QVariantMap bOthers{{"country", "Denmark"}};
        const QVariantMap readOthers{{"title", "From sidecar"}, {"state", "Jutland"}};
        QString copyPath;
        {
            Backend backend;
            backend.openCatalog(catalog, FilesFixture::urls({a, b}));
            QTRY_VERIFY(backend.photos().size() == 2 && backend.sourceReady() && !backend.busy());
            const QString keyA = FilesFixture::key(backend, a), keyB = FilesFixture::key(backend, b);
            QCOMPARE(backend.setMetadataField("title", "A title", keyA), QString());
            QCOMPARE(backend.setMetadataField("city", "Odense", keyA), QString());
            QCOMPARE(backend.setMetadataField("state", "Funen", keyA), QString());
            QCOMPARE(backend.setMetadataField("credit", "Ann", keyA), QString());
            QCOMPARE(backend.setMetadataField("country", "Denmark", keyB), QString());

            // The marked photos: only the preset's fields change, an empty one by clearing it.
            QCOMPARE(backend.applyMetadataPreset("Missing", {keyA, keyB}), -1);
            QCOMPARE(backend.applyMetadataPreset("agency", {keyA, keyB, "unknown"}), 2);
            QCOMPARE(checkPreset(shown(backend, a), aOthers), QString());
            QCOMPARE(checkPreset(shown(backend, b), bOthers), QString());
            // Metadata edits aren't in the undo history, and a preset's aren't either.
            QVERIFY(!backend.canUndo());
            QCOMPARE(backend.applyMetadataPreset("Agency", {keyA, keyB}), 0);

            // A preset that isn't there refuses the import.
            QVERIFY(!backend.importPhotos(FilesFixture::urls({read, plain}), {}, "Missing"));
            QTest::qWait(50);
            QCOMPARE(backend.photoModel()->rowCount(), 2);
            // Referenced in place: over the sidecar's fields, which it leaves as they were.
            const auto sidecarBefore = folderSnapshot(dir.filePath("in"));
            QVERIFY(backend.importPhotos(FilesFixture::urls({read, plain}), {}, "agency"));
            QTRY_VERIFY(!backend.busy() && backend.photoModel()->rowCount() == 4);
            QCOMPARE(checkPreset(shown(backend, read), readOthers), QString());
            QCOMPARE(checkPreset(shown(backend, plain), {}), QString());
            QCOMPARE(folderSnapshot(dir.filePath("in")), sidecarBefore);
            // Copied, with the preset over the source's sidecar.
            QVERIFY(backend.importCopies(FilesFixture::urls({copied}), dir.filePath("copies"), "", "", "Agency"));
            QTRY_VERIFY(!backend.busy() && backend.photoModel()->rowCount() == 5);
            copyPath = QDir(dir.filePath("copies")).filePath("copied.png");
            QCOMPARE(checkPreset(shown(backend, copyPath), readOthers), QString());
            QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog());
            QVERIFY2(backend.catalogSaveError().isEmpty(), qPrintable(backend.catalogSaveError()));
        }
        // Saved with the photos.
        Backend reopened;
        reopened.openCatalog(catalog, {});
        QTRY_VERIFY(!reopened.busy() && reopened.photoModel()->rowCount() == 5);
        QCOMPARE(checkPreset(shown(reopened, a), aOthers), QString());
        QCOMPARE(checkPreset(shown(reopened, b), bOthers), QString());
        QCOMPARE(checkPreset(shown(reopened, read), readOthers), QString());
        QCOMPARE(checkPreset(shown(reopened, plain), {}), QString());
        QCOMPARE(checkPreset(shown(reopened, copyPath), readOthers), QString());
        QTRY_VERIFY(!reopened.catalogSaving());
    }

    void exportPresetsAreStoredPerUserAndProtectTheFile() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray previous = qgetenv("XDG_CONFIG_HOME");
        const bool hadPrevious = qEnvironmentVariableIsSet("XDG_CONFIG_HOME");
        const auto restore = qScopeGuard([&] {
            hadPrevious ? qputenv("XDG_CONFIG_HOME", previous) : qunsetenv("XDG_CONFIG_HOME");
        });
        qputenv("XDG_CONFIG_HOME", dir.path().toUtf8());
        const QString path = dir.filePath("photolab/export-presets.json");
        QCOMPARE(exportPresetsPath(), path);

        // No file: no presets and no error.
        QVERIFY(loadExportPresets(path).presets.isEmpty() && loadExportPresets(path).error.isEmpty());
        QVERIFY(isValidPresetName(" Web ") && !isValidPresetName("  ") && !isValidPresetName(QString(65, 'x')));
        QVERIFY(isValidPresetName(QString(64, 'x')) && !isValidPresetName("Tab\there"));
        // An emoji is a surrogate pair, which is fine; a lone surrogate, a line separator, or a
        // bidirectional override isn't.
        QVERIFY(isValidPresetName(QString::fromUtf8("Web \xF0\x9F\x93\xB7")));
        QVERIFY(!isValidPresetName(QString("a") + QChar(0xd83d) + "b"));
        QVERIFY(!isValidPresetName(QString("a") + QChar(0x2028) + "b"));
        QVERIFY(!isValidPresetName(QChar(0x202e) + QString("bew")));
        ExportOptions bad;
        bad.quality = 0;
        QVERIFY(!saveExportPresets(path, {{"Web", bad}}).isEmpty());
        QVERIFY(!saveExportPresets(path, {{"Web", {}}, {"WEB", {}}}).isEmpty());
        QVERIFY(!QFileInfo::exists(path));

        Backend backend;
        QSignalSpy changed(&backend, &Backend::exportPresetsChanged);
        QVERIFY(backend.exportPresets().isEmpty());
        QCOMPARE(backend.saveExportPreset(" Web ", false, true, 70, 1200), QString("saved"));
        QCOMPARE(backend.saveExportPreset("Print", true, false, 100, 0), QString("saved"));
        QCOMPARE(changed.size(), 2);
        // The location implies the metadata; names are trimmed.
        auto presets = backend.exportPresets();
        QCOMPARE(presets.size(), 2);
        QCOMPARE(presets[0].toMap(), (QVariantMap{{"name", "Web"}, {"includeMetadata", true},
                                                  {"includeLocation", true}, {"quality", 70}, {"longEdge", 1200},
                                                  {"nameTemplate", "{name}-edited"}, {"sharpening", 0},
                                                  {"watermark", QVariantMap{{"text", ""}, {"position", 0},
                                                                            {"size", 4}, {"opacity", 60}}},
                                                  {"colorProfile", 0}}));
        // The color profile round-trips, and one out of range is refused.
        QCOMPARE(backend.saveExportPreset("Print lab", true, false, 95, 0, "{name}", 0, {}, 2), QString("saved"));
        QCOMPARE(backend.exportPresets().last().toMap().value("colorProfile").toInt(), 2);
        QCOMPARE(findExportPreset(loadExportPresets(path).presets, "Print lab")->options.colorProfile, 2);
        QCOMPARE(backend.saveExportPreset("Bad", true, false, 95, 0, "{name}", 0, {}, 3), QString("invalid"));
        QCOMPARE(backend.saveExportPreset("Bad", true, false, 95, 0, "{name}", 0, {}, -1), QString("invalid"));
        QCOMPARE(backend.deleteExportPreset("Print lab"), QString("deleted"));
        // The watermark round-trips with its text trimmed, missing values take the defaults, and an
        // invalid one is refused.
        QCOMPARE(backend.saveExportPreset("Signed", true, false, 95, 0, "{name}", 0,
                                          {{"text", "  © Ann  "}, {"position", 3}, {"size", 9}}),
                 QString("saved"));
        QCOMPARE(backend.exportPresets().last().toMap().value("watermark").toMap(),
                 (QVariantMap{{"text", "© Ann"}, {"position", 3}, {"size", 9}, {"opacity", 60}}));
        for (const QVariantMap &bad : {QVariantMap{{"text", "a\nb"}}, QVariantMap{{"text", QString(101, 'x')}},
                                       QVariantMap{{"text", "A"}, {"position", 5}},
                                       QVariantMap{{"text", "A"}, {"size", 21}},
                                       QVariantMap{{"text", "A"}, {"size", 0}},
                                       QVariantMap{{"text", "A"}, {"opacity", 9}},
                                       QVariantMap{{"text", "A"}, {"opacity", 101}}})
            QCOMPARE(backend.saveExportPreset("Bad", true, false, 95, 0, "{name}", 0, bad), QString("invalid"));
        // A value that isn't a whole number is refused, not taken as the default.
        for (const QVariantMap &bad : {QVariantMap{{"text", "A"}, {"position", "abc"}},
                                       QVariantMap{{"text", "A"}, {"position", 1.5}},
                                       QVariantMap{{"text", "A"}, {"size", QVariantList{}}}})
            QCOMPARE(backend.saveExportPreset("Bad", true, false, 95, 0, "{name}", 0, bad), QString("invalid"));
        QCOMPARE(backend.saveExportPreset("Bad", true, false, 95, 0, "{name}", 0, {{"text", "A"}, {"position", "2"}}),
                 QString("saved"));
        QCOMPARE(backend.deleteExportPreset("Bad"), QString("deleted"));
        QCOMPARE(findExportPreset(loadExportPresets(path).presets, "Signed")->options.watermark,
                 (Watermark{"© Ann", Watermark::TopLeft, 9, 60}));
        QCOMPARE(backend.deleteExportPreset("Signed"), QString("deleted"));
        QCOMPARE(backend.saveExportPreset("Crisp", true, false, 95, 2048, "{name}", 2), QString("saved"));
        QCOMPARE(backend.exportPresets().last().toMap().value("sharpening").toInt(), 2);
        QCOMPARE(backend.saveExportPreset("Bad", true, false, 95, 0, "{name}", 4), QString("invalid"));
        QCOMPARE(backend.saveExportPreset("Bad", true, false, 95, 0, "{name}", -1), QString("invalid"));
        QCOMPARE(backend.deleteExportPreset("Crisp"), QString("deleted"));
        QCOMPARE(backend.saveExportPreset("Dated", true, false, 95, 0, "{date}-{name}"), QString("saved"));
        QCOMPARE(backend.exportPresets().last().toMap().value("nameTemplate").toString(), QString("{date}-{name}"));
        QCOMPARE(backend.saveExportPreset("Bad", true, false, 95, 0, "{nam}"), QString("invalid"));
        QCOMPARE(backend.deleteExportPreset("Dated"), QString("deleted"));
        // Saving under a name in another case replaces it in place, with the new spelling.
        QCOMPARE(backend.saveExportPreset("WEB", true, false, 50, 0), QString("saved"));
        presets = backend.exportPresets();
        QCOMPARE(presets.size(), 2);
        QCOMPARE(presets[0].toMap().value("name").toString(), QString("WEB"));
        QCOMPARE(presets[0].toMap().value("quality").toInt(), 50);
        const auto loaded = loadExportPresets(path);
        QVERIFY(loaded.error.isEmpty());
        QCOMPARE(loaded.presets.size(), 2);
        QCOMPARE(findExportPreset(loaded.presets, "print")->options.quality, 100);
        QCOMPARE(backend.exportPresetIndex("print"), 1);
        QCOMPARE(backend.exportPresetIndex("web"), 0);
        QCOMPARE(backend.exportPresetIndex("Prints"), -1);
        QVERIFY(backend.exportPresetsReadable());
        QVERIFY(!findExportPreset(loaded.presets, "Prints"));

        QCOMPARE(backend.saveExportPreset("", true, false, 95, 0), QString("invalidName"));
        QCOMPARE(backend.saveExportPreset("Odd", true, false, 101, 0), QString("invalid"));
        QCOMPARE(backend.saveExportPreset("Odd", true, false, 95, 65536), QString("invalid"));
        QCOMPARE(backend.deleteExportPreset("print"), QString("deleted"));
        QCOMPARE(backend.deleteExportPreset("Print"), QString("missing"));
        QCOMPARE(backend.exportPresets().size(), 1);

        // Another program's change shows after a reload, and an unchanged file emits nothing.
        const int before = changed.size();
        backend.reloadExportPresets();
        QCOMPARE(changed.size(), before);
        QCOMPARE(saveExportPresets(path, {{"Archive", {}}}), QString());
        backend.reloadExportPresets();
        QCOMPARE(changed.size(), before + 1);
        QCOMPARE(backend.exportPresets().first().toMap().value("name").toString(), QString("Archive"));
        {
            QFile file(path);
            QVERIFY(file.open(QIODevice::ReadOnly));
            const auto saved = QJsonDocument::fromJson(file.readAll()).object();
            QCOMPARE(saved.value("version").toInt(), 5);
            QCOMPARE(saved.value("presets").toArray().first().toObject().value("nameTemplate").toString(),
                     QString("{name}-edited"));
            const auto first = saved.value("presets").toArray().first().toObject();
            QCOMPARE(first.value("sharpening").toInt(), 0);
            QCOMPARE(first.value("watermarkText").toString(), QString());
            QCOMPARE(first.value("watermarkPosition").toInt(), 0);
            QCOMPARE(first.value("watermarkSize").toInt(), 4);
            QCOMPARE(first.value("watermarkOpacity").toInt(), 60);
            QCOMPARE(first.value("colorProfile").toInt(), 0);
        }
        // A version 4 file, from before the color profile, reads as sRGB.
        QVERIFY(write(path, R"({"version":4,"presets":[{"name":"Four","includeMetadata":true,"includeLocation":false,"quality":80,"longEdge":0,"nameTemplate":"{name}","sharpening":1,"watermarkText":"A","watermarkPosition":2,"watermarkSize":5,"watermarkOpacity":70}]})"));
        QVERIFY(loadExportPresets(path).error.isEmpty());
        QCOMPARE(loadExportPresets(path).presets.first().options.watermark, (Watermark{"A", 2, 5, 70}));
        QCOMPARE(loadExportPresets(path).presets.first().options.colorProfile, 0);
        // A version 3 file, from before the watermark, reads without one.
        QVERIFY(write(path, R"({"version":3,"presets":[{"name":"Three","includeMetadata":true,"includeLocation":false,"quality":80,"longEdge":0,"nameTemplate":"{name}","sharpening":2}]})"));
        QVERIFY(loadExportPresets(path).error.isEmpty());
        QCOMPARE(loadExportPresets(path).presets.first().options.sharpening, 2);
        QCOMPARE(loadExportPresets(path).presets.first().options.watermark, Watermark{});
        // A version 2 file, from before sharpening, reads with it off.
        QVERIFY(write(path, R"({"version":2,"presets":[{"name":"Two","includeMetadata":true,"includeLocation":false,"quality":80,"longEdge":0,"nameTemplate":"{name}"}]})"));
        QVERIFY(loadExportPresets(path).error.isEmpty());
        QCOMPARE(loadExportPresets(path).presets.first().options.sharpening, 0);
        // A version 1 file, from before templates, reads with the default template.
        QVERIFY(write(path, R"({"version":1,"presets":[{"name":"Old","includeMetadata":true,"includeLocation":false,"quality":80,"longEdge":0}]})"));
        const auto old = loadExportPresets(path);
        QVERIFY(old.error.isEmpty());
        QCOMPARE(old.presets.first().options.nameTemplate, defaultNameTemplate);
        QCOMPARE(old.presets.first().options.quality, 80);

        // A file Photo Lab can't read shows no presets and is never written over.
        for (const QByteArray &damaged :
             {QByteArray("{not json"), QByteArray(R"({"version":6,"presets":[]})"),
              QByteArray(R"({"version":5,"presets":[{"name":"A","includeMetadata":true,"includeLocation":false,"quality":95,"longEdge":0,"nameTemplate":"{name}","sharpening":0,"watermarkText":"","watermarkPosition":0,"watermarkSize":4,"watermarkOpacity":60}]})"),
              QByteArray(R"({"version":5,"presets":[{"name":"A","includeMetadata":true,"includeLocation":false,"quality":95,"longEdge":0,"nameTemplate":"{name}","sharpening":0,"watermarkText":"","watermarkPosition":0,"watermarkSize":4,"watermarkOpacity":60,"colorProfile":3}]})"),
              QByteArray(R"({"version":5,"presets":[{"name":"A","includeMetadata":true,"includeLocation":false,"quality":95,"longEdge":0,"nameTemplate":"{name}","sharpening":0,"watermarkText":"","watermarkPosition":0,"watermarkSize":4,"watermarkOpacity":60,"colorProfile":1.5}]})"),
              QByteArray(R"({"version":5,"presets":[{"name":"A","includeMetadata":true,"includeLocation":false,"quality":95,"longEdge":0,"nameTemplate":"{name}","sharpening":0,"watermarkText":"","watermarkPosition":0,"watermarkSize":4,"watermarkOpacity":60,"colorProfile":"1"}]})"),
              QByteArray(R"({"version":4,"presets":[{"name":"A","includeMetadata":true,"includeLocation":false,"quality":95,"longEdge":0,"nameTemplate":"{name}","sharpening":0,"watermarkPosition":0,"watermarkSize":4,"watermarkOpacity":60}]})"),
              QByteArray(R"({"version":4,"presets":[{"name":"A","includeMetadata":true,"includeLocation":false,"quality":95,"longEdge":0,"nameTemplate":"{name}","sharpening":0,"watermarkText":"A","watermarkPosition":5,"watermarkSize":4,"watermarkOpacity":60}]})"),
              QByteArray(R"({"version":4,"presets":[{"name":"A","includeMetadata":true,"includeLocation":false,"quality":95,"longEdge":0,"nameTemplate":"{name}","sharpening":0,"watermarkText":"A","watermarkPosition":0,"watermarkSize":21,"watermarkOpacity":60}]})"),
              QByteArray(R"({"version":4,"presets":[{"name":"A","includeMetadata":true,"includeLocation":false,"quality":95,"longEdge":0,"nameTemplate":"{name}","sharpening":0,"watermarkText":"A","watermarkPosition":0,"watermarkSize":4,"watermarkOpacity":9}]})"),
              QByteArray(R"({"version":4,"presets":[{"name":"A","includeMetadata":true,"includeLocation":false,"quality":95,"longEdge":0,"nameTemplate":"{name}","sharpening":0,"watermarkText":"A","watermarkPosition":0,"watermarkSize":4.5,"watermarkOpacity":60}]})"),
              QByteArray(R"({"version":4,"presets":[{"name":"A","includeMetadata":true,"includeLocation":false,"quality":95,"longEdge":0,"nameTemplate":"{name}","sharpening":0,"watermarkText":7,"watermarkPosition":0,"watermarkSize":4,"watermarkOpacity":60}]})"),
              QByteArray(R"({"version":4,"presets":[{"name":"A","includeMetadata":true,"includeLocation":false,"quality":95,"longEdge":0,"nameTemplate":"{name}","sharpening":0,"watermarkText":"a\nb","watermarkPosition":0,"watermarkSize":4,"watermarkOpacity":60}]})"),
              QByteArray(R"({"version":3,"presets":[{"name":"A","includeMetadata":true,"includeLocation":false,"quality":95,"longEdge":0,"nameTemplate":"{name}"}]})"),
              QByteArray(R"({"version":3,"presets":[{"name":"A","includeMetadata":true,"includeLocation":false,"quality":95,"longEdge":0,"nameTemplate":"{name}","sharpening":4}]})"),
              QByteArray(R"({"version":3,"presets":[{"name":"A","includeMetadata":true,"includeLocation":false,"quality":95,"longEdge":0,"nameTemplate":"{name}","sharpening":1.5}]})"),
              QByteArray(R"({"version":2,"presets":[{"name":"A","includeMetadata":true,"includeLocation":false,"quality":95,"longEdge":0}]})"),
              QByteArray(R"({"version":2,"presets":[{"name":"A","includeMetadata":true,"includeLocation":false,"quality":95,"longEdge":0,"nameTemplate":"a/b"}]})"),
              QByteArray(R"({"version":1,"presets":[{"name":"A","includeMetadata":true,"includeLocation":false,"quality":101,"longEdge":0}]})"),
              QByteArray(R"({"version":1,"presets":[{"name":"A","includeMetadata":true,"includeLocation":false,"quality":95.5,"longEdge":0}]})"),
              QByteArray(R"({"version":1,"presets":[{"name":"A","includeMetadata":true,"includeLocation":false,"quality":95,"longEdge":0},{"name":"a","includeMetadata":true,"includeLocation":false,"quality":95,"longEdge":0}]})")}) {
            QVERIFY(write(path, damaged));
            QVERIFY2(!loadExportPresets(path).error.isEmpty(), damaged.constData());
            QCOMPARE(backend.saveExportPreset("New", true, false, 95, 0), QString("unreadable"));
            QCOMPARE(backend.deleteExportPreset("A"), QString("unreadable"));
            QVERIFY(backend.exportPresets().isEmpty());
            QVERIFY(!backend.exportPresetsReadable());
            QFile file(path);
            QVERIFY(file.open(QIODevice::ReadOnly));
            QCOMPARE(file.readAll(), damaged);
        }
    }

    void photoLibraryKeepsEditsSelectionAndGeneration() {
        PhotoLibrary library;
        QCOMPARE(library.count(), 0);
        QCOMPARE(library.selected(), -1);
        QVERIFY(library.selectedId().isEmpty());
        const int initial = library.generation();

        const auto make = [](const QString &path, const QString &id) {
            PhotoLibrary::Photo photo;
            photo.path = path;
            photo.id = id;
            photo.size = QSize(4, 3);
            return photo;
        };
        library.replace({make("/photos/a.jpg", "a"), make("/photos/b.jpg", "b")}, 1);
        QCOMPARE(library.generation(), initial + 1);
        QCOMPARE(library.count(), 2);
        QCOMPARE(library.selectedId(), QString("b"));
        QCOMPARE(library.model()->rowCount(), 2);
        QCOMPARE(library.rowForPath("/photos/b.jpg"), 1);
        QCOMPARE(library.libraryModel().rowCount(), 2);

        // photo() is a reference: history changes made through it stay in the library.
        auto &photo = library.photo(0);
        Adjustments edits;
        edits.values[Adjustments::Exposure] = 25;
        photo.history.append(edits);
        ++photo.step;
        photo.missing = true;
        QCOMPARE(&library.photo(0), &photo);
        QCOMPARE(library.photo(0).edits().values[Adjustments::Exposure], 25);
        QVERIFY(library.photo(0).missing);
        library.setSelected(0);
        QCOMPARE(library.selectedId(), QString("a"));
        QCOMPARE(&library.selectedPhoto(), &photo);

        // Appending and culling don't start a new generation.
        library.append({make("/photos/c.jpg", "c")});
        library.setCulling(2, {4, 1, 2});
        QCOMPARE(library.generation(), initial + 1);
        QCOMPARE(library.count(), 3);
        QCOMPARE(library.rowForPath("/photos/c.jpg"), 2);
        QCOMPARE(library.photo(2).culling.rating, 4);
        const auto index = library.model()->index(2);
        QCOMPARE(index.data(PhotoListModel::RatingRole).toInt(), 4);
        QCOMPARE(library.photo(0).edits().values[Adjustments::Exposure], 25);

        // A rebuilt model follows changed paths without a new generation.
        library.photo(2).path = "/photos/moved/c.jpg";
        library.rebuildModel();
        QCOMPARE(library.generation(), initial + 1);
        QCOMPARE(library.rowForPath("/photos/c.jpg"), -1);
        QCOMPARE(library.rowForPath("/photos/moved/c.jpg"), 2);
        QCOMPARE(library.model()->index(2).data(PhotoListModel::RatingRole).toInt(), 4);

        library.replace({}, -1);
        QCOMPARE(library.generation(), initial + 2);
        QCOMPARE(library.count(), 0);
        QCOMPARE(library.model()->rowCount(), 0);
        QVERIFY(library.selectedId().isEmpty());
    }

    void photoLibraryRemovesRowsWithOneModelRebuild() {
        // Removing photos from a large catalog rebuilds the photo model once, not once per photo (issue #244).
        PhotoLibrary library;
        QList<PhotoLibrary::Photo> photos;
        for (const QString id : {"a", "b", "c", "d", "e", "f"}) {
            PhotoLibrary::Photo photo;
            photo.path = "/photos/" + id + ".jpg";
            photo.id = id;
            photos.append(photo);
        }
        library.replace(photos, 4);
        const int generation = library.generation();
        QSignalSpy resets(library.model(), &QAbstractItemModel::modelReset);
        // Any order, repeats and rows outside the library ignored; the selection follows its photo.
        library.removeRows({3, 0, 3, -1, 9, 1});
        QCOMPARE(resets.size(), 1);
        QCOMPARE(library.generation(), generation + 1);
        QCOMPARE(library.count(), 3);
        QCOMPARE(library.photo(0).id, QString("c"));
        QCOMPARE(library.photo(2).id, QString("f"));
        QCOMPARE(library.selectedId(), QString("e"));
        QCOMPARE(library.selected(), 1);
        QCOMPARE(library.model()->rowCount(), 3);
        QCOMPARE(library.rowForPath("/photos/f.jpg"), 2);
        // Putting them back (an undo) is one rebuild too, each at its row, the selection following.
        library.insertAt({{0, photos[0]}, {1, photos[1]}, {3, photos[3]}});
        QCOMPARE(resets.size(), 2);
        QCOMPARE(library.generation(), generation + 2);
        const auto ids = [&] {
            QStringList result;
            for (int row = 0; row < library.count(); ++row)
                result.append(library.photo(row).id);
            return result;
        };
        QCOMPARE(ids(), (QStringList{"a", "b", "c", "d", "e", "f"}));
        QCOMPARE(library.selectedId(), QString("e"));
        QCOMPARE(library.rowForPath("/photos/d.jpg"), 3);
        // Rows that don't rise go in as each insertion in turn puts them; a row past the end appends.
        library.removeRows({0, 1});
        library.insertAt({{1, photos[0]}, {1, photos[1]}, {20, photos[0]}});
        QCOMPARE(ids(), (QStringList{"c", "b", "a", "d", "e", "f", "a"}));
        QCOMPARE(library.selectedId(), QString("e"));
        library.removeRows({1, 2, 6});
        // The selected photo removed clears the selection; nothing to remove changes nothing.
        library.removeRows({2});
        QCOMPARE(library.selected(), -1);
        QCOMPARE(ids(), (QStringList{"c", "d", "f"}));
        const int resetsBefore = int(resets.size());
        library.removeRows({5, -2});
        QCOMPARE(resets.size(), resetsBefore);
        QCOMPARE(library.generation(), generation + 6);
    }

    void catalogSessionSignalsBusyThenAvailability() {
        SessionFixture fixture;
        fixture.session.setBusy(true);
        QCOMPARE(fixture.events, QStringList({"busy", "availability"}));
        QVERIFY(fixture.session.busy());
        fixture.session.setBusy(false);
        QCOMPARE(fixture.events, QStringList({"busy", "availability", "busy", "availability"}));
    }

    void catalogSessionChainsExactlyOneFollowUpSave() {
        SessionFixture fixture;
        QVERIFY(fixture.open());
        QVERIFY(fixture.session.writable());
        fixture.session.enqueue(SessionFixture::photo("a"));
        fixture.session.queueSave();
        QVERIFY(fixture.session.saving());
        QVERIFY(!fixture.session.canRestore());
        // Two requests during the running save make one follow-up save.
        fixture.session.enqueue(SessionFixture::photo("b"));
        fixture.session.queueSave();
        fixture.session.enqueue(SessionFixture::photo("c"));
        fixture.session.queueSave();
        QTRY_VERIFY(!fixture.session.saving());
        QCOMPARE(fixture.events, QStringList({"availability", "changed saving", "availability", "changed saving",
                                              "changed", "availability"}));
        QVERIFY(fixture.session.saveError().isEmpty());
        QVERIFY(fixture.session.canRestore());
        QCOMPARE(fixture.savedIds(), QStringList({"a", "b", "c"}));
        QCOMPARE(fixture.albumReads, 0);
    }

    void catalogSessionKeepsFailedChangesUntilRetry() {
        SessionFixture fixture;
        QVERIFY(fixture.open());
        const QString aside = fixture.dir.filePath("aside.sqlite3");
        QVERIFY(QFile::rename(fixture.path(), aside));
        fixture.session.enqueue(SessionFixture::photo("a"));
        fixture.session.markAlbumsDirty();
        fixture.session.queueSave();
        QTRY_VERIFY(!fixture.session.saving());
        QVERIFY(!fixture.session.saveError().isEmpty());
        QCOMPARE(fixture.albumReads, 1);
        QVERIFY(!fixture.session.canRestore());
        // No save starts while the failure waits for a retry.
        fixture.events.clear();
        fixture.session.enqueue(SessionFixture::photo("b"));
        fixture.session.queueSave();
        QVERIFY(!fixture.session.saving());
        QVERIFY(fixture.events.isEmpty());

        QVERIFY(QFile::rename(aside, fixture.path()));
        fixture.session.retrySave();
        QVERIFY(fixture.session.saving());
        QVERIFY(fixture.session.saveError().isEmpty());
        QTRY_VERIFY(!fixture.session.saving());
        QVERIFY(fixture.session.saveError().isEmpty());
        QCOMPARE(fixture.savedIds(), QStringList({"a", "b"}));
        // The albums stayed dirty for the retry, which wrote them.
        QCOMPARE(fixture.albumReads, 2);
        fixture.session.queueSave();
        QTRY_VERIFY(!fixture.session.saving());
        QCOMPARE(fixture.albumReads, 2);
        QVERIFY(fixture.session.canRestore());
    }

    void catalogSessionNeverWritesACatalogThatFailedToLoad() {
        SessionFixture fixture;
        QVERIFY(write(fixture.path(), "not a database"));
        int loaded = 0;
        QObject::connect(&fixture.session, &CatalogSession::loaded, [&] { ++loaded; });
        QVERIFY(fixture.open());
        QCOMPARE(loaded, 0);
        QVERIFY(!fixture.session.loadError().isEmpty());
        QVERIFY(fixture.session.locked());
        QVERIFY(!fixture.session.writable());
        QVERIFY(fixture.session.canRestore());
        QVERIFY(!fixture.session.canBackup());
        fixture.session.enqueue(SessionFixture::photo("a"));
        fixture.session.markAlbumsDirty();
        fixture.session.queueSave();
        QVERIFY(!fixture.session.saving());
        QVERIFY(fixture.events.isEmpty());
        QCOMPARE(fixture.albumReads, 0);
        QFile file(fixture.path());
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), QByteArray("not a database"));
    }

    void catalogSessionTransfersWaitForTheGate() {
        SessionFixture fixture;
        QVERIFY(fixture.open());
        const QString backup = fixture.dir.filePath("backup.sqlite3");
        fixture.gate = false;
        QVERIFY(!fixture.session.canRestore());
        QVERIFY(!fixture.session.canBackup());
        fixture.session.createBackup(QUrl::fromLocalFile(backup));
        fixture.session.restoreBackup(QUrl::fromLocalFile(backup));
        QVERIFY(!fixture.session.transfer());
        QVERIFY(fixture.events.isEmpty());
        fixture.gate = true;
        QVERIFY(fixture.session.canBackup());
        fixture.session.setBusy(true);
        QVERIFY(!fixture.session.canRestore());
        fixture.session.setBusy(false);
        QVERIFY(!QFileInfo::exists(backup));
    }

    void catalogSessionBacksUpAndRestores() {
        SessionFixture fixture;
        QVERIFY(fixture.open());
        PhotoLibrary::Photo photo;
        photo.path = fixture.dir.filePath("photo.sqlite3");
        QVERIFY(write(photo.path, "photo"));
        fixture.library.replace({photo}, -1);
        fixture.session.createBackup(QUrl::fromLocalFile(photo.path));
        QCOMPARE(fixture.events, QStringList({"status 3"}));
        QCOMPARE(QFile(photo.path).size(), 5);

        // The wrong suffix is refused without starting a transfer.
        fixture.events.clear();
        const QString wrong = fixture.dir.filePath("backup.txt");
        fixture.session.createBackup(QUrl::fromLocalFile(wrong));
        QCOMPARE(fixture.events, QStringList({"changed"}));
        QVERIFY(!fixture.session.transferError().isEmpty());
        QVERIFY(!fixture.session.transfer());
        QVERIFY(!QFileInfo::exists(wrong));

        fixture.session.enqueue(SessionFixture::photo("a"));
        fixture.session.queueSave();
        QTRY_VERIFY(fixture.session.canBackup());
        fixture.events.clear();
        const QString backup = fixture.dir.filePath("backup.sqlite3");
        fixture.session.createBackup(QUrl::fromLocalFile(backup));
        QVERIFY(fixture.session.transfer());
        QVERIFY(fixture.session.transferError().isEmpty());
        QTRY_VERIFY(!fixture.session.transfer());
        QCOMPARE(fixture.events, QStringList({"busy", "availability", "changed", "busy", "availability", "changed",
                                              "status 7", "transferFinished"}));
        QVERIFY(QFileInfo::exists(backup));

        fixture.session.enqueue(SessionFixture::photo("b"));
        fixture.session.queueSave();
        QTRY_VERIFY(fixture.session.canRestore());
        QCOMPARE(fixture.savedIds(), QStringList({"a", "b"}));
        fixture.events.clear();
        fixture.session.restoreBackup(QUrl::fromLocalFile(backup));
        QTRY_VERIFY(!fixture.session.transfer());
        QCOMPARE(fixture.events, QStringList({"busy", "availability", "changed", "restored", "catalogRestored",
                                              "busy", "availability", "changed", "status 8", "transferFinished"}));
        QCOMPARE(fixture.restoredIds, QStringList({"a"}));
        QCOMPARE(fixture.savedIds(), QStringList({"a"}));
    }

    void thumbnailCacheCountsDemandAndOffersOnce() {
        PhotoLibrary library;
        PhotoLibrary::Photo a, b;
        a.path = "/photos/a.jpg";
        b.path = "/photos/b.jpg";
        library.replace({a, b}, -1);
        bool canStart = false; // Keeps workers out of this test.
        ThumbnailCache cache(library, [] { return QString(); }, [&] { return canStart; }, 1024);
        QSignalSpy changes(&cache, &ThumbnailCache::thumbnailChanged);
        QImage preview(400, 300, QImage::Format_RGB32);
        preview.fill(Qt::red);

        // Paths outside the library and undemanded paths are ignored.
        cache.request("/photos/unknown.jpg");
        QVERIFY(!cache.demanded("/photos/unknown.jpg"));
        cache.offer(a.path, preview);
        QVERIFY(!cache.contains(a.path));
        QCOMPARE(changes.size(), 0);

        cache.request(a.path);
        cache.request(a.path);
        cache.release(a.path);
        QVERIFY(cache.demanded(a.path));
        cache.offer(a.path, QImage());
        QCOMPARE(changes.size(), 0);
        cache.offer(a.path, preview);
        cache.offer(a.path, preview);
        QCOMPARE(changes.size(), 1);
        QCOMPARE(changes.at(0).at(0).toString(), a.path);
        QCOMPARE(cache.image(a.path).size(), QSize(117, 88));
        cache.release(a.path);
        QVERIFY(!cache.demanded(a.path));
        QVERIFY(cache.contains(a.path)); // Released thumbnails stay cached until evicted.

        // A selected preview is used at once instead of queuing a worker.
        cache.request(b.path, preview);
        QCOMPARE(changes.size(), 2);
        QVERIFY(cache.contains(b.path));
        QVERIFY(!cache.loading());

        cache.remove(b.path);
        QVERIFY(!cache.contains(b.path));
        QVERIFY(cache.demanded(b.path));
        cache.clear();
        QVERIFY(!cache.contains(a.path));
        QVERIFY(!cache.demanded(b.path));
    }

    void thumbnailCacheEvictsWithinItsBudget() {
        PhotoLibrary library;
        PhotoLibrary::Photo a, b;
        a.path = "/photos/a.jpg";
        b.path = "/photos/b.jpg";
        library.replace({a, b}, -1);
        ThumbnailCache cache(library, [] { return QString(); }, [] { return false; }, 64);
        QImage preview(136, 88, QImage::Format_RGB32); // About 47 KiB, so only one fits.
        preview.fill(Qt::red);
        cache.request(a.path, preview);
        QVERIFY(cache.contains(a.path));
        cache.request(b.path, preview);
        QVERIFY(cache.contains(b.path));
        QVERIFY(!cache.contains(a.path));
    }

    void thumbnailCacheLoadsOneAtATimeAndDropsStaleWork() {
        QTemporaryDir dir;
        PhotoLibrary library;
        QList<PhotoLibrary::Photo> photos;
        const QList<std::pair<QString, QColor>> sources{{"a.png", Qt::red}, {"b.png", Qt::green}, {"c.png", Qt::blue}};
        for (const auto &[name, color] : sources) {
            QImage source(272, 176, QImage::Format_RGB32);
            source.fill(color);
            PhotoLibrary::Photo photo;
            photo.path = dir.filePath(name);
            photo.size = source.size();
            QVERIFY(source.save(photo.path));
            photos.append(photo);
        }
        library.replace(photos, -1);
        bool canStart = false;
        int catalogReads = 0;
        // One worker, as the cache had before issue #244; thumbnailWorkersRunInParallel covers more.
        ThumbnailCache cache(
            library, [&] { ++catalogReads; return QString(); }, [&] { return canStart; }, 1024, 1);
        QSignalSpy changes(&cache, &ThumbnailCache::thumbnailChanged);
        const QString a = photos[0].path, b = photos[1].path, c = photos[2].path;

        // Nothing starts while canStart refuses; releasing the last demand drops the queued path.
        cache.request(a);
        cache.request(b);
        QVERIFY(!cache.loading());
        cache.release(a);
        canStart = true;
        cache.loadNext();
        QVERIFY(cache.loading());
        cache.request(c); // Waits for the running worker.
        QCOMPARE(catalogReads, 1);
        QTRY_COMPARE(changes.size(), 2);
        QCOMPARE(changes.at(0).at(0).toString(), b);
        QCOMPARE(changes.at(1).at(0).toString(), c);
        QCOMPARE(cache.image(b).size(), QSize(136, 88));
        QCOMPARE(cache.image(b).pixelColor(5, 5), QColor(Qt::green));
        QVERIFY(!cache.contains(a));
        QTRY_VERIFY(!cache.loading());

        // A result from a replaced catalog is dropped, even for the same path.
        cache.request(a);
        QVERIFY(cache.loading());
        library.replace(photos, -1);
        QTRY_VERIFY(!cache.loading());
        QVERIFY(!cache.contains(a));
        QCOMPARE(changes.size(), 2);
        // The new generation loads it again.
        cache.request(a);
        QTRY_VERIFY(cache.contains(a));
        QCOMPARE(changes.size(), 3);
    }

    void collectionsStackPhotosInLibraryOrder() {
        CollectionsFixture f;
        QStringList visibleWhenSaved;
        f.onDirty = [&] { visibleWhenSaved = f.visible(); };

        QVERIFY(!f.collections.canCreateStack({"a"}));
        QVERIFY(!f.collections.canCreateStack({"a", "unknown"}));
        QVERIFY(f.collections.canCreateStack({"c", "a"}));
        // Marked last, the earliest photo in the library still becomes the cover.
        QCOMPARE(f.collections.createStack({"c", "a"}), QString("a"));
        QCOMPARE(f.events, (QStringList{"dirty", "albumsChanged"}));
        // The stack was shown before the save was queued.
        QCOMPARE(visibleWhenSaved, (QStringList{f.a, f.b}));
        QCOMPARE(f.collections.albumList().size(), 1);
        const auto &stack = f.collections.albumList().first();
        QCOMPARE(stack.kind, CatalogAlbum::Stack);
        QCOMPARE(stack.photoIds, (QStringList{"a", "c"}));
        QCOMPARE(stack.name, QString("a.jpg"));
        QVERIFY(f.collections.albums().isEmpty()); // Stacks aren't listed as albums.

        const auto info = f.collections.photoStack(2);
        QCOMPARE(info.value("id").toString(), stack.id);
        QCOMPARE(info.value("size").toInt(), 2);
        QCOMPARE(info.value("cover").toString(), QString("a"));
        QVERIFY(!info.value("expanded").toBool());
        QVERIFY(f.collections.photoStack(1).isEmpty());
        QVERIFY(f.collections.photoStack(3).isEmpty());

        // A photo belongs to one stack at most.
        QVERIFY(!f.collections.canCreateStack({"a", "b"}));
        QVERIFY(f.collections.createStack({"b", "c"}).isEmpty());

        f.events.clear();
        f.transfer = true;
        f.collections.toggleStack(stack.id);
        QVERIFY(f.events.isEmpty());
        f.transfer = false;
        f.collections.toggleStack(stack.id);
        QCOMPARE(f.events, QStringList{"albumsChanged"}); // Expanding isn't saved.
        QVERIFY(f.collections.photoStack(0).value("expanded").toBool());
        QCOMPARE(f.visible(), (QStringList{f.a, f.c, f.b}));

        f.events.clear();
        f.collections.unstack(stack.id);
        QCOMPARE(f.events, (QStringList{"dirty", "albumsChanged"}));
        QVERIFY(f.collections.albumList().isEmpty());
        QCOMPARE(f.visible(), (QStringList{f.a, f.b, f.c}));
    }

    void collectionsApplyManualAndSmartFilters() {
        CollectionsFixture f;
        f.collections.createAlbum("  ");
        QVERIFY(f.events.isEmpty());
        f.collections.createAlbum(" Picks ");
        QCOMPARE(f.events, (QStringList{"dirty", "albumsChanged"}));
        const auto album = f.collections.albums().first().toMap();
        QCOMPARE(album.value("name").toString(), QString("Picks"));
        QVERIFY(!album.value("smart").toBool());
        const QString picks = album.value("id").toString();
        f.collections.addPhotoToAlbum(picks, 2);
        f.collections.addPhotoToAlbum(picks, 0);
        f.collections.addPhotoToAlbum(picks, 3); // Outside the library.

        f.events.clear();
        f.collections.selectAlbum(picks);
        QCOMPARE(f.events, QStringList{"albumsChanged"}); // Selecting isn't saved.
        QCOMPARE(f.collections.activeAlbum(), picks);
        QCOMPARE(f.visible(), (QStringList{f.c, f.a})); // Album order.
        f.collections.removePhotoFromAlbum(picks, 2);
        QCOMPARE(f.visible(), QStringList{f.a});

        // A smart collection keeps the library filter it was created with.
        f.library.setCulling(1, {4, 0, 0});
        f.collections.selectAlbum({});
        QCOMPARE(f.visible(), (QStringList{f.a, f.b, f.c}));
        // A rule without conditions is refused; a sort order alone is not a condition.
        const int albumCount = f.collections.albums().size();
        f.events.clear();
        f.collections.createSmartCollection("Everything");
        f.library.libraryModel().setLibraryFilter("  ", 0, 2, -1, LibraryFilter::NameAscending);
        f.collections.createSmartCollection("Sorted");
        QVERIFY(f.events.isEmpty());
        QCOMPARE(f.collections.albums().size(), albumCount);
        f.library.libraryModel().setLibraryFilter({}, 3, 2, -1, LibraryFilter::LibraryOrder);
        f.collections.createSmartCollection("Rated");
        f.library.libraryModel().setLibraryFilter({}, 0, 2, -1, LibraryFilter::LibraryOrder);
        const auto smart = f.collections.albums().last().toMap();
        QVERIFY(smart.value("smart").toBool());
        QCOMPARE(smart.value("rating").toInt(), 3);
        f.collections.selectAlbum(smart.value("id").toString());
        QCOMPARE(f.library.libraryModel().libraryFilter().minimumRating, 3);
        QCOMPARE(f.visible(), QStringList{f.b});
        // Smart collections hold no photos.
        f.events.clear();
        f.collections.addPhotoToAlbum(smart.value("id").toString(), 0);
        QVERIFY(f.events.isEmpty());
        // Leaving it restores the default filter.
        f.collections.selectAlbum({});
        QCOMPARE(f.library.libraryModel().libraryFilter().minimumRating, 0);
        QCOMPARE(f.visible(), (QStringList{f.a, f.b, f.c}));
        f.collections.selectAlbum("missing");
        QVERIFY(f.collections.activeAlbum().isEmpty());

        // A new catalog's albums leave the smart collection and its filter.
        f.collections.selectAlbum(smart.value("id").toString());
        f.events.clear();
        f.collections.replaceAlbums({});
        QVERIFY(f.events.isEmpty());
        QVERIFY(f.collections.activeAlbum().isEmpty());
        QCOMPARE(f.library.libraryModel().libraryFilter().minimumRating, 0);
    }

    void collectionsValidateCulling() {
        CollectionsFixture f;
        for (const auto &[row, rating, flag, label] : {std::tuple{-1, 1, 0, 0}, {3, 1, 0, 0}, {0, -1, 0, 0}, {0, 6, 0, 0},
                                                       {0, 1, -2, 0}, {0, 1, 2, 0}, {0, 1, 0, -1}, {0, 1, 0, 6}})
            f.collections.setPhotoCulling(row, rating, flag, label);
        QVERIFY(f.events.isEmpty());
        f.collections.setPhotoCulling(1, 5, -1, 5);
        QCOMPARE(f.events, (QStringList{"photo 1", "culling 1"}));
        QCOMPARE(f.library.photo(1).culling.rating, 5);
        const auto culling = f.collections.photoCulling(1);
        QCOMPARE(culling.value("rating").toInt(), 5);
        QCOMPARE(culling.value("flag").toInt(), -1);
        QCOMPARE(culling.value("label").toInt(), 5);
        QVERIFY(f.collections.photoCulling(3).isEmpty());
        // An unchanged value is not saved again.
        f.collections.setPhotoCulling(1, 5, -1, 5);
        QCOMPARE(f.events.size(), 2);
    }

    void collectionsToggleQuickCollection() {
        CollectionsFixture f;
        f.collections.toggleQuickCollection(1); // No Quick Collection in this catalog.
        QVERIFY(f.events.isEmpty());
        f.collections.replaceAlbums({CatalogAlbum{QuickCollectionId, "Quick Collection", {}}});
        QVERIFY(f.collections.albums().first().toMap().value("quick").toBool());
        f.collections.toggleQuickCollection(1);
        QCOMPARE(f.collections.albumList().first().photoIds, QStringList{"b"});
        QCOMPARE(f.events, (QStringList{"dirty", "albumsChanged"}));
        f.collections.selectAlbum(QuickCollectionId);
        QCOMPARE(f.visible(), QStringList{f.b});
        f.collections.toggleQuickCollection(1);
        QVERIFY(f.collections.albumList().first().photoIds.isEmpty());
        QVERIFY(f.visible().isEmpty());
        f.collections.toggleQuickCollection(5);
        QCOMPARE(f.events.size(), 5);
    }

    void collectionsRefuseWritesWhenNotWritable() {
        CollectionsFixture f;
        f.collections.replaceAlbums({CatalogAlbum{QuickCollectionId, "Quick Collection", {}},
                                     CatalogAlbum{"stack", "a.jpg", {"a", "b"}, CatalogAlbum::Stack}});
        f.writable = false;
        f.collections.createAlbum("Picks");
        f.collections.createSmartCollection("Rated");
        QVERIFY(!f.collections.canCreateStack({"b", "c"}));
        QVERIFY(f.collections.createStack({"b", "c"}).isEmpty());
        f.collections.unstack("stack");
        f.collections.addPhotoToAlbum(QuickCollectionId, 0);
        f.collections.toggleQuickCollection(0);
        f.collections.setPhotoCulling(0, 3, 1, 1);
        QVERIFY(f.events.isEmpty());
        QCOMPARE(f.collections.albumList().size(), 2);
        QVERIFY(f.collections.albumList().first().photoIds.isEmpty());
        QCOMPARE(f.library.photo(0).culling.rating, 0);
        // Browsing still works.
        f.collections.selectAlbum(QuickCollectionId);
        f.collections.toggleStack("stack");
        QCOMPARE(f.events, (QStringList{"albumsChanged", "albumsChanged"}));
    }

    void importControllerPublishesTheFirstPhotoThenBatches() {
        ImportFixture f;
        QList<QUrl> urls;
        for (int i = 0; i < 20; ++i)
            urls.append(QUrl::fromLocalFile(f.image(QString("photo-%1.png").arg(i), QColor(i, 60, 120))));
        QSignalSpy rows(f.library.model(), &QAbstractItemModel::rowsInserted);
        f.import.importPhotos(urls);
        QVERIFY(f.session.busy());
        QCOMPARE(f.finish(), (QStringList{"busy", "first 1", "status 0", "duplicates 0", "idle"}));
        QCOMPARE(f.library.count(), 21);
        QCOMPARE(f.firstPhotos.size(), 1);
        QCOMPARE(f.firstPhotos.first().second.pixelColor(0, 0), QColor(0, 60, 120));
        // The first photo alone, a full batch, then the remainder, in import order.
        QCOMPARE(rows.size(), 3);
        QCOMPARE(rows[0].mid(1), (QList<QVariant>{1, 1}));
        QCOMPARE(rows[1].mid(1), (QList<QVariant>{2, 1 + ImportController::BatchSize}));
        QCOMPARE(rows[2].mid(1), (QList<QVariant>{2 + ImportController::BatchSize, 20}));
        QCOMPARE(f.library.photo(20).path, urls.last().toLocalFile());
    }

    void importControllerSkipsDuplicatesByFingerprint() {
        ImportFixture f;
        // Same bytes as the library's photo under another name, and a new photo.
        const QString copy = f.dir.filePath("copy.png");
        QVERIFY(QFile::copy(f.existing, copy));
        const QString fresh = f.image("fresh.png", Qt::red);
        f.import.importPhotos({QUrl::fromLocalFile(copy), QUrl::fromLocalFile(fresh), QUrl::fromLocalFile(f.existing)});
        QCOMPARE(f.finish(), (QStringList{"busy", "first 1", "status 0", "duplicates 1", "idle"}));
        QCOMPARE(f.library.count(), 2);
        QCOMPARE(f.library.photo(1).path, fresh);

        // A copy import also counts paths already in the library and fails unavailable files.
        QVERIFY(QDir(f.dir.path()).mkdir("copies"));
        const QString other = f.image("other.png", Qt::green);
        f.import.importCopies({QUrl::fromLocalFile(copy), QUrl::fromLocalFile(fresh), f.url("absent.png"),
                               QUrl::fromLocalFile(other)},
                              f.dir.filePath("copies"));
        QCOMPARE(f.finish(), (QStringList{"busy", "copy active", "first 2", "status 0", "duplicates 2",
                                          "finished 1 1 0", "idle", "copy idle"}));
        QCOMPARE(f.library.count(), 3);
        QCOMPARE(f.library.photo(2).path, QDir(f.dir.filePath("copies")).canonicalPath() + "/other.png");
        QCOMPARE(QDir(f.dir.filePath("copies")).entryList(QDir::Files), QStringList{"other.png"});
    }

    void importControllerReportsStatusCodes() {
        ImportFixture f;
        QVERIFY(f.session.loadError().isEmpty());
        f.import.importPhotos({});
        QCOMPARE(f.finish(), QStringList{"status 1"});
        // Nothing new to import by reference.
        f.import.importPhotos({QUrl::fromLocalFile(f.existing), f.url("absent.png")});
        QCOMPARE(f.finish(), QStringList{"status 1"});
        // A file that is not a photo fails.
        QVERIFY(write(f.dir.filePath("notes.png"), "not a photo"));
        f.import.importPhotos({f.url("notes.png")});
        QCOMPARE(f.finish(), (QStringList{"busy", "status 2", "duplicates 0", "idle"}));
        QCOMPARE(f.library.count(), 1);
        // A copy import with nothing new finishes at once.
        QVERIFY(QDir(f.dir.path()).mkdir("copies"));
        f.import.importCopies({QUrl::fromLocalFile(f.existing), f.url("absent.png")}, f.dir.filePath("copies"));
        QCOMPARE(f.finish(), (QStringList{"status 0", "duplicates 1", "finished 0 1 0"}));
        f.import.importCopies({QUrl::fromLocalFile(f.existing)}, f.dir.filePath("missing"));
        f.import.importCopies({QUrl::fromLocalFile(f.existing)}, f.dir.filePath("copies"), "a/b");
        QCOMPARE(f.finish(), (QStringList{"status 9", "status 11"}));

        f.import.scanFolder(f.url("missing"));
        QCOMPARE(f.finish(), QStringList{"status 12"});
        QVERIFY(QDir(f.dir.path()).mkdir("empty"));
        f.import.scanFolder(f.url("empty"));
        QCOMPARE(f.finish(), (QStringList{"busy", "idle", "status 1"}));
        f.image("scan/nested/b.png", Qt::blue);
        f.image("scan/A.png", Qt::red);
        QVERIFY(write(f.dir.filePath("scan/readme.txt"), "text"));
        QVariantList scanned;
        QObject::connect(&f.import, &ImportController::importFolderScanned,
                         [&](const QVariantList &files) { scanned = files; });
        f.import.scanFolder(f.url("scan"));
        QCOMPARE(f.finish(), (QStringList{"busy", "idle", "scanned 2"}));
        QCOMPARE(scanned[0].toMap().value("name"), "A.png");
        QCOMPARE(scanned[1].toMap().value("name"), "nested/b.png");

        // Nothing starts while the session is busy.
        f.session.setBusy(true);
        f.events.clear();
        f.import.importPhotos({});
        f.import.importCopies({}, f.dir.filePath("missing"));
        f.import.scanFolder(f.url("missing"));
        QVERIFY(f.events.isEmpty());
        f.session.setBusy(false);
    }

    void importControllerCancelsACopyImport() {
        ImportFixture f;
        QVERIFY(QDir(f.dir.path()).mkdir("copies"));
        const QString fresh = f.image("fresh.png", Qt::red);
        f.import.cancelCopy();
        QVERIFY(f.events.isEmpty());
        // Cancels as the copy import starts, before its worker runs.
        QObject::connect(&f.import, &ImportController::copyImportChanged, [&] {
            if (f.import.copyActive()) {
                f.import.cancelCopy();
                f.import.cancelCopy();
            }
        });
        f.import.importCopies({QUrl::fromLocalFile(fresh)}, f.dir.filePath("copies"));
        // The status and counts come before busy clears, and the copy state changes last.
        QCOMPARE(f.finish(), (QStringList{"busy", "copy active", "copy active cancelling", "status 0", "duplicates 0",
                                          "finished 0 0 1", "idle", "copy idle"}));
        QVERIFY(!f.import.copyActive());
        QCOMPARE(f.library.count(), 1);
        QVERIFY(QDir(f.dir.filePath("copies")).entryList(QDir::Files | QDir::Hidden).isEmpty());
    }

    void importControllerAnswersThePicker() {
        ImportFixture f;
        CatalogTestPicker picker;
        f.import.chooseDestination();
        f.import.setPicker(&picker);
        f.import.chooseDestination();
        QCOMPARE(picker.destinationRequests, 1);
        f.session.setBusy(true);
        f.import.chooseDestination();
        QCOMPARE(picker.destinationRequests, 1);
        f.session.setBusy(false);
        f.events.clear();
        emit picker.importDestinationSelected(QUrl("https://example.com/folder"));
        emit picker.importDestinationSelected(f.url("copies"));
        QVERIFY(QDir(f.dir.path()).mkdir("scan"));
        emit picker.importFolderSelected(f.url("scan"));
        QCOMPARE(f.finish(), (QStringList{"destination copies", "busy", "idle", "status 1"}));
    }

    void filtersAndSortsLibraryMetadata() {
        const QString zebra = "/photos/coast/Zebra.jpg";
        const QString alpha = "/photos/coast/alpha.jpg";
        const QString beta = "/photos/forest/Beta.jpg";
        PhotoListModel photos;
        photos.replace(entries({zebra, alpha, beta}), {{4, 1, 3}, {2, -1, 3}, {5, 1, 0}});
        LibraryPhotoModel library(photos);

        library.setLibraryFilter("  .JPG ", 0, 2, -1, 2);
        QCOMPARE(library.rowCount(), 3);
        QCOMPARE(library.pathAt(0), alpha);
        QCOMPARE(library.pathAt(1), beta);
        QCOMPARE(library.sourceRowForKey(library.pathAt(0)), 1);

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
        library.setAlbumKeys(true, {zebra, alpha});
        library.setLibraryFilter("", 0, 2, -1, 0);
        QCOMPARE(library.rowCount(), 2);
        QCOMPARE(library.pathAt(0), zebra);
        library.setLibraryFilter("", 0, 2, -1, 1);
        QCOMPARE(library.pathAt(0), alpha);
        library.setLibraryFilter("beta", 0, 2, -1, 1);
        QCOMPARE(library.rowCount(), 0);
        library.setAlbumKeys(false, {});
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
        photos.append(entries(paths));
        QCOMPARE(library.folders(), QStringList({"/offline/Photos", "/other/Photos"}));
        library.setFolder("/other/Photos");
        QCOMPARE(library.rowCount(), 500);
        QCOMPARE(library.pathAt(0), paths[1]);
        QCOMPARE(library.sourceRowForKey(paths[11]), 11);
        QCOMPARE(library.rowForKey(paths[11]), 5);
        QCOMPARE(library.rowForKey(paths[10]), -1);
        photos.append(entries({"/another folder/ü.png"}));
        QCOMPARE(library.folders().size(), 3);
        QCOMPARE(library.rowCount(), 500);
        photos.replace(entries({"/replacement/image.png"}));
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

    // Every file under folder, hidden ones included, by path relative to it, sorted.
    static QStringList filesUnder(const QString &folder) {
        QStringList files;
        QDirIterator it(folder, QDir::Files | QDir::Hidden | QDir::System, QDirIterator::Subdirectories);
        while (it.hasNext())
            files.append(QDir(folder).relativeFilePath(it.next()));
        files.sort();
        return files;
    }

    static QByteArray sha256(const QString &path) {
        QFile file(path);
        return file.open(QIODevice::ReadOnly) ? hashImportFile(file, [] { return false; }) : QByteArray{};
    }

    // Issue #240: the plan names copies by export's template rules, in date folders by the camera's
    // wall clock or "undated", never taking a file on disk, a reserved (cataloged) path, or another
    // copy's name in the batch.
    void plansCopyNamesWithTemplatesAndDateFolders() {
        QCOMPARE(importDateFolder("2026-12-16T14:30:45"), QString("2026/2026-12-16"));
        // The clock as stated: an offset never moves the date.
        QCOMPARE(importDateFolder("2026-12-16T23:30:45.25-08:00"), QString("2026/2026-12-16"));
        QCOMPARE(importDateFolder(""), QString("undated"));
        QCOMPARE(importDateFolder("not a date"), QString("undated"));

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString out = dir.filePath("out");
        QVERIFY(QDir().mkpath(out + "/2026/2026-12-16"));
        QVERIFY(write(out + "/2026/2026-12-16/2026-12-16-a.jpg", "taken"));
        const CopySource a{"/src/a.jpg", {"a", "2026-12-16T14:30:45", "Harbour"}};
        const CopySource sameName{"/other/a.jpg", {"a", "2026-12-16T15:00:00", ""}};
        const CopySource undated{"/src/b.JPG", {"b", "", ""}};
        const CopySource c{"/src/c.png", {"c", "2026-12-16T09:00:00", ""}};
        // A cataloged original, perhaps offline, holds its path.
        QSet<QString> reserved{importPathKey(out + "/2026/2026-12-16/2026-12-16-c.png")};
        const CopyNaming dated{"{date}-{name}", true, {}};
        const QStringList paths = planCopyPaths({a, sameName, undated, c}, out, dated, reserved);
        QCOMPARE(paths, (QStringList{out + "/2026/2026-12-16/2026-12-16-a-2.jpg", out + "/2026/2026-12-16/2026-12-16-a-3.jpg",
                                     out + "/undated/b.JPG", out + "/2026/2026-12-16/2026-12-16-c-2.png"}));
        for (const auto &path : paths)
            QVERIFY(reserved.contains(importPathKey(path)));
        // Planning doesn't write anything.
        QCOMPARE(filesUnder(out), QStringList{"2026/2026-12-16/2026-12-16-a.jpg"});

        // {counter} takes the first free number, so a batch counts up; the suffix stays the original's.
        QSet<QString> none;
        QCOMPARE(planCopyPaths({a, sameName, c}, out, CopyNaming{"trip-{counter}", false, {}}, none),
                 (QStringList{out + "/trip-001.jpg", out + "/trip-002.jpg", out + "/trip-001.png"}));
        // {title} and {time}, made one safe name.
        none.clear();
        QCOMPARE(plannedCopyPath(out, CopyNaming{"{title} {time}", false, {}},
                                 CopySource{"/src/a.jpg", {"a", "2026-12-16T14:30:45", "a/b:c"}}, none),
                 out + "/a-b-c 14-30-45.jpg");
        // Date folders without a template keep the original's name, numbered as copy import always did.
        QCOMPARE(planCopyPaths({a, sameName}, out, CopyNaming{{}, true, {}}, none),
                 (QStringList{out + "/2026/2026-12-16/a.jpg", out + "/2026/2026-12-16/a (2).jpg"}));
        // An invalid template plans nothing.
        QVERIFY(plannedCopyPath(out, CopyNaming{"{nope}", false, {}}, a, {}).isEmpty());
        QVERIFY(!CopyNaming({"{name}", false, "a/b"}).isValid());
    }

    // Issue #240, acceptance 1: the preview and the import come from the same plan, so a copy import
    // with a template and date folders writes exactly the names previewed, puts a photo without a
    // capture date in "undated", replaces nothing, and copies every byte.
    void copyImportWritesExactlyThePreviewedNames() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString in = dir.filePath("in"), out = dir.filePath("out");
        QVERIFY(QDir().mkpath(in) && QDir().mkpath(out + "/2026/2026-12-16"));
        QCOMPARE(writeStampedPhoto(in + "/one.jpg", {{"Exif.Photo.DateTimeOriginal", "2026:12:16 14:30:45"},
                                                     {"Exif.Image.ImageDescription", "one"}}), QString());
        QCOMPARE(writeStampedPhoto(in + "/two.jpg", {{"Exif.Photo.DateTimeOriginal", "2026:12:16 23:59:59"},
                                                     {"Exif.Photo.OffsetTimeOriginal", "-08:00"},
                                                     {"Exif.Image.ImageDescription", "two"}}), QString());
        QImage plain(30, 20, QImage::Format_RGB32);
        plain.fill(Qt::magenta);
        QVERIFY(plain.save(in + "/none.png"));
        // A file already at the first name stays as it is.
        const QString taken = out + "/2026/2026-12-16/2026-12-16-one.jpg";
        QVERIFY(write(taken, "keep this file"));
        const QList<QUrl> urls{QUrl::fromLocalFile(in + "/one.jpg"), QUrl::fromLocalFile(in + "/two.jpg"),
                               QUrl::fromLocalFile(in + "/none.png")};
        const QString catalog = dir.filePath("catalog.sqlite3");
        const QStringList expected{"2026/2026-12-16/2026-12-16-one-2.jpg", "2026/2026-12-16/2026-12-16-two.jpg",
                                   "undated/none.png"};
        {
            Backend backend;
            backend.openCatalog(catalog);
            QTRY_VERIFY(!backend.busy());
            QCOMPARE(backend.copyImportNames(urls, out, "{date}-{name}", true), expected);
            // The first names of the preview are the plan's first names.
            QCOMPARE(backend.copyImportNames(urls, out, "{date}-{name}", true, {}, 1), expected.mid(0, 1));
            // Nothing to preview without a template or date folders, or with an invalid template.
            QVERIFY(backend.copyImportNames(urls, out, {}, false).isEmpty());
            QVERIFY(backend.copyImportNames(urls, out, "{bad}", true).isEmpty());
            // An invalid template imports nothing (status 44).
            QSignalSpy status(&backend, &Backend::statusChanged);
            QVERIFY(backend.importCopies(urls, out, {}, {}, {}, "a/{name}", false));
            QCOMPARE(status.last().first().toInt(), 44);
            QCOMPARE(backend.photoModel()->rowCount(), 0);

            QSignalSpy done(&backend, &Backend::copyImportFinished);
            QVERIFY(backend.importCopies(urls, out, {}, {}, {}, "{date}-{name}", true));
            QTRY_COMPARE(done.size(), 1);
            QTRY_VERIFY(!backend.busy() && !backend.catalogSaving());
            QCOMPARE(done.first(), (QList<QVariant>{3, 0, false}));
            const QStringList sources{in + "/one.jpg", in + "/two.jpg", in + "/none.png"};
            for (int i = 0; i < 3; ++i) {
                const QString copy = QDir(out).filePath(expected[i]);
                QVERIFY2(backend.photoModel()->rowForPath(QFileInfo(copy).canonicalFilePath()) >= 0, qPrintable(copy));
                QCOMPARE(sha256(copy), sha256(sources[i]));
                // The originals stay where they were, and aren't in the catalog.
                QVERIFY(QFileInfo::exists(sources[i]));
                QCOMPARE(backend.photoModel()->rowForPath(sources[i]), -1);
            }
            QCOMPARE(sha256(taken), QCryptographicHash::hash("keep this file", QCryptographicHash::Sha256));
            // Nothing else: no stage left behind.
            QStringList all = expected;
            all.append("2026/2026-12-16/2026-12-16-one.jpg");
            all.sort();
            QCOMPARE(filesUnder(out), all);

            // The copies' names are now taken: the next preview moves on, and importing the same files
            // again skips them as duplicates, writing nothing.
            QCOMPARE(backend.copyImportNames(urls, out, "{date}-{name}", true).first(),
                     QString("2026/2026-12-16/2026-12-16-one-3.jpg"));
            QSignalSpy duplicates(&backend, &Backend::importDuplicatesSkipped);
            QVERIFY(backend.importCopies(urls, out, {}, {}, {}, "{date}-{name}", true));
            QTRY_COMPARE(done.size(), 2);
            QCOMPARE(duplicates.last().first().toInt(), 3);
            QCOMPARE(filesUnder(out), all);
        }
        Backend reopened;
        reopened.openCatalog(catalog);
        QTRY_VERIFY(!reopened.busy());
        QCOMPARE(reopened.photoModel()->rowCount(), 3);
        for (const auto &name : expected)
            QVERIFY(reopened.photoModel()->rowForPath(QFileInfo(QDir(out).filePath(name)).canonicalFilePath()) >= 0);

        // Date folders without a template keep the prefix, in the preview as in the copies.
        const QString prefixed = dir.filePath("prefixed");
        QVERIFY(QDir().mkpath(prefixed));
        Backend other;
        other.openCatalog(dir.filePath("other.sqlite3"));
        QTRY_VERIFY(!other.busy());
        const QStringList names{"2026/2026-12-16/trip-one.jpg", "2026/2026-12-16/trip-two.jpg",
                                "undated/trip-none.png"};
        QCOMPARE(other.copyImportNames(urls, prefixed, {}, true, {}, -1, "trip-"), names);
        QSignalSpy finished(&other, &Backend::copyImportFinished);
        QVERIFY(other.importCopies(urls, prefixed, "trip-", {}, {}, {}, true));
        QTRY_COMPARE(finished.size(), 1);
        QTRY_VERIFY(!other.busy() && !other.catalogSaving());
        QCOMPARE(filesUnder(prefixed), names);
    }

    // Issue #240, acceptance 2: cancelling a templated copy import keeps the finished copy imported and
    // leaves no partial file or folder made for the copy that didn't finish.
    void cancellingATemplatedCopyImportLeavesNoPartialFiles() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString out = dir.filePath("out");
        QVERIFY(QDir().mkpath(out));
        const QString first = dir.filePath("first.bmp"), second = dir.filePath("second.bmp");
        QImage small(24, 18, QImage::Format_RGB32);
        small.fill(Qt::cyan);
        QVERIFY(small.save(first));
        QImage large(4096, 3072, QImage::Format_RGB32);
        large.fill(Qt::blue);
        QVERIFY(large.save(second));
        const QString catalog = dir.filePath("catalog.sqlite3");
        {
            Backend backend;
            backend.openCatalog(catalog);
            QTRY_VERIFY(!backend.busy());
            connect(backend.photoModel(), &QAbstractItemModel::rowsInserted, &backend,
                    [&] { backend.cancelCopyImport(); });
            QSignalSpy done(&backend, &Backend::copyImportFinished);
            QVERIFY(backend.importCopies({QUrl::fromLocalFile(first), QUrl::fromLocalFile(second)}, out, {}, {}, {},
                                         "{name}-copy", true));
            QTRY_COMPARE(done.size(), 1);
            QTRY_VERIFY(!backend.catalogSaving());
            QCOMPARE(done.first(), (QList<QVariant>{1, 0, true}));
            QCOMPARE(filesUnder(out), QStringList{"undated/first-copy.bmp"});
            QCOMPARE(sha256(out + "/undated/first-copy.bmp"), sha256(first));
        }
        Backend reopened;
        reopened.openCatalog(catalog);
        QTRY_VERIFY(reopened.sourceReady());
        QCOMPARE(reopened.photoModel()->rowCount(), 1);
        QVERIFY(reopened.photoModel()->rowForPath(QFileInfo(out + "/undated/first-copy.bmp").canonicalFilePath()) >= 0);

        // A copy cancelled while it is staged removes its stage and the date folders made for it.
        const QString source = dir.filePath("large.bin");
        QVERIFY(write(source, QByteArray(1024 * 1024, 'a')));
        QFileInfo info(source);
        info.stat();
        int checks = 0;
        const auto cancel = [&] { return ++checks >= 3; };
        QVERIFY(copyImportFileTo(info, out + "/2030/2030-01-01/large.bin", {}, cancel, [] { return QString(); })
                    .isEmpty());
        QVERIFY(!QFileInfo::exists(out + "/2030"));
        QCOMPARE(filesUnder(out), QStringList{"undated/first-copy.bmp"});
        // Uncancelled, it lands exactly there with the same bytes.
        QCOMPARE(copyImportFileTo(info, out + "/2030/2030-01-01/large.bin", {}, [] { return false; },
                                  [] { return QString(); }),
                 out + "/2030/2030-01-01/large.bin");
        QCOMPARE(sha256(out + "/2030/2030-01-01/large.bin"), sha256(source));
        // When another file takes the planned name first, it is never replaced: the copy takes the next
        // name the plan gives.
        QCOMPARE(copyImportFileTo(info, out + "/2030/2030-01-01/large.bin", {}, [] { return false; },
                                  [&] { return out + "/2030/2030-01-01/large-2.bin"; }),
                 out + "/2030/2030-01-01/large-2.bin");
        QCOMPARE(sha256(out + "/2030/2030-01-01/large.bin"), sha256(source));
    }

    // Issue #240, acceptance 3: a watch folder imports a new file once, only after it has finished being
    // written, by reference or as a copy with its naming, with its presets; a duplicate is skipped; the
    // watches are kept in the catalog; and removing one stops it and releases its folder.
    void watchFoldersImportNewFilesOnceWhenWritten() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray previous = qgetenv("XDG_CONFIG_HOME");
        const bool hadPrevious = qEnvironmentVariableIsSet("XDG_CONFIG_HOME");
        const auto restore = qScopeGuard([&] {
            hadPrevious ? qputenv("XDG_CONFIG_HOME", previous) : qunsetenv("XDG_CONFIG_HOME");
        });
        qputenv("XDG_CONFIG_HOME", dir.filePath("config").toUtf8());
        Adjustments look;
        look.values[Adjustments::Exposure] = 55;
        const auto preset = makeEditPreset("Bright", {"tone"}, QSize(30, 20), look);
        QVERIFY(preset);
        QVERIFY(saveEditPresets(editPresetsPath(), {*preset}).isEmpty());
        const auto agency = makeMetadataPreset("Agency", {{"title", "Watched"}, {"city", "Aarhus"}});
        QVERIFY(agency);
        QVERIFY(saveMetadataPresets(metadataPresetsPath(), {*agency}).isEmpty());

        const QString tether = dir.filePath("tether"), card = dir.filePath("card"), out = dir.filePath("out");
        QVERIFY(QDir().mkpath(tether) && QDir().mkpath(card) && QDir().mkpath(out));
        const auto pngBytes = [](QColor color) {
            QImage image(30, 20, QImage::Format_RGB32);
            image.fill(color);
            QByteArray bytes;
            QBuffer buffer(&bytes);
            buffer.open(QIODevice::WriteOnly);
            image.save(&buffer, "PNG");
            return bytes;
        };
        QVERIFY(write(tether + "/before.png", pngBytes(Qt::gray)));
        const QString catalog = dir.filePath("catalog.sqlite3");
        QString tetherId;
        {
            CatalogTestPicker picker;
            Backend backend;
            backend.setPicker(&picker);
            backend.watchFolderPart().setTiming(0, 0);
            backend.openCatalog(catalog);
            QTRY_VERIFY(!backend.busy());
            QSignalSpy chosen(&backend, &Backend::watchFolderSelected);
            backend.chooseWatchFolder();
            QCOMPARE(picker.watchFolderRequests, 1);
            emit picker.watchFolderSelected(QUrl::fromLocalFile(tether));
            QCOMPARE(chosen.size(), 1);
            QCOMPARE(chosen.first().first().toString(), tether);

            // Refusals.
            QCOMPARE(backend.addWatchFolder(dir.filePath("missing"), false), QString("folder"));
            QCOMPARE(backend.addWatchFolder(card, true, dir.filePath("missing")), QString("destination"));
            QCOMPARE(backend.addWatchFolder(card, true, card), QString("destination"));
            QCOMPARE(backend.addWatchFolder(card, true, out, "{bad}"), QString("template"));
            QCOMPARE(backend.addWatchFolder(card, false, {}, {}, false, "Missing"), QString("editPreset"));
            QCOMPARE(backend.addWatchFolder(card, false, {}, {}, false, {}, "Missing"), QString("metadataPreset"));
            QVERIFY(backend.watchFolders().isEmpty());

            // A reference watch never renames (decision 4): its template and date folders are dropped.
            QSignalSpy changed(&backend, &Backend::watchFoldersChanged);
            tetherId = backend.addWatchFolder(tether, false, out, "{date}-{name}", true, "bright", "Agency");
            QVERIFY(!tetherId.isEmpty() && changed.size() >= 1);
            QCOMPARE(backend.addWatchFolder(tether, false), QString("duplicate"));
            auto watch = backend.watchFolders().first().toMap();
            QCOMPARE(watch.value("path").toString(), QFileInfo(tether).canonicalFilePath());
            QVERIFY(!watch.value("copy").toBool());
            QVERIFY(watch.value("destination").toString().isEmpty());
            QVERIFY(watch.value("nameTemplate").toString().isEmpty());
            QVERIFY(!watch.value("dateFolders").toBool());
            QCOMPARE(watch.value("state").toString(), QString("watching"));
            QVERIFY(backend.watchFolderPart().watchedDirectories().contains(QFileInfo(tether).canonicalFilePath()));

            // What was there before is left alone.
            backend.scanWatchFolders();
            backend.scanWatchFolders();
            QTest::qWait(50);
            QCOMPARE(backend.photoModel()->rowCount(), 0);

            // A file being written: half of it, then the rest. It changes between scans, so it isn't
            // imported until a scan finds it unchanged.
            const QByteArray bytes = pngBytes(Qt::red);
            const QString arriving = tether + "/arriving.png";
            QVERIFY(SidecarFixture::writeBytes(tether + "/arriving.xmp",
                                               keywordSidecar({"Places", "Denmark", "Copenhagen", "Sea"},
                                                              {"Places|Denmark|Copenhagen"})
                                                   .replace("xmp:Rating=\"3\"", "xmp:Rating=\"4\"")));
            QVERIFY(write(arriving, bytes.left(bytes.size() / 2)));
            backend.scanWatchFolders();
            QFile growing(arriving);
            QVERIFY(growing.open(QIODevice::Append));
            QVERIFY(growing.write(bytes.mid(bytes.size() / 2)) == bytes.size() - bytes.size() / 2);
            growing.close();
            QVERIFY(QFile(arriving).size() == bytes.size());
            backend.scanWatchFolders();
            QVERIFY(!backend.busy());
            QCOMPARE(backend.photoModel()->rowCount(), 0);
            // Unchanged since the last scan: imported, with both presets.
            backend.scanWatchFolders();
            QTRY_VERIFY(!backend.busy() && backend.photoModel()->rowCount() == 1);
            const QString arrived = QFileInfo(arriving).canonicalFilePath();
            const int row = backend.photoModel()->rowForPath(arrived);
            QCOMPARE(row, 0);
            // Its sidecar's rating and nested keywords too (issue #233).
            QCOMPARE(backend.photoCulling(row).value("rating").toInt(), 4);
            QCOMPARE(backend.photoModel()->data(backend.photoModel()->index(row), PhotoListModel::KeywordsRole).toStringList(),
                     (QStringList{"Places|Denmark|Copenhagen", "Sea"}));
            backend.select(row);
            QTRY_VERIFY(backend.sourceReady());
            QCOMPARE(backend.values().at(Adjustments::Exposure).toInt(), 55);
            QCOMPARE(backend.metadata().value("title").toString(), QString("Watched"));
            QCOMPARE(backend.metadata().value("city").toString(), QString("Aarhus"));
            QCOMPARE(backend.originalPreview().pixelColor(0, 0), QColor(Qt::red));
            // Once only: later scans, even after the file changes, don't import it again.
            QVERIFY(write(arriving, pngBytes(Qt::darkRed)));
            for (int i = 0; i < 3; ++i)
                backend.scanWatchFolders();
            QTest::qWait(50);
            QTRY_VERIFY(!backend.busy());
            QCOMPARE(backend.photoModel()->rowCount(), 1);

            // A byte duplicate of a cataloged photo is skipped, as on any import.
            QVERIFY(write(tether + "/again.png", pngBytes(Qt::darkRed)));
            QSignalSpy duplicates(&backend, &Backend::importDuplicatesSkipped);
            backend.scanWatchFolders();
            backend.scanWatchFolders();
            QTRY_VERIFY(duplicates.size() == 1 && !backend.busy());
            QCOMPARE(duplicates.first().first().toInt(), 1);
            QCOMPARE(backend.photoModel()->rowCount(), 1);

            // A copy watch: named by its template in date folders, with the metadata preset; the source
            // stays where it was and out of the catalog.
            const QString cardId = backend.addWatchFolder(card, true, out, "{date}-{name}", true, {}, "Agency");
            QVERIFY(!cardId.isEmpty() && cardId != tetherId);
            QCOMPARE(writeStampedPhoto(card + "/shot.jpg", {{"Exif.Photo.DateTimeOriginal", "2026:12:16 14:30:45"},
                                                            {"Exif.Image.ImageDescription", "shot"}}), QString());
            backend.scanWatchFolders();
            backend.scanWatchFolders();
            const QString copy = out + "/2026/2026-12-16/2026-12-16-shot.jpg";
            QTRY_VERIFY(!backend.busy() && backend.photoModel()->rowCount() == 2);
            QTRY_VERIFY(!backend.catalogSaving());
            QCOMPARE(filesUnder(out), QStringList{"2026/2026-12-16/2026-12-16-shot.jpg"});
            QCOMPARE(sha256(copy), sha256(card + "/shot.jpg"));
            QVERIFY(backend.photoModel()->rowForPath(QFileInfo(copy).canonicalFilePath()) >= 0);
            QCOMPARE(backend.photoModel()->rowForPath(QFileInfo(card + "/shot.jpg").canonicalFilePath()), -1);
            // The copy's own source is never imported a second time.
            backend.scanWatchFolders();
            backend.scanWatchFolders();
            QTest::qWait(50);
            QTRY_VERIFY(!backend.busy());
            QCOMPARE(filesUnder(out), QStringList{"2026/2026-12-16/2026-12-16-shot.jpg"});
            QTRY_VERIFY(!backend.catalogSaving());
            QVERIFY(backend.catalogSaveError().isEmpty());
        }

        // Kept in the catalog: both watches come back, and their folders are watched again.
        {
            Backend backend;
            backend.watchFolderPart().setTiming(0, 0);
            backend.openCatalog(catalog);
            QTRY_VERIFY(!backend.busy());
            QCOMPARE(backend.watchFolders().size(), 2);
            const auto first = backend.watchFolders().at(0).toMap(), second = backend.watchFolders().at(1).toMap();
            QCOMPARE(first.value("id").toString(), tetherId);
            QCOMPARE(first.value("editPreset").toString(), QString("bright"));
            QCOMPARE(first.value("metadataPreset").toString(), QString("Agency"));
            QVERIFY(second.value("copy").toBool());
            QCOMPARE(second.value("destination").toString(), QFileInfo(out).canonicalFilePath());
            QCOMPARE(second.value("nameTemplate").toString(), QString("{date}-{name}"));
            QVERIFY(second.value("dateFolders").toBool());
            QCOMPARE(backend.watchFolderPart().watchedDirectories().size(), 2);

            // Removing a watch stops it: its folder is released, and a new file there isn't imported.
            QVERIFY(backend.removeWatchFolder(tetherId));
            QVERIFY(!backend.removeWatchFolder(tetherId));
            QCOMPARE(backend.watchFolders().size(), 1);
            QVERIFY(!backend.watchFolderPart().watchedDirectories().contains(QFileInfo(tether).canonicalFilePath()));
            QVERIFY(write(tether + "/later.png", pngBytes(Qt::yellow)));
            for (int i = 0; i < 3; ++i)
                backend.scanWatchFolders();
            QTest::qWait(50);
            QTRY_VERIFY(!backend.busy() && !backend.catalogSaving());
            QCOMPARE(backend.photoModel()->rowCount(), 2);
        }
        const auto loaded = loadCatalog(catalog);
        QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
        QCOMPARE(loaded.watchFolders.size(), 1);
        QCOMPARE(loaded.watchFolders.first().path, QFileInfo(card).canonicalFilePath());
    }

    // Issue #240: a watch whose preset was deleted imports nothing until it is back, rather than
    // importing without it; its state says so.
    void watchFolderWaitsForAMissingPreset() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray previous = qgetenv("XDG_CONFIG_HOME");
        const bool hadPrevious = qEnvironmentVariableIsSet("XDG_CONFIG_HOME");
        const auto restore = qScopeGuard([&] {
            hadPrevious ? qputenv("XDG_CONFIG_HOME", previous) : qunsetenv("XDG_CONFIG_HOME");
        });
        qputenv("XDG_CONFIG_HOME", dir.filePath("config").toUtf8());
        const auto agency = makeMetadataPreset("Agency", {{"city", "Aarhus"}});
        QVERIFY(agency);
        QVERIFY(saveMetadataPresets(metadataPresetsPath(), {*agency}).isEmpty());
        const QString tether = dir.filePath("tether");
        QVERIFY(QDir().mkpath(tether));
        Backend backend;
        backend.watchFolderPart().setTiming(0, 0);
        backend.openCatalog(dir.filePath("catalog.sqlite3"));
        QTRY_VERIFY(!backend.busy());
        QVERIFY(!backend.addWatchFolder(tether, false, {}, {}, false, {}, "Agency").isEmpty());
        QVERIFY(saveMetadataPresets(metadataPresetsPath(), {}).isEmpty());
        QImage image(30, 20, QImage::Format_RGB32);
        image.fill(Qt::green);
        QVERIFY(image.save(tether + "/new.png"));
        backend.scanWatchFolders();
        backend.scanWatchFolders();
        QTest::qWait(50);
        QCOMPARE(backend.photoModel()->rowCount(), 0);
        QCOMPARE(backend.watchFolders().first().toMap().value("state").toString(), QString("presetMissing"));
        QVERIFY(saveMetadataPresets(metadataPresetsPath(), {*agency}).isEmpty());
        backend.scanWatchFolders();
        QTRY_VERIFY(!backend.busy() && backend.photoModel()->rowCount() == 1);
        QCOMPARE(backend.watchFolders().first().toMap().value("state").toString(), QString("watching"));
    }

    void cancellingAWatchFolderCopyImportTriesItsFilesAgain() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString tether = dir.filePath("tether");
        const QString out = dir.filePath("out");
        QVERIFY(QDir().mkpath(tether));
        QVERIFY(QDir().mkpath(out));
        Backend backend;
        backend.watchFolderPart().setTiming(0, 0);
        backend.openCatalog(dir.filePath("catalog.sqlite3"));
        QTRY_VERIFY(!backend.busy());
        QVERIFY(!backend.addWatchFolder(tether, true, out, "{name}-watched").isEmpty());
        // The first copy import is cancelled as it starts, before the worker copies anything.
        bool cancelOnce = true;
        connect(&backend, &Backend::copyImportChanged, this, [&] {
            if (cancelOnce && backend.copyImportActive()) {
                cancelOnce = false;
                backend.cancelCopyImport();
            }
        });
        QSignalSpy finished(&backend, &Backend::copyImportFinished);
        QImage image(30, 20, QImage::Format_RGB32);
        image.fill(Qt::cyan);
        QVERIFY(image.save(tether + "/new.png"));
        backend.scanWatchFolders();
        backend.scanWatchFolders();
        QTRY_COMPARE(finished.size(), 1);
        QTRY_VERIFY(!backend.busy() && !backend.catalogSaving());
        QCOMPARE(finished.first(), (QList<QVariant>{0, 0, true}));
        QCOMPARE(backend.photoModel()->rowCount(), 0);
        QCOMPARE(filesUnder(out), QStringList{});
        // The file waits to be stable again, then is imported once.
        backend.scanWatchFolders();
        backend.scanWatchFolders();
        QTRY_COMPARE(finished.size(), 2);
        QTRY_VERIFY(!backend.busy() && !backend.catalogSaving());
        QCOMPARE(finished.last(), (QList<QVariant>{1, 0, false}));
        QCOMPARE(filesUnder(out), QStringList{"new-watched.png"});
        QCOMPARE(sha256(out + "/new-watched.png"), sha256(tether + "/new.png"));
        backend.scanWatchFolders();
        backend.scanWatchFolders();
        QTest::qWait(50);
        QCOMPARE(finished.size(), 2);
        QCOMPARE(backend.photoModel()->rowCount(), 1);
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
        backend.requestThumbnail(photoKey(backend.photoModel(), first));
        QVERIFY(!backend.thumbnail(0).isNull());
        backend.releaseThumbnail(photoKey(backend.photoModel(), first));

        backend.requestThumbnail(photoKey(backend.photoModel(), second));
        backend.releaseThumbnail(photoKey(backend.photoModel(), second));
        backend.requestThumbnail(photoKey(backend.photoModel(), third));
        QTRY_VERIFY(!backend.thumbnail(2).isNull());
        QCOMPARE(backend.thumbnail(2).pixelColor(5, 5), QColor(Qt::blue));
        QVERIFY(backend.thumbnail(1).isNull());
        QVERIFY(backend.thumbnail(0).isNull());
        QCOMPARE(updates.size(), 2);

        backend.releaseThumbnail(photoKey(backend.photoModel(), third));
        backend.requestThumbnail(photoKey(backend.photoModel(), second));
        QTRY_VERIFY(!backend.thumbnail(1).isNull());
        QCOMPARE(backend.thumbnail(1).pixelColor(5, 5), QColor(Qt::green));
        QVERIFY(backend.thumbnail(2).isNull());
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
        // These checks write files and verify them at once, so trust stamps without the settle window.
        fingerprint_testing::setSettleSeconds(0);
        const auto restore = qScopeGuard([] { fingerprint_testing::setSettleSeconds(2); });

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
            // With the settle window off, a rewrite inside one coarse kernel timestamp tick keeps the
            // old stamp. Give it a distinct modification time, as a real later edit would have.
            QFile rewritten(source);
            QVERIFY(rewritten.open(QIODevice::ReadWrite));
            QVERIFY(rewritten.setFileTime(QDateTime::currentDateTimeUtc().addSecs(30), QFileDevice::FileModificationTime));
        }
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
        // Accepting records the changed file's stamp with its fingerprint.
        QCOMPARE(readOfflinePreview(catalog, loadCatalog(catalog).photos.first().id).verified, fileStamp(source));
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

    void skipsRehashingOnlyWhileTheFileStampMatches() {
        // These checks write files and verify them at once, so trust stamps without the settle window.
        fingerprint_testing::setSettleSeconds(0);
        const auto restore = qScopeGuard([] { fingerprint_testing::setSettleSeconds(2); });

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto catalog = dir.filePath("catalog.sqlite3");
        const auto source = dir.filePath("original.bin");
        QVERIFY(write(source, QByteArray(4096, 'a')));
        const auto stampFile = [&](const QString &id) {
            const auto key = QCryptographicHash::hash(id.toUtf8(), QCryptographicHash::Sha256).toHex();
            return QDir(catalog + ".previews").filePath(QString::fromLatin1(key) + ".verified");
        };
        const auto matches = [&] {
            QFileInfo info(source);
            info.stat();
            const auto cached = readOfflinePreview(catalog, "photo");
            return originalMatches(catalog, "photo", cached.fingerprint, cached.verified, info);
        };
        const auto setModified = [&](const QDateTime &time) {
            QFile file(source);
            return file.open(QIODevice::ReadWrite) && file.setFileTime(time, QFileDevice::FileModificationTime);
        };

        // A record in the format written before stamps existed: fingerprint and preview only.
        const auto fingerprint = fingerprintFile(QFileInfo(source), [] { return false; });
        QCOMPARE(fingerprint.digest.size(), 32);
        QImage image(8, 8, QImage::Format_RGB32);
        image.fill(Qt::green);
        saveOfflinePreview(catalog, "photo", {fingerprint.digest, image});
        QVERIFY(!readOfflinePreview(catalog, "photo").verified.isValid());

        // It needs one full hash, after which the same file is trusted from its stamp.
        auto hashes = fingerprint_testing::hashCount();
        QVERIFY(matches());
        QCOMPARE(fingerprint_testing::hashCount(), hashes + 1);
        QVERIFY(matches());
        QVERIFY(matches());
        QCOMPARE(fingerprint_testing::hashCount(), hashes + 1);
        QVERIFY(QFileInfo::exists(stampFile("photo")));

        // The stamp persists for a new process.
        fingerprint_testing::forgetVerified();
        QCOMPARE(readOfflinePreview(catalog, "photo").verified, fingerprint.stamp);
        QVERIFY(matches());
        QCOMPARE(fingerprint_testing::hashCount(), hashes + 1);

        // Touching the file forces a full check, which records the new stamp.
        QVERIFY(setModified(QDateTime::currentDateTimeUtc().addSecs(5)));
        QVERIFY(matches());
        QCOMPARE(fingerprint_testing::hashCount(), hashes + 2);
        QVERIFY(matches());
        QCOMPARE(fingerprint_testing::hashCount(), hashes + 2);

        // A same-size rewrite with a new modification time is detected and never recorded.
        QVERIFY(write(source, QByteArray(4096, 'b')));
        QVERIFY(setModified(QDateTime::currentDateTimeUtc().addSecs(10)));
        hashes = fingerprint_testing::hashCount();
        QVERIFY(!matches());
        QVERIFY(!matches());
        QCOMPARE(fingerprint_testing::hashCount(), hashes + 2);
        fingerprint_testing::forgetVerified();
        QVERIFY(!matches());

        // A stamp file left from another fingerprint is ignored.
        const auto changed = fingerprintFile(QFileInfo(source), [] { return false; });
        saveOfflinePreview(catalog, "photo", {changed.digest, image});
        QVERIFY(!readOfflinePreview(catalog, "photo").verified.isValid());
        QVERIFY(matches());
        QCOMPARE(readOfflinePreview(catalog, "photo").verified, changed.stamp);

        // A copy import reports the stamp of the copy whose bytes it verified.
        QVERIFY(QDir(dir.path()).mkdir("copies"));
        FileStamp copiedStamp;
        QFileInfo info(source);
        info.stat();
        const auto copied = copyImportFile(info, dir.filePath("copies"), {}, [] { return false; }, {}, &copiedStamp);
        QVERIFY(!copied.isEmpty());
        QVERIFY(copiedStamp.isValid());
        QCOMPARE(copiedStamp, fileStamp(copied));
        QVERIFY(copiedStamp != changed.stamp);
    }

    void trustsStampsOnlyAfterTheSettleWindow() {
        // On filesystems with coarse timestamps, a write in the same tick as a verification keeps
        // the old stamp, so a file modified within the settle window must be hashed on every check.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto catalog = dir.filePath("catalog.sqlite3");
        const auto source = dir.filePath("original.bin");
        {
            QFile file(source);
            QVERIFY(file.open(QIODevice::WriteOnly));
            QVERIFY(file.write(QByteArray(4096, 'a')) == 4096);
        }
        {
            // A modification time ahead of the clock is never settled, however slowly the test runs.
            QFile file(source);
            QVERIFY(file.open(QIODevice::ReadWrite));
            QVERIFY(file.setFileTime(QDateTime::currentDateTimeUtc().addSecs(60), QFileDevice::FileModificationTime));
        }
        const auto fingerprint = fingerprintFile(QFileInfo(source), [] { return false; });
        QImage image(8, 8, QImage::Format_RGB32);
        image.fill(Qt::green);
        saveOfflinePreview(catalog, "photo", {fingerprint.digest, image});
        const auto matches = [&] {
            QFileInfo info(source);
            info.stat();
            const auto cached = readOfflinePreview(catalog, "photo");
            return originalMatches(catalog, "photo", cached.fingerprint, cached.verified, info);
        };
        fingerprint_testing::forgetVerified();
        auto hashes = fingerprint_testing::hashCount();
        QVERIFY(matches());
        QVERIFY(matches());
        QCOMPARE(fingerprint_testing::hashCount(), hashes + 2);
        QVERIFY(!readOfflinePreview(catalog, "photo").verified.isValid());

        // Once the modification time is safely in the past, the stamp is recorded and trusted.
        {
            QFile file(source);
            QVERIFY(file.open(QIODevice::ReadWrite));
            QVERIFY(file.setFileTime(QDateTime::currentDateTimeUtc().addSecs(-60), QFileDevice::FileModificationTime));
        }
        hashes = fingerprint_testing::hashCount();
        QVERIFY(matches());
        QVERIFY(matches());
        QCOMPARE(fingerprint_testing::hashCount(), hashes + 1);
        QVERIFY(readOfflinePreview(catalog, "photo").verified.isValid());
    }

    void reopensUnchangedOriginalsWithoutHashing() {
        // These checks write files and verify them at once, so trust stamps without the settle window.
        fingerprint_testing::setSettleSeconds(0);
        const auto restore = qScopeGuard([] { fingerprint_testing::setSettleSeconds(2); });

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto catalog = dir.filePath("catalog.sqlite3");
        const auto first = dir.filePath("first.png");
        const auto second = dir.filePath("second.png");
        QImage image(40, 24, QImage::Format_RGB32);
        image.fill(Qt::cyan);
        QVERIFY(image.save(first));
        image.fill(Qt::red);
        QVERIFY(image.save(second));
        {
            Backend backend;
            backend.openCatalog(catalog, {QUrl::fromLocalFile(first), QUrl::fromLocalFile(second)});
            QTRY_VERIFY(backend.sourceReady() && !backend.busy() && !backend.catalogSaving());
            QTRY_COMPARE(backend.photoModel()->rowCount(), 2);
        }
        // Import recorded each file's stamp, so a reopened catalog and repeated selection read no file
        // just to check it.
        fingerprint_testing::forgetVerified();
        const auto hashes = fingerprint_testing::hashCount();
        {
            Backend backend;
            backend.openCatalog(catalog);
            QTRY_VERIFY(backend.sourceReady() && !backend.busy());
            for (int round = 0; round < 3; ++round) {
                for (int index : {1, 0}) {
                    backend.select(index);
                    QTRY_VERIFY(backend.sourceReady() && backend.selected() == index);
                }
            }
            QCOMPARE(fingerprint_testing::hashCount(), hashes);
            // Selecting queues a catalog save. Destroying the backend drops a save still queued behind
            // one in flight, so wait for the final selection to be stored before reopening.
            QTRY_VERIFY(!backend.catalogSaving());
        }
        // Rewriting the selected file in place is still found on the next load.
        image.fill(Qt::magenta);
        QVERIFY(image.save(first));
        {
            // With the settle window off, a rewrite inside one coarse kernel timestamp tick keeps the
            // old stamp. Give it a distinct modification time, as a real later edit would have.
            QFile rewritten(first);
            QVERIFY(rewritten.open(QIODevice::ReadWrite));
            QVERIFY(rewritten.setFileTime(QDateTime::currentDateTimeUtc().addSecs(30), QFileDevice::FileModificationTime));
        }
        Backend backend;
        backend.openCatalog(catalog);
        QTRY_VERIFY(!backend.busy());
        QCOMPARE(backend.selected(), 0);
        QTRY_VERIFY(backend.sourceMissing());
        QVERIFY(backend.sourceChanged());
    }

    // Issue #244: with every original's stamp unchanged, opening photos and loading their thumbnails,
    // the compare pair, the side pane, and 1:1 detail hashes no file, and no photo is decoded and no
    // preview developed on the GUI thread. A record without a stamp (from before #85) costs one hash,
    // once. Each stage's hashes are logged, as the handoff's audit records them.
    void loadsUnchangedOriginalsWithoutHashingOrDecodingOnTheGuiThread() {
        fingerprint_testing::setSettleSeconds(0);
        const auto restore = qScopeGuard([] { fingerprint_testing::setSettleSeconds(2); });
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto catalog = dir.filePath("catalog.sqlite3");
        QList<QUrl> urls;
        for (const QColor color : {QColor(Qt::cyan), QColor(Qt::red), QColor(Qt::green)}) {
            QImage image(400, 300, QImage::Format_RGB32);
            image.fill(color);
            urls.append(QUrl::fromLocalFile(dir.filePath(color.name().mid(1) + ".png")));
            QVERIFY(image.save(urls.last().toLocalFile()));
        }
        // A JPEG large enough to be decoded scaled for its preview and thumbnail.
        QImage large(3000, 2000, QImage::Format_RGB32);
        large.fill(qRgb(120, 90, 60));
        urls.append(QUrl::fromLocalFile(dir.filePath("large.jpg")));
        QVERIFY(large.save(urls.last().toLocalFile(), "JPEG", 90));
        {
            Backend backend;
            backend.openCatalog(catalog, urls);
            QTRY_VERIFY(backend.sourceReady() && !backend.busy() && !backend.catalogSaving());
            QTRY_COMPARE(backend.photoModel()->rowCount(), 4);
        }

        // Where decodes and renders run.
        static QThread *gui = nullptr;
        static std::atomic<int> guiDecodes{0}, workerDecodes{0};
        gui = QThread::currentThread();
        guiDecodes = workerDecodes = 0;
        const auto previous = photo_io_testing::setDecodeObserver([](const QString &) {
            ++(QThread::currentThread() == gui ? guiDecodes : workerDecodes);
        });
        std::atomic<int> guiRenders{0}, workerRenders{0};
        edit_session_testing::setRenderHook([&] { ++(QThread::currentThread() == gui ? guiRenders : workerRenders); });
        const auto unhook = qScopeGuard([previous] {
            photo_io_testing::setDecodeObserver(previous);
            edit_session_testing::setRenderHook({});
        });

        // Runs every load path in a new process (as far as the stamps are concerned), returning the
        // full hashes each stage took.
        const auto loadEverything = [&]() -> QStringList {
            fingerprint_testing::forgetVerified();
            QStringList stages;
            auto hashes = fingerprint_testing::hashCount();
            const auto stage = [&](const QString &name) {
                stages.append(QString("%1 %2").arg(name).arg(fingerprint_testing::hashCount() - hashes));
                hashes = fingerprint_testing::hashCount();
            };
            Backend backend;
            backend.openCatalog(catalog);
            [&] { QTRY_VERIFY(backend.sourceReady() && !backend.busy() && backend.previewReady()); }();
            stage("open");
            QStringList keys;
            for (int row = 0; row < 4; ++row)
                keys.append(backend.photoModel()->index(row, 0).data(PhotoListModel::KeyRole).toString());
            for (const auto &key : keys)
                backend.requestThumbnail(key);
            [&] {
                QTRY_VERIFY(!backend.thumbnail(0).isNull() && !backend.thumbnail(1).isNull() &&
                            !backend.thumbnail(2).isNull() && !backend.thumbnail(3).isNull());
            }();
            stage("thumbnails");
            backend.setCompareKeys({keys[1], keys[3]});
            [&] { QTRY_VERIFY(!backend.compareLoading() && !backend.comparePreview(1).isNull()); }();
            stage("compare");
            [&] {
                QVERIFY(backend.setSideView(1));
                QTRY_VERIFY(backend.sideReady());
            }();
            stage("side");
            for (const bool original : {false, true}) {
                backend.setDetailZoom(true, original);
                [&] { QTRY_VERIFY(backend.detailReady()); }();
            }
            backend.setDetailZoom(false, false);
            stage("detail");
            for (const int row : {3, 1, 0}) {
                backend.select(row);
                [&] { QTRY_VERIFY(backend.selected() == row && backend.sourceReady() && backend.previewReady()); }();
            }
            backend.adjust(Adjustments::Exposure, 30);
            backend.finishAdjustment();
            [&] { QTRY_VERIFY(!backend.previewRendering() && !backend.catalogSaving()); }();
            stage("select-and-edit");
            return stages;
        };

        // Every stamp recorded at import: nothing is hashed anywhere.
        const QStringList unchanged = loadEverything();
        qInfo().noquote() << "Full hashes with stamps unchanged:" << unchanged.join(", ");
        QCOMPARE(unchanged, (QStringList{"open 0", "thumbnails 0", "compare 0", "side 0", "detail 0",
                                         "select-and-edit 0"}));

        // Records from before stamps existed (#85): one hash for each photo the first time anything
        // loads it, after which its stamp is recorded and trusted.
        for (int row = 0; row < 4; ++row) {
            const QString id = loadCatalog(catalog).photos[row].id;
            const auto key = QCryptographicHash::hash(id.toUtf8(), QCryptographicHash::Sha256).toHex();
            QVERIFY(QFile::remove(QDir(catalog + ".previews").filePath(QString::fromLatin1(key) + ".verified")));
        }
        const QStringList legacy = loadEverything();
        qInfo().noquote() << "Full hashes with no stamp recorded:" << legacy.join(", ");
        int total = 0;
        for (const auto &entry : legacy)
            total += entry.section(' ', 1).toInt();
        QCOMPARE(total, 4);
        QCOMPARE(loadEverything(), unchanged);

        QCOMPARE(guiDecodes.load(), 0);
        QVERIFY(workerDecodes.load() > 0);
        QCOMPARE(guiRenders.load(), 0);
        QVERIFY(workerRenders.load() > 0);
    }

    // Issue #244: the preview develops on a worker. An edit returns at once while the render runs; edits
    // made meanwhile coalesce into one render of the latest; a render they overtook is never shown.
    void previewRendersOffTheGuiThreadAndDropsStaleResults() {
        QTemporaryDir dir;
        QImage image(300, 200, QImage::Format_RGB32);
        image.fill(qRgb(100, 110, 120));
        const QString png = dir.filePath("photo.png");
        QVERIFY(image.save(png));
        Backend backend;
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(png)});
        QTRY_VERIFY(backend.sourceReady() && !backend.busy() && !backend.previewRendering() && backend.previewReady());
        const QImage unedited = backend.preview();

        // A gate holding each render on its worker; waits are bounded so a mistake fails, not hangs.
        struct Gate {
            std::mutex lock;
            std::condition_variable opened;
            bool open = false;
            int waiting = 0;
            QList<QThread *> threads;
        };
        auto gate = std::make_shared<Gate>();
        edit_session_testing::setRenderHook([gate] {
            std::unique_lock lock(gate->lock);
            gate->threads.append(QThread::currentThread());
            ++gate->waiting;
            gate->opened.wait_for(lock, std::chrono::seconds(5), [&] { return gate->open; });
            --gate->waiting;
        });
        const auto unhook = qScopeGuard([gate] {
            {
                std::lock_guard lock(gate->lock);
                gate->open = true;
            }
            gate->opened.notify_all();
            edit_session_testing::setRenderHook({});
        });
        QSignalSpy rendered(&backend, &Backend::previewChanged);
        const int revision = backend.shownRevision();

        QElapsedTimer timer;
        timer.start();
        backend.adjust(Adjustments::Exposure, 10);
        backend.adjust(Adjustments::Exposure, 20);
        backend.adjust(Adjustments::Exposure, 30);
        // Nothing waited for the held render.
        QVERIFY2(timer.elapsed() < 2000, qPrintable(QString::number(timer.elapsed())));
        QCOMPARE(backend.values().at(Adjustments::Exposure).toInt(), 30);
        QVERIFY(backend.previewRendering());
        QTRY_COMPARE(gate->waiting, 1);
        // The views still show the last render, unchanged.
        QCOMPARE(backend.shownRevision(), revision);
        {
            const auto shown = backend.shownRendersOnly();
            QCOMPARE(backend.preview(), unedited);
        }
        QVERIFY(rendered.isEmpty());

        {
            std::lock_guard lock(gate->lock);
            gate->open = true;
        }
        gate->opened.notify_all();
        QTRY_VERIFY(!backend.previewRendering());
        // The first render (Exposure 10) was overtaken and dropped; the next rendered the latest edits.
        QCOMPARE(rendered.size(), 1);
        QCOMPARE(backend.shownRevision(), revision + 1);
        QCOMPARE(gate->threads.size(), 2);
        for (QThread *thread : std::as_const(gate->threads))
            QVERIFY(thread != QThread::currentThread());
        Adjustments edits;
        edits.values[Adjustments::Exposure] = 30;
        QCOMPARE(backend.preview(), developPhoto(unedited, edits));
        backend.finishAdjustment();
        QTRY_VERIFY(!backend.previewRendering() && !backend.catalogSaving());
    }

    // Issue #273: the 1:1 spot view, as the views ask for it (within shownRendersOnly, as the photo
    // provider reads), is made on a worker, one at a time, never on the GUI thread. A view of a
    // threshold or an image replaced meanwhile is dropped, the view held meanwhile is one of the same
    // place, and the pixels are spotview's own.
    void detailSpotViewIsMadeOffTheGuiThreadAndDropsStaleResults() {
        QTemporaryDir dir;
        QImage source(600, 400, QImage::Format_RGB32);
        for (int y = 0; y < source.height(); ++y)
            for (int x = 0; x < source.width(); ++x)
                source.setPixel(x, y, (x / 4 + y / 4) % 2 ? qRgb(90, 110, 150) : qRgb(60 + x / 8, 80 + y / 8, 120));
        const QString png = dir.filePath("photo.png");
        QVERIFY(source.save(png));
        Backend backend;
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(png)});
        QTRY_VERIFY(backend.sourceReady() && !backend.busy() && !backend.previewRendering());
        backend.setDetailZoom(true, false);
        QTRY_VERIFY(backend.detailReady() && !backend.detailDeveloping());
        const QImage detail = backend.detailImage();
        QCOMPARE(detail.size(), QSize(600, 400));

        auto gate = std::make_shared<OverlayGate>();
        edit_session_testing::setOverlayHook([gate](const char *what) { gate->enter(what); });
        const auto unhook = qScopeGuard([gate] {
            gate->setOpen(true);
            edit_session_testing::setOverlayHook({});
        });
        QSignalSpy ready(&backend, &Backend::overlayChanged);
        const auto shown = [&](int threshold) {
            const auto noWait = backend.shownRendersOnly();
            return backend.detailSpotView(threshold);
        };

        // Nothing is held yet, and nothing is made here; the threshold moves on while 30 is made, so
        // 30 is dropped and 80 is made next.
        gate->setOpen(false);
        QElapsedTimer timer;
        timer.start();
        QVERIFY(shown(30).isNull());
        QVERIFY(backend.overlaysWorking());
        QTRY_COMPARE(gate->waiting(), 1);
        QVERIFY(shown(80).isNull());
        QVERIFY2(timer.elapsed() < 2000, qPrintable(QString::number(timer.elapsed())));
        QVERIFY(ready.isEmpty());
        gate->setOpen(true);
        QTRY_VERIFY(!backend.overlaysWorking());
        QCOMPARE(ready.size(), 1);
        const QImage eighty = spotview::visualize(detail, 80);
        QCOMPARE(shown(80), eighty);
        QCOMPARE(gate->workers(), (QStringList{"detailSpots", "detailSpots"}));
        QVERIFY(spotview::visualize(detail, 30) != eighty);

        // An edit that keeps the frame brings a new 1:1 image while 70 is made of the last: the view
        // held meanwhile is the last image's, and the view made for it is dropped for the new one's.
        gate->setOpen(false);
        QCOMPARE(shown(70), eighty);
        QTRY_COMPARE(gate->waiting(), 1);
        const int detailRevision = backend.detailRevision();
        backend.adjust(Adjustments::Exposure, 30);
        backend.finishAdjustment();
        QTRY_VERIFY(backend.detailRevision() > detailRevision && backend.detailReady() && !backend.detailDeveloping());
        const QImage edited = backend.detailImage();
        QCOMPARE(shown(70), eighty);
        const int kept = ready.size();
        gate->setOpen(true);
        QTRY_VERIFY(!backend.overlaysWorking());
        QCOMPARE(ready.size(), kept + 1);
        QCOMPARE(shown(70), spotview::visualize(edited, 70));
        QCOMPARE(gate->workers().size(), 4);

        // Released (Visualize spots off) while one is made: it isn't held again when it finishes.
        gate->setOpen(false);
        QCOMPARE(shown(20), spotview::visualize(edited, 70));
        QTRY_COMPARE(gate->waiting(), 1);
        backend.releaseSpotViews();
        QVERIFY(!backend.spotViewsHeld());
        gate->setOpen(true);
        QTRY_VERIFY(!backend.overlaysWorking());
        QVERIFY(!backend.spotViewsHeld());

        // A new frame: nothing of the last image's place is shown over the new one.
        QVERIFY(shown(70).isNull());
        QTRY_VERIFY(!backend.overlaysWorking());
        QVERIFY(backend.spotViewsHeld());
        backend.rotate(true);
        QVERIFY(shown(70).isNull());
        QTRY_VERIFY(backend.detailReady() && !backend.detailDeveloping());
        QCOMPARE(backend.detailImage().size(), QSize(400, 600));
        QVERIFY(shown(70).isNull());
        QTRY_VERIFY(!backend.overlaysWorking());
        QCOMPARE(shown(70), spotview::visualize(backend.detailImage(), 70));

        // The threshold held asked for again while another is made (issue #273 review): the view held
        // is the one wanted, so the other, when it finishes, is dropped rather than shown over it.
        QVERIFY(!shown(80).isNull());
        QTRY_VERIFY(!backend.overlaysWorking());
        const QImage heldEighty = spotview::visualize(backend.detailImage(), 80);
        QCOMPARE(shown(80), heldEighty);
        gate->setOpen(false);
        QCOMPARE(shown(30), heldEighty);
        QTRY_COMPARE(gate->waiting(), 1);
        QCOMPARE(shown(80), heldEighty);
        const int beforeThirty = ready.size();
        gate->setOpen(true);
        QTRY_VERIFY(!backend.overlaysWorking());
        QCOMPARE(gate->waiting(), 0);
        QCOMPARE(ready.size(), beforeThirty);
        QCOMPARE(shown(80), heldEighty);
        QVERIFY(!backend.overlaysWorking());

        // Read directly, it is made at once, as before.
        QCOMPARE(backend.detailSpotView(45), spotview::visualize(backend.detailImage(), 45));
        QCOMPARE(gate->gui(), QStringList{"detailSpots"});
        QTRY_VERIFY(!backend.previewRendering() && !backend.catalogSaving());
    }

    // Issue #273: the photo without masks, which a range mask's overlay, a color sample, and a
    // selection read (maskBase), is made on a worker and kept for the photo as it is. The views never
    // develop it on the GUI thread; a sample finds it ready, or waits for the worker making it; one
    // made for edits replaced meanwhile is dropped; and the overlay and the sample are those the GUI
    // thread made before.
    void maskBaseIsMadeOffTheGuiThreadAndDropsStaleResults() {
        QTemporaryDir dir;
        QImage source(300, 200, QImage::Format_RGB32);
        for (int y = 0; y < source.height(); ++y)
            for (int x = 0; x < source.width(); ++x)
                source.setPixel(x, y, x >= 30 && x < 90 && y >= 30 && y < 90 ? qRgb(200, 40, 40)
                                      : x >= 200 && x < 260 && y >= 110 && y < 170
                                          ? qRgb(40, 50, 210)
                                          : qRgb(60 + x / 3, 60 + x / 3, 60 + x / 3));
        const QString png = dir.filePath("photo.png");
        QVERIFY(source.save(png));
        Backend backend;
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(png)});
        QTRY_VERIFY(backend.sourceReady() && !backend.busy() && !backend.previewRendering() && backend.previewReady());
        const auto settled = [&] { QTRY_VERIFY(!backend.previewRendering() && !backend.overlaysWorking()); };
        QCOMPARE(backend.addMask(4), 0);
        QCOMPARE(backend.addMask(3), 1);
        QVERIFY(backend.setMaskRange(1, 0, 40));
        backend.finishAdjustment();
        settled();
        const QPointF red(0.2, 0.3);
        const auto samples = [&] { return backend.masks()[0].toMap().value("samples").toList(); };
        const auto shownOverlay = [&](int index) {
            const auto noWait = backend.shownRendersOnly();
            return backend.maskOverlay(index);
        };

        auto gate = std::make_shared<OverlayGate>();
        edit_session_testing::setOverlayHook([gate](const char *what) { gate->enter(what); });
        const auto unhook = qScopeGuard([gate] {
            gate->setOpen(true);
            edit_session_testing::setOverlayHook({});
        });

        // Read directly, as before: made here, at once. These are the pixels and the sample to match.
        QVERIFY(!backend.maskBaseReady());
        const QImage overlay = backend.maskOverlay(1);
        QCOMPARE(overlay.size(), backend.preview().size());
        QCOMPARE(gate->gui(), QStringList{"maskBase"});
        QVERIFY(backend.maskBaseReady());
        QCOMPARE(backend.sampleMaskColor(0, red.x(), red.y(), false), 0);
        const QVariantList sampled = samples();
        QCOMPARE(sampled.size(), 1);
        // The base kept is read, not developed again; a mask's own edits don't change it.
        QCOMPARE(gate->gui().size(), 1);
        QVERIFY(backend.maskBaseReady());
        backend.undo();
        QVERIFY(samples().isEmpty());
        settled();

        // Another exposure: what was kept isn't the photo as it is now. As the view asks for the
        // overlay, the one held for the same place shows, and the base is made on a worker.
        QSignalSpy ready(&backend, &Backend::overlayChanged);
        backend.adjust(Adjustments::Exposure, 20);
        backend.finishAdjustment();
        QTRY_VERIFY(!backend.previewRendering());
        QVERIFY(!backend.maskBaseReady());
        QCOMPARE(shownOverlay(1), overlay);
        settled();
        QCOMPARE(ready.size(), 1);
        QVERIFY(backend.maskBaseReady());
        QCOMPARE(gate->workers(), QStringList{"maskBase"});

        // Back to the first exposure: made on a worker again, the overlay and a sample are the ones the
        // GUI thread made.
        backend.undo();
        QTRY_VERIFY(!backend.previewRendering());
        QVERIFY(!backend.maskBaseReady());
        backend.prepareMaskBase();
        settled();
        QVERIFY(backend.maskBaseReady());
        QCOMPARE(shownOverlay(1), overlay);
        QCOMPARE(backend.sampleMaskColor(0, red.x(), red.y(), false), 0);
        QCOMPARE(samples(), sampled);
        QCOMPARE(gate->gui().size(), 1);
        QCOMPARE(gate->workers(), (QStringList{"maskBase", "maskBase"}));
        backend.undo();
        settled();

        // Edits replaced while the base is made: the one made for them is dropped, never kept over
        // the newer one, which is made next.
        gate->setOpen(false);
        backend.adjust(Adjustments::Exposure, 30);
        backend.finishAdjustment();
        QTRY_VERIFY(!backend.previewRendering());
        backend.prepareMaskBase();
        QTRY_COMPARE(gate->waiting(), 1);
        backend.adjust(Adjustments::Exposure, 40);
        backend.finishAdjustment();
        QTRY_VERIFY(!backend.previewRendering());
        backend.prepareMaskBase();
        QVERIFY(!backend.maskBaseReady());
        const int before = ready.size();
        gate->setOpen(true);
        settled();
        QCOMPARE(ready.size(), before + 1);
        QVERIFY(backend.maskBaseReady());
        QCOMPARE(gate->workers().size(), 4);

        // A sample taken while the base for the photo as it is is being made waits for that worker,
        // and develops nothing on the GUI thread.
        gate->setOpen(false);
        backend.adjust(Adjustments::Exposure, 50);
        backend.finishAdjustment();
        QTRY_VERIFY(!backend.previewRendering());
        backend.prepareMaskBase();
        QTRY_COMPARE(gate->waiting(), 1);
        {
            std::thread opener([gate] {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                gate->setOpen(true);
            });
            // Joined however the comparison ends, as a failed one returns.
            const auto joined = qScopeGuard([&opener] { opener.join(); });
            QCOMPARE(backend.sampleMaskColor(0, red.x(), red.y(), false), 0);
        }
        QCOMPARE(samples().size(), 1);
        QCOMPARE(gate->gui().size(), 1);
        QCOMPARE(gate->workers().size(), 5);
        QVERIFY(backend.maskBaseReady());
        settled();

        // A view whose ask for the overlay waits for the base (it got the overlay held) is told once a
        // sample takes the worker's result over, though that worker is disconnected; after this read
        // returns, not within it. The overlay it asks for then is made from the base kept.
        gate->setOpen(false);
        backend.adjust(Adjustments::Exposure, 60);
        backend.finishAdjustment();
        QTRY_VERIFY(!backend.previewRendering());
        QVERIFY(!backend.maskBaseReady());
        QVERIFY(!shownOverlay(1).isNull());
        QTRY_COMPARE(gate->waiting(), 1);
        const int asked = ready.size();
        {
            std::thread releaser([gate] {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                gate->setOpen(true);
            });
            const auto joined = qScopeGuard([&releaser] { releaser.join(); });
            QCOMPARE(backend.sampleMaskColor(0, red.x(), red.y(), false), 0);
        }
        QCOMPARE(ready.size(), asked);
        QTRY_COMPARE(ready.size(), asked + 1);
        QVERIFY(backend.maskBaseReady());
        QCOMPARE(gate->gui().size(), 1);
        QCOMPARE(gate->workers().size(), 6);
        // The overlay made from the base taken over is the one the GUI thread develops for these edits
        // in a session of its own, which keeps nothing from this one.
        const QImage taken = shownOverlay(1);
        settled();
        QTRY_VERIFY(!backend.catalogSaving());
        QTemporaryDir otherDir;
        Backend reference;
        reference.openCatalog(otherDir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(png)});
        QTRY_VERIFY(reference.sourceReady() && !reference.busy() && !reference.previewRendering() &&
                    reference.previewReady());
        QCOMPARE(reference.addMask(4), 0);
        QCOMPARE(reference.addMask(3), 1);
        QVERIFY(reference.setMaskRange(1, 0, 40));
        reference.adjust(Adjustments::Exposure, 60);
        reference.finishAdjustment();
        QCOMPARE(reference.values(), backend.values());
        const QImage expected = reference.maskOverlay(1);
        QCOMPARE(expected.size(), taken.size());
        QCOMPARE(taken, expected);
        QVERIFY(taken != overlay);
        QTRY_VERIFY(!reference.previewRendering() && !reference.catalogSaving());
    }

    // Issue #273 review: a click's color sample (pickMaskColor, as MaskOverlay.qml takes it) never
    // develops or waits on the GUI thread. When maskBase isn't kept, it is made on a worker, a view
    // waiting for a range overlay is told, and the sample taken then is the one sampleMaskColor takes;
    // a click whose edits change meanwhile is dropped.
    void maskColorPickIsTakenOffTheGuiThreadAndDroppedWhenStale() {
        QTemporaryDir dir;
        QImage source(300, 200, QImage::Format_RGB32);
        for (int y = 0; y < source.height(); ++y)
            for (int x = 0; x < source.width(); ++x)
                source.setPixel(x, y, x >= 30 && x < 90 && y >= 30 && y < 90
                                          ? qRgb(200, 40, 40)
                                          : qRgb(60 + x / 3, 60 + x / 3, 60 + x / 3));
        const QString png = dir.filePath("photo.png");
        QVERIFY(source.save(png));
        Backend backend;
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(png)});
        QTRY_VERIFY(backend.sourceReady() && !backend.busy() && !backend.previewRendering() && backend.previewReady());
        const auto settled = [&] { QTRY_VERIFY(!backend.previewRendering() && !backend.overlaysWorking()); };
        QCOMPARE(backend.addMask(4), 0);
        QCOMPARE(backend.addMask(3), 1);
        QVERIFY(backend.setMaskRange(1, 0, 40));
        backend.finishAdjustment();
        settled();
        const QPointF red(0.2, 0.3);
        const auto samples = [&] { return backend.masks()[0].toMap().value("samples").toList(); };
        const auto exposure = [&](int value) {
            backend.adjust(Adjustments::Exposure, value);
            backend.finishAdjustment();
            QTRY_VERIFY(!backend.previewRendering());
        };

        // The sample to match, taken directly on the GUI thread at another exposure. Undone with that
        // exposure, the base kept is made again for the first one, so the exposure redone misses it.
        exposure(20);
        QCOMPARE(backend.sampleMaskColor(0, red.x(), red.y(), false), 0);
        const QVariantList sampled = samples();
        QCOMPARE(sampled.size(), 1);
        backend.undo();
        backend.undo();
        QVERIFY(samples().isEmpty());
        backend.prepareMaskBase();
        settled();
        backend.redo();
        QTRY_VERIFY(!backend.previewRendering());
        QVERIFY(!backend.maskBaseReady());

        auto gate = std::make_shared<OverlayGate>();
        edit_session_testing::setOverlayHook([gate](const char *what) { gate->enter(what); });
        const auto unhook = qScopeGuard([gate] {
            gate->setOpen(true);
            edit_session_testing::setOverlayHook({});
        });
        QSignalSpy ready(&backend, &Backend::overlayChanged);

        // A view asks for the range overlay, then a click picks: neither develops nor waits here.
        gate->setOpen(false);
        QElapsedTimer timer;
        timer.start();
        {
            const auto noWait = backend.shownRendersOnly();
            backend.maskOverlay(1);
        }
        QCOMPARE(backend.pickMaskColor(0, red.x(), red.y(), false), 2);
        QVERIFY2(timer.elapsed() < 2000, qPrintable(QString::number(timer.elapsed())));
        QVERIFY(samples().isEmpty());
        QTRY_COMPARE(gate->waiting(), 1);
        QVERIFY(ready.isEmpty());
        gate->setOpen(true);
        QTRY_COMPARE(samples().size(), 1);
        QCOMPARE(samples(), sampled);
        QTRY_COMPARE(ready.size(), 1);
        settled();
        QCOMPARE(gate->workers(), QStringList{"maskBase"});
        QVERIFY(gate->gui().isEmpty());

        // With the base kept, a click samples at once.
        backend.undo();
        QVERIFY(samples().isEmpty());
        QVERIFY(backend.maskBaseReady());
        QCOMPARE(backend.pickMaskColor(0, red.x(), red.y(), false), 0);
        QCOMPARE(samples(), sampled);
        backend.undo();
        settled();

        // Another exposure while the click's base is made: the click is dropped, though nothing else
        // asks for the base of the edits as they are now.
        gate->setOpen(false);
        exposure(30);
        QCOMPARE(backend.pickMaskColor(0, red.x(), red.y(), false), 2);
        QTRY_COMPARE(gate->waiting(), 1);
        exposure(40);
        gate->setOpen(true);
        settled();
        QVERIFY(samples().isEmpty());

        // Another mask's edit, which leaves the base the click waits for as it was: kept, but the click
        // is dropped all the same.
        gate->setOpen(false);
        exposure(50);
        QCOMPARE(backend.pickMaskColor(0, red.x(), red.y(), false), 2);
        QTRY_COMPARE(gate->waiting(), 1);
        QVERIFY(backend.setMaskRange(1, 0, 50));
        backend.finishAdjustment();
        gate->setOpen(true);
        settled();
        QVERIFY(backend.maskBaseReady());
        QVERIFY(samples().isEmpty());
        QCOMPARE(gate->workers().size(), 3);
        QVERIFY(gate->gui().isEmpty());
        QTRY_VERIFY(!backend.catalogSaving());
    }

    // A swapping look's .cube text, and a photo mostly red: through the look it turns blue.
    static QByteArray swapCube(const QByteArray &title) {
        QByteArray cube = "TITLE \"" + title + "\"\nLUT_3D_SIZE 2\n";
        for (int i = 0; i < 8; ++i)
            cube += QByteArray::number(i >> 2 & 1) + ' ' + QByteArray::number(i >> 1 & 1) + ' ' +
                    QByteArray::number(i & 1) + '\n';
        return cube;
    }
    static QImage mostlyRed() {
        QImage source(120, 80, QImage::Format_RGB32);
        for (int y = 0; y < source.height(); ++y)
            for (int x = 0; x < source.width(); ++x)
                source.setPixel(x, y, x < 90 ? qRgb(210, 40, 30) : qRgb(60 + x, 60 + x, 60 + x));
        return source;
    }

    // Issue #273 review: taking the open photo's look out of the store, or adding it back, makes the
    // photo without masks again, though its edits and decoded preview stay the same; one a worker was
    // making through the look as it was is dropped.
    void maskBaseIsMadeAgainWhenTheLookStoreChanges() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray previous = qgetenv("XDG_DATA_HOME");
        const bool hadPrevious = qEnvironmentVariableIsSet("XDG_DATA_HOME");
        const auto restore = qScopeGuard([&] {
            hadPrevious ? qputenv("XDG_DATA_HOME", previous) : qunsetenv("XDG_DATA_HOME");
        });
        qputenv("XDG_DATA_HOME", dir.filePath("data").toUtf8());
        const QString png = dir.filePath("photo.png");
        QVERIFY(mostlyRed().save(png));
        QVERIFY(write(dir.filePath("swap.cube"), swapCube("Swap")));
        const auto imported = importLook(dir.filePath("swap.cube"));
        QCOMPARE(int(imported.status), int(CubeStatus::Read));
        const QString id = imported.look.id;

        Backend backend;
        CatalogTestPicker picker;
        backend.setPicker(&picker);
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(png)});
        QTRY_VERIFY(backend.sourceReady() && !backend.busy() && !backend.previewRendering() && backend.previewReady());
        QTRY_COMPARE(backend.looks().size(), 1);
        const auto settled = [&] { QTRY_VERIFY(!backend.previewRendering() && !backend.overlaysWorking()); };
        // A color range mask on the red: through the look, little of the photo is like it.
        QCOMPARE(backend.addMask(4), 0);
        QCOMPARE(backend.sampleMaskColor(0, 0.3, 0.5, false), 0);
        settled();
        const QImage plain = backend.maskOverlay(0);
        QVERIFY(backend.setLook(id));
        QTRY_VERIFY(redOverBlue(backend.preview()) < -100);
        settled();
        const QImage looked = backend.maskOverlay(0);
        QVERIFY(looked != plain);

        auto gate = std::make_shared<OverlayGate>();
        edit_session_testing::setOverlayHook([gate](const char *what) { gate->enter(what); });
        const auto unhook = qScopeGuard([gate] {
            gate->setOpen(true);
            edit_session_testing::setOverlayHook({});
        });

        // Another exposure's base kept, then undone, the base is made on a worker through the look;
        // the look leaves the store meanwhile, so it is dropped, and the photo shows without it.
        backend.adjust(Adjustments::Exposure, 10);
        backend.finishAdjustment();
        backend.prepareMaskBase();
        settled();
        backend.undo();
        settled();
        QVERIFY(!backend.maskBaseReady());
        gate->setOpen(false);
        backend.prepareMaskBase();
        QTRY_COMPARE(gate->waiting(), 1);
        QVERIFY(backend.removeLook(id));
        QVERIFY(backend.lookMissing());
        gate->setOpen(true);
        settled();
        QCOMPARE(gate->workers().size(), 2);
        QVERIFY(!backend.maskBaseReady());
        QTRY_VERIFY(redOverBlue(backend.preview()) > 100);
        QCOMPARE(backend.maskOverlay(0), plain);
        QVERIFY(backend.maskBaseReady());

        // Added back, the base kept without it isn't the photo's any more.
        QSignalSpy added(&backend, &Backend::lookAdded);
        backend.addLookFrom(QUrl::fromLocalFile(dir.filePath("swap.cube")));
        QTRY_COMPARE(added.size(), 1);
        QCOMPARE(added.first().at(0).toInt(), int(Looks::Added::Added));
        QVERIFY(!backend.maskBaseReady());
        QTRY_VERIFY(redOverBlue(backend.preview()) < -100);
        settled();
        QCOMPARE(backend.maskOverlay(0), looked);
        QTRY_VERIFY(!backend.catalogSaving());
    }

    // Issue #273 review: a look the open photo doesn't use, taken out of the store while a range
    // overlay waits for the worker making its base, refreshes nothing; the base that worker made in
    // the old store generation is dropped, and another is made, so the overlay still follows.
    void rangeOverlayWaitingSurvivesAnUnrelatedStoreChange() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray previous = qgetenv("XDG_DATA_HOME");
        const bool hadPrevious = qEnvironmentVariableIsSet("XDG_DATA_HOME");
        const auto restore = qScopeGuard([&] {
            hadPrevious ? qputenv("XDG_DATA_HOME", previous) : qunsetenv("XDG_DATA_HOME");
        });
        qputenv("XDG_DATA_HOME", dir.filePath("data").toUtf8());
        const QString png = dir.filePath("photo.png");
        QVERIFY(mostlyRed().save(png));
        QVERIFY(write(dir.filePath("swap.cube"), swapCube("Swap")));
        const auto imported = importLook(dir.filePath("swap.cube"));
        QCOMPARE(int(imported.status), int(CubeStatus::Read));
        const QString id = imported.look.id;

        Backend backend;
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(png)});
        QTRY_VERIFY(backend.sourceReady() && !backend.busy() && !backend.previewRendering() && backend.previewReady());
        QTRY_COMPARE(backend.looks().size(), 1);
        const auto settled = [&] { QTRY_VERIFY(!backend.previewRendering() && !backend.overlaysWorking()); };
        QCOMPARE(backend.addMask(4), 0);
        QCOMPARE(backend.sampleMaskColor(0, 0.3, 0.5, false), 0);
        settled();
        const auto shownOverlay = [&](int index) {
            const auto noWait = backend.shownRendersOnly();
            return backend.maskOverlay(index);
        };

        auto gate = std::make_shared<OverlayGate>();
        edit_session_testing::setOverlayHook([gate](const char *what) { gate->enter(what); });
        const auto unhook = qScopeGuard([gate] {
            gate->setOpen(true);
            edit_session_testing::setOverlayHook({});
        });

        // Another exposure: the view's ask finds no base kept, and waits for the worker making it.
        backend.adjust(Adjustments::Exposure, 20);
        backend.finishAdjustment();
        QTRY_VERIFY(!backend.previewRendering());
        QVERIFY(!backend.maskBaseReady());
        QSignalSpy ready(&backend, &Backend::overlayChanged);
        gate->setOpen(false);
        shownOverlay(0);
        QTRY_COMPARE(gate->waiting(), 1);

        // The look, which the photo doesn't use, leaves the store meanwhile: nothing is rendered again.
        QVERIFY(backend.removeLook(id));
        QVERIFY(!backend.lookMissing());
        gate->setOpen(true);
        settled();
        // The worker's base, of the old generation, was dropped; another was made, and the view told.
        QCOMPARE(gate->workers(), (QStringList{"maskBase", "maskBase"}));
        QVERIFY(backend.maskBaseReady());
        QCOMPARE(ready.size(), 1);
        const QImage overlay = shownOverlay(0);
        QCOMPARE(overlay.size(), backend.preview().size());
        QVERIFY(gate->gui().isEmpty());
        QTRY_VERIFY(!backend.catalogSaving());
    }

    // Issue #273 review: a base a worker made without a look not read yet, whose result arrives after
    // the render that starts the look's read is shown, is made again (and a view told once it is kept)
    // rather than dropped with nothing to follow; a read that takes such a worker over develops it
    // again rather than returning it.
    void maskBaseMadeWithoutALookReadSinceIsMadeAgain() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray previous = qgetenv("XDG_DATA_HOME");
        const bool hadPrevious = qEnvironmentVariableIsSet("XDG_DATA_HOME");
        const auto restore = qScopeGuard([&] {
            hadPrevious ? qputenv("XDG_DATA_HOME", previous) : qunsetenv("XDG_DATA_HOME");
        });
        qputenv("XDG_DATA_HOME", dir.filePath("data").toUtf8());
        const QString png = dir.filePath("photo.png");
        QVERIFY(mostlyRed().save(png));
        QStringList ids;
        for (const QString name : {"swap", "other"}) {
            QVERIFY(write(dir.filePath(name + ".cube"), swapCube(name.toUtf8())));
            const auto imported = importLook(dir.filePath(name + ".cube"));
            QCOMPARE(int(imported.status), int(CubeStatus::Read));
            ids.append(imported.look.id);
        }
        QVERIFY(ids[0] != ids[1]);

        Backend backend;
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(png)});
        QTRY_VERIFY(backend.sourceReady() && !backend.busy() && !backend.previewRendering() && backend.previewReady());
        QTRY_COMPARE(backend.looks().size(), 2);
        const auto settled = [&] { QTRY_VERIFY(!backend.previewRendering() && !backend.overlaysWorking()); };
        QCOMPARE(backend.addMask(4), 0);
        QCOMPARE(backend.sampleMaskColor(0, 0.3, 0.5, false), 0);
        settled();
        const QImage plain = backend.maskOverlay(0);

        auto gate = std::make_shared<OverlayGate>();
        edit_session_testing::setOverlayHook([gate](const char *what) { gate->enter(what); });
        const auto unhook = qScopeGuard([gate] {
            gate->setOpen(true);
            edit_session_testing::setOverlayHook({});
        });
        QSignalSpy ready(&backend, &Backend::overlayChanged);
        // The look is read only once a render made without it is shown, which the event loop would do:
        // so the base is made, and the render with it, while the loop doesn't run.
        const auto madeWithoutTheLook = [&](const QString &id) {
            gate->setOpen(false);
            if (!backend.setLook(id))
                return false;
            backend.prepareMaskBase();
            for (int i = 0; i < 2000 && gate->waiting() < 1; ++i)
                QThread::msleep(5);
            const bool held = gate->waiting() == 1;
            gate->setOpen(true);
            return held && QThreadPool::globalInstance()->waitForDone(20000);
        };

        // Its result arrives after the render is shown (preview() shows it here): the base is made
        // again, and the view told once it is kept.
        QVERIFY(madeWithoutTheLook(ids[0]));
        QCOMPARE(gate->workers().size(), 1);
        backend.preview();
        QVERIFY(!backend.maskBaseReady());
        QTRY_VERIFY(gate->workers().size() >= 2);
        QTRY_VERIFY(!ready.isEmpty());
        QTRY_VERIFY(redOverBlue(backend.preview()) < -100);
        settled();
        backend.prepareMaskBase();
        settled();
        QVERIFY(backend.maskBaseReady());
        QVERIFY(backend.maskOverlay(0) != plain);
        QVERIFY(gate->gui().isEmpty());

        // A read takes the worker over once the render is shown: what it made isn't returned or kept,
        // but developed again here.
        QVERIFY(madeWithoutTheLook(ids[1]));
        backend.preview();
        QVERIFY(!backend.maskBaseReady());
        QVERIFY(!backend.maskOverlay(0).isNull());
        QVERIFY(backend.maskBaseReady());
        QCOMPARE(gate->gui(), QStringList{"maskBase"});
        settled();
        QTRY_VERIFY(redOverBlue(backend.preview()) < -100);
        settled();
        QTRY_VERIFY(!backend.catalogSaving());
    }

    // Issue #244 review: previewReady is notified with previewChanged, both when a new frame turns it
    // false before its render and when the render turns it true again.
    void previewReadyIsNotifiedWithPreviewChanged() {
        const QMetaObject &meta = Backend::staticMetaObject;
        QCOMPARE(meta.property(meta.indexOfProperty("previewReady")).notifySignal().name(),
                 QByteArray("previewChanged"));
        QTemporaryDir dir;
        QImage image(300, 200, QImage::Format_RGB32);
        image.fill(qRgb(100, 110, 120));
        const QString png = dir.filePath("photo.png");
        QVERIFY(image.save(png));
        Backend backend;
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(png)});
        QTRY_VERIFY(backend.sourceReady() && !backend.busy() && !backend.previewRendering() && backend.previewReady());
        // Renders wait until released; the wait is bounded so a mistake fails, not hangs.
        static std::mutex lock;
        static std::condition_variable opened;
        static bool open = false;
        open = false;
        edit_session_testing::setRenderHook([] {
            std::unique_lock held(lock);
            opened.wait_for(held, std::chrono::seconds(5), [] { return open; });
        });
        const auto release = [] {
            {
                std::lock_guard held(lock);
                open = true;
            }
            opened.notify_all();
        };
        const auto unhook = qScopeGuard([release] {
            release();
            edit_session_testing::setRenderHook({});
        });
        QList<bool> notified;
        connect(&backend, &Backend::previewChanged, this, [&] { notified.append(backend.previewReady()); });

        backend.rotate(true);
        QVERIFY(!backend.previewReady());
        QCOMPARE(notified, QList<bool>{false});
        release();
        QTRY_VERIFY(!backend.previewRendering());
        QCOMPARE(notified, (QList<bool>{false, true}));
        QTRY_VERIFY(!backend.catalogSaving());
    }

    // Issue #244: thumbnails are made by a few workers at once, never more than the cache's own, and a
    // photo released while its worker runs is stopped and dropped.
    void thumbnailWorkersRunInParallelAndStopWhenUnwanted() {
        QTemporaryDir dir;
        PhotoLibrary library;
        QList<PhotoLibrary::Photo> photos;
        for (int i = 0; i < 6; ++i) {
            QImage source(300, 200, QImage::Format_RGB32);
            source.fill(QColor::fromHsv(i * 50, 200, 200));
            PhotoLibrary::Photo photo;
            photo.path = dir.filePath(QString("photo%1.png").arg(i));
            photo.size = source.size();
            QVERIFY(source.save(photo.path));
            photos.append(photo);
        }
        library.replace(photos, -1);
        // Each decode waits until released, so the workers running at once can be counted.
        static std::mutex lock;
        static std::condition_variable changed;
        static int running = 0, most = 0;
        static bool open = false;
        running = most = 0;
        open = false;
        const auto previous = photo_io_testing::setDecodeObserver([](const QString &) {
            std::unique_lock held(lock);
            most = std::max(most, ++running);
            changed.notify_all();
            changed.wait_for(held, std::chrono::seconds(5), [] { return open; });
            --running;
        });
        const auto release = [] {
            {
                std::lock_guard held(lock);
                open = true;
            }
            changed.notify_all();
        };
        const auto unhook = qScopeGuard([previous, release] {
            release();
            photo_io_testing::setDecodeObserver(previous);
        });
        const auto runningNow = [] {
            std::lock_guard held(lock);
            return running;
        };
        {
            ThumbnailCache cache(library, [] { return QString(); }, [] { return true; }, 4096, 3);
            QSignalSpy changes(&cache, &ThumbnailCache::thumbnailChanged);
            for (const auto &photo : photos)
                cache.request(photo.path);
            QTRY_COMPARE(runningNow(), 3);
            QTest::qWait(50);
            QCOMPARE(runningNow(), 3);
            // One running and one queued are no longer wanted.
            cache.release(photos[0].path);
            cache.release(photos[5].path);
            release();
            QTRY_VERIFY(!cache.loading());
            QCOMPARE(most, 3);
            QVERIFY(!cache.contains(photos[0].path));
            QVERIFY(!cache.contains(photos[5].path));
            for (int i = 1; i < 5; ++i) {
                QVERIFY(cache.contains(photos[i].path));
                QCOMPARE(cache.image(photos[i].path).size(), QSize(132, 88));
            }
            QCOMPARE(changes.size(), 4);
            // A cache destroyed while a worker runs waits for it.
            {
                std::lock_guard held(lock);
                open = false;
            }
            cache.clear();
            cache.request(photos[0].path);
            QTRY_COMPARE(runningNow(), 1);
            release();
        }
        QCOMPARE(runningNow(), 0);
    }

    // Issue #244 (maintainer decision): an unedited RAW's thumbnail is its embedded preview; once edited,
    // Photo Lab's develop of the edits, made again as they change; reset, the embedded preview again.
    void rawThumbnailsUseTheEmbeddedPreviewUntilEdited() {
        fingerprint_testing::setSettleSeconds(0);
        const auto restore = qScopeGuard([] { fingerprint_testing::setSettleSeconds(2); });
        QTemporaryDir dir;
        SyntheticDng synthetic;
        // LibRaw's half-size develop of it is 198 x 132, larger than a thumbnail.
        synthetic.width = 396;
        synthetic.height = 264;
        // The camera's preview is magenta; Photo Lab's develop of the RAW is a ramp of grays and colors.
        synthetic.preview = QImage(300, 200, QImage::Format_RGB32);
        synthetic.preview.fill(qRgb(230, 20, 220));
        const QString raw = dir.filePath("camera.dng");
        QVERIFY(writeSyntheticDng(raw, synthetic));
        const auto magenta = [](const QImage &image) {
            const QColor c = image.pixelColor(image.width() / 2, image.height() / 2);
            return c.red() > 200 && c.green() < 60 && c.blue() > 190;
        };
        Backend backend;
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(raw)});
        QTRY_VERIFY(backend.sourceReady() && !backend.busy() && !backend.catalogSaving());
        const QString key = photolab_test::photoKey(backend.photoModel(), raw);
        QSignalSpy changes(&backend, &Backend::thumbnailChanged);
        backend.requestThumbnail(key);
        QTRY_VERIFY(!backend.thumbnail(0).isNull());
        const QImage embedded = backend.thumbnail(0);
        QVERIFY(magenta(embedded));
        QCOMPARE(embedded.size(), QSize(132, 88));
        // The open photo's preview is Photo Lab's develop, not the camera's.
        QVERIFY(!magenta(backend.preview()));

        // Edited: Photo Lab's develop, with the edits, replaces it.
        changes.clear();
        backend.adjust(Adjustments::Exposure, 50);
        backend.finishAdjustment();
        QTRY_VERIFY(!changes.isEmpty() && !magenta(backend.thumbnail(0)));
        const QImage developed = backend.thumbnail(0);
        QCOMPARE(developed.size(), QSize(132, 88));
        // Edited again: made again.
        changes.clear();
        backend.adjust(Adjustments::Exposure, -50);
        backend.finishAdjustment();
        QTRY_VERIFY(!changes.isEmpty());
        QTRY_VERIFY(backend.thumbnail(0) != developed);
        QVERIFY(!magenta(backend.thumbnail(0)));
        // Reset: the embedded preview again.
        changes.clear();
        backend.reset();
        QTRY_VERIFY(!changes.isEmpty() && magenta(backend.thumbnail(0)));
        QTRY_VERIFY(!backend.catalogSaving());
    }

    // Issue #244 review: a RAW edited while its worker still reads the embedded preview for the unedited
    // photo never caches or shows that preview, and is made again from its edits, whether the superseded
    // worker returns a thumbnail or nothing.
    void rawEditedWhileItsEmbeddedPreviewLoadsIsMadeFromItsEdits() {
        for (const bool unreadable : {false, true}) {
            QTemporaryDir dir;
            SyntheticDng synthetic;
            synthetic.width = 396;
            synthetic.height = 264;
            synthetic.preview = QImage(300, 200, QImage::Format_RGB32);
            synthetic.preview.fill(qRgb(230, 20, 220));
            PhotoLibrary::Photo photo;
            photo.path = dir.filePath("camera.dng");
            photo.size = QSize(396, 264);
            QVERIFY(writeSyntheticDng(photo.path, synthetic));
            PhotoLibrary library;
            library.replace({photo}, -1);
            const QString key = photo.path;
            const auto magenta = [](const QImage &image) {
                const QColor c = image.pixelColor(image.width() / 2, image.height() / 2);
                return c.red() > 200 && c.green() < 60 && c.blue() > 190;
            };
            // Each decode waits until the test lets that many through.
            static std::mutex lock;
            static std::condition_variable changed;
            static int started = 0, allowed = 0;
            started = allowed = 0;
            const auto previous = photo_io_testing::setDecodeObserver([](const QString &) {
                std::unique_lock held(lock);
                const int mine = ++started;
                changed.notify_all();
                changed.wait_for(held, std::chrono::seconds(5), [mine] { return allowed >= mine; });
            });
            const auto allow = [](int count) {
                {
                    std::lock_guard held(lock);
                    allowed = count;
                }
                changed.notify_all();
            };
            const auto unhook = qScopeGuard([previous, allow] {
                allow(1000);
                photo_io_testing::setDecodeObserver(previous);
            });
            const auto startedNow = [] {
                std::lock_guard held(lock);
                return started;
            };
            bool canStart = true;
            ThumbnailCache cache(library, [] { return QString(); }, [&] { return canStart; }, 4096, 1);
            QList<bool> shownMagenta;
            connect(&cache, &ThumbnailCache::thumbnailChanged, this,
                    [&](const QString &changedKey) { shownMagenta.append(magenta(cache.image(changedKey))); });

            // Unedited, its worker starts reading the embedded preview; the photo is edited meanwhile.
            cache.request(key);
            QTRY_COMPARE(startedNow(), 1);
            canStart = false;
            const QString moved = photo.path + ".away";
            if (unreadable)
                QVERIFY(QFile::rename(photo.path, moved)); // The superseded worker returns nothing.
            Adjustments edits;
            edits.values[Adjustments::Exposure] = 40;
            library.photo(0).pushEdits(edits);
            cache.editsChanged(key);
            allow(1);
            QTRY_VERIFY(!cache.loading());
            QVERIFY(!cache.contains(key));
            QVERIFY(shownMagenta.isEmpty());

            // It waits to be made again from the edits.
            if (unreadable)
                QVERIFY(QFile::rename(moved, photo.path));
            canStart = true;
            allow(2);
            cache.loadNext();
            QTRY_VERIFY(cache.contains(key));
            QTRY_VERIFY(!cache.loading());
            QCOMPARE(startedNow(), 2);
            QCOMPARE(shownMagenta, QList<bool>{false});
            QVERIFY(!magenta(cache.image(key)));
        }
    }

    // Issue #244 review: a large detailed JPEG, decoded scaled while reading, previews the same pixels
    // whether imported, opened, rendered as a stored preview, accepted changed, or relinked.
    void largeJpegPreviewsMatchAcrossEntryPoints() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        // Fine detail, which a scaled decode and a smooth scale of the whole photo render differently.
        QImage image(3000, 2000, QImage::Format_RGB32);
        for (int y = 0; y < image.height(); ++y) {
            auto *line = reinterpret_cast<QRgb *>(image.scanLine(y));
            for (int x = 0; x < image.width(); ++x)
                line[x] = qRgb((x * 7 + y * 3) % 256, (x * y / 5) % 256, ((x ^ y) * 13) % 256);
        }
        const QString path = dir.filePath("detailed.jpg");
        QVERIFY(image.save(path, "JPEG", 95));
        const QString catalog = dir.filePath("catalog.sqlite3");
        QImage imported;
        QString id;
        {
            Backend backend;
            backend.openCatalog(catalog, {QUrl::fromLocalFile(path)});
            QTRY_VERIFY(backend.sourceReady() && !backend.busy());
            imported = backend.originalPreview();
            id = backend.libraryModel()->keyAt(0);
            QTRY_VERIFY(!backend.catalogSaving());
        }
        QImage opened;
        {
            Backend backend;
            backend.openCatalog(catalog);
            QTRY_VERIFY(backend.sourceReady() && !backend.busy());
            opened = backend.originalPreview();
            QTRY_VERIFY(!backend.catalogSaving());
        }
        QVERIFY(!opened.isNull());
        QCOMPARE(opened.size(), QSize(1280, 853));
        QCOMPARE(imported, opened);
        const QImage stored = renderStoredPreview(catalog, {path, id, image.size(), Adjustments{}, true});
        QCOMPARE(stored, developPreview(opened, image.size(), Adjustments{}));

        // The same pixels with a comment: new bytes at the same size, accepted as changed.
        image.setText("Comment", "rewritten");
        QVERIFY(image.save(path, "JPEG", 95));
        {
            Backend backend;
            backend.openCatalog(catalog);
            QTRY_VERIFY(backend.sourceChanged());
            backend.acceptChangedSource();
            QTRY_VERIFY(backend.sourceReady() && !backend.catalogTransfer());
            QVERIFY(backend.catalogTransferError().isEmpty());
            QCOMPARE(backend.originalPreview(), opened);
            QTRY_VERIFY(!backend.catalogSaving());
        }
        // Moved, then relinked.
        const QString moved = dir.filePath("moved.jpg");
        QVERIFY(QFile::rename(path, moved));
        Backend backend;
        backend.openCatalog(catalog);
        QTRY_VERIFY(backend.sourceMissing());
        backend.relinkOriginal(QUrl::fromLocalFile(moved));
        QTRY_VERIFY(backend.sourceReady() && !backend.catalogTransfer());
        QVERIFY(backend.catalogTransferError().isEmpty());
        QCOMPARE(backend.originalPreview(), opened);
        QTRY_VERIFY(!backend.catalogSaving());
    }

    // Issue #244: while a photo shows, the next one in the library's order is read on a worker, so
    // opening it decodes nothing; stepping back decodes nothing either. A read is used only while its
    // file keeps the stamp it was read with: a file touched since is read again, never shown stale.
    void readsAheadTheNextPhotoOnlyWhileItsFileIsUnchanged() {
        fingerprint_testing::setSettleSeconds(0);
        const auto restore = qScopeGuard([] { fingerprint_testing::setSettleSeconds(2); });
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QList<QColor> colors{QColor(200, 30, 30), QColor(30, 200, 30), QColor(30, 30, 200)};
        QStringList paths;
        QList<QUrl> urls;
        for (int i = 0; i < colors.size(); ++i) {
            QImage image(320, 240, QImage::Format_RGB32);
            image.fill(colors[i]);
            paths.append(dir.filePath(QString("photo%1.png").arg(i)));
            QVERIFY(image.save(paths.last()));
            urls.append(QUrl::fromLocalFile(paths.last()));
        }
        const QString catalog = dir.filePath("catalog.sqlite3");
        {
            Backend importing;
            importing.openCatalog(catalog, urls);
            QTRY_VERIFY(importing.sourceReady() && !importing.busy() && !importing.catalogSaving());
            QCOMPARE(importing.photoModel()->rowCount(), 3);
            // Opened again on the first photo.
            importing.select(0);
            QTRY_VERIFY(importing.selected() == 0 && importing.sourceReady() && !importing.catalogSaving());
        }
        // Its read ahead, which nothing waits for, ends before decodes are counted.
        QThreadPool::globalInstance()->waitForDone();
        Backend backend;

        // Decodes by file, and whether any ran on the GUI thread.
        static QMutex decodesLock;
        static QHash<QString, int> decodes;
        static QThread *gui = nullptr;
        static std::atomic<int> guiDecodes{0};
        gui = QThread::currentThread();
        guiDecodes = 0;
        decodes.clear();
        const auto previous = photo_io_testing::setDecodeObserver([](const QString &path) {
            if (QThread::currentThread() == gui)
                ++guiDecodes;
            QMutexLocker locker(&decodesLock);
            ++decodes[QFileInfo(path).fileName()];
        });
        const auto unhook = qScopeGuard([previous] { photo_io_testing::setDecodeObserver(previous); });
        const auto decodesOf = [](int photo) {
            QMutexLocker locker(&decodesLock);
            return decodes.value(QString("photo%1.png").arg(photo));
        };
        const auto shows = [&](int photo) {
            const QImage preview = backend.preview();
            if (preview.isNull())
                return false;
            const QColor c = preview.pixelColor(preview.width() / 2, preview.height() / 2);
            const QColor &expected = colors[photo];
            return std::abs(c.red() - expected.red()) < 40 && std::abs(c.green() - expected.green()) < 40 &&
                   std::abs(c.blue() - expected.blue()) < 40;
        };
        const auto open = [&](int row) {
            backend.select(row);
            QTRY_VERIFY(backend.selected() == row && backend.sourceReady() && backend.previewReady() &&
                        !backend.previewRendering());
        };
        const quint64 keptBefore = offline_originals_testing::readsAheadKept();
        backend.openCatalog(catalog);
        QTRY_VERIFY(backend.photoModel()->rowCount() == 3 && backend.sourceReady() && !backend.busy());
        QCOMPARE(backend.libraryModel()->keyAt(1), photolab_test::photoKey(backend.photoModel(), paths[1]));
        open(0);
        QVERIFY(shows(0));
        QCOMPARE(decodesOf(0), 1);

        // While the first photo shows, the next one is read ahead, once; the one after it isn't yet.
        const auto kept = offline_originals_testing::readsAheadKept;
        QTRY_COMPARE(kept() - keptBefore, quint64(1));
        QCOMPARE(decodesOf(1), 1);
        QCOMPARE(decodesOf(2), 0);

        // Opening it decodes nothing, shows its own pixels, and reads the one after it ahead.
        open(1);
        QVERIFY(shows(1));
        QCOMPARE(decodesOf(1), 1);
        QTRY_COMPARE(kept() - keptBefore, quint64(2));
        QCOMPARE(decodesOf(2), 1);
        // Back to the first, whose read was kept: nothing is decoded again.
        open(0);
        QVERIFY(shows(0));
        QCOMPARE(decodesOf(0), 1);

        // The third photo's file is touched after it was read ahead: its stamp no longer matches the
        // read, so opening it reads the file again.
        QFile touched(paths[2]);
        QVERIFY(touched.open(QIODevice::ReadWrite));
        QVERIFY(touched.setFileTime(QDateTime::currentDateTime().addSecs(-30), QFileDevice::FileModificationTime));
        touched.close();
        open(2);
        QVERIFY(shows(2));
        QCOMPARE(decodesOf(2), 2);
        QCOMPARE(guiDecodes.load(), 0);
        QTRY_VERIFY(!backend.busy() && !backend.catalogSaving());
    }

    // Issue #244 review: a photo asked for again under a new catalog generation (reopened, a virtual copy
    // made or removed) while its worker still runs for the old one is made again when that worker ends,
    // rather than left blank.
    void thumbnailAskedForAgainWhileItsOldWorkerRunsIsMade() {
        QTemporaryDir dir;
        PhotoLibrary library;
        QList<PhotoLibrary::Photo> photos;
        for (int i = 0; i < 2; ++i) {
            QImage source(300, 200, QImage::Format_RGB32);
            source.fill(QColor::fromHsv(i * 120, 200, 200));
            PhotoLibrary::Photo photo;
            photo.path = dir.filePath(QString("photo%1.png").arg(i));
            photo.size = source.size();
            QVERIFY(source.save(photo.path));
            photos.append(photo);
        }
        library.replace(photos, -1);
        // The first decode waits until released.
        static std::mutex lock;
        static std::condition_variable changed;
        static int started = 0;
        static bool open = false;
        started = 0;
        open = false;
        const auto previous = photo_io_testing::setDecodeObserver([](const QString &) {
            std::unique_lock held(lock);
            ++started;
            changed.notify_all();
            changed.wait_for(held, std::chrono::seconds(5), [] { return open; });
        });
        const auto release = [] {
            {
                std::lock_guard held(lock);
                open = true;
            }
            changed.notify_all();
        };
        const auto unhook = qScopeGuard([previous, release] {
            release();
            photo_io_testing::setDecodeObserver(previous);
        });
        const auto startedNow = [] {
            std::lock_guard held(lock);
            return started;
        };
        ThumbnailCache cache(library, [] { return QString(); }, [] { return true; }, 4096, 2);
        const QString key = photos[0].path;
        cache.request(key);
        QTRY_COMPARE(startedNow(), 1);
        // A new generation of the same photos, and the views ask again, as after a model reset.
        library.replace(photos, -1);
        cache.release(key);
        cache.request(key);
        QTest::qWait(50);
        QCOMPARE(startedNow(), 1);
        release();
        QTRY_VERIFY(cache.contains(key));
        QCOMPARE(startedNow(), 2);
        QTRY_VERIFY(!cache.loading());

        // An edited photo whose thumbnail can't be made again (its file unreadable, no saved preview)
        // keeps the one it has and isn't tried again and again.
        QVERIFY(QFile::resize(photos[0].path, 0));
        auto edited = photos;
        edited[0].history = {Adjustments{}};
        edited[0].history[0].values[Adjustments::Exposure] = 40;
        library.replace(edited, -1);
        cache.editsChanged(key);
        QTRY_VERIFY(!cache.loading());
        const int attempts = startedNow();
        QCOMPARE(attempts, 3);
        QTest::qWait(100);
        QCOMPARE(startedNow(), attempts);
        QVERIFY(!cache.loading());
        QVERIFY(cache.contains(key));
    }

    // Issue #244 review: a read ahead that failed (the file briefly unreadable) is never used, even while
    // the file keeps its stamp: the photo is read again when it is opened.
    void failedReadAheadIsReadAgainWhenOpened() {
        fingerprint_testing::setSettleSeconds(0);
        const auto restore = qScopeGuard([] { fingerprint_testing::setSettleSeconds(2); });
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        // Whole seconds, so the time set back after each rewrite gives the very same stamp.
        const QDateTime stamped = QDateTime::fromSecsSinceEpoch(QDateTime::currentSecsSinceEpoch() - 60);
        const auto setTime = [&](const QString &path) {
            QFile file(path);
            return file.open(QIODevice::ReadWrite) && file.setFileTime(stamped, QFileDevice::FileModificationTime);
        };
        QStringList paths;
        QList<QUrl> urls;
        for (const QColor color : {QColor(200, 30, 30), QColor(30, 200, 30)}) {
            QImage image(320, 240, QImage::Format_RGB32);
            image.fill(color);
            paths.append(dir.filePath(QString("photo%1.png").arg(paths.size())));
            QVERIFY(image.save(paths.last()));
            QVERIFY(setTime(paths.last()));
            urls.append(QUrl::fromLocalFile(paths.last()));
        }
        const QString catalog = dir.filePath("catalog.sqlite3");
        {
            Backend importing;
            importing.openCatalog(catalog, urls);
            QTRY_VERIFY(importing.sourceReady() && !importing.busy() && !importing.catalogSaving());
            importing.select(0);
            QTRY_VERIFY(importing.selected() == 0 && importing.sourceReady() && !importing.catalogSaving());
        }
        // Its read ahead, which nothing waits for, ends before the file changes.
        QThreadPool::globalInstance()->waitForDone();
        // The second photo can't be decoded while the first opens and reads it ahead: its bytes are
        // garbage of the same size, under the same stamp.
        QFile second(paths[1]);
        QVERIFY(second.open(QIODevice::ReadWrite));
        const QByteArray bytes = second.readAll();
        QVERIFY(second.seek(0));
        QCOMPARE(second.write(QByteArray(bytes.size(), '\0')), bytes.size());
        second.close();
        QVERIFY(setTime(paths[1]));
        static QMutex decodesLock;
        static QHash<QString, int> decodes;
        decodes.clear();
        const auto previous = photo_io_testing::setDecodeObserver([](const QString &path) {
            QMutexLocker locker(&decodesLock);
            ++decodes[QFileInfo(path).fileName()];
        });
        const auto unhook = qScopeGuard([previous] { photo_io_testing::setDecodeObserver(previous); });
        const auto decodesOfSecond = [] {
            QMutexLocker locker(&decodesLock);
            return decodes.value("photo1.png");
        };

        Backend backend;
        const quint64 keptBefore = offline_originals_testing::readsAheadKept();
        backend.openCatalog(catalog);
        QTRY_VERIFY(backend.photoModel()->rowCount() == 2 && backend.selected() == 0 && backend.sourceReady() &&
                    backend.previewReady());
        // The failed read is kept.
        QTRY_COMPARE(offline_originals_testing::readsAheadKept() - keptBefore, quint64(1));
        QCOMPARE(decodesOfSecond(), 1);
        // Readable again, under the same stamp.
        QVERIFY(second.open(QIODevice::ReadWrite));
        QCOMPARE(second.write(bytes), bytes.size());
        second.close();
        QVERIFY(setTime(paths[1]));
        backend.select(1);
        QTRY_VERIFY(backend.selected() == 1 && backend.sourceReady() && backend.previewReady() &&
                    !backend.previewRendering());
        QVERIFY(!backend.sourceMissing());
        QCOMPARE(decodesOfSecond(), 2);
        const QImage preview = backend.preview();
        const QColor c = preview.pixelColor(preview.width() / 2, preview.height() / 2);
        QVERIFY2(c.green() > 150 && c.red() < 80, qPrintable(c.name()));
        QTRY_VERIFY(!backend.busy() && !backend.catalogSaving());
    }

    // Issue #244: a new thumbnail counts up its own row's thumbnailRevision, so the grid and filmstrip
    // reload that tile alone, and the library's rows keep their order.
    void thumbnailRevisionChangesOnlyItsRow() {
        PhotoListModel photos;
        photos.replace({{"a", "/photos/b.jpg"}, {"b", "/photos/a.jpg"}, {"c", "/photos/c.jpg"}});
        LibraryPhotoModel library(photos);
        QVERIFY(library.setLibraryFilter({}, 0, 2, -1, LibraryFilter::NameAscending));
        QCOMPARE(library.shownKeys(), (QStringList{"b", "a", "c"}));
        QCOMPARE(photos.roleNames().value(PhotoListModel::ThumbnailRole), QByteArray("thumbnailRevision"));
        QSignalSpy sourceChanges(&photos, &PhotoListModel::dataChanged);
        QSignalSpy shownChanges(&library, &LibraryPhotoModel::dataChanged);
        QSignalSpy layoutChanges(&library, &LibraryPhotoModel::layoutChanged);

        photos.thumbnailChanged("c");
        photos.thumbnailChanged("c");
        photos.thumbnailChanged("unknown");
        QCOMPARE(photos.index(2, 0).data(PhotoListModel::ThumbnailRole).toInt(), 2);
        QCOMPARE(photos.index(0, 0).data(PhotoListModel::ThumbnailRole).toInt(), 0);
        QCOMPARE(sourceChanges.size(), 2);
        for (const auto &change : sourceChanges) {
            QCOMPARE(change.at(0).toModelIndex().row(), 2);
            QCOMPARE(change.at(1).toModelIndex().row(), 2);
            QCOMPARE(change.at(2).value<QList<int>>(), QList<int>{PhotoListModel::ThumbnailRole});
        }
        // The library's row for it follows, and nothing else changes.
        QCOMPARE(shownChanges.size(), 2);
        QCOMPARE(shownChanges.first().at(0).toModelIndex().row(), 2);
        QCOMPARE(library.index(2, 0).data(PhotoListModel::ThumbnailRole).toInt(), 2);
        QVERIFY(layoutChanges.isEmpty());
        QCOMPARE(library.shownKeys(), (QStringList{"b", "a", "c"}));
        // The names and folders the filters and sorts read come from the paths.
        QCOMPARE(photos.index(1, 0).data(PhotoListModel::NameRole).toString(), QString("a.jpg"));
        QCOMPARE(photos.index(1, 0).data(PhotoListModel::FolderRole).toString(), QString("/photos"));
        // A new catalog starts the counts again.
        photos.replace({{"c", "/photos/c.jpg"}});
        QCOMPARE(photos.index(0, 0).data(PhotoListModel::ThumbnailRole).toInt(), 0);
    }

    void displaysOfflinePreviewAndRelinksVerifiedOriginal_data() {
        QTest::addColumn<bool>("evictPreview");
        QTest::newRow("cached-preview") << false;
        QTest::newRow("evicted-preview") << true;
    }

    void displaysOfflinePreviewAndRelinksVerifiedOriginal() {
        // These checks write files and verify them at once, so trust stamps without the settle window.
        fingerprint_testing::setSettleSeconds(0);
        const auto restore = qScopeGuard([] { fingerprint_testing::setSettleSeconds(2); });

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
        // Relinking records the new file's stamp, so it opens without another full hash.
        QCOMPARE(readOfflinePreview(catalog, id).verified, fileStamp(moved));
    }

    void offlineOriginalsShowsTheCachedPreviewOfAMissingFile() {
        OriginalsFixture f;
        const auto path = f.image("a.png", Qt::cyan);
        QVERIFY(f.open({path}));
        QVERIFY(QFile::remove(path));
        QVERIFY(f.show(0));
        QVERIFY(f.originals.sourceMissing());
        QVERIFY(!f.originals.sourceChanged());
        QVERIFY(!f.originals.sourceReady());
        QVERIFY(f.originals.offlinePreviewReady());
        QCOMPARE(f.originals.originalPreview().pixelColor(0, 0), QColor(Qt::cyan));
        QCOMPARE(f.events, QStringList{"updated"});
        // Retrying a still-missing file shows it again from the cache.
        f.events.clear();
        f.originals.retrySource();
        QVERIFY(f.originals.loading());
        QCOMPARE(f.finish(), (QStringList{"updated blank", "updated"}));
        QVERIFY(f.originals.offlinePreviewReady());
    }

    void offlineOriginalsFlagsAndAcceptsAChangedFile() {
        fingerprint_testing::setSettleSeconds(0);
        const auto restore = qScopeGuard([] { fingerprint_testing::setSettleSeconds(2); });
        OriginalsFixture f;
        const auto path = f.image("a.png", Qt::cyan);
        QVERIFY(f.open({path}));
        const auto before = readOfflinePreview(f.catalog(), "a");
        QVERIFY(OriginalsFixture::rewrite(path, Qt::magenta));
        QVERIFY(f.show(0));
        // Same size, other bytes: offline and flagged changed, still showing the cached preview.
        QVERIFY(f.originals.sourceMissing());
        QVERIFY(f.originals.sourceChanged());
        QCOMPARE(f.originals.originalPreview().pixelColor(0, 0), QColor(Qt::cyan));
        f.events.clear();

        f.originals.acceptChangedSource();
        QVERIFY(f.session.transfer());
        QCOMPARE(f.finish(), (QStringList{"updated", "status 13", "transferFinished"}));
        QVERIFY(f.originals.sourceReady());
        QVERIFY(!f.originals.sourceChanged());
        QCOMPARE(f.originals.originalPreview().pixelColor(0, 0), QColor(Qt::magenta));
        QVERIFY(f.session.transferError().isEmpty());
        // The accepted file's fingerprint replaces the old one, with the stamp it was taken at.
        const auto after = readOfflinePreview(f.catalog(), "a");
        QVERIFY(after.fingerprint != before.fingerprint);
        QCOMPARE(after.verified, fileStamp(path));
    }

    void offlineOriginalsRelinksOnlyAVerifiedFileOutsideTheCatalog() {
        fingerprint_testing::setSettleSeconds(0);
        const auto restore = qScopeGuard([] { fingerprint_testing::setSettleSeconds(2); });
        OriginalsFixture f;
        const auto a = f.image("a.png", Qt::cyan);
        const auto b = f.image("b.png", Qt::red);
        const auto wrong = f.image("wrong.png", Qt::green);
        QVERIFY(f.open({a, b}));
        const auto moved = f.dir.filePath("moved.png");
        QVERIFY(QFile::rename(a, moved));
        QVERIFY(f.show(0));
        QVERIFY(f.originals.sourceMissing());
        f.events.clear();

        // A file already in the catalog is refused without a transfer.
        f.originals.relinkOriginal(QUrl::fromLocalFile(b));
        QVERIFY(!f.session.transfer());
        QVERIFY(!f.session.transferError().isEmpty());
        // A file whose bytes don't match the fingerprint is refused by the worker.
        f.originals.relinkOriginal(QUrl::fromLocalFile(wrong));
        QVERIFY(f.session.transfer());
        QCOMPARE(f.finish(), QStringList{"transferFinished"});
        QVERIFY(!f.session.transferError().isEmpty());
        QCOMPARE(f.library.photo(0).path, a);
        QVERIFY(f.originals.sourceMissing());

        // A picker answer is used only for the photo it was asked for.
        f.originals.replacementSelected(QUrl::fromLocalFile(moved));
        QVERIFY(!f.session.transfer());
        f.originals.chooseReplacement();
        QCOMPARE(f.picker.replacementRequests, 1);
        QVERIFY(f.show(1));
        f.originals.replacementSelected(QUrl::fromLocalFile(moved));
        QVERIFY(!f.session.transfer());
        QVERIFY(f.show(0));
        f.events.clear();
        f.originals.chooseReplacement();
        QCOMPARE(f.picker.replacementRequests, 2);
        f.originals.replacementSelected(QUrl::fromLocalFile(moved));
        QVERIFY(f.session.transfer());
        QCOMPARE(f.finish(), (QStringList{"relinked", "updated", "status 10", "transferFinished"}));
        QVERIFY(f.session.transferError().isEmpty());
        QVERIFY(f.originals.sourceReady());
        QCOMPARE(f.library.photo(0).path, moved);
        QCOMPARE(readOfflinePreview(f.catalog(), "a").verified, fileStamp(moved));
    }

    void offlineOriginalsReloadsWhenTheWatchedFileChanges() {
        OriginalsFixture f;
        const auto path = f.image("a.png", Qt::cyan);
        QVERIFY(f.open({path}));
        QVERIFY(f.show(0));
        QVERIFY(f.originals.sourceReady());
        f.events.clear();

        // Ignored while a transfer holds the catalog.
        f.session.beginTransfer();
        QVERIFY(OriginalsFixture::rewrite(path, Qt::cyan));
        QTest::qWait(200);
        QVERIFY(f.events.isEmpty());
        QVERIFY(f.originals.sourceReady());
        f.session.finishTransfer({}, 0);
        f.events.clear();

        // The watcher drops the preview at once, then the worker reloads it.
        QVERIFY(OriginalsFixture::rewrite(path, Qt::cyan));
        QTRY_VERIFY(f.events.contains("updated blank"));
        QTRY_VERIFY(f.originals.sourceReady() && !f.originals.loading());
        QCOMPARE(f.events.first(), "updated blank");
        QCOMPARE(f.events.last(), "updated");
    }

    void offlineOriginalsDiscardsAPreviewCheckedBeforeTheFileChangedAgain() {
        OriginalsFixture f;
        const auto path = f.image("a.png", Qt::cyan);
        QVERIFY(f.open({path}));
        QVERIFY(f.show(0));
        QVERIFY(f.originals.sourceReady());
        f.events.clear();

        // The first worker after this point waits, once it has checked the file, until released.
        struct Hold {
            QSemaphore entered;
            QSemaphore release;
            std::atomic<int> checks{0};
        };
        const auto hold = std::make_shared<Hold>();
        offline_originals_testing::setPreviewCheckedHook([hold] {
            if (hold->checks.fetch_add(1) == 0) {
                hold->entered.release();
                hold->release.acquire();
            }
        });
        const auto cleanup = qScopeGuard([hold] {
            hold->release.release();
            offline_originals_testing::setPreviewCheckedHook({});
        });

        // Another app rewrites the file with different bytes; the worker finds it changed and waits.
        QVERIFY(OriginalsFixture::rewrite(path, Qt::magenta));
        QTRY_VERIFY(hold->entered.available() > 0);
        const auto blanks = f.events.count("updated blank");
        QVERIFY(blanks > 0);

        // The original bytes come back before that worker reports, so its result is out of date.
        QVERIFY(OriginalsFixture::rewrite(path, Qt::cyan));
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadWrite));
        QVERIFY(file.setFileTime(QDateTime::currentDateTimeUtc().addSecs(60), QFileDevice::FileModificationTime));
        file.close();
        QTRY_VERIFY(f.events.count("updated blank") > blanks);
        QTest::qWait(200);
        QVERIFY(f.originals.loading());

        // The stale result is dropped and a new worker loads the restored file.
        hold->release.release();
        QTRY_VERIFY(!f.originals.loading());
        QVERIFY(!f.originals.sourceMissing());
        QVERIFY(hold->checks.load() >= 2);
        QVERIFY(f.originals.sourceReady());
        QCOMPARE(f.originals.originalPreview().pixelColor(0, 0), QColor(Qt::cyan));
        QCOMPARE(f.events.count("updated"), 1);
        QCOMPARE(f.events.last(), "updated");
    }

    void metadataControllerEditsPersistAndReload() {
        SourceReader reader([](const QString &) { return cameraRecord("Nikon"); });
        MetadataFixture f;
        QCOMPARE(f.metadata.setField("title", "Nothing selected"), QString("missing"));
        const auto path = f.image("a.png", Qt::cyan);
        QVERIFY(f.open({path}));
        QVERIFY(f.show(0) && f.settle());
        f.changes = 0;

        // Trimmed, one line for the title, several for the caption.
        QCOMPARE(f.metadata.setField("title", "  Harbour\nat dawn  "), QString());
        QCOMPARE(f.metadata.setField("caption", " First line\r\nSecond line \n"), QString());
        QCOMPARE(f.metadata.setField("creator", "Ada"), QString());
        QCOMPARE(f.metadata.setField("copyright", "\u00a9 2024 Ada"), QString());
        QCOMPARE(f.metadata.setField("captureOverride", "2024-06-15 14:30"), QString());
        QCOMPARE(f.changes, 5);
        // An unchanged value is accepted without a change; an unknown field or a bad time is refused.
        QCOMPARE(f.metadata.setField("creator", " Ada "), QString());
        QCOMPARE(f.metadata.setField("lens", "50 mm"), QString("invalid"));
        QCOMPARE(f.metadata.setField("captureOverride", "2024-02-30T10:00:00"), QString("invalid"));
        QCOMPARE(f.metadata.setField("captureOverride", "2024-06-15T10:00:00+15:00"), QString("invalid"));
        QCOMPARE(f.changes, 5);

        const auto shown = f.metadata.metadata();
        QCOMPARE(shown.value("title").toString(), QString("Harbour at dawn"));
        QCOMPARE(shown.value("caption").toString(), QString("First line\nSecond line"));
        QCOMPARE(shown.value("captureOverride").toString(), QString("2024-06-15T14:30:00"));
        // Metadata edits stay out of the adjustment undo history.
        QCOMPARE(f.library.photo(0).history.size(), 1);

        QVERIFY(f.settle());
        QVERIFY(f.session.saveError().isEmpty());
        const auto stored = f.stored("a");
        QVERIFY(stored.metadata);
        QCOMPARE(stored.metadata->title, QString("Harbour at dawn"));
        QCOMPARE(stored.metadata->copyright, QString("\u00a9 2024 Ada"));
        QCOMPARE(stored.metadata->captureOverride, QString("2024-06-15T14:30:00"));

        // A reloaded catalog shows the same values.
        f.library.replaceFromCatalog(f.contents());
        QCOMPARE(f.metadata.metadata(), shown);

        // Clearing a field stores it empty.
        QCOMPARE(f.metadata.setField("captureOverride", ""), QString());
        QVERIFY(f.settle());
        QCOMPARE(f.stored("a").metadata->captureOverride, QString());
    }

    void metadataControllerEditsKeywords() {
        SourceReader reader([](const QString &) { return cameraRecord("Nikon"); });
        MetadataFixture f;
        QCOMPARE(f.metadata.addKeyword("Beach"), QString("missing"));
        const auto a = f.image("a.png", Qt::cyan);
        const auto b = f.image("b.png", Qt::magenta);
        QVERIFY(f.open({a, b}));
        QVERIFY(f.show(0) && f.settle());
        f.changes = 0;

        // Several at once, trimmed and in NFC, deduplicated by case and Unicode form, and ordered by key.
        QCOMPARE(f.metadata.addKeyword(" Harbour , beach,,BEACH, A\u0308rger "), QString());
        QCOMPARE(f.metadata.keywords(), QStringList({"beach", "Harbour", "\u00c4rger"}));
        QCOMPARE(f.changes, 1);
        QCOMPARE(f.metadata.metadata().value("keywords").toStringList(), f.metadata.keywords());
        QCOMPARE(f.library.model()->index(0, 0).data(PhotoListModel::KeywordsRole).toStringList(), f.metadata.keywords());
        // Repeats in another case or Unicode form, or only separators, change nothing.
        QCOMPARE(f.metadata.addKeyword("HARBOUR, \u00e4rger"), QString());
        QCOMPARE(f.metadata.addKeyword(" , "), QString());
        QCOMPARE(f.changes, 1);
        // "ß" and "ss" stay two keywords; the Arabic comma separates too.
        QCOMPARE(f.metadata.addKeyword("Ma\u00dfe\u060cMasse"), QString());
        QCOMPARE(f.metadata.keywords(), QStringList({"beach", "Harbour", "Masse", "Ma\u00dfe", "\u00c4rger"}));
        QCOMPARE(f.changes, 2);
        // An invalid keyword refuses the whole entry.
        QCOMPARE(f.metadata.addKeyword("Fine, " + QString(257, 'x')), QString("invalid"));
        QCOMPARE(f.metadata.addKeyword("tab\there"), QString("invalid"));
        QCOMPARE(f.metadata.addKeyword(QString(256, 'k')), QString());
        QCOMPARE(f.metadata.removeKeyword(QString(256, 'K')), QString());
        QVERIFY(!f.metadata.keywords().contains("Fine"));
        // Removing matches by key; a keyword the photo lacks changes nothing.
        QCOMPARE(f.metadata.removeKeyword("MASSE"), QString());
        QCOMPARE(f.metadata.removeKeyword("Masse"), QString());
        QCOMPARE(f.metadata.keywords(), QStringList({"beach", "Harbour", "Ma\u00dfe", "\u00c4rger"}));
        // Keywords stay out of the adjustment undo history.
        QCOMPARE(f.library.photo(0).history.size(), 1);

        // Another photo reuses an existing keyword's spelling, as the catalog stores it.
        QCOMPARE(f.metadata.addKeyword("BEACH, Sunset", "b"), QString());
        QCOMPARE(f.library.photo(1).metadata.keywords, QStringList({"beach", "Sunset"}));
        QCOMPARE(f.metadata.addKeyword("x", "nobody"), QString("missing"));

        // Suggestions come from every photo, by key prefix, without the selected photo's own.
        QCOMPARE(f.metadata.keywordSuggestions("s"), QStringList({"Sunset"}));
        QCOMPARE(f.metadata.keywordSuggestions("\u00c4"), QStringList());
        QCOMPARE(f.metadata.keywordSuggestions(""), QStringList({"Sunset"}));
        QCOMPARE(f.metadata.removeKeyword("beach"), QString());
        QCOMPARE(f.metadata.keywordSuggestions(" B"), QStringList({"beach"}));
        for (int i = 0; i < 30; ++i)
            QCOMPARE(f.metadata.addKeyword(QString("tag%1").arg(i, 2, 10, QChar('0')), "b"), QString());
        const auto many = f.metadata.keywordSuggestions("TAG");
        QCOMPARE(many.size(), MetadataController::MaxSuggestions);
        QCOMPARE(many.first(), QString("tag00"));
        QCOMPARE(many.last(), QString("tag19"));

        // Saved, and the same after the catalog is read again.
        QVERIFY(f.settle());
        QVERIFY(f.session.saveError().isEmpty());
        const auto stored = f.stored("a");
        QVERIFY(stored.metadata);
        QCOMPARE(stored.metadata->keywords, f.metadata.keywords());
        QCOMPARE(f.stored("b").metadata->keywords, f.library.photo(1).metadata.keywords);
        const auto shown = f.metadata.keywords();
        f.library.replaceFromCatalog(f.contents());
        f.library.setSelected(0);
        QCOMPARE(f.metadata.keywords(), shown);
        QCOMPARE(f.library.model()->index(1, 0).data(PhotoListModel::KeywordsRole).toStringList().size(), 32);

    }

    void metadataControllerLimitsFieldLengths() {
        QCOMPARE(MetadataController::cleanedValue("title", QString(300, 'x'))->size(), MetadataController::MaxLineLength);
        QCOMPARE(MetadataController::cleanedValue("caption", QString(2500, 'x'))->size(), MetadataController::MaxCaptionLength);
        QCOMPARE(*MetadataController::cleanedValue("creator", QString(MetadataController::MaxLineLength, 'y')),
                 QString(MetadataController::MaxLineLength, 'y'));
        // A cut never splits a surrogate pair, and the result is trimmed again.
        const QString emoji = QString::fromUtf8("\xF0\x9F\x98\x80");
        QCOMPARE(*MetadataController::cleanedValue("title", QString(255, 'x') + emoji), QString(255, 'x'));
        QCOMPARE(*MetadataController::cleanedValue("title", QString(250, 'x') + QString(10, ' ') + "z"), QString(250, 'x'));
        QCOMPARE(*MetadataController::cleanedValue("captureOverride", " 2024-06-15T14:30:45.5Z "),
                 QString("2024-06-15T14:30:45.5Z"));
        QCOMPARE(*MetadataController::cleanedValue("captureOverride", "2024-06-15 14:30+02:00"),
                 QString("2024-06-15T14:30:00+02:00"));
        QVERIFY(!MetadataController::cleanedValue("captureOverride", "15/06/2024"));
    }

    // Issue #235: each IPTC field is edited as the title or caption is, saved, and the same after a reload.
    void metadataControllerEditsIptcFieldsThatPersistAndReload() {
        SourceReader reader([](const QString &) { return cameraRecord("Nikon"); });
        MetadataFixture f;
        const auto path = f.image("a.png", Qt::cyan);
        QVERIFY(f.open({path}));
        QVERIFY(f.show(0) && f.settle());
        f.changes = 0;
        for (const auto &field : iptc::fields)
            QCOMPARE(f.metadata.setField(field.key, "  " + iptcValue(field.key) + " \r\n"), QString());
        QCOMPARE(f.changes, int(iptc::FieldCount));
        // One line for most, several for the instructions, usage terms, and contact address.
        QCOMPARE(f.metadata.setField("city", "Copen\nhagen"), QString());
        QCOMPARE(f.metadata.metadata().value("city").toString(), QString("Copen hagen"));
        QCOMPARE(f.metadata.setField("city", iptcValue("city")), QString());
        QCOMPARE(*MetadataController::cleanedValue("headline", QString(300, 'x')), QString(MetadataController::MaxLineLength, 'x'));
        QCOMPARE(*MetadataController::cleanedValue("instructions", QString(2500, 'x')),
                 QString(MetadataController::MaxCaptionLength, 'x'));
        const auto shown = f.metadata.metadata();
        for (const auto &field : iptc::fields)
            QCOMPARE(shown.value(field.key).toString(), iptcValue(field.key));
        QCOMPARE(f.library.photo(0).history.size(), 1);

        QVERIFY(f.settle());
        QVERIFY(f.session.saveError().isEmpty());
        const auto stored = f.stored("a");
        QVERIFY(stored.metadata);
        for (int field = 0; field < iptc::FieldCount; ++field)
            QCOMPARE(stored.metadata->iptc[field], iptcValue(iptc::fields[field].key));
        QCOMPARE(stored.metadata->iptcUnread, quint32(0));
        f.library.replaceFromCatalog(f.contents());
        f.library.setSelected(0);
        QCOMPARE(f.metadata.metadata(), shown);
        // Clearing one stores it empty.
        QCOMPARE(f.metadata.setField("contactPhone", ""), QString());
        QVERIFY(f.settle());
        QCOMPARE(f.stored("a").metadata->iptc[iptc::ContactPhone], QString());
    }

    // Issue #235: a photo cataloged before schema v13 never read its sidecar's IPTC fields, so a write
    // leaves them as the sidecar holds them, besides the one the user set; a sidecar load reads them all.
    void sidecarWritesKeepIptcFieldsTheCatalogNeverRead() {
        SidecarFixture f;
        QVERIFY(f.start());
        const QString path = f.photo("IMG_0001.png");
        QCOMPARE(writeSidecar(f.shoot("IMG_0001.xmp"), {{"Xmp.dc.title", "lang=x-default Harbour"},
                                                        {"Xmp.photoshop.City", "Aarhus"},
                                                        {"Xmp.iptc.Location", "Harbour"},
                                                        {iptc::contactInfoKey, "", "Struct"},
                                                        {"Xmp.iptc.CreatorContactInfo/Iptc4xmpCore:CiEmailWork",
                                                         "bo@example.com"}}),
                 QString());
        QVERIFY(f.importPaths({path}));
        const QString key = f.key("IMG_0001.png");
        auto &photo = f.library.photo(0);
        QCOMPARE(photo.metadata.iptc[iptc::City], QString("Aarhus"));
        QCOMPARE(photo.metadata.iptc[iptc::Sublocation], QString("Harbour"));
        QCOMPARE(photo.metadata.iptc[iptc::ContactEmail], QString("bo@example.com"));
        QCOMPARE(photo.metadata.iptcUnread, quint32(0));
        // As a migrated catalog holds it: nothing read, everything unread.
        photo.metadata.iptc = {};
        photo.metadata.iptcUnread = iptc::allFields;
        // Leaving a field as it is keeps it unread; setting one makes it the catalog's.
        QCOMPARE(f.metadata.setField("city", "", key), QString());
        QCOMPARE(photo.metadata.iptcUnread, iptc::allFields);
        QCOMPARE(f.metadata.setField("headline", "News", key), QString());
        QCOMPARE(photo.metadata.iptcUnread, iptc::allFields & ~iptc::bit(iptc::Headline));
        QVERIFY(f.settle());
        QCOMPARE(finishSidecarWrite(f.metadata, key), QString());
        QVERIFY(f.settle());
        auto read = readSidecar(f.shoot("IMG_0001.xmp"));
        QVERIFY2(read.readOk, qPrintable(read.error));
        QCOMPARE(read.iptc[iptc::Headline], QString("News"));
        QCOMPARE(read.iptc[iptc::City], QString("Aarhus"));
        QCOMPARE(read.iptc[iptc::Sublocation], QString("Harbour"));
        QCOMPARE(read.iptc[iptc::ContactEmail], QString("bo@example.com"));
        QCOMPARE(f.stored(key).metadata->iptcUnread, iptc::allFields & ~iptc::bit(iptc::Headline));

        // Loading the sidecar reads every field, and then a cleared one leaves the file at the next write.
        QCOMPARE(f.metadata.loadSidecar(key), QString());
        QCOMPARE(photo.metadata.iptcUnread, quint32(0));
        QCOMPARE(photo.metadata.iptc[iptc::City], QString("Aarhus"));
        QCOMPARE(f.metadata.setField("city", "", key), QString());
        QCOMPARE(f.metadata.setField("contactEmail", "", key), QString());
        QVERIFY(f.settle());
        QCOMPARE(finishSidecarWrite(f.metadata, key), QString());
        QVERIFY(f.settle());
        QByteArray bytes;
        read = readSidecar(f.shoot("IMG_0001.xmp"), &bytes);
        QVERIFY2(read.readOk, qPrintable(read.error));
        QCOMPARE(read.iptc[iptc::City], QString());
        QCOMPARE(read.iptc[iptc::Sublocation], QString("Harbour"));
        QCOMPARE(read.iptc[iptc::Headline], QString("News"));
        QVERIFY(!bytes.contains("Aarhus") && !bytes.contains("CreatorContactInfo"));
        QCOMPARE(read.title, QString("Harbour"));
    }

    // Issue #235 review B1: a photo whose sidecar the catalog never read has every IPTC field unread
    // whether or not it has a photo_metadata row, so an upgrade from v12 never lets an overwrite drop
    // a sidecar's city, headline, or contact email. Editing the title creates the row with them unread.
    void upgradedPhotosWithoutMetadataRowsKeepTheSidecarsIptc() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QStringList paths;
        for (const QString name : {"a", "b", "c"}) {
            QImage image(40, 24, QImage::Format_RGB32);
            image.fill(name == "a" ? Qt::red : name == "b" ? Qt::green : Qt::blue);
            paths.append(dir.filePath(name + ".png"));
            QVERIFY(image.save(paths.last()));
        }
        const QString catalog = dir.filePath("catalog.sqlite3");
        const auto sql = [&](const QStringList &statements, QVariant *result = nullptr) {
            QString error;
            {
                auto database = QSqlDatabase::addDatabase("QSQLITE", "b1-upgrade");
                database.setDatabaseName(catalog);
                if (!database.open())
                    error = database.lastError().text();
                QSqlQuery query(database);
                for (const auto &statement : statements) {
                    if (error.isEmpty() && !query.exec(statement))
                        error = statement + ": " + query.lastError().text();
                }
                if (result && error.isEmpty() && query.next())
                    *result = query.value(0);
                query.finish();
                database.close();
            }
            QSqlDatabase::removeDatabase("b1-upgrade");
            return error;
        };
        const auto scalar = [&](const QString &statement) {
            QVariant value;
            const QString error = sql({statement}, &value);
            return error.isEmpty() ? value : QVariant(error);
        };
        {
            // Imported with no sidecar: a has no metadata at all, b only a keyword.
            Backend backend;
            backend.openCatalog(catalog, {QUrl::fromLocalFile(paths[0]), QUrl::fromLocalFile(paths[1]),
                                          QUrl::fromLocalFile(paths[2])});
            QTRY_VERIFY(backend.photoModel()->rowCount() == 3 && !backend.busy());
            QCOMPARE(backend.addKeyword("Sea", photoKey(backend.photoModel(), paths[1])), QString());
            QTRY_VERIFY(!backend.catalogSaving());
            QVERIFY2(backend.catalogSaveError().isEmpty(), qPrintable(backend.catalogSaveError()));
        }
        QCOMPARE(scalar("SELECT count(*) FROM photo_metadata").toInt(), 1);
        // As the older build leaves it: v12's photo_metadata, and b's keyword without a metadata row.
        // Without v14's watch folders (issue #240) too.
        QStringList downgrade{"DROP TABLE watch_folders"};
        for (const auto &field : iptc::fields)
            downgrade << QString("ALTER TABLE photo_metadata DROP COLUMN %1").arg(QLatin1String(field.column));
        downgrade << "ALTER TABLE photo_metadata DROP COLUMN iptc_unread" << "DELETE FROM photo_metadata"
                  << "PRAGMA user_version = 12";
        QCOMPARE(sql(downgrade), QString());
        QCOMPARE(scalar("SELECT count(*) FROM photo_keywords").toInt(), 1);
        // Another app's sidecars, written by Exiv2.
        const QList<MetadataValue> theirs{{"Xmp.dc.title", "lang=x-default Harbour"},
                                          {"Xmp.photoshop.City", "Aarhus"},
                                          {"Xmp.photoshop.Headline", "Boats"},
                                          {iptc::contactInfoKey, "", "Struct"},
                                          {"Xmp.iptc.CreatorContactInfo/Iptc4xmpCore:CiEmailWork", "bo@example.com"}};
        for (const QString name : {"a", "b", "c"})
            QCOMPARE(writeSidecar(dir.filePath(name + ".xmp"), theirs), QString());

        Backend backend;
        backend.openCatalog(catalog, {});
        QTRY_VERIFY(backend.photoModel()->rowCount() == 3 && !backend.busy());
        QCOMPARE(scalar("PRAGMA user_version").toInt(), 14);
        QCOMPARE(scalar("SELECT count(*) FROM photo_metadata").toInt(), 0);
        // c is removed and put back first; its undo stores the photo's metadata, every field unread.
        QCOMPARE(backend.removePhotos({photoKey(backend.photoModel(), paths[2])}), QString());
        QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog());
        QCOMPARE(backend.undoFileOperation(), QString());
        QTRY_VERIFY(backend.photoModel()->rowCount() == 3 && !backend.catalogSaving() && backend.canBackupCatalog());
        QVERIFY2(backend.catalogSaveError().isEmpty(), qPrintable(backend.catalogSaveError()));
        for (int index : {0, 1, 2}) {
            const QString key = photoKey(backend.photoModel(), paths[index]);
            QCOMPARE(backend.setMetadataField("title", "Mine", key), QString());
            QTRY_VERIFY(!backend.catalogSaving());
            QVERIFY2(backend.catalogSaveError().isEmpty(), qPrintable(backend.catalogSaveError()));
            QCOMPARE(finishSidecarWrite(backend, key), QString("conflict"));
            QCOMPARE(finishSidecarWrite(backend, key, true), QString());
            QTRY_VERIFY(!backend.catalogSaving());
            const auto read = readSidecar(dir.filePath(QFileInfo(paths[index]).completeBaseName() + ".xmp"));
            QVERIFY2(read.readOk, qPrintable(read.error));
            QCOMPARE(read.title, QString("Mine"));
            QCOMPARE(read.iptc[iptc::City], QString("Aarhus"));
            QCOMPARE(read.iptc[iptc::Headline], QString("Boats"));
            QCOMPARE(read.iptc[iptc::ContactEmail], QString("bo@example.com"));
            // The title edit created the row with every IPTC field still unread.
            QCOMPARE(scalar(QString("SELECT iptc_unread FROM photo_metadata WHERE photo_id = '%1'").arg(key)).toLongLong(),
                     qlonglong(iptc::allFields));
        }
        // b's keyword survived, now beside a metadata row.
        QCOMPARE(scalar("SELECT count(*) FROM photo_keywords").toInt(), 1);
        QCOMPARE(scalar("SELECT count(*) FROM photo_metadata").toInt(), 3);
    }

    // Issue #235 review B1: a photo imported under v13 with no sidecar owns none of its IPTC fields, so
    // when another app's sidecar appears later, overwriting it keeps its IPTC. Once the sidecar is
    // loaded, the catalog owns the fields and clearing one removes it.
    void sidecarsAppearingAfterImportKeepTheirIptc() {
        SidecarFixture f;
        QVERIFY(f.start());
        const QString path = f.photo("IMG_0001.png");
        QVERIFY(f.importPaths({path}));
        const QString key = f.key("IMG_0001.png");
        QVERIFY(!f.stored(key).metadata);
        QCOMPARE(writeSidecar(f.shoot("IMG_0001.xmp"), {{"Xmp.dc.title", "lang=x-default Harbour"},
                                                        {"Xmp.photoshop.City", "Aarhus"},
                                                        {"Xmp.photoshop.Headline", "Boats"},
                                                        {"Xmp.iptc.Location", "Quay"},
                                                        {iptc::contactInfoKey, "", "Struct"},
                                                        {"Xmp.iptc.CreatorContactInfo/Iptc4xmpCore:CiEmailWork",
                                                         "bo@example.com"}}),
                 QString());
        QCOMPARE(f.metadata.setField("title", "Mine", key), QString());
        QVERIFY(f.settle());
        QCOMPARE(finishSidecarWrite(f.metadata, key), QString("conflict"));
        QCOMPARE(finishSidecarWrite(f.metadata, key, true), QString());
        QVERIFY(f.settle());
        auto read = readSidecar(f.shoot("IMG_0001.xmp"));
        QVERIFY2(read.readOk, qPrintable(read.error));
        QCOMPARE(read.title, QString("Mine"));
        QCOMPARE(read.iptc[iptc::City], QString("Aarhus"));
        QCOMPARE(read.iptc[iptc::Headline], QString("Boats"));
        QCOMPARE(read.iptc[iptc::Sublocation], QString("Quay"));
        QCOMPARE(read.iptc[iptc::ContactEmail], QString("bo@example.com"));
        QCOMPARE(f.stored(key).metadata->iptcUnread, iptc::allFields);

        // Loaded, the fields are the catalog's: a cleared city leaves the file at the next write.
        QCOMPARE(f.metadata.loadSidecar(key), QString());
        QCOMPARE(f.library.photo(0).metadata.iptcUnread, quint32(0));
        QCOMPARE(f.metadata.setField("city", "", key), QString());
        QVERIFY(f.settle());
        QCOMPARE(finishSidecarWrite(f.metadata, key), QString());
        QVERIFY(f.settle());
        QByteArray bytes;
        read = readSidecar(f.shoot("IMG_0001.xmp"), &bytes);
        QVERIFY2(read.readOk, qPrintable(read.error));
        QCOMPARE(read.iptc[iptc::City], QString());
        QCOMPARE(read.iptc[iptc::Headline], QString("Boats"));
        QVERIFY(!bytes.contains("Aarhus"));
    }

    void importSeedsMetadataFromSidecarsWithoutChangingThem() {
        SidecarFixture f;
        QVERIFY(f.start());
        // A RAW+JPEG pair stands in as a JPEG and a PNG sharing a basename. The JPEG records the capture
        // second the sidecar names; the PNG records no capture time.
        const QString jpeg = f.photo("IMG_0001.jpg", {{"Exif.Photo.DateTimeOriginal", "2024:06:15 14:30:45"}});
        const QString png = f.photo("IMG_0001.png");
        QVERIFY(!jpeg.isEmpty() && !png.isEmpty());
        QCOMPARE(writeSidecar(f.shoot("IMG_0001.xmp"), {
            {"Xmp.dc.title", "lang=x-default Harbour at dawn"},
            {"Xmp.dc.description", "lang=x-default First line\nSecond line"},
            {"Xmp.dc.creator", "Ada"},
            {"Xmp.dc.rights", "lang=x-default © 2024 Ada"},
            {"Xmp.dc.subject", "Harbour"},
            {"Xmp.dc.subject", "beach"},
            // A repeat by keywordKey, and one too long for the catalog: dropped, not fatal.
            {"Xmp.dc.subject", "BEACH"},
            {"Xmp.dc.subject", QString(MetadataLimits::maxKeywordLength + 1, 'k')},
            {"Xmp.exif.DateTimeOriginal", "2024-06-15T14:30:45+02:00"},
            {"Xmp.xmp.Rating", "5"},
        }), QString());
        // darktable's name beside the PNG, with other bytes: the basename sidecar still wins, noted.
        QCOMPARE(writeSidecar(f.shoot("IMG_0001.png.xmp"), {{"Xmp.dc.title", "lang=x-default darktable"}}), QString());
        // Only darktable's name: it is read. Hand-written, with a field in a namespace Photo Lab doesn't know.
        const QString onlyLong = f.photo("IMG_0002.png");
        QVERIFY(SidecarFixture::writeBytes(
            f.shoot("IMG_0002.png.xmp"),
            "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
            "<rdf:Description rdf:about=\"\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\" "
            "xmlns:acme=\"http://example.com/acme/1.0/\" acme:Kept=\"yes\">"
            "<dc:subject><rdf:Bag><rdf:li>Sea</rdf:li></rdf:Bag></dc:subject>"
            "<acme:Notes>Unknown field</acme:Notes></rdf:Description></rdf:RDF></x:xmpmeta>"));
        // Case variants are not the sidecar's name: an upper-case extension or basename is ignored.
        const QString upperExtension = f.photo("IMG_0003.png");
        QCOMPARE(writeSidecar(f.shoot("IMG_0003.XMP"), {{"Xmp.dc.title", "lang=x-default Upper"}}), QString());
        const QString lowerBase = f.photo("img_0004.png");
        QCOMPARE(writeSidecar(f.shoot("IMG_0004.xmp"), {{"Xmp.dc.title", "lang=x-default Other case"}}), QString());
        // Malformed XML: noted, and the photo imports without it.
        const QString malformed = f.photo("IMG_0005.png");
        QVERIFY(SidecarFixture::writeBytes(f.shoot("IMG_0005.xmp"), "<x:xmpmeta><rdf:RDF><unclosed></x:xmpmeta>"));
        // A symlink is never followed, even to a valid sidecar.
        const QString linked = f.photo("IMG_0006.png");
        QCOMPARE(writeSidecar(f.dir.filePath("elsewhere.xmp"), {{"Xmp.dc.title", "lang=x-default Elsewhere"}}), QString());
        QVERIFY(QFile::link(f.dir.filePath("elsewhere.xmp"), f.shoot("IMG_0006.xmp")));
        // Larger than the limit: refused unread.
        const QString oversize = f.photo("IMG_0007.png");
        QVERIFY(SidecarFixture::writeBytes(f.shoot("IMG_0007.xmp"), QByteArray(MetadataLimits::maxSidecarBytes + 1, ' ')));
        const QString none = f.photo("IMG_0008.png");
        // A FIFO in the sidecar's place is refused without opening it, so it can't block the import.
        const QString fifo = f.photo("IMG_0009.png");
        QCOMPARE(::mkfifo(QFile::encodeName(f.shoot("IMG_0009.xmp")).constData(), 0600), 0);

        const auto before = folderSnapshot(f.shoot());
        const auto elsewhere = folderSnapshot(f.dir.path()).value("elsewhere.xmp");
        QVERIFY(f.importPaths({jpeg, png, onlyLong, upperExtension, lowerBase, malformed, linked, oversize, none, fifo}));
        QCOMPARE(f.library.count(), 10);
        // Nothing beside the originals changed or appeared: every original and sidecar keeps its bytes and
        // modification time, and so does the symlink's target.
        QCOMPARE(folderSnapshot(f.shoot()), before);
        QCOMPARE(folderSnapshot(f.dir.path()).value("elsewhere.xmp"), elsewhere);
        QCOMPARE(f.notes, QStringList{"unreadable 4 differing 1"});
        QVERIFY(f.session.saveError().isEmpty());

        // Both photos of the pair read IMG_0001.xmp, and record its hash, size, and modification time.
        const QString sidecar = f.shoot("IMG_0001.xmp");
        for (const QString name : {"IMG_0001.jpg", "IMG_0001.png"}) {
            const auto &photo = f.library.photo(f.row(name));
            QCOMPARE(photo.metadata.title, QString("Harbour at dawn"));
            QCOMPARE(photo.metadata.caption, QString("First line\nSecond line"));
            QCOMPARE(photo.metadata.creator, QString("Ada"));
            QCOMPARE(photo.metadata.copyright, QString("© 2024 Ada"));
            QCOMPARE(photo.metadata.keywords, (QStringList{"beach", "Harbour"}));
            QCOMPARE(photo.metadata.sidecarSha256, sha256Of(sidecar));
            QCOMPARE(photo.metadata.sidecarSize, std::optional<qint64>(QFileInfo(sidecar).size()));
            QCOMPARE(photo.metadata.sidecarMtimeNs, std::optional<qint64>(mtimeNsOf(sidecar)));
            QCOMPARE(photo.culling.rating, 5);
            const auto stored = f.stored(photo.id);
            QVERIFY2(stored.metadata, qPrintable(name));
            QCOMPARE(*stored.metadata, photo.metadata);
            QCOMPARE(stored.culling.rating, 5);
            QCOMPARE(f.shown(name).value("sidecar").toString(), QString("read"));
            QCOMPARE(f.shown(name).value("sidecarName").toString(), QString("IMG_0001.xmp"));
        }
        // The sidecar's date names the JPEG's own capture second, so it adds nothing there; the PNG has
        // none, so the date and its stated offset become the override.
        QCOMPARE(f.library.photo(f.row("IMG_0001.jpg")).metadata.captureOverride, QString());
        QCOMPARE(f.library.photo(f.row("IMG_0001.png")).metadata.captureOverride, QString("2024-06-15T14:30:45+02:00"));

        QCOMPARE(f.library.photo(f.row("IMG_0002.png")).metadata.keywords, QStringList{"Sea"});
        QCOMPARE(f.shown("IMG_0002.png").value("sidecarName").toString(), QString("IMG_0002.png.xmp"));
        QCOMPARE(f.library.photo(f.row("IMG_0002.png")).metadata.sidecarSha256, sha256Of(f.shoot("IMG_0002.png.xmp")));
        for (const QString name : {"IMG_0003.png", "img_0004.png", "IMG_0008.png"}) {
            QCOMPARE(f.shown(name).value("sidecar").toString(), QString("none"));
            QCOMPARE(f.library.photo(f.row(name)).metadata, PhotoMetadata{});
            QVERIFY2(!f.stored(f.library.photo(f.row(name)).id).metadata, qPrintable(name));
        }
        for (const QString name : {"IMG_0005.png", "IMG_0006.png", "IMG_0007.png", "IMG_0009.png"}) {
            QCOMPARE(f.shown(name).value("sidecar").toString(), QString("unreadable"));
            QCOMPARE(f.library.photo(f.row(name)).metadata, PhotoMetadata{});
            QVERIFY2(!f.stored(f.library.photo(f.row(name)).id).metadata, qPrintable(name));
        }

        // After a reload the recorded stamp still says a sidecar was read; its name isn't stored.
        f.library.replaceFromCatalog(f.contents());
        QCOMPARE(f.shown("IMG_0001.png").value("sidecar").toString(), QString("read"));
        QCOMPARE(f.shown("IMG_0001.png").value("sidecarName").toString(), QString());
        // Without a recorded stamp nothing is known after a reload, so nothing is claimed: not for an
        // unreadable sidecar, and not for a photo that had none.
        for (const QString name : {"IMG_0005.png", "IMG_0008.png"}) {
            QCOMPARE(f.shown(name).value("sidecar").toString(), QString());
            QCOMPARE(f.shown(name).value("sidecarName").toString(), QString());
        }
        QCOMPARE(folderSnapshot(f.shoot()), before);
    }

    // Issue #233: a new import takes a sidecar's 1 to 5 stars; anything else leaves the photo unrated,
    // unflagged, and imported with the sidecar's other fields.
    void importSeedsStarRatingsFromSidecars() {
        SidecarFixture f;
        QVERIFY(f.start());
        QVERIFY(lightroomSidecar("1") != lightroomSidecar("5"));
        QVERIFY(lightroomSidecar("5").contains("xmp:Rating=\"5\""));
        QVERIFY(!lightroomSidecar({}).contains("xmp:Rating"));
        const QList<QPair<QByteArray, int>> cases{
            {"1", 1}, {"2", 2}, {"3", 3}, {"4", 4}, {"5", 5},
            // Missing, unrated, rejected, out of range, and malformed.
            {QByteArray(), 0}, {"0", 0}, {"-1", 0}, {"-2", 0}, {"6", 0}, {"99999999999", 0},
            {"", 0}, {"3.5", 0}, {"five", 0}, {"4 stars", 0},
        };
        QStringList paths;
        for (int i = 0; i < cases.size(); ++i) {
            const QString base = QString("RATED_%1").arg(i, 2, 10, QChar('0'));
            paths << f.photo(base + ".png");
            QVERIFY(!paths.last().isEmpty());
            QVERIFY(SidecarFixture::writeBytes(f.shoot(base + ".xmp"), lightroomSidecar(cases[i].first)));
        }
        // The rating as an element rather than an attribute, as Capture One or Bridge writes it.
        const QString element = f.photo("ELEMENT.png");
        QVERIFY(SidecarFixture::writeBytes(f.shoot("ELEMENT.xmp"), realisticSidecars().at(3)));
        // An unreadable sidecar's rating isn't guessed at, and a photo with no sidecar is unrated.
        const QString broken = f.photo("BROKEN.png");
        QVERIFY(SidecarFixture::writeBytes(f.shoot("BROKEN.xmp"), lightroomSidecar("5").replace("</rdf:RDF>", "")));
        const QString bare = f.photo("BARE.png");

        const auto before = folderSnapshot(f.shoot());
        QVERIFY(f.importPaths(paths + QStringList{element, broken, bare}));
        QCOMPARE(f.library.count(), int(cases.size()) + 3);
        // Every original and sidecar keeps its bytes and modification time.
        QCOMPARE(folderSnapshot(f.shoot()), before);
        QCOMPARE(f.notes, QStringList{"unreadable 1 differing 0"});
        QVERIFY2(f.session.saveError().isEmpty(), qPrintable(f.session.saveError()));

        const auto check = [&](const QString &name, int rating) {
            const int row = f.row(name);
            const auto &photo = f.library.photo(row);
            const auto stored = f.stored(photo.id);
            return photo.culling.rating == rating && photo.culling.flag == 0 && photo.culling.label == 0 &&
                stored.culling.rating == rating && stored.culling.flag == 0 && stored.culling.label == 0 &&
                f.library.model()->rating(row) == rating;
        };
        const auto checkAll = [&] {
            for (int i = 0; i < cases.size(); ++i) {
                const QString name = QFileInfo(paths[i]).fileName();
                QVERIFY2(check(name, cases[i].second), qPrintable(name + ": " + cases[i].first));
                QCOMPARE(f.library.photo(f.row(name)).metadata.keywords,
                         (QStringList{"Places|Denmark|Copenhagen", "Sea"}));
            }
            QVERIFY(check("ELEMENT.png", 4));
            QVERIFY(check("BROKEN.png", 0));
            QVERIFY(check("BARE.png", 0));
        };
        checkAll();
        if (QTest::currentTestFailed())
            return;
        f.library.replaceFromCatalog(f.contents());
        checkAll();
    }

    // Issue #233, part 2: a new import takes a sidecar's lr:hierarchicalSubject entries at their paths, and
    // drops the plain keywords that are a part of them. The sidecars are hand-made in Lightroom's form.
    void importSeedsNestedKeywordsFromSidecars() {
        SidecarFixture f;
        QVERIFY(f.start());
        const QString copenhagen = "Places|Denmark|Copenhagen";
        struct Case {
            QString name;
            QStringList plain, nested, expected;
        };
        const QList<Case> cases{
            {"KW_PATH", {"Copenhagen"}, {copenhagen}, {copenhagen}},
            {"KW_PARTS", {"Places", "Denmark", "Copenhagen", "Sea"}, {copenhagen}, {copenhagen, "Sea"}},
            // The parts are matched as keywords are, whatever their case.
            {"KW_PARTS_CASE", {"PLACES", "denmark", "Sea"}, {copenhagen}, {copenhagen, "Sea"}},
            {"KW_PARENT", {"Places", "Denmark", "Copenhagen"}, {"Places|Denmark", copenhagen}, {"Places|Denmark", copenhagen}},
            {"KW_PARIS", {"Paris"}, {"France|Paris", "Texas|Paris"}, {"France|Paris", "Texas|Paris"}},
            // Another photo's paths don't decide what this one's plain keywords are.
            {"KW_PLAIN", {"Sea", "Copenhagen"}, {}, {"Copenhagen", "Sea"}},
            // A top-level keyword is listed in the hierarchy too, as one part.
            {"KW_TOP", {"Sea"}, {"Sea"}, {"Sea"}},
        };
        QStringList paths;
        for (const auto &item : cases) {
            paths << f.photo(item.name + ".png");
            QVERIFY(SidecarFixture::writeBytes(f.shoot(item.name + ".xmp"), keywordSidecar(item.plain, item.nested)));
        }
        const auto before = folderSnapshot(f.shoot());
        QCOMPARE(before.size(), 2 * cases.size());
        QVERIFY(f.importPaths(paths));
        QCOMPARE(folderSnapshot(f.shoot()), before);
        QCOMPARE(f.library.count(), int(cases.size()));
        QVERIFY(f.notes.isEmpty());

        const auto check = [&] {
            for (const auto &item : cases) {
                const auto &photo = f.library.photo(f.row(item.name + ".png"));
                QVERIFY2(photo.metadata.keywords == item.expected,
                         qPrintable(item.name + ": " + photo.metadata.keywords.join(", ")));
                QCOMPARE(f.stored(photo.id).metadata->keywords, item.expected);
            }
            // The parents exist once, though two photos came with them.
            QStringList tree;
            for (const auto &path : treePaths(f.library.keywordTree())) {
                if (path.contains('|') || path == "Places" || path == "France" || path == "Texas")
                    tree << path;
            }
            QCOMPARE(tree, (QStringList{"France", "France|Paris", "Places", "Places|Denmark", copenhagen, "Texas", "Texas|Paris"}));
        };
        check();
        if (QTest::currentTestFailed())
            return;
        f.library.replaceFromCatalog(f.contents());
        check();
    }

    // Issue #233, part 2: a hierarchy entry with a part the catalog can't store is skipped whole; the photo
    // and its other keywords still import.
    void importSkipsHierarchyEntriesItCannotStore() {
        SidecarFixture f;
        QVERIFY(f.start());
        const QString longest(MetadataLimits::maxKeywordLength, 'a');
        const QString deepest = QStringList(MetadataLimits::maxKeywordDepth, "d").join('|');
        const QList<QPair<QString, QString>> bad{
            {"KW_BAD_BLANK_MIDDLE", "Animals||Dog"},
            {"KW_BAD_BLANK_FIRST", "|Animals"},
            {"KW_BAD_BLANK_LAST", "Animals|"},
            {"KW_BAD_SPACES", "Animals|  |Dog"},
            {"KW_BAD_ALL_BLANK", "|"},
            {"KW_BAD_LONG_LEAF", "Animals|" + longest + "a"},
            {"KW_BAD_LONG_PARENT", longest + "a|Dog"},
            {"KW_BAD_TAB", "Animals|Big&#9;Dog"},
            {"KW_BAD_NEWLINE", "Big&#10;Animals|Dog"},
            {"KW_BAD_NEXT_LINE", "Animals|Dog&#133;s"},
            {"KW_BAD_DEPTH", deepest + "|d"},
            // At the edge of a part, where trimming would hide it.
            {"KW_BAD_TAB_LEADING", "Animals|&#9;Dog"},
            {"KW_BAD_TAB_TRAILING", "Animals|Dog&#9;"},
            {"KW_BAD_NEWLINE_LEADING", "Animals|&#10;Dog"},
            {"KW_BAD_NEWLINE_TRAILING", "Animals|Dog&#10;"},
            {"KW_BAD_NEXT_LINE_LEADING", "Animals|&#133;Dog"},
            {"KW_BAD_NEXT_LINE_TRAILING", "Animals|Dog&#133;"},
            {"KW_BAD_TAB_FIRST", "&#9;Animals|Dog"},
            {"KW_BAD_TAB_PARENT", "Animals&#9;|Dog"},
        };
        QStringList paths;
        for (const auto &[name, entry] : bad) {
            paths << f.photo(name + ".png");
            QVERIFY(SidecarFixture::writeBytes(f.shoot(name + ".xmp"),
                                               keywordSidecar({"Sea", "Dog"}, {entry, "Places|Denmark|Copenhagen"})));
        }
        // Spaces around a part are only trimmed, and the longest part and the deepest path the limits allow
        // still import.
        paths << f.photo("KW_SPACES.png");
        QVERIFY(SidecarFixture::writeBytes(f.shoot("KW_SPACES.xmp"), keywordSidecar({"Sea", "Dog"}, {" Animals | Dog "})));
        paths << f.photo("KW_LIMITS.png");
        QVERIFY(SidecarFixture::writeBytes(f.shoot("KW_LIMITS.xmp"), keywordSidecar({"Sea"}, {"Animals|" + longest, deepest})));
        const auto before = folderSnapshot(f.shoot());
        QVERIFY(f.importPaths(paths));
        QCOMPARE(folderSnapshot(f.shoot()), before);
        QCOMPARE(f.library.count(), int(bad.size()) + 2);
        QVERIFY(f.notes.isEmpty());
        QVERIFY2(f.session.saveError().isEmpty(), qPrintable(f.session.saveError()));
        for (const auto &[name, entry] : bad) {
            const auto &photo = f.library.photo(f.row(name + ".png"));
            // "Dog" is no part of an entry that was kept, so it stays a plain keyword.
            const QStringList expected{"Dog", "Places|Denmark|Copenhagen", "Sea"};
            QVERIFY2(photo.metadata.keywords == expected, qPrintable(name + ": " + photo.metadata.keywords.join(", ")));
            QCOMPARE(f.stored(photo.id).metadata->keywords, expected);
            QCOMPARE(photo.culling.rating, 3);
        }
        QCOMPARE(f.library.photo(f.row("KW_SPACES.png")).metadata.keywords, (QStringList{"Animals|Dog", "Sea"}));
        const auto &limits = f.library.photo(f.row("KW_LIMITS.png"));
        QCOMPARE(limits.metadata.keywords, (QStringList{"Animals|" + longest, deepest, "Sea"}));
        QCOMPARE(f.stored(limits.id).metadata->keywords, limits.metadata.keywords);
    }

    // Two hierarchy items the sidecar reader refuses the whole file for, as it did before it read the hierarchy,
    // since writing the file back would lose them: one with no text at all, and one holding a delete character
    // (U+007F). The photo still imports, without the sidecar's fields, and the import says so.
    void importReportsSidecarsWithHierarchyItemsItCannotKeep() {
        SidecarFixture f;
        QVERIFY(f.start());
        const QStringList paths{f.photo("KW_NO_TEXT.png"), f.photo("KW_DELETE.png")};
        QVERIFY(SidecarFixture::writeBytes(f.shoot("KW_NO_TEXT.xmp"), keywordSidecar({"Sea"}, {"", "Places|Denmark|Copenhagen"})));
        QVERIFY(SidecarFixture::writeBytes(f.shoot("KW_DELETE.xmp"),
                                           keywordSidecar({"Sea"}, {"Animals|Dog&#127;s", "Places|Denmark|Copenhagen"})));
        QVERIFY(f.importPaths(paths));
        QCOMPARE(f.library.count(), 2);
        QCOMPARE(f.notes, QStringList{"unreadable 2 differing 0"});
        QCOMPARE(f.library.photo(0).metadata, PhotoMetadata{});
        QCOMPARE(f.library.photo(1).metadata, PhotoMetadata{});
    }

    // Issue #233, part 2: a path the library already has, on a photo or only in its tree, is reused in its
    // spelling, and so is a known parent of a new keyword.
    void importReusesKeywordPathsInAnyCase() {
        SidecarFixture f;
        QVERIFY(f.start());
        QCOMPARE(f.metadata.createKeyword("Places|Denmark|Copenhagen"), QString());
        QVERIFY(f.settle());
        QStringList paths{f.photo("KW_CASE_1.png"), f.photo("KW_CASE_2.png")};
        QVERIFY(SidecarFixture::writeBytes(f.shoot("KW_CASE_1.xmp"),
                                           keywordSidecar({"copenhagen"}, {"PLACES|denmark|COPENHAGEN", "places|DENMARK|Aarhus"})));
        QVERIFY(SidecarFixture::writeBytes(f.shoot("KW_CASE_2.xmp"),
                                           keywordSidecar({"aarhus"}, {"Places|Denmark|AARHUS", "PLACES|Sweden"})));
        QVERIFY(f.importPaths(paths));
        const QStringList tree{"Places", "Places|Denmark", "Places|Denmark|Aarhus", "Places|Denmark|Copenhagen", "Places|Sweden"};
        const auto check = [&] {
            QCOMPARE(f.library.photo(f.row("KW_CASE_1.png")).metadata.keywords,
                     (QStringList{"Places|Denmark|Aarhus", "Places|Denmark|Copenhagen"}));
            QCOMPARE(f.library.photo(f.row("KW_CASE_2.png")).metadata.keywords,
                     (QStringList{"Places|Denmark|Aarhus", "Places|Sweden"}));
            QCOMPARE(treePaths(f.library.keywordTree()), tree);
        };
        check();
        if (QTest::currentTestFailed())
            return;
        const auto contents = f.contents();
        QCOMPARE(treePaths(contents.keywordTree), tree);
        f.library.replaceFromCatalog(contents);
        check();
    }

    // Issue #233, part 2: a plain keyword that is written as a path the photo also has nested is on the photo
    // once, in the catalog's order, on import and on "Load from sidecar", before and after a reload.
    void plainPathsAndNestedOnesAreOneKeyword() {
        SidecarFixture f;
        QVERIFY(f.start());
        const QString path = f.photo("KW_TWICE.png");
        const auto check = [&](const QStringList &expected) {
            QCOMPARE(f.library.photo(0).metadata.keywords, expected);
            QCOMPARE(f.stored(f.library.photo(0).id).metadata->keywords, expected);
            f.library.replaceFromCatalog(f.contents());
            QCOMPARE(f.library.photo(0).metadata.keywords, expected);
        };
        // "A ~" sorts between "A | B" and "A|B".
        QVERIFY(SidecarFixture::writeBytes(f.shoot("KW_TWICE.xmp"), keywordSidecar({"A | B", "A ~", "Sea"}, {"A|B"})));
        QVERIFY(f.importPaths({path}));
        check({"A ~", "A|B", "Sea"});
        if (QTest::currentTestFailed())
            return;
        QVERIFY(SidecarFixture::writeBytes(f.shoot("KW_TWICE.xmp"), keywordSidecar({"C | D", "C ~", "Sea"}, {"C|D"})));
        QCOMPARE(f.metadata.loadSidecar(f.library.photo(0).id), QString());
        QVERIFY(f.settle());
        check({"C ~", "C|D", "Sea"});
    }

    // Issue #233, part 2: paths added to the keyword tree a batch at a time leave it as the catalog loads it:
    // each path and parent once, in order, whatever their case, with the synonyms it had.
    void keywordTreeStaysOrderedAcrossBatches() {
        SidecarFixture f;
        QVERIFY(f.start());
        QCOMPARE(f.metadata.createKeyword("Mid|One"), QString());
        QCOMPARE(f.metadata.setKeywordSynonyms("Mid|One", "Uno"), QString());
        const QList<QStringList> batches{{"Zoo|Ape", "\u00C5rhus|Harbour", "Alps|Lake"},
                                         {},
                                         {"mid|ONE", "Mid|\U0001F30A", "Mid|\uFF21", "Mid", "Alps 2|Lake"},
                                         {"Alps|Lake|Shore", "ZOO|Bear", "\u00E5rhus|Bay"}};
        for (const auto &batch : batches)
            addToKeywordTree(f.library, batch);
        QCOMPARE(treePaths(f.library.keywordTree()),
                 (QStringList{"Alps", "Alps 2", "Alps 2|Lake", "Alps|Lake", "Alps|Lake|Shore", "Mid", "Mid|One", "Mid|\uFF21",
                              "Mid|\U0001F30A", "Zoo", "Zoo|Ape", "ZOO|Bear", "\u00C5rhus", "\u00E5rhus|Bay",
                              "\u00C5rhus|Harbour"}));
        QCOMPARE(f.library.keywordTree()[6].synonyms, QStringList{"Uno"});
    }

    // Issue #233, part 2: a copy import takes the nested keywords, importing a cataloged photo or a byte
    // duplicate again leaves its keywords alone, and "Load from sidecar" replaces them and keeps them nested.
    void nestedKeywordsOnCopyRepeatAndLoad() {
        SidecarFixture f;
        QVERIFY(f.start());
        const QString copenhagen = "Places|Denmark|Copenhagen";
        const QString source = f.photo("KW_COPY.png");
        QVERIFY(SidecarFixture::writeBytes(f.shoot("KW_COPY.xmp"),
                                           keywordSidecar({"Places", "Denmark", "Copenhagen", "Sea"}, {copenhagen})));
        const QString path = f.photo("KW_AGAIN.png");
        QVERIFY(SidecarFixture::writeBytes(f.shoot("KW_AGAIN.xmp"), keywordSidecar({"Copenhagen", "Sea"}, {copenhagen})));
        auto before = folderSnapshot(f.shoot());
        QVERIFY(QDir().mkpath(f.dir.filePath("copies")));
        f.import.importCopies({QUrl::fromLocalFile(source)}, f.dir.filePath("copies"));
        QVERIFY(f.finishImport());
        QCOMPARE(f.library.count(), 1);
        QCOMPARE(f.library.photo(0).metadata.keywords, (QStringList{copenhagen, "Sea"}));
        QCOMPARE(f.stored(f.library.photo(0).id).metadata->keywords, (QStringList{copenhagen, "Sea"}));
        QCOMPARE(QDir(f.dir.filePath("copies")).entryList(QDir::Files), QStringList{"KW_COPY.png"});
        QCOMPARE(folderSnapshot(f.shoot()), before);

        // Cataloged, then its keywords change here and in the sidecar; a byte duplicate has its own.
        QVERIFY(f.importPaths({path}));
        const QString id = f.key("KW_AGAIN.png");
        QCOMPARE(f.metadata.addKeyword("Mine", id), QString());
        QVERIFY(f.settle());
        const QStringList kept{"Mine", copenhagen, "Sea"};
        QVERIFY(SidecarFixture::writeBytes(f.shoot("KW_AGAIN.xmp"),
                                           keywordSidecar({"Places", "Sweden", "Lake"}, {"Places|Sweden", copenhagen})));
        QVERIFY(QFile::copy(path, f.shoot("KW_DUPLICATE.png")));
        QVERIFY(SidecarFixture::writeBytes(f.shoot("KW_DUPLICATE.xmp"), keywordSidecar({"Oslo"}, {"Places|Norway|Oslo"})));
        before = folderSnapshot(f.shoot());
        QVERIFY(f.importPaths({path, f.shoot("KW_DUPLICATE.png")}));
        QCOMPARE(f.library.count(), 2);
        QCOMPARE(f.library.photo(f.row("KW_AGAIN.png")).metadata.keywords, kept);
        QCOMPARE(f.stored(id).metadata->keywords, kept);
        QVERIFY(!treePaths(f.contents().keywordTree).contains("Places|Norway"));
        QCOMPARE(folderSnapshot(f.shoot()), before);

        // Load replaces them, and adds the new path to the tree at once, as the catalog does.
        QCOMPARE(f.metadata.loadSidecar(id), QString());
        const QStringList loaded{"Lake", copenhagen, "Places|Sweden"};
        QCOMPARE(f.library.photo(f.row("KW_AGAIN.png")).metadata.keywords, loaded);
        QVERIFY(treePaths(f.library.keywordTree()).contains("Places|Sweden"));
        QVERIFY(f.settle());
        QCOMPARE(f.stored(id).metadata->keywords, loaded);
        QVERIFY(treePaths(f.contents().keywordTree).contains("Places|Sweden"));
        QCOMPARE(folderSnapshot(f.shoot()), before);
    }

    // Issue #233, part 2: after an import, an explicit sidecar write keeps every hierarchy entry the file had.
    void sidecarWritesKeepTheImportedHierarchy() {
        SidecarFixture f;
        QVERIFY(f.start());
        const QStringList nested{"Places", "Places|Denmark", "Places|Denmark|Copenhagen", "France|Paris", "Texas|Paris",
                                 "NATURE|Sea", "nature|Lake"};
        QVERIFY(!f.photo("KW_WRITE.png").isEmpty());
        QVERIFY(SidecarFixture::writeBytes(f.shoot("KW_WRITE.xmp"),
                                           keywordSidecar({"Places", "Denmark", "Copenhagen", "Paris", "Texas", "Sea", "Boat"}, nested)));
        QCOMPARE(hierarchyEntries(f.shoot("KW_WRITE.xmp")), nested);
        QVERIFY(f.importPaths({f.shoot("KW_WRITE.png")}));
        const QString id = f.key("KW_WRITE.png");
        const QStringList imported = f.library.photo(0).metadata.keywords;
        QCOMPARE(imported, (QStringList{"Boat", "France|Paris", "nature|Lake", "nature|Sea", "Places", "Places|Denmark",
                                        "Places|Denmark|Copenhagen", "Texas|Paris"}));
        QCOMPARE(f.metadata.setField("title", "Harbour", id), QString());
        QCOMPARE(finishSidecarWrite(f.metadata, id), QString());
        QVERIFY(f.settle());
        QCOMPARE(readSidecar(f.shoot("KW_WRITE.xmp")).title, QString("Harbour"));
        QCOMPARE(hierarchyEntries(f.shoot("KW_WRITE.xmp")), nested);
        // Lightroom's settings are still there, and loading the written file gives the same keywords.
        QFile written(f.shoot("KW_WRITE.xmp"));
        QVERIFY(written.open(QIODevice::ReadOnly) && written.readAll().contains("crs:Exposure2012=\"+0.50\""));
        QCOMPARE(f.metadata.loadSidecar(id), QString());
        QVERIFY(f.settle());
        QCOMPARE(f.library.photo(0).metadata.keywords, imported);
        QVERIFY(stagedLeftovers(f.shoot()).isEmpty());
    }

    // Issue #233: an explicit sidecar write leaves every nested entry that import skipped in the file, after an
    // import and after "Load from sidecar", though the plain keyword it ends in is gone. Removing a nested
    // keyword Photo Lab did read still removes its entry.
    void sidecarWritesKeepHierarchyEntriesImportSkips() {
        SidecarFixture f;
        QVERIFY(f.start());
        const QString tooLong(MetadataLimits::maxKeywordLength + 1, 'a');
        const QString tooDeep = QStringList(MetadataLimits::maxKeywordDepth, "d").join('|') + "|Denmark";
        // Each with the entry as the file holds it, and as it reads.
        const struct { QString name, xml, text; } cases[] = {
            {"KW_KEEP_BLANK_MIDDLE", "Bad||Denmark", "Bad||Denmark"},
            {"KW_KEEP_BLANK_FIRST", "|Denmark", "|Denmark"},
            {"KW_KEEP_BLANK_LAST", "Denmark|", "Denmark|"},
            {"KW_KEEP_SPACES", "Bad|  |Denmark", "Bad|  |Denmark"},
            {"KW_KEEP_LONG_PARENT", tooLong + "|Denmark", tooLong + "|Denmark"},
            {"KW_KEEP_LONG_LEAF", "Denmark|" + tooLong, "Denmark|" + tooLong},
            {"KW_KEEP_TAB", "Bad|&#9;Denmark", "Bad|\tDenmark"},
            {"KW_KEEP_NEWLINE", "Bad|Denmark&#10;", "Bad|Denmark\n"},
            {"KW_KEEP_NEXT_LINE", "Bad|&#133;Denmark", "Bad|\u0085Denmark"},
            {"KW_KEEP_CONTROL_PARENT", "B&#9;ad|Denmark", "B\tad|Denmark"},
            {"KW_KEEP_DEPTH", tooDeep, tooDeep},
        };
        const QString copenhagen = "Places|Denmark|Copenhagen";
        QStringList paths;
        for (const auto &item : cases) {
            paths << f.photo(item.name + ".png");
            QVERIFY(SidecarFixture::writeBytes(f.shoot(item.name + ".xmp"), keywordSidecar({"Denmark"}, {copenhagen, item.xml})));
        }
        QVERIFY(f.importPaths(paths));
        for (const auto &item : cases) {
            const QString sidecar = f.shoot(item.name + ".xmp");
            const QString id = f.key(item.name + ".png");
            const auto keywords = [&] { return f.library.photo(f.row(item.name + ".png")).metadata.keywords; };
            const auto writes = [&](const QString &title, const QStringList &entries) {
                QCOMPARE(f.metadata.setField("title", title, id), QString());
                QCOMPARE(finishSidecarWrite(f.metadata, id), QString());
                QVERIFY(f.settle());
                const auto written = readSidecar(sidecar);
                QCOMPARE(written.title, title);
                QVERIFY2(!written.keywords.contains("Denmark"), qPrintable(item.name));
                QVERIFY2(hierarchyEntries(sidecar) == entries,
                         qPrintable(item.name + ": " + hierarchyEntries(sidecar).join(", ")));
            };
            QCOMPARE(keywords(), QStringList{copenhagen});
            writes("Imported", {copenhagen, item.text});
            if (QTest::currentTestFailed())
                return;

            QVERIFY(SidecarFixture::writeBytes(sidecar, keywordSidecar({"Denmark"}, {copenhagen, item.xml})));
            QCOMPARE(f.metadata.loadSidecar(id), QString());
            QVERIFY(f.settle());
            QCOMPARE(keywords(), QStringList{copenhagen});
            writes("Loaded", {copenhagen, item.text});
            if (QTest::currentTestFailed())
                return;

            QCOMPARE(f.metadata.removeKeyword(copenhagen, id), QString());
            QVERIFY(keywords().isEmpty());
            writes("Removed", {item.text});
            if (QTest::currentTestFailed())
                return;
        }
        QVERIFY(stagedLeftovers(f.shoot()).isEmpty());
    }

    // Issue #233, part 2, through the app: the imported path is in the keyword tree, a filter on its top
    // keyword finds the photo, and both hold after a restart and after a backup is restored.
    void importedKeywordPathsSurviveRestartAndRestore() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(QDir().mkpath(dir.filePath("shoot")));
        const QString nested = dir.filePath("shoot/KW_APP.png"), plain = dir.filePath("shoot/KW_APP_NONE.png");
        QCOMPARE(writeStampedPhoto(nested, {{"Exif.Image.ImageDescription", "nested"}}), QString());
        QCOMPARE(writeStampedPhoto(plain, {{"Exif.Image.ImageDescription", "plain"}}), QString());
        QVERIFY(SidecarFixture::writeBytes(dir.filePath("shoot/KW_APP.xmp"),
                                           keywordSidecar({"Places", "Denmark", "Copenhagen", "Sea"}, {"Places|Denmark|Copenhagen"})));
        const auto before = folderSnapshot(dir.filePath("shoot"));
        const auto check = [&](Backend &backend) {
            QStringList tree;
            for (const auto &keyword : backend.keywordTree())
                tree << keyword.toMap().value("path").toString();
            QCOMPARE(tree, (QStringList{"Places", "Places|Denmark", "Places|Denmark|Copenhagen", "Sea"}));
            auto *photos = backend.photoModel();
            const int row = photos->rowForPath(QFileInfo(nested).canonicalFilePath());
            QVERIFY(row >= 0);
            QCOMPARE(photos->data(photos->index(row), PhotoListModel::KeywordsRole).toStringList(),
                     (QStringList{"Places|Denmark|Copenhagen", "Sea"}));
            auto *library = backend.libraryModel();
            QCOMPARE(library->rowCount(), 2);
            QVERIFY(library->setLibraryFilter({}, 0, 2, -1, LibraryFilter::LibraryOrder, {"Places"}));
            QCOMPARE(library->rowCount(), 1);
            QCOMPARE(library->mapToSource(library->index(0, 0)).row(), row);
            QVERIFY(library->setLibraryFilter({}, 0, 2, -1, LibraryFilter::LibraryOrder));
        };
        const QString catalog = dir.filePath("catalog.sqlite3"), backup = dir.filePath("backup.sqlite3");
        {
            Backend backend;
            backend.openCatalog(catalog, {QUrl::fromLocalFile(nested), QUrl::fromLocalFile(plain)});
            QTRY_VERIFY(!backend.busy() && backend.sourceReady() && backend.photoModel()->rowCount() == 2);
            check(backend);
            if (QTest::currentTestFailed())
                return;
            QTRY_VERIFY(!backend.catalogSaving());
            backend.createCatalogBackup(QUrl::fromLocalFile(backup));
            QTRY_VERIFY(QFileInfo::exists(backup) && backend.canBackupCatalog());
        }
        {
            Backend backend;
            backend.openCatalog(catalog);
            QTRY_VERIFY(!backend.busy() && backend.sourceReady());
            check(backend);
            if (QTest::currentTestFailed())
                return;
        }
        {
            // Restored over another, empty catalog, so only the backup can bring the keywords.
            Backend backend;
            backend.openCatalog(dir.filePath("other.sqlite3"));
            QTRY_VERIFY(!backend.busy() && backend.canRestoreCatalog());
            QCOMPARE(backend.photoModel()->rowCount(), 0);
            backend.restoreCatalogBackup(QUrl::fromLocalFile(backup));
            QTRY_VERIFY(!backend.catalogTransfer() && !backend.busy() && backend.photoModel()->rowCount() == 2);
            QVERIFY2(backend.catalogTransferError().isEmpty(), qPrintable(backend.catalogTransferError()));
            check(backend);
        }
        QCOMPARE(folderSnapshot(dir.filePath("shoot")), before);
    }

    // Issue #233: once a photo is cataloged its rating is the catalog's. Importing it again and "Load from
    // sidecar" keep it, and a write keeps the file's own xmp:Rating.
    void catalogedRatingsIgnoreSidecars() {
        SidecarFixture f;
        QVERIFY(f.start());
        const QString path = f.photo("IMG_0020.png");
        const QString sidecar = f.shoot("IMG_0020.xmp");
        QVERIFY(SidecarFixture::writeBytes(sidecar, lightroomSidecar("4")));
        QVERIFY(f.importPaths({path}));
        const QString id = f.key("IMG_0020.png");
        QCOMPARE(f.stored(id).culling.rating, 4);
        const auto rate = [&](const Culling &culling) {
            f.library.setCulling(0, culling);
            f.session.enqueuePhoto(f.library.photo(0));
            f.session.queueSave();
            return f.settle();
        };
        const auto keeps = [&](int rating, int flag) {
            const auto &shown = f.library.photo(0).culling;
            const auto stored = f.stored(id).culling;
            return shown.rating == rating && shown.flag == flag && stored.rating == rating && stored.flag == flag;
        };
        QVERIFY(rate({2, 1, 0}));
        QVERIFY(keeps(2, 1));

        // The same path, and the same bytes under another name with its own rated sidecar.
        QVERIFY(SidecarFixture::writeBytes(sidecar, lightroomSidecar("5")));
        QVERIFY(QFile::copy(path, f.shoot("IMG_0021.png")));
        QVERIFY(SidecarFixture::writeBytes(f.shoot("IMG_0021.xmp"), lightroomSidecar("1")));
        auto before = folderSnapshot(f.shoot());
        QVERIFY(f.importPaths({path, f.shoot("IMG_0021.png")}));
        QCOMPARE(f.library.count(), 1);
        QVERIFY(keeps(2, 1));
        QCOMPARE(folderSnapshot(f.shoot()), before);

        // A rating cleared in Photo Lab isn't filled in again either.
        QVERIFY(rate({0, 0, 0}));
        QVERIFY(keeps(0, 0));
        QVERIFY(f.importPaths({path, f.shoot("IMG_0021.png")}));
        QCOMPARE(f.library.count(), 1);
        QVERIFY(keeps(0, 0));
        QVERIFY(rate({2, 1, 0}));

        QCOMPARE(f.metadata.loadSidecar(id), QString());
        QVERIFY(f.settle());
        QCOMPARE(f.library.photo(0).metadata.sidecarSha256, sha256Of(sidecar));
        QVERIFY(keeps(2, 1));
        QCOMPARE(folderSnapshot(f.shoot()), before);

        QCOMPARE(f.metadata.setField("title", "Mine", id), QString());
        QCOMPARE(finishSidecarWrite(f.metadata, id), QString());
        QVERIFY(f.settle());
        const auto written = readSidecar(sidecar);
        QVERIFY2(written.readOk, qPrintable(written.error));
        QCOMPARE(written.title, QString("Mine"));
        QCOMPARE(written.rating, std::optional<int>(5));
        QVERIFY(keeps(2, 1));

        // A sidecar without a rating, and a new one, don't gain the catalog's.
        QVERIFY(SidecarFixture::writeBytes(sidecar, lightroomSidecar({})));
        QCOMPARE(finishSidecarWrite(f.metadata, id), QString("conflict"));
        QCOMPARE(finishSidecarWrite(f.metadata, id, true), QString());
        QVERIFY(f.settle());
        QCOMPARE(readSidecar(sidecar).title, QString("Mine"));
        QVERIFY(!readSidecar(sidecar).rating);
        QVERIFY(QFile::remove(sidecar));
        QCOMPARE(finishSidecarWrite(f.metadata, id), QString());
        QVERIFY(f.settle());
        QCOMPARE(readSidecar(sidecar).title, QString("Mine"));
        QVERIFY(!readSidecar(sidecar).rating);
        QVERIFY(keeps(2, 1));
    }

    void sidecarStatusIsUnknownForPhotosCatalogedBeforeSidecarImport() {
        // A photo saved before import read sidecars, with metadata but no sidecar stamp, claims nothing,
        // even with a sidecar beside it now; one with a recorded stamp says it was read.
        SidecarFixture f;
        QVERIFY(f.start());
        const QString older = f.photo("OLD_0001.png");
        const QString stamped = f.photo("OLD_0002.png");
        QCOMPARE(writeSidecar(f.shoot("OLD_0001.xmp"), {{"Xmp.dc.title", "lang=x-default Beside"}}), QString());
        CatalogPhoto first{"old-1", older, QSize(32, 24), {}, f.shoot(), {}};
        first.metadata = PhotoMetadata{};
        first.metadata->title = "Typed earlier";
        CatalogPhoto second{"old-2", stamped, QSize(32, 24), {}, f.shoot(), {}};
        second.metadata = PhotoMetadata{};
        second.metadata->sidecarSha256 = QString(64, 'a');
        second.metadata->sidecarSize = 10;
        second.metadata->sidecarMtimeNs = 1;
        f.session.enqueue(first);
        f.session.enqueue(second);
        f.session.queueSave();
        QVERIFY(QTest::qWaitFor([&] { return !f.session.saving(); }));
        QVERIFY(f.session.saveError().isEmpty());
        f.library.replaceFromCatalog(f.contents());
        QCOMPARE(f.library.count(), 2);
        QCOMPARE(f.shown("OLD_0001.png").value("sidecar").toString(), QString());
        QCOMPARE(f.shown("OLD_0001.png").value("title").toString(), QString("Typed earlier"));
        QCOMPARE(f.shown("OLD_0002.png").value("sidecar").toString(), QString("read"));
        QCOMPARE(f.shown("OLD_0002.png").value("sidecarName").toString(), QString());
    }

    void importKeepsCatalogMetadataAndCopiesLeaveSidecarsBehind() {
        SidecarFixture f;
        QVERIFY(f.start());
        const QString path = f.photo("IMG_0010.png");
        QCOMPARE(writeSidecar(f.shoot("IMG_0010.xmp"), {{"Xmp.dc.title", "lang=x-default From sidecar"}}), QString());
        QVERIFY(f.importPaths({path}));
        const QString id = f.library.photo(0).id;
        QCOMPARE(f.library.photo(0).metadata.title, QString("From sidecar"));
        f.library.setSelected(0);
        QCOMPARE(f.metadata.setField("title", "Edited"), QString());
        QVERIFY(f.settle());

        // The sidecar changes; importing the same path, or the same bytes under another name with its
        // own sidecar, adds nothing and leaves the catalog's metadata alone.
        QCOMPARE(writeSidecar(f.shoot("IMG_0010.xmp"), {{"Xmp.dc.title", "lang=x-default Changed"}}), QString());
        QVERIFY(QFile::copy(path, f.shoot("IMG_0011.png")));
        QCOMPARE(writeSidecar(f.shoot("IMG_0011.xmp"), {{"Xmp.dc.title", "lang=x-default Duplicate"}}), QString());
        QVERIFY(f.importPaths({path, f.shoot("IMG_0011.png")}));
        QCOMPARE(f.library.count(), 1);
        QCOMPARE(f.library.photo(0).metadata.title, QString("Edited"));
        QCOMPARE(f.stored(id).metadata->title, QString("Edited"));

        // A copy import reads the sidecar beside the source to seed the copy, but neither copies it
        // nor records its stamp, since it isn't beside the cataloged copy.
        const QString source = f.photo("IMG_0012.png");
        QCOMPARE(writeSidecar(f.shoot("IMG_0012.xmp"), {{"Xmp.dc.subject", "Copied"}, {"Xmp.xmp.Rating", "3"}}), QString());
        const auto before = folderSnapshot(f.shoot());
        QVERIFY(QDir().mkpath(f.dir.filePath("copies")));
        f.import.importCopies({QUrl::fromLocalFile(source)}, f.dir.filePath("copies"));
        QVERIFY(f.finishImport());
        QCOMPARE(f.library.count(), 2);
        const auto &copy = f.library.photo(1);
        QCOMPARE(copy.metadata.keywords, QStringList{"Copied"});
        QVERIFY(copy.metadata.sidecarSha256.isEmpty() && !copy.metadata.sidecarSize && !copy.metadata.sidecarMtimeNs);
        QCOMPARE(f.stored(copy.id).metadata->keywords, QStringList{"Copied"});
        QCOMPARE(copy.culling.rating, 3);
        QCOMPARE(f.stored(copy.id).culling.rating, 3);
        QCOMPARE(QDir(f.dir.filePath("copies")).entryList(QDir::Files), QStringList{"IMG_0012.png"});
        QCOMPARE(folderSnapshot(f.shoot()), before);
        QVERIFY(f.notes.isEmpty());
        // This session it says where the fields came from; after a reload, with no stamp, nothing.
        QCOMPARE(f.shown("IMG_0012.png").value("sidecar").toString(), QString("read"));
        f.library.replaceFromCatalog(f.contents());
        QCOMPARE(f.shown("IMG_0012.png").value("sidecar").toString(), QString());
        QCOMPARE(f.shown("IMG_0012.png").value("keywords").toStringList(), QStringList{"Copied"});
    }

    void overwritingSharedSidecarClearsBlankCreatorAndCopyright() {
        SidecarFixture f;
        QVERIFY(f.start());
        const QString raw = f.shoot("pair.dng");
        QVERIFY(writeSyntheticDng(raw));
        QVERIFY(f.importPaths({raw, f.photo("pair.jpg")}));
        const QString sidecar = f.shoot("pair.xmp");
        const QByteArray packet = QString(
            "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\">\n"
            " <rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">\n"
            "  <rdf:Description rdf:about=\"\"\n"
            "    xmlns:dc=\"http://purl.org/dc/elements/1.1/\"\n"
            "    xmlns:crs=\"http://ns.adobe.com/camera-raw-settings/1.0/\"\n"
            "    xmlns:crd=\"http://ns.adobe.com/camera-raw-defaults/1.0/\"\n"
            "    crs:Version=\"15.0\"\n"
            "    crs:Exposure2012=\"+0.50\"\n"
            "    crs:CropAngle=\"-1.2\"\n"
            "    crd:LookName=\"Warm &amp; &quot;Soft&quot;\">\n"
            "   <crs:ToneCurvePV2012>\n"
            "    <rdf:Seq>\n"
            "     <rdf:li>0, 0</rdf:li>\n"
            "     <rdf:li>255, 255</rdf:li>\n"
            "    </rdf:Seq>\n"
            "   </crs:ToneCurvePV2012>\n"
            "   <dc:creator>\n"
            "    <rdf:Seq>\n"
            "     <rdf:li>Ada</rdf:li>\n"
            "    </rdf:Seq>\n"
            "   </dc:creator>\n"
            "   <dc:rights>\n"
            "    <rdf:Alt>\n"
            "     <rdf:li xml:lang=\"x-default\">Copyright Ada</rdf:li>\n"
            "    </rdf:Alt>\n"
            "   </dc:rights>\n"
            "  </rdf:Description>\n"
            " </rdf:RDF>\n"
            "</x:xmpmeta>\n").toUtf8();

        const auto cameraRawFields = [](const QByteArray &bytes) {
            static const QRegularExpression field(
                "\\bcr[sd]:[\\w.-]+\\s*=\\s*(?:\"[^\"]*\"|'[^']*')|"
                "<(cr[sd]:[\\w.-]+)\\b[^>]*?(?:/>|>.*?</\\1\\s*>)",
                QRegularExpression::DotMatchesEverythingOption);
            // Latin-1 keeps match offsets aligned with the original bytes.
            auto matches = field.globalMatch(QString::fromLatin1(bytes));
            QList<QByteArray> fields;
            while (matches.hasNext()) {
                const auto match = matches.next();
                fields.append(bytes.mid(match.capturedStart(), match.capturedLength()));
            }
            return fields;
        };

        for (const auto &name : QStringList{"pair.dng", "pair.jpg"}) {
            QVERIFY(f.row(name) >= 0);
            const QString key = f.key(name);
            const auto &fields = f.library.photo(f.row(name)).metadata;
            QVERIFY(fields.creator.isEmpty());
            QVERIFY(fields.copyright.isEmpty());
            QVERIFY(SidecarFixture::writeBytes(sidecar, packet));
            QCOMPARE(finishSidecarWrite(f.metadata, key), QString("conflict"));
            QByteArray before;
            const auto original = readSidecar(sidecar, &before);
            QVERIFY2(original.readOk, qPrintable(original.error));
            const auto expected = cameraRawFields(before);
            QCOMPARE(expected.size(), 5); // Four attributes and the complete tone curve.

            QCOMPARE(finishSidecarWrite(f.metadata, key, true), QString());
            QVERIFY(f.settle());

            QByteArray bytes;
            const auto read = readSidecar(sidecar, &bytes);
            QVERIFY2(read.readOk, qPrintable(read.error));
            QVERIFY(!bytes.contains("dc:creator"));
            QVERIFY(!bytes.contains("dc:rights"));
            QCOMPARE(cameraRawFields(bytes), expected);
        }
    }

    void writesSidecarsThatRoundTripKeepingUnknownFieldsAndOriginals() {
        SidecarFixture f;
        QVERIFY(f.start());
        const QString path = f.photo("IMG_0001.png");
        QVERIFY(SidecarFixture::writeBytes(f.shoot("IMG_0001.xmp"), foreignSidecar("Harbour")));
        QVERIFY(f.importPaths({path}));
        const QString key = f.key("IMG_0001.png");
        const QString id = key;
        QCOMPARE(f.library.photo(0).metadata.keywords, QStringList{"Sea"});
        const auto original = folderSnapshot(f.shoot()).value("IMG_0001.png");

        // A keyword and a caption edited in Photo Lab, then written on request.
        QCOMPARE(f.metadata.addKeyword("Quay", key), QString());
        QCOMPARE(f.metadata.setField("caption", "Boats at dawn", key), QString());
        QVERIFY(f.settle());
        QCOMPARE(finishSidecarWrite(f.metadata, key), QString());
        QVERIFY(f.settle());

        const QString sidecar = f.shoot("IMG_0001.xmp");
        QByteArray bytes;
        const auto read = readSidecar(sidecar, &bytes);
        QVERIFY2(read.readOk, qPrintable(read.error));
        QCOMPARE(read.keywords, (QStringList{"Quay", "Sea"}));
        QCOMPARE(read.caption, QString("Boats at dawn"));
        QCOMPARE(read.title, QString("Harbour"));
        // The other app's field survives, and the original keeps its bytes and modification time.
        QVERIFY(bytes.contains("Unknown field") && bytes.contains("http://example.com/acme/1.0/"));
        QCOMPARE(folderSnapshot(f.shoot()).value("IMG_0001.png"), original);
        QCOMPARE(QDir(f.shoot()).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot),
                 (QStringList{"IMG_0001.png", "IMG_0001.xmp"}));

        // The new file's stamp is recorded in the session and the catalog.
        const auto &photo = f.library.photo(0);
        QCOMPARE(photo.metadata.sidecarSha256, sha256Of(sidecar));
        QCOMPARE(photo.metadata.sidecarSize, std::optional<qint64>(QFileInfo(sidecar).size()));
        QCOMPARE(photo.metadata.sidecarMtimeNs, std::optional<qint64>(mtimeNsOf(sidecar)));
        QCOMPARE(*f.stored(id).metadata, photo.metadata);
        QCOMPARE(f.shown("IMG_0001.png").value("sidecar").toString(), QString("written"));
        QCOMPARE(f.shown("IMG_0001.png").value("sidecarName").toString(), QString("IMG_0001.xmp"));

        // Writing again replaces Photo Lab's own file without a conflict, and keeps its permission
        // bits, but never a setuid bit.
        const auto mode = [&] {
            struct stat status {};
            return ::lstat(QFile::encodeName(sidecar).constData(), &status) == 0 ? int(status.st_mode & 07777) : -1;
        };
        QCOMPARE(::chmod(QFile::encodeName(sidecar).constData(), 04640), 0);
        QCOMPARE(f.metadata.setField("title", "Harbour at dawn", key), QString());
        QCOMPARE(finishSidecarWrite(f.metadata, key), QString());
        QVERIFY(f.settle());
        QCOMPARE(readSidecar(sidecar).title, QString("Harbour at dawn"));
        QCOMPARE(mode(), 0640);
        QCOMPARE(f.stored(id).metadata->sidecarSha256, sha256Of(sidecar));
        QVERIFY(stagedLeftovers(f.shoot()).isEmpty());
        QCOMPARE(folderSnapshot(f.shoot()).value("IMG_0001.png"), original);

        // The round trip: importing the photo and its sidecar into another catalog brings them back.
        SidecarFixture g;
        QVERIFY(g.start());
        QVERIFY(QFile::copy(path, g.shoot("IMG_0001.png")));
        QVERIFY(QFile::copy(sidecar, g.shoot("IMG_0001.xmp")));
        QVERIFY(g.importPaths({QFileInfo(g.shoot("IMG_0001.png")).canonicalFilePath()}));
        QCOMPARE(g.library.count(), 1);
        QCOMPARE(g.library.photo(0).metadata.keywords, (QStringList{"Quay", "Sea"}));
        QCOMPARE(g.library.photo(0).metadata.caption, QString("Boats at dawn"));
        QCOMPARE(g.library.photo(0).metadata.title, QString("Harbour at dawn"));
    }

    void textFieldsDropWhatASidecarCantHold() {
        // C0 controls (but a tab and line breaks in the caption), U+FFFE and U+FFFF, and lone
        // surrogates never reach the catalog, so a later sidecar write isn't refused for them.
        const QString emoji = QString::fromUtf8("\xF0\x9F\x98\x80");
        const QString loneHigh(QChar(0xD83D)), loneLow(QChar(0xDE00));
        const QString dirty = QString("Boats") + QChar(0x01) + " at" + QChar(0xFFFE) + "\tdawn" + QChar(0xFFFF) +
                              loneLow + "\r\nnext" + QChar(0x1B) + loneHigh + " line " + emoji + QChar(0x7F);
        QCOMPARE(*MetadataController::cleanedValue("caption", dirty), "Boats at\tdawn\nnext line " + emoji);
        for (const QString field : {"title", "creator", "copyright"})
            QCOMPARE(*MetadataController::cleanedValue(field, dirty), "Boats  at dawn  next  line " + emoji);
        QCOMPARE(*MetadataController::cleanedValue("caption", loneHigh + QChar(0xFFFF)), QString());

        SidecarFixture f;
        QVERIFY(f.start());
        QVERIFY(f.importPaths({f.photo("IMG_0001.png")}));
        const QString key = f.key("IMG_0001.png");
        QCOMPARE(f.metadata.setField("caption", dirty, key), QString());
        QCOMPARE(f.metadata.setField("title", dirty, key), QString());
        QCOMPARE(f.metadata.setField("creator", QString("Ann") + QChar(0xFFFE) + loneLow, key), QString());
        QCOMPARE(f.metadata.addKeyword(QString("Sea") + QChar(0xFFFF) + loneHigh + ", Qu" + loneLow + "ay", key),
                 QString());
        QCOMPARE(f.library.photo(0).metadata.keywords, (QStringList{"Quay", "Sea"}));
        QVERIFY(f.settle());
        QCOMPARE(f.stored(key).metadata->caption, "Boats at\tdawn\nnext line " + emoji);
        QCOMPARE(f.stored(key).metadata->creator, QString("Ann"));

        QCOMPARE(finishSidecarWrite(f.metadata, key), QString());
        QVERIFY(f.settle());
        const auto read = readSidecar(f.shoot("IMG_0001.xmp"));
        QVERIFY2(read.readOk, qPrintable(read.error));
        QCOMPARE(read.caption, "Boats at\tdawn\nnext line " + emoji);
        QCOMPARE(read.title, "Boats  at dawn  next  line " + emoji);
        QCOMPARE(read.creator, QString("Ann"));
        QCOMPARE(read.keywords, (QStringList{"Quay", "Sea"}));
    }

    void sidecarConflictsWriteNothingUntilLoadedOrOverwritten() {
        SidecarFixture f;
        QVERIFY(f.start());
        const QString path = f.photo("IMG_0001.png");
        const QString sidecar = f.shoot("IMG_0001.xmp");
        QVERIFY(SidecarFixture::writeBytes(sidecar, foreignSidecar("Imported")));
        QVERIFY(f.importPaths({path}));
        const QString key = f.key("IMG_0001.png");
        QCOMPARE(f.metadata.setField("title", "Mine", key), QString());
        QVERIFY(f.settle());

        // Another app changes the sidecar: the write is a conflict and writes nothing.
        QVERIFY(SidecarFixture::writeBytes(sidecar, foreignSidecar("Theirs", "Boat")));
        auto before = folderSnapshot(f.shoot());
        f.library.setSelected(0);
        const int changes = f.changes;
        QCOMPARE(finishSidecarWrite(f.metadata, key), QString("conflict"));
        QCOMPARE(folderSnapshot(f.shoot()), before);
        QVERIFY(stagedLeftovers(f.shoot()).isEmpty());
        QCOMPARE(f.shown("IMG_0001.png").value("sidecar").toString(), QString("conflict"));
        QVERIFY(f.changes > changes);
        QCOMPARE(f.library.photo(0).metadata.title, QString("Mine"));

        // "Load from sidecar" takes the other app's fields and records the file's stamp.
        QCOMPARE(f.metadata.loadSidecar(key), QString());
        QVERIFY(f.settle());
        QCOMPARE(f.library.photo(0).metadata.title, QString("Theirs"));
        QCOMPARE(f.library.photo(0).metadata.keywords, QStringList{"Boat"});
        QCOMPARE(f.library.photo(0).metadata.sidecarSha256, sha256Of(sidecar));
        QCOMPARE(*f.stored(key).metadata, f.library.photo(0).metadata);
        QCOMPARE(f.shown("IMG_0001.png").value("sidecar").toString(), QString("read"));
        QCOMPARE(folderSnapshot(f.shoot()), before);

        // Another conflict, overwritten after confirmation: Photo Lab's fields win and the unknown
        // field survives.
        QCOMPARE(f.metadata.setField("title", "Mine again", key), QString());
        QVERIFY(SidecarFixture::writeBytes(sidecar, foreignSidecar("Theirs again")));
        QCOMPARE(finishSidecarWrite(f.metadata, key), QString("conflict"));
        QCOMPARE(finishSidecarWrite(f.metadata, key, true), QString());
        QVERIFY(f.settle());
        QByteArray bytes;
        QCOMPARE(readSidecar(sidecar, &bytes).title, QString("Mine again"));
        QVERIFY(bytes.contains("Unknown field"));
        QCOMPARE(f.shown("IMG_0001.png").value("sidecar").toString(), QString("written"));
        QCOMPARE(f.stored(key).metadata->sidecarSha256, sha256Of(sidecar));

        // The overwrite is for the file the user saw: if it changed again since, that is a new
        // conflict, and nothing is written.
        QCOMPARE(f.metadata.setField("title", "Third", key), QString());
        QVERIFY(SidecarFixture::writeBytes(sidecar, foreignSidecar("Seen")));
        QCOMPARE(finishSidecarWrite(f.metadata, key), QString("conflict"));
        QVERIFY(SidecarFixture::writeBytes(sidecar, foreignSidecar("Changed after the conflict")));
        before = folderSnapshot(f.shoot());
        QCOMPARE(finishSidecarWrite(f.metadata, key, true), QString("conflict"));
        QCOMPARE(folderSnapshot(f.shoot()), before);

        // A change at the last moment, between the merge and the swap, is still caught.
        QCOMPARE(f.metadata.loadSidecar(key), QString());
        QVERIFY(f.settle());
        QCOMPARE(f.metadata.setField("title", "Fourth", key), QString());
        sidecar_write_testing::setBeforeReplace(
            [&] { QVERIFY(SidecarFixture::writeBytes(sidecar, foreignSidecar("Last moment"))); });
        const auto restoreHook = qScopeGuard([] { sidecar_write_testing::setBeforeReplace({}); });
        QCOMPARE(finishSidecarWrite(f.metadata, key), QString("conflict"));
        QCOMPARE(readSidecar(sidecar).title, QString("Last moment"));
        QVERIFY(stagedLeftovers(f.shoot()).isEmpty());
        // So is a sidecar created while a new one was being written: it is never replaced.
        sidecar_write_testing::setBeforeReplace({});
        QVERIFY(QFile::remove(sidecar));
        sidecar_write_testing::setBeforeReplace(
            [&] { QVERIFY(SidecarFixture::writeBytes(sidecar, foreignSidecar("Appeared"))); });
        QCOMPARE(finishSidecarWrite(f.metadata, key), QString("conflict"));
        QCOMPARE(readSidecar(sidecar).title, QString("Appeared"));
        QVERIFY(stagedLeftovers(f.shoot()).isEmpty());
        QCOMPARE(f.library.photo(0).metadata.title, QString("Fourth"));
        QVERIFY(f.settle());
    }

    void sidecarReplacesKeepOwnershipAndClearStaleStages() {
        SidecarFixture f;
        QVERIFY(f.start());
        const QString path = f.photo("IMG_0001.png");
        const QString sidecar = f.shoot("IMG_0001.xmp");
        QVERIFY(SidecarFixture::writeBytes(sidecar, foreignSidecar("Harbour")));
        QVERIFY(f.importPaths({path}));
        const QString key = f.key("IMG_0001.png");

        // Stage files: one an earlier write left two hours ago, which goes; a fresh one (another
        // Photo Lab may still be writing it), a near-miss name, and a symlink named like a stage,
        // which stay.
        const auto stage = [&](const QString &name, qint64 secondsAgo) {
            const QString file = f.shoot(name);
            if (!SidecarFixture::writeBytes(file, "partial"))
                return false;
            const struct timespec times[2] = {{QDateTime::currentSecsSinceEpoch() - secondsAgo, 0},
                                              {QDateTime::currentSecsSinceEpoch() - secondsAgo, 0}};
            return ::utimensat(AT_FDCWD, QFile::encodeName(file).constData(), times, AT_SYMLINK_NOFOLLOW) == 0;
        };
        QVERIFY(stage(".photolab-sidecar-Ab12Cd", 7200));
        QVERIFY(stage(".photolab-sidecar-Fresh1", 60));
        QVERIFY(stage(".photolab-sidecar-TooLong1", 7200));
        QVERIFY(QFile::link(f.shoot("IMG_0001.png"), f.shoot(".photolab-sidecar-Link12")));
        QVERIFY(stage(".PHOTOLAB-SIDECAR-Upper1", 7200));
        QVERIFY(stage(".photolab-sidecar-a.b-cd", 7200));
        // The symlink is old too, so only its type keeps it.
        const qint64 old = QDateTime::currentSecsSinceEpoch() - 7200;
        const struct timespec oldTimes[2] = {{old, 0}, {old, 0}};
        QCOMPARE(::utimensat(AT_FDCWD, QFile::encodeName(f.shoot(".photolab-sidecar-Link12")).constData(), oldTimes,
                             AT_SYMLINK_NOFOLLOW),
                 0);

        // The sidecar's group, or as root its owner too, differs from what a new file gets.
        struct stat before {};
        QCOMPARE(::lstat(QFile::encodeName(sidecar).constData(), &before), 0);
        std::optional<std::pair<uid_t, gid_t>> wanted;
        if (::geteuid() == 0) {
            wanted = std::pair(uid_t(65534), gid_t(65534));
        } else {
            gid_t groups[64];
            const int count = ::getgroups(64, groups);
            for (int i = 0; i < count; ++i) {
                if (groups[i] != ::getegid()) {
                    wanted = std::pair(before.st_uid, groups[i]);
                    break;
                }
            }
        }
        // A sandbox may not map the user or group; ownership then goes unchecked.
        if (wanted && ::chown(QFile::encodeName(sidecar).constData(), wanted->first, wanted->second) != 0)
            wanted.reset();

        QCOMPARE(f.metadata.setField("title", "Mine", key), QString());
        QCOMPARE(finishSidecarWrite(f.metadata, key), QString());
        QCOMPARE(readSidecar(sidecar).title, QString("Mine"));
        struct stat after {};
        QCOMPARE(::lstat(QFile::encodeName(sidecar).constData(), &after), 0);
        if (wanted) {
            QCOMPARE(after.st_uid, wanted->first);
            QCOMPARE(after.st_gid, wanted->second);
        }
        QVERIFY(!QFileInfo::exists(f.shoot(".photolab-sidecar-Ab12Cd")));
        QVERIFY(QFileInfo::exists(f.shoot(".photolab-sidecar-Fresh1")));
        QVERIFY(QFileInfo::exists(f.shoot(".photolab-sidecar-TooLong1")));
        QVERIFY(QFileInfo(f.shoot(".photolab-sidecar-Link12")).isSymLink());
        QVERIFY(QFileInfo::exists(f.shoot(".PHOTOLAB-SIDECAR-Upper1")));
        QVERIFY(QFileInfo::exists(f.shoot(".photolab-sidecar-a.b-cd")));
        QVERIFY(QFileInfo::exists(path));
        if (!wanted)
            QSKIP("Ownership unchecked: not root and in no secondary group.");
    }

    void sidecarWritesRunOnAWorker() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString photo = dir.filePath("IMG_0001.png");
        QCOMPARE(writeStampedPhoto(photo, {}), QString());
        Backend backend;
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(photo)});
        QTRY_VERIFY(backend.sourceReady() && !backend.busy() && !backend.catalogSaving());
        QCOMPARE(backend.setMetadataField("title", "Before"), QString());
        QTRY_VERIFY(!backend.catalogSaving() && backend.canRestoreCatalog());

        // Hold the write on its worker just before it publishes the file.
        // Shared, so a hook still running after a failure never touches a finished test's stack.
        auto entered = std::make_shared<QSemaphore>(), release = std::make_shared<QSemaphore>();
        auto writer = std::make_shared<std::atomic<QThread *>>(nullptr);
        sidecar_write_testing::setBeforeReplace([entered, release, writer] {
            writer->store(QThread::currentThread());
            entered->release();
            // Bounded, so a write back on the UI thread fails the test instead of hanging it.
            release->tryAcquire(1, 10000);
        });
        const auto cleanup = qScopeGuard([&] {
            release->release(100);
            sidecar_write_testing::setBeforeReplace({});
        });
        QSignalSpy finished(&backend, &Backend::sidecarWriteFinished);
        QSignalSpy writing(&backend, &Backend::sidecarWritingChanged);
        QCOMPARE(backend.writeSidecar(), QString("started"));
        QVERIFY(backend.sidecarWriting());
        // The event loop keeps running while the worker holds the write.
        QVERIFY(QTest::qWaitFor([&] { return entered->available() > 0; }));
        QVERIFY(finished.isEmpty());
        QVERIFY(writer->load() && writer->load() != QThread::currentThread());
        // One write at a time, no load whose stamp the write would overwrite, and no restore or
        // backup until the result is recorded; fields can still be edited.
        QCOMPARE(backend.writeSidecar(), QString("busy"));
        QCOMPARE(backend.overwriteSidecar(), QString("busy"));
        QCOMPARE(backend.loadSidecar(), QString("busy"));
        QVERIFY(!backend.canRestoreCatalog());
        QVERIFY(!backend.canBackupCatalog());
        QCOMPARE(backend.setMetadataField("title", "During"), QString());

        release->release();
        QVERIFY(finished.wait(10000));
        QCOMPARE(finished.size(), 1);
        QCOMPARE(finished.first().at(0).toString(), backend.metadata().value("photo").toString());
        QCOMPARE(finished.first().at(1).toString(), QString());
        QVERIFY(!backend.sidecarWriting());
        QCOMPARE(writing.size(), 2);
        // The write holds the metadata as it was when it started, and its stamp is recorded, so the
        // next write merges into it without a conflict and adds the edit made meanwhile.
        const QString sidecar = dir.filePath("IMG_0001.xmp");
        QCOMPARE(readSidecar(sidecar).title, QString("Before"));
        QCOMPARE(backend.metadata().value("sidecar").toString(), QString("written"));
        QTRY_VERIFY(!backend.catalogSaving() && backend.canRestoreCatalog());
        sidecar_write_testing::setBeforeReplace({});
        QCOMPARE(photolab_test::finishSidecarWrite(backend), QString());
        QCOMPARE(readSidecar(sidecar).title, QString("During"));
        QTRY_VERIFY(!backend.catalogSaving());
    }

    void sidecarWritesUseTheBasenameAndCompareTheFileTheyReplace() {
        SidecarFixture f;
        QVERIFY(f.start());
        // Only darktable's name existed at import, so its stamp was recorded. The write creates
        // "<basename>.xmp" and leaves darktable's file alone.
        const QString darktable = f.photo("IMG_0002.png");
        QVERIFY(SidecarFixture::writeBytes(f.shoot("IMG_0002.png.xmp"), foreignSidecar("darktable")));
        // The same, but "<basename>.xmp" appears after import: it isn't the file whose stamp was
        // recorded, so it is a conflict.
        const QString appeared = f.photo("IMG_0003.png");
        QVERIFY(SidecarFixture::writeBytes(f.shoot("IMG_0003.png.xmp"), foreignSidecar("darktable")));
        // No sidecar at import, one written by another app since: Photo Lab knows nothing of it.
        const QString later = f.photo("IMG_0004.png");
        // A pair sharing one sidecar.
        const QString jpeg = f.photo("IMG_0005.jpg");
        const QString png = f.photo("IMG_0005.png");
        QVERIFY(SidecarFixture::writeBytes(f.shoot("IMG_0005.xmp"), foreignSidecar("Pair")));
        QVERIFY(f.importPaths({darktable, appeared, later, jpeg, png}));
        QCOMPARE(f.library.count(), 5);
        QCOMPARE(f.library.photo(f.row("IMG_0002.png")).metadata.sidecarSha256, sha256Of(f.shoot("IMG_0002.png.xmp")));

        auto before = folderSnapshot(f.shoot());
        QCOMPARE(finishSidecarWrite(f.metadata, f.key("IMG_0002.png")), QString());
        QVERIFY(f.settle());
        QCOMPARE(readSidecar(f.shoot("IMG_0002.xmp")).title, QString("darktable"));
        QCOMPARE(folderSnapshot(f.shoot()).value("IMG_0002.png.xmp"), before.value("IMG_0002.png.xmp"));
        QCOMPARE(folderSnapshot(f.shoot()).value("IMG_0002.png"), before.value("IMG_0002.png"));
        QCOMPARE(f.library.photo(f.row("IMG_0002.png")).metadata.sidecarSha256, sha256Of(f.shoot("IMG_0002.xmp")));

        QVERIFY(SidecarFixture::writeBytes(f.shoot("IMG_0003.xmp"), foreignSidecar("Other")));
        QVERIFY(SidecarFixture::writeBytes(f.shoot("IMG_0004.xmp"), foreignSidecar("Later")));
        before = folderSnapshot(f.shoot());
        QCOMPARE(finishSidecarWrite(f.metadata, f.key("IMG_0003.png")), QString("conflict"));
        QCOMPARE(finishSidecarWrite(f.metadata, f.key("IMG_0004.png")), QString("conflict"));
        QCOMPARE(folderSnapshot(f.shoot()), before);

        // The pair: the JPEG writes the shared sidecar, and then the PNG's recorded stamp no longer
        // matches it, so its write is a conflict until it loads the JPEG's fields or overwrites.
        QCOMPARE(f.metadata.setField("title", "From the JPEG", f.key("IMG_0005.jpg")), QString());
        QCOMPARE(finishSidecarWrite(f.metadata, f.key("IMG_0005.jpg")), QString());
        QVERIFY(f.settle());
        QCOMPARE(finishSidecarWrite(f.metadata, f.key("IMG_0005.png")), QString("conflict"));
        QCOMPARE(f.metadata.loadSidecar(f.key("IMG_0005.png")), QString());
        QVERIFY(f.settle());
        QCOMPARE(f.library.photo(f.row("IMG_0005.png")).metadata.title, QString("From the JPEG"));
        QCOMPARE(finishSidecarWrite(f.metadata, f.key("IMG_0005.png")), QString());
        QVERIFY(f.settle());
        QVERIFY(stagedLeftovers(f.shoot()).isEmpty());
    }

    // Issue #236, decision 2, through the app: a sidecar write adds the photo's keyword paths to
    // lr:hierarchicalSubject after Lightroom's own entries, which stay as they were, and dc:subject
    // holds the keywords' own names.
    void sidecarWritesAddKeywordHierarchyAndKeepLightroomsOwn() {
        SidecarFixture f;
        QVERIFY(f.start());
        const QString photo = f.photo("IMG_0001.png");
        const QByteArray lightroom =
            "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
            "<rdf:Description rdf:about=\"\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\" "
            "xmlns:lr=\"http://ns.adobe.com/lightroom/1.0/\">"
            "<dc:subject><rdf:Bag><rdf:li>Copenhagen</rdf:li><rdf:li>Sea</rdf:li></rdf:Bag></dc:subject>"
            "<lr:hierarchicalSubject><rdf:Bag><rdf:li>Places|Denmark|Copenhagen</rdf:li><rdf:li>Nature|Sea</rdf:li>"
            "</rdf:Bag></lr:hierarchicalSubject></rdf:Description></rdf:RDF></x:xmpmeta>";
        QVERIFY(SidecarFixture::writeBytes(f.shoot("IMG_0001.xmp"), lightroom));
        QVERIFY(f.importPaths({photo}));
        QCOMPARE(f.library.count(), 1);
        const auto hierarchy = [&] { return hierarchyEntries(f.shoot("IMG_0001.xmp")); };

        // Import took both paths (issue #233), so a write leaves Lightroom's hierarchy as it was.
        QCOMPARE(f.library.photo(0).metadata.keywords, (QStringList{"Nature|Sea", "Places|Denmark|Copenhagen"}));
        QCOMPARE(f.metadata.setField("title", "Harbour", f.key("IMG_0001.png")), QString());
        QCOMPARE(finishSidecarWrite(f.metadata, f.key("IMG_0001.png")), QString());
        QVERIFY(f.settle());
        QCOMPARE(hierarchy(), (QStringList{"Places|Denmark|Copenhagen", "Nature|Sea"}));

        // A keyword with parents adds its path after them; dc:subject gets its name.
        QCOMPARE(f.metadata.addKeyword("Places|Canada|Edmonton", f.key("IMG_0001.png")), QString());
        QVERIFY(f.settle());
        QCOMPARE(finishSidecarWrite(f.metadata, f.key("IMG_0001.png")), QString());
        QVERIFY(f.settle());
        QCOMPARE(hierarchy(), (QStringList{"Places|Denmark|Copenhagen", "Nature|Sea", "Places|Canada|Edmonton"}));
        auto keywords = readSidecar(f.shoot("IMG_0001.xmp")).keywords;
        keywords.sort();
        QCOMPARE(keywords, (QStringList{"Copenhagen", "Edmonton", "Sea"}));
        QCOMPARE(readSidecar(f.shoot("IMG_0001.xmp")).title, QString("Harbour"));
        QVERIFY(stagedLeftovers(f.shoot()).isEmpty());
    }

    // Issue #236, decisions 2 and 3: an export's dc:subject holds each keyword, its parents, and the
    // synonyms of both; lr:hierarchicalSubject the paths of keywords with a parent.
    void exportEmbedsKeywordHierarchyParentsAndSynonyms() {
        const QHash<QString, QStringList> synonyms{{keywordKey("Places|Canada|Edmonton"), {"YEG"}},
                                                   {keywordKey("Places|Canada"), {"Kanada", "canada"}}};
        PhotoMetadata edited;
        edited.keywords = {"Places|Canada|Edmonton", "Places|France|Paris", "Places|Texas|Paris", "Sea"};
        const auto metadata = exportMetadataFor(edited, std::nullopt, false, synonyms);
        QCOMPARE(metadata.keywords,
                 (QStringList{"Edmonton", "Paris", "Sea", "Canada", "Places", "YEG", "Kanada", "France", "Texas"}));
        QCOMPARE(metadata.hierarchy,
                 (QStringList{"Places|Canada|Edmonton", "Places|France|Paris", "Places|Texas|Paris"}));
        // Flat keywords export as before: themselves and no hierarchy.
        edited.keywords = {"Beach", "Sea"};
        const auto flat = exportMetadataFor(edited, std::nullopt, false, synonyms);
        QCOMPARE(flat.keywords, (QStringList{"Beach", "Sea"}));
        QVERIFY(flat.hierarchy.isEmpty());

        // And the exported JPEG holds them.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QImage rendered(40, 24, QImage::Format_RGB32);
        rendered.fill(QColor(80, 120, 160));
        QCOMPARE(writeExport(rendered, dir.filePath("out.jpg"), false, metadata, ExportOptions{}), ExportResult::Written);
        const auto values = embeddedMetadata(dir.filePath("out.jpg"));
        QCOMPARE(values.value("Xmp.dc.subject"), QString("Edmonton, Paris, Sea, Canada, Places, YEG, Kanada, France, Texas"));
        QCOMPARE(values.value("Xmp.lr.hierarchicalSubject"),
                 QString("Places|Canada|Edmonton, Places|France|Paris, Places|Texas|Paris"));
    }

    void sidecarWritesRefuseLinksSpecialFilesMalformedXmlAndOriginals() {
        SidecarFixture f;
        QVERIFY(f.start());
        QStringList paths;
        for (int i = 1; i <= 9; ++i)
            paths << f.photo(QString("IMG_000%1.png").arg(i));
        QVERIFY(f.importPaths(paths));
        QCOMPARE(f.library.count(), 9);
        // A symlink, even to a valid sidecar; a FIFO, which must not block; malformed XML; a folder;
        // a hard link to the original itself; and a file over the read limit.
        QVERIFY(SidecarFixture::writeBytes(f.dir.filePath("elsewhere.xmp"), foreignSidecar("Elsewhere")));
        QVERIFY(QFile::link(f.dir.filePath("elsewhere.xmp"), f.shoot("IMG_0001.xmp")));
        QCOMPARE(::mkfifo(QFile::encodeName(f.shoot("IMG_0002.xmp")).constData(), 0600), 0);
        QVERIFY(SidecarFixture::writeBytes(f.shoot("IMG_0003.xmp"), "<x:xmpmeta><rdf:RDF><unclosed></x:xmpmeta>"));
        QVERIFY(QDir().mkdir(f.shoot("IMG_0004.xmp")));
        QCOMPARE(::link(QFile::encodeName(paths[4]).constData(), QFile::encodeName(f.shoot("IMG_0005.xmp")).constData()), 0);
        QVERIFY(SidecarFixture::writeBytes(f.shoot("IMG_0006.xmp"), QByteArray(MetadataLimits::maxSidecarBytes + 1, ' ')));
        // A valid sidecar the user can't write, for example one locked with mode 0444: a rename would
        // replace it anyway, so it is refused, even with its stamp recorded.
        QVERIFY(SidecarFixture::writeBytes(f.shoot("IMG_0009.xmp"), foreignSidecar("Locked")));
        QCOMPARE(::chmod(QFile::encodeName(f.shoot("IMG_0009.xmp")).constData(), 0444), 0);
        f.library.photo(f.row("IMG_0009.png")).metadata.sidecarSha256 = sha256Of(f.shoot("IMG_0009.xmp"));
        // The malformed file is refused even when its stamp is the recorded one.
        f.library.photo(f.row("IMG_0003.png")).metadata.sidecarSha256 = sha256Of(f.shoot("IMG_0003.xmp"));

        const auto before = folderSnapshot(f.shoot());
        const auto elsewhere = folderSnapshot(f.dir.path()).value("elsewhere.xmp");
        const QList<QPair<QString, QString>> expected{
            {"IMG_0001.png", "symlink"}, {"IMG_0002.png", "notRegular"}, {"IMG_0003.png", "malformed"},
            {"IMG_0004.png", "notRegular"}, {"IMG_0005.png", "original"}, {"IMG_0006.png", "tooLarge"},
            {"IMG_0009.png", "readOnlyFile"}};
        for (const auto &[name, reason] : expected) {
            for (const bool overwrite : {false, true}) {
                const QString key = f.key(name);
                QCOMPARE(finishSidecarWrite(f.metadata, key, overwrite), reason);
                QCOMPARE(f.shown(name).value("sidecar").toString() == "written", false);
            }
        }
        // An offline original: nothing is written beside its path.
        QVERIFY(QFile::rename(paths[6], f.dir.filePath("moved.png")));
        QCOMPARE(finishSidecarWrite(f.metadata, f.key("IMG_0007.png")), QString("offline"));
        QVERIFY(!QFileInfo::exists(f.shoot("IMG_0007.xmp")));
        QVERIFY(QFile::rename(f.dir.filePath("moved.png"), paths[6]));
        // An unknown photo.
        QCOMPARE(finishSidecarWrite(f.metadata, "no-such-photo"), QString("missing"));

        QCOMPARE(folderSnapshot(f.shoot()), before);
        QCOMPARE(folderSnapshot(f.dir.path()).value("elsewhere.xmp"), elsewhere);
        QVERIFY(stagedLeftovers(f.shoot()).isEmpty());
        // Nothing was recorded for any refused write.
        for (const auto &[name, reason] : expected)
            QVERIFY2(f.library.photo(f.row(name)).sidecarState != PhotoLibrary::SidecarWritten, qPrintable(name));
        // Loading refuses what it can't read.
        QCOMPARE(f.metadata.loadSidecar(f.key("IMG_0001.png")), QString("unreadable"));
        QCOMPARE(f.metadata.loadSidecar(f.key("IMG_0003.png")), QString("unreadable"));
        QCOMPARE(f.metadata.loadSidecar(f.key("IMG_0008.png")), QString("none"));
        QCOMPARE(folderSnapshot(f.shoot()), before);
    }

    void sidecarKeywordRuleMatchesTheCatalogs() {
        // src/metadata repeats keywordKey as keywordFold to prune the keyword hierarchy; they must agree.
        const QStringList inputs{"Sea", "SEA", "  sea  ", "\tSea\n", "Straße", "STRASSE", "ẞ", "Ärø", "A\u0308rø",
                                 "ÅNGSTRÖM", "Å", "Å", "İstanbul", "ǅ", "ﬁ", "Σίσυφος", "ΣΊΣΥΦΟΣ", "", "  "};
        for (const auto &input : inputs)
            QVERIFY2(keywordFold(input) == keywordKey(input), qPrintable(input));
    }

    void otherAppsXmlBesideAPhotoIsUnreadableAndNeverReplaced() {
        // Well-formed XML that isn't XMP, such as another app's settings saved under the sidecar's name,
        // and XMP that Exiv2 would decode only in part: import reports each unreadable and records no
        // stamp, and write and overwrite refuse it, leaving it byte for byte as it was.
        SidecarFixture f;
        QVERIFY(f.start());
        QList<QByteArray> others{
            "<?xml version=\"1.0\"?><foo>bar</foo>",
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?><settings><preset name=\"x\">important</preset></settings>",
            "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><settings>important</settings></x:xmpmeta>",
        };
        QStringList reasons(others.size(), QString("malformed"));
        for (const auto &sidecar : unmergeableSidecars()) {
            others << sidecar.bytes;
            reasons << (sidecar.error.contains("merged safely") ? QString("cantMergeSafely") : QString("malformed"));
        }
        const auto name = [](int i, const QString &suffix) { return QString("IMG_%1.").arg(i + 1, 4, 10, QChar('0')) + suffix; };
        QStringList paths;
        for (int i = 0; i < others.size(); ++i) {
            paths << f.photo(name(i, "png"));
            QVERIFY(SidecarFixture::writeBytes(f.shoot(name(i, "xmp")), others[i]));
        }
        const auto before = folderSnapshot(f.shoot());
        QVERIFY(f.importPaths(paths));
        QCOMPARE(f.notes, QStringList{QString("unreadable %1 differing 0").arg(others.size())});
        for (int i = 0; i < others.size(); ++i) {
            const QString photo = name(i, "png");
            QVERIFY2(f.shown(photo).value("sidecar").toString() == "unreadable", others[i].constData());
            QCOMPARE(f.library.photo(f.row(photo)).metadata, PhotoMetadata{});
            QCOMPARE(f.metadata.setField("title", "Photo Lab", f.key(photo)), QString());
            QCOMPARE(finishSidecarWrite(f.metadata, f.key(photo)), reasons[i]);
            QCOMPARE(finishSidecarWrite(f.metadata, f.key(photo), true), reasons[i]);
            // Even with its hash recorded, as if it had once been read.
            f.library.photo(f.row(photo)).metadata.sidecarSha256 = sha256Of(f.shoot(name(i, "xmp")));
            QCOMPARE(finishSidecarWrite(f.metadata, f.key(photo)), reasons[i]);
            QCOMPARE(finishSidecarWrite(f.metadata, f.key(photo), true), reasons[i]);
            QCOMPARE(f.metadata.loadSidecar(f.key(photo)), QString("unreadable"));
        }
        QVERIFY(f.settle());
        QCOMPARE(folderSnapshot(f.shoot()), before);
        QVERIFY(stagedLeftovers(f.shoot()).isEmpty());
    }

    void metadataControllerReadsAMissingSourceOnceAndAgainForANewFingerprint() {
        fingerprint_testing::setSettleSeconds(0);
        const auto restore = qScopeGuard([] { fingerprint_testing::setSettleSeconds(2); });
        auto readable = std::make_shared<std::atomic_bool>(false);
        SourceReader reader([readable](const QString &) {
            return readable->load() ? cameraRecord("Canon") : SourceMetadataRecord{};
        });
        MetadataFixture f;
        const auto path = f.image("a.png", Qt::cyan);
        QVERIFY(f.open({path}));
        QVERIFY(!f.library.photo(0).source);

        // The original loads, so its missing source is read on a worker and saved, failure and all.
        QVERIFY(f.show(0) && f.settle());
        QCOMPARE(reader.reads->load(), 1);
        QCOMPARE(f.changes, 1);
        QVERIFY(f.library.photo(0).source && !f.library.photo(0).source->readOk);
        QVERIFY(f.stored("a").source && !f.stored("a").source->readOk);
        QVERIFY(f.metadata.sourceMetadata().value("cached").toBool());
        QVERIFY(!f.metadata.sourceMetadata().value("readOk").toBool());

        // Reopened and loaded again, the failed read isn't retried.
        f.library.replaceFromCatalog(f.contents());
        f.library.setSelected(-1);
        readable->store(true);
        QVERIFY(f.show(0) && f.settle());
        QVERIFY(f.originals.sourceReady());
        QCOMPARE(reader.reads->load(), 1);

        // Another app rewrites the file; accepting it records a new fingerprint and reads it again.
        QVERIFY(OriginalsFixture::rewrite(path, Qt::magenta));
        f.library.setSelected(-1);
        QVERIFY(f.show(0));
        QVERIFY(f.originals.sourceChanged());
        f.originals.acceptChangedSource();
        f.finish();
        QVERIFY(f.settle());
        QVERIFY(f.originals.sourceReady());
        QCOMPARE(reader.reads->load(), 2);
        QVERIFY(f.library.photo(0).source == cameraRecord("Canon"));
        QVERIFY(f.stored("a").source == cameraRecord("Canon"));

        // Shown without coordinates, which only sourceLocation gives.
        const auto source = f.metadata.sourceMetadata();
        QCOMPARE(source.value("camera").toString(), QString("Canon One"));
        QCOMPARE(source.value("capturedAt").toString(), QString("2024-06-15 14:30:45"));
        QCOMPARE(source.value("utcOffset").toString(), QString());
        QCOMPARE(source.value("aperture").toString(), QString("f/2.8"));
        QCOMPARE(source.value("shutter").toString(), QString("1/250 s"));
        QVERIFY(source.value("hasLocation").toBool());
        for (const auto &value : source) {
            QVERIFY(!value.toString().contains("55.67"));
            QVERIFY(!value.toString().contains("12.56"));
        }
        QCOMPARE(f.metadata.sourceLocation().value("text").toString(), QString("55.676098, 12.568337"));
    }

    // A source read held until a catalog transfer is running, then released: with restore, the read must
    // leave the restored rows alone; with backup, it is saved once the backup ends.
    void metadataReadFinishingDuringATransfer_data() {
        QTest::addColumn<bool>("restore");
        QTest::newRow("restore") << true;
        QTest::newRow("backup") << false;
    }

    void metadataReadFinishingDuringATransfer() {
        QFETCH(bool, restore);
        fingerprint_testing::setSettleSeconds(0);
        const auto settle = qScopeGuard([] { fingerprint_testing::setSettleSeconds(2); });
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString catalog = dir.filePath("catalog.sqlite3");
        const QString backup = dir.filePath("backup.sqlite3");
        QStringList paths;
        for (const auto &[name, color] : {std::pair{"a.png", Qt::cyan}, std::pair{"b.png", Qt::red}}) {
            QImage image(40, 24, QImage::Format_RGB32);
            image.fill(color);
            paths << dir.filePath(name);
            QVERIFY(image.save(paths.last()));
        }
        // Runs statements on a catalog file, or reads one photo's rows from every photo table.
        int connections = 0;
        const auto sql = [&](const QString &path, const QStringList &statements, const QString &id = {}) {
            QStringList rows;
            const QString name = QString("transfer-test-%1").arg(++connections);
            {
                auto database = QSqlDatabase::addDatabase("QSQLITE", name);
                database.setDatabaseName(path);
                if (!database.open())
                    return QStringList{"open failed"};
                QSqlQuery query(database);
                for (const auto &statement : statements) {
                    query.prepare(statement);
                    if (statement.contains('?'))
                        query.addBindValue(id);
                    if (!query.exec())
                        return QStringList{query.lastError().text()};
                    while (query.next()) {
                        QStringList values;
                        for (int column = 0; column < query.record().count(); ++column)
                            values << query.value(column).toString();
                        rows << values.join('|');
                    }
                }
            }
            QSqlDatabase::removeDatabase(name);
            return rows;
        };
        const QStringList photoRows{"SELECT * FROM photos WHERE id = ?", "SELECT * FROM photo_metadata WHERE photo_id = ?",
                                    "SELECT * FROM source_metadata WHERE photo_id = ?",
                                    "SELECT * FROM photo_keywords WHERE photo_id = ?"};

        {
            SourceReader reader([](const QString &) { return cameraRecord("Old"); });
            Backend setup;
            setup.openCatalog(catalog, {QUrl::fromLocalFile(paths[0]), QUrl::fromLocalFile(paths[1])});
            QTRY_VERIFY(setup.sourceReady() && setup.photos().size() == 2 && setup.canBackupCatalog());
            setup.setPhotoCulling(0, 2, 0, 0);
            QTRY_VERIFY(!setup.catalogSaving() && setup.canBackupCatalog());
            setup.createCatalogBackup(QUrl::fromLocalFile(backup));
            QTRY_VERIFY(!setup.catalogTransfer());
            QVERIFY(setup.catalogTransferError().isEmpty());
        }
        const QStringList ids = sql(catalog, {"SELECT id FROM photos ORDER BY import_order"});
        QCOMPARE(ids.size(), 2);
        const QString id = ids[0];
        // Since the backup, the first photo lost its cached source and changed rating, so it is read again
        // when it loads, and the photo in memory differs from the backup's.
        QCOMPARE(sql(catalog, {"DELETE FROM source_metadata", "UPDATE photos SET rating = 5"}), QStringList());

        struct Hold {
            QSemaphore entered;
            QSemaphore release;
            std::atomic<int> calls{0};
        };
        const auto read = std::make_shared<Hold>();
        const auto transfer = std::make_shared<Hold>();
        SourceReader reader([read](const QString &) {
            if (read->calls.fetch_add(1) == 0) {
                read->entered.release();
                read->release.acquire();
            }
            return cameraRecord("Stale");
        });
        catalog_session_testing::setTransferHook([transfer] {
            if (transfer->calls.fetch_add(1) == 0) {
                transfer->entered.release();
                transfer->release.acquire();
            }
        });
        const auto cleanup = qScopeGuard([read, transfer] {
            read->release.release(10);
            transfer->release.release(10);
            catalog_session_testing::setTransferHook({});
        });
        // The held read occupies a pool thread until the transfer has started on another. With one
        // CPU the pool has one thread, and the transfer would wait for the read forever.
        QThreadPool *pool = QThreadPool::globalInstance();
        const int poolThreads = pool->maxThreadCount();
        pool->setMaxThreadCount(poolThreads + 1);
        const auto restorePool = qScopeGuard([pool, poolThreads] { pool->setMaxThreadCount(poolThreads); });

        Backend backend;
        backend.openCatalog(catalog);
        QTRY_VERIFY_WITH_TIMEOUT(read->entered.available() > 0, 10000);
        QTRY_VERIFY(backend.canRestoreCatalog());
        if (restore)
            backend.restoreCatalogBackup(QUrl::fromLocalFile(backup));
        else
            backend.createCatalogBackup(QUrl::fromLocalFile(dir.filePath("second.sqlite3")));
        QTRY_VERIFY(transfer->entered.available() > 0);
        QVERIFY(backend.catalogTransfer());
        // The read finishes while the transfer runs, and writes nothing yet.
        read->release.release();
        QTRY_VERIFY(!backend.metadataReading());
        QVERIFY(backend.catalogTransfer());
        QCOMPARE(sql(catalog, {"SELECT count(*) FROM source_metadata"}), QStringList{"0"});
        transfer->release.release();
        QTRY_VERIFY(!backend.catalogTransfer() && !backend.catalogSaving() && backend.sourceReady());
        QVERIFY2(backend.catalogTransferError().isEmpty(), qPrintable(backend.catalogTransferError()));

        // A later save, of the other photo.
        backend.setPhotoCulling(1, 1, 0, 0);
        QTRY_VERIFY(!backend.catalogSaving());
        QVERIFY(backend.catalogSaveError().isEmpty());
        QCOMPARE(read->calls.load(), 1);
        if (restore) {
            // The restored catalog keeps the backup's rows for the photo the read was for.
            QCOMPARE(sql(catalog, photoRows, id), sql(backup, photoRows, id));
            QCOMPARE(backend.sourceMetadata().value("camera").toString(), QString("Old One"));
        } else {
            // The backup left the catalog as it was, so the read is saved after it.
            QCOMPARE(sql(catalog, {"SELECT make FROM source_metadata WHERE photo_id = ?"}, id), QStringList{"Stale"});
            QCOMPARE(sql(catalog, {"SELECT rating FROM photos WHERE id = ?"}, id), QStringList{"5"});
        }
    }

    // Issue #234, maintainer decision D4: a metadata filter reports the photos whose source metadata
    // isn't read yet instead of dropping them silently, reads them in the background without blocking
    // the window, saves each result through the catalog session's queue (a save running meanwhile loses
    // nothing), and then completes. An original that is offline stays reported and isn't read.
    void libraryFiltersReadMissingMetadataInTheBackground() {
        fingerprint_testing::setSettleSeconds(0);
        const auto settle = qScopeGuard([] { fingerprint_testing::setSettleSeconds(2); });
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString catalog = dir.filePath("catalog.sqlite3");
        const QList<MetadataValue> nikon{{"Exif.Image.Make", "NIKON CORPORATION"}, {"Exif.Image.Model", "NIKON Z 6"},
                                         {"Exif.Photo.ISOSpeedRatings", "3200"}};
        QStringList paths;
        QList<QUrl> urls;
        for (const auto &[name, values] :
             {std::pair{QString("a.jpg"), QList<MetadataValue>{{"Exif.Image.Make", "Canon"}, {"Exif.Image.Model", "Canon EOS R5"}}},
              std::pair{QString("b.jpg"), nikon}, std::pair{QString("c.jpg"), nikon}}) {
            paths << dir.filePath(name);
            auto stamped = values;
            stamped.append({"Exif.Image.ImageDescription", name});
            const QString problem = writeStampedPhoto(paths.last(), stamped);
            QVERIFY2(problem.isEmpty(), qPrintable(problem));
            urls << QUrl::fromLocalFile(paths.last());
        }

        // The real reader, which can be held inside a read, recording what it read.
        struct Gate {
            std::atomic<bool> hold{false};
            QSemaphore entered;
            QSemaphore release;
            QMutex mutex;
            QStringList read;
        };
        const auto gate = std::make_shared<Gate>();
        SourceReader reader([gate](const QString &path) {
            {
                QMutexLocker lock(&gate->mutex);
                gate->read << QFileInfo(path).fileName();
            }
            if (gate->hold) {
                gate->entered.release();
                gate->release.acquire();
            }
            const auto metadata = readSourceMetadata(path);
            SourceMetadataRecord record;
            record.readOk = metadata.readOk;
            record.make = metadata.make;
            record.model = metadata.model;
            record.iso = metadata.iso;
            return record;
        });
        const auto cleanup = qScopeGuard([gate] { gate->release.release(10); });
        // The held read occupies a pool thread while saves run on another.
        QThreadPool *pool = QThreadPool::globalInstance();
        const int poolThreads = pool->maxThreadCount();
        pool->setMaxThreadCount(poolThreads + 1);
        const auto restorePool = qScopeGuard([pool, poolThreads] { pool->setMaxThreadCount(poolThreads); });

        // Runs one statement on the catalog file and returns the first value it gives.
        const auto stored = [&](const QString &statement) {
            QString value;
            const QString name = QUuid::createUuid().toString();
            {
                auto database = QSqlDatabase::addDatabase("QSQLITE", name);
                database.setDatabaseName(catalog);
                QSqlQuery query(database);
                if (database.open() && query.exec(statement) && query.next())
                    value = query.value(0).toString();
            }
            QSqlDatabase::removeDatabase(name);
            return value;
        };
        // Import caches each photo's source metadata; a catalog from before that cache, or one whose
        // photos were never read, has none.
        {
            Backend setup;
            setup.openCatalog(catalog, urls);
            QTRY_VERIFY(setup.sourceReady() && setup.canBackupCatalog() && !setup.metadataReading() &&
                        !setup.catalogSaving());
        }
        stored("DELETE FROM source_metadata");
        QCOMPARE(stored("SELECT count(*) FROM source_metadata"), QString("0"));

        Backend backend;
        backend.openCatalog(catalog);
        QTRY_VERIFY(backend.sourceReady() && backend.canBackupCatalog() && !backend.metadataReading() &&
                    !backend.catalogSaving());
        auto *library = backend.libraryModel();
        // Without a metadata condition nothing waits for metadata.
        QCOMPARE(library->unreadCount(), 0);
        const auto key = [&](int index) { return photoKey(backend.photoModel(), paths[index]); };
        int rowB = -1;
        for (int row = 0; row < backend.photoModel()->rowCount(); ++row)
            if (backend.photoModel()->index(row, 0).data(PhotoListModel::PathRole).toString() == paths[1])
                rowB = row;
        QVERIFY(rowB >= 0);
        QVERIFY(QFile::rename(paths[2], dir.filePath("c-away.jpg")));
        gate->hold = true;
        {
            QMutexLocker lock(&gate->mutex);
            gate->read.clear();
        }

        QVERIFY(library->setLibraryFilter({}, 0, 2, -1, 0, {}, {{"camera", "NIKON CORPORATION NIKON Z 6"}}));
        // Not read yet: shown as waiting, not matched and not silently dropped.
        QCOMPARE(library->rowCount(), 0);
        QVERIFY(library->unreadKeys().contains(key(1)) && library->unreadKeys().contains(key(2)));
        QCOMPARE(library->unreadCount(), int(library->unreadKeys().size()));
        // The read runs on a worker while the window keeps handling events, and a save meanwhile.
        QTRY_VERIFY(gate->entered.available() > 0);
        QVERIFY(backend.metadataReading());
        backend.setPhotoCulling(rowB, 3, 0, 0);
        QTRY_VERIFY(!backend.catalogSaving());
        QVERIFY2(backend.catalogSaveError().isEmpty(), qPrintable(backend.catalogSaveError()));
        QCOMPARE(library->rowCount(), 0);
        gate->hold = false;
        gate->release.release(10);
        QTRY_COMPARE(library->rowCount(), 1);
        QCOMPARE(library->pathAt(0), paths[1]);
        QTRY_VERIFY(!backend.metadataReading() && !backend.catalogSaving());
        QVERIFY2(backend.catalogSaveError().isEmpty(), qPrintable(backend.catalogSaveError()));
        // The offline original stays reported, and is never handed to the reader.
        QCOMPARE(library->unreadKeys(), QStringList{key(2)});
        QCOMPARE(library->unreadCount(), 1);
        QTest::qWait(100);
        QCOMPARE(library->unreadCount(), 1);
        {
            QMutexLocker lock(&gate->mutex);
            QVERIFY(gate->read.contains("b.jpg"));
            QVERIFY(!gate->read.contains("c.jpg"));
            QCOMPARE(gate->read.count("b.jpg"), 1);
        }
        // Both the read and the rating made it into the catalog.
        const QString id = stored("SELECT id FROM photos WHERE path = '" + paths[1] + "'");
        QVERIFY(!id.isEmpty());
        QCOMPARE(stored("SELECT make FROM source_metadata WHERE photo_id = '" + id + "'"), QString("NIKON CORPORATION"));
        QCOMPARE(stored("SELECT rating FROM photos WHERE id = '" + id + "'"), QString("3"));
        // Without the condition nothing is reported, and every photo shows again.
        QVERIFY(library->setLibraryFilter({}, 0, 2, -1, 0));
        QCOMPARE(library->unreadCount(), 0);
        QCOMPARE(library->rowCount(), 3);
        // A condition another one already excludes a photo by isn't waiting for its metadata.
        QVERIFY(library->setLibraryFilter({}, 0, 2, -1, 0, {}, {{"camera", "Canon EOS R5"}, {"fileTypes", QStringList{"png"}}}));
        QCOMPARE(library->unreadCount(), 0);
    }

    // Issue #234 (review of PR #259): a background read that finishes after a remove, or its undo, moved
    // its photo to another row is applied to the photo where it is now, not dropped, so the photo isn't
    // left unread for the rest of the session.
    void backgroundReadsFollowTheirPhotoWhenRowsShift() {
        fingerprint_testing::setSettleSeconds(0);
        const auto settle = qScopeGuard([] { fingerprint_testing::setSettleSeconds(2); });
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString catalog = dir.filePath("catalog.sqlite3");
        const QList<MetadataValue> nikon{{"Exif.Image.Make", "NIKON CORPORATION"}, {"Exif.Image.Model", "NIKON Z 6"}};
        const QStringList names{"a.jpg", "b.jpg", "c.jpg", "d.jpg"};
        QStringList paths;
        QList<QUrl> urls;
        for (const auto &name : names) {
            paths << dir.filePath(name);
            // Described by name, so no two have the same bytes.
            auto stamped = nikon;
            stamped.append({"Exif.Image.ImageDescription", name});
            const QString problem = writeStampedPhoto(paths.last(), stamped);
            QVERIFY2(problem.isEmpty(), qPrintable(problem));
            urls << QUrl::fromLocalFile(paths.last());
        }

        // The real reader, held inside each read while hold is set.
        struct Gate {
            std::atomic<bool> hold{false};
            QSemaphore entered;
            QSemaphore release;
            QMutex mutex;
            QStringList read;
        };
        const auto gate = std::make_shared<Gate>();
        SourceReader reader([gate](const QString &path) {
            {
                QMutexLocker lock(&gate->mutex);
                gate->read << QFileInfo(path).fileName();
            }
            if (gate->hold) {
                gate->entered.release();
                gate->release.acquire();
            }
            const auto metadata = readSourceMetadata(path);
            SourceMetadataRecord record;
            record.readOk = metadata.readOk;
            record.make = metadata.make;
            record.model = metadata.model;
            return record;
        });
        const auto cleanup = qScopeGuard([gate] {
            gate->hold = false;
            gate->release.release(10);
        });
        QThreadPool *pool = QThreadPool::globalInstance();
        const int poolThreads = pool->maxThreadCount();
        pool->setMaxThreadCount(poolThreads + 1);
        const auto restorePool = qScopeGuard([pool, poolThreads] { pool->setMaxThreadCount(poolThreads); });
        const auto stored = [&](const QString &statement) {
            QString value;
            const QString name = QUuid::createUuid().toString();
            {
                auto database = QSqlDatabase::addDatabase("QSQLITE", name);
                database.setDatabaseName(catalog);
                QSqlQuery query(database);
                if (database.open() && query.exec(statement) && query.next())
                    value = query.value(0).toString();
            }
            QSqlDatabase::removeDatabase(name);
            return value;
        };
        {
            Backend setup;
            setup.openCatalog(catalog, urls);
            QTRY_VERIFY(setup.sourceReady() && setup.canBackupCatalog() && !setup.metadataReading() &&
                        !setup.catalogSaving());
        }
        // Nothing read yet, so a metadata filter reads the photos in the background, in library order.
        stored("DELETE FROM source_metadata");
        QCOMPARE(stored("SELECT count(*) FROM source_metadata"), QString("0"));
        {
            QMutexLocker lock(&gate->mutex);
            gate->read.clear();
        }

        Backend backend;
        backend.openCatalog(catalog);
        QTRY_VERIFY(backend.sourceReady() && backend.canBackupCatalog() && !backend.metadataReading() &&
                    !backend.catalogSaving());
        auto *library = backend.libraryModel();
        QStringList keys;
        for (const auto &path : std::as_const(paths))
            keys << photoKey(backend.photoModel(), path);
        QVERIFY(!keys.contains(QString()));
        // The open photo, a, was read as its original loaded.
        QCOMPARE(backend.photoKey(), keys[0]);
        const auto shown = [&] {
            QStringList result;
            for (int row = 0; row < library->rowCount(); ++row)
                result << library->pathAt(row);
            return result;
        };
        gate->hold = true;
        QVERIFY(library->setLibraryFilter({}, 0, 2, -1, 0, {}, {{"camera", "NIKON CORPORATION NIKON Z 6"}}));
        QCOMPARE(shown(), paths.mid(0, 1));
        QCOMPARE(library->unreadKeys(), keys.mid(1));

        // b's read is held at row 1; removing a moves b to row 0.
        QTRY_VERIFY(gate->entered.available() > 0);
        QVERIFY(gate->entered.tryAcquire());
        QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog());
        QCOMPARE(backend.removePhotos({keys[0]}), QString());
        QCOMPARE(backend.photoModel()->rowCount(), 3);
        QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog());
        gate->release.release();
        QTRY_COMPARE(library->unreadKeys(), keys.mid(2));
        QCOMPARE(shown(), paths.mid(1, 1));

        // c's read is held at row 1; the undo puts a back and moves c to row 2.
        QTRY_VERIFY(gate->entered.available() > 0);
        QVERIFY(gate->entered.tryAcquire());
        QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog());
        QCOMPARE(backend.undoFileOperation(), QString());
        QCOMPARE(backend.photoModel()->rowCount(), 4);
        gate->hold = false;
        gate->release.release();
        // c and d are read and shown, and nothing is left unread.
        QTRY_VERIFY(library->unreadKeys().isEmpty());
        QTRY_COMPARE(shown(), paths);
        QTRY_VERIFY(!backend.metadataReading() && !backend.catalogSaving());
        QVERIFY2(backend.catalogSaveError().isEmpty(), qPrintable(backend.catalogSaveError()));
        {
            QMutexLocker lock(&gate->mutex);
            QCOMPARE(gate->read, names);
        }
        // Every read was saved for its photo.
        for (const auto &key : std::as_const(keys))
            QCOMPARE(stored("SELECT make FROM source_metadata WHERE photo_id = '" + key + "'"),
                     QString("NIKON CORPORATION"));
    }

    void metadataControllerDiscardsStaleReads() {
        struct Hold {
            QSemaphore entered;
            QSemaphore release;
        };
        const auto hold = std::make_shared<Hold>();
        SourceReader reader([hold](const QString &) {
            hold->entered.release();
            hold->release.acquire();
            return cameraRecord("Leica");
        });
        const auto cleanup = qScopeGuard([hold] { hold->release.release(100); });
        MetadataFixture f;
        const auto a = f.image("a.png", Qt::cyan);
        const auto b = f.image("b.png", Qt::red);
        QVERIFY(f.open({a, b}));

        // The catalog is replaced while the read runs: a new generation, so the result is dropped.
        QVERIFY(f.show(0));
        QVERIFY(hold->entered.tryAcquire(1, 5000));
        f.library.replaceFromCatalog(f.contents());
        hold->release.release();
        QVERIFY(f.settle());
        QVERIFY(!f.library.photo(0).source);
        QVERIFY(!f.stored("a").source);

        // The photo's path changes while the read runs, as a relink does: dropped too.
        f.library.setSelected(-1);
        QVERIFY(f.show(1));
        QVERIFY(hold->entered.tryAcquire(1, 5000));
        f.library.photo(1).path = a;
        hold->release.release();
        QVERIFY(f.settle());
        QVERIFY(!f.library.photo(1).source);
        QVERIFY(!f.stored("b").source);
        QCOMPARE(f.changes, 0);

        // A current read is kept.
        f.library.photo(1).path = b;
        f.library.setSelected(-1);
        QVERIFY(f.show(1));
        QVERIFY(hold->entered.tryAcquire(1, 5000));
        hold->release.release();
        QVERIFY(f.settle());
        QVERIFY(f.library.photo(1).source == cameraRecord("Leica"));
        QVERIFY(f.stored("b").source == cameraRecord("Leica"));
        QCOMPARE(f.changes, 1);
        QCOMPARE(reader.reads->load(), 3);
    }

    void editSessionTruncatesRedoOnANewEdit() {
        EditFixture f;
        QVERIFY(f.start({Qt::cyan}));
        QVERIFY(!f.edit.canUndo() && !f.edit.canRedo());
        f.edit.rotate(true);
        f.edit.rotate(true);
        QCOMPARE(f.photo().history.size(), 3);
        f.edit.undo();
        QCOMPARE(f.photo().step, 1);
        QVERIFY(f.edit.canUndo() && f.edit.canRedo());
        f.edit.redo();
        QCOMPARE(f.photo().step, 2);
        f.edit.undo();
        f.edit.undo();
        QVERIFY(!f.edit.canUndo());
        f.edit.undo();
        QCOMPARE(f.photo().step, 0);

        // A new edit drops both undone rotations.
        f.edit.adjust(Adjustments::Vignette, -20);
        f.edit.finishAdjustment();
        QCOMPARE(f.photo().history.size(), 2);
        QCOMPARE(f.photo().step, 1);
        QVERIFY(!f.edit.canRedo());
        QCOMPARE(f.photo().edits().rotation, 0);

        // Reset is an edit too, and a second reset changes nothing.
        f.edit.reset();
        QCOMPARE(f.photo().history.size(), 3);
        QVERIFY(f.photo().edits() == Adjustments{});
        f.take();
        f.edit.reset();
        QCOMPARE(f.photo().history.size(), 3);
        QVERIFY(f.take().isEmpty());
        QTRY_VERIFY(!f.session.saving());
    }

    // Issue #254: a gesture of any slider that ends where it began leaves the history as it was, with
    // the steps to redo and the oldest step of a full one.
    void editSessionDropsGesturesThatChangeNothing_data() {
        QTest::addColumn<QString>("family");
        for (const char *family : {"adjustment", "curve", "sampled color", "look amount", "mask", "lens blur", "spot"})
            QTest::newRow(family) << family;
    }
    void editSessionDropsGesturesThatChangeNothing() {
        QFETCH(QString, family);
        QTemporaryDir data;
        const QByteArray previous = qgetenv("XDG_DATA_HOME");
        const bool hadPrevious = qEnvironmentVariableIsSet("XDG_DATA_HOME");
        const auto restore = qScopeGuard([&] {
            hadPrevious ? qputenv("XDG_DATA_HOME", previous) : qunsetenv("XDG_DATA_HOME");
        });
        qputenv("XDG_DATA_HOME", data.filePath("data").toUtf8());
        EditFixture f;
        QVERIFY(f.start({Qt::cyan}));
        auto &edit = f.edit;
        // What the slider needs, then the slider away from its value (true) and back to it.
        std::function<bool(bool)> move;
        if (family == "adjustment") {
            move = [&](bool away) { edit.adjust(Adjustments::Contrast, away ? 40 : 0); return true; };
        } else if (family == "curve") {
            move = [&](bool away) {
                return edit.setCurve(0, {QVariantList{0, 0}, QVariantList{128, away ? 180 : 128}, QVariantList{255, 255}});
            };
        } else if (family == "sampled color") {
            QCOMPARE(edit.sampleColor(0.5, 0.5), EditSession::ColorPick::Added);
            move = [&](bool away) { return edit.setSampledColor(0, 5, away ? 40 : 0); };
        } else if (family == "look amount") {
            QByteArray cube = "LUT_3D_SIZE 2\n";
            for (int i = 0; i < 8; ++i)
                cube += QByteArray::number(i >> 2 & 1) + ' ' + QByteArray::number(i >> 1 & 1) + ' ' + QByteArray::number(i & 1) + '\n';
            QVERIFY(write(data.filePath("swap.cube"), cube));
            QVERIFY(edit.setLook(importLook(data.filePath("swap.cube")).look.id, "Swap"));
            move = [&](bool away) { return edit.setLookAmount(away ? 40 : 100); };
        } else if (family == "mask") {
            QCOMPARE(edit.addMask(Adjustments::Mask::Radial), 0);
            move = [&](bool away) { return edit.setMaskLocal(0, Adjustments::Mask::LocalContrast, away ? 40 : 0); };
        } else if (family == "lens blur") {
            QImage map(20, 12, QImage::Format_Grayscale8);
            map.fill(128);
            QVERIFY(edit.setLensBlurMap(map, "depth-test", QString(64, 'a')));
            move = [&](bool away) { return edit.setLensBlur(0, away ? 80 : 50); };
        } else {
            QCOMPARE(edit.addSpot(0.5, 0.5, 0.05, Adjustments::Spot::Heal, 50, 100, 80, 50, true), 0);
            move = [&](bool away) { return edit.setSpotOpacity(0, away ? 40 : 100); };
        }
        edit.adjust(Adjustments::Exposure, 25);
        edit.finishAdjustment();
        edit.undo();
        QVERIFY(edit.canRedo());
        const auto dropped = [&] {
            const auto history = f.photo().history;
            const int step = f.photo().step;
            const bool pushed = move(true) && f.photo().step + 1 == f.photo().history.size() && !edit.canRedo();
            const bool back = move(false);
            edit.finishAdjustment();
            return pushed && back && f.photo().history == history && f.photo().step == step;
        };
        QVERIFY(dropped());
        QVERIFY(edit.canRedo());
        edit.redo();
        QCOMPARE(f.photo().edits().values[Adjustments::Exposure], 25);
        // The catalog has it so too.
        QTRY_VERIFY(!f.session.saving());

        // A full history keeps its oldest step.
        for (int value = 26; f.photo().history.size() < CatalogHistory::maximumSteps; ++value) {
            edit.adjust(Adjustments::Exposure, value);
            edit.finishAdjustment();
        }
        QVERIFY(f.photo().history.first() == Adjustments{});
        QVERIFY(dropped());
        QCOMPARE(f.photo().history.size(), CatalogHistory::maximumSteps);
        QVERIFY(f.photo().history.first() == Adjustments{});

        // A gesture that changes something is a step still, and drops the ones to redo.
        edit.undo();
        const int step = f.photo().step;
        QVERIFY(move(true));
        edit.finishAdjustment();
        QCOMPARE(f.photo().step, step + 1);
        QVERIFY(!edit.canRedo());
        QTRY_VERIFY(!f.session.saving());
    }

    void editSessionRotatesTheCropWithThePhoto() {
        EditFixture f;
        QVERIFY(f.start({Qt::cyan}));
        f.edit.applyCrop(QRectF(0.25, 0, 0.5, 0.5));
        QCOMPARE(f.photo().edits().crop, QRect(10, 0, 20, 12));
        QCOMPARE(f.edit.dimensions(), QSize(20, 12));

        f.edit.rotate(true);
        QCOMPARE(f.photo().edits().rotation, 1);
        QCOMPARE(f.photo().edits().crop, QRect(12, 10, 12, 20));
        QCOMPARE(f.edit.cropRect(), QRectF(0.5, 0.25, 0.5, 0.5));
        QCOMPARE(f.edit.dimensions(), QSize(12, 20));
        QCOMPARE(f.edit.preview().size(), QSize(12, 20));
        QCOMPARE(f.edit.cropPreview().size(), QSize(24, 40));

        f.edit.rotate(false);
        QCOMPARE(f.photo().edits().rotation, 0);
        QCOMPARE(f.photo().edits().crop, QRect(10, 0, 20, 12));
        f.edit.rotate(false);
        QCOMPARE(f.photo().edits().rotation, 3);
        QCOMPARE(f.photo().edits().crop, QRect(0, 10, 12, 20));

        // Without a crop, rotation only swaps the dimensions.
        f.edit.applyCrop(QRectF(0, 0, 1, 1));
        QVERIFY(f.photo().edits().crop.isNull());
        QCOMPARE(f.edit.cropRect(), QRectF(0, 0, 1, 1));
        QCOMPARE(f.edit.dimensions(), QSize(24, 40));
        QTRY_VERIFY(!f.session.saving());
    }

    // Issue #17: a locked aspect is exact to the pixel, kept in lowest terms with the crop, turned
    // with the photo, and back where it was after undo and redo.
    void editSessionLocksTheCropAspect() {
        EditFixture f;
        QVERIFY(f.start({Qt::cyan}));
        QCOMPARE(f.edit.uncroppedSize(), QSize(40, 24));
        QVERIFY(f.edit.cropAspect().isEmpty());
        // A box a little taller than square, locked square: the largest square inside it, centered.
        f.edit.applyCrop(QRectF(0, 0, 0.5, 22.0 / 24), QSize(1, 1));
        QCOMPARE(f.photo().edits().crop, QRect(0, 1, 20, 20));
        QCOMPARE(f.edit.cropAspect(), QSize(1, 1));
        QCOMPARE(f.edit.dimensions(), QSize(20, 20));
        // Lowest terms; an aspect too large to store changes nothing; none is free.
        f.edit.applyCrop(QRectF(0, 0, 1, 1), QSize(4, 2));
        QCOMPARE(f.edit.cropAspect(), QSize(2, 1));
        QCOMPARE(f.photo().edits().crop, QRect(0, 2, 40, 20));
        const auto steps = f.photo().history.size();
        f.edit.applyCrop(QRectF(0, 0, 1, 1), QSize(Adjustments::MaxAspectTerm + 1, 1));
        QCOMPARE(f.photo().history.size(), steps);
        QCOMPARE(f.edit.cropAspect(), QSize(2, 1));
        // The photo's own aspect over the whole photo is no crop, but the lock stays, as a Crop step.
        f.edit.applyCrop(QRectF(0, 0, 1, 1), QSize(5, 3));
        QVERIFY(f.photo().edits().crop.isNull());
        QCOMPARE(f.edit.cropAspect(), QSize(5, 3));
        QVERIFY(f.edit.historyChanges().last().contains("crop"));

        // Review: a 16:9 fit is stable, so a later step is only what it changed, and reapplying the
        // shown crop (reopening Crop and pressing Enter) adds no step.
        f.edit.applyCrop(QRectF(0, 0, 38.0 / 40, 22.0 / 24), QSize(16, 9));
        QCOMPARE(f.photo().edits().crop.size(), QSize(38, 21));
        const auto fitted = f.photo().edits().crop;
        const auto cropSteps = f.photo().history.size();
        f.edit.applyCrop(f.edit.cropRect(), f.edit.cropAspect());
        QCOMPARE(f.photo().history.size(), cropSteps);
        QCOMPARE(f.photo().edits().crop, fitted);
        f.edit.adjust(Adjustments::Exposure, 10);
        f.edit.finishAdjustment();
        QCOMPARE(f.edit.historyChanges().last(), QStringList{"tone"});
        f.edit.applyCrop(QRectF(0.25, 0, 0.5, 1), QSize(1, 1));
        QCOMPARE(f.photo().edits().crop, QRect(10, 2, 20, 20));
        QCOMPARE(f.edit.cropAspect(), QSize(1, 1));
        f.edit.applyCrop(QRectF(0, 0, 0.75, 1), QSize(3, 2));
        QCOMPARE(f.photo().edits().crop, QRect(0, 2, 30, 20));
        f.edit.rotate(true);
        QCOMPARE(f.edit.cropAspect(), QSize(2, 3));
        QCOMPARE(f.photo().edits().crop.size(), QSize(20, 30));
        f.edit.undo();
        QCOMPARE(f.edit.cropAspect(), QSize(3, 2));
        QCOMPARE(f.photo().edits().crop, QRect(0, 2, 30, 20));
        f.edit.undo();
        QCOMPARE(f.edit.cropAspect(), QSize(1, 1));
        f.edit.redo();
        f.edit.redo();
        QCOMPARE(f.edit.cropAspect(), QSize(2, 3));
        // A free crop clears the lock.
        f.edit.applyCrop(QRectF(0, 0, 0.5, 0.5));
        QVERIFY(f.edit.cropAspect().isEmpty());
        QTRY_VERIFY(!f.session.saving());
    }

    // Issue #17 slice 2: the crop tool tries straighten and flips on its preview without storing
    // them; Apply stores them with the crop, inside the straightened photo, as one step; a quarter
    // turn swaps the flips; undo brings the geometry back.
    void editSessionStraightensAndFlipsWithTheCrop() {
        EditFixture f;
        QVERIFY(f.start({Qt::cyan}));
        const QImage stored = f.edit.cropPreview();
        const int revision = f.edit.cropRevision();
        f.edit.previewGeometry({80, true, false});
        QVERIFY(f.edit.cropRevision() > revision);
        QVERIFY(f.edit.cropPreview() != stored);
        QCOMPARE(f.edit.cropPreview().size(), stored.size());
        QCOMPARE(f.edit.straighten(), 0);
        QCOMPARE(f.photo().history.size(), 1);
        f.edit.clearPreviewGeometry();
        QCOMPARE(f.edit.cropPreview(), stored);
        // Out of range is clamped.
        f.edit.previewGeometry({10000, false, false});
        f.edit.clearPreviewGeometry();

        // The box shrinks inside the straightened photo; one that fits is kept.
        const QRectF inside = f.edit.constrainCropRect(QRectF(0, 0, 1, 1), 80, {});
        QVERIFY(inside.width() < 1 && inside.height() < 1);
        QVERIFY(f.edit.cropFits(inside, 80));
        QVERIFY(!f.edit.cropFits(QRectF(0, 0, 1, 1), 80));
        QVERIFY(f.edit.cropFits(QRectF(0, 0, 1, 1), 0));

        f.edit.applyCrop(QRectF(0, 0, 1, 1), {}, EditSession::Geometry{80, true, false});
        QCOMPARE(f.photo().history.size(), 2);
        QCOMPARE(f.edit.straighten(), 80);
        QVERIFY(f.edit.flipHorizontal() && !f.edit.flipVertical());
        QVERIFY(cropInsidePhoto(f.photo().edits().crop, QSize(40, 24), 80));
        QCOMPARE(f.edit.dimensions(), f.photo().edits().crop.size());
        QCOMPARE(f.edit.historyChanges().last(), (QStringList{"geometry", "crop"}));
        // A quarter turn swaps the flips and keeps the angle; the crop stays inside.
        f.edit.rotate(true);
        QVERIFY(!f.edit.flipHorizontal() && f.edit.flipVertical());
        QCOMPARE(f.edit.straighten(), 80);
        // The turn swapped the flips and turned the crop, and is only Rotation in the history.
        QCOMPARE(f.edit.historyChanges().last(), QStringList{"rotation"});
        QVERIFY(cropInsidePhoto(f.photo().edits().crop, QSize(24, 40), 80));
        f.edit.undo();
        f.edit.undo();
        QVERIFY(!f.photo().edits().hasGeometry());
        QVERIFY(f.photo().edits().crop.isNull());
        f.edit.redo();
        QCOMPARE(f.edit.straighten(), 80);
        QTRY_VERIFY(!f.session.saving());
    }

    // Issue #17 slice 3: perspective is tried and applied with the crop like straighten; a quarter
    // turn turns it; the session maps points through it and solves it from lines given as fractions.
    void editSessionTiltsThePerspectiveWithTheCrop() {
        EditFixture f;
        QVERIFY(f.start({Qt::cyan}));
        const QImage stored = f.edit.cropPreview();
        f.edit.previewGeometry({0, false, false, 60, -20});
        QVERIFY(f.edit.cropPreview() != stored);
        QCOMPARE(f.edit.perspectiveVertical(), 0);
        QCOMPARE(f.photo().history.size(), 1);
        f.edit.clearPreviewGeometry();
        // Out of range is clamped: the same preview as the limits.
        f.edit.previewGeometry({0, false, false, 500, -500});
        const QImage clamped = f.edit.cropPreview();
        f.edit.previewGeometry({0, false, false, 100, -100});
        QCOMPARE(f.edit.cropPreview(), clamped);
        f.edit.clearPreviewGeometry();

        const PhotoWarp warp{0, 60, -20};
        const QRectF inside = f.edit.constrainCropRect(QRectF(0, 0, 1, 1), warp, {});
        QVERIFY(inside.width() < 1 && f.edit.cropFits(inside, warp) && !f.edit.cropFits(QRectF(0, 0, 1, 1), warp));
        // Points as fractions, there and back.
        const QPointF shown = f.edit.warpPoint(QPointF(0.2, 0.1), warp);
        QVERIFY(QLineF(shown, QPointF(0.2, 0.1)).length() > 0.01);
        const auto back = f.edit.unwarpPoint(shown, warp);
        QVERIFY(back && QLineF(*back, QPointF(0.2, 0.1)).length() < 1e-9);
        // Two lines leaning in toward the top, as a tall building's sides do, need the top widened.
        const PhotoWarp solved = f.edit.solveGuides({{QPointF(0.2, 0.9), QPointF(0.3, 0.1), true},
                                                     {QPointF(0.8, 0.9), QPointF(0.7, 0.1), true}},
                                                    {0, 0, -20}, {true, true, false});
        QVERIFY(solved.vertical > 20 && qAbs(solved.straighten) <= 2 && solved.horizontal == -20);

        f.edit.applyCrop(QRectF(0, 0, 1, 1), {}, EditSession::Geometry{30, false, true, 60, -20});
        QCOMPARE(f.photo().history.size(), 2);
        QCOMPARE(f.edit.perspectiveVertical(), 60);
        QCOMPARE(f.edit.perspectiveHorizontal(), -20);
        QVERIFY(cropInsidePhoto(f.photo().edits().crop, QSize(40, 24), PhotoWarp(30, 60, -20)));
        QCOMPARE(f.edit.historyChanges().last(), (QStringList{"geometry", "crop"}));
        f.edit.rotate(false);
        QCOMPARE(std::pair(f.edit.perspectiveVertical(), f.edit.perspectiveHorizontal()), turnPerspective(60, -20, false));
        QVERIFY(cropInsidePhoto(f.photo().edits().crop, QSize(24, 40), warpOf(f.photo().edits())));
        QCOMPARE(f.edit.historyChanges().last(), QStringList{"rotation"});
        f.edit.undo();
        f.edit.undo();
        QVERIFY(!f.photo().edits().hasGeometry());
        QTRY_VERIFY(!f.session.saving());
    }

    void editSessionClampsCropsAndValues() {
        EditFixture f;
        QVERIFY(f.start({Qt::cyan}));
        // Outside the frame, empty, and non-finite rectangles change nothing.
        f.edit.applyCrop(QRectF(2, 2, 1, 1));
        f.edit.applyCrop(QRectF(0, 0, 0, 0.5));
        f.edit.applyCrop(QRectF(qQNaN(), 0, 0.5, 0.5));
        f.edit.applyCrop(QRectF(0, 0, qInf(), 0.5));
        QCOMPARE(f.photo().history.size(), 1);
        QVERIFY(f.take().isEmpty());

        // Overhanging edges are cut at the frame.
        f.edit.applyCrop(QRectF(-0.5, -0.5, 1, 1));
        QCOMPARE(f.photo().edits().crop, QRect(0, 0, 20, 12));
        f.edit.applyCrop(QRectF(0.5, 0.5, 2, 2));
        QCOMPARE(f.photo().edits().crop, QRect(20, 12, 20, 12));
        // A sliver keeps at least one pixel inside the frame.
        f.edit.applyCrop(QRectF(0.999, 0.999, 0.001, 0.001));
        QCOMPARE(f.photo().edits().crop, QRect(39, 23, 1, 1));

        const auto exposure = Adjustments::Exposure;
        f.edit.adjust(exposure, 1000000);
        QCOMPARE(f.edit.values().value(exposure).toInt(), Adjustments::maximum(exposure));
        f.edit.adjust(exposure, -1000000);
        QCOMPARE(f.edit.values().value(exposure).toInt(), Adjustments::minimum(exposure));
        f.edit.finishAdjustment();
        QCOMPARE(EditSession::controlMinimum(exposure), Adjustments::minimum(exposure));
        QCOMPARE(EditSession::controlMaximum(-1), 0);
        QCOMPARE(EditSession::controlMaximum(Adjustments::Count), 0);
        QCOMPARE(EditSession::controlLabels().size(), qsizetype(Adjustments::Count));
        // Unknown controls are ignored.
        const auto history = f.photo().history.size();
        f.edit.adjust(-1, 5);
        f.edit.adjust(Adjustments::Count, 5);
        QCOMPARE(f.photo().history.size(), history);
        QTRY_VERIFY(!f.session.saving());
    }

    void editSessionCoalescesADragIntoOneEntryAndSave() {
        EditFixture f;
        QVERIFY(f.start({Qt::cyan}));
        const int revision = f.edit.revision();
        f.edit.adjust(Adjustments::Exposure, 10);
        QCOMPARE(f.edit.activeControl(), int(Adjustments::Exposure));
        // A drag holds catalog transfers back.
        QVERIFY(!f.session.canBackup());
        f.edit.adjust(Adjustments::Exposure, 20);
        f.edit.adjust(Adjustments::Exposure, 20);
        f.edit.adjust(Adjustments::Exposure, 30);
        // One changed per moving adjust, and nothing saved until the drag ends.
        QCOMPARE(f.take(), (QStringList{"active 0", "detail", "changed", "detail", "changed", "detail", "changed"}));
        // The moves render on a worker, one at a time, and moves made while one runs coalesce into the
        // next (issue #244): here the first is overtaken before it is shown, so only the last is.
        QCOMPARE(f.edit.revision(), revision + 1);
        QCOMPARE(f.photo().history.size(), 2);
        f.edit.finishAdjustment();
        QCOMPARE(f.take(), (QStringList{"save", "active -1"}));
        QCOMPARE(f.photo().edits().values[Adjustments::Exposure], 30);
        f.edit.finishAdjustment();
        QVERIFY(f.take().isEmpty());

        // Moving another control ends the first drag and starts a new entry.
        f.edit.adjust(Adjustments::Contrast, 5);
        f.edit.adjust(Adjustments::Exposure, 40);
        QCOMPARE(f.photo().history.size(), 4);
        QCOMPARE(f.take(), (QStringList{"active 1", "detail", "changed", "active -1", "active 0", "detail",
                                        "changed"}));
        f.edit.undo();
        QCOMPARE(f.take(), (QStringList{"active -1", "detail", "changed"}));
        QCOMPARE(f.photo().edits().values[Adjustments::Exposure], 30);
        QVERIFY(f.edit.dirty());
        QTRY_VERIFY(!f.session.saving());
    }

    void editSessionReloadsAStaleCompare() {
        EditFixture f;
        QVERIFY(f.start({Qt::cyan, Qt::red, Qt::blue}));
        const auto cyan = f.library.photo(0).key(), red = f.library.photo(1).key(), blue = f.library.photo(2).key();
        // Anything but two different photos of the library clears the pair, which is already clear.
        f.edit.setCompareKeys({cyan, cyan});
        f.edit.setCompareKeys({cyan, f.dir.filePath("absent.png")});
        f.edit.setCompareKeys({cyan});
        QVERIFY(f.take().isEmpty());

        f.edit.setCompareKeys({cyan, red});
        f.edit.setCompareKeys({red, blue});
        QVERIFY(f.edit.compareLoading());
        QCOMPARE(f.take(), (QStringList{"compare", "compare"}));
        // The first worker's result is dropped and the pair loaded again.
        QTRY_VERIFY(!f.edit.compareLoading());
        QCOMPARE(f.take(), QStringList{"compare"});
        QCOMPARE(f.edit.comparePreview(0).pixelColor(0, 0), QColor(Qt::red));
        QCOMPARE(f.edit.comparePreview(1).pixelColor(0, 0), QColor(Qt::blue));
        QVERIFY(f.edit.comparePreview(2).isNull());

        f.edit.setCompareKeys({red, blue});
        QVERIFY(f.take().isEmpty());
        f.edit.setCompareKeys({});
        QCOMPARE(f.take(), QStringList{"compare"});
        QVERIFY(f.edit.comparePreview(0).isNull());
    }

    void editSessionReportsAFailedDetailAndExport() {
        EditFixture f;
        QVERIFY(f.start({Qt::cyan, Qt::red}));
        const auto out = f.dir.filePath("out.png");
        // The folder moved away while the preview stays loaded: the detail render and export fail.
        // Moving the folder rather than the file keeps the watcher quiet.
        const auto away = f.dir.path() + "-away";
        QVERIFY(QDir().rename(f.dir.path(), away));
        f.edit.setDetailZoom(true, false);
        QTRY_VERIFY(f.edit.detailFailed());
        QVERIFY(!f.edit.detailReady());
        QCOMPARE(f.take(), (QStringList{"detail", "detail"}));
        f.edit.exportPhoto(QUrl::fromLocalFile(out));
        QTRY_VERIFY(!f.session.busy());
        QCOMPARE(f.take(), (QStringList{"status 5", "changed"}));
        QVERIFY(!QFileInfo::exists(out));

        QVERIFY(QDir().rename(away, f.dir.path()));
        f.edit.setDetailZoom(true, true);
        QTRY_VERIFY(f.edit.detailReady());
        QCOMPARE(f.edit.detailImage().size(), QSize(40, 24));
        QCOMPARE(f.take(), (QStringList{"detail", "detail"}));
        f.edit.setDetailZoom(false, false);
        QCOMPARE(f.take(), QStringList{"detail"});

        // Over a photo of the library: refused at once.
        f.edit.exportPhoto(QUrl::fromLocalFile(f.library.photo(1).path));
        QCOMPARE(f.take(), QStringList{"status 3"});
        // A picker answer for a photo no longer selected is refused.
        f.edit.exportCurrent();
        QVERIFY(f.show(1));
        f.take();
        f.edit.exportSelected(QUrl::fromLocalFile(out));
        QCOMPARE(f.take(), QStringList{"status 6"});
        f.edit.exportCurrent();
        f.edit.exportSelected(QUrl::fromLocalFile(out));
        QTRY_VERIFY(!f.session.busy());
        QCOMPARE(f.take(), (QStringList{"status 4", "changed"}));
        QVERIFY(QFileInfo::exists(out));
    }

    void exportNeverCarriesTheSourcesMetadata() {
        // Text chunks, a comment, EXIF, and XMP (a location, a city, an orientation) in the source are
        // never in an export, with the metadata on or off; with the location, only Photo Lab's GPS.
        for (const QString sourceSuffix : {"png", "jpg"}) {
            EditFixture f;
            const QString path = f.dir.filePath("private." + sourceSuffix);
            QCOMPARE(writePrivatePhoto(path), QString());
            QVERIFY(f.open({QFileInfo(path).canonicalFilePath()}));
            QVERIFY(f.show(0) && f.originals.sourceReady());
            QTRY_VERIFY(!f.session.saving());
            const auto before = folderSnapshot(f.dir.path()).value("private." + sourceSuffix);
            PhotoMetadata edited;
            edited.title = "Harbour";
            f.library.photo(0).metadata = edited;
            f.library.photo(0).source = cameraRecord("Canon");
            f.take();
            const QSet<QString> fields{"Exif.Image.Orientation", "Xmp.dc.title", "Exif.Photo.DateTimeOriginal",
                                       "Xmp.exif.DateTimeOriginal", "Xmp.photoshop.DateCreated"};
            const QSet<QString> gps{"Exif.Image.GPSTag", "Exif.GPSInfo.GPSVersionID", "Exif.GPSInfo.GPSLatitudeRef",
                                    "Exif.GPSInfo.GPSLatitude", "Exif.GPSInfo.GPSLongitudeRef",
                                    "Exif.GPSInfo.GPSLongitude"};
            for (const QString suffix : {"png", "jpg"}) {
                const struct {
                    QString name;
                    ExportOptions options;
                    QSet<QString> written;
                } cases[] = {{"on", {}, fields}, {"located", embedding(true, true), fields | gps}, {"off", embedding(false, false), {}}};
                for (const auto &c : cases) {
                    const QString out = f.dir.filePath(c.name + "." + suffix);
                    f.edit.exportPhoto(QUrl::fromLocalFile(out), c.options);
                    QTRY_VERIFY(!f.session.busy());
                    QCOMPARE(f.take(), (QStringList{"status 4", "changed"}));
                    const QStringList leaks = leakedMetadata(out, c.written);
                    QVERIFY2(leaks.isEmpty(), qPrintable(sourceSuffix + " to " + out + ": " + leaks.join("; ")));
                    const auto values = embeddedMetadata(out);
                    for (const auto &key : c.written)
                        QVERIFY2(values.contains(key), qPrintable(out + ": " + key));
                }
                // Only Photo Lab's GPS: the cached position, never the source's XMP one.
                const auto located = readSourceMetadata(f.dir.filePath("located." + suffix));
                QVERIFY(located.gpsLatitude && std::abs(*located.gpsLatitude - 55.676098) < 1e-6);
            }
            QCOMPARE(folderSnapshot(f.dir.path()).value("private." + sourceSuffix), before);
        }
    }

    void exportEmbedsMetadataOnlyAsAsked() {
        EditFixture f;
        QVERIFY(f.start({Qt::cyan, Qt::red}));
        const QString original = f.photo().path;
        const auto before = folderSnapshot(QFileInfo(original).absolutePath()).value(QFileInfo(original).fileName());
        PhotoMetadata edited;
        edited.title = "Harbour";
        edited.caption = "Boats at dawn";
        edited.creator = "Ann Example";
        edited.copyright = "© 2024 Ann Example";
        edited.keywords = {"Quay", "Sea"};
        f.library.photo(0).metadata = edited;
        f.library.photo(0).source = cameraRecord("Canon");
        // The pixels are rotated, so the export's orientation is 1 whatever the original's.
        f.edit.rotate(true);
        QTRY_VERIFY(!f.session.saving());
        f.take();
        const auto exportTo = [&](const QString &name, const ExportOptions &options) {
            const QString out = f.dir.filePath(name);
            f.edit.exportPhoto(QUrl::fromLocalFile(out), options);
            if (!QTest::qWaitFor([&] { return !f.session.busy(); }))
                return QString();
            return f.take() == QStringList{"status 4", "changed"} ? out : QString();
        };

        // The default: the fields and the capture time, without the location.
        const QString plain = exportTo("default.jpg", {});
        QVERIFY(!plain.isEmpty());
        QCOMPARE(QImage(plain).size(), QSize(24, 40));
        auto values = embeddedMetadata(plain);
        QCOMPARE(values.value("Exif.Image.Orientation"), QString("1"));
        QCOMPARE(values.value("Xmp.dc.title"), QString("lang=\"x-default\" Harbour"));
        QCOMPARE(values.value("Xmp.dc.description"), QString("lang=\"x-default\" Boats at dawn"));
        QCOMPARE(values.value("Xmp.dc.creator"), QString("Ann Example"));
        QCOMPARE(values.value("Xmp.dc.rights"), QString("lang=\"x-default\" © 2024 Ann Example"));
        QCOMPARE(values.value("Xmp.dc.subject"), QString("Quay, Sea"));
        QCOMPARE(values.value("Exif.Photo.DateTimeOriginal"), QString("2024:06:15 14:30:45"));
        for (const auto &key : values.keys())
            QVERIFY2(!key.startsWith("Exif.GPSInfo"), qPrintable(key));

        // The location only when asked, as a PNG too.
        const QString located = exportTo("located.png", embedding(true, true));
        QVERIFY(!located.isEmpty());
        const auto source = readSourceMetadata(located);
        QVERIFY(source.gpsLatitude && std::abs(*source.gpsLatitude - 55.676098) < 1e-6);
        QVERIFY(source.gpsLongitude && std::abs(*source.gpsLongitude - 12.568337) < 1e-6);
        QCOMPARE(embeddedMetadata(located).value("Xmp.dc.title"), QString("lang=\"x-default\" Harbour"));

        // An override replaces the file's capture time.
        f.library.photo(0).metadata.captureOverride = "2023-01-02T03:04:05+01:00";
        const QString overridden = exportTo("override.jpg", {});
        QVERIFY(!overridden.isEmpty());
        values = embeddedMetadata(overridden);
        QCOMPARE(values.value("Exif.Photo.DateTimeOriginal"), QString("2023:01:02 03:04:05"));
        QCOMPARE(values.value("Exif.Photo.OffsetTimeOriginal"), QString("+01:00"));

        // Without metadata, from a source with no metadata of its own, the file is byte for byte what
        // export wrote before.
        for (const QString suffix : {"jpg", "png"}) {
            const QString bare = exportTo("bare." + suffix, embedding(false, false));
            QVERIFY(!bare.isEmpty());
            const QString reference = f.dir.filePath("reference." + suffix);
            QVERIFY(writePhoto(developPhoto(readPhoto(original), f.photo().edits()), reference));
            QFile a(bare), b(reference);
            QVERIFY(a.open(QIODevice::ReadOnly) && b.open(QIODevice::ReadOnly));
            QCOMPARE(a.readAll(), b.readAll());
            values = embeddedMetadata(bare);
            for (const auto &key : values.keys())
                QVERIFY2(!key.startsWith("Exif.") && !key.startsWith("Xmp.") && !key.startsWith("Iptc."),
                         qPrintable(key));
        }

        // A photo whose source metadata isn't cached yet reads it from the original.
        f.library.photo(0).metadata.captureOverride.clear();
        f.library.photo(0).source.reset();
        {
            SourceReader reader([](const QString &) {
                auto record = cameraRecord("Nikon");
                record.capturedAt = "2022-02-02T02:02:02";
                return record;
            });
            const QString uncached = exportTo("uncached.jpg", {});
            QVERIFY(!uncached.isEmpty());
            QCOMPARE(*reader.reads, 1);
            QCOMPARE(embeddedMetadata(uncached).value("Exif.Photo.DateTimeOriginal"), QString("2022:02:02 02:02:02"));
        }

        // The original is never written.
        QCOMPARE(folderSnapshot(QFileInfo(original).absolutePath()).value(QFileInfo(original).fileName()), before);
    }

    // Issue #235, decision 3: the place names are location. With the metadata and the location every IPTC
    // field goes out; with the metadata alone, all but the place names; without the metadata, none.
    void exportsIptcPlaceNamesOnlyWithTheLocation() {
        EditFixture f;
        QVERIFY(f.start({Qt::cyan, Qt::red}));
        PhotoMetadata edited;
        edited.title = "Harbour";
        for (int field = 0; field < iptc::FieldCount; ++field)
            edited.iptc[field] = iptcValue(iptc::fields[field].key);
        f.library.photo(0).metadata = edited;
        f.library.photo(0).source = cameraRecord("Canon");
        QTRY_VERIFY(!f.session.saving());
        f.take();
        const auto exportTo = [&](const QString &name, const ExportOptions &options) {
            const QString out = f.dir.filePath(name);
            f.edit.exportPhoto(QUrl::fromLocalFile(out), options);
            if (!QTest::qWaitFor([&] { return !f.session.busy(); }))
                return QMap<QString, QString>{{"error", "timed out"}};
            if (f.take() != QStringList{"status 4", "changed"})
                return QMap<QString, QString>{{"error", "not written"}};
            return embeddedMetadata(out);
        };
        for (const QString suffix : {"jpg", "png"}) {
            const auto located = exportTo("located." + suffix, embedding(true, true));
            const auto unlocated = exportTo("unlocated." + suffix, embedding(true, false));
            const auto bare = exportTo("bare." + suffix, embedding(false, false));
            for (const auto *values : {&located, &unlocated, &bare})
                QVERIFY2(!values->contains("error"), qPrintable(values->value("error")));
            for (int field = 0; field < iptc::FieldCount; ++field) {
                const auto &info = iptc::fields[field];
                const QString key = QLatin1String(info.xmpKey);
                const QString value = info.kind == iptc::Kind::LangAlt ? "lang=\"x-default\" " + edited.iptc[field]
                                                                        : edited.iptc[field];
                QCOMPARE(located.value(key), value);
                QCOMPARE(unlocated.value(key), info.location ? QString() : value);
                QVERIFY2(!bare.contains(key), qPrintable(key));
            }
            QCOMPARE(unlocated.value("Xmp.dc.title"), QString("lang=\"x-default\" Harbour"));
            for (const auto *values : {&located, &unlocated, &bare}) {
                for (const auto &key : values->keys())
                    QVERIFY2(!key.startsWith("Iptc."), qPrintable(key));
            }
            QVERIFY(!bare.contains("Xmp.dc.title"));
        }
    }

    // Issue #235, decision 3, for Export shown (BatchExport): with the metadata and the location every
    // IPTC field goes out; with the metadata alone, all but the place names; without the metadata, none.
    void batchExportsIptcPlaceNamesOnlyWithTheLocation() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        for (const QString folder : {"src", "located", "unlocated", "bare"})
            QVERIFY(QDir(dir.path()).mkpath(folder));
        QImage image(40, 24, QImage::Format_RGB32);
        image.fill(Qt::cyan);
        const QString input = dir.filePath("src/harbour.png");
        QVERIFY(image.save(input));
        Backend backend;
        CatalogTestPicker picker;
        backend.setPicker(&picker);
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(input)});
        QTRY_VERIFY(backend.sourceReady() && !backend.busy() && backend.shownPhotoCount() == 1);
        const QString key = photoKey(backend.photoModel(), input);
        QCOMPARE(backend.setMetadataField("title", "Harbour", key), QString());
        for (const auto &field : iptc::fields)
            QCOMPARE(backend.setMetadataField(field.key, iptcValue(field.key), key), QString());
        QTRY_VERIFY(!backend.catalogSaving());

        QSignalSpy finished(&backend, &Backend::batchExportFinished);
        const auto exportTo = [&](const QString &folder, bool metadata, bool location) {
            backend.chooseBatchExportFolder(metadata, location, 95, 0, "{name}", 0, {}, 0, "jpg");
            backend.exportToFolder(QUrl::fromLocalFile(dir.filePath(folder)));
            if (!QTest::qWaitFor([&] { return !backend.busy() && !finished.isEmpty(); }))
                return QString();
            const int written = finished.takeLast().first().toInt();
            const QString out = dir.filePath(folder + "/harbour.jpg");
            return written == 1 && QFileInfo::exists(out) ? out : QString();
        };
        const QString located = exportTo("located", true, true);
        const QString unlocated = exportTo("unlocated", true, false);
        const QString bare = exportTo("bare", false, false);
        QVERIFY(!located.isEmpty() && !unlocated.isEmpty() && !bare.isEmpty());

        const auto locatedValues = embeddedMetadata(located), unlocatedValues = embeddedMetadata(unlocated),
                   bareValues = embeddedMetadata(bare);
        for (const auto *values : {&locatedValues, &unlocatedValues, &bareValues})
            QVERIFY2(!values->contains("error"), qPrintable(values->value("error")));
        for (int field = 0; field < iptc::FieldCount; ++field) {
            const auto &info = iptc::fields[field];
            const QString xmpKey = QLatin1String(info.xmpKey);
            const QString cleaned = *MetadataController::cleanedValue(QLatin1String(info.key), iptcValue(info.key));
            const QString value = info.kind == iptc::Kind::LangAlt ? "lang=\"x-default\" " + cleaned : cleaned;
            QCOMPARE(locatedValues.value(xmpKey), value);
            QCOMPARE(unlocatedValues.value(xmpKey), info.location ? QString() : value);
            QVERIFY2(!bareValues.contains(xmpKey), qPrintable(xmpKey));
        }
        QCOMPARE(unlocatedValues.value("Xmp.dc.title"), QString("lang=\"x-default\" Harbour"));
        QVERIFY(!bareValues.contains("Xmp.dc.title"));
        // XMP only, never IPTC-IIM; without the metadata, no IPTC Core property at all.
        for (const auto *values : {&locatedValues, &unlocatedValues, &bareValues}) {
            for (const auto &name : values->keys())
                QVERIFY2(!name.startsWith("Iptc."), qPrintable(name));
        }
        for (const auto &name : bareValues.keys())
            QVERIFY2(!name.startsWith("Xmp.iptc") && !name.startsWith("Xmp.photoshop"), qPrintable(name));

        // exiftool, an independent reader, agrees: place names only with the location, and no IPTC-IIM.
        const QString exiftool = exiftoolPath();
        if (exiftool.isEmpty()) {
            if (qEnvironmentVariableIsSet("PHOTOLAB_REQUIRE_EXIFTOOL"))
                QFAIL("exiftool isn't installed, and PHOTOLAB_REQUIRE_EXIFTOOL requires it");
            QSKIP("exiftool isn't installed");
        }
        const auto tagsOf = [&](const QString &path) {
            QProcess process;
            process.start(exiftool, {"-j", "-G1", "-a", path});
            if (!process.waitForFinished(30000) || process.exitCode() != 0)
                return QJsonObject{{"error", QString::fromUtf8(process.readAllStandardError())}};
            return QJsonDocument::fromJson(process.readAllStandardOutput()).array().first().toObject();
        };
        const auto locatedTags = tagsOf(located), unlocatedTags = tagsOf(unlocated), bareTags = tagsOf(bare);
        for (const auto *tags : {&locatedTags, &unlocatedTags, &bareTags}) {
            QVERIFY2(!tags->contains("error"), qPrintable(tags->value("error").toString()));
            for (const auto &tag : tags->keys())
                QVERIFY2(!tag.startsWith("IPTC:") && !tag.startsWith("Photoshop:"), qPrintable(tag));
        }
        QCOMPARE(locatedTags.value("XMP-photoshop:City").toString(), iptcValue("city"));
        QCOMPARE(locatedTags.value("XMP-iptcCore:Location").toString(), iptcValue("sublocation"));
        QCOMPARE(locatedTags.value("XMP-photoshop:Headline").toString(), iptcValue("headline"));
        QCOMPARE(locatedTags.value("XMP-iptcCore:CreatorWorkEmail").toString(), iptcValue("contactEmail"));
        QVERIFY(!unlocatedTags.contains("XMP-photoshop:City") && !unlocatedTags.contains("XMP-iptcCore:Location"));
        QCOMPARE(unlocatedTags.value("XMP-photoshop:Headline").toString(), iptcValue("headline"));
        QCOMPARE(unlocatedTags.value("XMP-iptcCore:CreatorWorkEmail").toString(), iptcValue("contactEmail"));
        QVERIFY(!bareTags.contains("XMP-photoshop:Headline") && !bareTags.contains("XMP-iptcCore:CreatorWorkEmail"));
        QVERIFY(!bareTags.contains("XMP-photoshop:City"));
    }

    // Issue #232, acceptance 1: removing marked photos removes their records, history, snapshots,
    // virtual copies, and album and stack places from the catalog, and touches no other photo and no
    // file: every original and sidecar keeps its bytes and modification time.
    void removesPhotosFromTheCatalog() {
        FilesFixture f;
        FilesFixture::Scene scene;
        const auto bBefore = fileState(f.b);
        FileState aBefore, sidecarBefore;
        {
            Backend backend;
            f.prepare(backend, scene, true);
            QVERIFY(!QTest::currentTestFailed());
            aBefore = fileState(f.a);
            sidecarBefore = fileState(f.sidecar);
            QVERIFY(!aBefore.bytes.isEmpty() && !sidecarBefore.bytes.isEmpty());
            QCOMPARE(backend.fileUndo().value("kind").toString(), QString());
            QVERIFY(!backend.removePhotos({}).isEmpty());
            QVERIFY(!backend.removePhotos({"unknown"}).isEmpty());
            QCOMPARE(backend.photos().size(), 3);

            // The original takes its virtual copy with it.
            QSignalSpy undoChanged(&backend, &Backend::fileUndoChanged);
            QCOMPARE(backend.removePhotos({scene.a}), QString());
            QCOMPARE(undoChanged.size(), 1);
            QCOMPARE(FilesFixture::keys(backend), QStringList{scene.b});
            QCOMPARE(backend.fileUndo().value("kind").toString(), QString("remove"));
            QCOMPARE(backend.fileUndo().value("count").toInt(), 2);
            QTRY_VERIFY(backend.photoKey() == scene.b && backend.sourceReady());
            QVERIFY(backend.photoStack(0).isEmpty());
            QCOMPARE(FilesFixture::albumKeys(backend, "Picks"), QStringList{scene.b});
            QCOMPARE(backend.values()[Adjustments::Exposure].toInt(), -50);
            QTRY_VERIFY(!backend.catalogSaving());
            QVERIFY2(backend.catalogSaveError().isEmpty(), qPrintable(backend.catalogSaveError()));
            QCOMPARE(fileState(f.a), aBefore);
            QCOMPARE(fileState(f.sidecar), sidecarBefore);
            QCOMPARE(fileState(f.b), bBefore);
        }
        for (const auto &id : {scene.a, scene.copy})
            for (const QString table : {"photos", "photo_history", "snapshots", "photo_metadata", "photo_keywords",
                                        "source_metadata", "album_members"})
                QVERIFY2(f.rows(table, id) == 0, qPrintable(table));
        QCOMPARE(f.rows("photos", scene.b), 1);
        QCOMPARE(f.rows("album_members", scene.b), 1);
        {
            Backend backend;
            backend.openCatalog(f.catalog);
            QTRY_VERIFY(backend.sourceReady());
            QCOMPARE(FilesFixture::keys(backend), QStringList{scene.b});
            QCOMPARE(backend.values()[Adjustments::Exposure].toInt(), -50);
            QCOMPARE(backend.historySteps().size(), 2);
            QCOMPARE(FilesFixture::albumKeys(backend, "Picks"), QStringList{scene.b});
            QVERIFY(backend.photoStack(0).isEmpty());
            // Undo lasts for the session.
            QCOMPARE(backend.fileUndo().value("kind").toString(), QString());
            QVERIFY(!backend.undoFileOperation().isEmpty());
            // A virtual copy alone can be removed too, and its original stays.
            QVERIFY(backend.createVirtualCopy());
            QTRY_VERIFY(backend.sourceReady() && backend.isVirtualCopy());
            const QString copy = backend.photoKey();
            // Removing waits until the copy's save has finished.
            QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog());
            QCOMPARE(backend.removePhotos({copy}), QString());
            QCOMPARE(FilesFixture::keys(backend), QStringList{scene.b});
            QCOMPARE(backend.fileUndo().value("count").toInt(), 1);
            QTRY_VERIFY(!backend.catalogSaving());
        }
        QCOMPARE(fileState(f.a), aBefore);
        QCOMPARE(fileState(f.sidecar), sidecarBefore);
        QCOMPARE(fileState(f.b), bBefore);
        QVERIFY(f.trash.trashedFiles().isEmpty());
    }

    // Issue #232, decision D2: undoing a remove puts back every record with what went with it: the same
    // ids at their places, edits, history, snapshots, metadata, virtual copies, and album and stack places.
    void undoesARemove() {
        FilesFixture f;
        FilesFixture::Scene scene;
        {
            Backend backend;
            f.prepare(backend, scene, true);
            QVERIFY(!QTest::currentTestFailed());
            QCOMPARE(backend.removePhotos({scene.a, scene.b}), QString());
            QVERIFY(FilesFixture::keys(backend).isEmpty());
            QCOMPARE(backend.selected(), -1);
            QCOMPARE(backend.fileUndo().value("count").toInt(), 3);
            QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog());
            QVERIFY(backend.catalogSaveError().isEmpty());

            QCOMPARE(backend.undoFileOperation(), QString());
            QCOMPARE(backend.fileUndo().value("kind").toString(), QString());
            QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog());
            QVERIFY2(backend.catalogSaveError().isEmpty(), qPrintable(backend.catalogSaveError()));
            f.checkScene(backend, scene);
            QVERIFY(!QTest::currentTestFailed());
            QVERIFY(!backend.undoFileOperation().isEmpty());

            // A photo whose file is in the catalog again can't be put back. Opening photos saves the
            // selection, so wait for that save, as removing waits for every earlier change to be saved.
            QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog());
            QCOMPARE(backend.removePhotos({scene.b}), QString());
            QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog());
            backend.importPhotos(FilesFixture::urls({f.b}));
            // The import is done once its photo is saved too: busy ends with the import, not its save.
            QTRY_VERIFY(backend.photos().size() == 3 && !backend.busy() && !backend.catalogSaving() &&
                        backend.canBackupCatalog());
            const QString again = backend.undoFileOperation();
            QVERIFY2(again.contains("in the catalog again"), qPrintable(again));
            QCOMPARE(backend.photos().size(), 3);
            QTRY_VERIFY(!backend.catalogSaving());
        }
        Backend backend;
        backend.openCatalog(f.catalog);
        QTRY_VERIFY(backend.sourceReady() || backend.sourceMissing());
        // The photos put back were saved in their places; the second b is a new photo at the end.
        const QStringList keys = FilesFixture::keys(backend);
        QCOMPARE(keys.size(), 3);
        QCOMPARE(keys.mid(0, 2), (QStringList{scene.a, scene.copy}));
        QVERIFY(keys[2] != scene.b);
        FilesFixture::open(backend, scene.a);
        QCOMPARE(backend.values()[Adjustments::Exposure].toInt(), 100);
        QCOMPARE(backend.historySteps().size(), 3);
        QCOMPARE(backend.snapshots().size(), 1);
        QCOMPARE(backend.keywords(), QStringList{"sea"});
        QTRY_VERIFY(!backend.catalogSaving());
    }

    // Issue #232 (review of PR #258): a remove, and its undo, wait until every earlier change is saved. A
    // save that holds a removal drops every other change to the photo, so an undo queued into the same
    // save as its removal would lose the photos put back at the next start.
    void undoesARemoveOnlyOnceItIsSaved() {
        FilesFixture f;
        FilesFixture::Scene scene;
        {
            Backend backend;
            f.prepare(backend, scene, true);
            QVERIFY(!QTest::currentTestFailed());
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
            const auto saveHeldSaves = [&] {
                *open = true;
                const bool saved = QTest::qWaitFor([&] { return !backend.catalogSaving() && backend.canBackupCatalog(); },
                                                   10000);
                *open = false;
                return saved && backend.catalogSaveError().isEmpty();
            };

            // While an edit's save runs, removing is refused and nothing goes.
            backend.adjust(Adjustments::Contrast, 10);
            backend.finishAdjustment();
            QTRY_VERIFY(backend.catalogSaving());
            QVERIFY(backend.removePhotos({scene.a, scene.b}).contains("busy"));
            QCOMPARE(FilesFixture::keys(backend), (QStringList{scene.a, scene.b, scene.copy}));
            QCOMPARE(backend.fileUndo().value("kind").toString(), QString());
            QVERIFY(saveHeldSaves());

            // Removed while nothing else waits; the undo is refused until the removal is saved.
            QCOMPARE(backend.removePhotos({scene.a, scene.b}), QString());
            QVERIFY(FilesFixture::keys(backend).isEmpty());
            QVERIFY(backend.catalogSaving());
            QVERIFY(backend.undoFileOperation().contains("busy"));
            QVERIFY(FilesFixture::keys(backend).isEmpty());
            QCOMPARE(backend.fileUndo().value("kind").toString(), QString("remove"));
            QVERIFY(saveHeldSaves());

            QCOMPARE(backend.undoFileOperation(), QString());
            QCOMPARE(FilesFixture::keys(backend), (QStringList{scene.a, scene.b, scene.copy}));
            QVERIFY(saveHeldSaves());
        }
        // After a restart, every photo is back with its edits, history, snapshots, album, and stack.
        for (const auto &id : {scene.a, scene.b, scene.copy})
            QCOMPARE(f.rows("photos", id), 1);
        Backend backend;
        backend.openCatalog(f.catalog);
        QTRY_VERIFY(backend.sourceReady() || backend.sourceMissing());
        f.checkScene(backend, scene);
        QVERIFY(!QTest::currentTestFailed());
        QCOMPARE(backend.values()[Adjustments::Contrast].toInt(), 10);
        QTRY_VERIFY(!backend.catalogSaving());
    }

    // Issue #232, acceptance 2 and decision D2: moving a photo to the trash asks first (deletePlan names
    // it), moves the original and its sidecar into the freedesktop trash, where an info file records
    // the path, and removes it from the catalog; undo puts both files back at their paths with the same
    // photo, edits, history, albums, and stack. Nothing is ever deleted.
    void movesPhotosToTheTrash() {
        FilesFixture f;
        FilesFixture::Scene scene;
        Backend backend;
        f.prepare(backend, scene, false);
        QVERIFY(!QTest::currentTestFailed());
        const auto aBefore = fileState(f.a);
        const auto sidecarBefore = fileState(f.sidecar);
        const auto bBefore = fileState(f.b);

        const auto plan = backend.deletePlan({scene.a});
        QCOMPARE(plan.value("error").toString(), QString());
        QCOMPARE(plan.value("names").toStringList(), QStringList{"a.png"});
        QCOMPARE(plan.value("sidecars").toStringList(), QStringList{"a.xmp"});
        QVERIFY(!backend.deletePlan({}).value("error").toString().isEmpty());

        QSignalSpy finished(&backend, &Backend::fileOperationFinished);
        QCOMPARE(startTrash(backend, {scene.a}), QString());
        QVERIFY(finished.wait(10000));
        QCOMPARE(finished.first().at(0).toString(), QString("delete"));
        QCOMPARE(finished.first().at(1).toString(), QString());
        QVERIFY(backend.catalogTransferError().isEmpty());
        QCOMPARE(FilesFixture::keys(backend), QStringList{scene.b});
        QVERIFY(!QFileInfo::exists(f.a) && !QFileInfo::exists(f.sidecar));
        QCOMPARE(fileState(f.b), bBefore);
        // In the trash, each with the info file the specification asks for.
        QCOMPARE(f.trash.trashedFiles(), (QStringList{"a.png", "a.xmp"}));
        QCOMPARE(f.trash.trashedPath("a.png"), f.a);
        QCOMPARE(f.trash.trashedPath("a.xmp"), f.sidecar);
        QCOMPARE(fileState(f.trash.trash() + "/files/a.png").bytes, aBefore.bytes);
        QCOMPARE(fileState(f.trash.trash() + "/files/a.xmp").bytes, sidecarBefore.bytes);
        QCOMPARE(backend.fileUndo().value("kind").toString(), QString("delete"));
        QCOMPARE(backend.fileUndo().value("count").toInt(), 1);
        QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog());
        QVERIFY(backend.catalogSaveError().isEmpty());

        // Undo: the files come back at their paths, unchanged, and the photo with everything it had.
        finished.clear();
        QCOMPARE(backend.undoFileOperation(), QString());
        QVERIFY(finished.wait(10000));
        QCOMPARE(finished.first().at(0).toString(), QString("undoDelete"));
        QCOMPARE(finished.first().at(1).toString(), QString());
        QCOMPARE(fileState(f.a), aBefore);
        QCOMPARE(fileState(f.sidecar), sidecarBefore);
        QVERIFY(f.trash.trashedFiles().isEmpty());
        QVERIFY(QDir(f.trash.trash() + "/info").entryList(QDir::Files).isEmpty());
        QTRY_VERIFY(!backend.catalogSaving());
        f.checkScene(backend, scene);
        QVERIFY(!QTest::currentTestFailed());

        // Once more without undo: after a restart the catalog no longer lists it, and the trash still
        // holds both files to restore from. Opening photos saves the selection, so wait for that save, as
        // deleting waits for every earlier change to be saved.
        QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog());
        finished.clear();
        QCOMPARE(startTrash(backend, {scene.a}), QString());
        QVERIFY(finished.wait(10000));
        QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog());
        QVERIFY(backend.catalogSaveError().isEmpty());
        // A trashed file that is gone from the trash can't be put back, and nothing changes.
        QVERIFY(QFile::rename(f.trash.trash() + "/files/a.png", f.dir.filePath("emptied.png")));
        QVERIFY(backend.undoFileOperation().contains("no longer in the trash"));
        QCOMPARE(FilesFixture::keys(backend), QStringList{scene.b});
        QVERIFY(QFile::rename(f.dir.filePath("emptied.png"), f.trash.trash() + "/files/a.png"));
    }

    // Issue #235: a photo whose move to the trash is undone has its IPTC fields back (checkScene checks
    // them), and still after a reopen.
    void undoingATrashKeepsEveryFieldThroughReopen() {
        FilesFixture f;
        FilesFixture::Scene scene;
        {
            Backend backend;
            f.prepare(backend, scene, false);
            QVERIFY(!QTest::currentTestFailed());
            QSignalSpy finished(&backend, &Backend::fileOperationFinished);
            QCOMPARE(startTrash(backend, {scene.a}), QString());
            QVERIFY(finished.wait(10000));
            QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog());
            finished.clear();
            QCOMPARE(backend.undoFileOperation(), QString());
            QVERIFY(finished.wait(10000));
            QCOMPARE(finished.first().at(1).toString(), QString());
            QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog());
            QVERIFY2(backend.catalogSaveError().isEmpty(), qPrintable(backend.catalogSaveError()));
        }
        Backend backend;
        backend.openCatalog(f.catalog);
        QTRY_VERIFY(backend.sourceReady() || backend.sourceMissing());
        f.checkScene(backend, scene);
        QVERIFY(!QTest::currentTestFailed());
        QTRY_VERIFY(!backend.catalogSaving());
    }

    void trashedPhotosLeaveTheCatalog() {
        FilesFixture f;
        FilesFixture::Scene scene;
        const auto bBefore = fileState(f.b);
        FileState aBefore, sidecarBefore;
        {
            Backend backend;
            f.prepare(backend, scene, false);
            QVERIFY(!QTest::currentTestFailed());
            aBefore = fileState(f.a);
            sidecarBefore = fileState(f.sidecar);
            QSignalSpy finished(&backend, &Backend::fileOperationFinished);
            QCOMPARE(startTrash(backend, {scene.a}), QString());
            QVERIFY(finished.wait(10000));
            QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog());
            QVERIFY(backend.catalogSaveError().isEmpty());
        }
        for (const QString table : {"photos", "photo_history", "snapshots", "photo_metadata", "album_members"})
            QVERIFY2(f.rows(table, scene.a) == 0, qPrintable(table));
        {
            Backend backend;
            backend.openCatalog(f.catalog);
            QTRY_VERIFY(backend.sourceReady());
            QCOMPARE(FilesFixture::keys(backend), QStringList{scene.b});
            QCOMPARE(backend.values()[Adjustments::Exposure].toInt(), -50);
            QCOMPARE(backend.fileUndo().value("kind").toString(), QString());
            QTRY_VERIFY(!backend.catalogSaving());
        }
        // The desktop can restore them: the trash holds them and records where they were.
        QCOMPARE(f.trash.trashedFiles(), (QStringList{"a.png", "a.xmp"}));
        for (const auto &[name, path] : {std::pair<QString, QString>{"a.png", f.a}, {"a.xmp", f.sidecar}}) {
            QCOMPARE(f.trash.trashedPath(name), path);
            QCOMPARE(photofiles::restoreFromTrash(photofiles::trashedAt(path, f.trash.trash() + "/files/" + name)), QString());
        }
        QCOMPARE(fileState(f.a), aBefore);
        QCOMPARE(fileState(f.sidecar), sidecarBefore);
        QCOMPARE(fileState(f.b), bBefore);
        QVERIFY(f.trash.trashedFiles().isEmpty());
        // Putting a file back never replaces one at its path.
        const auto trashed = photofiles::moveToTrash(f.b, nullptr);
        QVERIFY(trashed && !QFileInfo::exists(f.b));
        QVERIFY(write(f.b, "newer"));
        QVERIFY(!photofiles::restoreFromTrash(*trashed).isEmpty());
        QCOMPARE(fileState(f.b).bytes, QByteArray("newer"));
        QCOMPARE(fileState(trashed->trashPath).bytes, bBefore.bytes);
    }

    // Issue #232, acceptance 2: the sidecar a RAW+JPEG pair shares stays while the other photo of the
    // pair is still in the catalog, and goes with the last of them.
    void keepsASharedSidecarInTheTrash() {
        FilesFixture f;
        const QString png = f.folder + "/pair.png";
        const QString jpeg = f.folder + "/pair.jpg";
        const QString shared = f.folder + "/pair.xmp";
        QImage image(40, 20, QImage::Format_RGB32);
        image.fill(Qt::darkGreen);
        QVERIFY(image.save(png));
        QVERIFY(image.save(jpeg, "JPEG"));
        Backend backend;
        backend.openCatalog(f.catalog, FilesFixture::urls({png, jpeg}));
        QTRY_VERIFY(backend.photos().size() == 2 && backend.sourceReady() && !backend.busy());
        QVERIFY(write(shared, "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"/>\n"));
        const auto sharedBefore = fileState(shared);
        QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog());
        const QString pngKey = FilesFixture::key(backend, png), jpegKey = FilesFixture::key(backend, jpeg);

        // Both at once: one sidecar, moved once.
        QCOMPARE(backend.deletePlan({pngKey, jpegKey}).value("sidecars").toStringList(), QStringList{"pair.xmp"});
        QCOMPARE(backend.deletePlan({pngKey}).value("sidecars").toStringList(), QStringList());
        QSignalSpy finished(&backend, &Backend::fileOperationFinished);
        QCOMPARE(startTrash(backend, {pngKey}), QString());
        QVERIFY(finished.wait(10000));
        QCOMPARE(f.trash.trashedFiles(), QStringList{"pair.png"});
        QCOMPARE(fileState(shared), sharedBefore);
        QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog());

        QCOMPARE(backend.deletePlan({jpegKey}).value("sidecars").toStringList(), QStringList{"pair.xmp"});
        finished.clear();
        QCOMPARE(startTrash(backend, {jpegKey}), QString());
        QVERIFY(finished.wait(10000));
        QCOMPARE(f.trash.trashedFiles(), (QStringList{"pair.jpg", "pair.png", "pair.xmp"}));
        QCOMPARE(f.trash.trashedPath("pair.xmp"), shared);
        QVERIFY(!QFileInfo::exists(shared));
        QTRY_VERIFY(!backend.catalogSaving());
    }

    // Issue #232 (review of PR #258): the other half of a RAW+JPEG pair shares the sidecar even when only
    // on disk, outside the catalog. Moving the cataloged half to the trash leaves the sidecar, and
    // renaming it is refused, so it doesn't leave its sidecar behind; nothing moves.
    void keepsASidecarSharedWithAFileOutsideTheCatalog() {
        FilesFixture f;
        const QString jpeg = f.folder + "/pair.jpg";
        const QString raw = f.folder + "/pair.NEF";
        const QString shared = f.folder + "/pair.xmp";
        QImage image(40, 20, QImage::Format_RGB32);
        image.fill(Qt::darkGreen);
        QVERIFY(image.save(jpeg, "JPEG"));
        QVERIFY(write(raw, "the raw half, not in the catalog"));
        Backend backend;
        backend.openCatalog(f.catalog, FilesFixture::urls({jpeg, f.b}));
        QTRY_VERIFY(backend.photos().size() == 2 && backend.sourceReady() && !backend.busy());
        QVERIFY(write(shared, "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"/>\n"));
        const auto sharedBefore = fileState(shared), rawBefore = fileState(raw), jpegBefore = fileState(jpeg);
        QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog());
        const QString jpegKey = FilesFixture::key(backend, jpeg);
        const QStringList before = QDir(f.folder).entryList(QDir::Files);

        const QString refusal = backend.renamePhoto(jpegKey, "renamed.jpg");
        QVERIFY2(refusal.contains("“pair.jpg” shares its sidecar “pair.xmp” with “pair.NEF”") &&
                     refusal.contains("keeps its name"),
                 qPrintable(refusal));
        QVERIFY(!backend.catalogTransfer());
        QCOMPARE(QDir(f.folder).entryList(QDir::Files), before);
        QCOMPARE(FilesFixture::path(backend, jpegKey), jpeg);
        QCOMPARE(fileState(jpeg), jpegBefore);

        QCOMPARE(backend.deletePlan({jpegKey}).value("sidecars").toStringList(), QStringList());
        QSignalSpy finished(&backend, &Backend::fileOperationFinished);
        QCOMPARE(startTrash(backend, {jpegKey}), QString());
        QVERIFY(finished.wait(10000));
        QCOMPARE(finished.first().at(1).toString(), QString());
        QCOMPARE(f.trash.trashedFiles(), QStringList{"pair.jpg"});
        QCOMPARE(fileState(shared), sharedBefore);
        QCOMPARE(fileState(raw), rawBefore);
        QTRY_VERIFY(!backend.catalogSaving());
    }

    // Issue #298, finding 3: a photo in any format import takes shares its "<basename>.xmp" sidecar, in the
    // catalog or only on disk. Moving the other photo to the trash leaves the sidecar, and renaming it is
    // refused; a file that isn't a photo holds nothing back.
    void keepsASidecarAnyOtherPhotoUses_data() {
        QTest::addColumn<QString>("other");
        QTest::addColumn<QString>("plugin"); // The Qt image plugin's format, or empty for one always there.
        QTest::addColumn<bool>("cataloged");
        QTest::addColumn<bool>("shares");
        QTest::newRow("PNG on disk") << "pair.png" << "" << false << true;
        QTest::newRow("PNG in the catalog") << "pair.png" << "" << true << true;
        QTest::newRow("PNG on disk, upper case") << "pair.PNG" << "" << false << true;
        QTest::newRow("BMP on disk") << "pair.bmp" << "" << false << true;
        QTest::newRow("AVIF on disk") << "pair.avif" << "" << false << true;
        QTest::newRow("TIFF on disk") << "pair.tif" << "tif" << false << true;
        QTest::newRow("TIFF on disk, mixed case") << "pair.Tiff" << "tiff" << false << true;
        QTest::newRow("WebP on disk") << "pair.webp" << "webp" << false << true;
        QTest::newRow("RAW on disk") << "pair.NEF" << "" << false << true;
        QTest::newRow("text file") << "pair.txt" << "" << false << false;
        QTest::newRow("video") << "pair.mp4" << "" << false << false;
        QTest::newRow("no extension") << "pair" << "" << false << false;
        QTest::newRow("folder named as a photo") << "pair.png/" << "" << false << false;
        QTest::newRow("broken link named as a photo") << "pair.png -> nowhere.png" << "" << false << false;
        QTest::newRow("link that leads to itself") << "pair.png -> pair.png" << "" << false << false;
        QTest::newRow("link to a photo") << "pair.png -> b.png" << "" << false << true;
        QTest::newRow("link to a place that can't be read") << "pair.png -> locked/b.png" << "" << false << true;
        QTest::newRow("photo of a longer name") << "pair.2.png" << "" << false << false;
    }
    void keepsASidecarAnyOtherPhotoUses() {
        QFETCH(QString, other);
        QFETCH(QString, plugin);
        QFETCH(bool, cataloged);
        QFETCH(bool, shares);
        if (!plugin.isEmpty() && !QImageReader::supportedImageFormats().contains(plugin.toLatin1()))
            QSKIP("Qt's plugin for this format isn't installed, so Photo Lab can't import it.");
        const QString target = other.section(" -> ", 1);
        other = other.section(" -> ", 0, 0);
        if (target.contains("locked") && ::geteuid() == 0)
            QSKIP("Root can read any folder.");
        TrashedFixture f;
        f.prepare();
        QVERIFY(!QTest::currentTestFailed());
        const QString jpeg = f.folder + "/pair.jpg", shared = f.folder + "/pair.xmp";
        const QString path = f.folder + "/" + other;
        QImage image(40, 20, QImage::Format_RGB32);
        image.fill(Qt::darkGreen);
        QVERIFY(image.save(jpeg, "JPEG"));
        const QByteArray locked = QFile::encodeName(f.dir.filePath("locked"));
        QCOMPARE(::mkdir(locked.constData(), 0), 0);
        const auto readable = qScopeGuard([&] { ::chmod(locked.constData(), 0700); });
        if (other.endsWith('/'))
            QVERIFY(QDir().mkpath(path) && write(path + "inside.txt", "in the folder"));
        else if (!target.isEmpty())
            QVERIFY(QFile::link(target.contains("locked") ? f.dir.filePath(target) : target, path));
        else
            QVERIFY(cataloged ? image.save(path) : write(path, "beside the photo, not in the catalog"));
        const QStringList imported = cataloged ? QStringList{jpeg, path} : QStringList{jpeg};
        f.backend->importPhotos(FilesFixture::urls(imported));
        QTRY_COMPARE(f.backend->photos().size(), 3 + imported.size());
        QTRY_VERIFY(!f.backend->busy());
        QVERIFY(write(shared, "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"/>\n"));
        QVERIFY(f.settle());
        const QString key = FilesFixture::key(*f.backend, jpeg);
        const auto before = TrashedFixture::contents(f.folder);

        QCOMPARE(f.backend->deletePlan({key}).value("sidecars").toStringList(),
                 shares ? QStringList{} : QStringList{"pair.xmp"});
        QVERIFY(f.trashPhotos({key}));
        QCOMPARE(f.trash.trashedFiles(), shares ? QStringList{"pair.jpg"} : (QStringList{"pair.jpg", "pair.xmp"}));
        auto left = before;
        left.remove(jpeg);
        if (!shares)
            left.remove(shared);
        QCOMPARE(TrashedFixture::contents(f.folder), left);
        QVERIFY(f.undoTrash());
        QCOMPARE(TrashedFixture::contents(f.folder), before);

        // The rename.
        if (shares) {
            const QString refusal = f.backend->renamePhoto(key, "renamed.jpg");
            QVERIFY2(refusal.startsWith("“pair.jpg” shares its sidecar “pair.xmp” with “" + other + "”"),
                     qPrintable(refusal));
            QVERIFY(!f.backend->catalogTransfer());
            QCOMPARE(TrashedFixture::contents(f.folder), before);
            QCOMPARE(FilesFixture::path(*f.backend, key), jpeg);
        } else {
            QVERIFY(f.run([&] { return f.backend->renamePhoto(key, "renamed.jpg"); }));
            auto renamed = before;
            renamed.insert(f.folder + "/renamed.jpg", renamed.take(jpeg));
            renamed.insert(f.folder + "/renamed.xmp", renamed.take(shared));
            QCOMPARE(TrashedFixture::contents(f.folder), renamed);
        }
    }

    // Issue #298, finding 3: two photos that share a sidecar go to the trash together with it, once, and Undo
    // brings it back once. While a third one on disk uses it, it stays. A pair outside the catalog keeps it
    // whatever else goes.
    void trashesPhotosThatShareASidecarTogether() {
        TrashedFixture f;
        f.prepare();
        QVERIFY(!QTest::currentTestFailed());
        const QString jpeg = f.folder + "/pair.jpg", png = f.folder + "/pair.png", bmp = f.folder + "/pair.BMP";
        QImage image(40, 20, QImage::Format_RGB32);
        image.fill(Qt::darkGreen);
        QVERIFY(image.save(jpeg, "JPEG") && image.save(png));
        QVERIFY(write(f.folder + "/pair.xmp", "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"/>\n"));
        auto before = TrashedFixture::contents(f.folder);
        QVERIFY(f.trashPhotos({f.bKey}));
        QCOMPARE(f.trash.trashedFiles(), QStringList{"b.png"});
        QVERIFY(f.undoTrash());
        QCOMPARE(TrashedFixture::contents(f.folder), before);

        f.backend->importPhotos(FilesFixture::urls({jpeg, png}));
        QTRY_VERIFY(f.backend->photos().size() == 5 && !f.backend->busy());
        QVERIFY(f.settle());
        const QStringList keys{FilesFixture::key(*f.backend, jpeg), FilesFixture::key(*f.backend, png)};
        const QStringList both{"pair.jpg", "pair.png"};
        QCOMPARE(f.backend->deletePlan(keys).value("sidecars").toStringList(), QStringList{"pair.xmp"});
        QVERIFY(f.trashPhotos(keys));
        QCOMPARE(f.trash.trashedFiles(), both + QStringList{"pair.xmp"});
        QVERIFY(f.undoTrash());
        QCOMPARE(TrashedFixture::contents(f.folder), before);
        QVERIFY(TrashedFixture::contents(f.trashFolder).isEmpty());

        QVERIFY(write(bmp, "a third photo, not in the catalog"));
        before = TrashedFixture::contents(f.folder);
        QCOMPARE(f.backend->deletePlan(keys).value("sidecars").toStringList(), QStringList());
        QVERIFY(f.trashPhotos(keys));
        QCOMPARE(f.trash.trashedFiles(), both);
        QVERIFY(f.undoTrash());
        QCOMPARE(TrashedFixture::contents(f.folder), before);
    }

    // Issue #232 (review of PR #258): renaming one cataloged half of a pair that shares its sidecar with
    // the other is refused, whichever half, and nothing moves; a photo without a sidecar still renames.
    void refusesToRenameOneHalfOfAPairSharingASidecar() {
        FilesFixture f;
        const QString png = f.folder + "/pair.png";
        const QString jpeg = f.folder + "/pair.jpg";
        const QString shared = f.folder + "/pair.xmp";
        QImage image(40, 20, QImage::Format_RGB32);
        image.fill(Qt::darkGreen);
        QVERIFY(image.save(png));
        QVERIFY(image.save(jpeg, "JPEG"));
        Backend backend;
        backend.openCatalog(f.catalog, FilesFixture::urls({png, jpeg}));
        QTRY_VERIFY(backend.photos().size() == 2 && backend.sourceReady() && !backend.busy());
        QVERIFY(write(shared, "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"/>\n"));
        const auto sharedBefore = fileState(shared);
        QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog());
        const QString pngKey = FilesFixture::key(backend, png), jpegKey = FilesFixture::key(backend, jpeg);
        const QStringList before = QDir(f.folder).entryList(QDir::Files);

        for (const auto &[key, name, other] : {std::tuple<QString, QString, QString>{jpegKey, "x.jpg", "pair.png"},
                                               {pngKey, "x.png", "pair.jpg"}}) {
            const QString refusal = backend.renamePhoto(key, name);
            QVERIFY2(refusal.contains("shares its sidecar “pair.xmp” with “" + other + "”"), qPrintable(refusal));
        }
        QVERIFY(!backend.catalogTransfer());
        QCOMPARE(QDir(f.folder).entryList(QDir::Files), before);
        QCOMPARE(FilesFixture::path(backend, pngKey), png);
        QCOMPARE(FilesFixture::path(backend, jpegKey), jpeg);
        QCOMPARE(fileState(shared), sharedBefore);

        // Without the sidecar there is nothing to separate.
        QVERIFY(QFile::rename(shared, f.dir.filePath("away.xmp")));
        QSignalSpy finished(&backend, &Backend::fileOperationFinished);
        QCOMPARE(backend.renamePhoto(jpegKey, "x.jpg"), QString());
        QVERIFY(finished.wait(10000));
        QCOMPARE(finished.first().at(1).toString(), QString());
        QCOMPARE(FilesFixture::path(backend, jpegKey), f.folder + "/x.jpg");
        QTRY_VERIFY(!backend.catalogSaving());
    }

    // Issue #232 (review of PR #258): when the trash refuses a file partway through a move of several,
    // what already went comes back from the trash to its path with its bytes, the error says which file
    // was refused, and the catalog keeps every photo.
    void putsTrashedFilesBackWhenTheTrashRefusesOne() {
        if (::geteuid() == 0)
            QSKIP("A read-only folder doesn't stop root moving a file out of it.");
        FilesFixture f;
        FilesFixture::Scene scene;
        const QString locked = f.dir.filePath("photos/locked");
        const QString c = locked + "/c.png";
        QVERIFY(QDir().mkpath(locked));
        QImage image(40, 20, QImage::Format_RGB32);
        image.fill(Qt::red);
        QVERIFY(image.save(c));
        const auto unlock = qScopeGuard([locked] {
            QFile::setPermissions(locked, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        });
        QString cKey;
        FileState aBefore, sidecarBefore, cBefore;
        {
            Backend backend;
            f.prepare(backend, scene, false);
            QVERIFY(!QTest::currentTestFailed());
            backend.importPhotos(FilesFixture::urls({c}));
            QTRY_VERIFY(backend.photos().size() == 3 && !backend.busy());
            QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog());
            cKey = FilesFixture::key(backend, c);
            aBefore = fileState(f.a);
            sidecarBefore = fileState(f.sidecar);
            cBefore = fileState(c);
            // The trash can't take c.png from its read-only folder; a.png goes first.
            QVERIFY(QFile::setPermissions(locked, QFile::ReadOwner | QFile::ExeOwner));
            const auto plan = backend.deletePlan({scene.a, cKey});
            QCOMPARE(plan.value("names").toStringList(), (QStringList{"a.png", "c.png"}));
            QCOMPARE(plan.value("sidecars").toStringList(), QStringList{"a.xmp"});

            QSignalSpy finished(&backend, &Backend::fileOperationFinished);
            QCOMPARE(startTrash(backend, {scene.a, cKey}), QString());
            QVERIFY(finished.wait(10000));
            QCOMPARE(finished.first().at(0).toString(), QString("delete"));
            const QString error = finished.first().at(1).toString();
            QVERIFY2(error.contains("“c.png” couldn't be moved to the trash"), qPrintable(error));
            QVERIFY2(!error.contains("stays in the trash"), qPrintable(error));
            QCOMPARE(backend.catalogTransferError(), error);
            QCOMPARE(fileState(f.a), aBefore);
            QCOMPARE(fileState(f.sidecar), sidecarBefore);
            QCOMPARE(fileState(c), cBefore);
            QVERIFY2(f.trash.trashedFiles().isEmpty(), qPrintable(f.trash.trashedFiles().join(", ")));
            QVERIFY(QDir(f.trash.trash() + "/info").entryList(QDir::Files).isEmpty());
            QCOMPARE(FilesFixture::keys(backend), (QStringList{scene.a, scene.b, cKey}));
            QCOMPARE(backend.fileUndo().value("kind").toString(), QString());
            QTRY_VERIFY(!backend.catalogSaving());
        }
        for (const auto &id : {scene.a, scene.b, cKey})
            QCOMPARE(f.rows("photos", id), 1);
        Backend backend;
        backend.openCatalog(f.catalog);
        QTRY_VERIFY(backend.sourceReady() || backend.sourceMissing());
        f.checkScene(backend, scene);
        QVERIFY(!QTest::currentTestFailed());
        QTRY_VERIFY(!backend.catalogSaving());
    }

    // Issue #232 (review of PR #258): a file of the same name already in the trash stays as it is; the
    // photo goes in under another name, and undo brings back the photo's own file.
    void keepsWhatTheTrashAlreadyHolds() {
        FilesFixture f;
        FilesFixture::Scene scene;
        Backend backend;
        f.prepare(backend, scene, false);
        QVERIFY(!QTest::currentTestFailed());
        const QString files = f.trash.trash() + "/files";
        const QString info = f.trash.trash() + "/info";
        QVERIFY(QDir().mkpath(files) && QDir().mkpath(info));
        QVERIFY(write(files + "/a.png", "an earlier a.png"));
        QVERIFY(write(info + "/a.png.trashinfo",
                      "[Trash Info]\nPath=/elsewhere/a.png\nDeletionDate=2026-01-01T00:00:00\n"));
        const auto earlier = fileState(files + "/a.png");
        const auto aBefore = fileState(f.a);
        const auto sidecarBefore = fileState(f.sidecar);

        QSignalSpy finished(&backend, &Backend::fileOperationFinished);
        QCOMPARE(startTrash(backend, {scene.a}), QString());
        QVERIFY(finished.wait(10000));
        QCOMPARE(finished.first().at(1).toString(), QString());
        QVERIFY(!QFileInfo::exists(f.a));
        QCOMPARE(fileState(files + "/a.png"), earlier);
        QCOMPARE(f.trash.trashedPath("a.png"), QString("/elsewhere/a.png"));
        const QStringList trashed = f.trash.trashedFiles();
        QCOMPARE(trashed.size(), 3);
        QString ours;
        for (const auto &name : trashed)
            if (f.trash.trashedPath(name) == f.a)
                ours = name;
        QVERIFY2(!ours.isEmpty() && ours != "a.png", qPrintable(trashed.join(", ")));
        QCOMPARE(fileState(files + "/" + ours).bytes, aBefore.bytes);
        QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog());

        finished.clear();
        QCOMPARE(backend.undoFileOperation(), QString());
        QVERIFY(finished.wait(10000));
        QCOMPARE(finished.first().at(1).toString(), QString());
        QCOMPARE(fileState(f.a), aBefore);
        QCOMPARE(fileState(f.sidecar), sidecarBefore);
        QCOMPARE(f.trash.trashedFiles(), QStringList{"a.png"});
        QCOMPARE(fileState(files + "/a.png"), earlier);
        QCOMPARE(QDir(info).entryList(QDir::Files), QStringList{"a.png.trashinfo"});
        QTRY_VERIFY(!backend.catalogSaving());
        f.checkScene(backend, scene);
        QVERIFY(!QTest::currentTestFailed());
    }

    // Issue #298, U1 to U3, U7, and V3: undo puts back only the very files the trash was given. With one of
    // them gone, or another file in its place, it refuses and changes nothing; the next undo puts back the
    // rest, and the one after it the removal before.
    void undoRefusesAnotherFileInTheTrash_data() {
        QTest::addColumn<QString>("swapped");
        QTest::addColumn<QString>("how");
        QTest::addColumn<QStringList>("rest");
        const QStringList a{"a.png", "a.xmp"}, c{"c.png"};
        QTest::newRow("the photo, by another trashed file") << "a.png" << "trashed" << c;
        QTest::newRow("only the sidecar, by another trashed file") << "a.xmp" << "trashed" << QStringList{"a.png", "c.png"};
        QTest::newRow("one photo of several, by another trashed file") << "c.png" << "trashed" << a;
        QTest::newRow("a file with the same size and time") << "c.png" << "lookalike" << a;
        QTest::newRow("a copy of the same file") << "a.png" << "copied" << c;
        QTest::newRow("a photo is gone") << "c.png" << "emptied" << a;
        QTest::newRow("a photo with a sidecar is gone") << "a.png" << "emptied" << c;
        QTest::newRow("only a sidecar is gone") << "a.xmp" << "emptied" << QStringList{"a.png", "c.png"};
    }
    void undoRefusesAnotherFileInTheTrash() {
        QFETCH(QString, swapped);
        QFETCH(QString, how);
        QFETCH(QStringList, rest);
        TrashedFixture f;
        f.prepare();
        QVERIFY(!QTest::currentTestFailed());
        FilesFixture::open(*f.backend, f.aKey);
        f.backend->adjust(Adjustments::Exposure, 100);
        f.backend->finishAdjustment();
        QVERIFY(f.settle());
        // An earlier removal, of b, then a, with its sidecar, and c go to the trash.
        QCOMPARE(f.backend->removePhotos({f.bKey}), QString());
        QVERIFY(f.settle());
        QVERIFY(f.trashPhotos({f.aKey, f.cKey}));
        QCOMPARE(TrashedFixture::names(f.files()), (QStringList{"a.png", "a.xmp", "c.png"}));

        const QString slot = f.files() + "/" + swapped, info = f.info() + "/" + swapped + ".trashinfo";
        const QString other = f.dir.filePath("elsewhere/") + swapped;
        const auto before = fileState(slot);
        struct stat status {};
        QVERIFY(::stat(QFile::encodeName(slot).constData(), &status) == 0);
        QVERIFY(QDir().mkpath(QFileInfo(other).absolutePath()));
        if (how == "trashed" || how == "emptied") {
            // The file goes from the trash for good, and, in the first case, another folder's takes its name.
            QVERIFY(QFile::remove(slot) && QFile::remove(info));
            if (how == "trashed") {
                QVERIFY(write(other, "another folder's file"));
                const auto theirs = photofiles::moveToTrash(other, nullptr);
                QVERIFY(theirs);
                QCOMPARE(theirs->trashPath, slot);
            }
        } else {
            QVERIFY(write(other, how == "copied" ? before.bytes : QByteArray(before.bytes.size(), 'x')));
            const timespec times[]{status.st_atim, status.st_mtim};
            QVERIFY(::utimensat(AT_FDCWD, QFile::encodeName(other).constData(), times, 0) == 0);
            QCOMPARE(::rename(QFile::encodeName(other).constData(), QFile::encodeName(slot).constData()), 0);
            QCOMPARE(fileState(slot).mtimeNs, before.mtimeNs);
        }

        const auto trashBefore = TrashedFixture::contents(f.trashFolder);
        const auto photosBefore = TrashedFixture::contents(f.folder);
        QSignalSpy finished(f.backend.get(), &Backend::fileOperationFinished);
        const QString refusal = f.backend->undoFileOperation();
        if (refusal.isEmpty())
            QVERIFY(finished.wait(10000));
        QCOMPARE(TrashedFixture::contents(f.trashFolder), trashBefore);
        QCOMPARE(TrashedFixture::contents(f.folder), photosBefore);
        QVERIFY(FilesFixture::keys(*f.backend).isEmpty());
        QVERIFY2(refusal.contains("“" + swapped + "”") && refusal.contains("Undo again"), qPrintable(refusal));

        // The rest comes back, and what the trash holds of the others stays.
        QCOMPARE(f.backend->fileUndo().value("kind").toString(), QString("delete"));
        QVERIFY(f.undoTrash());
        auto photosAfter = photosBefore, trashAfter = trashBefore;
        for (const auto &name : rest) {
            photosAfter.insert(f.folder + "/" + name, trashAfter.take(f.files() + "/" + name));
            trashAfter.remove(f.info() + "/" + name + ".trashinfo");
        }
        QCOMPARE(TrashedFixture::contents(f.folder), photosAfter);
        QCOMPARE(TrashedFixture::contents(f.trashFolder), trashAfter);
        QStringList back;
        for (const auto &[name, key] : {std::pair<QString, QString>{"a.png", f.aKey}, {"c.png", f.cKey}})
            if (rest.contains(name))
                back.append(key);
        QCOMPARE(FilesFixture::keys(*f.backend), back);
        if (back.contains(f.aKey)) {
            FilesFixture::open(*f.backend, f.aKey);
            QCOMPARE(f.backend->values()[Adjustments::Exposure].toInt(), 100);
            QVERIFY(f.settle());
        }

        // The removal before it is next, and still comes back.
        QCOMPARE(f.backend->fileUndo().value("kind").toString(), QString("remove"));
        QCOMPARE(f.backend->undoFileOperation(), QString());
        QVERIFY(FilesFixture::keys(*f.backend).contains(f.bKey));
        QCOMPARE(f.backend->fileUndo().value("kind").toString(), QString());
        QVERIFY(f.settle());
    }

    // Issue #298: a status that lacks a field its identity needs can't tell which file it is.
    void trashIdentityNeedsItsFields_data() {
        QTest::addColumn<quint32>("filesystem");
        QTest::addColumn<bool>("created");
        QTest::addColumn<quint32>("missing");
        QTest::addColumn<bool>("known");
        const quint32 ext4 = 0xef53, exfat = 0x2011bab0;
        QTest::newRow("all fields") << ext4 << true << 0u << true;
        QTest::newRow("no type") << ext4 << true << quint32(STATX_TYPE) << false;
        QTest::newRow("no inode number") << ext4 << true << quint32(STATX_INO) << false;
        QTest::newRow("no size or time, which don't count") << ext4 << true << quint32(STATX_SIZE | STATX_MTIME) << true;
        QTest::newRow("no creation time") << ext4 << false << 0u << true;
        QTest::newRow("no creation time or inode number") << ext4 << false << quint32(STATX_INO) << false;
        QTest::newRow("no creation time or size") << ext4 << false << quint32(STATX_SIZE) << false;
        QTest::newRow("no creation or modification time") << ext4 << false << quint32(STATX_MTIME) << false;
        QTest::newRow("exFAT, no inode number, which doesn't count") << exfat << true << quint32(STATX_INO) << true;
        QTest::newRow("exFAT, no size") << exfat << true << quint32(STATX_SIZE) << false;
        QTest::newRow("exFAT, no modification time") << exfat << true << quint32(STATX_MTIME) << false;
    }
    void trashIdentityNeedsItsFields() {
        QFETCH(quint32, filesystem);
        QFETCH(bool, created);
        QFETCH(quint32, missing);
        QFETCH(bool, known);
        struct statx status {};
        status.stx_mask = (STATX_BASIC_STATS | (created ? STATX_BTIME : 0u)) & ~missing;
        // A field that is left out reads as zero.
        status.stx_mode = missing & STATX_TYPE ? 0 : S_IFREG;
        status.stx_ino = missing & STATX_INO ? 0 : 12;
        status.stx_size = missing & STATX_SIZE ? 0 : 345;
        status.stx_mtime.tv_sec = missing & STATX_MTIME ? 0 : 678;
        status.stx_btime.tv_sec = created ? 90 : 0;
        const auto identity = photofiles::identityOf(status, filesystem);
        QCOMPARE(identity.has_value(), known);
        if (known)
            QVERIFY(!identity->isEmpty());
        // A folder is known not to be the file, unless its type is left out.
        status.stx_mode = S_IFDIR;
        const auto folder = photofiles::identityOf(status, filesystem);
        QCOMPARE(folder.has_value(), !(missing & STATX_TYPE));
        QVERIFY(!folder || folder->isEmpty());
    }

    // Issue #298, V1, V2, and V4: a file edited in the trash is still the user's own and comes back, and so does
    // one whose .trashinfo can't be read or is another's, which then stays. A trash that can't be read, or a
    // file that wasn't known when it went, is refused with the record whole, for another try.
    void undoKeepsWhatItCantTell_data() {
        QTest::addColumn<QString>("how");
        QTest::addColumn<bool>("refused");
        QTest::newRow("another modification time") << "touched" << false;
        QTest::newRow("edited in place") << "edited" << false;
        QTest::newRow("another file's .trashinfo") << "record" << false;
        QTest::newRow("no permission for the .trashinfo") << "info" << false;
        QTest::newRow("no permission for the .trashinfo folder") << "infoFolder" << false;
        QTest::newRow("no permission for the trash folder") << "folder" << true;
        QTest::newRow("no permission for the whole trash") << "trash" << true;
        QTest::newRow("a missing trash folder") << "missing" << true;
        QTest::newRow("unknown when it went") << "unknown" << true;
        QTest::newRow("known by other details when it went") << "details" << true;
    }
    void undoKeepsWhatItCantTell() {
        QFETCH(QString, how);
        QFETCH(bool, refused);
        const bool permission = QStringList{"info", "infoFolder", "folder", "trash"}.contains(how);
        if (permission && ::geteuid() == 0)
            QSKIP("Root reads files without permission.");
        TrashedFixture f;
        f.prepare();
        QVERIFY(!QTest::currentTestFailed());
        QVERIFY(f.trashPhotos({f.aKey, f.cKey}));
        const QString slot = f.files() + "/c.png", info = f.info() + "/c.png.trashinfo", away = f.dir.filePath("away");
        const auto trashBefore = TrashedFixture::contents(f.trashFolder);

        if (how == "unknown" || how == "details") {
            auto file = photofiles::trashedAt(f.c, slot);
            if (how == "unknown")
                file.identity.clear();
            else
                // As if the filesystem had told neither a creation time nor a lasting inode number.
                file.identity.replace(0, 1, "0");
            bool gone = true;
            QVERIFY(!photofiles::trashedFileError(file, &gone).isEmpty());
            QVERIFY(!gone);
            QVERIFY(!photofiles::restoreFromTrash(file).isEmpty());
            QCOMPARE(TrashedFixture::contents(f.trashFolder), trashBefore);
            QVERIFY(!QFileInfo::exists(f.c));
            return;
        }
        const QString locked = how == "info" ? info : how == "infoFolder" ? f.info() : how == "folder" ? f.files()
                                                                                                        : f.trashFolder;
        const auto unlock = qScopeGuard([&] {
            if (permission)
                ::chmod(QFile::encodeName(locked).constData(), 0700);
        });
        if (permission)
            QCOMPARE(::chmod(QFile::encodeName(locked).constData(), 0), 0);
        else if (how == "touched") {
            const timespec times[]{{1000000000, 0}, {1000000000, 0}};
            QVERIFY(::utimensat(AT_FDCWD, QFile::encodeName(slot).constData(), times, 0) == 0);
        } else if (how == "edited") {
            QVERIFY(write(slot, "edited in the trash"));
        } else if (how == "record") {
            QVERIFY(write(info, "[Trash Info]\nPath=/elsewhere/c.png\nDeletionDate=2026-01-01T00:00:00\n"));
        } else if (how == "missing") {
            QVERIFY(QDir().rename(f.trashFolder, away));
        }

        if (refused) {
            for (int attempt = 0; attempt < 2; ++attempt) {
                const QString refusal = f.backend->undoFileOperation();
                QVERIFY2(refusal.contains("can't be read now"), qPrintable(refusal));
                QCOMPARE(f.backend->fileUndo().value("count").toInt(), 2);
                QCOMPARE(FilesFixture::keys(*f.backend), QStringList{f.bKey});
                QVERIFY(!QFileInfo::exists(f.a) && !QFileInfo::exists(f.c));
            }
            if (permission)
                QCOMPARE(::chmod(QFile::encodeName(locked).constData(), 0700), 0);
            else
                QVERIFY(QDir().rename(away, f.trashFolder));
            QCOMPARE(TrashedFixture::contents(f.trashFolder), trashBefore);
        }
        QVERIFY(f.undoTrash());
        QCOMPARE(FilesFixture::keys(*f.backend), (QStringList{f.aKey, f.bKey, f.cKey}));
        QVERIFY(QFileInfo::exists(f.a) && QFileInfo::exists(f.sidecar) && QFileInfo::exists(f.c));
        if (how == "edited")
            QCOMPARE(fileState(f.c).bytes, QByteArray("edited in the trash"));
        else
            QCOMPARE(fileState(f.c).bytes, trashBefore.value(slot));
        QVERIFY(TrashedFixture::names(f.files()).isEmpty());
        if (permission)
            QCOMPARE(::chmod(QFile::encodeName(locked).constData(), 0700), 0);
        // Only a .trashinfo known to be the file's own goes.
        QCOMPARE(TrashedFixture::names(f.info()),
                 how == "infoFolder" ? (QStringList{"a.png.trashinfo", "a.xmp.trashinfo", "c.png.trashinfo"})
                 : how == "info" || how == "record" ? QStringList{"c.png.trashinfo"} : QStringList{});
    }

    // Issue #298, finding 2: confirming moves exactly the files that were shown. When a photo or its sidecar
    // changed since, nothing moves, and the answer is the new plan, which moves what it names once confirmed.
    void trashMovesOnlyWhatWasConfirmed_data() {
        QTest::addColumn<QString>("how");
        QTest::addColumn<QString>("problem"); // Part of the new plan's error, or empty when it can be confirmed.
        QTest::addColumn<QStringList>("moved"); // What the new plan moves.
        const QStringList a{"a.png", "a.xmp"}, b{"b.png"};
        QTest::newRow("photo replaced and sidecar added") << "reproduction" << "" << QStringList{"b.png", "b.xmp"};
        QTest::newRow("photo replaced") << "photo" << "" << b;
        QTest::newRow("photo replaced, same size and time") << "sameLook" << "" << b;
        QTest::newRow("photo rewritten in place") << "rewritten" << "" << b;
        QTest::newRow("sidecar replaced") << "sidecar" << "" << a;
        QTest::newRow("sidecar rewritten in place") << "sidecarRewritten" << "" << a;
        QTest::newRow("sidecar added") << "sidecarAdded" << "" << QStringList{"b.png", "b.xmp"};
        QTest::newRow("sidecar removed") << "sidecarRemoved" << "" << QStringList{"a.png"};
        QTest::newRow("sidecar now shared") << "shared" << "" << QStringList{"a.png"};
        QTest::newRow("sidecar no longer shared") << "unshared" << "" << a;
        // Issue #298, finding 3: with a photo of any format, here a BMP.
        QTest::newRow("sidecar now shared, BMP") << "shared bmp" << "" << QStringList{"a.png"};
        QTest::newRow("sidecar no longer shared, BMP") << "unshared bmp" << "" << a;
        QTest::newRow("one of several") << "several" << "" << QStringList{"a.png", "a.xmp", "b.png", "c.png"};
        QTest::newRow("photo left the catalog") << "removed" << "" << a;
        QTest::newRow("photo gone") << "gone" << "isn't at its saved location" << QStringList{};
        QTest::newRow("photo with a virtual copy") << "copy" << "still has virtual copies (1)" << QStringList{};
        QTest::newRow("folder that can't be read") << "unreadable" << "can't read the status of “b.png”" << QStringList{};
    }
    void trashMovesOnlyWhatWasConfirmed() {
        QFETCH(QString, how);
        QFETCH(QString, problem);
        QFETCH(QStringList, moved);
        if (how == "unreadable" && ::geteuid() == 0)
            QSKIP("Root can read any folder.");
        TrashedFixture f;
        f.prepare();
        QVERIFY(!QTest::currentTestFailed());
        const bool bmp = how.endsWith(" bmp");
        if (bmp)
            how.chop(4);
        const QString other = f.folder + (bmp ? "/a.bmp" : "/a.NEF");
        const QString bSidecar = f.folder + "/b.xmp", aside = f.dir.filePath("aside");
        if (how == "unshared")
            QVERIFY(write(other, "the other photo, not in the catalog"));
        const QStringList keys = how == "several"   ? QStringList{f.aKey, f.bKey, f.cKey}
                                 : how == "removed" ? QStringList{f.aKey, f.cKey}
                                 : moved.contains("a.png") ? QStringList{f.aKey} : QStringList{f.bKey};
        const QVariantMap plan = f.backend->deletePlan(keys);
        QCOMPARE(plan.value("error").toString(), QString());
        QCOMPARE(plan.value("sidecars").toStringList().contains("a.xmp"), keys.contains(f.aKey) && how != "unshared");

        // Another file in place of path, as an app that saves through a new file leaves it.
        const auto replace = [&](const QString &path, const QByteArray &contents) {
            return write(path + ".new", contents) && ::rename(QFile::encodeName(path + ".new").constData(),
                                                              QFile::encodeName(path).constData()) == 0;
        };
        const auto rewrite = [&](const QString &path) {
            QByteArray contents = fileState(path).bytes;
            contents.back() = char(contents.back() ^ 1);
            // The time is set, so that it differs even when the clock hasn't moved on.
            const QDateTime later = QFileInfo(path).lastModified().addSecs(2);
            QFile file(path);
            return file.open(QIODevice::ReadWrite) && file.write(contents) == contents.size() && file.flush() &&
                   file.setFileTime(later, QFileDevice::FileModificationTime);
        };
        if (how == "reproduction")
            QVERIFY(replace(f.b, "another photo") && write(bSidecar, "another sidecar"));
        else if (how == "photo" || how == "several")
            QVERIFY(replace(f.b, "another photo"));
        else if (how == "sameLook") {
            struct stat before {};
            QCOMPARE(::stat(QFile::encodeName(f.b).constData(), &before), 0);
            QVERIFY(replace(f.b, QByteArray(before.st_size, 'x')));
            const timespec times[]{before.st_atim, before.st_mtim};
            QCOMPARE(::utimensat(AT_FDCWD, QFile::encodeName(f.b).constData(), times, 0), 0);
        } else if (how == "rewritten")
            QVERIFY(rewrite(f.b));
        else if (how == "sidecar")
            QVERIFY(replace(f.sidecar, "another sidecar"));
        else if (how == "sidecarRewritten")
            QVERIFY(rewrite(f.sidecar));
        else if (how == "sidecarAdded")
            QVERIFY(write(bSidecar, "another sidecar"));
        else if (how == "sidecarRemoved")
            QVERIFY(QFile::rename(f.sidecar, aside));
        else if (how == "shared")
            QVERIFY(write(other, "the other photo, not in the catalog"));
        else if (how == "unshared")
            QVERIFY(QFile::rename(other, aside));
        else if (how == "removed")
            QCOMPARE(f.backend->removePhotos({f.cKey}), QString());
        else if (how == "gone")
            QVERIFY(QFile::rename(f.b, aside));
        else if (how == "copy")
            QCOMPARE(f.backend->createVirtualCopies({f.bKey}), 1);
        else
            QCOMPARE(::chmod(QFile::encodeName(f.folder).constData(), 0600), 0);
        const auto readable = qScopeGuard([&] { ::chmod(QFile::encodeName(f.folder).constData(), 0700); });
        QVERIFY(f.settle());

        const auto before = TrashedFixture::contents(f.folder);
        const auto photos = FilesFixture::keys(*f.backend);
        const auto undo = f.backend->fileUndo();
        QSignalSpy finished(f.backend.get(), &Backend::fileOperationFinished);
        const QVariantMap next = f.backend->deletePhotos(plan);
        QVERIFY(!f.backend->catalogTransfer());
        QVERIFY(!next.isEmpty());
        QVERIFY(finished.isEmpty() && !f.backend->catalogSaving());
        QCOMPARE(TrashedFixture::contents(f.folder), before);
        QVERIFY(TrashedFixture::contents(f.trashFolder).isEmpty());
        QCOMPARE(FilesFixture::keys(*f.backend), photos);
        QCOMPARE(f.backend->fileUndo(), undo);
        const QString error = next.value("error").toString();
        if (!problem.isEmpty()) {
            QVERIFY2(error.contains(problem), qPrintable(error));
            return;
        }
        QCOMPARE(error, QString());
        QVERIFY2(next.value("notice").toString().contains("files changed"), qPrintable(next.value("notice").toString()));
        QStringList named = next.value("names").toStringList() + next.value("sidecars").toStringList();
        named.sort();
        QCOMPARE(named, moved);

        // Confirmed again, exactly those move, and Undo brings them back.
        QCOMPARE(f.backend->deletePhotos(next), QVariantMap());
        QVERIFY(finished.wait(10000));
        QCOMPARE(finished.first().at(1).toString(), QString());
        QCOMPARE(f.trash.trashedFiles(), moved);
        QVERIFY(f.settle());
        QVERIFY(f.undoTrash());
        QCOMPARE(TrashedFixture::contents(f.folder), before);
        QCOMPARE(FilesFixture::keys(*f.backend), photos);
    }

    // Issue #298, finding 2: each file is checked again right before it moves. One that changed after the
    // confirmation stays, and those that had moved come back.
    void trashChecksEachFileBeforeItMoves_data() {
        QTest::addColumn<QString>("how");
        QTest::newRow("a later photo replaced") << "photo";
        QTest::newRow("a later photo rewritten") << "rewritten";
        QTest::newRow("the sidecar replaced") << "sidecar";
        QTest::newRow("the sidecar shared") << "shared";
        QTest::newRow("the sidecar shared, BMP") << "shared bmp";
        QTest::newRow("a later photo gone") << "gone";
    }
    void trashChecksEachFileBeforeItMoves() {
        QFETCH(QString, how);
        const QString other = how.endsWith(" bmp") ? "a.bmp" : "a.NEF";
        TrashedFixture f;
        f.prepare();
        QVERIFY(!QTest::currentTestFailed());
        const auto photos = FilesFixture::keys(*f.backend);
        // Every pool thread is taken, so the confirmed plan is checked but nothing moves yet.
        auto *pool = QThreadPool::globalInstance();
        QSemaphore held, release;
        const int threads = pool->maxThreadCount();
        QTRY_COMPARE(pool->activeThreadCount(), 0);
        for (int i = 0; i < threads; ++i)
            pool->start([&] {
                held.release();
                release.acquire();
            });
        const auto free = qScopeGuard([&] {
            release.release(threads);
            pool->waitForDone();
        });
        QVERIFY(held.tryAcquire(threads, 10000));
        QSignalSpy finished(f.backend.get(), &Backend::fileOperationFinished);
        QCOMPARE(startTrash(*f.backend, {f.aKey, f.cKey}), QString());
        if (how == "photo")
            QVERIFY(QFile::remove(f.c) && write(f.c, "another photo"));
        else if (how == "rewritten")
            QVERIFY(write(f.c, "another photo"));
        else if (how == "sidecar")
            QVERIFY(QFile::remove(f.sidecar) && write(f.sidecar, "another sidecar"));
        else if (how.startsWith("shared"))
            QVERIFY(write(f.folder + "/" + other, "the other photo, not in the catalog"));
        else
            QVERIFY(QFile::remove(f.c));
        const auto before = TrashedFixture::contents(f.folder);
        release.release(threads);
        QVERIFY(finished.wait(10000));
        release.acquire(release.available());
        const QString error = finished.first().at(1).toString();
        QCOMPARE(TrashedFixture::contents(f.folder), before);
        QVERIFY(TrashedFixture::contents(f.trashFolder).isEmpty());
        QCOMPARE(FilesFixture::keys(*f.backend), photos);
        QCOMPARE(f.backend->fileUndo().value("kind").toString(), QString());
        QVERIFY2(error.startsWith(how.startsWith("shared")
                                      ? QString("“%1” is now beside the sidecar “a.xmp” and uses it").arg(other)
                                      : QString("“%1” changed after you confirmed").arg(how == "sidecar" ? "a.xmp" : "c.png")),
                 qPrintable(error));
        QVERIFY2(!error.contains("stays in the trash"), qPrintable(error));
        QVERIFY(f.settle());
        // A new confirmation moves what is there now.
        if (how != "gone")
            QVERIFY(f.trashPhotos({f.aKey, f.cKey}));
    }

    // Issue #298 (review of PR #326): while the folder can't be read to its end, nobody can tell whether another
    // photo there uses the sidecar. Then nothing moves, or what moved comes back, and a rename is refused.
    void trashNeedsToSeeTheWholeFolder_data() {
        QTest::addColumn<QString>("when");
        QTest::addColumn<bool>("partway");
        for (const bool partway : {false, true})
            for (const char *when : {"before the dialog", "before confirming", "before the sidecar moves", "rename"})
                QTest::addRow("%s, %s", when, partway ? "an error partway" : "no permission") << QString(when) << partway;
    }
    void trashNeedsToSeeTheWholeFolder() {
        QFETCH(QString, when);
        QFETCH(bool, partway);
        if (!partway && ::geteuid() == 0)
            QSKIP("Root can read any folder.");
        TrashedFixture f;
        f.prepare(true);
        QVERIFY(!QTest::currentTestFailed());
        const QStringList keys{FilesFixture::key(*f.backend, f.folder + "/pair.jpg"),
                               FilesFixture::key(*f.backend, f.folder + "/pair.dng")};
        const auto photos = FilesFixture::keys(*f.backend);
        const QVariantMap plan = f.backend->deletePlan(keys);
        QCOMPARE(plan.value("sidecars").toStringList(), QStringList{"pair.xmp"});
        auto before = TrashedFixture::contents(f.folder);

        folder_listing::Scope listing(f.folder);
        const auto readable = qScopeGuard([&] { ::chmod(QFile::encodeName(f.folder).constData(), 0700); });
        bool written = true;
        const auto addAndHide = [&] {
            // The other raw file is there, but can't be seen.
            written = when == "rename" || write(f.folder + "/pair.NEF", "another raw file, not in the catalog");
            if (partway) {
                folder_listing::unseen = "pair.NEF";
                folder_listing::entriesBeforeError = 3;
            } else
                written = written && ::chmod(QFile::encodeName(f.folder).constData(), 0300) == 0;
        };
        if (when != "rename")
            before.insert(f.folder + "/pair.NEF", "another raw file, not in the catalog");
        QSignalSpy finished(f.backend.get(), &Backend::fileOperationFinished);
        QString error;
        if (when == "before the sidecar moves") {
            folder_listing::beforeWorkerLists = [&] {
                if (!QFileInfo::exists(f.folder + "/pair.jpg"))
                    addAndHide();
            };
            QCOMPARE(f.backend->deletePhotos(plan), QVariantMap());
            QVERIFY(finished.wait(10000));
            error = finished.first().at(1).toString();
            QVERIFY2(!error.contains("stays in the trash"), qPrintable(error));
        } else {
            addAndHide();
            error = when == "rename" ? f.backend->renamePhoto(f.aKey, "z.png")
                                     : (when == "before the dialog" ? f.backend->deletePlan(keys)
                                                                    : f.backend->deletePhotos(plan)).value("error").toString();
            QVERIFY(!f.backend->catalogTransfer());
        }
        QVERIFY(written);
        // The listing got to its error, after the entries before it.
        QVERIFY(!partway || (folder_listing::failing && folder_listing::entriesLeft < 0));
        const QString sidecar = when == "rename" ? "a.xmp" : "pair.xmp";
        QVERIFY2(error.startsWith("Photo Lab can't read all of the folder “" + f.folder + "” now") &&
                     error.contains("uses the sidecar “" + sidecar + "”"), qPrintable(error));
        QCOMPARE(::chmod(QFile::encodeName(f.folder).constData(), 0700), 0);
        folder_listing::Scope::reset();
        QCOMPARE(TrashedFixture::contents(f.folder), before);
        QVERIFY(TrashedFixture::contents(f.trashFolder).isEmpty());
        QCOMPARE(FilesFixture::keys(*f.backend), photos);
        QVERIFY(f.settle());

        // Once it can be read, the sidecar stays for the raw file.
        if (when != "rename")
            QCOMPARE(f.backend->deletePlan(keys).value("sidecars").toStringList(), QStringList());
    }

    // Issue #298 (review of PR #326): a file that takes the place of a photo that already went to the trash keeps its
    // sidecar and is never replaced. The move stops, and what can go back does. The photo that can't leaves the
    // catalog, so its edits don't apply to the new file, and Undo brings it back once its name is free.
    void trashStopsForANewFileInAPhotosPlace_data() {
        QTest::addColumn<bool>("sidecarToo");
        QTest::newRow("the photo's place") << false;
        QTest::newRow("the photo's and its sidecar's places") << true;
    }
    void trashStopsForANewFileInAPhotosPlace() {
        QFETCH(bool, sidecarToo);
        TrashedFixture f;
        f.prepare(true);
        QVERIFY(!QTest::currentTestFailed());
        const QString jpeg = f.folder + "/pair.jpg", raw = f.folder + "/pair.dng";
        const QString jpegKey = FilesFixture::key(*f.backend, jpeg), rawKey = FilesFixture::key(*f.backend, raw);
        // The photo whose place is taken, with an edit.
        const QString taken = sidecarToo ? f.a : jpeg, takenKey = sidecarToo ? f.aKey : jpegKey;
        FilesFixture::open(*f.backend, takenKey);
        f.backend->adjust(Adjustments::Exposure, 100);
        f.backend->finishAdjustment();
        QVERIFY(f.settle());
        const auto photos = FilesFixture::keys(*f.backend);
        const auto before = TrashedFixture::contents(f.folder);

        QImage image(40, 20, QImage::Format_RGB32);
        image.fill(Qt::magenta);
        const QString newPhoto = f.dir.filePath("new.jpg");
        QVERIFY(image.save(newPhoto, "JPEG"));
        const QByteArray newBytes = fileState(newPhoto).bytes;
        auto after = before;
        after[taken] = newBytes;
        if (sidecarToo) {
            after[f.sidecar] = "another sidecar";
            after[f.folder + "/pair.NEF"] = "another raw file";
        }
        bool written = false;
        folder_listing::Scope listing(f.folder);
        folder_listing::beforeWorkerLists = [&] {
            // Right before the last sidecar's folder is listed, everything else has gone to the trash.
            if (written || QFileInfo::exists(jpeg) || (sidecarToo && QFileInfo::exists(f.sidecar)))
                return;
            written = write(taken, newBytes) &&
                      (!sidecarToo || (write(f.sidecar, "another sidecar") &&
                                       write(f.folder + "/pair.NEF", "another raw file")));
        };
        QSignalSpy finished(f.backend.get(), &Backend::fileOperationFinished);
        QCOMPARE(startTrash(*f.backend, sidecarToo ? QStringList{f.aKey, rawKey, jpegKey} : QStringList{rawKey, jpegKey}),
                 QString());
        QVERIFY(finished.wait(10000));
        QVERIFY(written);
        QCOMPARE(TrashedFixture::contents(f.folder), after);
        const QString name = QFileInfo(taken).fileName(), error = finished.first().at(1).toString();
        QCOMPARE(f.trash.trashedFiles(), sidecarToo ? (QStringList{"a.png", "a.xmp"}) : QStringList{name});
        QVERIFY2(error.startsWith(QString("“%1” is now beside the sidecar “pair.xmp” and uses it")
                                      .arg(sidecarToo ? "pair.NEF" : "pair.jpg")), qPrintable(error));
        for (const auto &stays : f.trash.trashedFiles())
            QVERIFY2(error.contains("“" + stays + "” stays in the trash at “" + f.files() + "/" + stays + "”"),
                     qPrintable(error));
        QCOMPARE(error.count("left the catalog"), 1);
        QVERIFY2(error.contains("“" + name + "” left the catalog"), qPrintable(error));
        QVERIFY(f.settle());
        QCOMPARE(f.backend->catalogTransferError(), error);
        auto stayed = photos;
        stayed.removeOne(takenKey);
        QCOMPARE(FilesFixture::keys(*f.backend), stayed);

        // Undo replaces nothing.
        QCOMPARE(f.backend->fileUndo().value("kind").toString(), QString("delete"));
        QCOMPARE(f.backend->undoFileOperation(), "Another file now has the name “" + name + "”, so it can't be put back.");
        QCOMPARE(TrashedFixture::contents(f.folder), after);

        // With its name free, the photo comes back with its edit.
        const QString aside = f.dir.filePath("aside");
        QVERIFY(QDir().mkpath(aside) && QFile::rename(taken, aside + "/" + name));
        if (sidecarToo)
            QVERIFY(QFile::rename(f.sidecar, aside + "/a.xmp"));
        QVERIFY(f.undoTrash());
        for (const auto &path : {taken, f.sidecar, raw})
            QCOMPARE(fileState(path).bytes, before[path]);
        QCOMPARE(FilesFixture::keys(*f.backend), photos);
        FilesFixture::open(*f.backend, takenKey);
        QCOMPARE(f.backend->values()[Adjustments::Exposure].toInt(), 100);
        QVERIFY(f.settle());
    }

    // Issue #298 (second review of PR #326): a file that takes a name right after its file went to the trash isn't
    // the original left in place. The move stops, and the file that just went is treated like those before it.
    void trashSeesAPlaceTakenRightAfterTheMove_data() {
        QTest::addColumn<QString>("how");
        QTest::addColumn<bool>("first");
        QTest::newRow("the first photo") << "taken" << true;
        QTest::newRow("a later photo") << "taken" << false;
        QTest::newRow("the sidecar") << "sidecar" << false;
        QTest::newRow("no trash path") << "no path" << false;
        QTest::newRow("no trash path, and taken") << "no path, taken" << false;
        QTest::newRow("the original stayed") << "stayed" << false;
    }
    void trashSeesAPlaceTakenRightAfterTheMove() {
        QFETCH(QString, how);
        QFETCH(bool, first);
        TrashedFixture f;
        f.prepare();
        QVERIFY(!QTest::currentTestFailed());
        FilesFixture::open(*f.backend, f.aKey);
        f.backend->adjust(Adjustments::Exposure, 100);
        f.backend->finishAdjustment();
        QVERIFY(f.settle());
        const auto photos = FilesFixture::keys(*f.backend);
        const auto before = TrashedFixture::contents(f.folder);
        const bool taken = how.endsWith("taken");
        const QString file = how == "sidecar" ? f.sidecar : f.a, name = QFileInfo(file).fileName();
        const QString trashed = f.files() + "/" + name;

        int moves = 0;
        bool acted = false;
        trash_move::afterMove = [&](const QString &path, QString *trashPath) {
            ++moves;
            if (path != file)
                return;
            acted = how == "stayed" ? QFile::rename(*trashPath, path) && QFile::copy(path, *trashPath)
                                    : how == "no path" || write(path, "another file");
            if (how.startsWith("no path"))
                trashPath->clear();
        };
        const auto unhook = qScopeGuard([] { trash_move::afterMove = {}; });
        QSignalSpy finished(f.backend.get(), &Backend::fileOperationFinished);
        QCOMPARE(startTrash(*f.backend, first ? QStringList{f.aKey, f.cKey} : QStringList{f.cKey, f.aKey}), QString());
        QVERIFY(finished.wait(10000));
        QVERIFY(acted);
        // Nothing moves after it.
        QCOMPARE(moves, first ? 1 : how == "sidecar" ? 3 : 2);
        auto after = before;
        if (how == "no path")
            after.remove(file);
        else if (how != "stayed")
            after[file] = "another file";
        QCOMPARE(TrashedFixture::contents(f.folder), after);
        QCOMPARE(f.trash.trashedFiles(), QStringList{name});
        QCOMPARE(fileState(trashed).bytes, before[file]);
        const QString error = finished.first().at(1).toString();
        QCOMPARE(error.contains("was left where it is"), how == "stayed");
        QCOMPARE(error.contains("“" + name + "” stays in the trash at “" + trashed + "”"),
                 how == "taken" || how == "sidecar");
        QCOMPARE(error.contains("“" + name + "” went to the trash, but Photo Lab can't tell where"),
                 how.startsWith("no path"));
        QCOMPARE(error.contains("“a.png” left the catalog"), taken);
        // Undo never finds a file without a trash path, so nothing suggests it.
        QCOMPARE(error.contains("Undo can put back “a.png” once its name is free."), how == "taken");
        QVERIFY(f.settle());
        auto stayed = photos;
        if (taken)
            stayed.removeOne(f.aKey);
        QCOMPARE(FilesFixture::keys(*f.backend), stayed);
        QCOMPARE(f.backend->fileUndo().value("kind").toString(), QString(taken ? "delete" : ""));
        if (!taken)
            return;

        // Undo replaces nothing, and brings the photo back with its edit once its name is free.
        if (how == "taken")
            QCOMPARE(f.backend->undoFileOperation(), QString("Another file now has the name “a.png”, so it can't be put back."));
        QVERIFY(QFile::rename(f.a, f.dir.filePath("aside.png")));
        if (how != "taken") {
            QVERIFY(f.backend->undoFileOperation().startsWith("Photo Lab can't tell where the trash holds “a.png”"));
            QCOMPARE(f.backend->fileUndo().value("kind").toString(), QString("delete"));
            return;
        }
        QVERIFY(f.undoTrash());
        QCOMPARE(TrashedFixture::contents(f.folder), before);
        QCOMPARE(FilesFixture::keys(*f.backend), photos);
        FilesFixture::open(*f.backend, f.aKey);
        QCOMPARE(f.backend->values()[Adjustments::Exposure].toInt(), 100);
        QVERIFY(f.settle());
    }

    // Issue #298 (second review of PR #326): a sidecar replaced while its folder is being listed doesn't move.
    void trashChecksASidecarAfterTheListing() {
        TrashedFixture f;
        f.prepare();
        QVERIFY(!QTest::currentTestFailed());
        const auto photos = FilesFixture::keys(*f.backend);
        auto after = TrashedFixture::contents(f.folder);
        after[f.sidecar] = "another sidecar";
        bool replaced = false;
        folder_listing::Scope listing(f.folder);
        folder_listing::beforeWorkerLists = [&] {
            if (!replaced && !QFileInfo::exists(f.a))
                replaced = QFile::remove(f.sidecar) && write(f.sidecar, "another sidecar");
        };
        QSignalSpy finished(f.backend.get(), &Backend::fileOperationFinished);
        QCOMPARE(startTrash(*f.backend, {f.aKey}), QString());
        QVERIFY(finished.wait(10000));
        QVERIFY(replaced);
        QCOMPARE(finished.first().at(1).toString(),
                 QString("“a.xmp” changed after you confirmed, so the move to the trash stopped."));
        QCOMPARE(TrashedFixture::contents(f.folder), after);
        QVERIFY(TrashedFixture::contents(f.trashFolder).isEmpty());
        QCOMPARE(FilesFixture::keys(*f.backend), photos);
        QVERIFY(f.settle());
    }

    // Issue #298 (second review of PR #326): a photo whose place another file took leaves the catalog whatever the
    // trash says. The message tells only what is known, and Undo finds out later what the trash holds.
    void trashStopsWhenTheTrashChangedToo_data() {
        QTest::addColumn<QString>("trash");
        QTest::newRow("the original gone from the trash") << "gone";
        QTest::newRow("another file in its place in the trash") << "replaced";
        QTest::newRow("a trash that can't be read") << "unreadable";
    }
    void trashStopsWhenTheTrashChangedToo() {
        QFETCH(QString, trash);
        const bool unreadable = trash == "unreadable";
        if (unreadable && ::geteuid() == 0)
            QSKIP("Root can read any folder.");
        TrashedFixture f;
        f.prepare(true);
        QVERIFY(!QTest::currentTestFailed());
        const QString jpeg = f.folder + "/pair.jpg", raw = f.folder + "/pair.dng";
        FilesFixture::open(*f.backend, f.aKey);
        f.backend->adjust(Adjustments::Exposure, 100);
        f.backend->finishAdjustment();
        QVERIFY(f.settle());
        const auto photos = FilesFixture::keys(*f.backend);
        const auto before = TrashedFixture::contents(f.folder);
        auto after = before;
        after[f.a] = "another file";
        after[f.folder + "/pair.NEF"] = "another raw file";
        if (unreadable)
            for (const auto &path : {f.sidecar, jpeg, raw})
                after.remove(path);
        const QByteArray files = QFile::encodeName(f.files());
        const auto readable = qScopeGuard([&] { ::chmod(files.constData(), 0700); });

        bool changed = false;
        folder_listing::Scope listing(f.folder);
        folder_listing::beforeWorkerLists = [&] {
            // Right before the last sidecar's folder is listed, everything else has gone to the trash.
            if (changed || QFileInfo::exists(jpeg) || QFileInfo::exists(f.sidecar))
                return;
            changed = write(f.a, "another file") && write(f.folder + "/pair.NEF", "another raw file") &&
                      (unreadable ? ::chmod(files.constData(), 0) == 0 : QFile::remove(f.files() + "/a.png")) &&
                      (trash != "replaced" || write(f.files() + "/a.png", "another trashed file"));
        };
        QSignalSpy finished(f.backend.get(), &Backend::fileOperationFinished);
        QCOMPARE(startTrash(*f.backend, {f.aKey, FilesFixture::key(*f.backend, raw), FilesFixture::key(*f.backend, jpeg)}),
                 QString());
        QVERIFY(finished.wait(10000));
        QVERIFY(changed);
        QCOMPARE(TrashedFixture::contents(f.folder), after);
        const QString error = finished.first().at(1).toString();
        QVERIFY2(!error.contains("stays in the trash"), qPrintable(error));
        // Only this photo leaves: the names of the others are free. In a trash that can't be read, all four files count.
        QCOMPARE(error.count("left the catalog"), 1);
        if (unreadable)
            QVERIFY2(error.contains(" Went to the trash at “" + f.files() + "”, but Photo Lab can't tell whether they are "
                                    "still there (4): “a.png”, “pair.dng”, “pair.jpg”, “a.xmp”.") &&
                         error.contains(" left the catalog, so their edits don't apply to the other files: 1. Undo can put "
                                        "back “a.png” once its name is free, if the trash holds it then. Undo can't put "
                                        "back: “pair.dng”, “pair.jpg”."), qPrintable(error));
        else
            QVERIFY2(error.contains("“a.png” went to the trash at “" + f.files() + "/a.png”, but Photo Lab can't find it "
                                    "there now.") && error.contains("“a.png” left the catalog"), qPrintable(error));
        QVERIFY(f.settle());
        auto stayed = photos;
        stayed.removeOne(f.aKey);
        QCOMPARE(FilesFixture::keys(*f.backend), stayed);
        QCOMPARE(f.backend->fileUndo().value("kind").toString(), QString("delete"));

        const QString refusal = f.backend->undoFileOperation();
        QVERIFY(!f.backend->catalogTransfer());
        QCOMPARE(TrashedFixture::contents(f.folder), after);
        if (!unreadable) {
            // Gone for good, so Undo says so and the step goes.
            QVERIFY2(refusal.startsWith("Nothing was put back.") && refusal.contains("“a.png”") &&
                         refusal.contains("can't be undone any more"), qPrintable(refusal));
            QCOMPARE(f.backend->fileUndo().value("kind").toString(), QString());
            return;
        }
        QVERIFY2(refusal.contains("can't be read now"), qPrintable(refusal));
        QCOMPARE(::chmod(files.constData(), 0700), 0);
        QCOMPARE(f.backend->undoFileOperation(), QString("Another file now has the name “a.png”, so it can't be put back."));
        QVERIFY(QFile::rename(f.a, f.dir.filePath("aside.png")));
        QVERIFY(f.undoTrash());
        for (const auto &path : {f.a, f.sidecar})
            QCOMPARE(fileState(path).bytes, before[path]);
        QCOMPARE(FilesFixture::keys(*f.backend), photos);
        FilesFixture::open(*f.backend, f.aKey);
        QCOMPARE(f.backend->values()[Adjustments::Exposure].toInt(), 100);
        QVERIFY(f.settle());
    }

    // Issue #298 (third review of PR #326): a name that can't be checked isn't free. When the folder can't be read
    // any more, a photo that can't go back leaves the catalog as if its name were taken, and Undo keeps it.
    void trashStopsWhenAPlaceCantBeRead_data() {
        QTest::addColumn<bool>("afterMove");
        QTest::newRow("before the sidecar") << false;
        QTest::newRow("right after a photo's move") << true;
    }
    void trashStopsWhenAPlaceCantBeRead() {
        QFETCH(bool, afterMove);
        if (::geteuid() == 0)
            QSKIP("Root can read any folder.");
        TrashedFixture f;
        f.prepare(true);
        QVERIFY(!QTest::currentTestFailed());
        const QString jpeg = f.folder + "/pair.jpg", raw = f.folder + "/pair.dng";
        const QString jpegKey = FilesFixture::key(*f.backend, jpeg), rawKey = FilesFixture::key(*f.backend, raw);
        FilesFixture::open(*f.backend, jpegKey);
        f.backend->adjust(Adjustments::Exposure, 100);
        f.backend->finishAdjustment();
        QVERIFY(f.settle());
        const auto photos = FilesFixture::keys(*f.backend);
        const auto before = TrashedFixture::contents(f.folder);
        auto after = before;
        after.remove(raw);
        after[jpeg] = "another file";
        const QByteArray folder = QFile::encodeName(f.folder);
        const auto readable = qScopeGuard([&] { ::chmod(folder.constData(), 0700); });

        bool closed = false;
        const auto close = [&] {
            if (!closed && !QFileInfo::exists(jpeg) && !QFileInfo::exists(raw))
                closed = write(jpeg, "another file") && ::chmod(folder.constData(), 0) == 0;
        };
        folder_listing::Scope listing(f.folder);
        const auto unhook = qScopeGuard([] { trash_move::afterMove = {}; });
        if (afterMove)
            trash_move::afterMove = [&](const QString &, QString *) { close(); };
        else
            folder_listing::beforeWorkerLists = close;
        QSignalSpy finished(f.backend.get(), &Backend::fileOperationFinished);
        QCOMPARE(startTrash(*f.backend, {rawKey, jpegKey}), QString());
        QVERIFY(finished.wait(10000));
        QVERIFY(closed);
        const QString error = finished.first().at(1).toString();
        QCOMPARE(f.trash.trashedFiles(), (QStringList{"pair.dng", "pair.jpg"}));
        QVERIFY(f.settle());
        auto stayed = photos;
        stayed.removeOne(jpegKey);
        stayed.removeOne(rawKey);
        QCOMPARE(FilesFixture::keys(*f.backend), stayed);
        for (const QString name : {"pair.dng", "pair.jpg"}) {
            QVERIFY2(error.contains("“" + name + "” stays in the trash at “" + f.files() + "/" + name + "”: The folder “" +
                                    f.folder + "” can't be read now"), qPrintable(error));
            QVERIFY2(error.contains("“" + name + "” left the catalog, as its folder can't be read now"), qPrintable(error));
        }
        QVERIFY2(!error.contains("Another file"), qPrintable(error));

        // Undo waits, first for the folder and then for the name.
        QCOMPARE(f.backend->fileUndo().value("count").toInt(), 2);
        const QString refusal = f.backend->undoFileOperation();
        QVERIFY2(refusal.startsWith("The folder “" + f.folder + "” can't be read now"), qPrintable(refusal));
        QCOMPARE(::chmod(folder.constData(), 0700), 0);
        QCOMPARE(f.backend->undoFileOperation(), QString("Another file now has the name “pair.jpg”, so it can't be put back."));
        QCOMPARE(TrashedFixture::contents(f.folder), after);
        QCOMPARE(f.backend->fileUndo().value("count").toInt(), 2);
        QVERIFY(QFile::rename(jpeg, f.dir.filePath("aside.jpg")));
        QVERIFY(f.undoTrash());
        QCOMPARE(TrashedFixture::contents(f.folder), before);
        QCOMPARE(FilesFixture::keys(*f.backend), photos);
        FilesFixture::open(*f.backend, jpegKey);
        QCOMPARE(f.backend->values()[Adjustments::Exposure].toInt(), 100);
        QVERIFY(f.settle());
    }

    // Issue #298 (third review of PR #326): another file that is already in a photo's place in the trash when Photo
    // Lab first looks there never comes back as that photo, neither by Undo nor when the move stops.
    void trashKnowsAnotherFileAtItsFirstLook_data() {
        QTest::addColumn<bool>("stops");
        QTest::newRow("undo") << false;
        QTest::newRow("a move that stops") << true;
    }
    void trashKnowsAnotherFileAtItsFirstLook() {
        QFETCH(bool, stops);
        TrashedFixture f;
        f.prepare(true);
        QVERIFY(!QTest::currentTestFailed());
        const QString jpeg = f.folder + "/pair.jpg", raw = f.folder + "/pair.dng";
        const QString jpegKey = FilesFixture::key(*f.backend, jpeg), rawKey = FilesFixture::key(*f.backend, raw);
        const auto photos = FilesFixture::keys(*f.backend);
        QImage image(40, 20, QImage::Format_RGB32);
        image.fill(Qt::magenta);
        const QString other = f.dir.filePath("other.jpg"), aside = f.dir.filePath("aside.jpg");
        QVERIFY(image.save(other, "JPEG"));
        const QByteArray otherBytes = fileState(other).bytes, jpegBytes = fileState(jpeg).bytes;

        bool swapped = false;
        trash_move::afterMove = [&](const QString &path, QString *trashPath) {
            if (path == jpeg)
                swapped = QFile::rename(*trashPath, aside) && QFile::rename(other, *trashPath) &&
                          (!stops || write(f.folder + "/pair.NEF", "another raw file"));
        };
        const auto unhook = qScopeGuard([] { trash_move::afterMove = {}; });
        QSignalSpy finished(f.backend.get(), &Backend::fileOperationFinished);
        QCOMPARE(startTrash(*f.backend, {rawKey, jpegKey}), QString());
        QVERIFY(finished.wait(10000));
        QVERIFY(swapped);
        QVERIFY(f.settle());
        const QString error = finished.first().at(1).toString();
        QCOMPARE(fileState(aside).bytes, jpegBytes);
        QCOMPARE(fileState(f.files() + "/pair.jpg").bytes, otherBytes);
        QVERIFY(!QFileInfo::exists(jpeg));
        if (stops) {
            QVERIFY2(error.contains("“pair.jpg” went to the trash at “" + f.files() + "/pair.jpg”, but Photo Lab can't "
                                    "tell whether it is still there."), qPrintable(error));
            QVERIFY2(!error.contains("stays in the trash"), qPrintable(error));
            QVERIFY(QFileInfo::exists(raw));
            QCOMPARE(FilesFixture::keys(*f.backend), photos);
            return;
        }
        QCOMPARE(error, QString());
        const auto after = TrashedFixture::contents(f.folder), trashed = TrashedFixture::contents(f.trashFolder);
        const auto stayed = FilesFixture::keys(*f.backend);
        for (int i = 0; i < 2; ++i) {
            const QString refusal = f.backend->undoFileOperation();
            QVERIFY2(refusal.startsWith("Photo Lab can't tell whether the trash still holds “pair.jpg”"), qPrintable(refusal));
            QCOMPARE(TrashedFixture::contents(f.folder), after);
            QCOMPARE(TrashedFixture::contents(f.trashFolder), trashed);
            QCOMPARE(FilesFixture::keys(*f.backend), stayed);
            QCOMPARE(f.backend->fileUndo().value("count").toInt(), 2);
        }
    }

    // Issue #298 (QA of PR #326): Qt links a file into the trash, and its first name stays when the folder loses all
    // access right then. Once the folder can be read, Undo knows the file there and brings back the rest, whatever
    // became of the trash's name; another file there still stops it.
    void undoKnowsAFileThatNeverLeft_data() {
        QTest::addColumn<QString>("how");
        QTest::addColumn<bool>("sidecar");
        QTest::newRow("photo") << "stayed" << false;
        QTest::newRow("sidecar") << "stayed" << true;
        QTest::newRow("photo, rewritten since") << "rewritten" << false;
        QTest::newRow("photo, trash emptied since") << "emptied" << false;
        QTest::newRow("another file at the photo's name") << "another" << false;
        QTest::newRow("a copy of the photo at its name") << "copy" << false;
        QTest::newRow("another file at the sidecar's name") << "another" << true;
    }
    void undoKnowsAFileThatNeverLeft() {
        QFETCH(QString, how);
        QFETCH(bool, sidecar);
        if (::geteuid() == 0)
            QSKIP("Root can read any folder.");
        TrashedFixture f;
        f.prepare();
        QVERIFY(!QTest::currentTestFailed());
        FilesFixture::open(*f.backend, f.aKey);
        f.backend->adjust(Adjustments::Exposure, 100);
        f.backend->finishAdjustment();
        QCOMPARE(f.backend->addKeyword("sea", f.aKey), QString());
        f.backend->setPhotoCulling(f.backend->libraryModel()->sourceRowForKey(f.aKey), 4, -1, 5);
        FilesFixture::open(*f.backend, f.cKey);
        f.backend->adjust(Adjustments::Exposure, -50);
        f.backend->finishAdjustment();
        QVERIFY(f.settle());
        const auto photos = FilesFixture::keys(*f.backend);
        auto before = TrashedFixture::contents(f.folder);
        const QString file = sidecar ? f.sidecar : f.a, name = QFileInfo(file).fileName();
        const QByteArray folder = QFile::encodeName(f.folder);
        const auto readable = qScopeGuard([&] { ::chmod(folder.constData(), 0700); });

        bool stayed = false;
        trash_move::afterMove = [&](const QString &path, QString *trashPath) {
            if (path == file)
                stayed = (how == "another"  ? write(path, "another file")
                          : how == "copy" ? QProcess::execute("cp", {"-p", *trashPath, path}) == 0
                                          : ::link(QFile::encodeName(*trashPath).constData(),
                                                   QFile::encodeName(path).constData()) == 0) &&
                         ::chmod(folder.constData(), 0) == 0;
        };
        const auto unhook = qScopeGuard([] { trash_move::afterMove = {}; });
        QSignalSpy finished(f.backend.get(), &Backend::fileOperationFinished);
        QCOMPARE(startTrash(*f.backend, {f.cKey, f.aKey}), QString());
        QVERIFY(finished.wait(10000));
        QVERIFY(stayed);
        QVERIFY(finished.first().at(1).toString().contains("can't be read now"));
        QVERIFY(f.settle());
        QCOMPARE(FilesFixture::keys(*f.backend), QStringList{f.bKey});
        QCOMPARE(f.backend->fileUndo().value("count").toInt(), 2);

        // Nobody can tell yet, also when the trash was emptied, and nothing is given up.
        if (how == "emptied")
            QVERIFY(QFile::remove(f.files() + "/a.png") && QFile::remove(f.info() + "/a.png.trashinfo"));
        const auto trashed = TrashedFixture::contents(f.trashFolder);
        const QString refusal = f.backend->undoFileOperation();
        QVERIFY2(refusal.startsWith("The folder “" + f.folder + "” can't be read now"), qPrintable(refusal));
        QCOMPARE(f.backend->fileUndo().value("count").toInt(), 2);
        QCOMPARE(::chmod(folder.constData(), 0700), 0);

        if (how == "another" || how == "copy") {
            const auto left = TrashedFixture::contents(f.folder);
            for (int i = 0; i < 2; ++i) {
                QCOMPARE(f.backend->undoFileOperation(),
                         "Another file now has the name “" + name + "”, so it can't be put back.");
                QCOMPARE(TrashedFixture::contents(f.folder), left);
                QCOMPARE(TrashedFixture::contents(f.trashFolder), trashed);
                QCOMPARE(f.backend->fileUndo().value("count").toInt(), 2);
            }
            return;
        }
        if (how == "rewritten") {
            QFile changed(file);
            QVERIFY(changed.open(QIODevice::Append) && changed.write("more") == 4);
            changed.close();
            before[file] += "more";
        }
        QVERIFY(f.undoTrash());
        QCOMPARE(TrashedFixture::contents(f.folder), before);
        // The trash keeps its entry of that file, and only that one, and the notice says so.
        auto extra = f.entriesOf({file}, trashed);
        QCOMPARE(extra.size(), how == "emptied" ? 0 : 2);
        if (how == "rewritten")
            extra[f.files() + "/" + name] += "more";
        QCOMPARE(TrashedFixture::contents(f.trashFolder), extra);
        QCOMPARE(f.backend->catalogNotice(), how == "emptied" ? QString() : TrashedFixture::extraEntry(file));
        QCOMPARE(f.backend->fileUndo().value("kind").toString(), QString());
        QCOMPARE(FilesFixture::keys(*f.backend), photos);
        f.backend.reset();
        Backend reopened;
        reopened.openCatalog(f.catalog, {});
        QTRY_VERIFY(reopened.photos().size() == 3 && !reopened.busy());
        QCOMPARE(FilesFixture::keys(reopened), photos);
        const int row = reopened.libraryModel()->sourceRowForKey(f.aKey);
        const auto index = reopened.photoModel()->index(row, 0);
        QCOMPARE(index.data(PhotoListModel::RatingRole).toInt(), 4);
        reopened.select(row);
        QTRY_VERIFY(reopened.photoKey() == f.aKey && !reopened.busy());
        QCOMPARE(reopened.values()[Adjustments::Exposure].toInt(), 100);
        QCOMPARE(reopened.keywords(), QStringList{"sea"});
        reopened.select(reopened.libraryModel()->sourceRowForKey(f.cKey));
        QTRY_VERIFY(reopened.photoKey() == f.cKey && !reopened.busy());
        QCOMPARE(reopened.values()[Adjustments::Exposure].toInt(), -50);
        QTRY_VERIFY(!reopened.catalogSaving());
    }

    // Issue #298 (QA of PR #326): an Undo that fails partway puts back what it moved, and leaves a file that was back
    // already as it was, with both its names.
    void undoThatFailsKeepsAFileThatNeverLeft() {
        TrashedFixture f;
        f.prepare();
        QVERIFY(!QTest::currentTestFailed());
        const auto before = TrashedFixture::contents(f.folder);
        QVERIFY(f.trashPhotos({f.aKey, f.bKey, f.cKey}));
        const QString slot = f.files() + "/c.png", aside = f.dir.filePath("aside.png");
        const QByteArray original = QFile::encodeName(f.a), linked = QFile::encodeName(f.files() + "/a.png");
        QCOMPARE(::link(linked.constData(), original.constData()), 0);
        const auto left = TrashedFixture::contents(f.folder);

        // Every pool thread is taken, so the undo has checked the trash but moves nothing yet.
        auto *pool = QThreadPool::globalInstance();
        QSemaphore held, release;
        const int threads = pool->maxThreadCount();
        QTRY_COMPARE(pool->activeThreadCount(), 0);
        for (int i = 0; i < threads; ++i)
            pool->start([&] {
                held.release();
                release.acquire();
            });
        const auto free = qScopeGuard([&] {
            release.release(threads);
            pool->waitForDone();
        });
        QVERIFY(held.tryAcquire(threads, 10000));
        QSignalSpy finished(f.backend.get(), &Backend::fileOperationFinished);
        QCOMPARE(f.backend->undoFileOperation(), QString());
        QVERIFY(QFile::rename(slot, aside) && write(slot, "another file"));
        const auto swapped = TrashedFixture::contents(f.trashFolder);
        release.release(threads);
        QVERIFY(finished.wait(10000));
        release.acquire(release.available());
        QVERIFY(finished.first().at(1).toString().contains("another file in place of “c.png”"));
        QCOMPARE(TrashedFixture::contents(f.trashFolder), swapped);
        QCOMPARE(TrashedFixture::contents(f.folder), left);
        struct stat names[2] {};
        QVERIFY(::stat(original.constData(), &names[0]) == 0 && ::stat(linked.constData(), &names[1]) == 0);
        QVERIFY(names[0].st_ino == names[1].st_ino && names[0].st_nlink == 2);
        QVERIFY(FilesFixture::keys(*f.backend).isEmpty());
        QCOMPARE(f.backend->catalogNotice(), QString());

        QVERIFY(QFile::remove(slot) && QFile::rename(aside, slot));
        QVERIFY(f.undoTrash());
        QCOMPARE(TrashedFixture::contents(f.folder), before);
        QCOMPARE(TrashedFixture::contents(f.trashFolder), f.entriesOf({f.a}, swapped));
        QCOMPARE(f.backend->catalogNotice(), TrashedFixture::extraEntry(f.a));
        QCOMPARE(FilesFixture::keys(*f.backend), (QStringList{f.aKey, f.bKey, f.cKey}));
    }

    // Issue #298 (review of PR #326): while the trash keeps extra entries of photos that are back, another trash and
    // Undo of one of them works, and neither touches those entries.
    void trashAndUndoWorkBesideExtraEntries() {
        TrashedFixture f;
        f.prepare();
        QVERIFY(!QTest::currentTestFailed());
        const QStringList photos = FilesFixture::keys(*f.backend);
        const auto before = TrashedFixture::contents(f.folder);
        QVERIFY(f.trashPhotos({f.aKey, f.cKey}));
        QVERIFY(f.linkBack(f.a) && f.linkBack(f.c));
        const auto extra = f.entriesOf({f.a, f.c}, TrashedFixture::contents(f.trashFolder));
        QCOMPARE(extra.size(), 4);
        QVERIFY(f.undoTrash());
        QCOMPARE(TrashedFixture::contents(f.trashFolder), extra);
        // The notice stays open and true while one of them goes to the trash again.
        const QString notice = "Extra entries for 2 files were left in the trash, as the files themselves were in their "
                               "folders.";
        QCOMPARE(f.backend->catalogNotice(), notice);

        for (int i = 0; i < 2; ++i) {
            QVERIFY(f.trashPhotos({f.aKey}));
            QVERIFY(!QFileInfo::exists(f.a) && !QFileInfo::exists(f.sidecar));
            QCOMPARE(FilesFixture::keys(*f.backend), (QStringList{f.bKey, f.cKey}));
            const auto trashed = TrashedFixture::contents(f.trashFolder);
            QCOMPARE(trashed.size(), 8);
            QCOMPARE(f.entriesOf({f.a, f.c}, trashed), extra);
            QVERIFY(f.undoTrash());
            QCOMPARE(TrashedFixture::contents(f.folder), before);
            QCOMPARE(TrashedFixture::contents(f.trashFolder), extra);
            QCOMPARE(FilesFixture::keys(*f.backend), photos);
            QCOMPARE(f.backend->catalogNotice(), notice);
        }
    }

    // Issue #298 (review of PR #326): Photo Lab removes neither name of a file that never left, so the file stays when
    // another program takes its first name away at any moment. From the trash, only .trashinfo files are removed.
    void trashNeverRemovesAFilesLastName_data() {
        QTest::addColumn<QString>("how");
        QTest::newRow("undo") << "undo";
        QTest::newRow("the photo that just went") << "last";
        QTest::newRow("an earlier photo on the way back") << "earlier";
    }
    void trashNeverRemovesAFilesLastName() {
        QFETCH(QString, how);
        TrashedFixture f;
        f.prepare();
        QVERIFY(!QTest::currentTestFailed());
        const QByteArray bytes = fileState(f.a).bytes;
        const QString slot = f.files() + "/a.png";
        std::mutex lock;
        QStringList removed;
        name_removal::before = [&](const QString &path) {
            std::lock_guard locked(lock);
            if (path.startsWith(f.files() + "/"))
                removed.append(path);
            // The other program is just ahead.
            if (path == slot)
                ::unlinkat(AT_FDCWD, QFile::encodeName(f.a).constData(), 0);
        };
        bool stayed = how == "undo";
        trash_move::afterMove = [&](const QString &path, QString *) {
            if (how == "last" && path == f.a)
                stayed = f.linkBack(f.a);
            else if (how == "earlier" && path == f.c)
                stayed = f.linkBack(f.a) && write(f.c, "another file");
        };
        const auto unhook = qScopeGuard([] {
            name_removal::before = {};
            trash_move::afterMove = {};
        });
        QString error;
        if (how == "undo") {
            QVERIFY(f.trashPhotos({f.aKey, f.cKey}));
            QVERIFY(f.linkBack(f.a));
            QVERIFY(f.undoTrash());
        } else {
            QSignalSpy finished(f.backend.get(), &Backend::fileOperationFinished);
            QCOMPARE(startTrash(*f.backend, {f.aKey, f.cKey}), QString());
            QVERIFY(finished.wait(10000));
            error = finished.first().at(1).toString();
            QVERIFY(f.settle());
        }
        QVERIFY(stayed);
        QVERIFY(FilesFixture::keys(*f.backend).contains(f.aKey));
        // It goes now at the latest.
        ::unlinkat(AT_FDCWD, QFile::encodeName(f.a).constData(), 0);
        QVERIFY2(QFileInfo::exists(slot), "The file has no name left.");
        QCOMPARE(fileState(slot).bytes, bytes);
        QVERIFY(QFileInfo::exists(f.info() + "/a.png.trashinfo"));
        QVERIFY2(how == "undo" || error.endsWith(" " + TrashedFixture::extraEntry(f.a)), qPrintable(error));
        std::lock_guard locked(lock);
        QCOMPARE(removed, QStringList());
    }

    // Issue #298 (review of PR #326): the photo's folder became a link to the trash's folder, so the file at its path is
    // only in the trash. Undo refuses, changes nothing, and works once the real folder is back, also when the file
    // is in there while the trash was emptied or can't be read.
    void undoKeepsAnEntryWithTwoPaths_data() {
        QTest::addColumn<QString>("also");
        QTest::addColumn<QString>("then");
        QTest::newRow("one name") << "" << "";
        QTest::newRow("another hard link") << "link" << "";
        QTest::newRow("an extra entry under its name") << "extra" << "";
        QTest::newRow("the trash emptied meanwhile") << "" << "emptied";
        QTest::newRow("a trash that can't be read then") << "" << "unreadable";
    }
    void undoKeepsAnEntryWithTwoPaths() {
        QFETCH(QString, also);
        QFETCH(QString, then);
        if (then == "unreadable" && ::geteuid() == 0)
            QSKIP("root reads every folder");
        TrashedFixture f;
        f.prepare();
        QVERIFY(!QTest::currentTestFailed());
        const auto before = TrashedFixture::contents(f.folder);
        const auto photos = FilesFixture::keys(*f.backend);
        const QString elsewhere = f.dir.filePath("elsewhere.png"), aside = f.dir.filePath("aside");
        if (also == "link")
            QCOMPARE(::link(QFile::encodeName(f.c).constData(), QFile::encodeName(elsewhere).constData()), 0);
        if (also == "extra")
            QVERIFY(f.trashPhotos({f.cKey}) && f.linkBack(f.c) && f.undoTrash());
        QVERIFY(f.trashPhotos({f.cKey}));
        // The file itself never left.
        if (!then.isEmpty())
            QVERIFY(f.linkBack(f.c));
        auto trashed = TrashedFixture::contents(f.trashFolder);
        QCOMPARE(trashed.size(), also == "extra" ? 4 : 2);
        const QString notice = f.backend->catalogNotice();
        QVERIFY(QFile::rename(f.folder, aside) && QFile::link(f.files(), f.folder));

        const QString refusal = "The folder “" + f.folder + "” now leads to the trash, so “c.png” can't be put back. Try "
                                "again when the original folder is back.";
        const auto refuses = [&] {
            return f.backend->undoFileOperation() == refusal && !f.backend->catalogTransfer() &&
                   TrashedFixture::contents(f.trashFolder) == trashed &&
                   FilesFixture::keys(*f.backend) == QStringList{f.aKey, f.bKey} &&
                   f.backend->fileUndo().value("kind").toString() == "delete" && f.backend->catalogNotice() == notice;
        };
        QVERIFY(refuses());
        if (then == "emptied") {
            QVERIFY(QFile::remove(f.files() + "/c.png") && QFile::remove(f.info() + "/c.png.trashinfo"));
            trashed.clear();
            QVERIFY(refuses());
        }

        QVERIFY(QFile::remove(f.folder) && QFile::rename(aside, f.folder));
        const QByteArray trash = QFile::encodeName(f.trashFolder);
        const auto readable = qScopeGuard([&] { ::chmod(trash.constData(), 0700); });
        if (then == "unreadable")
            QCOMPARE(::chmod(trash.constData(), 0), 0);
        QVERIFY(f.undoTrash());
        QCOMPARE(::chmod(trash.constData(), 0700), 0);
        QCOMPARE(TrashedFixture::contents(f.folder), before);
        QCOMPARE(FilesFixture::keys(*f.backend), photos);
        QCOMPARE(TrashedFixture::contents(f.trashFolder),
                 also == "extra" || then == "unreadable" ? f.entriesOf({f.c}, trashed) : (QMap<QString, QByteArray>{}));
        QCOMPARE(f.backend->catalogNotice(), notice);
    }

    // Issue #298, step 2: the photos' folder moved after the import, as to a bigger drive, and a link to it is at the
    // old path. Undo puts the files back through the link, and then the earlier step. Where no folder is behind the
    // path, or the link leads to another folder than the one the files left, as after a copy to another drive, it
    // refuses; then nothing changes, and Undo works once the folder is back. A real folder there always will do.
    void undoFollowsALinkToTheFolder_data() {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QString>("how");
        QTest::newRow("one photo") << "c" << "linked";
        QTest::newRow("with a sidecar") << "a" << "linked";
        QTest::newRow("with an earlier step") << "a" << "earlier";
        QTest::newRow("on another drive") << "a" << "drive";
        QTest::newRow("linked only after the trash") << "a" << "after";
        QTest::newRow("deleted and made again") << "a" << "again";
        QTest::newRow("replaced by a link to another folder") << "a" << "other";
        QTest::newRow("its link now leads to another folder") << "a" << "relinked";
        QTest::newRow("link that leads nowhere") << "a" << "nowhere";
        QTest::newRow("folder missing") << "a" << "missing";
        QTest::newRow("on another drive only after the trash") << "a" << "driveAfter";
    }
    void undoFollowsALinkToTheFolder() {
        QFETCH(QString, name);
        QFETCH(QString, how);
        DriveTrash drive;
        const bool onDrive = how.startsWith("drive");
        TrashedFixture f(onDrive ? QUuid::createUuid().toString(QUuid::WithoutBraces) + "-" : QString());
        if (onDrive) {
            drive.names = QStringList{f.prefix + "a.png", f.prefix + "a.xmp"};
            if (const QString unusable = drive.make(f.dir.path()); !unusable.isEmpty())
                QSKIP(qPrintable(unusable));
        }
        QTemporaryDir other(onDrive ? "/dev/shm/photolab-XXXXXX" : f.dir.filePath("other-XXXXXX"));
        QVERIFY(other.isValid());
        f.prepare();
        QVERIFY(!QTest::currentTestFailed());
        const QString aside = f.dir.filePath("aside"), moved = other.filePath("photos");
        const auto before = TrashedFixture::contents(f.folder);
        const auto photos = FilesFixture::keys(*f.backend);
        const QString key = name == "a" ? f.aKey : f.cKey;
        // The folder goes to its new place, by a copy where that is another drive, and leaves a link.
        const auto link = [&] {
            if (!QFile::rename(f.folder, onDrive ? aside : moved))
                return false;
            if (onDrive) {
                QDir().mkpath(moved);
                for (const auto &file : TrashedFixture::names(aside))
                    if (!QFile::copy(aside + "/" + file, moved + "/" + file))
                        return false;
            }
            return QFile::link(moved, f.folder);
        };
        if (how == "earlier")
            QVERIFY(f.trashPhotos({f.bKey}));
        const bool after = how == "after" || how == "driveAfter";
        const bool linkedFirst = how == "linked" || how == "earlier" || how == "drive" || how == "relinked";
        const bool elsewhere = how == "other" || how == "relinked";
        const bool refuses = elsewhere || how == "nowhere" || how == "missing" || how == "driveAfter";
        if (linkedFirst)
            QVERIFY(link());
        if (how == "drive")
            f.trashFolder = drive.folder;
        QVERIFY(f.trashPhotos({key}));
        QCOMPARE(TrashedFixture::contents(f.files()).size(), (name == "a" ? 2 : 1) + (how == "earlier" ? 1 : 0));
        if (after)
            QVERIFY(link());

        if (how == "again") {
            // Every file but those in the trash is there again, in a new folder.
            QVERIFY(QFile::rename(f.folder, aside) && QDir().mkpath(f.folder));
            for (const auto &file : TrashedFixture::names(aside))
                QVERIFY(QFile::rename(aside + "/" + file, f.folder + "/" + file));
            QVERIFY(QDir().rmdir(aside));
        }
        // Only another photo is there, which would share the sidecar.
        const QString unrelated = f.dir.filePath("unrelated");
        if (elsewhere)
            QVERIFY(QDir().mkpath(unrelated) && write(unrelated + "/a.jpg", "another photo"));

        if (refuses) {
            if (how != "driveAfter")
                QVERIFY(QFile::rename(f.folder, aside));
            if (how == "nowhere")
                QVERIFY(QFile::link(f.dir.filePath("nowhere"), f.folder));
            if (elsewhere)
                QVERIFY(QFile::link(unrelated, f.folder));
            const auto trashed = TrashedFixture::contents(f.trashFolder);
            const QString file = "“" + f.prefix + "a.png”";
            QCOMPARE(f.backend->undoFileOperation(),
                     how == "nowhere" || how == "missing"
                         ? "The folder " + file + " was in is gone, so it can't be put back."
                         : TrashedFixture::anotherFolder(f.folder, f.prefix + "a.png"));
            QVERIFY(!f.backend->catalogTransfer());
            if (elsewhere)
                QCOMPARE(TrashedFixture::contents(unrelated),
                         (QMap<QString, QByteArray>{{unrelated + "/a.jpg", "another photo"}}));
            QCOMPARE(TrashedFixture::contents(f.trashFolder), trashed);
            QCOMPARE(FilesFixture::keys(*f.backend), (QStringList{f.bKey, f.cKey}));
            QCOMPARE(f.backend->fileUndo().value("kind").toString(), QString("delete"));
            if (how != "missing")
                QVERIFY(QFile::remove(f.folder));
            QVERIFY(QFile::rename(aside, f.folder));
        }
        QVERIFY(f.undoTrash());
        if (how == "earlier")
            QVERIFY(f.undoTrash());
        QCOMPARE(QFileInfo(f.folder).isSymLink(), linkedFirst || how == "after");
        QCOMPARE(QFileInfo::exists(unrelated + "/a.png") || QFileInfo::exists(unrelated + "/a.xmp"), false);
        QCOMPARE(TrashedFixture::contents(f.folder), before);
        QVERIFY(TrashedFixture::contents(f.trashFolder).isEmpty());
        QCOMPARE(FilesFixture::keys(*f.backend), photos);
        FilesFixture::open(*f.backend, key);
        QVERIFY(f.backend->sourceReady());
        QVERIFY(f.settle());
    }

    // Issue #298 (review of PR #337): the photos' folder becomes a link to another folder while files move, right after
    // the first one went to the trash or right after Undo started. No file goes to that folder, and the error says
    // where the trash has them or keeps the step.
    void aStoppedMoveNeverFollowsALinkElsewhere_data() {
        QTest::addColumn<bool>("undo");
        QTest::newRow("the way back of a stopped trash") << false;
        QTest::newRow("undo, right before its first move") << true;
    }
    void aStoppedMoveNeverFollowsALinkElsewhere() {
        QFETCH(bool, undo);
        TrashedFixture f;
        f.prepare();
        QVERIFY(!QTest::currentTestFailed());
        const auto before = TrashedFixture::contents(f.folder);
        const auto photos = FilesFixture::keys(*f.backend);
        const QString aside = f.dir.filePath("aside"), unrelated = f.dir.filePath("unrelated");
        QVERIFY(QDir().mkpath(unrelated) && write(unrelated + "/a.jpg", "another photo"));
        const auto redirect = [&] { return QFile::rename(f.folder, aside) && QFile::link(unrelated, f.folder); };
        bool redirected = false;
        QSignalSpy finished(f.backend.get(), &Backend::fileOperationFinished);
        if (undo) {
            QVERIFY(f.trashPhotos({f.aKey}));
            finished.clear();
            // Every pool thread is taken, so the undo has checked the folder but moves nothing yet.
            auto *pool = QThreadPool::globalInstance();
            QSemaphore held, release;
            const int threads = pool->maxThreadCount();
            QTRY_COMPARE(pool->activeThreadCount(), 0);
            for (int i = 0; i < threads; ++i)
                pool->start([&] {
                    held.release();
                    release.acquire();
                });
            const auto free = qScopeGuard([&] {
                release.release(threads);
                pool->waitForDone();
            });
            QVERIFY(held.tryAcquire(threads, 10000));
            QCOMPARE(f.backend->undoFileOperation(), QString());
            redirected = redirect();
        } else {
            trash_move::afterMove = [&](const QString &path, QString *) {
                if (path == f.a)
                    redirected = redirect();
            };
            const auto unhook = qScopeGuard([] { trash_move::afterMove = {}; });
            QCOMPARE(startTrash(*f.backend, {f.aKey, f.bKey}), QString());
            QVERIFY(finished.wait(10000));
        }
        QTRY_COMPARE(finished.size(), 1);
        QVERIFY(redirected);
        QVERIFY(f.settle());
        QCOMPARE(TrashedFixture::contents(unrelated),
                 (QMap<QString, QByteArray>{{unrelated + "/a.jpg", "another photo"}}));
        QCOMPARE(f.trash.trashedFiles(), undo ? (QStringList{"a.png", "a.xmp"}) : QStringList{"a.png"});
        const QString error = finished.first().at(1).toString();
        QVERIFY2(undo ? error == TrashedFixture::anotherFolder(f.folder, "a.png")
                      : error.contains(" “a.png” stays in the trash at “" + f.files() + "/a.png”: " +
                                       TrashedFixture::anotherFolder(f.folder, "a.png")), qPrintable(error));
        QCOMPARE(f.backend->fileUndo().value("kind").toString(), undo ? QString("delete") : QString());
        QCOMPARE(FilesFixture::keys(*f.backend), undo ? (QStringList{f.bKey, f.cKey}) : photos);

        QVERIFY(QFile::remove(f.folder) && QFile::rename(aside, f.folder));
        if (undo) {
            QVERIFY(f.undoTrash());
            QCOMPARE(TrashedFixture::contents(f.folder), before);
            QCOMPARE(FilesFixture::keys(*f.backend), photos);
        }
    }

    // Issue #298 (review of PR #326): right after a photo went, another program moves it out of the trash and puts one
    // new file at the photo's name and in the trash. Two names of one file don't make it the confirmed one.
    void trashKnowsAnotherFileWithBothNames() {
        TrashedFixture f;
        f.prepare();
        QVERIFY(!QTest::currentTestFailed());
        const QByteArray bytes = fileState(f.a).bytes;
        const QString slot = f.files() + "/a.png", aside = f.dir.filePath("aside.png");
        const auto before = TrashedFixture::contents(f.folder);
        bool swapped = false;
        trash_move::afterMove = [&](const QString &path, QString *trashPath) {
            if (path == f.a)
                swapped = QFile::rename(*trashPath, aside) && write(path, "another file") &&
                          ::link(QFile::encodeName(path).constData(), QFile::encodeName(*trashPath).constData()) == 0;
        };
        const auto unhook = qScopeGuard([] { trash_move::afterMove = {}; });
        QSignalSpy finished(f.backend.get(), &Backend::fileOperationFinished);
        QCOMPARE(startTrash(*f.backend, {f.cKey, f.aKey}), QString());
        QVERIFY(finished.wait(10000));
        QVERIFY(swapped);
        QVERIFY(f.settle());
        const QString error = finished.first().at(1).toString();
        QVERIFY2(error.startsWith("Another file took the name of “a.png” right after it went to the trash") &&
                     error.contains("“a.png” left the catalog, so its edits don't apply to the other file.") &&
                     !error.contains("extra entry"), qPrintable(error));
        // The old photo's edits don't apply to the new file, and nothing takes it for the photo later.
        QCOMPARE(FilesFixture::keys(*f.backend), (QStringList{f.bKey, f.cKey}));
        auto after = before;
        after[f.a] = "another file";
        const QString refusal = f.backend->undoFileOperation();
        QVERIFY2(refusal.startsWith("Photo Lab can't tell whether the trash still holds “a.png”"), qPrintable(refusal));
        QCOMPARE(TrashedFixture::contents(f.folder), after);
        QCOMPARE(fileState(slot).bytes, QByteArray("another file"));
        QVERIFY(QFileInfo::exists(f.info() + "/a.png.trashinfo"));
        QCOMPARE(fileState(aside).bytes, bytes);
    }

    // Issue #298 (QA of PR #326): with the folder readable, a move that stops knows the files that never left, keeps
    // every photo in the catalog, and says that the trash has extra entries.
    void stoppedTrashKnowsAFileThatNeverLeft_data() {
        QTest::addColumn<QString>("how");
        QTest::newRow("the photo that just went") << "last";
        QTest::newRow("the photo that just went, rewritten") << "rewritten";
        QTest::newRow("an earlier photo too") << "earlier";
        QTest::newRow("the sidecar") << "sidecar";
    }
    void stoppedTrashKnowsAFileThatNeverLeft() {
        QFETCH(QString, how);
        TrashedFixture f;
        f.prepare();
        QVERIFY(!QTest::currentTestFailed());
        const auto photos = FilesFixture::keys(*f.backend);
        auto before = TrashedFixture::contents(f.folder);
        const QString file = how == "sidecar" ? f.sidecar : f.a;
        bool stayed = false;
        trash_move::afterMove = [&](const QString &path, QString *) {
            if (path != file)
                return;
            stayed = f.linkBack(path) && (how != "earlier" || f.linkBack(f.c));
            QFile changed(path);
            if (how == "rewritten")
                stayed = stayed && changed.open(QIODevice::Append) && changed.write("more") == 4;
        };
        const auto unhook = qScopeGuard([] { trash_move::afterMove = {}; });
        QSignalSpy finished(f.backend.get(), &Backend::fileOperationFinished);
        QCOMPARE(startTrash(*f.backend, {f.cKey, f.aKey}), QString());
        QVERIFY(finished.wait(10000));
        QVERIFY(stayed);
        if (how == "rewritten")
            before[file] += "more";
        QCOMPARE(finished.first().at(1).toString(),
                 "“" + QFileInfo(file).fileName() + "” couldn't be moved to the trash, so it was left where it is. " +
                     (how == "earlier" ? QString("Extra entries for 2 files were left in the trash, as the files "
                                                 "themselves were in their folders.") : TrashedFixture::extraEntry(file)));
        QCOMPARE(TrashedFixture::contents(f.folder), before);
        const auto trashed = TrashedFixture::contents(f.trashFolder);
        const QStringList extra = how == "earlier" ? QStringList{f.c, f.a} : QStringList{file};
        QCOMPARE(trashed.size(), extra.size() * 2);
        QCOMPARE(f.entriesOf(extra, trashed), trashed);
        for (const auto &path : extra)
            QCOMPARE(fileState(f.files() + "/" + QFileInfo(path).fileName()).bytes, before[path]);
        QCOMPARE(FilesFixture::keys(*f.backend), photos);
        QCOMPARE(f.backend->fileUndo().value("kind").toString(), QString());
        QVERIFY(f.settle());
    }

    // Issue #298 (QA of PR #326): with many files that can't go back, the message groups them by what is known of
    // each, with a few names, and says what Undo can do.
    void stoppedTrashSaysItShortly_data() {
        QTest::addColumn<QString>("how");
        QTest::newRow("all in one state") << "unreadable";
        QTest::newRow("in different states") << "mixed";
        QTest::newRow("one that Undo can't find") << "no path";
        QTest::newRow("a folder that can't change") << "read-only";
    }
    void stoppedTrashSaysItShortly() {
        QFETCH(QString, how);
        if (::geteuid() == 0)
            QSKIP("Root can read any folder.");
        TrashedFixture f;
        QStringList paths;
        QImage image(20, 10, QImage::Format_RGB32);
        for (int i = 0; i < 24; ++i) {
            image.fill(QColor::fromHsv(i * 14, 120, 150));
            paths << f.folder + QString("/p%1.png").arg(i, 2, 10, QChar('0'));
            QVERIFY(image.save(paths.last()));
        }
        f.backend = std::make_unique<Backend>();
        f.backend->openCatalog(f.catalog, FilesFixture::urls(paths));
        QTRY_VERIFY(f.backend->photos().size() == paths.size() && f.backend->sourceReady() && !f.backend->busy());
        QVERIFY(f.settle());
        const auto photos = FilesFixture::keys(*f.backend);
        const auto before = TrashedFixture::contents(f.folder);
        const QByteArray folder = QFile::encodeName(f.folder);
        const auto readable = qScopeGuard([&] { ::chmod(folder.constData(), 0700); });
        bool acted = false;
        trash_move::afterMove = [&](const QString &path, QString *trashPath) {
            if (how == "no path" && path == paths[3])
                trashPath->clear();
            // Without a trash path the move stops there.
            if (path != paths[how == "no path" ? 3 : 20])
                return;
            if (how == "mixed") {
                // p00 to p03 have another file at their name, and p02 and p03 have left the trash too.
                acted = QFile::remove(f.files() + "/p02.png") && QFile::remove(f.files() + "/p03.png");
                for (const auto &taken : paths.mid(0, 4))
                    acted = acted && write(taken, "another file");
                acted = acted && write(path, "another file");
            } else {
                acted = ::chmod(folder.constData(), how == "read-only" ? 0500 : 0) == 0;
                if (how == "read-only")
                    acted = acted && ::link(QFile::encodeName(*trashPath).constData(), folder + "/x") != 0;
            }
        };
        const auto unhook = qScopeGuard([] { trash_move::afterMove = {}; });
        QSignalSpy finished(f.backend.get(), &Backend::fileOperationFinished);
        QCOMPARE(startTrash(*f.backend, photos), QString());
        QVERIFY(finished.wait(10000));
        QVERIFY(acted);
        const QString error = finished.first().at(1).toString();
        QVERIFY(f.settle());
        // The folders' names count, too, as they are in it.
        QString words = error;
        words.replace(f.files(), "TRASH").replace(f.folder, "FOLDER");
        QVERIFY2(words.size() < 700, qPrintable(words));
        const QString undo = f.backend->fileUndo().value("kind").toString();
        if (how == "unreadable") {
            QCOMPARE(words, QString("The folder “FOLDER” can't be read now, so the move to the trash stopped. Still in the "
                                    "trash at “TRASH” (21): “p00.png”, “p01.png”, “p02.png”, “p03.png”, “p04.png”, and 16 "
                                    "more. For example: The folder “FOLDER” can't be read now, so “p00.png” can't be put "
                                    "back. Try again when it can. Photos that left the catalog, as their folder can't be "
                                    "read now and other files may have their names: 21. Undo can put back the photos that "
                                    "left the catalog once their folder can be read and their names are free."));
            QCOMPARE(::chmod(folder.constData(), 0700), 0);
        } else if (how == "mixed") {
            QCOMPARE(words, QString("Another file took the name of “p20.png” right after it went to the trash, so the move "
                                    "to the trash stopped. Still in the trash at “TRASH” (3): “p00.png”, “p01.png”, "
                                    "“p20.png”. For example: Another file now has the name “p00.png”, so it can't be put "
                                    "back. Went to the trash at “TRASH”, but Photo Lab can't find them there now (2): "
                                    "“p02.png”, “p03.png”. Photos that left the catalog, so their edits don't apply to the "
                                    "other files: 5. Undo can put back the photos that left the catalog once their names "
                                    "are free, as far as the trash holds them then."));
            QCOMPARE(FilesFixture::keys(*f.backend), photos.mid(4, 16) + photos.mid(21));
            return;
        } else if (how == "no path") {
            QVERIFY2(words.contains("Still in the trash at “TRASH” (3): “p00.png”, “p01.png”, “p02.png”.") &&
                         words.contains("can't tell where they are there (1): “p03.png”.") &&
                         words.contains("Undo can't put back the photos that left the catalog, as Photo Lab doesn't know "
                                        "which file in the trash is “p03.png”.") && !words.contains("Undo can put"),
                     qPrintable(words));
            QCOMPARE(::chmod(folder.constData(), 0700), 0);
            QVERIFY(f.backend->undoFileOperation().startsWith("Photo Lab can't tell where the trash holds “p03.png”"));
            return;
        } else {
            // The names are free but nothing can go back: the photos stay in the catalog, and Undo has no step.
            QCOMPARE(undo, QString());
            QCOMPARE(FilesFixture::keys(*f.backend), photos);
            QVERIFY2(words.contains("(21): “p00.png”, “p01.png”, “p02.png”, “p03.png”, “p04.png”, and 16 more. For "
                                    "example: “p00.png” couldn't be put back: Permission denied. Undo can't put back: "
                                    "“p00.png”, “p01.png”, “p02.png”, “p03.png”, “p04.png”, and 16 more."),
                     qPrintable(words));
            return;
        }
        QCOMPARE(undo, QString("delete"));
        QVERIFY(f.undoTrash());
        QCOMPARE(TrashedFixture::contents(f.folder), before);
        QCOMPARE(FilesFixture::keys(*f.backend), photos);
    }

    // Issue #298 (review of PR #326): what was confirmed is what the dialog showed, so a plan that names something
    // else, or holds an error, asks again.
    void trashChecksWhatTheDialogShowed() {
        TrashedFixture f;
        f.prepare();
        QVERIFY(!QTest::currentTestFailed());
        const auto before = TrashedFixture::contents(f.folder);
        const QVariantMap plan = f.backend->deletePlan({f.aKey, f.bKey});
        QCOMPARE(plan.value("error").toString(), QString());
        for (const auto &[field, value] : {std::pair<QString, QVariant>{"names", QStringList{"a.png"}},
                                           {"names", QStringList{"b.png", "a.png"}}, {"names", QVariant()},
                                           {"sidecars", QStringList()}, {"error", "Something is wrong."}}) {
            QVariantMap shown = plan;
            value.isValid() ? void(shown.insert(field, value)) : void(shown.remove(field));
            QVariantMap next = f.backend->deletePhotos(shown);
            QVERIFY2(next.take("notice").toString().contains("files changed"), qPrintable(field));
            QCOMPARE(next, plan);
            QVERIFY(!f.backend->catalogTransfer());
            QCOMPARE(TrashedFixture::contents(f.folder), before);
        }
        QVERIFY(f.trashPhotos({f.aKey, f.bKey}));
    }

    // Issue #298 (review of PR #326): files with the same name are shown with their folders.
    void trashTellsFilesWithOneNameApart() {
        TrashedFixture f;
        f.prepare();
        QVERIFY(!QTest::currentTestFailed());
        const QString other = f.dir.filePath("photos/other");
        QImage image(40, 20, QImage::Format_RGB32);
        image.fill(Qt::magenta);
        QVERIFY(QDir().mkpath(other) && image.save(other + "/a.png") && write(other + "/a.xmp", "another sidecar"));
        f.backend->importPhotos(FilesFixture::urls({other + "/a.png"}));
        QTRY_VERIFY(!FilesFixture::key(*f.backend, other + "/a.png").isEmpty() && !f.backend->busy());
        QVERIFY(f.settle());
        const QString otherKey = FilesFixture::key(*f.backend, other + "/a.png");
        const QVariantMap plan = f.backend->deletePlan({f.aKey, f.bKey, otherKey});
        QCOMPARE(plan.value("names").toStringList(), (QStringList{f.a, "b.png", other + "/a.png"}));
        QCOMPARE(plan.value("sidecars").toStringList(), (QStringList{f.sidecar, other + "/a.xmp"}));
        // Alone, its name is enough.
        QCOMPARE(f.backend->deletePlan({otherKey}).value("names").toStringList(), QStringList{"a.png"});
        QVERIFY(f.trashPhotos({f.aKey, f.bKey, otherKey}));
    }

    // Issue #298, finding 2: Photo Lab's own sidecar write that ends while the confirmation is open asks again.
    // Until it has ended, confirming keeps the plan as it was shown.
    void trashAsksAgainAfterASidecarWrite() {
        TrashedFixture f;
        f.prepare();
        QVERIFY(!QTest::currentTestFailed());
        FilesFixture::open(*f.backend, f.bKey);
        QVERIFY(f.settle());
        const QVariantMap plan = f.backend->deletePlan({f.bKey});
        QCOMPARE(plan.value("sidecars").toStringList(), QStringList());
        QSemaphore writing, release;
        sidecar_write_testing::setBeforeReplace([&] {
            writing.release();
            release.acquire();
        });
        const auto unhook = qScopeGuard([&] {
            release.release();
            sidecar_write_testing::setBeforeReplace({});
        });
        QSignalSpy written(f.backend.get(), &Backend::sidecarWriteFinished);
        QCOMPARE(f.backend->writeSidecar(f.bKey), QString("started"));
        QVERIFY(writing.tryAcquire(1, 10000));
        QVariantMap waiting = f.backend->deletePhotos(plan);
        QVERIFY(waiting.take("notice").toString().contains("busy"));
        QCOMPARE(waiting, plan);
        release.release();
        QVERIFY(written.wait(10000));
        QCOMPARE(written.first().at(1).toString(), QString());
        QVERIFY(f.settle());

        const QVariantMap next = f.backend->deletePhotos(waiting);
        QVERIFY(next.value("notice").toString().contains("files changed"));
        QCOMPARE(next.value("sidecars").toStringList(), QStringList{"b.xmp"});
        QVERIFY(TrashedFixture::contents(f.trashFolder).isEmpty());
        QSignalSpy finished(f.backend.get(), &Backend::fileOperationFinished);
        QCOMPARE(f.backend->deletePhotos(next), QVariantMap());
        QVERIFY(finished.wait(10000));
        QCOMPARE(f.trash.trashedFiles(), (QStringList{"b.png", "b.xmp"}));
        QVERIFY(f.settle());
    }

    // Issue #298, U2: each file is checked again right before it moves. One swapped after undo started sends
    // back the files that already moved; with the right file in the trash again, the undo still works.
    void undoChecksEachTrashedFileBeforeItMoves() {
        TrashedFixture f;
        f.prepare();
        QVERIFY(!QTest::currentTestFailed());
        const auto photosBefore = TrashedFixture::contents(f.folder);
        QVERIFY(f.trashPhotos({f.aKey, f.cKey}));
        const auto trashed = TrashedFixture::contents(f.trashFolder);
        const auto left = TrashedFixture::contents(f.folder);
        const QString slot = f.files() + "/c.png", aside = f.dir.filePath("aside.png");

        // Every pool thread is taken, so the undo has checked the trash but moves nothing yet.
        auto *pool = QThreadPool::globalInstance();
        QSemaphore held, release;
        const int threads = pool->maxThreadCount();
        QTRY_COMPARE(pool->activeThreadCount(), 0);
        for (int i = 0; i < threads; ++i)
            pool->start([&] {
                held.release();
                release.acquire();
            });
        const auto free = qScopeGuard([&] {
            release.release(threads);
            pool->waitForDone();
        });
        QVERIFY(held.tryAcquire(threads, 10000));
        QSignalSpy finished(f.backend.get(), &Backend::fileOperationFinished);
        QCOMPARE(f.backend->undoFileOperation(), QString());
        QVERIFY(QFile::rename(slot, aside) && write(slot, "another file"));
        const auto swapped = TrashedFixture::contents(f.trashFolder);
        release.release(threads);
        QVERIFY(finished.wait(10000));
        release.acquire(release.available());
        const QString error = finished.first().at(1).toString();
        QCOMPARE(TrashedFixture::contents(f.trashFolder), swapped);
        QCOMPARE(TrashedFixture::contents(f.folder), left);
        QCOMPARE(FilesFixture::keys(*f.backend), QStringList{f.bKey});
        QVERIFY2(error.contains("another file in place of “c.png”"), qPrintable(error));

        QVERIFY(QFile::remove(slot) && QFile::rename(aside, slot));
        QCOMPARE(TrashedFixture::contents(f.trashFolder), trashed);
        QVERIFY(f.undoTrash());
        QCOMPARE(TrashedFixture::contents(f.folder), photosBefore);
        QVERIFY(TrashedFixture::contents(f.trashFolder).isEmpty());
        QCOMPARE(FilesFixture::keys(*f.backend), (QStringList{f.aKey, f.bKey, f.cKey}));
    }

    // Issue #298, U4 and U5: a photo that takes a trashed photo's name and is renamed on doesn't take the
    // undo along, though its own removed copy follows it; a folder renamed in the app does.
    void undoFollowsTheTrashedPhotoNotItsName() {
        TrashedFixture f;
        f.prepare();
        QVERIFY(!QTest::currentTestFailed());
        const auto a = fileState(f.a), b = fileState(f.b), sidecar = fileState(f.sidecar);
        QCOMPARE(f.backend->createVirtualCopies({f.bKey}), 1);
        QVERIFY(f.settle());
        QString copy;
        for (const auto &key : FilesFixture::keys(*f.backend))
            if (key != f.bKey && FilesFixture::path(*f.backend, key) == f.b)
                copy = key;
        QVERIFY(!copy.isEmpty());
        QCOMPARE(f.backend->removePhotos({copy}), QString());
        QVERIFY(f.settle());
        QVERIFY(f.trashPhotos({f.aKey}));
        QSignalSpy finished(f.backend.get(), &Backend::fileOperationFinished);
        const auto done = [&] {
            const bool ok = (!finished.isEmpty() || finished.wait(10000)) && finished.first().at(1).toString().isEmpty();
            finished.clear();
            return ok && f.settle();
        };
        for (const QString name : {"a.png", "later.png"}) {
            QCOMPARE(f.backend->renamePhoto(f.bKey, name), QString());
            QVERIFY(done());
        }
        QCOMPARE(f.backend->renameFolder(f.folder, "trip"), QString());
        QVERIFY(done());

        const QString trip = f.dir.filePath("photos/trip");
        QVERIFY(f.undoTrash());
        QCOMPARE(FilesFixture::path(*f.backend, f.aKey), trip + "/a.png");
        QCOMPARE(fileState(trip + "/a.png"), a);
        QCOMPARE(fileState(trip + "/a.xmp"), sidecar);
        QCOMPARE(FilesFixture::path(*f.backend, f.bKey), trip + "/later.png");
        QCOMPARE(fileState(trip + "/later.png"), b);
        QVERIFY(!QFileInfo::exists(trip + "/later.xmp"));
        QVERIFY(TrashedFixture::contents(f.trashFolder).isEmpty());
        QCOMPARE(f.backend->undoFileOperation(), QString());
        QCOMPARE(FilesFixture::path(*f.backend, copy), trip + "/later.png");
        QVERIFY(f.settle());
    }

    // Issue #298, U6: undo puts back what went to the trash in each usual case, also for photos on
    // another drive, which has its own trash, and refuses a file that took the place of one it was given.
    void undoesEveryUsualTrash_data() {
        QTest::addColumn<QStringList>("photos");
        QTest::addColumn<QStringList>("trashed");
        QTest::addColumn<bool>("otherDrive");
        for (const bool otherDrive : {false, true}) {
            const auto row = [&](const char *name) -> QTestData & {
                return QTest::addRow("%s%s", name, otherDrive ? ", on another drive" : "");
            };
            row("one photo") << QStringList{"c.png"} << QStringList{"c.png"} << otherDrive;
            row("with its sidecar") << QStringList{"a.png"} << QStringList{"a.png", "a.xmp"} << otherDrive;
            row("several") << QStringList{"a.png", "b.png", "c.png"}
                           << QStringList{"a.png", "a.xmp", "b.png", "c.png"} << otherDrive;
            row("a pair with its shared sidecar") << QStringList{"pair.dng", "pair.jpg"}
                                                  << QStringList{"pair.dng", "pair.jpg", "pair.xmp"} << otherDrive;
            row("half of a pair") << QStringList{"pair.jpg"} << QStringList{"pair.jpg"} << otherDrive;
        }
    }
    void undoesEveryUsualTrash() {
        QFETCH(QStringList, photos);
        QFETCH(QStringList, trashed);
        QFETCH(bool, otherDrive);
        const QString prefix = otherDrive ? QUuid::createUuid().toString(QUuid::WithoutBraces) + "-" : QString();
        for (auto *names : {&photos, &trashed})
            for (auto &name : *names)
                name.prepend(prefix);
        DriveTrash drive;
        drive.names = trashed;
        const QByteArray temporary = qgetenv("TMPDIR");
        const bool hadTemporary = qEnvironmentVariableIsSet("TMPDIR");
        QTemporaryDir home;
        if (otherDrive) {
            if (const QString unusable = drive.make(home.path()); !unusable.isEmpty())
                QSKIP(qPrintable(unusable));
            qputenv("TMPDIR", "/dev/shm");
        }
        TrashedFixture f(prefix);
        hadTemporary ? qputenv("TMPDIR", temporary) : qunsetenv("TMPDIR");
        if (otherDrive) {
            QVERIFY(f.folder.startsWith("/dev/shm/"));
            qputenv("HOME", QFile::encodeName(home.path()));
            qputenv("XDG_DATA_HOME", QFile::encodeName(home.path()));
            f.trashFolder = drive.folder;
        }
        f.prepare(true);
        QVERIFY(!QTest::currentTestFailed());
        // A custom order, and a virtual copy, removed first, as an original with copies can't go.
        auto &backend = *f.backend;
        QStringList keys;
        for (const auto &name : std::as_const(photos))
            keys.append(FilesFixture::key(backend, f.folder + "/" + name));
        auto *library = backend.libraryModel();
        QVERIFY(library->setLibraryFilter({}, 0, 2, -1, LibraryFilter::CustomOrder));
        QCOMPARE(backend.moveLibraryPhoto(keys.last(), 0), QString());
        QVERIFY(f.settle());
        QCOMPARE(backend.createVirtualCopies({keys.first()}), 1);
        QVERIFY(f.settle());
        const auto shown = [&] {
            QStringList result;
            for (int row = 0; row < library->rowCount(); ++row)
                result.append(library->keyAt(row));
            return result;
        };
        const QStringList order = shown(), all = FilesFixture::keys(backend);
        QString copy;
        for (const auto &key : all)
            if (key != keys.first() && FilesFixture::path(backend, key) == FilesFixture::path(backend, keys.first()))
                copy = key;
        const auto before = TrashedFixture::contents(f.folder);
        QCOMPARE(backend.removePhotos({copy}), QString());
        QVERIFY(f.settle());

        QVERIFY(f.trashPhotos(keys));
        QCOMPARE(TrashedFixture::names(f.files()), trashed);
        QVERIFY(f.undoTrash());
        QCOMPARE(TrashedFixture::contents(f.folder), before);
        QVERIFY(TrashedFixture::contents(f.trashFolder).isEmpty());
        QCOMPARE(backend.undoFileOperation(), QString());
        QVERIFY(f.settle());
        QCOMPARE(FilesFixture::keys(backend), all);
        QCOMPARE(shown(), order);

        // Once more, with another file in the trash in place of the last.
        QCOMPARE(backend.removePhotos({copy}), QString());
        QVERIFY(f.settle());
        QVERIFY(f.trashPhotos(keys));
        const QString slot = f.files() + "/" + trashed.last();
        QVERIFY(QFile::remove(slot) && write(slot, "another file"));
        const auto trash = TrashedFixture::contents(f.trashFolder);
        const auto left = TrashedFixture::contents(f.folder);
        QSignalSpy finished(&backend, &Backend::fileOperationFinished);
        const QString refusal = backend.undoFileOperation();
        if (refusal.isEmpty())
            QVERIFY(finished.wait(10000));
        QCOMPARE(TrashedFixture::contents(f.trashFolder), trash);
        QCOMPARE(TrashedFixture::contents(f.folder), left);
        QVERIFY2(refusal.contains("replaced there by another file: “" + trashed.last() + "”"), qPrintable(refusal));
        QVERIFY(f.settle());
    }

    // Issue #298, U7 and V3: a trash with nothing left to undo goes. A copy whose original went for good with it
    // leaves the removal before, and the unrelated photos of that removal still come back with their edits.
    void undoGetsPastATrashThatIsGone() {
        TrashedFixture f;
        f.prepare();
        QVERIFY(!QTest::currentTestFailed());
        auto &backend = *f.backend;
        FilesFixture::open(backend, f.bKey);
        backend.adjust(Adjustments::Exposure, 100);
        backend.finishAdjustment();
        QVERIFY(f.settle());
        QCOMPARE(backend.removePhotos({f.cKey}), QString());
        QVERIFY(f.settle());
        QCOMPARE(backend.createVirtualCopies({f.aKey}), 1);
        QVERIFY(f.settle());
        QStringList copies = FilesFixture::keys(backend);
        copies.removeAll(f.aKey);
        copies.removeAll(f.bKey);
        QCOMPARE(copies.size(), 1);
        QCOMPARE(backend.removePhotos({copies.first(), f.bKey}), QString());
        QVERIFY(f.settle());
        QVERIFY(f.trashPhotos({f.aKey}));

        for (const auto &path : {f.files() + "/a.png", f.files() + "/a.xmp", f.info() + "/a.png.trashinfo",
                                 f.info() + "/a.xmp.trashinfo"})
            QVERIFY(QFile::remove(path));
        QString refusal = backend.undoFileOperation();
        QVERIFY2(refusal.contains("“a.png”, “a.xmp”") && refusal.contains("can't be undone any more"),
                 qPrintable(refusal));
        QCOMPARE(backend.fileUndo().value("kind").toString(), QString("remove"));
        QCOMPARE(backend.fileUndo().value("count").toInt(), 2);
        refusal = backend.undoFileOperation();
        QVERIFY2(refusal.contains("original is gone: “a.png” (") && refusal.contains("Undo again"), qPrintable(refusal));
        QVERIFY(FilesFixture::keys(backend).isEmpty());
        QCOMPARE(backend.fileUndo().value("count").toInt(), 1);
        QCOMPARE(backend.undoFileOperation(), QString());
        QCOMPARE(FilesFixture::keys(backend), QStringList{f.bKey});
        FilesFixture::open(backend, f.bKey);
        QCOMPARE(backend.values()[Adjustments::Exposure].toInt(), 100);
        QVERIFY(f.settle());
        QCOMPARE(backend.undoFileOperation(), QString());
        QCOMPARE(FilesFixture::keys(backend).size(), 2);
        QVERIFY(f.settle());

        // The removal of a copy alone goes with its original.
        QCOMPARE(backend.createVirtualCopies({f.bKey}), 1);
        QVERIFY(f.settle());
        copies = FilesFixture::keys(backend);
        copies.removeAll(f.bKey);
        copies.removeAll(f.cKey);
        QCOMPARE(copies.size(), 1);
        QCOMPARE(backend.removePhotos(copies), QString());
        QVERIFY(f.settle());
        QVERIFY(f.trashPhotos({f.bKey}));
        QVERIFY(QFile::remove(f.files() + "/b.png"));
        for (int step = 0; step < 2; ++step) {
            refusal = backend.undoFileOperation();
            QVERIFY2(refusal.contains("can't be undone any more"), qPrintable(refusal));
        }
        QCOMPARE(backend.fileUndo().value("kind").toString(), QString());
    }

    // Issue #298, V3: with several photos and the pair in one trash, those left keep their order, and the shared
    // sidecar comes back with the half of the pair that does.
    void undoBringsBackTheRestInOrder() {
        TrashedFixture f;
        f.prepare(true);
        QVERIFY(!QTest::currentTestFailed());
        const QString raw = FilesFixture::key(*f.backend, f.folder + "/pair.dng");
        const QString jpeg = FilesFixture::key(*f.backend, f.folder + "/pair.jpg");
        QVERIFY(f.trashPhotos({f.aKey, f.bKey, raw, jpeg}));
        QVERIFY(QFile::remove(f.files() + "/a.png") && QFile::remove(f.files() + "/pair.dng"));
        const QString refusal = f.backend->undoFileOperation();
        QVERIFY2(refusal.contains("“a.png”, “pair.dng”") && refusal.contains("photo is gone: “a.xmp”") &&
                     refusal.contains("Undo again"), qPrintable(refusal));
        QCOMPARE(f.backend->fileUndo().value("count").toInt(), 2);
        QVERIFY(f.undoTrash());
        QCOMPARE(TrashedFixture::names(f.folder), (QStringList{"b.png", "c.png", "pair.jpg", "pair.xmp"}));
        QCOMPARE(TrashedFixture::names(f.files()), QStringList{"a.xmp"});
        QCOMPARE(FilesFixture::keys(*f.backend), (QStringList{f.bKey, f.cKey, jpeg}));
    }

    // Issue #298: once a photo is gone for good, the undo steps before it still put theirs back in the order the
    // library and an album had.
    void undoKeepsTheOrderWithoutALostPhoto_data() {
        // Each step removes ("-") or trashes ("!") photos by letter: a, b, c, d, and e, and k, a copy of a.
        // "+" adds e to the album. a is then lost from the trash.
        QTest::addColumn<QStringList>("steps");
        QTest::newRow("removed before") << QStringList{"-b", "!a"};
        QTest::newRow("removed with a copy of the lost one") << QStringList{"-kb", "!a"};
        QTest::newRow("trashed together") << QStringList{"!ab"};
        QTest::newRow("several steps") << QStringList{"-d", "-b", "!ca"};
        QTest::newRow("several steps, with a copy") << QStringList{"-kc", "-d", "!b", "!a"};
        QTest::newRow("a photo added to the album since") << QStringList{"-b", "!ac", "+"};
        QTest::newRow("a photo added to the album between") << QStringList{"-b", "+", "!ac"};
    }
    void undoKeepsTheOrderWithoutALostPhoto() {
        QFETCH(QStringList, steps);
        TrashedFixture f;
        f.prepare(true);
        QVERIFY(!QTest::currentTestFailed());
        auto &backend = *f.backend;
        QMap<QChar, QString> keys{{'a', f.aKey}, {'b', f.bKey}, {'c', f.cKey},
                                  {'d', FilesFixture::key(backend, f.folder + "/pair.dng")},
                                  {'e', FilesFixture::key(backend, f.folder + "/pair.jpg")}};
        if (steps.first().contains('k')) {
            const QStringList known = FilesFixture::keys(backend);
            QCOMPARE(backend.createVirtualCopies({f.aKey}), 1);
            QVERIFY(f.settle());
            for (const auto &key : FilesFixture::keys(backend))
                if (!known.contains(key))
                    keys.insert('k', key);
        }
        backend.createAlbum("Picks");
        const QString album = backend.albums().last().toMap().value("id").toString();
        const auto add = [&](QChar letter) {
            backend.addPhotoToAlbum(album, backend.libraryModel()->sourceRowForKey(keys[letter]));
        };
        QStringList library = FilesFixture::keys(backend), picks;
        for (const QChar letter : QString("akbcd"))
            if (keys.contains(letter)) {
                add(letter);
                picks.append(keys[letter]);
            }
        QVERIFY(f.settle());
        QCOMPARE(FilesFixture::albumKeys(backend, "Picks"), picks);

        // Twice: with nothing lost, everything is back in its order; then without a and its copy.
        for (const bool lost : {false, true}) {
            for (const auto &step : std::as_const(steps)) {
                QStringList going;
                for (const QChar letter : step.mid(1))
                    going.append(keys[letter]);
                if (step.startsWith('+')) {
                    if (!picks.contains(keys['e'])) {
                        add('e');
                        picks.append(keys['e']);
                    }
                } else if (step.startsWith('-')) {
                    QCOMPARE(backend.removePhotos(going), QString());
                } else {
                    QVERIFY(f.trashPhotos(going));
                }
                QVERIFY(f.settle());
            }
            if (lost) {
                QVERIFY(QFile::remove(f.files() + "/a.png"));
                for (const QChar gone : QString("ak")) {
                    library.removeAll(keys.value(gone));
                    picks.removeAll(keys.value(gone));
                }
            }
            for (int press = 0; press < 10 && !backend.fileUndo().value("kind").toString().isEmpty(); ++press) {
                QSignalSpy finished(&backend, &Backend::fileOperationFinished);
                const bool trash = backend.fileUndo().value("kind").toString() == "delete";
                const QString refusal = backend.undoFileOperation();
                QVERIFY2(refusal.isEmpty() || lost, qPrintable(refusal));
                if (refusal.isEmpty() && trash)
                    QVERIFY(!finished.isEmpty() || finished.wait(10000));
                QVERIFY(f.settle());
            }
            QCOMPARE(backend.fileUndo().value("kind").toString(), QString());
            QCOMPARE(FilesFixture::keys(backend), library);
            QCOMPARE(FilesFixture::albumKeys(backend, "Picks"), picks);
            QVERIFY(f.settle());
        }
        // The order is saved too.
        f.backend.reset();
        f.backend = std::make_unique<Backend>();
        f.backend->openCatalog(f.catalog);
        QTRY_COMPARE(FilesFixture::keys(*f.backend), library);
        QCOMPARE(FilesFixture::albumKeys(*f.backend, "Picks"), picks);
        QTRY_VERIFY((f.backend->sourceReady() || f.backend->sourceMissing()) && !f.backend->catalogSaving());
    }

    // Issue #232, decision D1: an original that still has virtual copies isn't moved to the trash, and
    // the refusal says why; with the copies removed it is. A copy, or a missing original, has no file to
    // move.
    void refusesToTrashAnOriginalWithVirtualCopies() {
        FilesFixture f;
        Backend backend;
        backend.openCatalog(f.catalog, FilesFixture::urls({f.a, f.b}));
        QTRY_VERIFY(backend.photos().size() == 2 && backend.sourceReady() && !backend.busy());
        const QString a = FilesFixture::key(backend, f.a), b = FilesFixture::key(backend, f.b);
        FilesFixture::open(backend, a);
        QVERIFY(backend.createVirtualCopy());
        QTRY_VERIFY(backend.sourceReady() && backend.isVirtualCopy());
        const QString copy = backend.photoKey();
        QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog());
        const auto aBefore = fileState(f.a);

        const QString refusal = backend.deletePlan({a}).value("error").toString();
        QVERIFY2(refusal.contains("a.png") && refusal.contains("virtual copies (1)") &&
                     refusal.contains("Remove them from the catalog first"),
                 qPrintable(refusal));
        QCOMPARE(startTrash(backend, {a}), refusal);
        QVERIFY(!backend.catalogTransfer());
        QVERIFY(backend.deletePlan({copy}).value("error").toString().contains("virtual copy"));
        QVERIFY(!startTrash(backend, {copy}).isEmpty());
        QCOMPARE(backend.photos().size(), 3);
        QCOMPARE(fileState(f.a), aBefore);
        QVERIFY(f.trash.trashedFiles().isEmpty());

        QCOMPARE(backend.removePhotos({copy}), QString());
        QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog());
        QCOMPARE(backend.deletePlan({a}).value("error").toString(), QString());
        QSignalSpy finished(&backend, &Backend::fileOperationFinished);
        QCOMPARE(startTrash(backend, {a}), QString());
        QVERIFY(finished.wait(10000));
        QCOMPARE(f.trash.trashedFiles(), QStringList{"a.png"});
        QCOMPARE(FilesFixture::keys(backend), QStringList{b});
        QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog());

        // A missing original has nothing to move.
        QVERIFY(QFile::rename(f.b, f.dir.filePath("away.png")));
        QVERIFY(backend.deletePlan({b}).value("error").toString().contains("isn't at its saved location"));
        QVERIFY(!startTrash(backend, {b}).isEmpty());
        QCOMPARE(f.trash.trashedFiles(), QStringList{"a.png"});
        QTRY_VERIFY(!backend.catalogSaving());
    }

    // Issue #232, acceptance 3: renaming a photo moves its file and sidecar, and every photo of the
    // file, keeping the id, edits, history, albums, and offline preview across a restart. A name taken
    // on disk or used by a cataloged original, even a missing one, is refused and nothing is overwritten.
    void renamesPhotos() {
        FilesFixture f;
        FilesFixture::Scene scene;
        const QString missing = f.folder + "/c.png";
        const QString taken = f.folder + "/taken.png";
        const QString renamed = f.folder + "/renamed.png";
        const QString renamedSidecar = f.folder + "/renamed.xmp";
        FileState aBefore, sidecarBefore;
        QByteArray fingerprint;
        {
            Backend backend;
            f.prepare(backend, scene, true);
            QVERIFY(!QTest::currentTestFailed());
            QImage image(40, 20, QImage::Format_RGB32);
            image.fill(Qt::red);
            QVERIFY(image.save(missing));
            backend.importPhotos(FilesFixture::urls({missing}));
            QTRY_VERIFY(backend.photos().size() == 4 && !backend.busy());
            QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog());
            QVERIFY(QFile::rename(missing, f.dir.filePath("c-away.png")));
            QVERIFY(write(taken, "not a photo"));
            QVERIFY(write(f.folder + "/blocked.xmp", "someone else's sidecar"));
            aBefore = fileState(f.a);
            sidecarBefore = fileState(f.sidecar);
            fingerprint = readOfflinePreview(f.catalog, scene.a).fingerprint;
            QVERIFY(!fingerprint.isEmpty());
            const QStringList before = QDir(f.folder).entryList(QDir::Files);

            for (const auto &[name, reason] : std::initializer_list<std::pair<QString, QString>>{
                     {"taken.png", "already taken"}, {"c.png", "another photo in the catalog"},
                     {"C.PNG", "another photo in the catalog"}, {"blocked.png", "sidecar name"},
                     {"a.jpg", "extension"}, {"sub/a.png", "“/”"}, {" a2.png", "spaces"}, {"", "“/”"},
                     {"a.png", "already has this name"}, {".png", "extension"}}) {
                const QString refusal = backend.renamePhoto(scene.a, name);
                QVERIFY2(refusal.contains(reason), qPrintable(name + ": " + refusal));
            }
            QVERIFY(!backend.catalogTransfer());
            QCOMPARE(QDir(f.folder).entryList(QDir::Files), before);
            QCOMPARE(fileState(taken).bytes, QByteArray("not a photo"));
            QCOMPARE(fileState(f.a), aBefore);
            QVERIFY(!backend.renamePhoto("unknown", "x.png").isEmpty());

            QSignalSpy finished(&backend, &Backend::fileOperationFinished);
            QCOMPARE(backend.renamePhoto(scene.copy, "renamed.png"), QString());
            QVERIFY(finished.wait(10000));
            QCOMPARE(finished.first().at(0).toString(), QString("rename"));
            QCOMPARE(finished.first().at(1).toString(), QString());
            QVERIFY(!QFileInfo::exists(f.a) && !QFileInfo::exists(f.sidecar));
            QCOMPARE(fileState(renamed), aBefore);
            QCOMPARE(fileState(renamedSidecar), sidecarBefore);
            QCOMPARE(FilesFixture::path(backend, scene.a), renamed);
            QCOMPARE(FilesFixture::path(backend, scene.copy), renamed);
            QCOMPARE(fileState(taken).bytes, QByteArray("not a photo"));
            FilesFixture::open(backend, scene.a);
            QVERIFY(backend.sourceReady());
            QTRY_VERIFY(!backend.catalogSaving());
            QVERIFY(backend.catalogSaveError().isEmpty());
        }
        QCOMPARE(f.rows("photos", scene.a), 1);
        Backend backend;
        backend.openCatalog(f.catalog);
        QTRY_VERIFY(backend.sourceReady() || backend.sourceMissing());
        f.checkScene(backend, scene, renamed);
        QVERIFY(!QTest::currentTestFailed());
        QCOMPARE(FilesFixture::path(backend, scene.copy), renamed);
        // The offline preview is the photo's, by id, so it is still there for the renamed file.
        const auto preview = readOfflinePreview(f.catalog, scene.a);
        QCOMPARE(preview.fingerprint, fingerprint);
        QVERIFY(!preview.image.isNull());
        QCOMPARE(fileState(renamed), aBefore);
        QCOMPARE(fileState(renamedSidecar), sidecarBefore);
        QTRY_VERIFY(!backend.catalogSaving());
    }

    // Issue #232, acceptance 3: creating, renaming, and moving a folder from the library's folders moves
    // every cataloged photo in it with its sidecar, keeping ids, edits, history, albums, and offline
    // previews across a restart. A name taken on disk or used by a cataloged photo, even a missing one,
    // is refused and nothing is overwritten.
    void managesFolders() {
        FilesFixture f;
        FilesFixture::Scene scene;
        const QString photos = f.dir.filePath("photos");
        const QString nested = f.folder + "/sub/n.png";
        const QString gone = photos + "/old/g.png";
        FileState aBefore, sidecarBefore, nestedBefore;
        QByteArray fingerprint;
        QString nestedKey;
        const QString renamed = photos + "/trip 2026";
        const QString moved = photos + "/2026/trip 2026";
        {
            Backend backend;
            f.prepare(backend, scene, true);
            QVERIFY(!QTest::currentTestFailed());
            QImage image(40, 20, QImage::Format_RGB32);
            image.fill(Qt::red);
            QVERIFY(QDir().mkpath(QFileInfo(nested).absolutePath()) && QDir().mkpath(QFileInfo(gone).absolutePath()));
            QVERIFY(image.save(nested));
            // Another picture, which import wouldn't skip as a duplicate.
            image.fill(Qt::yellow);
            QVERIFY(image.save(gone));
            backend.importPhotos(FilesFixture::urls({nested, gone}));
            QTRY_VERIFY(backend.photos().size() == 5 && !backend.busy());
            QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog());
            nestedKey = FilesFixture::key(backend, nested);
            // The folder "old" goes away with its photo, which stays in the catalog, missing.
            QVERIFY(QDir().rename(photos + "/old", f.dir.filePath("old-away")));
            QVERIFY(QDir().mkpath(photos + "/other"));
            aBefore = fileState(f.a);
            sidecarBefore = fileState(f.sidecar);
            nestedBefore = fileState(nested);
            fingerprint = readOfflinePreview(f.catalog, scene.a).fingerprint;
            QVERIFY(!fingerprint.isEmpty());
            auto *library = backend.libraryModel();
            QVERIFY(library->folders().contains(f.folder));

            // A new folder: refused where the name is taken or recorded, made otherwise and listed.
            QVERIFY(backend.createFolder(photos, "other").contains("already taken"));
            QVERIFY(backend.createFolder(photos, "old").contains("Photos in the catalog"));
            QVERIFY(backend.createFolder(photos, "a/b").contains("“/”"));
            QVERIFY(!backend.createFolder("relative", "x").isEmpty());
            QVERIFY(!QFileInfo::exists(photos + "/old"));
            QCOMPARE(backend.createFolder(photos, "2026"), QString());
            QVERIFY(QFileInfo(photos + "/2026").isDir());
            QVERIFY(library->folders().contains(photos + "/2026"));
            QVERIFY(backend.createFolder(photos, "2026").contains("already taken"));

            // Renaming: refused for a taken or recorded name, or a folder the library doesn't list.
            library->setFolder(f.folder);
            QVERIFY(backend.renameFolder(f.folder, "other").contains("already taken"));
            QVERIFY(backend.renameFolder(f.folder, "old").contains("Photos in the catalog"));
            QVERIFY(backend.renameFolder(f.folder, "in").contains("already has this name"));
            QVERIFY(backend.renameFolder(f.folder, "x/y").contains("“/”"));
            QVERIFY(!backend.renameFolder(photos, "elsewhere").isEmpty());
            QVERIFY(!backend.catalogTransfer());
            QCOMPARE(fileState(f.a), aBefore);
            QSignalSpy finished(&backend, &Backend::fileOperationFinished);
            QCOMPARE(backend.renameFolder(f.folder, "trip 2026"), QString());
            QVERIFY(finished.wait(10000));
            QCOMPARE(finished.first().at(0).toString(), QString("renameFolder"));
            QCOMPARE(finished.first().at(1).toString(), QString());
            QVERIFY(!QFileInfo::exists(f.folder));
            QCOMPARE(fileState(renamed + "/a.png"), aBefore);
            QCOMPARE(fileState(renamed + "/a.xmp"), sidecarBefore);
            QCOMPARE(fileState(renamed + "/sub/n.png"), nestedBefore);
            QCOMPARE(FilesFixture::path(backend, scene.a), renamed + "/a.png");
            QCOMPARE(FilesFixture::path(backend, scene.copy), renamed + "/a.png");
            QCOMPARE(FilesFixture::path(backend, nestedKey), renamed + "/sub/n.png");
            QCOMPARE(FilesFixture::path(backend, FilesFixture::key(backend, gone)), gone);
            // The library keeps showing the folder under its new name.
            QCOMPARE(library->folder(), renamed);
            QVERIFY(!library->folders().contains(f.folder));
            QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog());

            // Moving: the targets leave out the folder, what's inside it, and where it already is.
            const QStringList targets = backend.folderMoveTargets(renamed);
            QVERIFY(targets.contains(photos + "/2026"));
            QVERIFY(!targets.contains(renamed) && !targets.contains(renamed + "/sub") && !targets.contains(photos));
            QVERIFY(backend.moveFolder(renamed, renamed + "/sub").contains("into itself"));
            QVERIFY(backend.moveFolder(renamed, photos).contains("already there"));
            QVERIFY(QDir().mkpath(photos + "/other/trip 2026"));
            QVERIFY(backend.moveFolder(renamed, photos + "/other").contains("already taken"));
            QVERIFY(!backend.moveFolder(renamed, photos + "/nowhere").isEmpty());
            QCOMPARE(fileState(renamed + "/a.png"), aBefore);
            finished.clear();
            QCOMPARE(backend.moveFolder(renamed, photos + "/2026"), QString());
            QVERIFY(finished.wait(10000));
            QCOMPARE(finished.first().at(0).toString(), QString("moveFolder"));
            QCOMPARE(finished.first().at(1).toString(), QString());
            QVERIFY(!QFileInfo::exists(renamed));
            QCOMPARE(fileState(moved + "/a.png"), aBefore);
            QCOMPARE(fileState(moved + "/a.xmp"), sidecarBefore);
            QCOMPARE(fileState(moved + "/sub/n.png"), nestedBefore);
            QCOMPARE(FilesFixture::path(backend, scene.a), moved + "/a.png");
            QCOMPARE(library->folder(), moved);
            FilesFixture::open(backend, scene.a);
            QVERIFY(backend.sourceReady());
            QTRY_VERIFY(!backend.catalogSaving());
            QVERIFY(backend.catalogSaveError().isEmpty());
        }
        QCOMPARE(f.rows("photos", scene.a), 1);
        Backend backend;
        backend.openCatalog(f.catalog);
        QTRY_VERIFY(backend.sourceReady() || backend.sourceMissing());
        QCOMPARE(FilesFixture::path(backend, nestedKey), moved + "/sub/n.png");
        QCOMPARE(FilesFixture::path(backend, scene.copy), moved + "/a.png");
        QVERIFY(backend.libraryModel()->folders().contains(moved));
        const auto preview = readOfflinePreview(f.catalog, scene.a);
        QCOMPARE(preview.fingerprint, fingerprint);
        QVERIFY(!preview.image.isNull());
        // The remaining checks of the scene, with a in its new place; the extra photos come after.
        QCOMPARE(FilesFixture::keys(backend).mid(0, 3), (QStringList{scene.a, scene.b, scene.copy}));
        FilesFixture::open(backend, scene.a);
        QVERIFY(backend.sourceReady());
        QCOMPARE(backend.values()[Adjustments::Exposure].toInt(), 100);
        QCOMPARE(backend.historySteps().size(), 3);
        QCOMPARE(backend.snapshots().size(), 1);
        QCOMPARE(backend.keywords(), QStringList{"sea"});
        QCOMPARE(FilesFixture::albumKeys(backend, "Picks"), (QStringList{scene.b, scene.a, scene.copy}));
        QCOMPARE(backend.photoStack(backend.libraryModel()->sourceRowForKey(scene.a)).value("size").toInt(), 2);
        QTRY_VERIFY(!backend.catalogSaving());
    }
};

QTEST_MAIN(EditorTests)
#include "editor_tests.moc"
