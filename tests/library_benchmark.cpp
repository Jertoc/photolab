// Large-library benchmark (issue #244): a synthetic catalog of 10,000 photos, opened in the real UI,
// measured for what a large library must keep fast. Run it from a Release build:
//
//   bin/build && QT_QPA_PLATFORM=offscreen build/photolab_library_benchmark
//
// It writes its photos and catalog to a temporary folder (or --dir, kept afterwards) and never touches
// the user's catalogs. Options: --photos N (10000), --large N (8 camera-size JPEGs among them), --raws
// N (8 RAWs with an embedded preview, and as many edited), --frames N (600 scrolled frames), --check
// (exit 1 when a target is missed), --dir PATH. The ctest run is a small smoke test of the same code.
//
// Targets (maintainer decisions on issue #244): filter and sort under 50 ms, grid frames within
// 16.67 ms (60 fps) while scrolling, opening the next photo while browsing (read ahead) under 100 ms,
// and opening a photo out of order (not read ahead, so decoded, a RAW developed in full) under 175 ms
// for a JPEG and 350 ms for a RAW, unedited or edited. --check holds each filter and sort (median of
// 5: twelve in the model alone, and five of them with the grid shown until its first frame of the new
// rows is rendered), the 95th percentile of each scrolling pass, and the median of each open to them.
// A photo recorded for the first time (fingerprinted) is reported without a target.

#include <QBuffer>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QGuiApplication>
#include <QImage>
#include <QLocale>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QRandomGenerator>
#include <QSysInfo>
#include <QTemporaryDir>
#include <QThread>
#include <QUuid>
#include <QtTest>
#include <algorithm>
#include <cstdio>
#include <functional>
#include <numeric>

#include "editor/backend.h"
#include "editor/catalog.h"
#include "editor/photolibrary.h"
#include "editor/photolistmodel.h"
#include "editor/thumbnailcache.h"
#include "imaging/photo_io.h"
#include "platform/theme.h"
#include "platform/workspacelayout.h"
#include "test_helpers.h"
#include "ui/photoprovider.h"

namespace {

struct Options {
    int photos = 10000;
    int large = 8;
    int raws = 8;
    int frames = 600;
    bool check = false;
    QString dir;
};

struct Stats {
    double median = 0, p95 = 0, worst = 0;
};

Stats stats(QList<double> samples) {
    if (samples.isEmpty())
        return {};
    std::sort(samples.begin(), samples.end());
    const auto at = [&](double q) { return samples[std::min<qsizetype>(samples.size() - 1, qsizetype(q * samples.size()))]; };
    return {at(0.5), at(0.95), samples.last()};
}

double ms(const QElapsedTimer &timer) {
    return timer.nsecsElapsed() / 1e6;
}

int failures = 0;
bool checking = false;

void report(const char *what, double value, double target = 0) {
    const bool missed = target > 0 && value > target;
    if (missed && checking)
        ++failures;
    if (target > 0)
        std::printf("  %-62s %9.2f ms   (target < %g ms%s)\n", what, value, target, missed ? ", MISSED" : "");
    else
        std::printf("  %-62s %9.2f ms\n", what, value);
    std::fflush(stdout);
}

// Processes events until done() or the timeout; returns whether done() held.
bool waitFor(const std::function<bool()> &done, int timeoutMs = 120000) {
    QElapsedTimer timer;
    timer.start();
    while (!done()) {
        if (timer.elapsed() > timeoutMs)
            return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::usleep(200);
    }
    return true;
}

// A photo with some detail, so JPEG encoding and decoding cost what a real one does.
QImage scene(int width, int height, int seed) {
    QImage image(width, height, QImage::Format_RGB32);
    QRandomGenerator random(seed);
    for (int y = 0; y < height; ++y) {
        auto *line = reinterpret_cast<QRgb *>(image.scanLine(y));
        for (int x = 0; x < width; ++x) {
            const int noise = int(random.bounded(24));
            line[x] = qRgb(40 + 160 * x / width + noise, 60 + 120 * y / height + noise, 90 + (seed * 37) % 100 + noise);
        }
    }
    return image;
}

QByteArray jpeg(const QImage &image) {
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "JPEG", 88);
    return bytes;
}

bool writeFile(const QString &path, const QByteArray &bytes) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

