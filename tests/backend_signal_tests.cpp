// Guards the order of Backend's signals across a scripted session, so splitting Backend into parts
// (issue #85) can't silently reorder what QML observes.
//
// Every Backend signal is recorded with its arguments, step by step, and compared with
// fixtures/backend_signals.txt, which was captured from the code before the split. Each step waits until
// the backend is idle. Catalog saves are held on their worker until the step's other signals are recorded,
// then released; what the saves emit from then on is recorded after `saved:`. A save finishing mid-step
// would otherwise start the next queued save early and reorder the step's signals (issue #180).
//
// To update the fixture after an intended change: PHOTOLAB_UPDATE_SIGNAL_FIXTURE=1 build/photolab_backend_signal_tests
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMetaMethod>
#include <QQuickStyle>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QThreadPool>
#include <QUuid>
#include <QTemporaryDir>
#include <QtTest>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

#include "editor/backend.h"
#include "editor/catalogsession.h"
#include "editor/fingerprintcache.h"
#include "test_helpers.h"

class SignalRecorder : public QObject {
    Q_OBJECT
public:
    explicit SignalRecorder(Backend &backend) {
        const QMetaObject &meta = Backend::staticMetaObject;
        const QMetaMethod record = metaObject()->method(metaObject()->indexOfSlot("record()"));
        for (int i = meta.methodOffset(); i < meta.methodCount(); ++i) {
            const QMetaMethod signal = meta.method(i);
            if (signal.methodType() != QMetaMethod::Signal)
                continue;
            m_signals.append(QString::fromLatin1(signal.name()));
            // A preview render finishes on its worker's time, and edits made while one runs coalesce
            // into the next (issue #244), so how many there are isn't part of the order recorded; each
            // step waits for them to finish. The editor tests cover previewChanged.
            if (signal.name() == "previewChanged")
                continue;
            // The spy connects first, so its arguments are ready when record() runs.
            m_spies[i] = std::make_shared<QSignalSpy>(&backend, signal);
            connect(&backend, signal, this, record);
        }
    }

    QStringList signalNames() const { return m_signals; }

    // The signals since the last call, in order.
    QString take() { return std::exchange(m_events, {}).join(' '); }

public slots:
    void record() {
        const int index = senderSignalIndex();
        const QMetaMethod signal = Backend::staticMetaObject.method(index);
        auto &spy = *m_spies.value(index);
        QString event = QString::fromLatin1(signal.name());
        QStringList arguments;
        for (const auto &argument : spy.takeLast())
            arguments.append(describe(argument));
        if (!arguments.isEmpty())
            event += '(' + arguments.join(',') + ')';
        m_events.append(event);
    }

private:
    static QString describe(const QVariant &value) {
        // A photo ID is new in every run.
        if (value.metaType() == QMetaType::fromType<QString>() && !QUuid::fromString(value.toString()).isNull())
            return QStringLiteral("<id>");
        if (value.metaType() == QMetaType::fromType<QString>())
            return QFileInfo(value.toString()).fileName();
        if (value.metaType() == QMetaType::fromType<QUrl>())
            return value.toUrl().fileName();
        if (value.metaType() == QMetaType::fromType<QVariantList>())
            return QString::number(value.toList().size());
        if (value.metaType() == QMetaType::fromType<QList<QUrl>>())
            return QString::number(value.value<QList<QUrl>>().size());
        return value.toString();
    }

    QHash<int, std::shared_ptr<QSignalSpy>> m_spies;
    QStringList m_signals;
    QStringList m_events;
};

// Holds catalog save workers while closed.
class SaveGate {
public:
    void pass() {
        std::unique_lock lock(m_mutex);
        m_changed.wait(lock, [this] { return m_open; });
    }
    void setOpen(bool open) {
        {
            std::lock_guard lock(m_mutex);
            m_open = open;
        }
        m_changed.notify_all();
    }

private:
    std::mutex m_mutex;
    std::condition_variable m_changed;
    bool m_open = false;
};

class BackendSignalTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { QQuickStyle::setStyle("Material"); }

    void recordsEverySignal() {
        Backend backend;
        SignalRecorder recorder(backend);
        const QStringList expected{"changed", "cameraProfilesChanged", "looksChanged", "lookAdded", "cameraProfileAdded", "exportPresetsChanged", "editPresetsChanged", "editPresetFileFinished", "photoCullingChanged", "albumsChanged", "compareChanged", "sideChanged", "cropPreviewChanged",
                                   "detailChanged", "busyChanged", "thumbnailChanged", "catalogChanged",
                                   "catalogAvailabilityChanged", "importDuplicatesSkipped", "importSidecarNotes",
                                   "importDestinationSelected", "importFolderScanned", "copyImportChanged",
                                   "copyImportFinished", "importSelectionReady", "catalogRestoreSelected",
                                   "catalogRestored", "statusChanged", "pickerFailed", "metadataChanged",
                                   "sidecarWriteFinished", "sidecarWritingChanged", "batchExportChanged",
                                   "batchExportFinished", "autoMasksChanged", "autoMaskSelected",
                                   "fileUndoChanged", "fileOperationFinished", "metadataPresetsChanged",
                                   "watchFoldersChanged", "watchFolderSelected", "catalogSwitched",
                                   "catalogSettingsChanged", "scheduledBackupFinished", "backupFolderSelected",
                                   "previewChanged", "overlayChanged"};
        QCOMPARE(recorder.signalNames(), expected);
    }

    void keepsSignalOrderAcrossASession() {
        // The scenario writes files and verifies them at once, so trust stamps without the settle window.
        fingerprint_testing::setSettleSeconds(0);
        const auto restore = qScopeGuard([] { fingerprint_testing::setSettleSeconds(2); });

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto catalog = dir.filePath("catalog.sqlite3");
        const auto backup = dir.filePath("backup.sqlite3");
        const QStringList colors{"cyan", "red", "green", "blue"};
        QStringList paths;
        for (const auto &color : colors) {
            QImage image(40, 24, QImage::Format_RGB32);
            image.fill(QColor::fromString(color));
            paths.append(dir.filePath(color + ".png"));
            QVERIFY(image.save(paths.last()));
        }
        const auto moved = dir.filePath("moved.png");
        {
            Backend setup;
            setup.openCatalog(catalog, {QUrl::fromLocalFile(paths[0]), QUrl::fromLocalFile(paths[1]),
                                        QUrl::fromLocalFile(paths[2])});
            QTRY_VERIFY(setup.sourceReady() && !setup.busy() && !setup.catalogSaving());
            QCOMPARE(setup.photoModel()->rowCount(), 3);
        }

        Backend backend;
        SignalRecorder recorder(backend);
        photolab_test::CatalogTestPicker picker;
        backend.setPicker(&picker);
        QStringList actual;
        // A held save occupies a pool thread, so keep one spare for the work the step waits on.
        QThreadPool::globalInstance()->setMaxThreadCount(QThreadPool::globalInstance()->maxThreadCount() + 1);
        auto gate = std::make_shared<SaveGate>();
        catalog_session_testing::setSaveHook([gate] { gate->pass(); });
        const auto releaseSaves = qScopeGuard([gate] {
            gate->setOpen(true);
            catalog_session_testing::setSaveHook({});
        });
        const auto idle = [&] { return !backend.busy() && !backend.catalogTransfer() && !backend.previewRendering(); };
        // Waits for the step's condition, lets late events arrive, and records the step; then lets its
        // saves finish and records what they emit.
        const auto step = [&](const QString &name, const std::function<bool()> &done) {
            if (!QTest::qWaitFor([&] { return done() && idle(); }, 10000))
                return false;
            QTest::qWait(30);
            if (!done() || !idle())
                return false;
            QString line = recorder.take();
            gate->setOpen(true);
            const bool saved = QTest::qWaitFor([&] { return !backend.catalogSaving(); }, 10000);
            gate->setOpen(false);
            if (!saved || !done() || !idle())
                return false;
            if (const QString afterSaves = recorder.take(); !afterSaves.isEmpty())
                line += (line.isEmpty() ? "" : " ") + QStringLiteral("| saved: ") + afterSaves;
            actual.append(name + ": " + line);
            return true;
        };
        const auto always = [] { return true; };

        backend.openCatalog(catalog);
        // Photos are identified by key (their catalog id), not by file.
        const auto key = [&](const QString &path) { return photolab_test::photoKey(backend.photoModel(), path); };
        QVERIFY(step("open", [&] { return backend.sourceReady() && backend.selected() == 0; }));

        backend.select(1);
        QVERIFY(step("select", [&] { return backend.sourceReady() && backend.selected() == 1; }));

        backend.adjust(Adjustments::Exposure, 10);
        backend.adjust(Adjustments::Exposure, 20);
        backend.adjust(Adjustments::Exposure, 30);
        backend.finishAdjustment();
        QVERIFY(step("drag", always));
        QVERIFY(backend.canUndo());

        backend.adjust(Adjustments::Vignette, -40);
        backend.finishAdjustment();
        QVERIFY(step("effect", always));

        backend.undo();
        QVERIFY(step("undo", always));
        backend.redo();
        QVERIFY(step("redo", always));
        backend.rotate(true);
        QVERIFY(step("rotate", always));
        backend.applyCrop(QRectF(0.1, 0.1, 0.5, 0.5));
        QVERIFY(step("crop", always));

        backend.setDetailZoom(true, false);
        QVERIFY(step("detail-on", [&] { return backend.detailReady(); }));
        backend.setDetailZoom(false, false);
        QVERIFY(step("detail-off", always));

        backend.setCompareKeys({key(paths[0]), key(paths[1])});
        QVERIFY(step("compare", [&] { return !backend.compareLoading(); }));

        backend.requestThumbnail(key(paths[2]));
        QVERIFY(step("thumbnail", [&] { return !backend.thumbnail(2).isNull(); }));
        backend.requestThumbnail(key(paths[1]));
        QVERIFY(step("thumbnail-selected", [&] { return !backend.thumbnail(1).isNull(); }));
        backend.releaseThumbnail(key(paths[2]));
        backend.releaseThumbnail(key(paths[1]));
        QVERIFY(step("thumbnail-release", always));

        backend.createAlbum("Trip");
        QVERIFY(step("album-create", always));
        const auto albums = backend.albums();
        QString album;
        for (const auto &entry : albums) {
            if (entry.toMap().value("name") == "Trip")
                album = entry.toMap().value("id").toString();
        }
        QVERIFY(!album.isEmpty());
        backend.addPhotoToAlbum(album, 0);
        QVERIFY(step("album-add", always));
        backend.selectAlbum(album);
        QVERIFY(step("album-select", always));
        backend.removePhotoFromAlbum(album, 0);
        QVERIFY(step("album-remove", always));
        backend.selectAlbum({});
        QVERIFY(step("album-leave", always));

        QVERIFY(backend.canCreateStack({key(paths[0]), key(paths[2])}));
        QCOMPARE(backend.createStack({key(paths[2]), key(paths[0])}), key(paths[0]));
        QVERIFY(step("stack-create", always));
        const QString stack = backend.photoStack(0).value("id").toString();
        QVERIFY(!stack.isEmpty());
        backend.toggleStack(stack);
        QVERIFY(step("stack-toggle", always));
        backend.unstack(stack);
        QVERIFY(step("stack-unstack", always));

        backend.setPhotoCulling(0, 3, 1, 2);
        QVERIFY(step("culling", always));
        backend.toggleQuickCollection(0);
        QVERIFY(step("quick-collection", always));

        backend.importPhotos({QUrl::fromLocalFile(paths[3])});
        QVERIFY(step("import", [&] { return backend.photoModel()->rowCount() == 4 && backend.sourceReady(); }));
        QCOMPARE(backend.selected(), 3);

        backend.select(1);
        QVERIFY(step("select-again", [&] { return backend.sourceReady() && backend.selected() == 1; }));

        backend.createCatalogBackup(QUrl::fromLocalFile(backup));
        QVERIFY(step("backup", always));
        QVERIFY(QFileInfo::exists(backup));

        backend.adjust(Adjustments::Contrast, 15);
        backend.finishAdjustment();
        QVERIFY(step("edit-after-backup", always));

        backend.restoreCatalogBackup(QUrl::fromLocalFile(backup));
        QVERIFY(step("restore", [&] { return backend.sourceReady(); }));
        QVERIFY(backend.catalogTransferError().isEmpty());

        QVERIFY(QFile::rename(paths[2], moved));
        backend.select(2);
        QVERIFY(step("missing", [&] { return backend.sourceMissing() && backend.selected() == 2; }));

        backend.retrySource();
        QVERIFY(step("retry-missing", [&] { return backend.sourceMissing(); }));

        backend.relinkOriginal(QUrl::fromLocalFile(moved));
        QVERIFY(step("relink", [&] { return backend.sourceReady(); }));
        QVERIFY(backend.catalogTransferError().isEmpty());

        backend.exportPhoto(QUrl::fromLocalFile(dir.filePath("export.png")));
        QVERIFY(step("export", always));
        QVERIFY(QFileInfo::exists(dir.filePath("export.png")));

        // red.png rewritten in place at the same size while not selected, so it isn't watched.
        {
            QImage image(40, 24, QImage::Format_RGB32);
            image.fill(QColor::fromString("darkred"));
            QVERIFY(image.save(paths[1]));
        }
        backend.select(1);
        QVERIFY(step("changed-source", [&] { return backend.sourceChanged() && backend.selected() == 1; }));
        backend.acceptChangedSource();
        QVERIFY(step("accept-changed", [&] { return backend.sourceReady(); }));
        QVERIFY(backend.catalogTransferError().isEmpty());

        // Import pickers, copy import, and folder scans. The source folder holds a new photo, a byte copy of
        // cyan.png under another name, and a photo kept for the cancelled copy import.
        QVERIFY(QDir(dir.path()).mkpath("source") && QDir(dir.path()).mkpath("copies") &&
                QDir(dir.path()).mkpath("empty"));
        const auto copies = dir.filePath("copies");
        const auto yellow = dir.filePath("source/yellow.png");
        const auto duplicate = dir.filePath("source/cyan-again.png");
        const auto purple = dir.filePath("source/purple.png");
        {
            QImage image(40, 24, QImage::Format_RGB32);
            image.fill(QColor::fromString("yellow"));
            QVERIFY(image.save(yellow));
            image.fill(QColor::fromString("purple"));
            QVERIFY(image.save(purple));
            QVERIFY(QFile::copy(paths[0], duplicate));
        }

        backend.chooseImportDestination();
        QCOMPARE(picker.destinationRequests, 1);
        emit picker.importDestinationSelected(QUrl("https://example.com/remote"));
        emit picker.importDestinationSelected(QUrl::fromLocalFile(copies));
        QVERIFY(step("import-destination", always));

        backend.importCopies({QUrl::fromLocalFile(yellow)}, dir.filePath("absent"));
        backend.importCopies({QUrl::fromLocalFile(yellow)}, copies, "a/b");
        QVERIFY(step("copy-import-invalid", always));

        backend.importCopies({QUrl::fromLocalFile(yellow), QUrl::fromLocalFile(duplicate)}, copies);
        QVERIFY(step("copy-import", [&] {
            return backend.photoModel()->rowCount() == 5 && backend.sourceReady() && !backend.copyImportActive();
        }));
        QCOMPARE(backend.selected(), 4);
        QVERIFY(QFileInfo::exists(QDir(copies).filePath("yellow.png")));

        // Cancels as the copy import starts, before its worker can run.
        auto cancel = connect(&backend, &Backend::copyImportChanged, &backend, [&] {
            if (backend.copyImportActive() && !backend.copyImportCancelling())
                backend.cancelCopyImport();
        });
        backend.importCopies({QUrl::fromLocalFile(purple)}, copies);
        disconnect(cancel);
        QVERIFY(step("copy-import-cancelled", [&] { return !backend.copyImportActive(); }));
        QCOMPARE(backend.photoModel()->rowCount(), 5);
        QVERIFY(!QFileInfo::exists(QDir(copies).filePath("purple.png")));

        emit picker.importFolderSelected(QUrl::fromLocalFile(dir.filePath("source")));
        QVERIFY(step("folder-scan", always));
        emit picker.importFolderSelected(QUrl::fromLocalFile(dir.filePath("empty")));
        QVERIFY(step("folder-scan-empty", always));

        emit picker.openSelected({QUrl::fromLocalFile(purple), QUrl::fromLocalFile(yellow)});
        QVERIFY(step("import-selection", always));
        emit picker.catalogBackupSourceSelected(QUrl::fromLocalFile(backup));
        QVERIFY(step("restore-selection", always));
        emit picker.failed("Portal unavailable");
        QVERIFY(step("picker-failed", always));

        // The edit session's remaining paths: reset, failed and refused exports, a failed detail render, and
        // a compare pair replaced while its worker runs. copies/yellow.png is selected.
        QCOMPARE(backend.selected(), 4);
        backend.adjust(Adjustments::Exposure, 25);
        backend.finishAdjustment();
        QVERIFY(step("edit-before-reset", always));
        backend.reset();
        QVERIFY(step("reset", always));
        QVERIFY(backend.values().value(Adjustments::Exposure).toInt() == 0);
        backend.reset();
        QVERIFY(step("reset-unchanged", always));

        backend.exportPhoto(QUrl::fromLocalFile(paths[0]));
        QVERIFY(step("export-over-photo", always));
        backend.exportPhoto(QUrl::fromLocalFile(dir.filePath("absent/export.png")));
        QVERIFY(step("export-failure", always));
        backend.exportCurrent();
        emit picker.exportSelected(QUrl::fromLocalFile(dir.filePath("picked.png")));
        QVERIFY(step("export-picked", always));
        QVERIFY(QFileInfo::exists(dir.filePath("picked.png")));
        backend.exportCurrent();
        backend.select(0);
        QVERIFY(step("select-before-export", [&] { return backend.sourceReady() && backend.selected() == 0; }));
        emit picker.exportSelected(QUrl::fromLocalFile(dir.filePath("stale.png")));
        QVERIFY(step("export-stale-selection", always));
        QVERIFY(!QFileInfo::exists(dir.filePath("stale.png")));
        backend.select(4);
        QVERIFY(step("select-copy", [&] { return backend.sourceReady() && backend.selected() == 4; }));

        // Renaming the folder hides the original without touching the watched file, so only the detail
        // render notices.
        QVERIFY(QDir(dir.path()).rename("copies", "copies-away"));
        backend.setDetailZoom(true, true);
        QVERIFY(step("detail-failure", [&] { return backend.detailFailed(); }));
        QVERIFY(!backend.detailReady());
        QVERIFY(QDir(dir.path()).rename("copies-away", "copies"));
        backend.setDetailZoom(false, false);
        QVERIFY(step("detail-failure-off", [&] { return !backend.detailFailed(); }));

        backend.setCompareKeys({key(paths[0]), key(paths[1])});
        QVERIFY(step("compare-again", [&] { return !backend.compareLoading(); }));
        backend.setCompareKeys({key(paths[0]), key(paths[1])});
        QVERIFY(step("compare-same", always));
        backend.setCompareKeys({key(paths[0]), key(moved)});
        backend.setCompareKeys({key(moved), key(paths[3])});
        QVERIFY(step("compare-stale", [&] { return !backend.compareLoading(); }));
        QVERIFY(backend.comparePreviewAvailable(0) && backend.comparePreviewAvailable(1));
        backend.setCompareKeys({key(paths[0])});
        QVERIFY(step("compare-clear", always));

        // Metadata. Import cached cyan.png's source metadata, so selecting it reads nothing and reports
        // the new photo through changed alone. An edit emits metadataChanged and saves once; repeating it
        // and an invalid capture time change nothing.
        backend.select(0);
        QVERIFY(step("metadata-select", [&] {
            return backend.sourceReady() && backend.selected() == 0 && !backend.metadataReading();
        }));
        QVERIFY(backend.sourceMetadata().value("cached").toBool());
        QCOMPARE(backend.setMetadataField("title", "  Harbour  "), QString());
        QCOMPARE(backend.setMetadataField("title", "Harbour"), QString());
        QCOMPARE(backend.setMetadataField("captureOverride", "yesterday"), QString("invalid"));
        QVERIFY(step("metadata-edit", always));
        QCOMPARE(backend.metadata().value("title").toString(), QString("Harbour"));

        // Keywords: adding several at once and removing one each emit metadataChanged and queue a save; a
        // repeat in another case and removing a keyword the photo lacks change nothing.
        QCOMPARE(backend.addKeyword("Beach, Harbour"), QString());
        QCOMPARE(backend.addKeyword("BEACH"), QString());
        QCOMPARE(backend.removeKeyword("Sunset"), QString());
        QCOMPARE(backend.removeKeyword("harbour"), QString());
        QVERIFY(step("keyword-edit", always));
        QCOMPARE(backend.keywords(), QStringList{"Beach"});

        // Sidecars on import: a malformed one and a photo beside two differing ones are noted once, after
        // the duplicate count; the photos import either way.
        QStringList sidecarPhotos;
        for (const QString color : {"orange", "navy"}) {
            QImage image(40, 24, QImage::Format_RGB32);
            image.fill(QColor::fromString(color));
            sidecarPhotos.append(dir.filePath(color + ".png"));
            QVERIFY(image.save(sidecarPhotos.last()));
        }
        const QByteArray minimal = "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF "
                                   "xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\"><rdf:Description "
                                   "rdf:about=\"\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\"><dc:subject><rdf:Bag>"
                                   "<rdf:li>%1</rdf:li></rdf:Bag></dc:subject></rdf:Description></rdf:RDF></x:xmpmeta>";
        QVERIFY(photolab_test::write(dir.filePath("orange.xmp"), "<x:xmpmeta><unclosed></x:xmpmeta>"));
        QVERIFY(photolab_test::write(dir.filePath("navy.xmp"), QString(minimal).arg("Sun").toUtf8()));
        QVERIFY(photolab_test::write(dir.filePath("navy.png.xmp"), QString(minimal).arg("Moon").toUtf8()));
        const int rows = backend.photoModel()->rowCount();
        backend.importPhotos({QUrl::fromLocalFile(sidecarPhotos[0]), QUrl::fromLocalFile(sidecarPhotos[1])});
        QVERIFY(step("sidecar-import", [&] { return backend.photoModel()->rowCount() == rows + 2 && backend.sourceReady(); }));
        QCOMPARE(backend.keywords(), QStringList{});
        backend.select(rows + 1);
        QVERIFY(step("sidecar-select", [&] { return backend.sourceReady() && backend.selected() == rows + 1; }));
        QCOMPARE(backend.keywords(), QStringList{"Sun"});
        QCOMPARE(backend.metadata().value("sidecarName").toString(), QString("navy.xmp"));

        // Writing the sidecar emits metadataChanged and saves the new stamp; a conflict emits it without
        // a save; loading the sidecar emits it and saves.
        QCOMPARE(photolab_test::finishSidecarWrite(backend), QString());
        QVERIFY(step("sidecar-write", always));
        QVERIFY(photolab_test::write(dir.filePath("navy.xmp"), QString(minimal).arg("Star").toUtf8()));
        QCOMPARE(photolab_test::finishSidecarWrite(backend), QString("conflict"));
        QVERIFY(step("sidecar-conflict", always));
        QCOMPARE(backend.loadSidecar(), QString());
        QVERIFY(step("sidecar-load", always));
        QCOMPARE(backend.keywords(), QStringList{"Star"});

        const QString fixture = QFINDTESTDATA("fixtures/backend_signals.txt");
        if (qEnvironmentVariableIsSet("PHOTOLAB_UPDATE_SIGNAL_FIXTURE")) {
            QFile file(fixture);
            QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text));
            file.write((actual.join('\n') + '\n').toUtf8());
            QSKIP("Updated the signal fixture.");
        }
        QFile file(fixture);
        QVERIFY2(file.open(QIODevice::ReadOnly | QIODevice::Text), qPrintable(fixture));
        const QStringList expected = QString::fromUtf8(file.readAll()).split('\n', Qt::SkipEmptyParts);
        for (qsizetype i = 0; i < std::max(expected.size(), actual.size()); ++i)
            QCOMPARE(actual.value(i), expected.value(i));
    }
};

QTEST_MAIN(BackendSignalTests)
#include "backend_signal_tests.moc"