struct Library {
    QString catalog;
    QList<CatalogPhoto> photos;
    QList<int> large, raws, editedRaws;
};

// Writes the photos and a catalog of them, without importing (which would hash and preview each one):
// the catalog holds no fingerprints or offline previews, so nothing is verified on open.
Library makeLibrary(const QString &root, const Options &options) {
    Library library;
    library.catalog = QDir(root).filePath("benchmark.sqlite3");
    QList<QByteArray> small;
    for (int i = 0; i < 16; ++i)
        small.append(jpeg(scene(480, 320, i)));
    const QByteArray big = jpeg(scene(6000, 4000, 99));
    const QString rawPath = QDir(root).filePath("raw-template.dng");
    photolab_test::SyntheticDng dng;
    dng.width = 3000;
    dng.height = 2000;
    dng.preview = scene(1600, 1066, 7);
    if (!photolab_test::writeSyntheticDng(rawPath, dng))
        qFatal("Could not write a synthetic DNG");
    QFile rawFile(rawPath);
    if (!rawFile.open(QIODevice::ReadOnly))
        qFatal("Could not read the synthetic DNG");
    const QByteArray raw = rawFile.readAll();
    rawFile.remove();

    const int folders = std::max(1, options.photos / 500);
    const int special = options.large + 2 * options.raws;
    const int plain = std::max(0, options.photos - special);
    for (int folder = 0; folder < folders; ++folder)
        QDir(root).mkpath(QString("2025-%1").arg(folder + 1, 2, 10, QChar('0')));
    QRandomGenerator random(244);
    const auto add = [&](const QString &path, QSize size, const Adjustments &edits) {
        CatalogPhoto photo{QUuid::createUuid().toString(QUuid::WithoutBraces), path, size, edits,
                           QFileInfo(path).absolutePath(), {}};
        photo.culling.rating = int(random.bounded(6));
        photo.culling.flag = int(random.bounded(3)) - 1;
        photo.culling.label = int(random.bounded(6));
        // Source metadata as import reads it, so camera, lens, and capture-time filters and orders
        // run on read photos.
        static const char *const cameras[][3] = {{"Canon", "Canon EOS R5", "RF24-70mm F2.8 L IS USM"},
                                                 {"NIKON CORPORATION", "NIKON Z 6_2", "NIKKOR Z 50mm f/1.8 S"},
                                                 {"FUJIFILM", "X-T4", "XF16-55mmF2.8 R LM WR"},
                                                 {"SONY", "ILCE-7M4", "FE 35mm F1.8"}};
        const auto &camera = cameras[random.bounded(4)];
        SourceMetadataRecord source;
        source.readOk = true;
        source.make = camera[0];
        source.model = camera[1];
        source.lens = camera[2];
        source.capturedAt = QDateTime(QDate(2025, 1, 1), QTime(8, 0))
                                .addSecs(qint64(random.bounded(365 * 24 * 3600)))
                                .toString(Qt::ISODate);
        source.iso = 100 << random.bounded(6);
        photo.source = source;
        library.photos.append(photo);
        return int(library.photos.size() - 1);
    };
    for (int i = 0; i < plain; ++i) {
        const QString path = QDir(root).filePath(QString("2025-%1/IMG_%2.jpg")
                                                     .arg(i % folders + 1, 2, 10, QChar('0'))
                                                     .arg(i, 5, 10, QChar('0')));
        if (!writeFile(path, small[i % small.size()]))
            qFatal("Could not write %s", qPrintable(path));
        add(path, QSize(480, 320), {});
    }
    for (int i = 0; i < options.large; ++i) {
        const QString path = QDir(root).filePath(QString("2025-01/LARGE_%1.jpg").arg(i, 3, 10, QChar('0')));
        writeFile(path, big);
        library.large.append(add(path, QSize(6000, 4000), {}));
    }
    Adjustments edited;
    edited.values[Adjustments::Exposure] = 30;
    edited.values[Adjustments::Contrast] = 15;
    for (int i = 0; i < 2 * options.raws; ++i) {
        const QString path = QDir(root).filePath(QString("2025-01/RAW_%1.dng").arg(i, 3, 10, QChar('0')));
        writeFile(path, raw);
        const bool edit = i >= options.raws;
        const int row = add(path, QSize(), edit ? edited : Adjustments{});
        (edit ? library.editedRaws : library.raws).append(row);
    }
    // A RAW's size is what its develop gives.
    if (!library.raws.isEmpty() || !library.editedRaws.isEmpty()) {
        const int first = !library.raws.isEmpty() ? library.raws.first() : library.editedRaws.first();
        const QSize size = readPhoto(library.photos[first].path).size();
        for (const int row : library.raws + library.editedRaws)
            library.photos[row].size = size;
    }
    if (const auto empty = loadCatalog(library.catalog); !empty.error.isEmpty())
        qFatal("%s", qPrintable(empty.error));
    if (const QString error = saveCatalog(library.catalog, library.photos, library.photos.first().id); !error.isEmpty())
        qFatal("%s", qPrintable(error));
    return library;
}

void measureFilters(Backend &backend) {
    std::printf("\nFilter and sort (LibraryPhotoModel, %d photos; median of 5)\n",
                backend.photoModel()->rowCount());
    auto *model = backend.libraryModel();
    const auto time = [&](const char *what, const std::function<void()> &apply, const std::function<void()> &reset) {
        QList<double> samples;
        int shown = 0;
        for (int i = 0; i < 5; ++i) {
            reset();
            QElapsedTimer timer;
            timer.start();
            apply();
            // Rows are read as the grid reads them.
            if (model->rowCount() > 0)
                model->keyAt(model->rowCount() - 1);
            samples.append(ms(timer));
            shown = model->rowCount();
        }
        report(qPrintable(QString("%1 (%2 shown)").arg(what).arg(shown)), stats(samples).median, 50);
    };
    const auto none = [&] { model->setLibraryFilter({}, 0, 2, -1, LibraryFilter::LibraryOrder); };
    time("search \"IMG_01\"", [&] { model->setLibraryFilter("IMG_01", 0, 2, -1, LibraryFilter::LibraryOrder); }, none);
    time("rating at least 3, picked", [&] { model->setLibraryFilter({}, 3, 1, -1, LibraryFilter::LibraryOrder); }, none);
    time("sort by name", [&] { model->setLibraryFilter({}, 0, 2, -1, LibraryFilter::NameAscending); }, none);
    time("sort by rating", [&] { model->setLibraryFilter({}, 0, 2, -1, LibraryFilter::RatingDescending); }, none);
    time("sort newest first", [&] { model->setLibraryFilter({}, 0, 2, -1, LibraryFilter::NewestFirst); }, none);
    time("sort by capture time", [&] { model->setLibraryFilter({}, 0, 2, -1, LibraryFilter::CaptureTime); }, none);
    time("color label", [&] { model->setLibraryFilter({}, 0, 2, 3, LibraryFilter::LibraryOrder); }, none);
    const QString camera = model->cameras().value(1), lens = model->lenses().value(2);
    time("camera", [&] {
        model->setLibraryFilter({}, 0, 2, -1, LibraryFilter::LibraryOrder, {}, {{"camera", camera}});
    }, none);
    time("lens, ISO 800 and above, sorted by capture time", [&] {
        model->setLibraryFilter({}, 0, 2, -1, LibraryFilter::CaptureTime, {}, {{"lens", lens}, {"isoMin", 800}});
    }, none);
    none();
    QStringList albumKeys;
    for (int row = 0; row < model->rowCount(); row += 5)
        albumKeys.append(model->keyAt(row));
    time("album of a fifth of the photos", [&] { model->setAlbumKeys(true, albumKeys); },
         [&] { model->setAlbumKeys(false, {}); none(); });
    model->setAlbumKeys(false, {});
    const QString folder = model->folders().value(1);
    time("one folder", [&] { model->setFolder(folder); }, [&] { model->setFolder({}); none(); });
    time("one folder, sorted by name", [&] {
        model->setFolder(folder);
        model->setLibraryFilter({}, 0, 2, -1, LibraryFilter::NameAscending);
    }, [&] { model->setFolder({}); none(); });
    model->setFolder({});
    none();
}

// Filters and sorts as the user sees them: with the grid shown, from the change until the grid's first
// frame of the new rows is rendered (its tiles made, thumbnails asked for, the window drawn).
void measureShownFilters(QQuickWindow *window, QQuickItem *grid) {
    auto *model = qobject_cast<LibraryPhotoModel *>(grid->property("model").value<QObject *>());
    if (!model)
        qFatal("The grid has no library model");
    std::printf("\nFilter and sort with the grid shown (to the first frame rendered; median of 5)\n");
    const auto none = [&] { model->setLibraryFilter({}, 0, 2, -1, LibraryFilter::LibraryOrder); };
    const auto settle = [&] {
        QCoreApplication::processEvents();
        const QImage shown = window->grabWindow();
        Q_UNUSED(shown);
    };
    const auto time = [&](const char *what, const std::function<void()> &apply) {
        QList<double> samples;
        for (int i = 0; i < 5; ++i) {
            none();
            grid->setProperty("contentY", 0);
            settle();
            QTest::qWait(50);
            QElapsedTimer timer;
            timer.start();
            apply();
            settle();
            samples.append(ms(timer));
        }
        report(qPrintable(QString("%1 (%2 shown)").arg(what).arg(model->rowCount())), stats(samples).median, 50);
    };
    time("search \"IMG_01\"", [&] { model->setLibraryFilter("IMG_01", 0, 2, -1, LibraryFilter::LibraryOrder); });
    time("rating at least 3, picked", [&] { model->setLibraryFilter({}, 3, 1, -1, LibraryFilter::LibraryOrder); });
    time("sort by name", [&] { model->setLibraryFilter({}, 0, 2, -1, LibraryFilter::NameAscending); });
    time("sort by capture time", [&] { model->setLibraryFilter({}, 0, 2, -1, LibraryFilter::CaptureTime); });
    const QString camera = model->cameras().value(1);
    time("camera", [&] {
        model->setLibraryFilter({}, 0, 2, -1, LibraryFilter::LibraryOrder, {}, {{"camera", camera}});
    });
    none();
    settle();
}

void measureScrolling(QQuickWindow *window, int frames) {
    auto *grid = photolab_test::item(window->contentItem(), "libraryGrid");
    if (!grid)
        qFatal("No library grid");
    QMetaObject::invokeMethod(window, "toggleLibrary");
    if (!waitFor([&] { return grid->isVisible() && grid->property("count").toInt() > 0; }))
        qFatal("The library grid didn't show");
    const int count = grid->property("count").toInt();
    std::printf("\nGrid scrolling (%d photos, %dx%d window, %s scene graph)\n", count, window->width(),
                window->height(), qPrintable(QQuickWindow::sceneGraphBackend().isEmpty()
                                                 ? QStringLiteral("default") : QQuickWindow::sceneGraphBackend()));
    // A frame: the scroll (the grid lays out, making and dropping tiles), the events it brings
    // (thumbnails finished on workers, the window's own update), and a render of the whole window
    // (grabWindow: polish, sync, and the software rasterizer), all on the GUI thread as the offscreen
    // platform runs them. The grab renders every pixel even when only the grid moved, and comes on top
    // of any frame the window rendered in the events, so the time is an upper bound for a frame.
    struct Frame {
        double total, gui, render;
    };
    const auto frame = [&](double y) {
        QElapsedTimer timer;
        timer.start();
        grid->setProperty("contentY", y);
        QCoreApplication::processEvents();
        const double gui = ms(timer);
        const QImage shown = window->grabWindow();
        Q_UNUSED(shown);
        const double total = ms(timer);
        return Frame{total, gui, total - gui};
    };
    const double step = 50;  // 3000 px/s at 60 fps
    const double end = std::max(0.0, grid->property("contentHeight").toDouble() - grid->height());
    QList<Frame> cold, warm;
    double y = 0;
    for (int i = 0; i < frames && y < end; ++i, y += step)
        cold.append(frame(y));
    // Back over the same rows, the thumbnails still in the cache's budget shown from it.
    QTest::qWait(1000);
    for (int i = 0; i < frames && y > 0; ++i, y -= step)
        warm.append(frame(y));
    for (const auto &[name, samples] : {std::pair{"down, first time", cold}, std::pair{"back up", warm}}) {
        QList<double> total, gui, render;
        for (const Frame &f : samples) {
            total.append(f.total);
            gui.append(f.gui);
            render.append(f.render);
        }
        const Stats s = stats(total), g = stats(gui), r = stats(render);
        const auto over = std::count_if(total.cbegin(), total.cend(), [](double t) { return t > 1000.0 / 60; });
        const bool missed = s.p95 > 1000.0 / 60;
        std::printf("  %s: %lld frames, median %.2f ms, 95th %.2f ms (target < 16.67 ms%s), worst %.2f ms, "
                    "%lld over 16.67 ms\n", name, qlonglong(samples.size()), s.median, s.p95, missed ? ", MISSED" : "",
                    s.worst, qlonglong(over));
        std::printf("    scroll and events: median %.2f ms, 95th %.2f ms; full-window render: median %.2f ms, "
                    "95th %.2f ms\n", g.median, g.p95, r.median, r.p95);
        if (checking && missed)
            ++failures;
    }
    measureShownFilters(window, grid);
    // Back to the editor.
    QMetaObject::invokeMethod(window, "toggleLibrary");
}

void measureOpening(Backend &backend, const Library &library) {
    std::printf("\nOpen to preview (select a photo until its rendered preview is ready; medians)\n");
    const auto open = [&](int catalogRow) {
        const int row = backend.photoModel()->rowForKey(library.photos[catalogRow].id);
        QElapsedTimer timer;
        timer.start();
        backend.select(row);
        if (!waitFor([&] { return backend.selected() == row && backend.sourceReady() && backend.previewReady() &&
                                  !backend.previewRendering(); }))
            qFatal("The preview never showed");
        return ms(timer);
    };
    // Opens photos far from rows, and those beside them, so no read of rows is kept.
    const auto elsewhere = [&] {
        for (const int row : {0, 100, 200}) {
            open(std::min<int>(row, library.photos.size() - 1));
            QTest::qWait(150);
        }
    };
    const auto measure = [&](const char *what, const QList<int> &rows, double outOfOrder) {
        if (rows.size() < 2)
            return;
        // The first open of a photo the catalog has no record of yet also fingerprints it and saves its
        // offline preview, as import does; later opens check its stamp only (#85).
        QList<double> first, cold, next;
        for (const int row : rows) {
            elsewhere();
            first.append(open(row));
        }
        for (const int row : rows) {
            elsewhere();
            cold.append(open(row));
        }
        // Browsing on: the next photo in the library's order was read ahead while this one showed.
        for (qsizetype i = 0; i + 1 < rows.size(); i += 2) {
            elsewhere();
            open(rows[i]);
            QTest::qWait(800);
            next.append(open(rows[i + 1]));
        }
        std::printf("  %s\n", what);
        report("    first open (records the photo)", stats(first).median);
        report("    open, file not read ahead", stats(cold).median, outOfOrder);
        report("    open the next photo (read ahead)", stats(next).median, 100);
    };
    measure("camera-size JPEG (6000x4000):", library.large, 175);
    measure("RAW (3000x2000 DNG, developed in full):", library.raws, 350);
    measure("edited RAW:", library.editedRaws, 350);
}

void measureThumbnails(const Library &library) {
    std::printf("\nThumbnail generation (ThumbnailCache, no catalog checks)\n");
    const auto run = [&](const QList<int> &rows, int workers) {
        PhotoLibrary photos;
        QList<PhotoLibrary::Photo> list;
        for (const int row : rows) {
            const auto &stored = library.photos[row];
            PhotoLibrary::Photo photo;
            photo.path = stored.path;
            photo.id = stored.id;
            photo.size = stored.size;
            photo.history = {stored.edits};
            list.append(photo);
        }
        photos.replace(list, -1);
        ThumbnailCache cache(photos, [] { return QString(); }, [] { return true; }, 512 * 1024, workers);
        QElapsedTimer timer;
        timer.start();
        for (const auto &photo : std::as_const(list))
            cache.request(photo.key());
        if (!waitFor([&] {
                return std::all_of(list.cbegin(), list.cend(), [&](const auto &photo) { return cache.contains(photo.key()); });
            }))
            qFatal("Thumbnails never finished");
        return ms(timer);
    };
    const int workers = ThumbnailCache::defaultWorkers();
    const auto measure = [&](const char *what, const QList<int> &rows) {
        if (rows.isEmpty())
            return;
        const double one = run(rows, 1), many = run(rows, workers);
        std::printf("  %-36s %3lld photos: 1 worker %8.1f ms (%6.1f/s), %d workers %8.1f ms (%6.1f/s)\n", what,
                    qlonglong(rows.size()), one, rows.size() * 1000.0 / one, workers, many, rows.size() * 1000.0 / many);
    };
    QList<int> plain;
    for (int row = 0; row < std::min<int>(200, library.photos.size()); ++row)
        if (!library.large.contains(row) && !library.raws.contains(row) && !library.editedRaws.contains(row))
            plain.append(row);
    measure("library JPEG (480x320)", plain);
    measure("camera-size JPEG (6000x4000)", library.large);
    measure("unedited RAW (embedded preview)", library.raws);
    measure("edited RAW (Photo Lab develop)", library.editedRaws);
    std::fflush(stdout);
}

}  // namespace

int main(int argc, char *argv[]) {
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
        qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    Options options;
    const QStringList args = app.arguments();
    for (int i = 1; i < args.size(); ++i) {
        const auto value = [&] { return i + 1 < args.size() ? args[++i] : QString(); };
        if (args[i] == "--photos") options.photos = value().toInt();
        else if (args[i] == "--large") options.large = value().toInt();
        else if (args[i] == "--raws") options.raws = value().toInt();
        else if (args[i] == "--frames") options.frames = value().toInt();
        else if (args[i] == "--dir") options.dir = value();
        else if (args[i] == "--check") options.check = true;
        else {
            std::fprintf(stderr, "Usage: %s [--photos N] [--large N] [--raws N] [--frames N] [--dir PATH] [--check]\n",
                         argv[0]);
            return 2;
        }
    }
    checking = options.check;
    QQuickStyle::setStyle("Basic");
    QLocale::setDefault(QLocale(QLocale::English, QLocale::UnitedStates));
    // A config of its own, so the user's settings neither change the run nor are changed by it.
    QTemporaryDir config;
    qputenv("XDG_CONFIG_HOME", config.path().toLocal8Bit());

    QTemporaryDir temporary;
    const QString root = options.dir.isEmpty() ? temporary.path() : options.dir;
    if (!options.dir.isEmpty() && !QDir().mkpath(root))
        qFatal("Could not make %s", qPrintable(root));

    std::printf("Photo Lab library benchmark (issue #244)\n");
    std::printf("  machine: %s, %d hardware threads, Qt %s, %s\n", qPrintable(QSysInfo::prettyProductName()),
                QThread::idealThreadCount(), qVersion(), qPrintable(QSysInfo::buildAbi()));
#ifdef NDEBUG
    std::printf("  build: optimized (NDEBUG)\n");
#else
    std::printf("  build: debug (assertions on): numbers are not representative\n");
#endif
    QElapsedTimer timer;
    timer.start();
    const Library library = makeLibrary(root, options);
    std::printf("  wrote %lld photos and their catalog in %.1f s\n", qlonglong(library.photos.size()), ms(timer) / 1000);

    std::printf("\nCatalog\n");
    Theme theme(root);
    Backend backend;
    photolab_test::CatalogTestPicker picker;
    backend.setPicker(&picker);
    QQmlApplicationEngine engine;
    engine.addImageProvider("photos", new PhotoProvider(backend));
    engine.rootContext()->setContextProperty("theme", &theme);
    engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
    engine.rootContext()->setContextProperty("backend", &backend);
    engine.load(QUrl("qrc:/Main.qml"));
    if (engine.rootObjects().isEmpty())
        qFatal("Main.qml didn't load");
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
    window->resize(1400, 900);
    window->show();
    if (!QTest::qWaitForWindowExposed(window))
        qFatal("The window didn't show");

    timer.restart();
    backend.openCatalog(library.catalog);
    if (!waitFor([&] { return backend.photoModel()->rowCount() == library.photos.size(); }))
        qFatal("The catalog didn't open: %d of %lld photos listed (%s)", backend.photoModel()->rowCount(),
               qlonglong(library.photos.size()), qPrintable(backend.catalogNotice()));
    report("open catalog to library listed", ms(timer));
    if (!waitFor([&] { return backend.sourceReady() && backend.previewReady() && !backend.previewRendering(); }))
        qFatal("The first photo didn't show");
    report("open catalog to first preview", ms(timer));

    measureFilters(backend);
    measureScrolling(window, options.frames);
    measureOpening(backend, library);
    measureThumbnails(library);
    waitFor([&] { return !backend.busy() && !backend.catalogSaving(); });
    if (checking && failures > 0) {
        std::printf("\n%d target(s) missed\n", failures);
        return 1;
    }
    return 0;
}
