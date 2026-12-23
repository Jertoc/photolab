// The real window offscreen, its shortcuts, the Info tab, and the theme.
#include <QPointer>
#include <QtQuickTest/quicktest.h>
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
#include <QPainter>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QAccessible>
#include <QQmlExpression>
#include <QQmlProperty>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSemaphore>
#include <QStyleHints>
#include <QDeadlineTimer>
#include <QThread>
#include <QThreadPool>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QUuid>
#include <QTemporaryDir>
#include <QtTest>
#include <fcntl.h>
#include <functional>
#include <tuple>
#include <algorithm>
#include <atomic>
#include <dlfcn.h>
#include <sys/stat.h>
#include <unistd.h>
#include "architecturefixture.h"
#include "imaging/upright.h"
#include "editor/backend.h"
#include "editor/editpresets.h"
#include "editor/filepicker.h"
#include "editor/lookstore.h"
#include "editor/profilestore.h"
#include "editor/importcopy.h"
#include "editor/offlinepreview.h"
#include "imaging/develop.h"
#include "imaging/photo_io.h"
#include "imaging/spotview.h"
#include "platform/theme.h"
#include "platform/uisettings.h"
#include "platform/workspacelayout.h"
#include "ui/photoprovider.h"

#include "metadata_fixtures.h"
#include "test_helpers.h"

using namespace photolab_test;

// Issue #298: this stands in for Qt's move to the trash, as in editor_tests.cpp, so that a test can act right after
// a file went there, before Photo Lab looks at it.
namespace trash_move {
std::function<void(const QString &path, const QString &trashPath)> afterMove;
}
bool QFile::moveToTrash(const QString &fileName, QString *pathInTrash) {
    using Move = bool (*)(const QString &, QString *);
    static const auto real = reinterpret_cast<Move>(::dlsym(RTLD_NEXT, "_ZN5QFile11moveToTrashERK7QStringPS0_"));
    if (!real(fileName, pathInTrash))
        return false;
    if (trash_move::afterMove)
        trash_move::afterMove(fileName, *pathInTrash);
    return true;
}

namespace {
// Shows one of Develop's right sections or tools, as E, a section's header, or the tool strip would.
void showPanel(QQuickItem *panel, const char *name) {
    QMetaObject::invokeMethod(panel, "show", Q_ARG(QVariant, QString(name)));
}
// Expands or collapses a section by its name.
void setSection(QQuickItem *in, const char *name, bool open) {
    qmlContext(in)->contextProperty("workspace").value<WorkspaceLayout *>()->setSection(name, open);
}
// Chooses an entry of a side panel's list by what it is for.
bool chooseEntry(QQuickItem *list, const QString &id) {
    const auto entries = list->property("entries").toList();
    for (int row = 0; row < entries.size(); ++row)
        if (entries[row].toMap()["id"].toString() == id)
            return QMetaObject::invokeMethod(list, "choose", Q_ARG(QVariant, row));
    return false;
}

// The real window on the catalog at catalogPath, opened with photos (if any), showing the Info tab.
struct InfoTabWindow {
    explicit InfoTabWindow(const QString &dir) : theme(dir) {}
    bool open(const QString &catalogPath, const QList<QUrl> &photos = {}) {
        backend.setPicker(&picker);
        engine.addImageProvider("photos", new PhotoProvider(backend));
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        if (engine.rootObjects().isEmpty())
            return false;
        window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        if (!window || !QTest::qWaitForWindowExposed(window))
            return false;
        backend.openCatalog(catalogPath, photos);
        if (!QTest::qWaitFor([&] { return backend.sourceReady() && !backend.catalogSaving(); }))
            return false;
        auto *tabs = find("adjustmentPanel");
        auto *panel = find("metadataPanel");
        if (!tabs || !panel)
            return false;
        showPanel(tabs, "info");
        return QTest::qWaitFor([&] { return panel->isVisible(); });
    }
    QQuickItem *find(const QString &name) const { return item(window->contentItem(), name); }
    QString accessibleName(QQuickItem *control) const {
        QQmlExpression name(qmlContext(control), control, "Accessible.name");
        return name.evaluate().toString();
    }
    // Sets a field's text and confirms it with Return, as typing would.
    void enter(const QString &field, const QString &text) {
        auto *input = find(field);
        input->forceActiveFocus();
        input->setProperty("text", text);
        QTest::keyClick(window, Qt::Key_Return);
    }

    Theme theme;
    Backend backend;
    CatalogTestPicker picker;
    QQmlApplicationEngine engine;
    QQuickWindow *window = nullptr;
};
// The whole window on photos of its own, with its layout kept in settingsPath (issue #254).
struct LayoutWindow {
    UiSettings settings;
    WorkspaceLayout layout;
    Theme theme;
    Backend backend;
    CatalogTestPicker picker;
    QQmlApplicationEngine engine;
    QStringList warnings;
    QQuickWindow *window = nullptr;
    // Opens its catalog as a start of the app does, remembering it among the recent ones.
    bool remembers = false;
    // The photos' names without ".png", else photo00 and on.
    QStringList names;

    LayoutWindow(const QString &directory, const QString &settingsPath)
        : settings(settingsPath), layout(nullptr, &settings), theme(directory) {
        backend.setPicker(&picker);
        QObject::connect(&engine, &QQmlEngine::warnings, &engine, [this](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
    }
    bool open(const QString &directory, int photos = 1, QSize size = QSize(1160, 900)) {
        QList<QUrl> urls;
        for (int index = 0; index < photos; ++index) {
            QImage image(60, 40, QImage::Format_RGB32);
            image.fill(QColor::fromHsv(index * 359 / photos, 120, 150));
            const QString path = directory + '/'
                + names.value(index, QString("photo%1").arg(index, 2, 10, QChar('0'))) + ".png";
            if (!QFileInfo::exists(path) && !image.save(path))
                return false;
            urls << QUrl::fromLocalFile(path);
        }
        engine.addImageProvider("photos", new PhotoProvider(backend));
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", &layout);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        if (engine.rootObjects().isEmpty())
            return false;
        window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        if (!window)
            return false;
        window->resize(size);
        if (!QTest::qWaitForWindowExposed(window))
            return false;
        window->requestActivate();
        if (!QTest::qWaitForWindowActive(window))
            return false;
        if (remembers)
            backend.openStartupCatalog(directory + "/catalog.sqlite3", urls);
        else
            backend.openCatalog(directory + "/catalog.sqlite3", urls);
        return QTest::qWaitFor([&] {
            return backend.sourceReady() && !backend.busy() && !backend.catalogSaving()
                   && backend.photoModel()->rowCount() == photos;
        });
    }
    QQuickItem *find(const QString &name) const { return item(window->contentItem(), name); }
    bool shows(const QString &name) const {
        auto *found = find(name);
        return found && found->isVisible();
    }
    bool click(const QString &name) const {
        // Where it is once laid out, as a person would see it.
        if (!QTest::qWaitFor([&] { return !QQuickTest::qIsPolishScheduled(window); }))
            return false;
        auto *found = find(name);
        if (!found || !found->isVisible() || !found->isEnabled() || !scrollIntoView(found))
            return false;
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, sceneRect(found).center().toPoint());
        return true;
    }
    // Rests the pointer on an item, where it is once laid out.
    bool hover(QQuickItem *on) const {
        if (!QTest::qWaitFor([&] {
                return !QQuickTest::qIsPolishScheduled(window)
                       && QRectF(QPointF(), QSizeF(window->size())).contains(sceneRect(on).center());
            }))
            return false;
        QTest::mouseMove(window, sceneRect(on).center().toPoint());
        return true;
    }
    bool library() const { return window->property("showLibrary").toBool(); }
    // Issue #255: whether an item has the focus ring, as its own border or as a ring of its own.
    static bool ringed(QQuickItem *on) {
        if (on->property("ringed").toBool())
            return true;
        const std::function<bool(QQuickItem *)> within = [&](QQuickItem *in) {
            for (auto *child : in->childItems())
                if ((child->objectName() == "focusRing" && child->isVisible()) || child->property("ringed").toBool()
                    || within(child))
                    return true;
            return false;
        };
        return within(on);
    }
    // The photos' keys whose thumbnails the filmstrip holds.
    QStringList requested() const {
        QStringList keys;
        for (auto *tile : find("filmstrip")->property("contentItem").value<QQuickItem *>()->childItems())
            if (const QString key = tile->property("requestedKey").toString(); !key.isEmpty())
                keys << key;
        return keys;
    }
};

// The window in Library, with what a person clicks and sees there (issue #291).
struct ClickWindow : LayoutWindow {
    using LayoutWindow::LayoutWindow;
    QQuickItem *grid = nullptr, *library = nullptr, *strip = nullptr;
    QStringList keys; // In library order.
    bool openLibrary(const QString &directory, int photos, QSize size = QSize(1160, 900)) {
        if (!open(directory, photos, size))
            return false;
        for (int row = 0; row < photos; ++row)
            keys << backend.photoModel()->index(row, 0).data(PhotoListModel::KeyRole).toString();
        grid = find("libraryGrid");
        library = find("library");
        strip = find("filmstrip");
        QTest::keyClick(window, Qt::Key_G);
        return QTest::qWaitFor([&] { return showsGrid(); });
    }
    bool showsGrid() const {
        return LayoutWindow::library() && grid->hasActiveFocus() && !QQuickTest::qIsPolishScheduled(window);
    }
    bool showsDevelop() const { return !LayoutWindow::library() && !QQuickTest::qIsPolishScheduled(window); }
    QStringList marks() const { return library->property("reviewKeys").toStringList(); }
    QString current() const { return library->property("currentKey").toString(); }
    QPoint at(const QString &key) const {
        QQuickItem *tile = nullptr;
        QMetaObject::invokeMethod(grid, "itemAtIndex", Q_RETURN_ARG(QQuickItem *, tile),
                                  Q_ARG(int, const_cast<Backend &>(backend).libraryModel()->rowForKey(key)));
        return tile ? sceneRect(tile).center().toPoint() : QPoint(-1, -1);
    }
    void clickOn(const QString &key) { QTest::mouseClick(window, Qt::LeftButton, {}, at(key)); }
    // The second press of a double-click alone, where the first click was already sent.
    void secondClickAt(const QPoint &point) {
        for (const auto type : {QEvent::MouseButtonPress, QEvent::MouseButtonDblClick, QEvent::MouseButtonRelease}) {
            QMouseEvent event(type, point, window->mapToGlobal(point), Qt::LeftButton,
                              type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton, Qt::NoModifier);
            QCoreApplication::sendEvent(window, &event);
        }
    }
    QStringList stripKeys() const {
        auto *model = strip->property("model").value<QAbstractItemModel *>();
        QStringList shown;
        for (int row = 0; row < model->rowCount(); ++row)
            shown << model->index(row, 0).data(PhotoListModel::KeyRole).toString();
        return shown;
    }
    // Where the photos are in the window, scrolled out ones included.
    QRectF photosRect() const { return sceneRect(grid->property("contentItem").value<QQuickItem *>()); }
    // Long enough for the layout and its motion to end.
    void settle() {
        QTest::qWait(400);
        QVERIFY(QTest::qWaitFor([&] { return !QQuickTest::qIsPolishScheduled(window); }));
    }
    QQuickItem *tileAt(const QPoint &point) const {
        if (!sceneRect(grid).contains(point))
            return nullptr;
        for (auto *tile : grid->property("contentItem").value<QQuickItem *>()->childItems())
            if (tile->isVisible() && !tile->property("photoKey").toString().isEmpty() && sceneRect(tile).contains(point))
                return tile;
        return nullptr;
    }
    QString keyAt(const QPoint &point) const {
        auto *tile = tileAt(point);
        return tile ? tile->property("photoKey").toString() : QString();
    }
    // A point on a photo the grid's lower edge cuts through, or (-1, -1).
    QPoint lowEdge() const {
        const QRectF view = sceneRect(grid);
        for (auto *tile : grid->property("contentItem").value<QQuickItem *>()->childItems()) {
            const QRectF bounds = sceneRect(tile);
            if (tile->isVisible() && !tile->property("photoKey").toString().isEmpty() &&
                bounds.top() < view.bottom() - 4 && bounds.bottom() > view.bottom() + 4)
                return QPoint(int(bounds.center().x()), int((bounds.top() + view.bottom()) / 2));
        }
        return {-1, -1};
    }
    // The photo of the filmstrip's current tile.
    QString stripCurrentKey() const {
        auto *tile = strip->property("currentItem").value<QQuickItem *>();
        return tile ? tile->property("photoKey").toString() : QString();
    }
    void sortBy(int order) {
        auto *sort = find("librarySort");
        sort->setProperty("currentIndex", order);
        QMetaObject::invokeMethod(sort, "activated", Q_ARG(int, order));
    }
};

// Motion on for a test of it, whatever the environment, which turns it off for the others (issue #255).
struct MotionOn {
    const bool set = qEnvironmentVariableIsSet("PHOTOLAB_REDUCE_MOTION");
    const QByteArray was = qgetenv("PHOTOLAB_REDUCE_MOTION");
    MotionOn() { qunsetenv("PHOTOLAB_REDUCE_MOTION"); }
    ~MotionOn() { if (set) qputenv("PHOTOLAB_REDUCE_MOTION", was); }
};
// Controls that follow the pointer, as on a desktop: the offscreen platform has no hover effects.
struct HoverOn {
    const bool was = QGuiApplication::styleHints()->useHoverEffects();
    HoverOn() { QGuiApplication::styleHints()->setUseHoverEffects(true); }
    ~HoverOn() { QGuiApplication::styleHints()->setUseHoverEffects(was); }
};
QQuickItem *partOf(QQuickItem *control, const char *property, const char *name = nullptr) {
    auto *part = control->property(property).value<QQuickItem *>();
    return part && name ? item(part, name) : part;
}
// Every animation in the window by kind: colours, which are feedback; the numbers that reveal; and turns.
struct Durations {
    QSet<int> feedback, reveal, turn;
};
Durations durationsIn(QQuickWindow *window) {
    Durations found;
    QSet<QObject *> seen;
    const std::function<void(QObject *)> look = [&](QObject *at) {
        if (!at || seen.contains(at))
            return;
        seen << at;
        const QByteArray type = at->metaObject()->className();
        const auto duration = at->property("duration");
        if (duration.isValid() && at->inherits("QQuickColorAnimation"))
            found.feedback << duration.toInt();
        else if (duration.isValid() && at->inherits("QQuickRotationAnimation"))
            found.turn << duration.toInt();
        else if (duration.isValid() && at->inherits("QQuickNumberAnimation"))
            found.reveal << duration.toInt();
        for (auto *child : at->children())
            look(child);
        if (auto *visual = qobject_cast<QQuickItem *>(at))
            for (auto *child : visual->childItems())
                look(child);
        for (const char *part : {"background", "contentItem", "indicator", "handle", "popup"})
            if (at->metaObject()->indexOfProperty(part) >= 0)
                look(at->property(part).value<QObject *>());
    };
    look(window);
    look(window->contentItem());
    return found;
}

} // namespace

class UiTests : public QObject {
    Q_OBJECT

private slots:
    void dialogsFitWindow_data() {
        QTest::addColumn<QSize>("size");
        QTest::newRow("desktop") << QSize(1160, 760);
        QTest::newRow("small") << QSize(700, 560);
        QTest::newRow("minimum") << QSize(680, 540);
    }

    void dialogsFitWindow() {
        QFETCH(QSize, size);
        QTemporaryDir dir;
        const auto photo = dir.filePath("photo.png");
        QImage image(32, 20, QImage::Format_RGB32);
        image.fill(Qt::green);
        QVERIFY(image.save(photo));
        InfoTabWindow app(dir.path());
        QVERIFY(app.open(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(photo)}));
        auto *window = app.window;
        window->resize(size);
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));
        QTRY_COMPARE(window->size(), size);

        for (const QString name : {"importSelectionDialog", "watchFoldersDialog", "help", "single", "batch"}) {
            const auto context = QString("%1 %2x%3").arg(name).arg(size.width()).arg(size.height());
            const auto reportFailure = qScopeGuard([&] {
                if (QTest::currentTestFailed())
                    qInfo().noquote() << context;
            });
            const bool exporting = name == "single" || name == "batch";
            auto *dialog = window->findChild<QObject *>(exporting ? QString("exportOptionsDialog") : name);
            QVERIFY(dialog);
            const bool importing = name == "importSelectionDialog";
            if (importing)
                dialog->setProperty("selectedUrls", QVariantList{QUrl::fromLocalFile(photo)});
            if (exporting)
                QVERIFY(QMetaObject::invokeMethod(window, name == "batch" ? "exportShown" : "exportPhoto"));
            else
                QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
            QTRY_VERIFY(dialog->property("opened").toBool());
            auto *body = dialog->property("contentItem").value<QQuickItem *>();
            auto *footer = dialog->property("footer").value<QQuickItem *>();
            QVERIFY(body && footer);
            QVERIFY(dialog->property("height").toReal() <= size.height());
            if (importing || name == "watchFoldersDialog") {
                auto *mode = app.find(importing ? "importMode" : "watchMode");
                auto *rename = app.find(importing ? "importRename" : "watchRename");
                QVERIFY(mode && rename);
                mode->setProperty("currentIndex", 1);
                rename->setProperty("checked", true);
                if (importing) {
                    QVariantList files;
                    for (int i = 0; i < 8; ++i)
                        files.append(QVariantMap{{"name", "photo.png"}, {"url", QUrl::fromLocalFile(photo)}});
                    dialog->setProperty("folderFiles", files);
                } else {
                    dialog->setProperty("folder", "/photos");
                    dialog->setProperty("destination", "/copies");
                }
                QVERIFY(QQuickTest::qWaitForPolish(window));
            }
            const QRectF bounds(QPointF(), size);
            const auto rect = [](QQuickItem *item) {
                return item->mapRectToScene(QRectF(QPointF(), item->size()));
            };
            const auto fits = [&] {
                const auto y = dialog->property("y").toReal();
                const auto x = dialog->property("x").toReal();
                return x >= 0 && x + dialog->property("width").toReal() <= size.width()
                    && y >= 0 && y + dialog->property("height").toReal() <= size.height()
                    && bounds.contains(rect(footer)) && rect(body).bottom() <= rect(footer).top();
            };
            QTRY_VERIFY(fits());
            auto *column = body->property("column").value<QQuickItem *>();
            QVERIFY(column);
            const auto offset = [&] { return body->property("contentY").toReal(); };
            const auto end = [&] { return body->property("contentHeight").toReal() - body->height(); };
            if (exporting || name == "help")
                QVERIFY(end() > 0);

            auto *files = importing ? app.find("folderImportFiles") : nullptr;
            QVERIFY(!importing || files);

            // Sweep the actual rows, including explanatory text and mode-specific rows.
            const auto sweep = [&](bool mouse) {
                QSet<QQuickItem *> unseen;
                for (auto *row : column->childItems())
                    if (row->isVisible() && row->height() > 0)
                        unseen.insert(row);
                QVERIFY(!unseen.empty());
                for (int step = 0; step < 60; ++step) {
                    QVERIFY(fits());
                    const auto viewport = rect(body).adjusted(0, -1, 0, 1);
                    unseen.removeIf([&](auto *row) { return viewport.contains(rect(row)); });
                    if (offset() >= end() - 1)
                        break;
                    if (mouse) {
                        auto pos = rect(body).topRight().toPoint() + QPoint(-10, 10);
                        // The import file list scrolls independently and can move under the pointer.
                        if (files && rect(files).contains(pos))
                            pos = rect(body).bottomRight().toPoint() + QPoint(-10, -10);
                        QWheelEvent wheel(pos, window->mapToGlobal(pos), QPoint(), QPoint(0, -120),
                                          Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
                        wheel.setTimestamp(1000 + step * 500);
                        QCoreApplication::sendEvent(window, &wheel);
                        QTRY_VERIFY(!body->property("moving").toBool());
                    } else {
                        QTest::keyClick(window, exporting ? Qt::Key_PageDown : Qt::Key_Down);
                    }
                }
                const auto details = QString("%1 %2 offset=%3 end=%4 unseen=%5")
                    .arg(context, mouse ? "wheel" : "keyboard").arg(offset()).arg(end()).arg(unseen.size());
                QVERIFY2(offset() >= end() - 1, qPrintable(details));
                QVERIFY2(unseen.empty(), qPrintable(details));
            };
            sweep(true);
            if (QTest::currentTestFailed())
                return;
            if (name == "help") {
                QVERIFY(body->hasActiveFocus());
                QTest::keyClick(window, Qt::Key_Up);
                QVERIFY(offset() < end());
                while (offset() > 0) {
                    const auto previous = offset();
                    QTest::keyClick(window, Qt::Key_PageUp);
                    QVERIFY(offset() < previous);
                }
                sweep(false);
            }
            if (exporting) {
                // Mouse scrolling left the focused first box offscreen.
                QTest::keyClick(window, Qt::Key_Down);
                QVERIFY(app.find("exportIncludeLocation")->hasActiveFocus());
                QVERIFY(rect(body).contains(rect(app.find("exportIncludeLocation"))));
                QTest::keyClick(window, Qt::Key_Up);
                QVERIFY(app.find("exportIncludeMetadata")->hasActiveFocus());
                QCOMPARE(offset(), 0);
                sweep(false);
                auto *limit = app.find("exportLimitSize");
                QVERIFY(limit);
                limit->setProperty("checked", true);
                limit->forceActiveFocus();
                QTest::keyClick(window, Qt::Key_PageDown);
                QTest::keyClick(window, Qt::Key_Down);
                QVERIFY(app.find("exportLongEdge")->hasActiveFocus());
                QVERIFY(rect(body).contains(rect(app.find("exportLongEdge"))));
                app.find("exportWatermarkText")->setProperty("text", "Sample");
                app.find("exportPresetName")->setProperty("text", "Sample");
                if (name == "batch")
                    app.find("exportBatchFormat")->setProperty("currentIndex", 1);
            }
            if (exporting || name == "help") {
                QList<QQuickItem *> buttons;
                for (auto *item : footer->findChildren<QQuickItem *>()) {
                    if (item->metaObject()->indexOfSignal("clicked()") < 0 || !item->isVisible())
                        continue;
                    buttons.append(item);
                    QVERIFY(bounds.contains(rect(item)));
                    QTest::mousePress(window, Qt::LeftButton, {}, rect(item).center().toPoint());
                    QVERIFY(item->property("pressed").toBool());
                    QTest::mouseRelease(window, Qt::LeftButton, {}, rect(body).center().toPoint());
                }
                QCOMPARE(buttons.size(), exporting ? 2 : 1);
                for (auto key : {Qt::Key_Tab, Qt::Key_Backtab}) {
                    auto pending = buttons;
                    QSet<QString> visited;
                    for (int step = 0; step < 30; ++step) {
                        QTest::keyClick(window, key);
                        auto *focus = window->activeFocusItem();
                        QVERIFY(focus);
                        pending.removeAll(focus);
                        if (column->isAncestorOf(focus)) {
                            QVERIFY(rect(body).contains(rect(focus)));
                            for (auto *p = focus; p != column; p = p->parentItem())
                                visited.insert(p->objectName());
                        }
                    }
                    QVERIFY(pending.empty());
                    if (exporting) {
                        for (auto *control : dialog->findChildren<QQuickItem *>()) {
                            if (column->isAncestorOf(control) && control->isVisible() && control->isEnabled()
                                && control->activeFocusOnTab() && !control->objectName().isEmpty())
                                QVERIFY2(visited.contains(control->objectName()), qPrintable(control->objectName()));
                        }
                        QVERIFY(visited.contains("exportPresetName"));
                        QCOMPARE(visited.contains("exportBatchFormat"), name == "batch");
                    }
                }
            }
            QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
            QTRY_VERIFY(!dialog->property("visible").toBool());
        }
    }

    void initTestCase() {
        // Motion off, also when run without ctest; the tests of motion turn it on (issue #255).
        qputenv("PHOTOLAB_REDUCE_MOTION", "1");
        QQuickStyle::setStyle("Basic");
        // The app formats numbers and dates in US English whatever the system locale (main.cpp), so
        // the English checks hold on a machine set to another one.
        QLocale::setDefault(QLocale(QLocale::English, QLocale::UnitedStates));
    }

    void themeFallsBack() {
        QTemporaryDir dir;
        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#FFD60A"));
        QCOMPARE(theme.accentForeground(), QColor("black"));
        QVERIFY(!theme.light());
        QCOMPARE(theme.radius(), RadiusTokens().control);
        // Following Omarchy without its theme or Hyprland: the same colours, sharp corners.
        theme.setFollowOmarchyTheme(true);
        QCOMPARE(theme.accent(), QColor("#FFD60A"));
        QCOMPARE(theme.background(), DesignTokens::photoLabDark().surface.window);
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
        theme.setFollowOmarchyTheme(true);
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
        theme.setFollowOmarchyTheme(true);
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
        theme.setFollowOmarchyTheme(true);
        QTRY_COMPARE(theme.radius(), 4);

        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":8}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));
        QTRY_VERIFY_WITH_TIMEOUT(events.hasPendingConnections(), 5000);
        QTRY_COMPARE(theme.radius(), 8);
    }

    // Issue #16 slice 3: before/after and the reference pane beside the edit, from the buttons, the
    // shortcuts, and the History tab.
    void sidePaneShowsBeforeAfterAndReference() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Theme theme(dir.path());
        Backend backend;
        CatalogTestPicker picker;
        backend.setPicker(&picker);
        QQmlApplicationEngine engine;
        engine.addImageProvider("photos", new PhotoProvider(backend));
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window && QTest::qWaitForWindowExposed(window));
        QImage photo(32, 20, QImage::Format_RGB32);
        photo.fill(Qt::gray);
        const auto path = dir.filePath("photo.png");
        QVERIFY(photo.save(path));
        const auto other = dir.filePath("other.png");
        QImage second(20, 32, QImage::Format_RGB32);
        second.fill(Qt::darkCyan);
        QVERIFY(second.save(other));
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(path), QUrl::fromLocalFile(other)});
        QTRY_VERIFY(backend.sourceReady() && !backend.catalogSaving());

        QTRY_VERIFY(backend.photos().size() == 2);
        backend.select(0);
        QTRY_VERIFY(backend.sourceReady());
        window->resize(1200, 700);
        auto *pane = item(window->contentItem(), "sidePane");
        auto *edit = item(window->contentItem(), "fittedPhoto");
        auto *beforeAfter = item(window->contentItem(), "beforeAfter");
        auto *reference = item(window->contentItem(), "referenceView");
        auto *pin = item(window->contentItem(), "pinReference");
        QVERIFY(pane && edit && beforeAfter && reference && pin);
        QVERIFY(!pane->isVisible());
        QVERIFY(!reference->isEnabled());

        // Before/after: the pane comes first in reading order, beside the edit, without overlap.
        QVERIFY(QMetaObject::invokeMethod(beforeAfter, "clicked"));
        QTRY_VERIFY(pane->isVisible() && backend.sideReady());
        QTRY_COMPARE(item(window->contentItem(), "sidePhoto")->property("status").toInt(), 1); // Image.Ready
        QCOMPARE(item(window->contentItem(), "sideLabel")->property("text").toString(), QString("Before: unedited"));
        QVERIFY(item(window->contentItem(), "editLabel")->isVisible());
        QTRY_VERIFY(pane->x() + pane->width() <= edit->x());
        QCOMPARE(pane->width(), edit->width());
        // In a half-screen window the photo's buttons and panes stay clear of the adjustment panel.
        auto *panel = item(window->contentItem(), "adjustmentPanel");
        QVERIFY(panel);
        for (const int width : {900, 960, 1200}) {
            window->resize(width, 700);
            QTRY_COMPARE(window->width(), width);
            // Let the layout settle at this width: a check retried while it moves could pass on a
            // passing frame.
            QTest::qWait(250);
            const qreal panelLeft = panel->mapToItem(window->contentItem(), QPointF(0, 0)).x();
            QVERIFY(panelLeft + panel->width() <= width + 0.5);
            for (const char *name : {"compare", "beforeAfter", "referenceView", "pinReference", "fittedPhoto"}) {
                auto *control = item(window->contentItem(), name);
                const qreal right = control->mapToItem(window->contentItem(), QPointF(control->width(), 0)).x();
                QVERIFY2(right <= panelLeft + 0.5,
                         qPrintable(QString("%1 ends at %2, the panel starts at %3, window %4")
                                        .arg(name).arg(right).arg(panelLeft).arg(width)));
            }
        }
        window->resize(1200, 700);
        // Y turns it off and on again; while cropping, the edit is alone.
        QTest::keyClick(window, Qt::Key_Y);
        QTRY_VERIFY(!pane->isVisible());
        QCOMPARE(backend.sideView(), 0);
        QTest::keyClick(window, Qt::Key_Y);
        QTRY_VERIFY(pane->isVisible());
        QQmlExpression crop(qmlContext(window), window, QString("startCrop()"));
        crop.evaluate();
        QTRY_VERIFY(!pane->isVisible());
        QQmlExpression uncrop(qmlContext(window), window, QString("cropping = false"));
        uncrop.evaluate();
        QTRY_VERIFY(pane->isVisible());

        // The left panel compares a snapshot or a step.
        backend.adjust(Adjustments::Exposure, 60);
        backend.finishAdjustment();
        QCOMPARE(backend.saveSnapshot("Bright"), QString("saved"));
        QQuickItem *compareSnapshot = nullptr;
        QTRY_VERIFY((compareSnapshot = item(window->contentItem(), "compareSnapshot_0")));
        QVERIFY(QMetaObject::invokeMethod(compareSnapshot, "clicked"));
        QTRY_COMPARE(item(window->contentItem(), "sideLabel")->property("text").toString(),
                     QString("Before: snapshot “Bright”"));
        QQuickItem *compareStep = nullptr;
        QTRY_VERIFY((compareStep = item(window->contentItem(), "compareStep_0")));
        QVERIFY(QMetaObject::invokeMethod(compareStep, "clicked"));
        QTRY_COMPARE(item(window->contentItem(), "sideLabel")->property("text").toString(),
                     QString("Before: history step 1"));

        // Pin this photo as the reference, then edit the other beside it; Shift+Y toggles it.
        QVERIFY(QMetaObject::invokeMethod(pin, "clicked"));
        QTRY_COMPARE(pin->property("text").toString(), QString("Unpin reference"));
        QVERIFY(!reference->isEnabled());
        backend.select(1);
        QTRY_VERIFY(backend.sourceReady());
        QTRY_VERIFY(reference->isEnabled());
        QTest::keyClick(window, Qt::Key_Y, Qt::ShiftModifier);
        QTRY_COMPARE(backend.sideView(), 2);
        QTRY_VERIFY(pane->isVisible() && backend.sideReady());
        QTRY_COMPARE(item(window->contentItem(), "sideLabel")->property("text").toString(),
                     QString("Reference: photo.png"));
        QCOMPARE(pin->property("text").toString(), QString("Pin as reference"));

        // Shift+Y turns the reference off again.
        QTest::keyClick(window, Qt::Key_Y, Qt::ShiftModifier);
        QTRY_VERIFY(!pane->isVisible());

        // A restored catalog clears the pane and the pin, and the buttons say so.
        QVERIFY(backend.toggleSideView(1));
        QTRY_VERIFY(beforeAfter->property("highlighted").toBool());
        QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog());
        backend.createCatalogBackup(QUrl::fromLocalFile(dir.filePath("backup.sqlite3")));
        QTRY_VERIFY(QFileInfo::exists(dir.filePath("backup.sqlite3")) && backend.canBackupCatalog());
        backend.restoreCatalogBackup(QUrl::fromLocalFile(dir.filePath("backup.sqlite3")));
        QTRY_VERIFY(backend.canBackupCatalog() && backend.sourceReady());
        QTRY_VERIFY(!beforeAfter->property("highlighted").toBool());
        QVERIFY(!pane->isVisible());
        QVERIFY(!reference->isEnabled());
        QCOMPARE(backend.referenceKey(), QString());
        QTRY_VERIFY(!backend.catalogSaving());
    }

    // Issue #16: the left panel's Versions section makes and removes a virtual copy (asking first),
    // the Info tab keeps the sidecar to the original, and the library copies marked photos.
    void historyPanelMakesAndRemovesVirtualCopies() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Theme theme(dir.path());
        Backend backend;
        CatalogTestPicker picker;
        backend.setPicker(&picker);
        QQmlApplicationEngine engine;
        engine.addImageProvider("photos", new PhotoProvider(backend));
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window && QTest::qWaitForWindowExposed(window));
        QImage photo(32, 20, QImage::Format_RGB32);
        photo.fill(Qt::gray);
        const auto path = dir.filePath("photo.png");
        QVERIFY(photo.save(path));
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(path)});
        QTRY_VERIFY(backend.sourceReady() && !backend.catalogSaving());

        auto *tabs = item(window->contentItem(), "adjustmentPanel");
        QVERIFY(tabs);
        QTRY_VERIFY(item(window->contentItem(), "historyPanel")->isVisible());
        auto *version = item(window->contentItem(), "versionStatus");
        auto *create = item(window->contentItem(), "createVirtualCopy");
        auto *remove = item(window->contentItem(), "removeVirtualCopy");
        auto *status = item(window->contentItem(), "snapshotStatus");
        QVERIFY(version && create && remove && status);
        QCOMPARE(version->property("text").toString(), QString("This is the original."));
        QVERIFY(create->isEnabled());
        QVERIFY(!remove->isVisible());
        // A sidecar write holds versions back, and the button follows it both ways.
        QCOMPARE(backend.writeSidecar(), QString("started"));
        QVERIFY(backend.sidecarWriting());
        QVERIFY(!create->isEnabled());
        QTRY_VERIFY(!backend.sidecarWriting());
        QTRY_VERIFY(create->isEnabled());

        // Make a copy of the open photo: the copy opens.
        backend.adjust(Adjustments::Exposure, 50);
        backend.finishAdjustment();
        QVERIFY(QMetaObject::invokeMethod(create, "clicked"));
        QTRY_VERIFY(backend.sourceReady());
        QVERIFY(backend.isVirtualCopy());
        QCOMPARE(backend.photos().size(), 2);
        QCOMPARE(status->property("text").toString(), QString("Made the virtual copy “Copy 1”."));
        QTRY_COMPARE(version->property("text").toString(),
                     QString("This is the virtual copy “Copy 1”, sharing the original's file."));
        QTRY_VERIFY(remove->isVisible());

        // The Info tab keeps the sidecar to the original.
        showPanel(tabs, "info");
        QTRY_VERIFY(item(window->contentItem(), "virtualCopySidecarNote")->isVisible());
        QVERIFY(!item(window->contentItem(), "writeSidecar")->isEnabled());
        QTRY_VERIFY(remove->isVisible());

        // Removing asks first, naming the copy; Cancel keeps it.
        auto *dialog = qobject_cast<QObject *>(window->findChild<QObject *>("removeVirtualCopyDialog"));
        QVERIFY(dialog);
        QVERIFY(QMetaObject::invokeMethod(remove, "clicked"));
        QTRY_VERIFY(dialog->property("opened").toBool());
        QCOMPARE(dialog->property("name").toString(), QString("Copy 1"));
        QVERIFY(QMetaObject::invokeMethod(dialog, "reject"));
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QCOMPARE(backend.photos().size(), 2);
        QVERIFY(QMetaObject::invokeMethod(remove, "clicked"));
        QTRY_VERIFY(dialog->property("opened").toBool());
        QQuickItem *confirm = nullptr;
        QTRY_VERIFY((confirm = item(window->contentItem(), "confirmRemoveVirtualCopy")) ||
                    (confirm = window->findChild<QQuickItem *>("confirmRemoveVirtualCopy")));
        QVERIFY(QMetaObject::invokeMethod(confirm, "clicked"));
        QTRY_VERIFY(backend.sourceReady());
        QCOMPARE(backend.photos().size(), 1);
        QVERIFY(!backend.isVirtualCopy());
        QCOMPARE(backend.values()[Adjustments::Exposure].toInt(), 50);
        QCOMPARE(status->property("text").toString(), QString("Removed the virtual copy “Copy 1”."));
        QTRY_VERIFY(!remove->isVisible());

        // The library makes one copy of each marked photo.
        auto *copyMarked = item(window->contentItem(), "copyMarked");
        QVERIFY(copyMarked);
        QVERIFY(!copyMarked->isEnabled());
        auto *grid = window->findChild<QObject *>("libraryGrid");
        QObject *library = grid ? grid : copyMarked->parent();
        while (library && !library->property("reviewKeys").isValid())
            library = library->parent();
        QVERIFY(library);
        library->setProperty("reviewKeys", QStringList{backend.libraryModel()->keyAt(0)});
        QTRY_VERIFY(copyMarked->isEnabled());
        QCOMPARE(copyMarked->property("text").toString(), QString("Virtual copies (1)"));
        QVERIFY(QMetaObject::invokeMethod(copyMarked, "clicked"));
        QCOMPARE(backend.photos().size(), 2);
        QTRY_VERIFY(!backend.catalogSaving());
    }

    // Issue #232: the library moves marked photos to the trash after a confirmation naming them (and
    // says why an original with virtual copies can't go), removes them from the catalog, undoes both,
    // renames the current photo, and creates, renames, and moves the chosen folder.
    void libraryManagesPhotoFilesAndFolders() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        TrashEnvironment trash(dir.path());
        Theme theme(dir.path());
        Backend backend;
        CatalogTestPicker picker;
        backend.setPicker(&picker);
        QQmlApplicationEngine engine;
        engine.addImageProvider("photos", new PhotoProvider(backend));
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window && QTest::qWaitForWindowExposed(window));
        const QString folder = dir.filePath("photos/in"), elsewhere = dir.filePath("photos/elsewhere");
        QVERIFY(QDir().mkpath(folder) && QDir().mkpath(elsewhere));
        // Three different pictures, so import skips none as a duplicate.
        const QString a = folder + "/a.png", b = folder + "/b.png", c = elsewhere + "/c.png";
        for (const auto &[path, color] : {std::pair<QString, QColor>{a, Qt::gray}, {b, Qt::darkCyan}, {c, Qt::red}}) {
            QImage photo(32, 20, QImage::Format_RGB32);
            photo.fill(color);
            QVERIFY(photo.save(path));
        }
        backend.openCatalog(dir.filePath("catalog.sqlite3"),
                            {QUrl::fromLocalFile(a), QUrl::fromLocalFile(b), QUrl::fromLocalFile(c)});
        QTRY_VERIFY(backend.photos().size() == 3 && backend.sourceReady() && !backend.busy());
        QVERIFY(write(folder + "/a.xmp", "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"/>\n"));
        QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog());
        const auto *model = backend.libraryModel();
        const QString keyA = model->keyAt(0), keyB = model->keyAt(1);
        QCOMPARE(model->pathAt(0), a);

        const auto find = [&](const char *name) {
            QQuickItem *found = item(window->contentItem(), name);
            return found ? found : window->findChild<QQuickItem *>(name);
        };
        auto *deleteMarked = find("deleteMarkedPhotos");
        auto *removeMarked = find("removeMarkedPhotos");
        auto *undo = find("undoFileOperation");
        QVERIFY(deleteMarked && removeMarked && undo);
        window->setProperty("showLibrary", true);
        QTRY_VERIFY(deleteMarked->isVisible() && removeMarked->isVisible());
        QObject *library = deleteMarked->parent();
        while (library && !library->property("reviewKeys").isValid())
            library = library->parent();
        QVERIFY(library);
        QVERIFY(!deleteMarked->isEnabled() && !removeMarked->isEnabled() && !undo->isVisible());

        // Move to trash asks first, naming the photo and its sidecar; Cancel keeps both.
        library->setProperty("reviewKeys", QStringList{keyA});
        QTRY_VERIFY(deleteMarked->isEnabled());
        QCOMPARE(deleteMarked->property("text").toString(), QString("Move to trash (1)…"));
        auto *dialog = window->findChild<QObject *>("deletePhotosDialog");
        QVERIFY(dialog);
        QVERIFY(QMetaObject::invokeMethod(deleteMarked, "clicked"));
        QTRY_VERIFY(dialog->property("opened").toBool());
        QQuickItem *text = nullptr, *confirm = nullptr;
        QTRY_VERIFY((text = find("deletePhotosText")) && (confirm = find("confirmDeletePhotos")));
        // The desktop trash brings back only files; the rest comes back only with Undo (issue #298).
        const QString onlyUndo = " Edits, and ratings or keywords that aren't in a sidecar, come back only with Undo, "
                                 "until the catalog is closed.";
        QCOMPARE(text->property("text").toString(),
                 "Move “a.png” to the trash? The sidecar “a.xmp” goes too. The photo leaves the catalog with its "
                 "edits. The desktop trash brings back only the files." + onlyUndo);
        QVERIFY(confirm->isVisible());
        QVERIFY(QMetaObject::invokeMethod(dialog, "reject"));
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QVERIFY(QFileInfo::exists(a) && QFileInfo::exists(folder + "/a.xmp"));
        QVERIFY(trash.trashedFiles().isEmpty());

        // Photos and sidecars are each counted on their own (issue #298).
        const QString several = "Move these 2 photos to the trash: “a.png”, “b.png”? %1The photos leave the catalog "
                                "with their edits. The desktop trash brings back only the files." + onlyUndo;
        const QString sidecarB = folder + "/b.xmp";
        for (const auto &[keys, sidecar, asks] : std::initializer_list<std::tuple<QStringList, bool, QString>>{
                 {{keyB}, false, "Move “b.png” to the trash? The photo leaves the catalog with its edits. The desktop "
                                 "trash brings back only the file." + onlyUndo},
                 {{keyA, keyB}, false, several.arg("The sidecar “a.xmp” goes too. ")},
                 {{keyA, keyB}, true, several.arg("These 2 sidecars go too: “a.xmp”, “b.xmp”. ")}}) {
            if (sidecar)
                QVERIFY(write(sidecarB, "another sidecar"));
            library->setProperty("reviewKeys", keys);
            QVERIFY(QMetaObject::invokeMethod(deleteMarked, "clicked"));
            QTRY_VERIFY(dialog->property("opened").toBool());
            QCOMPARE(text->property("text").toString(), asks);
            QVERIFY(QMetaObject::invokeMethod(dialog, "reject"));
            QTRY_VERIFY(!dialog->property("visible").toBool());
        }
        QVERIFY(QFile::remove(sidecarB));
        library->setProperty("reviewKeys", QStringList{keyA});

        // Confirmed, both go to the trash, the photo leaves the library, and Undo puts them back.
        QVERIFY(QMetaObject::invokeMethod(deleteMarked, "clicked"));
        QTRY_VERIFY(dialog->property("opened").toBool());
        QVERIFY(QMetaObject::invokeMethod(confirm, "clicked"));
        QTRY_VERIFY(backend.photos().size() == 2 && !backend.catalogTransfer());
        QCOMPARE(trash.trashedFiles(), (QStringList{"a.png", "a.xmp"}));
        QTRY_VERIFY(library->property("reviewKeys").toStringList().isEmpty());
        QTRY_VERIFY(undo->isVisible());
        QCOMPARE(undo->property("text").toString(), QString("Undo move to trash (1)"));
        QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog());
        QVERIFY(QMetaObject::invokeMethod(undo, "clicked"));
        QTRY_VERIFY(backend.photos().size() == 3 && !backend.catalogTransfer());
        QVERIFY(QFileInfo::exists(a) && QFileInfo::exists(folder + "/a.xmp"));
        QVERIFY(trash.trashedFiles().isEmpty());
        QTRY_VERIFY(!undo->isVisible());
        QCOMPARE(model->keyAt(0), keyA);

        // An original with a virtual copy: the dialog says why it can't go and offers no Move.
        QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog());
        QCOMPARE(backend.createVirtualCopies({keyA}), 1);
        QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog());
        library->setProperty("reviewKeys", QStringList{keyA});
        QVERIFY(QMetaObject::invokeMethod(deleteMarked, "clicked"));
        QTRY_VERIFY(dialog->property("opened").toBool());
        QTRY_VERIFY(text->property("text").toString().contains("still has virtual copies (1)"));
        QVERIFY(!confirm->isVisible());
        QVERIFY(QMetaObject::invokeMethod(dialog, "reject"));
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QVERIFY(QFileInfo::exists(a));

        // Remove from catalog takes the original and its copy; Undo brings both back.
        QTRY_VERIFY(removeMarked->isEnabled());
        QCOMPARE(removeMarked->property("text").toString(), QString("Remove from catalog (1)"));
        QVERIFY(QMetaObject::invokeMethod(removeMarked, "clicked"));
        QCOMPARE(backend.photos().size(), 2);
        QVERIFY(library->property("reviewKeys").toStringList().isEmpty());
        QTRY_VERIFY(undo->isVisible());
        QCOMPARE(undo->property("text").toString(), QString("Undo remove (2)"));
        QVERIFY(QFileInfo::exists(a));
        QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog() && backend.canEditVersions());
        QVERIFY(QMetaObject::invokeMethod(undo, "clicked"));
        QCOMPARE(backend.photos().size(), 4);
        QTRY_VERIFY(!undo->isVisible());
        QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog());

        // Rename the current photo: a taken name is refused in the dialog, which stays open.
        auto *grid = window->findChild<QObject *>("libraryGrid");
        QVERIFY(grid);
        grid->setProperty("currentIndex", model->rowForKey(keyB));
        auto *rename = find("renameLibraryPhoto");
        QVERIFY(rename);
        QTRY_VERIFY(rename->isEnabled());
        QVERIFY(write(folder + "/taken.png", "taken"));
        auto *renameDialog = window->findChild<QObject *>("renamePhotoDialog");
        QVERIFY(renameDialog);
        QVERIFY(QMetaObject::invokeMethod(rename, "clicked"));
        QTRY_VERIFY(renameDialog->property("opened").toBool());
        QQuickItem *renameField = nullptr, *renameConfirm = nullptr, *renameError = nullptr;
        QTRY_VERIFY((renameField = find("renamePhotoName")) && (renameConfirm = find("confirmRenamePhoto")) &&
                    (renameError = find("renamePhotoError")));
        QCOMPARE(renameField->property("text").toString(), QString("b.png"));
        renameField->setProperty("text", "taken.png");
        QVERIFY(QMetaObject::invokeMethod(renameConfirm, "clicked"));
        QVERIFY(renameError->property("text").toString().contains("already taken"));
        QVERIFY(renameDialog->property("visible").toBool());
        renameField->setProperty("text", "fresh.png");
        QVERIFY(QMetaObject::invokeMethod(renameConfirm, "clicked"));
        QTRY_VERIFY(!renameDialog->property("visible").toBool());
        QTRY_VERIFY(!backend.catalogTransfer() && QFileInfo::exists(folder + "/fresh.png"));
        QVERIFY(!QFileInfo::exists(b));
        QCOMPARE(model->pathAt(model->rowForKey(keyB)), folder + "/fresh.png");
        QCOMPARE(QFile(folder + "/taken.png").size(), 5);
        QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog());

        // Folders: a new folder in the chosen one, then it renamed and moved, with its photos.
        auto *newFolder = find("newLibraryFolder");
        auto *renameFolder = find("renameLibraryFolder");
        auto *moveFolder = find("moveLibraryFolder");
        QVERIFY(newFolder && renameFolder && moveFolder);
        QVERIFY(!newFolder->isEnabled() && !renameFolder->isEnabled() && !moveFolder->isEnabled());
        backend.libraryModel()->setFolder(folder);
        QTRY_VERIFY(newFolder->isEnabled() && renameFolder->isEnabled() && moveFolder->isEnabled());
        auto *nameDialog = window->findChild<QObject *>("folderNameDialog");
        QVERIFY(nameDialog);
        QVERIFY(QMetaObject::invokeMethod(newFolder, "clicked"));
        QTRY_VERIFY(nameDialog->property("opened").toBool());
        QQuickItem *nameField = nullptr, *nameConfirm = nullptr;
        QTRY_VERIFY((nameField = find("folderName")) && (nameConfirm = find("confirmFolderName")));
        nameField->setProperty("text", "2026");
        QVERIFY(QMetaObject::invokeMethod(nameConfirm, "clicked"));
        QTRY_VERIFY(!nameDialog->property("visible").toBool());
        QVERIFY(QFileInfo(folder + "/2026").isDir());
        QVERIFY(backend.libraryModel()->folders().contains(folder + "/2026"));

        QVERIFY(QMetaObject::invokeMethod(renameFolder, "clicked"));
        QTRY_VERIFY(nameDialog->property("opened").toBool());
        QCOMPARE(nameField->property("text").toString(), QString("in"));
        nameField->setProperty("text", "trip");
        QVERIFY(QMetaObject::invokeMethod(nameConfirm, "clicked"));
        QTRY_VERIFY(!nameDialog->property("visible").toBool());
        const QString trip = dir.filePath("photos/trip");
        QTRY_VERIFY(!backend.catalogTransfer() && backend.libraryModel()->folder() == trip);
        QVERIFY(QFileInfo(trip + "/2026").isDir() && QFileInfo::exists(trip + "/a.png"));
        QCOMPARE(model->pathAt(model->rowForKey(keyA)), trip + "/a.png");
        QTRY_VERIFY(!backend.catalogSaving() && backend.canBackupCatalog());

        auto *moveDialog = window->findChild<QObject *>("moveFolderDialog");
        QVERIFY(moveDialog);
        QVERIFY(QMetaObject::invokeMethod(moveFolder, "clicked"));
        QTRY_VERIFY(moveDialog->property("opened").toBool());
        const QStringList targets = moveDialog->property("targets").toStringList();
        QVERIFY(targets.contains(elsewhere));
        QVERIFY(!targets.contains(trip) && !targets.contains(trip + "/2026"));
        QQuickItem *target = nullptr, *moveConfirm = nullptr;
        QTRY_VERIFY((target = find("moveFolderTarget")) && (moveConfirm = find("confirmMoveFolder")));
        target->setProperty("currentIndex", targets.indexOf(elsewhere));
        QVERIFY(QMetaObject::invokeMethod(moveConfirm, "clicked"));
        QTRY_VERIFY(!moveDialog->property("visible").toBool());
        QTRY_VERIFY(!backend.catalogTransfer() && backend.libraryModel()->folder() == elsewhere + "/trip");
        QVERIFY(!QFileInfo::exists(trip));
        QCOMPARE(model->pathAt(model->rowForKey(keyA)), elsewhere + "/trip/a.png");
        QCOMPARE(model->pathAt(model->rowForKey(keyB)), elsewhere + "/trip/fresh.png");
        QVERIFY(QFileInfo::exists(elsewhere + "/trip/a.xmp"));
        QTRY_VERIFY(!backend.catalogSaving());
    }

    // Issue #16: the History tab saves, restores, renames, and deletes snapshots, and goes back to a
    // history step.
    void historyPanelKeepsSnapshotsAndSteps() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Theme theme(dir.path());
        Backend backend;
        CatalogTestPicker picker;
        backend.setPicker(&picker);
        QQmlApplicationEngine engine;
        engine.addImageProvider("photos", new PhotoProvider(backend));
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window && QTest::qWaitForWindowExposed(window));
        QImage photo(32, 20, QImage::Format_RGB32);
        photo.fill(Qt::gray);
        const auto path = dir.filePath("photo.png");
        QVERIFY(photo.save(path));
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(path)});
        QTRY_VERIFY(backend.sourceReady() && !backend.catalogSaving());

        auto *tabs = item(window->contentItem(), "adjustmentPanel");
        auto *panel = item(window->contentItem(), "historyPanel");
        // In the left panel, beside the sliders (issue #254).
        QVERIFY(tabs && panel && panel->isVisible() && tabs->isVisible());
        auto *name = item(window->contentItem(), "snapshotName");
        auto *save = item(window->contentItem(), "saveSnapshot");
        auto *status = item(window->contentItem(), "snapshotStatus");
        QVERIFY(name && save && status);
        QVERIFY(!save->isEnabled());

        // Save a snapshot of the unedited photo, then edit and save another.
        name->setProperty("text", "Plain");
        QTRY_VERIFY(save->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(save, "clicked"));
        QCOMPARE(status->property("text").toString(), QString("Saved the snapshot “Plain”."));
        QCOMPARE(name->property("text").toString(), QString());
        backend.adjust(Adjustments::Exposure, 70);
        backend.finishAdjustment();
        name->setProperty("text", "plain");
        QVERIFY(QMetaObject::invokeMethod(save, "clicked"));
        QCOMPARE(status->property("text").toString(), QString("This photo already has a snapshot with that name."));
        name->setProperty("text", "Bright");
        QVERIFY(QMetaObject::invokeMethod(save, "clicked"));
        QCOMPARE(backend.snapshots().size(), 2);

        // The history lists each step by what it changed; choosing the first goes back to it.
        QTRY_VERIFY(item(window->contentItem(), "historyStep_1"));
        QCOMPARE(item(window->contentItem(), "historyStep_0")->property("text").toString(), QString("Start"));
        auto *tone = item(window->contentItem(), "historyStep_1");
        QCOMPARE(tone->property("text").toString(), QString("Tone"));
        QVERIFY(tone->property("highlighted").toBool());
        QVERIFY(QMetaObject::invokeMethod(item(window->contentItem(), "historyStep_0"), "clicked"));
        QCOMPARE(backend.historyStep(), 0);
        QCOMPARE(backend.values()[Adjustments::Exposure].toInt(), 0);
        QTRY_VERIFY(!tone->property("highlighted").toBool());

        // Restore a snapshot: a new step, which Undo takes back.
        QVERIFY(QMetaObject::invokeMethod(item(window->contentItem(), "restoreSnapshot_1"), "clicked"));
        QCOMPARE(backend.values()[Adjustments::Exposure].toInt(), 70);
        QCOMPARE(status->property("text").toString(), QString("Restored “Bright”. Undo takes it back."));
        QCOMPARE(backend.historyStep(), 1);

        // Rename: the field replaces the name until Return; Escape would cancel.
        QVERIFY(QMetaObject::invokeMethod(item(window->contentItem(), "renameSnapshot_0"), "clicked"));
        QQuickItem *field = nullptr;
        QTRY_VERIFY((field = item(window->contentItem(), "renameSnapshotField_0")));
        QTRY_VERIFY(field->hasActiveFocus());
        QVERIFY(panel->property("editingText").toBool());
        // A refresh while typing keeps what is typed.
        field->setProperty("text", "Typed");
        backend.adjust(Adjustments::Exposure, 20);
        backend.finishAdjustment();
        QCOMPARE(item(window->contentItem(), "renameSnapshotField_0"), field);
        QCOMPARE(field->property("text").toString(), QString("Typed"));
        // Collapsing the section cancels the rename, so the window's shortcuts work again.
        setSection(panel, "snapshots", false);
        QTRY_VERIFY(!panel->property("editingText").toBool());
        QVERIFY(!item(window->contentItem(), "renameSnapshotField_0"));
        setSection(panel, "snapshots", true);
        QTRY_VERIFY(item(window->contentItem(), "renameSnapshot_0")->isVisible());
        QVERIFY(!item(window->contentItem(), "renameSnapshotField_0"));
        QCOMPARE(backend.snapshots()[0].toMap()["name"].toString(), QString("Plain"));
        backend.undo();
        QVERIFY(QMetaObject::invokeMethod(item(window->contentItem(), "renameSnapshot_0"), "clicked"));
        QTRY_VERIFY((field = item(window->contentItem(), "renameSnapshotField_0")));
        QTRY_VERIFY(field->hasActiveFocus());
        field->setProperty("text", "Untouched");
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE(backend.snapshots()[0].toMap()["name"].toString(), QString("Untouched"));
        QTRY_VERIFY(!item(window->contentItem(), "renameSnapshotField_0"));

        // Delete asks for a second press.
        auto *remove = item(window->contentItem(), "deleteSnapshot_1");
        QVERIFY(QMetaObject::invokeMethod(remove, "clicked"));
        QCOMPARE(backend.snapshots().size(), 2);
        QCOMPARE(remove->property("text").toString(), QString("Delete?"));
        QVERIFY(QMetaObject::invokeMethod(remove, "clicked"));
        QCOMPARE(backend.snapshots().size(), 1);
        QCOMPARE(status->property("text").toString(), QString("Deleted the snapshot “Bright”."));

        QTRY_VERIFY(!backend.catalogSaving());
    }

    // Issue #15: the import dialog applies a chosen edit preset to the new photos, and stays open to
    // say so when the preset was deleted meanwhile.
    void importDialogAppliesAnEditPreset() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray previousConfig = qgetenv("XDG_CONFIG_HOME");
        const bool hadPreviousConfig = qEnvironmentVariableIsSet("XDG_CONFIG_HOME");
        const auto restoreConfig = qScopeGuard([&] {
            hadPreviousConfig ? qputenv("XDG_CONFIG_HOME", previousConfig) : qunsetenv("XDG_CONFIG_HOME");
        });
        qputenv("XDG_CONFIG_HOME", dir.filePath("config").toUtf8());
        Adjustments look;
        look.values[Adjustments::Exposure] = 55;
        const auto preset = makeEditPreset("Bright", {"tone"}, QSize(10, 10), look);
        QVERIFY(preset && saveEditPresets(editPresetsPath(), {*preset}).isEmpty());

        Theme theme(dir.path());
        Backend backend;
        CatalogTestPicker picker;
        backend.setPicker(&picker);
        QQmlApplicationEngine engine;
        engine.addImageProvider("photos", new PhotoProvider(backend));
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window && QTest::qWaitForWindowExposed(window));
        backend.openCatalog(dir.filePath("catalog.sqlite3"));
        QTRY_VERIFY(!backend.busy() && backend.catalogLoadError().isEmpty());
        // Different pixels: an exact duplicate would be skipped.
        const auto photo = [&](const QString &name, QColor color) {
            QImage image(40, 30, QImage::Format_RGB32);
            image.fill(color);
            const QString path = dir.filePath(name);
            return image.save(path) ? path : QString();
        };
        const QString first = photo("first.png", Qt::darkCyan), second = photo("second.png", Qt::darkMagenta);
        QVERIFY(!first.isEmpty() && !second.isEmpty());

        auto *importDialog = window->findChild<QObject *>("importSelectionDialog");
        QVERIFY(importDialog);
        auto *confirmImport = importDialog->findChild<QObject *>("confirmImport");
        auto *presetBox = importDialog->findChild<QObject *>("importPreset");
        auto *missing = importDialog->findChild<QObject *>("importPresetMissing");
        QVERIFY(confirmImport && presetBox && missing);
        emit picker.openSelected({QUrl::fromLocalFile(first)});
        QTRY_VERIFY(importDialog->property("opened").toBool());
        QCOMPARE(presetBox->property("count").toInt(), 2);
        QCOMPARE(presetBox->property("currentText").toString(), QString("None"));
        QVERIFY(QMetaObject::invokeMethod(presetBox, "activated", Q_ARG(int, 1)));
        QTRY_COMPARE(presetBox->property("currentText").toString(), QString("Bright"));
        QVERIFY(QMetaObject::invokeMethod(confirmImport, "clicked"));
        QTRY_VERIFY(!backend.busy() && !importDialog->property("visible").toBool());
        QTRY_VERIFY(backend.sourceReady());
        QCOMPARE(backend.values().at(Adjustments::Exposure).toInt(), 55);

        // The choice is kept for the next import, until the preset is deleted while the dialog is open.
        emit picker.openSelected({QUrl::fromLocalFile(second)});
        QTRY_VERIFY(importDialog->property("opened").toBool());
        QCOMPARE(presetBox->property("currentText").toString(), QString("Bright"));
        QCOMPARE(backend.deleteEditPreset("Bright"), QString("deleted"));
        QVERIFY(QMetaObject::invokeMethod(confirmImport, "clicked"));
        QTRY_VERIFY(missing->property("visible").toBool());
        QVERIFY(importDialog->property("opened").toBool());
        QCOMPARE(backend.photoModel()->rowCount(), 1);
        QCOMPARE(missing->property("text").toString(), QString("That preset no longer exists. Choose another, or None."));
        QCOMPARE(presetBox->property("currentText").toString(), QString("None"));
        QVERIFY(QMetaObject::invokeMethod(confirmImport, "clicked"));
        QTRY_VERIFY(!backend.busy() && backend.photoModel()->rowCount() == 2 && !importDialog->property("visible").toBool());

        // A preset saved again under another case is the same preset: the menu names it as stored.
        const auto renamed = makeEditPreset("bright", {"tone"}, QSize(10, 10), look);
        QVERIFY(renamed && saveEditPresets(editPresetsPath(), {*renamed}).isEmpty());
        importDialog->setProperty("presetName", "Bright");
        const QString third = photo("third.png", Qt::darkYellow);
        emit picker.openSelected({QUrl::fromLocalFile(third)});
        QTRY_VERIFY(importDialog->property("opened").toBool());
        QCOMPARE(importDialog->property("presetName").toString(), QString("bright"));
        QCOMPARE(presetBox->property("currentText").toString(), QString("bright"));
        // A presets file that can't be read refuses the import and says why.
        QVERIFY(write(editPresetsPath(), "{\"version\":9}"));
        QVERIFY(QMetaObject::invokeMethod(confirmImport, "clicked"));
        QTRY_COMPARE(missing->property("text").toString(), QString("The edit presets file can't be read. Fix it, or import with None."));
        QVERIFY(missing->property("visible").toBool() && importDialog->property("opened").toBool());
        QCOMPARE(backend.photoModel()->rowCount(), 2);
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!importDialog->property("visible").toBool());
        QTRY_VERIFY(!backend.catalogSaving());
    }

    // Issue #235: the IPTC fields in the Info tab, a metadata preset saved from them and applied to marked
    // photos in the library, and on import.
    void windowEditsIptcFieldsAndAppliesMetadataPresets() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray previousConfig = qgetenv("XDG_CONFIG_HOME");
        const bool hadPreviousConfig = qEnvironmentVariableIsSet("XDG_CONFIG_HOME");
        const auto restoreConfig = qScopeGuard([&] {
            hadPreviousConfig ? qputenv("XDG_CONFIG_HOME", previousConfig) : qunsetenv("XDG_CONFIG_HOME");
        });
        qputenv("XDG_CONFIG_HOME", dir.filePath("config").toUtf8());
        Theme theme(dir.path());
        Backend backend;
        CatalogTestPicker picker;
        backend.setPicker(&picker);
        QQmlApplicationEngine engine;
        engine.addImageProvider("photos", new PhotoProvider(backend));
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window && QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));
        const auto photo = [&](const QString &name, QColor color) {
            QImage image(40, 30, QImage::Format_RGB32);
            image.fill(color);
            const QString path = dir.filePath(name);
            return image.save(path) ? path : QString();
        };
        const QString first = photo("first.png", Qt::darkCyan), second = photo("second.png", Qt::darkMagenta);
        const QString third = photo("third.png", Qt::darkYellow);
        QVERIFY(!first.isEmpty() && !second.isEmpty() && !third.isEmpty());
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(first), QUrl::fromLocalFile(second)});
        QTRY_VERIFY(!backend.busy() && backend.sourceReady() && backend.photoModel()->rowCount() == 2);
        QTRY_VERIFY(!backend.catalogSaving());

        auto *tabs = item(window->contentItem(), "adjustmentPanel");
        auto *panel = item(window->contentItem(), "metadataPanel");
        QVERIFY(tabs && panel);
        showPanel(tabs, "info");
        QTRY_VERIFY(panel->isVisible());
        // Every IPTC field, each with its own accessible name.
        const auto accessibleName = [&](QQuickItem *field) {
            QQmlExpression name(qmlContext(field), field, "Accessible.name");
            return name.evaluate().toString();
        };
        QSet<QString> names;
        for (const auto &field : iptc::fields) {
            auto *edit = item(window->contentItem(), QString("metadataField-") + field.key);
            QVERIFY2(edit && edit->isVisible() && edit->isEnabled(), field.key);
            names.insert(accessibleName(edit));
        }
        QCOMPARE(names.size(), qsizetype(iptc::FieldCount));
        QVERIFY(!names.contains(QString()));
        // Typing into one saves on Return, with the single-key shortcuts left alone.
        auto *headline = item(window->contentItem(), "metadataField-headline");
        headline->forceActiveFocus();
        for (const char key : std::string(" News E "))
            QTest::keyClick(window, key);
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE(backend.metadata().value("headline").toString(), QString("News E"));
        QCOMPARE(tabs->property("showing").toString(), QString("info"));
        // The multiline fields keep their lines; a change from the backend reaches the field.
        QCOMPARE(backend.setMetadataField("usageTerms", "Editorial\nonly"), QString());
        QCOMPARE(item(window->contentItem(), "metadataField-usageTerms")->property("text").toString(),
                 QString("Editorial\nonly"));
        QCOMPARE(backend.setMetadataField("city", "Copenhagen"), QString());
        QCOMPARE(item(window->contentItem(), "metadataField-city")->property("text").toString(), QString("Copenhagen"));

        // Saved as a preset: the filled-in fields are chosen to start with, and one chosen empty clears.
        auto *showPresets = item(window->contentItem(), "metadataPresets");
        QVERIFY(showPresets && showPresets->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(showPresets, "clicked"));
        auto *name = item(window->contentItem(), "metadataPresetName");
        auto *save = item(window->contentItem(), "saveMetadataPreset");
        auto *presetStatus = item(window->contentItem(), "metadataPresetStatus");
        auto *state = item(window->contentItem(), "metadataPresetField_state");
        auto *city = item(window->contentItem(), "metadataPresetField_city");
        auto *title = item(window->contentItem(), "metadataPresetField_title");
        QVERIFY(name && save && presetStatus && state && city && title);
        QTRY_VERIFY(name->isVisible());
        QVERIFY(city->property("checked").toBool() && !state->property("checked").toBool());
        QVERIFY(!title->property("checked").toBool());
        QVERIFY(!item(window->contentItem(), "metadataPresetField_captureOverride"));
        QVERIFY(QMetaObject::invokeMethod(state, "toggle"));
        QVERIFY(QMetaObject::invokeMethod(state, "toggled"));
        QVERIFY(!save->isEnabled());
        name->setProperty("text", "Desk");
        QTRY_VERIFY(save->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(save, "clicked"));
        QTRY_COMPARE(presetStatus->property("text").toString(), QString("Preset saved."));
        QCOMPARE(backend.metadataPresets().size(), 1);
        QCOMPARE(backend.metadataPresets()[0].toMap().value("fields").toMap(),
                 (QVariantMap{{"city", "Copenhagen"}, {"headline", "News E"}, {"state", ""},
                              {"usageTerms", "Editorial\nonly"}}));
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!name->isVisible());

        // Applied to the marked photos from the library.
        auto *libraryToggle = item(window->contentItem(), "libraryModule");
        auto *grid = item(window->contentItem(), "libraryGrid");
        QVERIFY(libraryToggle && grid);
        QVERIFY(QMetaObject::invokeMethod(libraryToggle, "clicked"));
        QTRY_VERIFY(grid->isVisible() && grid->hasActiveFocus());
        auto *toMarked = item(window->contentItem(), "metadataPresetsToMarked");
        QVERIFY(toMarked);
        QTRY_VERIFY(toMarked->isVisible() && !toMarked->isEnabled());
        grid->setProperty("currentIndex", 1);
        QTRY_COMPARE(grid->property("currentItem").value<QObject *>()->property("photoKey").toString(),
                     photoKey(backend.photoModel(), second));
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_COMPARE(toMarked->property("text").toString(), QString("Metadata preset (1)…"));
        QVERIFY(QMetaObject::invokeMethod(toMarked, "clicked"));
        auto *apply = item(window->contentItem(), "applyMetadataPreset_0");
        QVERIFY(apply);
        QTRY_VERIFY(apply->isVisible());
        // Nothing is shown to save from in the library.
        QVERIFY(!name->isVisible());
        QVERIFY(QMetaObject::invokeMethod(apply, "clicked"));
        QTRY_VERIFY(!apply->isVisible());
        auto *status = item(window->contentItem(), "operationStatus");
        QVERIFY(status);
        QTRY_COMPARE(status->property("text").toString(), QString("Metadata preset applied to photos (1)."));
        backend.select(backend.photoModel()->rowForPath(second));
        QCOMPARE(backend.metadata().value("headline").toString(), QString("News E"));
        QCOMPARE(backend.metadata().value("city").toString(), QString("Copenhagen"));

        // Chosen on import.
        auto *importDialog = window->findChild<QObject *>("importSelectionDialog");
        QVERIFY(importDialog);
        auto *confirmImport = importDialog->findChild<QObject *>("confirmImport");
        auto *presetBox = importDialog->findChild<QObject *>("importMetadataPreset");
        QVERIFY(confirmImport && presetBox);
        emit picker.openSelected({QUrl::fromLocalFile(third)});
        QTRY_VERIFY(importDialog->property("opened").toBool());
        QCOMPARE(presetBox->property("count").toInt(), 2);
        QCOMPARE(presetBox->property("currentText").toString(), QString("None"));
        QVERIFY(QMetaObject::invokeMethod(presetBox, "activated", Q_ARG(int, 1)));
        QTRY_COMPARE(presetBox->property("currentText").toString(), QString("Desk"));
        QVERIFY(QMetaObject::invokeMethod(confirmImport, "clicked"));
        QTRY_VERIFY(!backend.busy() && backend.photoModel()->rowCount() == 3 && !importDialog->property("visible").toBool());
        backend.select(backend.photoModel()->rowForPath(third));
        QCOMPARE(backend.metadata().value("headline").toString(), QString("News E"));
        QCOMPARE(backend.metadata().value("usageTerms").toString(), QString("Editorial\nonly"));
        QTRY_VERIFY(!backend.catalogSaving());
        QVERIFY(backend.catalogSaveError().isEmpty());
    }

    void windowImportsAndRelinksFolderSelection() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Theme theme(dir.path());
        Backend backend;
        CatalogTestPicker picker;
        backend.setPicker(&picker);

        QQmlApplicationEngine engine;
        engine.addImageProvider("photos", new PhotoProvider(backend));
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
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

    void exportsTheShownPhotosFromTheLibrary() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray previous = qgetenv("XDG_CONFIG_HOME");
        const bool hadPrevious = qEnvironmentVariableIsSet("XDG_CONFIG_HOME");
        const auto restore = qScopeGuard([&] {
            hadPrevious ? qputenv("XDG_CONFIG_HOME", previous) : qunsetenv("XDG_CONFIG_HOME");
        });
        qputenv("XDG_CONFIG_HOME", dir.filePath("config").toUtf8());
        Theme theme(dir.path());
        Backend backend;
        CatalogTestPicker picker;
        backend.setPicker(&picker);
        QQmlApplicationEngine engine;
        engine.addImageProvider("photos", new PhotoProvider(backend));
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));
        QList<QUrl> photos;
        for (const auto &[name, color] : {std::pair{"a.png", Qt::green}, {"b.png", Qt::blue}}) {
            QImage image(32, 20, QImage::Format_RGB32);
            image.fill(color);
            QVERIFY(image.save(dir.filePath(name)));
            photos << QUrl::fromLocalFile(dir.filePath(name));
        }
        backend.openCatalog(dir.filePath("catalog.sqlite3"), photos);
        QTRY_VERIFY(backend.sourceReady() && !backend.busy() && backend.shownPhotoCount() == 2);

        auto *dialog = window->findChild<QObject *>("exportOptionsDialog");
        auto *choose = window->findChild<QQuickItem *>("chooseExportDestination");
        auto *nameTemplate = window->findChild<QQuickItem *>("exportNameTemplate");
        auto *example = window->findChild<QQuickItem *>("exportNameExample");
        auto *exportShown = item(window->contentItem(), "exportShownPhotos");
        auto *libraryToggle = item(window->contentItem(), "libraryModule");
        auto *status = item(window->contentItem(), "operationStatus");
        QVERIFY(dialog && choose && nameTemplate && example && exportShown && libraryToggle && status);

        // Only the library offers it, by button or Ctrl+Shift+S.
        QVERIFY(!exportShown->isVisible());
        QTest::keyClick(window, Qt::Key_S, Qt::ControlModifier | Qt::ShiftModifier);
        QVERIFY(!dialog->property("opened").toBool());
        QVERIFY(QMetaObject::invokeMethod(libraryToggle, "clicked"));
        QTRY_VERIFY(exportShown->isVisible());
        QTest::keyClick(window, Qt::Key_S, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_VERIFY(dialog->property("opened").toBool());
        QCOMPARE(dialog->property("title").toString(), QString("Export photos (2)"));
        QCOMPARE(choose->property("text").toString(), QString("Choose folder"));
        QCOMPARE(example->property("text").toString(), QString("First file: a-edited.jpg. Taken names are numbered."));
        nameTemplate->setProperty("text", "{nam}");
        QVERIFY(!choose->property("enabled").toBool());
        nameTemplate->setProperty("text", "web-{counter}");
        QCOMPARE(example->property("text").toString(), QString("First file: web-001.jpg. Taken names are numbered."));
        // The batch's format menu names the files; JPEG XL, then back to JPEG.
        auto *format = window->findChild<QQuickItem *>("exportBatchFormat");
        QVERIFY(format && format->isVisible());
        // 16 bits is offered for every format but JPEG (issue #12).
        auto *deep = window->findChild<QQuickItem *>("exportHighBitDepth");
        QVERIFY(deep && deep->isVisible());
        QVERIFY(!deep->isEnabled());
        format->setProperty("currentIndex", 4);
        QCOMPARE(example->property("text").toString(), QString("First file: web-001.jxl. Taken names are numbered."));
        QVERIFY(deep->isEnabled());
        format->setProperty("currentIndex", 0);
        QVERIFY(!deep->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(choose, "clicked"));
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QCOMPARE(picker.exportFolderRequests, 1);
        QCOMPARE(picker.exportRequests, 0);

        // The chosen folder receives both, and the status line says so.
        QVERIFY(QDir(dir.path()).mkpath("out"));
        emit picker.exportFolderSelected(QUrl::fromLocalFile(dir.filePath("out")));
        QTRY_COMPARE(status->property("text").toString(), QString("Photos exported (2)."));
        QCOMPARE(QDir(dir.filePath("out")).entryList(QDir::Files), (QStringList{"web-001.jpg", "web-002.jpg"}));
        // The queue opened with the export and lists each photo with the file it was written to; the
        // status line can open it again (issue #11).
        auto *queue = window->findChild<QObject *>("exportQueue");
        auto *jobs = window->findChild<QQuickItem *>("exportQueueJobs");
        auto *retry = window->findChild<QQuickItem *>("exportQueueRetry");
        auto *showQueue = window->findChild<QQuickItem *>("showExportQueue");
        QVERIFY(queue && jobs && retry && showQueue);
        QTRY_VERIFY(queue->property("opened").toBool());
        QTRY_COMPARE(jobs->property("count").toInt(), 2);
        QCOMPARE(backend.batchQueue()->data(backend.batchQueue()->index(1, 0), Qt::UserRole + 4).toString(),
                 QString("web-002.jpg"));
        QVERIFY(!retry->isEnabled());
        // What the rows show, not only what the model holds.
        QStringList states, details;
        // Delegates are visual children of the list, so walk the item tree.
        const std::function<void(QQuickItem *)> collect = [&](QQuickItem *from) {
            for (QQuickItem *child : from->childItems()) {
                if (child->objectName() == "exportQueueState")
                    states << child->property("text").toString();
                else if (child->objectName() == "exportQueueDetail")
                    details << child->property("text").toString();
                collect(child);
            }
        };
        collect(jobs);
        QCOMPARE(states, (QStringList{"Exported", "Exported"}));
        details.sort();
        QCOMPARE(details, (QStringList{"web-001.jpg", "web-002.jpg"}));
        QMetaObject::invokeMethod(queue, "close");
        QTRY_VERIFY(!queue->property("visible").toBool());
        QVERIFY(showQueue->isVisible());
        QVERIFY(QMetaObject::invokeMethod(showQueue, "clicked"));
        QTRY_VERIFY(queue->property("opened").toBool());
        QMetaObject::invokeMethod(queue, "close");
        QTRY_VERIFY(!queue->property("visible").toBool());

        // Batch mode opens with the defaults again, and the single-photo dialog is unchanged.
        QVERIFY(QMetaObject::invokeMethod(exportShown, "clicked"));
        QTRY_VERIFY(dialog->property("opened").toBool());
        QCOMPARE(nameTemplate->property("text").toString(), QString("{name}-edited"));
        QMetaObject::invokeMethod(dialog, "reject");
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QVERIFY(QMetaObject::invokeMethod(item(window->contentItem(), "developModule"), "clicked"));
        QTRY_VERIFY(!exportShown->isVisible());
        QTest::keyClick(window, Qt::Key_S, Qt::ControlModifier);
        QTRY_VERIFY(dialog->property("opened").toBool());
        QCOMPARE(dialog->property("title").toString(), QString("Export photo"));
        QCOMPARE(choose->property("text").toString(), QString("Choose destination"));

        // A folder that isn't one is reported, and nothing runs.
        QMetaObject::invokeMethod(dialog, "reject");
        QTRY_VERIFY(!dialog->property("visible").toBool());
        backend.chooseBatchExportFolder();
        emit picker.exportFolderSelected(QUrl::fromLocalFile(dir.filePath("absent")));
        QTRY_COMPARE(status->property("text").toString(), QString("Choose an existing writable folder for the export."));
        QVERIFY(!backend.busy());
    }

    void exportDialogSavesAppliesAndDeletesPresets() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray previous = qgetenv("XDG_CONFIG_HOME");
        const bool hadPrevious = qEnvironmentVariableIsSet("XDG_CONFIG_HOME");
        const auto restore = qScopeGuard([&] {
            hadPrevious ? qputenv("XDG_CONFIG_HOME", previous) : qunsetenv("XDG_CONFIG_HOME");
        });
        qputenv("XDG_CONFIG_HOME", dir.filePath("config").toUtf8());
        Theme theme(dir.path());
        Backend backend;
        CatalogTestPicker picker;
        backend.setPicker(&picker);
        QQmlApplicationEngine engine;
        engine.addImageProvider("photos", new PhotoProvider(backend));
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));
        const auto photo = dir.filePath("photo.png");
        // Stripes, so sharpening shows.
        QImage image(32, 20, QImage::Format_RGB32);
        for (int y = 0; y < 20; ++y)
            for (int x = 0; x < 32; ++x)
                image.setPixel(x, y, (x / 4) % 2 ? qRgb(30, 200, 40) : qRgb(220, 60, 90));
        QVERIFY(image.save(photo));
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(photo)});
        QTRY_VERIFY(backend.sourceReady() && !backend.busy());

        auto *dialog = window->findChild<QObject *>("exportOptionsDialog");
        auto *metadata = window->findChild<QQuickItem *>("exportIncludeMetadata");
        auto *quality = window->findChild<QQuickItem *>("exportQuality");
        auto *limit = window->findChild<QQuickItem *>("exportLimitSize");
        auto *longEdge = window->findChild<QQuickItem *>("exportLongEdge");
        auto *presetBox = window->findChild<QQuickItem *>("exportPreset");
        auto *name = window->findChild<QQuickItem *>("exportPresetName");
        auto *save = window->findChild<QQuickItem *>("saveExportPreset");
        auto *remove = window->findChild<QQuickItem *>("deleteExportPreset");
        auto *status = window->findChild<QQuickItem *>("exportPresetStatus");
        auto *choose = window->findChild<QQuickItem *>("chooseExportDestination");
        auto *nameTemplate = window->findChild<QQuickItem *>("exportNameTemplate");
        auto *example = window->findChild<QQuickItem *>("exportNameExample");
        auto *sharpening = window->findChild<QQuickItem *>("exportSharpening");
        auto *watermarkText = window->findChild<QQuickItem *>("exportWatermarkText");
        auto *watermarkPosition = window->findChild<QQuickItem *>("exportWatermarkPosition");
        auto *watermarkSize = window->findChild<QQuickItem *>("exportWatermarkSize");
        auto *watermarkOpacity = window->findChild<QQuickItem *>("exportWatermarkOpacity");
        auto *colorProfile = window->findChild<QQuickItem *>("exportColorProfile");
        QVERIFY(colorProfile);
        // The dialog says what a DNG keeps (issue #131).
        auto *dngHint = window->findChild<QQuickItem *>("exportDngHint");
        QVERIFY(dngHint && dngHint->property("text").toString().contains(".dng"));
        QVERIFY(dialog && metadata && quality && limit && longEdge && presetBox && name && save && remove && status &&
                choose && nameTemplate && example && sharpening && watermarkText && watermarkPosition &&
                watermarkSize && watermarkOpacity);

        // Choices made, then saved under a typed name; Return in the name saves, and doesn't export.
        QTest::keyClick(window, Qt::Key_S, Qt::ControlModifier);
        QTRY_VERIFY(dialog->property("opened").toBool());
        QCOMPARE(presetBox->property("currentIndex").toInt(), 0);
        QCOMPARE(presetBox->property("currentText").toString(), QString("Custom"));
        QVERIFY(!save->property("enabled").toBool() && !remove->property("enabled").toBool());
        // The file name template shows the chooser's suggestion, free of collisions; an invalid one
        // can't continue, by button or Return.
        QCOMPARE(nameTemplate->property("text").toString(), QString("{name}-edited"));
        QCOMPARE(example->property("text").toString(), QString("Suggested: photo-edited.jpg"));
        QVERIFY(write(dir.filePath("photo-edited.jpg"), "taken"));
        nameTemplate->setProperty("text", "{name}-edited ");
        nameTemplate->setProperty("text", "{name}-edited");
        QCOMPARE(example->property("text").toString(), QString("Suggested: photo-edited-2.jpg"));
        nameTemplate->setProperty("text", "{nam}");
        QCOMPARE(example->property("text").toString(),
                 QString("Use text and {name}, {date}, {time}, {title}, or {counter}."));
        QVERIFY(!choose->property("enabled").toBool());
        nameTemplate->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Return);
        QVERIFY(dialog->property("opened").toBool());
        QCOMPARE(picker.exportRequests, 0);
        nameTemplate->setProperty("text", "{name}-web");
        QVERIFY(choose->property("enabled").toBool());
        metadata->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Space);
        QVERIFY(!metadata->property("checked").toBool());
        quality->setProperty("value", 60);
        limit->setProperty("checked", true);
        longEdge->setProperty("value", 16);
        QCOMPARE(sharpening->property("currentIndex").toInt(), 0);
        QCOMPARE(sharpening->property("count").toInt(), 4);
        sharpening->setProperty("currentIndex", 3);
        QCOMPARE(sharpening->property("currentText").toString(), QString("High"));
        // The watermark's position, size, and opacity take effect only with text.
        QCOMPARE(watermarkText->property("text").toString(), QString());
        QVERIFY(!watermarkPosition->property("enabled").toBool());
        QVERIFY(!watermarkSize->property("enabled").toBool() && !watermarkOpacity->property("enabled").toBool());
        QCOMPARE(watermarkPosition->property("count").toInt(), 5);
        QCOMPARE(watermarkSize->property("value").toInt(), 4);
        QCOMPARE(watermarkOpacity->property("value").toInt(), 60);
        watermarkText->setProperty("text", "  ");
        QVERIFY(!watermarkPosition->property("enabled").toBool());
        watermarkText->setProperty("text", "W");
        QVERIFY(watermarkPosition->property("enabled").toBool() && watermarkSize->property("enabled").toBool() &&
                watermarkOpacity->property("enabled").toBool());
        watermarkPosition->setProperty("currentIndex", 2);
        QCOMPARE(watermarkPosition->property("currentText").toString(), QString("Top right"));
        watermarkSize->setProperty("value", 20);
        watermarkOpacity->setProperty("value", 100);
        QCOMPARE(colorProfile->property("currentIndex").toInt(), 0);
        QCOMPARE(colorProfile->property("count").toInt(), 3);
        colorProfile->setProperty("currentIndex", 1);
        QCOMPARE(colorProfile->property("currentText").toString(), QString("Display P3"));
        name->forceActiveFocus();
        for (const auto key : {Qt::Key_W, Qt::Key_E, Qt::Key_B})
            QTest::keyClick(window, key);
        QVERIFY(save->property("enabled").toBool());
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(status->property("text").toString(), QString("Preset saved."));
        QVERIFY(dialog->property("opened").toBool());
        QCOMPARE(picker.exportRequests, 0);
        QCOMPARE(presetBox->property("currentText").toString(), QString("web"));
        QCOMPARE(name->property("text").toString(), QString());
        QCOMPARE(backend.exportPresets().size(), 1);
        QCOMPARE(backend.exportPresets().first().toMap().value("sharpening").toInt(), 3);
        const QVariantMap mark{{"text", "W"}, {"position", 2}, {"size", 20}, {"opacity", 100}};
        QCOMPARE(backend.exportPresets().first().toMap().value("watermark").toMap(), mark);
        QCOMPARE(backend.exportPresets().first().toMap().value("colorProfile").toInt(), 1);
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!dialog->property("visible").toBool());

        // The next export starts from the defaults; choosing the preset fills its choices in.
        QTest::keyClick(window, Qt::Key_S, Qt::ControlModifier);
        QTRY_VERIFY(dialog->property("opened").toBool());
        QCOMPARE(presetBox->property("currentIndex").toInt(), 0);
        QVERIFY(metadata->property("checked").toBool());
        QCOMPARE(quality->property("value").toInt(), 95);
        QVERIFY(!limit->property("checked").toBool());
        QCOMPARE(nameTemplate->property("text").toString(), QString("{name}-edited"));
        QCOMPARE(sharpening->property("currentIndex").toInt(), 0);
        QCOMPARE(watermarkText->property("text").toString(), QString());
        QCOMPARE(watermarkPosition->property("currentIndex").toInt(), 0);
        QCOMPARE(watermarkSize->property("value").toInt(), 4);
        QCOMPARE(watermarkOpacity->property("value").toInt(), 60);
        QCOMPARE(colorProfile->property("currentIndex").toInt(), 0);
        QCOMPARE(status->property("text").toString(), QString());
        presetBox->setProperty("currentIndex", 1);
        QVERIFY(QMetaObject::invokeMethod(presetBox, "activated", Q_ARG(int, 1)));
        QVERIFY(!metadata->property("checked").toBool());
        QCOMPARE(quality->property("value").toInt(), 60);
        QVERIFY(limit->property("checked").toBool());
        QCOMPARE(longEdge->property("value").toInt(), 16);
        QCOMPARE(nameTemplate->property("text").toString(), QString("{name}-web"));
        QCOMPARE(sharpening->property("currentIndex").toInt(), 3);
        QCOMPARE(watermarkText->property("text").toString(), QString("W"));
        QCOMPARE(watermarkPosition->property("currentIndex").toInt(), 2);
        QCOMPARE(watermarkSize->property("value").toInt(), 20);
        QCOMPARE(watermarkOpacity->property("value").toInt(), 100);
        QCOMPARE(colorProfile->property("currentIndex").toInt(), 1);
        // Return in the open menu chooses the highlighted level and keeps the dialog; Return on the
        // closed menu continues with it.
        sharpening->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_VERIFY(qvariant_cast<QObject *>(sharpening->property("popup"))->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Up);
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(!qvariant_cast<QObject *>(sharpening->property("popup"))->property("visible").toBool());
        QCOMPARE(sharpening->property("currentIndex").toInt(), 2);
        QVERIFY(dialog->property("opened").toBool());
        QCOMPARE(picker.exportRequests, 0);
        QTest::keyClick(window, Qt::Key_Down);
        QCOMPARE(sharpening->property("currentIndex").toInt(), 3);
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QCOMPARE(picker.exportRequests, 1);
        QCOMPARE(picker.lastExportSuggestion, QUrl::fromLocalFile(dir.filePath("photo-web.jpg")));
        const QString out = dir.filePath("export.jpg");
        emit picker.exportSelected(QUrl::fromLocalFile(out));
        QTRY_VERIFY(QFileInfo::exists(out) && !backend.busy());
        QFile exported(out);
        QVERIFY(exported.open(QIODevice::ReadOnly));
        const QByteArray bytes = exported.readAll();
        QCOMPARE(QImage::fromData(bytes).size(), QSize(16, 10));
        QCOMPARE(jpegLuminanceDc(bytes), 13);
        // The dialog's profile reached the export.
        QCOMPARE(QImage::fromData(bytes).colorSpace(), QColorSpace(QColorSpace::DisplayP3));
        // Without metadata, nothing is embedded: no EXIF orientation either.
        QVERIFY(!bytes.contains(QByteArray("Exif\0\0", 6)));
        // The dialog's sharpening and watermark reached the export: the same choices give the same
        // bytes, and without either the bytes differ.
        const auto exportedBytes = [&](const QString &name, int sharpen, const QVariantMap &watermark) {
            const QString path = dir.filePath(name);
            backend.exportPhoto(QUrl::fromLocalFile(path), false, false, 60, 16, sharpen, watermark, 1);
            if (!QTest::qWaitFor([&] { return QFileInfo::exists(path) && !backend.busy(); }))
                return QByteArray();
            QFile file(path);
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        };
        QCOMPARE(exportedBytes("same.jpg", 3, mark), bytes);
        QVERIFY(exportedBytes("soft.jpg", 0, mark) != bytes);
        const QByteArray unmarked = exportedBytes("unmarked.jpg", 3, {});
        QVERIFY(!unmarked.isEmpty() && unmarked != bytes);

        // Delete removes the chosen preset and returns to Custom.
        QTest::keyClick(window, Qt::Key_S, Qt::ControlModifier);
        QTRY_VERIFY(dialog->property("opened").toBool());
        presetBox->setProperty("currentIndex", 1);
        QVERIFY(remove->property("enabled").toBool());
        QVERIFY(QMetaObject::invokeMethod(remove, "clicked"));
        QCOMPARE(status->property("text").toString(), QString("Preset deleted."));
        QCOMPARE(presetBox->property("currentIndex").toInt(), 0);
        QVERIFY(backend.exportPresets().isEmpty());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!dialog->property("visible").toBool());

        // A presets file that can't be read is named when the dialog opens, not shown as an empty menu.
        QVERIFY(write(dir.filePath("config/photolab/export-presets.json"), "{not json"));
        QTest::keyClick(window, Qt::Key_S, Qt::ControlModifier);
        QTRY_VERIFY(dialog->property("opened").toBool());
        QCOMPARE(status->property("text").toString(),
                 QString("The presets file can't be read. Fix or remove it to save presets."));
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!dialog->property("visible").toBool());
    }

    void exportAsksWhatToEmbedFromTheKeyboard() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Theme theme(dir.path());
        Backend backend;
        CatalogTestPicker picker;
        backend.setPicker(&picker);
        QQmlApplicationEngine engine;
        engine.addImageProvider("photos", new PhotoProvider(backend));
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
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
        QTRY_VERIFY(backend.sourceReady() && !backend.busy());

        auto *dialog = window->findChild<QObject *>("exportOptionsDialog");
        QVERIFY(dialog);
        auto *metadata = window->findChild<QQuickItem *>("exportIncludeMetadata");
        auto *location = window->findChild<QQuickItem *>("exportIncludeLocation");
        QVERIFY(metadata && location);
        QCOMPARE(metadata->property("text").toString(), QString("Include metadata"));
        QCOMPARE(location->property("text").toString(), QString("Include location"));

        // Ctrl+S asks first, with the metadata on, the location off, and the focus on the first box.
        QTest::keyClick(window, Qt::Key_S, Qt::ControlModifier);
        QTRY_VERIFY(dialog->property("opened").toBool());
        QCOMPARE(picker.exportRequests, 0);
        QVERIFY(metadata->property("checked").toBool());
        QVERIFY(!location->property("checked").toBool());
        QTRY_VERIFY(metadata->hasActiveFocus());
        // Space turns the metadata off, which turns the location off too; Escape asks nothing.
        QTest::keyClick(window, Qt::Key_Space);
        QVERIFY(!metadata->property("checked").toBool());
        QVERIFY(!location->property("enabled").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QCOMPARE(picker.exportRequests, 0);

        // Each export starts from the defaults. Down reaches the location, Space checks it, and
        // Return opens the file chooser.
        QTest::keyClick(window, Qt::Key_S, Qt::ControlModifier);
        QTRY_VERIFY(dialog->property("opened").toBool());
        QVERIFY(metadata->property("checked").toBool());
        QTRY_VERIFY(metadata->hasActiveFocus());
        auto *quality = window->findChild<QQuickItem *>("exportQuality");
        auto *limit = window->findChild<QQuickItem *>("exportLimitSize");
        auto *longEdge = window->findChild<QQuickItem *>("exportLongEdge");
        QVERIFY(quality && limit && longEdge);
        QCOMPARE(quality->property("value").toInt(), 95);
        QVERIFY(!limit->property("checked").toBool());
        QVERIFY(!longEdge->property("enabled").toBool());
        QTest::keyClick(window, Qt::Key_Down);
        QTRY_VERIFY(location->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Space);
        QVERIFY(location->property("checked").toBool());
        // Down reaches the quality, where Down lowers it; Tab moves on to the size limit.
        QTest::keyClick(window, Qt::Key_Down);
        QTRY_VERIFY(quality->hasActiveFocus());
        for (int i = 0; i < 35; ++i)
            QTest::keyClick(window, Qt::Key_Down);
        QCOMPARE(quality->property("value").toInt(), 60);
        QTest::keyClick(window, Qt::Key_Tab);
        QTRY_VERIFY(limit->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Space);
        QVERIFY(limit->property("checked").toBool() && longEdge->property("enabled").toBool());
        QTest::keyClick(window, Qt::Key_Tab);
        QTRY_VERIFY(longEdge->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        QTest::keyClick(window, Qt::Key_1);
        QTest::keyClick(window, Qt::Key_6);
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QCOMPARE(picker.exportRequests, 1);
        const QString out = dir.filePath("export.jpg");
        emit picker.exportSelected(QUrl::fromLocalFile(out));
        QTRY_VERIFY(QFileInfo::exists(out) && !backend.busy());
        QFile exported(out);
        QVERIFY(exported.open(QIODevice::ReadOnly));
        const QByteArray bytes = exported.readAll();
        // The photo has no fields or location to embed, but the orientation is written.
        QVERIFY(bytes.contains(QByteArray("Exif\0\0", 6)));
        // 32 by 20 fits a long edge of 16 as 16 by 10, at quality 60.
        QCOMPARE(QImage::fromData(bytes).size(), QSize(16, 10));
        QCOMPARE(jpegLuminanceDc(bytes), 13);

        // The next export starts from the defaults again.
        QTest::keyClick(window, Qt::Key_S, Qt::ControlModifier);
        QTRY_VERIFY(dialog->property("opened").toBool());
        QCOMPARE(quality->property("value").toInt(), 95);
        QVERIFY(!limit->property("checked").toBool());
        QCOMPARE(longEdge->property("value").toInt(), 2048);
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QCOMPARE(picker.exportRequests, 1);

        // While the editor is busy, Return does nothing, as the disabled button. The export starts
        // here and finishes through a queued signal, so it is still running when the key arrives.
        QTest::keyClick(window, Qt::Key_S, Qt::ControlModifier);
        QTRY_VERIFY(dialog->property("opened").toBool());
        auto *choose = window->findChild<QQuickItem *>("chooseExportDestination");
        QVERIFY(choose && choose->property("enabled").toBool());
        backend.exportPhoto(QUrl::fromLocalFile(dir.filePath("direct.jpg")));
        QVERIFY(backend.busy());
        QVERIFY(!choose->property("enabled").toBool());
        QTRY_VERIFY(metadata->hasActiveFocus());
        // "opened" turns false as soon as the dialog accepts; "visible" lasts through the close transition.
        QTest::keyClick(window, Qt::Key_Return);
        QVERIFY(dialog->property("opened").toBool());
        QCOMPARE(picker.exportRequests, 1);
        QTRY_VERIFY(!backend.busy());
        QVERIFY(dialog->property("opened").toBool());
        QCOMPARE(picker.exportRequests, 1);
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!dialog->property("visible").toBool());
    }

    void libraryCreatesAndBrowsesAlbums() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Theme theme(dir.path());
        Backend backend;
        QQmlApplicationEngine engine;
        engine.addImageProvider("photos", new PhotoProvider(backend));
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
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
        auto *libraryToggle = item(window->contentItem(), "libraryModule");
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

        // The album is under Albums; the Quick Collection and smart collections are under Collections.
        auto *albumList = item(window->contentItem(), "libraryAlbums");
        auto *collectionList = item(window->contentItem(), "libraryCollections");
        auto *folderList = item(window->contentItem(), "libraryFolders");
        QVERIFY(albumList && collectionList && folderList);
        QCOMPARE(albumList->property("count").toInt(), 1);
        QCOMPARE(collectionList->property("count").toInt(), 1);
        QVERIFY(QMetaObject::invokeMethod(albumList, "choose", Q_ARG(QVariant, 0)));
        QTRY_COMPARE(grid->property("count").toInt(), 1);
        QCOMPARE(backend.libraryModel()->pathAt(0), photo);

        auto *remove = item(window->contentItem(), "removeLibraryPhotoFromAlbum");
        QVERIFY(remove && remove->isVisible());
        QTRY_VERIFY(remove->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(remove, "clicked"));
        QTRY_COMPARE(grid->property("count").toInt(), 0);
        QVERIFY(chooseEntry(collectionList, QuickCollectionId));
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
        // The keyword filter needs every keyword listed, in any case, and follows keyword changes; typing
        // in it leaves the single-key shortcuts alone.
        auto *keywordFilter = item(window->contentItem(), "libraryKeywordFilter");
        QVERIFY(keywordFilter && keywordFilter->isVisible());
        QQmlExpression filterName(qmlContext(keywordFilter), keywordFilter, "Accessible.name");
        QCOMPARE(filterName.evaluate().toString(), QString("Filter by keywords"));
        keywordFilter->forceActiveFocus();
        for (const char key : std::string("Quay, sea"))
            QTest::keyClick(window, key);
        QVERIFY(window->isVisible());
        QTRY_COMPARE(grid->property("count").toInt(), 0);
        QCOMPARE(backend.libraryModel()->libraryFilter().keywords, QStringList({"Quay", "sea"}));
        QCOMPARE(backend.addKeyword("SEA, quay", backend.metadata().value("photo").toString()), QString());
        QTRY_COMPARE(grid->property("count").toInt(), 1);
        QCOMPARE(backend.removeKeyword("Sea", backend.metadata().value("photo").toString()), QString());
        QTRY_COMPARE(grid->property("count").toInt(), 0);
        keywordFilter->setProperty("text", QString());
        QTRY_COMPARE(grid->property("count").toInt(), 1);
        QTest::keyClick(window, Qt::Key_Escape);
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

        QVERIFY(chooseEntry(folderList, QString()));
        QTRY_COMPARE(backend.activeAlbum(), QString());
        auto *saveSmart = item(window->contentItem(), "saveSmartCollection");
        QVERIFY(saveSmart && saveSmart->isEnabled());
        // Without a condition there is no rule to save.
        ratingFilter->setProperty("currentIndex", 0);
        QVERIFY(QMetaObject::invokeMethod(ratingFilter, "activated", Q_ARG(int, 0)));
        QTRY_VERIFY(!saveSmart->isEnabled());
        ratingFilter->setProperty("currentIndex", 4);
        QVERIFY(QMetaObject::invokeMethod(ratingFilter, "activated", Q_ARG(int, 4)));
        QTRY_VERIFY(saveSmart->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(saveSmart, "clicked"));
        QTRY_VERIFY(createDialog->property("opened").toBool());
        name->setProperty("text", "Four stars");
        QVERIFY(QMetaObject::invokeMethod(createDialog, "accept"));
        QTRY_COMPARE(backend.albums().size(), 3);
        QCOMPARE(collectionList->property("count").toInt(), 2);
        QVERIFY(QMetaObject::invokeMethod(collectionList, "choose", Q_ARG(QVariant, 1)));
        QTRY_COMPARE(grid->property("count").toInt(), 1);
        QTRY_VERIFY(!ratingFilter->isEnabled());
        QTRY_VERIFY(grid->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_3);
        QTRY_COMPARE(grid->property("count").toInt(), 0);
        QCOMPARE(backend.photoModel()->rowCount(), 1);
        QVERIFY(QFileInfo::exists(photo));
        QTRY_VERIFY(backend.canBackupCatalog());
    }

    // Issue #234: the library's metadata filters, the capture-time and custom sorts, the line counting
    // photos whose metadata isn't read, an unsupported smart collection's notice, and drag reordering.
    void libraryFiltersByMetadataAndReordersByDragging() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString catalog = dir.filePath("catalog.sqlite3");
        const QList<MetadataValue> canon{{"Exif.Image.Make", "Canon"}, {"Exif.Image.Model", "Canon EOS R5"},
                                         {"Exif.Photo.ISOSpeedRatings", "100"},
                                         {"Exif.Photo.DateTimeOriginal", "2024:06:15 10:00:00"},
                                         {"Exif.Photo.OffsetTimeOriginal", "+10:00"}};
        const QList<MetadataValue> nikon{{"Exif.Image.Make", "NIKON CORPORATION"}, {"Exif.Image.Model", "NIKON Z 6"},
                                         {"Exif.Photo.ISOSpeedRatings", "3200"},
                                         {"Exif.Photo.DateTimeOriginal", "2024:06:14 23:30:00"},
                                         {"Exif.Photo.OffsetTimeOriginal", "-02:00"}};
        QStringList paths;
        QList<QUrl> urls;
        for (const auto &[name, values] : {std::pair{QString("nikon.jpg"), nikon}, std::pair{QString("plain.png"), QList<MetadataValue>{}},
                                           std::pair{QString("canon.jpg"), canon}, std::pair{QString("gone.jpg"), canon}}) {
            paths << dir.filePath(name);
            auto stamped = values;
            stamped.append({"Exif.Image.ImageDescription", name});
            const QString problem = writeStampedPhoto(paths.last(), stamped);
            QVERIFY2(problem.isEmpty(), qPrintable(problem));
            urls << QUrl::fromLocalFile(paths.last());
        }
        QString future;
        {
            Backend setup;
            setup.openCatalog(catalog, urls);
            QTRY_VERIFY(setup.sourceReady() && setup.canBackupCatalog());
            setup.libraryModel()->setLibraryFilter({}, 0, 0, -1, 0);
            setup.createSmartCollection("Future");
            future = setup.albums().last().toMap().value("id").toString();
            QTRY_VERIFY(!setup.catalogSaving() && setup.canBackupCatalog() && !setup.metadataReading());
        }
        // A rule a newer build wrote, and an original that went offline.
        {
            const QString name = QUuid::createUuid().toString();
            {
                auto database = QSqlDatabase::addDatabase("QSQLITE", name);
                database.setDatabaseName(catalog);
                QVERIFY(database.open());
                QSqlQuery query(database);
                QVERIFY(query.exec("UPDATE albums SET rule = '{\"search\":\"\",\"minimumRating\":0,\"flag\":2,"
                                   "\"label\":-1,\"order\":0,\"sky\":\"clear\"}' WHERE id = '" + future + "'"));
                // No source metadata cached yet, as for photos never read.
                QVERIFY(query.exec("DELETE FROM source_metadata"));
            }
            QSqlDatabase::removeDatabase(name);
        }
        QVERIFY(QFile::rename(paths[3], dir.filePath("gone-away.jpg")));

        Theme theme(dir.path());
        Backend backend;
        QQmlApplicationEngine engine;
        engine.addImageProvider("photos", new PhotoProvider(backend));
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        window->resize(1400, 900);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));
        backend.openCatalog(catalog);
        QTRY_VERIFY(backend.sourceReady() && backend.canBackupCatalog());
        auto *library = backend.libraryModel();
        auto *libraryToggle = item(window->contentItem(), "libraryModule");
        auto *grid = item(window->contentItem(), "libraryGrid");
        QVERIFY(libraryToggle && grid);
        QVERIFY(QMetaObject::invokeMethod(libraryToggle, "clicked"));
        QTRY_VERIFY(grid->isVisible());
        QTRY_COMPARE(grid->property("count").toInt(), 4);
        auto *filterToggle = item(window->contentItem(), "libraryFilterToggle");
        QVERIFY(filterToggle);
        QVERIFY(QMetaObject::invokeMethod(filterToggle, "click"));
        const auto choose = [&](QQuickItem *box, int index) {
            box->setProperty("currentIndex", index);
            return QMetaObject::invokeMethod(box, "activated", Q_ARG(int, index));
        };

        // Capture time: stated offsets by instant, and the photos without a time last; the offline
        // original, never read, is counted on the line below the filters.
        auto *sort = item(window->contentItem(), "librarySort");
        auto *unread = item(window->contentItem(), "libraryUnreadMetadata");
        QVERIFY(sort && unread);
        QCOMPARE(sort->property("count").toInt(), 6);
        QVERIFY(choose(sort, 4));
        QTRY_VERIFY(!backend.metadataReading() && library->unreadCount() == 1);
        QTRY_VERIFY(unread->isVisible());
        QVERIFY(unread->property("text").toString().contains("placed last"));
        QCOMPARE(library->pathAt(0), paths[2]);
        QCOMPARE(library->pathAt(1), paths[0]);
        QCOMPARE(library->pathAt(3), paths[3]);

        // The camera list offers the cameras read.
        auto *camera = item(window->contentItem(), "libraryCameraFilter");
        QVERIFY(camera);
        QTRY_VERIFY(camera->isVisible());
        QTRY_COMPARE(camera->property("count").toInt(), 3);
        QQmlExpression cameraName(qmlContext(camera), camera, "Accessible.name");
        QCOMPARE(cameraName.evaluate().toString(), QString("Filter by camera"));
        QVERIFY(choose(camera, 2));
        QTRY_COMPARE(grid->property("count").toInt(), 1);
        QCOMPARE(library->pathAt(0), paths[0]);
        QCOMPARE(library->libraryFilter().camera, QString("NIKON CORPORATION NIKON Z 6"));
        QVERIFY(unread->isVisible());
        QVERIFY(unread->property("text").toString().contains("not shown"));
        QVERIFY(choose(camera, 0));
        QTRY_COMPARE(grid->property("count").toInt(), 4);

        auto *fileType = item(window->contentItem(), "libraryFileTypeFilter");
        QVERIFY(fileType);
        QVERIFY(choose(fileType, 2));
        QTRY_COMPARE(grid->property("count").toInt(), 1);
        QCOMPARE(library->pathAt(0), paths[1]);
        // The offline photo is a JPEG, so it isn't waiting to be told apart.
        QTRY_VERIFY(!unread->isVisible());
        QVERIFY(choose(fileType, 0));

        auto *isoMin = item(window->contentItem(), "libraryIsoMin");
        auto *capturedFrom = item(window->contentItem(), "libraryCapturedFrom");
        QVERIFY(isoMin && capturedFrom);
        isoMin->setProperty("text", "1000");
        QTRY_COMPARE(grid->property("count").toInt(), 1);
        QCOMPARE(library->pathAt(0), paths[0]);
        isoMin->setProperty("text", QString());
        QTRY_COMPARE(grid->property("count").toInt(), 4);
        // A half-typed date is no condition yet.
        capturedFrom->setProperty("text", "2024-06");
        QTest::qWait(300);
        QCOMPARE(grid->property("count").toInt(), 4);
        capturedFrom->setProperty("text", "2024-06-15");
        QTRY_COMPARE(grid->property("count").toInt(), 1);
        QCOMPARE(library->pathAt(0), paths[2]);
        capturedFrom->setProperty("text", QString());
        QTRY_COMPARE(grid->property("count").toInt(), 4);

        auto *edited = item(window->contentItem(), "libraryEditedFilter");
        QVERIFY(edited);
        QVERIFY(choose(edited, 1));
        QTRY_COMPARE(grid->property("count").toInt(), 0);
        QVERIFY(choose(edited, 2));
        QTRY_COMPARE(grid->property("count").toInt(), 4);
        QVERIFY(choose(edited, 0));

        // Custom order: dragging the first photo onto the third's place puts it there, without opening it.
        QVERIFY(choose(sort, 5));
        QTRY_VERIFY(!unread->isVisible());
        QStringList before;
        for (int row = 0; row < library->rowCount(); ++row)
            before << library->pathAt(row);
        QQuickItem *first = nullptr;
        QQuickItem *third = nullptr;
        QTRY_VERIFY(QMetaObject::invokeMethod(grid, "itemAtIndex", Q_RETURN_ARG(QQuickItem *, first), Q_ARG(int, 0)) &&
                    QMetaObject::invokeMethod(grid, "itemAtIndex", Q_RETURN_ARG(QQuickItem *, third), Q_ARG(int, 2)) &&
                    first && third);
        const QPoint from = first->mapToScene(QPointF(first->width() / 2, first->height() / 2)).toPoint();
        const QPoint to = third->mapToScene(QPointF(third->width() / 2, third->height() / 2)).toPoint();
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, from);
        for (int step = 1; step <= 10; ++step)
            QTest::mouseMove(window, from + (to - from) * step / 10);
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, to);
        QStringList after = before;
        after.move(0, 2);
        QTRY_COMPARE(library->pathAt(2), after[2]);
        for (int row = 0; row < after.size(); ++row)
            QCOMPARE(library->pathAt(row), after[row]);
        QVERIFY(window->property("showLibrary").toBool());
        QTRY_VERIFY(!backend.catalogSaving());
        QVERIFY2(backend.catalogSaveError().isEmpty(), qPrintable(backend.catalogSaveError()));

        // A smart collection from a newer build is marked, shows nothing, and says why.
        auto *collections = item(window->contentItem(), "libraryCollections");
        auto *folders = item(window->contentItem(), "libraryFolders");
        auto *unsupported = item(window->contentItem(), "libraryUnsupportedRule");
        QVERIFY(collections && folders && unsupported);
        QVERIFY(!unsupported->isVisible());
        QVERIFY(chooseEntry(collections, future));
        QTRY_COMPARE(backend.activeAlbum(), future);
        QTRY_COMPARE(grid->property("count").toInt(), 0);
        QTRY_VERIFY(unsupported->isVisible());
        QVERIFY(collections->property("entries").toList().last().toMap()["detail"].toString().contains("(unsupported)"));
        QVERIFY(chooseEntry(folders, QString()));
        QTRY_VERIFY(!unsupported->isVisible());
        QTRY_COMPARE(grid->property("count").toInt(), 4);
    }

    // Issue #144: the Develop tab's camera profile picker shows for a camera RAW, offers the built-in
    // color, ICC profiles, and the DCPs for its camera, and adds profiles from a file.
    // Issue #144, slice 4: the Color tab's look picker offers none and the stored looks, by name as
    // plain text; a chosen look shows its amount slider; an added look is chosen; a missing one is
    // named, with the photo's notice.
    void lookPickerChoosesAndAddsLooks() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray previous = qgetenv("XDG_DATA_HOME");
        const bool hadPrevious = qEnvironmentVariableIsSet("XDG_DATA_HOME");
        const auto restore = qScopeGuard([&] {
            hadPrevious ? qputenv("XDG_DATA_HOME", previous) : qunsetenv("XDG_DATA_HOME");
        });
        qputenv("XDG_DATA_HOME", dir.filePath("data").toUtf8());
        const auto cubeTitled = [](const QByteArray &title, int lift) {
            QByteArray text = "TITLE \"" + title + "\"\nLUT_3D_SIZE 2\n";
            for (int i = 0; i < 8; ++i)
                text += QByteArray::number(qMin(1.0, (i & 1) + lift / 100.0)) + ' ' +
                        QByteArray::number(i >> 1 & 1) + ' ' + QByteArray::number(i >> 2 & 1) + '\n';
            return text;
        };
        QVERIFY(write(dir.filePath("warm.cube"), cubeTitled("Warm <i>film</i>", 10)));
        QVERIFY(write(dir.filePath("cool.cube"), cubeTitled("Cool", 20)));
        QVERIFY(write(dir.filePath("bad.cube"), "LUT_3D_SIZE 2\n0 0 0\n"));
        const QString warm = importLook(dir.filePath("warm.cube")).look.id;
        QVERIFY(!warm.isEmpty());
        Theme theme(dir.path());
        Backend backend;
        CatalogTestPicker picker;
        backend.setPicker(&picker);
        QQmlApplicationEngine engine;
        engine.addImageProvider("photos", new PhotoProvider(backend));
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        QImage photo(32, 20, QImage::Format_RGB32);
        photo.fill(Qt::gray);
        QVERIFY(photo.save(dir.filePath("photo.png")));
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(dir.filePath("photo.png"))});
        QTRY_VERIFY(!backend.busy() && backend.shownPhotoCount() == 1);
        backend.select(0);
        QTRY_VERIFY(backend.sourceReady() && !backend.busy());
        auto *tabs = item(window->contentItem(), "adjustmentPanel");
        auto *pane = item(window->contentItem(), "lookPicker");
        auto *choice = item(window->contentItem(), "lookChoice");
        auto *add = item(window->contentItem(), "addLook");
        auto *amount = item(window->contentItem(), "lookAmount");
        auto *status = item(window->contentItem(), "lookStatus");
        auto *notice = item(window->contentItem(), "lookNotice");
        QVERIFY(tabs && pane && choice && add && amount && status && notice);
        // On the Color tab only.
        QVERIFY(!pane->isVisible());
        showPanel(tabs, "color");
        QTRY_VERIFY(pane->isVisible());
        const auto names = [&] {
            QStringList list;
            for (const QVariant &entry : choice->property("model").toList())
                list << entry.toMap().value("name").toString();
            return list;
        };
        QTRY_COMPARE(names(), (QStringList{"None", "Warm <i>film</i>"}));
        QCOMPARE(choice->property("currentIndex").toInt(), 0);
        QVERIFY(!amount->isVisible());
        choice->setProperty("currentIndex", 1);
        QVERIFY(QMetaObject::invokeMethod(choice, "activated", Q_ARG(int, 1)));
        QCOMPARE(backend.lookId(), warm);
        QTRY_VERIFY(amount->isVisible());
        QCOMPARE(amount->property("value").toInt(), 100);
        // The slider sets the amount.
        amount->setProperty("value", 40);
        QVERIFY(QMetaObject::invokeMethod(amount, "moved"));
        QCOMPARE(backend.lookAmount(), 40);
        // Added from a file: listed by name and chosen; a damaged one says so.
        QVERIFY(QMetaObject::invokeMethod(add, "clicked"));
        QCOMPARE(picker.lookRequests, 1);
        emit picker.lookSelected(QUrl::fromLocalFile(dir.filePath("cool.cube")));
        QTRY_COMPARE(names(), (QStringList{"None", "Cool", "Warm <i>film</i>"}));
        QTRY_COMPARE(status->property("text").toString(), QString("Added “Cool”."));
        QCOMPARE(names().value(choice->property("currentIndex").toInt()), QString("Cool"));
        QCOMPARE(backend.lookAmount(), 40);
        emit picker.lookSelected(QUrl::fromLocalFile(dir.filePath("bad.cube")));
        QTRY_COMPARE(status->property("text").toString(), QString("That look is damaged."));
        // A look gone from the store: named as missing, with the notice; a refused choice snaps back.
        const QString cool = backend.lookId();
        QVERIFY(QFile::remove(QDir(lookStorePath()).filePath(warm)));
        QVERIFY(QFile::remove(QDir(lookStorePath()).filePath(cool)));
        // Adding Warm again lists the store anew, and chooses it.
        emit picker.lookSelected(QUrl::fromLocalFile(dir.filePath("warm.cube")));
        QTRY_COMPARE(backend.lookId(), warm);
        QTRY_COMPARE(names(), (QStringList{"None", "Warm <i>film</i>"}));
        QVERIFY(!notice->isVisible());
        backend.undo();
        QCOMPARE(backend.lookId(), cool);
        QTRY_COMPARE(names(), (QStringList{"None", "Warm <i>film</i>", "Cool (missing)"}));
        QCOMPARE(names().value(choice->property("currentIndex").toInt()), QString("Cool (missing)"));
        QTRY_VERIFY(notice->isVisible());
        QCOMPARE(notice->property("textFormat").toInt(), int(Qt::PlainText));
        QVERIFY(notice->property("text").toString().contains("“Cool”"));
        QVERIFY(QFile::remove(QDir(lookStorePath()).filePath(warm)));
        choice->setProperty("currentIndex", 1);
        QVERIFY(QMetaObject::invokeMethod(choice, "activated", Q_ARG(int, 1)));
        QCOMPARE(backend.lookId(), cool);
        QTRY_COMPARE(names().value(choice->property("currentIndex").toInt()), QString("Cool (missing)"));
    }

    // Issue #144, slice 5c: a stored look is taken out of the store from the picker's list, after
    // asking; a photo with it then shows it missing until the same file is added again.
    void lookPickerRemovesLooksAfterAsking() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray previous = qgetenv("XDG_DATA_HOME");
        const bool hadPrevious = qEnvironmentVariableIsSet("XDG_DATA_HOME");
        const auto restore = qScopeGuard([&] {
            hadPrevious ? qputenv("XDG_DATA_HOME", previous) : qunsetenv("XDG_DATA_HOME");
        });
        qputenv("XDG_DATA_HOME", dir.filePath("data").toUtf8());
        const auto cubeTitled = [](const QByteArray &title, int lift) {
            QByteArray text = "TITLE \"" + title + "\"\nLUT_3D_SIZE 2\n";
            for (int i = 0; i < 8; ++i)
                text += QByteArray::number(qMin(1.0, (i & 1) + lift / 100.0)) + ' ' +
                        QByteArray::number(i >> 1 & 1) + ' ' + QByteArray::number(i >> 2 & 1) + '\n';
            return text;
        };
        QVERIFY(write(dir.filePath("warm.cube"), cubeTitled("Warm", 10)));
        QVERIFY(write(dir.filePath("cool.cube"), cubeTitled("Cool", 20)));
        const QString warm = importLook(dir.filePath("warm.cube")).look.id;
        const QString cool = importLook(dir.filePath("cool.cube")).look.id;
        QVERIFY(!warm.isEmpty() && !cool.isEmpty());
        Theme theme(dir.path());
        Backend backend;
        CatalogTestPicker picker;
        backend.setPicker(&picker);
        QQmlApplicationEngine engine;
        engine.addImageProvider("photos", new PhotoProvider(backend));
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        QImage photo(32, 20, QImage::Format_RGB32);
        photo.fill(Qt::gray);
        QVERIFY(photo.save(dir.filePath("photo.png")));
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(dir.filePath("photo.png"))});
        QTRY_VERIFY(!backend.busy() && backend.shownPhotoCount() == 1);
        backend.select(0);
        QTRY_VERIFY(backend.sourceReady() && !backend.busy());
        auto *tabs = item(window->contentItem(), "adjustmentPanel");
        auto *choice = item(window->contentItem(), "lookChoice");
        auto *status = item(window->contentItem(), "lookStatus");
        auto *notice = item(window->contentItem(), "lookNotice");
        QVERIFY(tabs && choice && status && notice);
        showPanel(tabs, "color");
        const auto names = [&] {
            QStringList list;
            for (const QVariant &entry : choice->property("model").toList())
                list << entry.toMap().value("name").toString();
            return list;
        };
        QTRY_COMPARE(names(), (QStringList{"None", "Cool", "Warm"}));
        QVERIFY(backend.setLook(warm));
        auto *popup = choice->property("popup").value<QObject *>();
        QVERIFY(popup);
        auto *asked = window->findChild<QObject *>("removeFromStoreDialog");
        QVERIFY(asked);
        const auto confirm = [&] { return window->findChild<QObject *>("confirmRemoveFromStore"); };

        // Each stored entry has its button; None has none.
        QVERIFY(QMetaObject::invokeMethod(popup, "open"));
        QTRY_VERIFY(popup->property("opened").toBool());
        QQuickItem *removeCool = nullptr;
        QTRY_VERIFY((removeCool = item(window->contentItem(), "removeLook-" + cool)));
        QVERIFY(removeCool->isVisible());
        QQuickItem *removeNone = item(window->contentItem(), "removeLook-");
        QVERIFY(!removeNone || !removeNone->isVisible());
        // Asked first: Cancel keeps it.
        QVERIFY(QMetaObject::invokeMethod(removeCool, "clicked"));
        QTRY_VERIFY(!popup->property("visible").toBool());
        QTRY_VERIFY(asked->property("visible").toBool());
        QCOMPARE(asked->property("title").toString(), QString("Remove look"));
        QCOMPARE(asked->property("name").toString(), QString("Cool"));
        QVERIFY(QMetaObject::invokeMethod(asked, "reject"));
        QTRY_VERIFY(!asked->property("visible").toBool());
        QVERIFY(QFile::exists(QDir(lookStorePath()).filePath(cool)));
        QCOMPARE(names(), (QStringList{"None", "Cool", "Warm"}));
        // Remove takes it out of the store and the list; the photo's own look is untouched.
        QVERIFY(QMetaObject::invokeMethod(popup, "open"));
        QTRY_VERIFY((removeCool = item(window->contentItem(), "removeLook-" + cool)) && removeCool->isVisible());
        QVERIFY(QMetaObject::invokeMethod(removeCool, "clicked"));
        QTRY_VERIFY(asked->property("visible").toBool());
        QVERIFY(QMetaObject::invokeMethod(confirm(), "clicked"));
        // Gone from the list at once, not only when the store is next listed.
        QCOMPARE(names(), (QStringList{"None", "Warm"}));
        QTRY_VERIFY(!asked->property("visible").toBool());
        QVERIFY(!QFile::exists(QDir(lookStorePath()).filePath(cool)));
        QCOMPARE(status->property("text").toString(), QString("Removed “Cool”."));
        QCOMPARE(backend.lookId(), warm);
        QVERIFY(!backend.lookMissing());

        // Delete in the open list offers to remove the highlighted entry: the photo's own look,
        // which it then shows missing.
        choice->forceActiveFocus();
        QVERIFY(QMetaObject::invokeMethod(popup, "open"));
        QTRY_VERIFY(popup->property("opened").toBool());
        QTRY_COMPARE(names().value(choice->property("highlightedIndex").toInt()), QString("Warm"));
        QTest::keyClick(window, Qt::Key_Delete);
        QTRY_VERIFY(asked->property("visible").toBool());
        QCOMPARE(asked->property("name").toString(), QString("Warm"));
        QVERIFY(QMetaObject::invokeMethod(confirm(), "clicked"));
        QTRY_VERIFY(!QFile::exists(QDir(lookStorePath()).filePath(warm)));
        QTRY_COMPARE(names(), (QStringList{"None", "Warm (missing)"}));
        QVERIFY(backend.lookMissing());
        QTRY_VERIFY(notice->isVisible());
        // The missing entry has no button: it isn't in the store.
        QVERIFY(QMetaObject::invokeMethod(popup, "open"));
        QTRY_VERIFY(popup->property("opened").toBool());
        QQuickItem *removeMissing = nullptr;
        QTRY_VERIFY((removeMissing = item(window->contentItem(), "removeLook-" + warm)));
        QVERIFY(!removeMissing->isVisible());
        QVERIFY(QMetaObject::invokeMethod(popup, "close"));
        // Delete with the list closed asks nothing.
        QTest::keyClick(window, Qt::Key_Delete);
        QTest::qWait(50);
        QVERIFY(!asked->property("visible").toBool());
        // Added back from the same file, it is whole again, with its name.
        QVERIFY(QMetaObject::invokeMethod(item(window->contentItem(), "addLook"), "clicked"));
        emit picker.lookSelected(QUrl::fromLocalFile(dir.filePath("warm.cube")));
        QTRY_VERIFY(!backend.lookMissing());
        QTRY_COMPARE(names(), (QStringList{"None", "Warm"}));
        QTRY_VERIFY(!notice->isVisible());
    }

    void cameraProfilePickerOffersProfilesForTheCamera() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray previous = qgetenv("XDG_DATA_HOME");
        const bool hadPrevious = qEnvironmentVariableIsSet("XDG_DATA_HOME");
        const auto restore = qScopeGuard([&] {
            hadPrevious ? qputenv("XDG_DATA_HOME", previous) : qunsetenv("XDG_DATA_HOME");
        });
        qputenv("XDG_DATA_HOME", dir.filePath("data").toUtf8());
        const auto dcpFor = [](const QByteArray &camera, const QByteArray &name) {
            return syntheticDcp({{50708, {2, {}, camera}},
                                 {50721, {10, {1, 0, 0, 0, 1, 0, 0, 0, 1}, {}}},
                                 {50936, {2, {}, name}}});
        };
        QVERIFY(write(dir.filePath("mine.dcp"), dcpFor("Testmaker Bayer 1", "Mine <i>plain</i>")));
        QVERIFY(write(dir.filePath("theirs.dcp"), dcpFor("Othermaker Mark II", "Theirs")));
        QVERIFY(write(dir.filePath("bad.dcp"), "not a profile"));
        QVERIFY(write(dir.filePath("wide.icc"), QColorSpace(QColorSpace::DisplayP3).iccProfile()));
        const QString mine = importCameraProfile(dir.filePath("mine.dcp")).profile.id;
        QVERIFY(!mine.isEmpty() && !importCameraProfile(dir.filePath("theirs.dcp")).profile.id.isEmpty());
        Theme theme(dir.path());
        Backend backend;
        CatalogTestPicker picker;
        backend.setPicker(&picker);
        QQmlApplicationEngine engine;
        engine.addImageProvider("photos", new PhotoProvider(backend));
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        QVERIFY(writeSyntheticDng(dir.filePath("camera.dng")));
        QImage photo(32, 20, QImage::Format_RGB32);
        photo.fill(Qt::gray);
        QVERIFY(photo.save(dir.filePath("photo.png")));
        backend.openCatalog(dir.filePath("catalog.sqlite3"),
                            {QUrl::fromLocalFile(dir.filePath("camera.dng")), QUrl::fromLocalFile(dir.filePath("photo.png"))});
        QTRY_VERIFY(!backend.busy() && backend.shownPhotoCount() == 2);
        int raw = -1;
        for (int row = 0; row < 2 && raw < 0; ++row) {
            backend.select(row);
            QTRY_VERIFY(backend.sourceReady() && !backend.busy());
            if (backend.name().endsWith(".dng"))
                raw = row;
        }
        QVERIFY(raw >= 0);
        auto *pickerPane = item(window->contentItem(), "cameraProfilePicker");
        auto *choice = item(window->contentItem(), "cameraProfileChoice");
        auto *add = item(window->contentItem(), "addCameraProfile");
        auto *status = item(window->contentItem(), "cameraProfileStatus");
        QVERIFY(pickerPane && choice && add && status);
        QTRY_VERIFY(pickerPane->isVisible());
        const auto names = [&] {
            QStringList list;
            for (const QVariant &entry : choice->property("model").toList())
                list << entry.toMap().value("name").toString();
            return list;
        };
        // The built-in color first, then this camera's DCPs and ICC profiles, by name, then the DCPs
        // for other cameras, named with theirs.
        QTRY_COMPARE(names(), (QStringList{"Built-in camera color", "Mine <i>plain</i>", "Theirs (for Othermaker Mark II)"}));
        QCOMPARE(choice->property("currentIndex").toInt(), 0);
        QVERIFY(QMetaObject::invokeMethod(choice, "activated", Q_ARG(int, 1)));
        QTRY_COMPARE(backend.cameraProfileId(), mine);
        QTRY_COMPARE(choice->property("currentIndex").toInt(), 1);
        // Added from a file: an ICC profile is offered for every camera, and chosen.
        QVERIFY(QMetaObject::invokeMethod(add, "clicked"));
        QCOMPARE(picker.cameraProfileRequests, 1);
        emit picker.cameraProfileSelected(QUrl::fromLocalFile(dir.filePath("wide.icc")));
        QTRY_VERIFY(names().size() == 4);
        QCOMPARE(names().last(), QString("Theirs (for Othermaker Mark II)"));
        QTRY_VERIFY(backend.cameraProfileId().endsWith(".icc"));
        const QVariantList entries = choice->property("model").toList();
        QTRY_COMPARE(entries.value(choice->property("currentIndex").toInt()).toMap().value("id").toString(),
                     backend.cameraProfileId());
        QVERIFY(status->property("text").toString().startsWith("Added “"));
        // A choice the backend refuses, its profile gone from the store meanwhile, shows the one kept.
        const QString kept = backend.cameraProfileId();
        QVERIFY(QFile::remove(QDir(cameraProfileStorePath()).filePath(mine)));
        // As a click does: the index moves, then activated.
        const int mineAt = int(names().indexOf("Mine <i>plain</i>"));
        QVERIFY(mineAt > 0);
        choice->setProperty("currentIndex", mineAt);
        QVERIFY(QMetaObject::invokeMethod(choice, "activated", Q_ARG(int, mineAt)));
        QCOMPARE(backend.cameraProfileId(), kept);
        QTRY_COMPARE(choice->property("model").toList().value(choice->property("currentIndex").toInt()).toMap().value("id").toString(),
                     kept);
        // A file that isn't a profile says so.
        emit picker.cameraProfileSelected(QUrl::fromLocalFile(dir.filePath("bad.dcp")));
        QTRY_COMPARE(status->property("text").toString(),
                     QString("That file isn't a camera profile. Choose a DNG camera profile (.dcp) or an ICC profile."));
        // Slice 5c: a stored profile is removed from its entry's button, after asking; the built-in
        // color has none.
        const QString theirs = [&] {
            for (const QVariant &entry : choice->property("model").toList())
                if (entry.toMap().value("name").toString().startsWith("Theirs"))
                    return entry.toMap().value("id").toString();
            return QString();
        }();
        QVERIFY(!theirs.isEmpty());
        auto *popup = choice->property("popup").value<QObject *>();
        auto *asked = window->findChild<QObject *>("removeFromStoreDialog");
        QVERIFY(popup && asked);
        QVERIFY(QMetaObject::invokeMethod(popup, "open"));
        QTRY_VERIFY(popup->property("opened").toBool());
        QQuickItem *removeTheirs = nullptr;
        QTRY_VERIFY((removeTheirs = item(window->contentItem(), "removeCameraProfile-" + theirs)));
        QVERIFY(removeTheirs->isVisible());
        QQuickItem *removeBuiltIn = item(window->contentItem(), "removeCameraProfile-");
        QVERIFY(!removeBuiltIn || !removeBuiltIn->isVisible());
        QVERIFY(QMetaObject::invokeMethod(removeTheirs, "clicked"));
        QTRY_VERIFY(asked->property("visible").toBool());
        QCOMPARE(asked->property("title").toString(), QString("Remove camera profile"));
        QCOMPARE(asked->property("name").toString(), QString("Theirs"));
        QVERIFY(QMetaObject::invokeMethod(window->findChild<QObject *>("confirmRemoveFromStore"), "clicked"));
        QVERIFY(!names().contains("Theirs (for Othermaker Mark II)"));
        QCOMPARE(status->property("text").toString(), QString("Removed “Theirs”."));
        QVERIFY(!QFile::exists(QDir(cameraProfileStorePath()).filePath(theirs)));
        QTRY_VERIFY(!asked->property("visible").toBool());
        // A photo that isn't a RAW has no picker, and the message stays with its photo.
        backend.select(1 - raw);
        QTRY_VERIFY(backend.sourceReady() && !backend.busy());
        QTRY_VERIFY(!pickerPane->isVisible());
        QCOMPARE(status->property("text").toString(), QString());
    }

    // Issue #18, slice 3: the Lens section names the profile matching the photo's lens, and Apply
    // profile applies it as an undoable step; Remove profile takes it away. A photo whose lens has no
    // profile says so and offers nothing.
    void windowAppliesTheLensProfile() {
        QTemporaryDir dir;
        Theme theme(dir.path());
        Backend backend;
        CatalogTestPicker picker;
        backend.setPicker(&picker);
        QQmlApplicationEngine engine;
        engine.addImageProvider("photos", new PhotoProvider(backend));
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        QImage photo(240, 160, QImage::Format_RGB32);
        for (int y = 0; y < 160; ++y)
            for (int x = 0; x < 240; ++x)
                photo.setPixel(x, y, (x / 12 + y / 12) % 2 ? qRgb(200, 180, 160) : qRgb(40, 60, 80));
        const QList<MetadataValue> camera{{"Exif.Image.Make", "Canon"}, {"Exif.Image.Model", "Canon EOS 5D Mark II"},
                                          {"Exif.Photo.FocalLength", "50/1"}, {"Exif.Photo.FNumber", "28/10"}};
        const auto known = dir.filePath("known.png"), unknown = dir.filePath("unknown.png");
        QVERIFY(photo.save(known) && photo.save(unknown));
        QCOMPARE(stampPhoto(known, camera + QList<MetadataValue>{{"Exif.Photo.LensModel", "EF50mm f/1.8 II"}}), QString());
        QCOMPARE(stampPhoto(unknown, camera + QList<MetadataValue>{{"Exif.Photo.LensModel", "Some Unknown 50mm f/1.8"}}),
                 QString());
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(known), QUrl::fromLocalFile(unknown)});
        QTRY_VERIFY(backend.sourceReady() && !backend.catalogSaving());
        backend.select(0);
        QTRY_VERIFY(backend.sourceReady());

        auto *status = item(window->contentItem(), "lensProfileStatus");
        auto *button = item(window->contentItem(), "lensProfileButton");
        QVERIFY(status && button);
        QTRY_COMPARE(status->property("text").toString(), QString("Profile for this lens: Canon EF 50mm f/1.8 MkII"));
        QVERIFY(status->isVisible());
        QVERIFY(button->isVisible() && button->isEnabled());
        QCOMPARE(button->property("text").toString(), QString("Apply profile"));
        const QImage before = backend.preview();
        // Nothing is applied until asked.
        QVERIFY(backend.lensProfile().value("state") == "match");
        QVERIFY(QMetaObject::invokeMethod(button, "clicked"));
        QTRY_COMPARE(status->property("text").toString(), QString("Profile: Canon EF 50mm f/1.8 MkII, at 50 mm, f/2.8"));
        QCOMPARE(button->property("text").toString(), QString("Remove profile"));
        QTRY_VERIFY(backend.preview() != before);
        QVERIFY(backend.canUndo());
        backend.undo();
        QTRY_COMPARE(button->property("text").toString(), QString("Apply profile"));
        backend.redo();
        QTRY_COMPARE(button->property("text").toString(), QString("Remove profile"));
        QVERIFY(QMetaObject::invokeMethod(button, "clicked"));
        QTRY_COMPARE(button->property("text").toString(), QString("Apply profile"));
        // Off the Develop tab, the row hides with the Lens sliders.
        auto *tabs = item(window->contentItem(), "adjustmentPanel");
        showPanel(tabs, "effects");
        QVERIFY(!status->isVisible());
        showPanel(tabs, "develop");

        backend.select(1);
        QTRY_COMPARE(status->property("text").toString(), QString("No profile for this lens: manual corrections only"));
        QVERIFY(!button->isVisible());
        QVERIFY(!backend.applyLensProfile());
    }

    // The Lens section's other states: a match without a focal length, a photo without EXIF, and a
    // profile the database no longer lists (here renamed in the catalog), which renders from its
    // stored numbers as before, with a note.
    void windowShowsTheLensProfileStates() {
        QTemporaryDir dir;
        QImage photo(120, 80, QImage::Format_RGB32);
        photo.fill(qRgb(120, 130, 140));
        const auto unfocused = dir.filePath("unfocused.png"), bare = dir.filePath("bare.png"), gone = dir.filePath("gone.png");
        QVERIFY(photo.save(unfocused) && photo.save(bare) && photo.save(gone));
        const QList<MetadataValue> camera{{"Exif.Image.Make", "Canon"}, {"Exif.Image.Model", "Canon EOS 5D Mark II"},
                                          {"Exif.Photo.LensModel", "EF50mm f/1.8 II"}};
        QCOMPARE(stampPhoto(unfocused, camera), QString());
        QCOMPARE(stampPhoto(gone, camera + QList<MetadataValue>{{"Exif.Photo.FocalLength", "50/1"}, {"Exif.Photo.FNumber", "2/1"}}),
                 QString());
        const QString catalog = dir.filePath("catalog.sqlite3");
        {
            // A first session applies the profile and saves it.
            Backend backend;
            backend.openCatalog(catalog, {QUrl::fromLocalFile(unfocused), QUrl::fromLocalFile(bare), QUrl::fromLocalFile(gone)});
            QTRY_VERIFY(!backend.busy() && backend.shownPhotoCount() == 3);
            backend.select(2);
            QTRY_VERIFY(backend.sourceReady() && !backend.busy());
            QVERIFY(backend.applyLensProfile());
            QTRY_VERIFY(backend.sourceReady() && !backend.busy());
            backend.exportPhoto(QUrl::fromLocalFile(dir.filePath("listed.png")));
            QTRY_VERIFY(!backend.busy());
            QTRY_VERIFY(!backend.catalogSaving());
        }
        {
            // The database's entry "goes away": the stored name no longer matches one.
            auto db = QSqlDatabase::addDatabase("QSQLITE", "lensProfileStates");
            db.setDatabaseName(catalog);
            QVERIFY(db.open());
            QSqlQuery query(db);
            const auto saved = [&] {
                return query.exec("SELECT COUNT(*) FROM photos WHERE recipe LIKE '%Canon EF 50mm f/1.8 MkII%'") &&
                       query.next() && query.value(0).toInt() == 1;
            };
            QTRY_VERIFY(saved());
            for (const char *table : {"photos", "photo_history"})
                QVERIFY(query.exec(QString("UPDATE %1 SET recipe = replace(recipe, 'Canon EF 50mm f/1.8 MkII', 'Gone Lens 50mm')")
                                       .arg(table)));
            query.finish();
            db.close();
        }
        QSqlDatabase::removeDatabase("lensProfileStates");

        Theme theme(dir.path());
        Backend backend;
        CatalogTestPicker picker;
        backend.setPicker(&picker);
        QQmlApplicationEngine engine;
        engine.addImageProvider("photos", new PhotoProvider(backend));
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window && QTest::qWaitForWindowExposed(window));
        backend.openCatalog(catalog, {});
        QTRY_VERIFY(!backend.busy() && backend.shownPhotoCount() == 3);
        auto *row = item(window->contentItem(), "lensProfileRow");
        auto *status = item(window->contentItem(), "lensProfileStatus");
        auto *button = item(window->contentItem(), "lensProfileButton");
        QVERIFY(row && status && button);
        backend.select(0);
        QTRY_COMPARE(status->property("text").toString(),
                     QString("Canon EF 50mm f/1.8 MkII matches, but the photo doesn't record its focal length."));
        QVERIFY(row->isVisible() && !button->isVisible());
        backend.select(1);
        QTRY_VERIFY(backend.sourceReady() && !backend.busy());
        QTRY_COMPARE(status->property("text").toString(), QString("The photo doesn't record its lens: manual corrections only"));
        QVERIFY(row->isVisible() && !button->isVisible());
        backend.select(2);
        // Still applied from its stored numbers, with a note: it renders and exports exactly as when
        // the database listed it.
        QTRY_COMPARE(status->property("text").toString(),
                     QString("Profile: Gone Lens 50mm, at 50 mm, f/2 (as stored: the lens database no longer lists it)"));
        QVERIFY(button->isVisible());
        QCOMPARE(button->property("text").toString(), QString("Remove profile"));
        QTRY_VERIFY(backend.sourceReady() && !backend.busy());
        const QString output = dir.filePath("unlisted.png");
        backend.exportPhoto(QUrl::fromLocalFile(output));
        QTRY_VERIFY(!backend.busy());
        QTRY_COMPARE(item(window->contentItem(), "operationStatus")->property("text").toString(), QString("Photo exported."));
        const QImage listed(dir.filePath("listed.png")), unlisted(output);
        QVERIFY(!listed.isNull());
        QCOMPARE(unlisted, listed);
        QVERIFY(listed != photo.convertToFormat(listed.format()));

        QVERIFY(QMetaObject::invokeMethod(button, "clicked"));
        QTRY_COMPARE(status->property("text").toString(), QString("Profile for this lens: Canon EF 50mm f/1.8 MkII"));
    }

    void windowShowsTheAdjustmentLabels() {
        // The slider labels come from the adjustment table and still read as
        // the list Main.qml used to spell out.
        QTemporaryDir dir;
        Theme theme(dir.path());
        Backend backend;
        CatalogTestPicker picker;
        backend.setPicker(&picker);
        QQmlApplicationEngine engine;
        engine.addImageProvider("photos", new PhotoProvider(backend));
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        QImage photo(32, 20, QImage::Format_RGB32);
        photo.fill(Qt::gray);
        const auto path = dir.filePath("photo.png");
        QVERIFY(photo.save(path));
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(path)});
        QTRY_VERIFY(backend.sourceReady() && !backend.catalogSaving());

        auto *tabs = item(window->contentItem(), "adjustmentPanel");
        QVERIFY(tabs);
        const auto shown = [&] {
            QStringList labels;
            for (const char *section : {"develop", "effects"}) {
                showPanel(tabs, section);
                for (int control = 0; control < Adjustments::Count; ++control) {
                    auto *slider = item(window->contentItem(), QString("adjustmentSlider%1").arg(control));
                    if (slider && slider->isVisible())
                        labels << slider->parentItem()->property("label").toString();
                }
            }
            showPanel(tabs, "develop");
            return labels;
        };
        QCOMPARE(shown(), (QStringList{"Exposure", "Contrast", "Highlights", "Shadows", "Whites", "Blacks",
                                       "Saturation", "Vibrance", "Warmth", "Temperature", "Tint", "Distortion", "Lens vignetting",
                                       "Vignetting midpoint", "Red/cyan fringe", "Blue/yellow fringe", "Defringe purple",
                                       "Purple fringe hue", "Defringe green", "Green fringe hue", "Shadows tint",
                                       "Red primary hue", "Red primary saturation", "Green primary hue",
                                       "Green primary saturation", "Blue primary hue", "Blue primary saturation",
                                       "Texture", "Clarity", "Dehaze", "Vignette", "Grain", "Glow",
                                       "Glow spread", "Glow warmth", "Grain size", "Grain roughness", "Vignette midpoint",
                                       "Vignette roundness", "Vignette feather", "Sharpening", "Radius", "Masking", "Noise reduction", "Color noise reduction"}));
        // Lens corrections (issue #18) are under a Lens heading on the Develop tab only.
        auto *lensHeading = item(window->contentItem(), "lensHeading");
        QVERIFY(lensHeading);
        QVERIFY(lensHeading->isVisible());
        QCOMPARE(lensHeading->property("text").toString(), QString("Lens"));
        showPanel(tabs, "effects");
        QVERIFY(!lensHeading->isVisible());
        QVERIFY(!item(window->contentItem(), QString("adjustmentSlider%1").arg(Adjustments::LensDistortion)));
        showPanel(tabs, "develop");
        // Calibration (issue #237) is under its own heading on the Develop tab only, last, below the curve;
        // a slider edits its control by keyboard, and undo takes it back.
        auto *calibrationHeading = item(window->contentItem(), "calibrationHeading");
        QVERIFY(calibrationHeading);
        QVERIFY(calibrationHeading->isVisible());
        QCOMPARE(calibrationHeading->property("text").toString(), QString("Calibration"));
        QVERIFY(sceneRect(calibrationHeading).top() > sceneRect(item(window->contentItem(), "curveEditor")).bottom());
        auto *greenPrimaryHue = item(window->contentItem(), QString("adjustmentSlider%1").arg(Adjustments::GreenPrimaryHue));
        QVERIFY(greenPrimaryHue && greenPrimaryHue->isVisible());
        QQmlExpression calibrationName(qmlContext(greenPrimaryHue), greenPrimaryHue, "Accessible.name");
        QCOMPARE(calibrationName.evaluate().toString(), QString("Green primary hue"));
        greenPrimaryHue->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Right);
        QTRY_COMPARE(backend.values()[Adjustments::GreenPrimaryHue].toInt(), 1);
        QVERIFY(backend.canUndo());
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(backend.values()[Adjustments::GreenPrimaryHue].toInt(), 0);
        showPanel(tabs, "effects");
        QVERIFY(!calibrationHeading->isVisible());
        QVERIFY(!item(window->contentItem(), QString("adjustmentSlider%1").arg(Adjustments::GreenPrimaryHue)));
        showPanel(tabs, "develop");

        // The color mixer (issue #14): the Color tab shows one property for the eight ranges, Hue first;
        // a button switches the property, and a slider edits its control with undo.
        showPanel(tabs, "color");
        // The mixer's sliders shown (grading's show on the same tab).
        const auto visibleSliders = [&] {
            QList<int> controls;
            for (int control = Adjustments::RedHue; control <= Adjustments::MagentaLuminance; ++control) {
                auto *slider = item(window->contentItem(), QString("adjustmentSlider%1").arg(control));
                if (slider && slider->isVisible())
                    controls << control;
            }
            return controls;
        };
        const auto run = [](Adjustments::Control first) {
            QList<int> controls;
            for (int range = 0; range < Adjustments::MixerRanges; ++range)
                controls << first + range;
            return controls;
        };
        QTRY_COMPARE(visibleSliders(), run(Adjustments::RedHue));
        auto *saturationButton = item(window->contentItem(), "mixerProperty1");
        QVERIFY(saturationButton && saturationButton->isVisible());
        QVERIFY(QMetaObject::invokeMethod(saturationButton, "clicked"));
        QTRY_COMPARE(visibleSliders(), run(Adjustments::RedSaturation));
        auto *redSaturation = item(window->contentItem(), QString("adjustmentSlider%1").arg(Adjustments::RedSaturation));
        QCOMPARE(redSaturation->parentItem()->property("label").toString(), QString("Red"));
        QQmlExpression accessibleName(qmlContext(redSaturation), redSaturation, "Accessible.name");
        QCOMPARE(accessibleName.evaluate().toString(), QString("Red saturation"));
        redSaturation->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Left);
        QTRY_COMPARE(backend.values()[Adjustments::RedSaturation].toInt(), -1);
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(backend.values()[Adjustments::RedSaturation].toInt(), 0);
        QVERIFY(QMetaObject::invokeMethod(item(window->contentItem(), "mixerProperty2"), "clicked"));
        QTRY_COMPARE(visibleSliders(), run(Adjustments::RedLuminance));
        QVERIFY(QMetaObject::invokeMethod(item(window->contentItem(), "mixerProperty0"), "clicked"));

        // Sampled colors (issue #14): Sample color arms the photo picker; the gray photo is refused with
        // a message; warmed, a click adds a chip whose sliders edit it, and Remove takes it away.
        auto *sampleButton = item(window->contentItem(), "sampleColor");
        auto *photoPicker = item(window->contentItem(), "neutralPicker");
        auto *sampleHint = item(window->contentItem(), "sampleHint");
        QVERIFY(sampleButton && photoPicker && sampleHint);
        QTRY_VERIFY(sampleButton->isVisible() && sampleButton->isEnabled());
        const auto clickPhoto = [&] {
            QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                              photoPicker->mapToScene(QPointF(photoPicker->width() / 2, photoPicker->height() / 2)).toPoint());
        };
        QVERIFY(QMetaObject::invokeMethod(sampleButton, "clicked"));
        QTRY_VERIFY(photoPicker->isVisible() && window->property("pickingColor").toBool());
        QVERIFY(sampleHint->isVisible());
        clickPhoto();
        QTRY_VERIFY(!photoPicker->isVisible());
        QCOMPARE(window->property("colorRefused").toInt(), 1);
        QVERIFY(sampleHint->isVisible());
        QVERIFY(!backend.canUndo());
        backend.adjust(Adjustments::Temperature, 100);
        backend.finishAdjustment();
        QTRY_COMPARE(window->property("colorRefused").toInt(), 0);
        QVERIFY(QMetaObject::invokeMethod(sampleButton, "clicked"));
        QTRY_VERIFY(photoPicker->isVisible());
        clickPhoto();
        QTRY_COMPARE(backend.sampledColors().size(), 1);
        QCOMPARE(window->property("colorRefused").toInt(), 0);
        QVERIFY(!sampleHint->isVisible());
        QQuickItem *chip = nullptr;
        QTRY_VERIFY((chip = item(window->contentItem(), "sampledColor0")) && chip->isVisible());
        QVERIFY(chip->property("checked").toBool());
        auto *saturationShift = item(window->contentItem(), "sampledSlider5");
        QVERIFY(saturationShift && saturationShift->isVisible());
        QQmlExpression shiftName(qmlContext(saturationShift), saturationShift, "Accessible.name");
        QCOMPARE(shiftName.evaluate().toString(), QString("Sampled color 1 Saturation"));
        saturationShift->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Left);
        QTRY_COMPARE(backend.sampledColors()[0].toMap().value("saturationShift").toInt(), -1);
        auto *width = item(window->contentItem(), "sampledSlider3");
        QVERIFY(width && width->isVisible());
        QCOMPARE(width->property("value").toInt(), 10);
        // Picking a color ends when another tab shows, and Pick neutral replaces it.
        QVERIFY(QMetaObject::invokeMethod(sampleButton, "clicked"));
        QTRY_VERIFY(window->property("pickingColor").toBool());
        showPanel(tabs, "effects");
        QTRY_VERIFY(!window->property("pickingColor").toBool());
        showPanel(tabs, "color");
        auto *remove = item(window->contentItem(), "removeSampledColor");
        QTRY_VERIFY(remove && remove->isVisible());
        QVERIFY(QMetaObject::invokeMethod(remove, "clicked"));
        QTRY_VERIFY(backend.sampledColors().isEmpty());
        QTRY_VERIFY(!remove->isVisible());

        // Black and white (issue #14): the checkbox sets the control and shows the gray levels.
        auto *monochrome = item(window->contentItem(), "monochrome");
        QVERIFY(monochrome && monochrome->isVisible());
        QVERIFY(!item(window->contentItem(), QString("adjustmentSlider%1").arg(Adjustments::BlueGray)));
        QVERIFY(QMetaObject::invokeMethod(monochrome, "toggle"));
        QVERIFY(QMetaObject::invokeMethod(monochrome, "toggled"));
        QTRY_COMPARE(backend.values()[Adjustments::Monochrome].toInt(), 1);
        QQuickItem *blueGray = nullptr;
        QTRY_VERIFY((blueGray = item(window->contentItem(), QString("adjustmentSlider%1").arg(Adjustments::BlueGray))) &&
                    blueGray->isVisible());
        QCOMPARE(blueGray->parentItem()->property("label").toString(), QString("Blue"));
        while (backend.canUndo())
            backend.undo();
        QTRY_VERIFY(!monochrome->property("checked").toBool());

        // Color grading (issue #14): zone buttons choose which Hue, Saturation, and Luminance show;
        // Blending and Balance always do.
        const auto shownSlider = [&](Adjustments::Control control) {
            auto *slider = item(window->contentItem(), QString("adjustmentSlider%1").arg(control));
            return slider && slider->isVisible() ? slider : nullptr;
        };
        QTRY_VERIFY(shownSlider(Adjustments::ShadowHue) && shownSlider(Adjustments::ShadowLuminance));
        QVERIFY(shownSlider(Adjustments::GradingBlending) && shownSlider(Adjustments::GradingBalance));
        QVERIFY(!shownSlider(Adjustments::HighlightHue));
        QCOMPARE(shownSlider(Adjustments::GradingBalance)->parentItem()->property("label").toString(), QString("Balance"));
        QVERIFY(QMetaObject::invokeMethod(item(window->contentItem(), "gradingZone2"), "clicked"));
        QTRY_VERIFY(shownSlider(Adjustments::HighlightSaturation));
        QVERIFY(!shownSlider(Adjustments::ShadowHue));
        auto *highlightSaturation = shownSlider(Adjustments::HighlightSaturation);
        QCOMPARE(highlightSaturation->parentItem()->property("label").toString(), QString("Saturation"));
        QQmlExpression gradeName(qmlContext(highlightSaturation), highlightSaturation, "Accessible.name");
        QCOMPARE(gradeName.evaluate().toString(), QString("Highlights saturation"));
        highlightSaturation->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Right);
        QTRY_COMPARE(backend.values()[Adjustments::HighlightSaturation].toInt(), 1);
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(backend.values()[Adjustments::HighlightSaturation].toInt(), 0);
        QVERIFY(QMetaObject::invokeMethod(item(window->contentItem(), "gradingZone0"), "clicked"));
        showPanel(tabs, "develop");

        // Pick neutral (issue #13): the button arms the picker over the photo, a click there sets the
        // white balance as one step, and the picker closes.
        auto *pick = item(window->contentItem(), "pickNeutral");
        auto *neutralPicker = item(window->contentItem(), "neutralPicker");
        QVERIFY(pick && neutralPicker);
        QTRY_VERIFY(pick->isVisible() && pick->isEnabled());
        QVERIFY(!neutralPicker->isVisible());
        // The panel scrolls, so the button may be below its view; clicked is what a press emits.
        QVERIFY(QMetaObject::invokeMethod(pick, "clicked"));
        QTRY_VERIFY(neutralPicker->isVisible());
        QVERIFY(item(window->contentItem(), "neutralHint")->isVisible());
        QVERIFY(!backend.canUndo());
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          neutralPicker->mapToScene(QPointF(neutralPicker->width() / 2, neutralPicker->height() / 2)).toPoint());
        QTRY_VERIFY(!neutralPicker->isVisible());
        // Qt::gray is a touch blue, so the balance warms it.
        QVERIFY(backend.values()[Adjustments::Temperature].toInt() > 0);
        QVERIFY(backend.canUndo());
        QVERIFY(!item(window->contentItem(), "neutralHint")->isVisible());
        // Escape stops picking; so does showing the original, which is uncropped and unrotated.
        QVERIFY(QMetaObject::invokeMethod(pick, "clicked"));
        QTRY_VERIFY(neutralPicker->isVisible());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!neutralPicker->isVisible());
        QVERIFY(!window->property("pickingNeutral").toBool());
        QVERIFY(!window->property("showLibrary").toBool());
        QVERIFY(QMetaObject::invokeMethod(pick, "clicked"));
        QTRY_VERIFY(neutralPicker->isVisible());
        window->setProperty("original", true);
        QTRY_VERIFY(!neutralPicker->isVisible());
        QVERIFY(!window->property("pickingNeutral").toBool());
        window->setProperty("original", false);
        const auto arm = [&] {
            QVERIFY(QMetaObject::invokeMethod(pick, "clicked"));
            QTRY_VERIFY(neutralPicker->isVisible());
        };
        // Opened from the library, Escape stops picking first and leaves the editor showing.
        window->setProperty("openedFromLibrary", true);
        arm();
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!window->property("pickingNeutral").toBool());
        QVERIFY(!window->property("showLibrary").toBool());
        window->setProperty("openedFromLibrary", false);
        // 1:1, another tab, and the library each end it.
        arm();
        window->setProperty("actualPixels", true);
        QTRY_VERIFY(!window->property("pickingNeutral").toBool());
        window->setProperty("actualPixels", false);
        auto *panel = item(window->contentItem(), "adjustmentPanel");
        QVERIFY(panel);
        arm();
        QVERIFY(QMetaObject::invokeMethod(panel, "switchSection"));
        QTRY_VERIFY(!window->property("pickingNeutral").toBool());
        QVERIFY(!neutralPicker->isVisible());
        // Through Effects and back to Develop.
        QVERIFY(QMetaObject::invokeMethod(panel, "switchSection"));
        QVERIFY(QMetaObject::invokeMethod(panel, "switchSection"));
        arm();
        window->setProperty("showLibrary", true);
        QTRY_VERIFY(!window->property("pickingNeutral").toBool());
        window->setProperty("showLibrary", false);
        // The too-dark message stays through changes that aren't edits and goes with the next edit.
        window->setProperty("neutralTooDark", true);
        QTRY_VERIFY(item(window->contentItem(), "neutralHint")->isVisible());
        emit backend.changed();
        QVERIFY(window->property("neutralTooDark").toBool());
        backend.adjust(Adjustments::Exposure, 10);
        backend.finishAdjustment();
        QTRY_VERIFY(!window->property("neutralTooDark").toBool());

        // Auto tone (issue #13): the button sets the tone as one step. The photo is flat mid gray,
        // which Auto tone leaves as it is (darkening would pull its white point down), so a darkened
        // exposure comes back to 0.
        auto *autoToneButton = item(window->contentItem(), "autoTone");
        QVERIFY(autoToneButton && autoToneButton->isEnabled());
        while (backend.canUndo())
            backend.undo();
        backend.adjust(Adjustments::Exposure, -150);
        backend.finishAdjustment();
        QVERIFY(QMetaObject::invokeMethod(autoToneButton, "clicked"));
        QTRY_COMPARE(backend.values()[Adjustments::Exposure].toInt(), 0);
        backend.undo();
        QCOMPARE(backend.values()[Adjustments::Exposure].toInt(), -150);
        backend.undo();
        QVERIFY(!backend.canUndo());

        // Point curves (issue #13): click adds a point, dragging moves it as one step, double-click
        // removes it; the keyboard chooses and moves points; the channel buttons switch curves.
        window->resize(1160, 1800);
        QTRY_COMPARE(window->contentItem()->height(), 1800.0);
        auto *area = item(window->contentItem(), "curveArea");
        QVERIFY(area);
        QTRY_VERIFY(area->isVisible() && area->isEnabled() && area->height() > 100);
        // The panel scrolls: a click on a part of the graph outside its view would miss.
        QTRY_VERIFY(!QQuickTest::qIsPolishScheduled(window) && scrollIntoView(area) &&
                    QRectF(QPointF(0, 0), QSizeF(window->size())).contains(sceneRect(area)));
        const auto at = [&](double x, double y) {
            return area->mapToScene(QPointF(x / 255 * area->width(), (255 - y) / 255 * area->height())).toPoint();
        };
        const auto rgb = [&] { return backend.curves()[0].toList(); };
        while (backend.canUndo())
            backend.undo();
        QVERIFY(rgb().isEmpty());
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, at(128, 128));
        QTest::mouseMove(window, at(128, 160));
        QTest::mouseMove(window, at(128, 190));
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, at(128, 190));
        QTRY_COMPARE(rgb().size(), 3);
        QVERIFY(qAbs(rgb()[1].toList()[1].toInt() - 190) <= 2);
        backend.undo();
        // One step: the drag. The press only placed a point on the line, which stays.
        QVERIFY(!backend.canUndo());
        QCOMPARE(rgb(), (QVariantList{QVariantList{0, 0}, QVariantList{128, 128}, QVariantList{255, 255}}));
        backend.redo();
        // The keyboard: undo and redo changed the points, so nothing is selected until ] chooses the
        // first point and again the middle one; Up moves it, Shift+Left by 10, ] picks the next.
        QVERIFY(area->hasActiveFocus());
        const QVariantList unmoved = rgb();
        QTest::keyClick(window, Qt::Key_Up);
        QCOMPARE(rgb(), unmoved);
        QTest::keyClick(window, Qt::Key_BracketRight);
        QTest::keyClick(window, Qt::Key_BracketRight);
        const int y = rgb()[1].toList()[1].toInt(), x = rgb()[1].toList()[0].toInt();
        QTest::keyClick(window, Qt::Key_Up);
        QTRY_COMPARE(rgb()[1].toList()[1].toInt(), y + 1);
        QTest::keyClick(window, Qt::Key_Left, Qt::ShiftModifier);
        QTRY_COMPARE(rgb()[1].toList()[0].toInt(), x - 10);
        QTest::keyClick(window, Qt::Key_BracketRight);
        QTest::keyClick(window, Qt::Key_Down);
        QTRY_COMPARE(rgb()[2].toList(), (QVariantList{255, 254}));
        // Delete removes the selected point; the ends stay at least two.
        QTest::keyClick(window, Qt::Key_BracketLeft);
        QTest::keyClick(window, Qt::Key_Delete);
        QTRY_COMPARE(rgb().size(), 2);
        QTest::keyClick(window, Qt::Key_Delete);
        QCOMPARE(rgb().size(), 2);
        // Double-click removes a point.
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, at(64, 64));
        QTRY_COMPARE(rgb().size(), 3);
        QTest::mouseDClick(window, Qt::LeftButton, Qt::NoModifier, at(64, 64));
        QTRY_COMPARE(rgb().size(), 2);
        // Another channel edits its own curve.
        auto *blue = item(window->contentItem(), "curveChannel3");
        QVERIFY(blue);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          blue->mapToScene(QPointF(blue->width() / 2, blue->height() / 2)).toPoint());
        QTRY_VERIFY(blue->property("highlighted").toBool());
        // Clicking the shown channel again keeps it shown.
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          blue->mapToScene(QPointF(blue->width() / 2, blue->height() / 2)).toPoint());
        QVERIFY(blue->property("highlighted").toBool());
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, at(128, 100));
        QTRY_COMPARE(backend.curves()[3].toList().size(), 3);
        QCOMPARE(rgb().size(), 2);
        // Reset curve straightens the shown channel only.
        auto *resetCurve = item(window->contentItem(), "resetCurve");
        QVERIFY(resetCurve && resetCurve->isEnabled());
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          resetCurve->mapToScene(QPointF(resetCurve->width() / 2, resetCurve->height() / 2)).toPoint());
        QTRY_VERIFY(backend.curves()[3].toList().isEmpty());
        QCOMPARE(rgb().size(), 2);
        // Insert adds a point on the curve after the selected one, from the keyboard alone.
        area->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_BracketRight);
        QTest::keyClick(window, Qt::Key_Insert);
        QTRY_COMPARE(backend.curves()[3].toList(), (QVariantList{QVariantList{0, 0}, QVariantList{128, 128}, QVariantList{255, 255}}));
        QTest::keyClick(window, Qt::Key_Up);
        QTRY_COMPARE(backend.curves()[3].toList(), (QVariantList{QVariantList{0, 0}, QVariantList{128, 129}, QVariantList{255, 255}}));
        // An undo changes the points under the selection: the keys then move nothing until a point
        // is chosen again.
        // The point on the line was no step; the move was. Undo leaves the point on the line.
        const QVariantList onTheLine{QVariantList{0, 0}, QVariantList{128, 128}, QVariantList{255, 255}};
        backend.undo();
        QCOMPARE(backend.curves()[3].toList(), onTheLine);
        QTest::keyClick(window, Qt::Key_Up);
        QCOMPARE(backend.curves()[3].toList(), onTheLine);

        // A refresh that doesn't change the points, like export progress, doesn't end a drag.
        QVERIFY(backend.setCurve(3, {}));
        backend.finishAdjustment();
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, at(128, 128));
        QTest::mouseMove(window, at(128, 160));
        emit backend.changed();
        QTest::mouseMove(window, at(128, 200));
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, at(128, 200));
        QTRY_VERIFY(qAbs(backend.curves()[3].toList()[1].toList()[1].toInt() - 200) <= 2);
        // A plain click on a straight curve leaves a point to pull later.
        QVERIFY(backend.setCurve(3, {}));
        backend.finishAdjustment();
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, at(100, 100));
        QTRY_COMPARE(backend.curves()[3].toList().size(), 3);
        // A double-click removes a point, and moving on before the release pulls nothing.
        QVERIFY(backend.setCurve(3, {QVariant(QVariantList{0, 0}), QVariant(QVariantList{64, 89}),
                                     QVariant(QVariantList{192, 230}), QVariant(QVariantList{255, 255})}));
        backend.finishAdjustment();
        // The double-click as the platform delivers it, with the cursor moving before the button
        // comes up (QTest spaces separate calls past the double-click interval).
        const auto send = [&](QEvent::Type type, QPoint position, Qt::MouseButtons buttons) {
            QMouseEvent event(type, position, window->mapToGlobal(position),
                              type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton, buttons, Qt::NoModifier);
            QCoreApplication::sendEvent(window, &event);
        };
        send(QEvent::MouseButtonPress, at(64, 89), Qt::LeftButton);
        send(QEvent::MouseButtonRelease, at(64, 89), Qt::NoButton);
        send(QEvent::MouseButtonPress, at(64, 89), Qt::LeftButton);
        send(QEvent::MouseButtonDblClick, at(64, 89), Qt::LeftButton);
        send(QEvent::MouseMove, at(66, 91), Qt::LeftButton);
        send(QEvent::MouseMove, at(70, 95), Qt::LeftButton);
        send(QEvent::MouseButtonRelease, at(70, 95), Qt::NoButton);
        QTRY_COMPARE(backend.curves()[3].toList(),
                     (QVariantList{QVariantList{0, 0}, QVariantList{192, 230}, QVariantList{255, 255}}));
        // Another photo whose curve shows the same points: the selection doesn't carry over, so a key
        // doesn't move the new photo's point.
        QVERIFY(backend.setCurve(3, {}));
        backend.finishAdjustment();
        QImage second(32, 20, QImage::Format_RGB32);
        second.fill(Qt::darkGray);
        QVERIFY(second.save(dir.filePath("second.png")));
        backend.importPhotos({QUrl::fromLocalFile(dir.filePath("second.png"))});
        QTRY_VERIFY(!backend.busy() && backend.photos().size() == 2);
        backend.select(0);
        QTRY_VERIFY(backend.sourceReady());
        area->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_BracketRight);
        backend.select(1);
        QTRY_VERIFY(backend.sourceReady() && backend.selected() == 1);
        QTest::keyClick(window, Qt::Key_Up);
        QVERIFY(backend.curves()[3].toList().isEmpty());
        QVERIFY(!backend.canUndo());
        // A curve edit, like a slider, replaces the too-dark message.
        window->setProperty("neutralTooDark", true);
        QVERIFY(backend.setCurve(0, {QVariant(QVariantList{0, 10}), QVariant(QVariantList{255, 255})}));
        backend.finishAdjustment();
        QTRY_VERIFY(!window->property("neutralTooDark").toBool());
    }

    // Issue #21: Glow's style is a menu on the Effects tab, between Glow and its spread and warmth; it
    // changes the edit, and undo and reset move it back.
    void windowChoosesAGlowStyle() {
        QTemporaryDir dir;
        Theme theme(dir.path());
        Backend backend;
        CatalogTestPicker picker;
        backend.setPicker(&picker);
        QQmlApplicationEngine engine;
        engine.addImageProvider("photos", new PhotoProvider(backend));
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        QImage photo(64, 40, QImage::Format_RGB32);
        photo.fill(qRgb(30, 30, 30));
        for (int y = 15; y < 25; ++y)
            for (int x = 27; x < 37; ++x)
                photo.setPixel(x, y, qRgb(255, 255, 255));
        const auto path = dir.filePath("photo.png");
        QVERIFY(photo.save(path));
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(path)});
        QTRY_VERIFY(backend.sourceReady() && !backend.catalogSaving());

        auto *tabs = item(window->contentItem(), "adjustmentPanel");
        auto *menu = item(window->contentItem(), "glowStyle");
        QVERIFY(tabs && menu);
        QVERIFY(!menu->isVisible());
        showPanel(tabs, "effects");
        QTRY_VERIFY(menu->isVisible() && menu->isEnabled());
        QCOMPARE(menu->property("count").toInt(), 4);
        QStringList names;
        for (int i = 0; i < 4; ++i) {
            QString text;
            QVERIFY(QMetaObject::invokeMethod(menu, "textAt", Q_RETURN_ARG(QString, text), Q_ARG(int, i)));
            names << text;
        }
        QCOMPARE(names, (QStringList{"Glow", "Bloom", "Halation", "Diffusion"}));
        QCOMPARE(menu->property("currentIndex").toInt(), 0);
        QQmlExpression menuName(qmlContext(menu), menu, "Accessible.name");
        QCOMPARE(menuName.evaluate().toString(), QString("Glow style"));
        // Below Glow, above Spread and Warmth.
        auto *glow = item(window->contentItem(), QString("adjustmentSlider%1").arg(Adjustments::Glow));
        auto *spread = item(window->contentItem(), QString("adjustmentSlider%1").arg(Adjustments::GlowSpread));
        auto *warmth = item(window->contentItem(), QString("adjustmentSlider%1").arg(Adjustments::GlowWarmth));
        QVERIFY(glow && spread && warmth && spread->isVisible() && warmth->isVisible());
        QVERIFY(!item(window->contentItem(), QString("adjustmentSlider%1").arg(Adjustments::GlowStyle)));
        const auto top = [&](QQuickItem *control) { return control->mapToScene(QPointF(0, 0)).y(); };
        QTRY_VERIFY(top(glow) < top(menu) && top(menu) < top(spread) && top(spread) < top(warmth));
        QCOMPARE(spread->parentItem()->property("label").toString(), QString("Glow spread"));

        backend.adjust(Adjustments::Glow, 60);
        backend.finishAdjustment();
        const QImage glowing = backend.preview();
        // Real input: the keyboard on the focused menu, then a click in its open list, so a menu that
        // lost its binding to the edit would show the wrong style after undo, redo, and reset.
        menu->forceActiveFocus();
        QTRY_VERIFY(menu->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Down);
        QTest::keyClick(window, Qt::Key_Down);
        QTRY_COMPARE(backend.values()[Adjustments::GlowStyle].toInt(), 2);
        QCOMPARE(menu->property("currentIndex").toInt(), 2);
        QTRY_VERIFY(backend.preview() != glowing);
        backend.undo();
        QTRY_COMPARE(backend.values()[Adjustments::GlowStyle].toInt(), 1);
        QTRY_COMPARE(menu->property("currentIndex").toInt(), 1);
        backend.undo();
        QTRY_COMPARE(backend.values()[Adjustments::GlowStyle].toInt(), 0);
        QTRY_COMPARE(menu->property("currentIndex").toInt(), 0);
        QCOMPARE(backend.values()[Adjustments::Glow].toInt(), 60);
        QTRY_COMPARE(backend.preview(), glowing);
        backend.redo();
        backend.redo();
        QTRY_COMPARE(menu->property("currentIndex").toInt(), 2);
        // Up from the first style changes nothing and adds no step.
        backend.undo();
        backend.undo();
        QTRY_COMPARE(menu->property("currentIndex").toInt(), 0);
        QTest::keyClick(window, Qt::Key_Up);
        QCOMPARE(backend.values()[Adjustments::GlowStyle].toInt(), 0);
        QVERIFY(backend.canRedo());

        // A click on Diffusion in the open list, with the panel scrolled to show the menu (the grain's
        // and vignette's refinements, issue #21 slice 2, push it below the window's bottom).
        QQuickItem *panelView = menu->parentItem();
        while (panelView && !panelView->inherits("QQuickFlickable"))
            panelView = panelView->parentItem();
        QVERIFY(panelView);
        panelView->setProperty("contentY", std::max(0.0, menu->mapToItem(panelView->property("contentItem").value<QQuickItem *>(),
                                                                         QPointF(0, 0)).y() - 100));
        QTRY_VERIFY(menu->mapToScene(QPointF(0, menu->height())).y() < window->height());
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          menu->mapToScene(QPointF(menu->width() / 2, menu->height() / 2)).toPoint());
        auto *popup = menu->property("popup").value<QObject *>();
        QVERIFY(popup);
        QTRY_VERIFY(popup->property("opened").toBool());
        auto *list = popup->property("contentItem").value<QQuickItem *>();
        QVERIFY(list);
        QQuickItem *diffusion = nullptr;
        // The list's delegates are its visual children, not its QObject children.
        const std::function<QQuickItem *(QQuickItem *)> find = [&](QQuickItem *parent) -> QQuickItem * {
            for (auto *child : parent->childItems()) {
                if (child->property("text").toString() == "Diffusion" && child->isVisible() && child->width() > 0)
                    return child;
                if (auto *found = find(child))
                    return found;
            }
            return nullptr;
        };
        QTRY_VERIFY((diffusion = find(list)));
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          diffusion->mapToScene(QPointF(diffusion->width() / 2, diffusion->height() / 2)).toPoint());
        QTRY_COMPARE(backend.values()[Adjustments::GlowStyle].toInt(), 3);
        QCOMPARE(menu->property("currentIndex").toInt(), 3);
        QTRY_VERIFY(!popup->property("visible").toBool());
        QVERIFY(!backend.canRedo());
        backend.undo();
        QTRY_COMPARE(menu->property("currentIndex").toInt(), 0);
        backend.redo();
        QTRY_COMPARE(menu->property("currentIndex").toInt(), 3);
        backend.reset();
        QTRY_COMPARE(backend.values()[Adjustments::GlowStyle].toInt(), 0);
        QTRY_COMPARE(menu->property("currentIndex").toInt(), 0);
        QCOMPARE(backend.values()[Adjustments::Glow].toInt(), 0);
        backend.undo();
        QTRY_COMPARE(menu->property("currentIndex").toInt(), 3);
        QTRY_VERIFY(!backend.catalogSaving());
    }

    // Issue #21 slice 2: Vignette's midpoint, roundness, and feather show under Vignette, and Grain's size
    // and roughness under Grain; each changes the edit by keyboard, and undo, redo, and reset move it.
    void windowRefinesGrainAndVignette() {
        QTemporaryDir dir;
        Theme theme(dir.path());
        Backend backend;
        CatalogTestPicker picker;
        backend.setPicker(&picker);
        QQmlApplicationEngine engine;
        engine.addImageProvider("photos", new PhotoProvider(backend));
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        QImage photo(96, 64, QImage::Format_RGB32);
        photo.fill(qRgb(128, 128, 128));
        const auto path = dir.filePath("photo.png");
        QVERIFY(photo.save(path));
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(path)});
        QTRY_VERIFY(backend.sourceReady() && !backend.catalogSaving());

        auto *tabs = item(window->contentItem(), "adjustmentPanel");
        QVERIFY(tabs);
        const auto slider = [&](int control) {
            return item(window->contentItem(), QString("adjustmentSlider%1").arg(control));
        };
        QVERIFY(!slider(Adjustments::GrainSize));
        showPanel(tabs, "effects");
        const std::array order{Adjustments::Dehaze, Adjustments::Vignette, Adjustments::VignetteMidpoint,
                               Adjustments::VignetteRoundness, Adjustments::VignetteFeather, Adjustments::Grain,
                               Adjustments::GrainSize, Adjustments::GrainRoughness, Adjustments::Glow};
        QTRY_VERIFY(slider(Adjustments::VignetteFeather) && slider(Adjustments::VignetteFeather)->isVisible());
        const auto top = [&](QQuickItem *control) { return control->mapToScene(QPointF(0, 0)).y(); };
        for (std::size_t i = 0; i + 1 < order.size(); ++i) {
            auto *above = slider(order[i]), *below = slider(order[i + 1]);
            QVERIFY(above && below && above->isVisible() && below->isVisible());
            QTRY_VERIFY2(top(above) < top(below), qPrintable(QString::number(order[i])));
        }
        auto *menu = item(window->contentItem(), "glowStyle");
        QVERIFY(menu && top(slider(Adjustments::Glow)) < top(menu));
        QStringList labels;
        for (const auto control : {Adjustments::VignetteMidpoint, Adjustments::VignetteRoundness,
                                   Adjustments::VignetteFeather, Adjustments::GrainSize, Adjustments::GrainRoughness}) {
            labels << slider(control)->parentItem()->property("label").toString();
            QCOMPARE(slider(control)->property("from").toInt(), -100);
            QCOMPARE(slider(control)->property("to").toInt(), 100);
            QQmlExpression name(qmlContext(slider(control)), slider(control), "Accessible.name");
            QCOMPARE(name.evaluate().toString(), labels.last());
        }
        QCOMPARE(labels, (QStringList{"Vignette midpoint", "Vignette roundness", "Vignette feather", "Grain size",
                                      "Grain roughness"}));

        backend.adjust(Adjustments::Vignette, -80);
        backend.finishAdjustment();
        backend.adjust(Adjustments::Grain, 60);
        backend.finishAdjustment();
        QTRY_VERIFY(!backend.catalogSaving());
        for (const auto control : {Adjustments::VignetteMidpoint, Adjustments::VignetteRoundness,
                                   Adjustments::VignetteFeather, Adjustments::GrainSize, Adjustments::GrainRoughness}) {
            const QString name = QString::number(control);
            const QImage before = backend.preview();
            auto *refinement = slider(control);
            refinement->forceActiveFocus();
            QTRY_VERIFY(refinement->hasActiveFocus());
            for (int i = 0; i < 30; ++i)
                QTest::keyClick(window, Qt::Key_Left);
            QTRY_COMPARE(backend.values()[control].toInt(), -30);
            QCOMPARE(refinement->property("value").toInt(), -30);
            QTRY_VERIFY2(backend.preview() != before, qPrintable(name));
            QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
            QTRY_VERIFY2(backend.values()[control].toInt() > -30, qPrintable(name));
            // Each key press is its own step; undo them all, back to 0 and the earlier preview.
            while (backend.values()[control].toInt() != 0 && backend.canUndo())
                backend.undo();
            QCOMPARE(backend.values()[control].toInt(), 0);
            QTRY_COMPARE(refinement->property("value").toInt(), 0);
            QTRY_COMPARE(backend.preview(), before);
            QCOMPARE(backend.values()[Adjustments::Grain].toInt(), 60);
            QCOMPARE(backend.values()[Adjustments::Vignette].toInt(), -80);
            backend.redo();
            QTRY_COMPARE(refinement->property("value").toInt(), -1);
            backend.undo();
            QTRY_COMPARE(refinement->property("value").toInt(), 0);
        }
        backend.adjust(Adjustments::VignetteFeather, 45);
        backend.finishAdjustment();
        backend.adjust(Adjustments::GrainSize, -70);
        backend.finishAdjustment();
        QTRY_COMPARE(slider(Adjustments::GrainSize)->property("value").toInt(), -70);
        backend.reset();
        QTRY_COMPARE(slider(Adjustments::GrainSize)->property("value").toInt(), 0);
        QCOMPARE(slider(Adjustments::VignetteFeather)->property("value").toInt(), 0);
        QCOMPARE(backend.values()[Adjustments::Grain].toInt(), 0);
        backend.undo();
        QTRY_COMPARE(slider(Adjustments::GrainSize)->property("value").toInt(), -70);
        QCOMPARE(slider(Adjustments::VignetteFeather)->property("value").toInt(), 45);
        QTRY_VERIFY(!backend.catalogSaving());
    }

    void windowShowsTheInfoTab() {
        // The Info tab: the source details with the location hidden until asked for, editable fields with
        // accessible names that save on Return, and its strings.
        QTemporaryDir dir;
        metadata_controller_testing::setSourceReader([](const QString &) {
            SourceMetadataRecord record;
            record.readOk = true;
            record.make = "Fujifilm";
            record.model = "X-T5";
            record.capturedAt = "2024-06-15T14:30:45";
            record.fNumber = 2.8;
            record.exposureSeconds = 0.004;
            record.iso = 200;
            record.gpsLatitude = 55.676098;
            record.gpsLongitude = 12.568337;
            return record;
        });
        const auto restoreReader = qScopeGuard([] { metadata_controller_testing::setSourceReader({}); });
        Theme theme(dir.path());
        Backend backend;
        CatalogTestPicker picker;
        backend.setPicker(&picker);
        QQmlApplicationEngine engine;
        engine.addImageProvider("photos", new PhotoProvider(backend));
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        QImage photo(32, 20, QImage::Format_RGB32);
        photo.fill(Qt::gray);
        const auto path = dir.filePath("photo.png");
        QVERIFY(photo.save(path));
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(path)});
        QTRY_VERIFY(backend.sourceReady() && !backend.catalogSaving());

        auto *tabs = item(window->contentItem(), "adjustmentPanel");
        auto *panel = item(window->contentItem(), "metadataPanel");
        QVERIFY(tabs && panel && item(window->contentItem(), "infoSection"));
        QVERIFY(!panel->isVisible());
        showPanel(tabs, "info");
        QTRY_VERIFY(panel->isVisible());
        QVERIFY(!item(window->contentItem(), QString("adjustmentSlider%1").arg(Adjustments::Exposure)));

        // Every visible text in the panel.
        const auto shownTexts = [&] {
            QStringList texts;
            QList<QQuickItem *> pending{panel};
            while (!pending.isEmpty()) {
                auto *next = pending.takeFirst();
                if (!next->isVisible())
                    continue;
                const QString text = next->property("text").toString();
                if (!text.isEmpty())
                    texts << text;
                pending << next->childItems();
            }
            return texts;
        };
        QTRY_VERIFY(shownTexts().contains("f/2.8"));
        QVERIFY(shownTexts().contains("Fujifilm X-T5"));
        QVERIFY(shownTexts().contains("1/250 s"));
        QVERIFY(shownTexts().contains("2024-06-15 14:30:45 (time zone unknown)"));
        // The sidecar status line: import found none beside this photo.
        auto *sidecarStatus = item(window->contentItem(), "sidecarStatus");
        QVERIFY(sidecarStatus && sidecarStatus->isVisible());
        QCOMPARE(sidecarStatus->property("text").toString(), QString("No sidecar"));

        // The location is only said to exist; its coordinates appear on request.
        auto *recorded = item(window->contentItem(), "locationRecorded");
        auto *coordinates = item(window->contentItem(), "locationText");
        auto *reveal = item(window->contentItem(), "revealLocation");
        QVERIFY(recorded && coordinates && reveal);
        QVERIFY(recorded->isVisible() && reveal->isVisible() && !coordinates->isVisible());
        for (const auto &text : shownTexts())
            QVERIFY2(!text.contains("55.6") && !text.contains("12.5"), qPrintable(text));
        QVERIFY(QMetaObject::invokeMethod(reveal, "clicked"));
        QTRY_VERIFY(coordinates->isVisible());
        QCOMPARE(coordinates->property("text").toString(), QString("55.676098, 12.568337"));
        QVERIFY(QMetaObject::invokeMethod(reveal, "clicked"));
        QTRY_VERIFY(!coordinates->isVisible());

        // Each field has its own accessible name.
        const QStringList keys{"title", "caption", "creator", "copyright", "captureOverride"};
        const auto accessibleName = [&](QQuickItem *field) {
            QQmlExpression name(qmlContext(field), field, "Accessible.name");
            return name.evaluate().toString();
        };
        QStringList names;
        for (const auto &key : keys) {
            auto *field = item(window->contentItem(), "metadataField-" + key);
            QVERIFY2(field && field->isVisible() && field->isEnabled(), qPrintable(key));
            names << accessibleName(field);
            QVERIFY2(!names.last().isEmpty(), qPrintable(key));
        }
        QCOMPARE(names, (QStringList{"Title", "Caption", "Creator", "Copyright", "Capture time override"}));

        // Typing into a field leaves the single-key shortcuts alone (Q quits, E switches tabs), and Return
        // saves the trimmed text.
        auto *title = item(window->contentItem(), "metadataField-title");
        title->forceActiveFocus();
        for (const char key : std::string(" Quay E "))
            QTest::keyClick(window, key);
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE(backend.metadata().value("title").toString(), QString("Quay E"));
        QCOMPARE(title->property("text").toString(), QString("Quay E"));
        QVERIFY(window->isVisible());
        QCOMPARE(tabs->property("showing").toString(), QString("info"));
        QTRY_VERIFY(!backend.catalogSaving());
        QVERIFY(backend.catalogSaveError().isEmpty());
        // A change from the backend reaches the field.
        QCOMPARE(backend.setMetadataField("creator", "Ada"), QString());
        QCOMPARE(item(window->contentItem(), "metadataField-creator")->property("text").toString(), QString("Ada"));
        // An invalid capture time is refused and marked, and saves nothing.
        auto *capture = item(window->contentItem(), "metadataField-captureOverride");
        capture->forceActiveFocus();
        for (const char key : std::string("yesterday"))
            QTest::keyClick(window, key);
        QTest::keyClick(window, Qt::Key_Return);
        const QString formatError("Not saved: use the form 2024-06-15 14:30:45, optionally with +02:00");
        QTRY_COMPARE(capture->property("error").toString(), formatError);
        QVERIFY(item(window->contentItem(), "metadataError-captureOverride")->isVisible());
        QCOMPARE(backend.metadata().value("captureOverride").toString(), QString());
        QVERIFY(accessibleName(capture) == "Capture time override");
        title->forceActiveFocus();
        QTRY_COMPARE(capture->property("text").toString(), QString("yesterday"));

        // Text left in a field when a backup starts isn't saved, and says why rather than blaming the format.
        struct Hold {
            QSemaphore entered;
            QSemaphore release;
        };
        const auto hold = std::make_shared<Hold>();
        catalog_session_testing::setTransferHook([hold] {
            hold->entered.release();
            hold->release.acquire();
        });
        const auto releaseTransfer = qScopeGuard([hold] {
            hold->release.release(10);
            catalog_session_testing::setTransferHook({});
        });
        auto *copyright = item(window->contentItem(), "metadataField-copyright");
        copyright->forceActiveFocus();
        for (const char key : std::string("Ann"))
            QTest::keyClick(window, key);
        QTRY_VERIFY(backend.canBackupCatalog());
        backend.createCatalogBackup(QUrl::fromLocalFile(dir.filePath("backup.sqlite3")));
        QTRY_VERIFY(hold->entered.available() > 0);
        title->forceActiveFocus();
        QTRY_COMPARE(copyright->property("error").toString(),
                     QString("Not saved: the catalog can't be changed right now."));
        QVERIFY(item(window->contentItem(), "metadataError-copyright")->isVisible());
        QCOMPARE(backend.metadata().value("copyright").toString(), QString());
        hold->release.release();
        QTRY_VERIFY(!backend.catalogTransfer());
        copyright->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE(backend.metadata().value("copyright").toString(), QString("Ann"));
        QCOMPARE(copyright->property("error").toString(), QString());

        // Text typed but not committed when another photo is selected is saved to the photo it was typed
        // for, even when both photos hold the same value, and never to the new one.
        QImage second(32, 20, QImage::Format_RGB32);
        second.fill(Qt::darkGray);
        const auto secondPath = dir.filePath("second.png");
        QVERIFY(second.save(secondPath));
        // Its sidecar is read on import, and the Info tab says which file the fields came from.
        QVERIFY(write(dir.filePath("second.xmp"),
                      "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
                      "<rdf:Description rdf:about=\"\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\">"
                      "<dc:creator><rdf:Seq><rdf:li>Sidecar Author</rdf:li></rdf:Seq></dc:creator>"
                      "</rdf:Description></rdf:RDF></x:xmpmeta>"));
        backend.importPhotos({QUrl::fromLocalFile(secondPath)});
        QTRY_VERIFY(backend.selected() == 1 && backend.sourceReady() && !backend.busy() && !backend.catalogSaving());
        QTRY_COMPARE(sidecarStatus->property("text").toString(), QString("Read from sidecar second.xmp"));
        QCOMPARE(backend.metadata().value("creator").toString(), QString("Sidecar Author"));
        auto *captionField = item(window->contentItem(), "metadataField-caption");
        QTRY_COMPARE(captionField->property("text").toString(), QString());
        captionField->forceActiveFocus();
        for (const char key : std::string("Typed"))
            QTest::keyClick(window, key);
        backend.select(0);
        QTRY_VERIFY(backend.selected() == 0 && backend.sourceReady());
        QCOMPARE(captionField->property("text").toString(), QString());
        title->forceActiveFocus();
        QTRY_VERIFY(!backend.catalogSaving());
        QCOMPARE(backend.metadata().value("caption").toString(), QString());
        backend.select(1);
        QTRY_VERIFY(backend.selected() == 1 && backend.sourceReady());
        QCOMPARE(backend.metadata().value("caption").toString(), QString("Typed"));
        QCOMPARE(captionField->property("text").toString(), QString("Typed"));

        // Keywords: typed with commas and added on Return, without triggering single-key shortcuts.
        auto *keywordInput = item(window->contentItem(), "keywordInput");
        QVERIFY(keywordInput && keywordInput->isVisible() && keywordInput->isEnabled());
        QCOMPARE(accessibleName(keywordInput), QString("Add keywords"));
        keywordInput->forceActiveFocus();
        for (const char key : std::string("Quay, Beach,beach"))
            QTest::keyClick(window, key);
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE(backend.keywords(), QStringList({"Beach", "Quay"}));
        QCOMPARE(keywordInput->property("text").toString(), QString());
        QVERIFY(window->isVisible());
        QCOMPARE(tabs->property("showing").toString(), QString("info"));
        QQuickItem *beachChip = nullptr;
        QTRY_VERIFY((beachChip = item(window->contentItem(), "keywordChip-Beach")) && beachChip->isVisible());
        auto *quayChip = item(window->contentItem(), "keywordChip-Quay");
        QVERIFY(quayChip);
        QCOMPARE(accessibleName(beachChip), QString("Keyword Beach"));
        QCOMPARE(accessibleName(item(window->contentItem(), "removeKeyword-Beach")), QString("Remove keyword Beach"));
        // Tab from the field before them reaches the chips in order; Delete removes the focused one and
        // moves to the next, and Backspace removes the last and returns to the field.
        capture->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Tab);
        QTRY_VERIFY(beachChip->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Tab);
        QTRY_VERIFY(quayChip->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Tab, Qt::ShiftModifier);
        QTRY_VERIFY(beachChip->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Delete);
        QTRY_COMPARE(backend.keywords(), QStringList({"Quay"}));
        QTRY_VERIFY(item(window->contentItem(), "keywordChip-Quay") &&
                    item(window->contentItem(), "keywordChip-Quay")->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Backspace);
        QTRY_COMPARE(backend.keywords(), QStringList());
        QTRY_VERIFY(keywordInput->hasActiveFocus());
        // The × button removes a keyword too.
        QCOMPARE(backend.addKeyword("Beach, Harbour"), QString());
        QTRY_VERIFY(item(window->contentItem(), "removeKeyword-Harbour"));
        QVERIFY(QMetaObject::invokeMethod(item(window->contentItem(), "removeKeyword-Harbour"), "clicked"));
        QTRY_COMPARE(backend.keywords(), QStringList({"Beach"}));
        // An invalid keyword is refused and says why.
        keywordInput->setProperty("text", QString(257, 'k'));
        QVERIFY(QMetaObject::invokeMethod(keywordInput, "accepted"));
        QTRY_VERIFY(item(window->contentItem(), "keywordError")->isVisible());
        QCOMPARE(item(window->contentItem(), "keywordError")->property("text").toString(),
                 QString("Not saved: a keyword can be at most 256 characters, on one line."));
        QCOMPARE(backend.keywords(), QStringList({"Beach"}));
        keywordInput->setProperty("text", QString());

        // Another photo is offered the keywords already in use, and a suggestion completes the typed one.
        backend.select(0);
        QTRY_VERIFY(backend.selected() == 0 && backend.sourceReady());
        QTRY_VERIFY(!item(window->contentItem(), "keywordChip-Beach"));
        keywordInput->forceActiveFocus();
        for (const char key : std::string("Dusk, BE"))
            QTest::keyClick(window, key);
        QQuickItem *suggestion = nullptr;
        QTRY_VERIFY((suggestion = item(window->contentItem(), "keywordSuggestion-Beach")) && suggestion->isVisible());
        QCOMPARE(accessibleName(suggestion), QString("Add keyword Beach"));
        QVERIFY(QMetaObject::invokeMethod(suggestion, "clicked"));
        QTRY_COMPARE(backend.keywords(), QStringList({"Beach", "Dusk"}));
        QCOMPARE(keywordInput->property("text").toString(), QString());
        QTRY_VERIFY(!backend.catalogSaving());

        // Text refused while a restore runs belongs to the replaced catalog: once the restore ends it is
        // discarded, even when the restored catalog holds a photo with the same key, so it can never be
        // committed there.
        QTRY_VERIFY(backend.canBackupCatalog() && !backend.catalogSaving());
        hold->release.release();
        backend.createCatalogBackup(QUrl::fromLocalFile(dir.filePath("before-restore.sqlite3")));
        QTRY_VERIFY(!backend.catalogTransfer());
        QVERIFY2(backend.catalogTransferError().isEmpty(), qPrintable(backend.catalogTransferError()));
        const QString photoBefore = backend.metadata().value("photo").toString();
        const QString titleBefore = backend.metadata().value("title").toString();
        keywordInput->forceActiveFocus();
        for (const char key : std::string("Late"))
            QTest::keyClick(window, key);
        title->forceActiveFocus();
        title->setProperty("cursorPosition", title->property("text").toString().size());
        for (const char key : std::string(" late"))
            QTest::keyClick(window, key);
        QTRY_VERIFY(backend.canRestoreCatalog());
        while (hold->entered.tryAcquire()) {}
        backend.restoreCatalogBackup(QUrl::fromLocalFile(dir.filePath("before-restore.sqlite3")));
        QTRY_VERIFY(hold->entered.available() > 0);
        captionField->forceActiveFocus();
        QTRY_COMPARE(title->property("error").toString(), QString("Not saved: the catalog can't be changed right now."));
        QCOMPARE(title->property("text").toString(), titleBefore + " late");
        hold->release.release();
        QTRY_VERIFY(!backend.catalogTransfer());
        QVERIFY2(backend.catalogTransferError().isEmpty(), qPrintable(backend.catalogTransferError()));
        QTRY_VERIFY(backend.sourceReady());
        QCOMPARE(backend.metadata().value("photo").toString(), photoBefore);
        QTRY_COMPARE(title->property("text").toString(), titleBefore);
        QCOMPARE(title->property("error").toString(), QString());
        QCOMPARE(keywordInput->property("text").toString(), QString());
        title->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Return);
        keywordInput->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Return);
        captionField->forceActiveFocus();
        QTRY_VERIFY(!backend.catalogSaving());
        QCOMPARE(backend.metadata().value("title").toString(), titleBefore);
        QCOMPARE(backend.keywords(), QStringList({"Beach", "Dusk"}));

        // A sidecar that can't be read is a note under the import, and its photo imports without it.
        QImage third(32, 20, QImage::Format_RGB32);
        third.fill(Qt::darkCyan);
        const auto thirdPath = dir.filePath("third.png");
        QVERIFY(third.save(thirdPath));
        QVERIFY(write(dir.filePath("third.xmp"), "<x:xmpmeta><unclosed></x:xmpmeta>"));
        backend.importPhotos({QUrl::fromLocalFile(thirdPath)});
        QTRY_VERIFY(backend.selected() == 2 && backend.sourceReady() && !backend.busy() && !backend.catalogSaving());
        QTRY_COMPARE(sidecarStatus->property("text").toString(), QString("Sidecar unreadable"));
        QTRY_COMPARE(item(window->contentItem(), "operationStatus")->property("text").toString(),
                     QString("Imported without unreadable sidecars (1)."));
        backend.select(0);
        QTRY_VERIFY(backend.selected() == 0 && backend.sourceReady());

        // Writing the sidecar: only on request, beside the original, as "<basename>.xmp".
        const QString sidecarPath = dir.filePath("photo.xmp");
        const auto fileBytes = [](const QString &path) {
            QFile file(path);
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        };
        const auto foreign = [](const QString &title) {
            return QString("<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
                           "<rdf:Description rdf:about=\"\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\">"
                           "<dc:title><rdf:Alt><rdf:li xml:lang=\"x-default\">%1</rdf:li></rdf:Alt></dc:title>"
                           "</rdf:Description></rdf:RDF></x:xmpmeta>").arg(title).toUtf8();
        };
        QVERIFY(!QFileInfo::exists(sidecarPath));
        const QByteArray originalBytes = fileBytes(path);
        auto *writeButton = item(window->contentItem(), "writeSidecar");
        QVERIFY(writeButton && writeButton->isVisible() && writeButton->isEnabled());
        QCOMPARE(accessibleName(writeButton), QString("Write metadata to sidecar"));
        QVERIFY(QMetaObject::invokeMethod(writeButton, "clicked"));
        QTRY_COMPARE(sidecarStatus->property("text").toString(), QString("Written to sidecar photo.xmp"));
        QVERIFY(QFileInfo::exists(sidecarPath));
        QCOMPARE(fileBytes(path), originalBytes);
        // Another app changes it: the next write is a conflict, shown in a banner, and writes nothing.
        QVERIFY(write(sidecarPath, foreign("Theirs").constData()));
        QByteArray changedBytes = fileBytes(sidecarPath);
        QVERIFY(QMetaObject::invokeMethod(writeButton, "clicked"));
        auto *banner = item(window->contentItem(), "sidecarConflict");
        QTRY_VERIFY(banner && banner->isVisible());
        QCOMPARE(item(window->contentItem(), "sidecarConflictText")->property("text").toString(),
                 QString("photo.xmp has changed since Photo Lab last read or wrote it. Nothing was written."));
        QCOMPARE(accessibleName(banner), QString("photo.xmp has changed since Photo Lab last read or wrote it. Nothing was written."));
        QVERIFY(!writeButton->isEnabled());
        QCOMPARE(fileBytes(sidecarPath), changedBytes);
        // Overwriting asks a second time, and Cancel writes nothing.
        auto *overwrite = item(window->contentItem(), "overwriteSidecar");
        auto *confirm = item(window->contentItem(), "confirmOverwriteSidecar");
        QVERIFY(overwrite && confirm && overwrite->isVisible() && !confirm->isVisible());
        QCOMPARE(accessibleName(overwrite), QString("Overwrite sidecar"));
        QVERIFY(QMetaObject::invokeMethod(overwrite, "clicked"));
        QTRY_VERIFY(confirm->isVisible() && confirm->hasActiveFocus());
        QCOMPARE(item(window->contentItem(), "sidecarConflictText")->property("text").toString(),
                 QString("Replace the title, caption, creator, copyright, IPTC fields, keywords, and any capture time "
                         "override in photo.xmp with Photo Lab's? If Creator or Copyright is blank in Photo Lab, "
                         "overwriting clears that field in the sidecar. Removed keywords also leave Lightroom's "
                         "keyword hierarchy. All other sidecar fields are kept."));
        QCOMPARE(accessibleName(confirm), QString("Confirm overwriting the sidecar"));
        QVERIFY(QMetaObject::invokeMethod(item(window->contentItem(), "cancelOverwriteSidecar"), "clicked"));
        QTRY_VERIFY(!confirm->isVisible() && overwrite->isVisible());
        QCOMPARE(fileBytes(sidecarPath), changedBytes);
        // Load from sidecar takes the other app's title into the field.
        QVERIFY(QMetaObject::invokeMethod(item(window->contentItem(), "loadSidecar"), "clicked"));
        QTRY_COMPARE(backend.metadata().value("title").toString(), QString("Theirs"));
        QTRY_COMPARE(title->property("text").toString(), QString("Theirs"));
        // Its keywords too: the sidecar has none, so the photo's are gone.
        QCOMPARE(backend.keywords(), QStringList());
        QTRY_VERIFY(!item(window->contentItem(), "keywordChip-Beach"));
        QTRY_VERIFY(!banner->isVisible());
        QCOMPARE(sidecarStatus->property("text").toString(), QString("Read from sidecar photo.xmp"));
        QCOMPARE(fileBytes(sidecarPath), changedBytes);
        // Another conflict, overwritten after confirming: Photo Lab's title replaces the other app's.
        QCOMPARE(backend.setMetadataField("title", "Mine", backend.metadata().value("photo").toString()), QString());
        QCOMPARE(backend.addKeyword("Beach, Dusk", backend.metadata().value("photo").toString()), QString());
        QVERIFY(write(sidecarPath, foreign("Again").constData()));
        QVERIFY(QMetaObject::invokeMethod(writeButton, "clicked"));
        QTRY_VERIFY(banner->isVisible());
        QVERIFY(QMetaObject::invokeMethod(overwrite, "clicked"));
        QTRY_VERIFY(confirm->isVisible());
        QVERIFY(QMetaObject::invokeMethod(confirm, "clicked"));
        QTRY_COMPARE(sidecarStatus->property("text").toString(), QString("Written to sidecar photo.xmp"));
        QVERIFY(!banner->isVisible());
        QVERIFY(fileBytes(sidecarPath).contains("Mine") && !fileBytes(sidecarPath).contains("Again"));
        QCOMPARE(fileBytes(path), originalBytes);
        // Another language needs its own confirmation, even after confirming an overwrite.
        auto *clearDialog = window->findChild<QObject *>("clearLanguagesDialog");
        QVERIFY(clearDialog);
        const auto translated = foreign("Old title").replace("</rdf:Alt>",
            "<rdf:li xml:lang=\"fr\">Port</rdf:li></rdf:Alt>");
        QVERIFY(write(sidecarPath, translated.constData()));
        QCOMPARE(backend.setMetadataField("title", ""), QString());
        QVERIFY(QMetaObject::invokeMethod(writeButton, "clicked"));
        QTRY_VERIFY(banner->isVisible());
        QVERIFY(!clearDialog->property("visible").toBool());
        QVERIFY(QMetaObject::invokeMethod(overwrite, "clicked"));
        QVERIFY(QMetaObject::invokeMethod(confirm, "clicked"));
        QTRY_VERIFY(clearDialog->property("opened").toBool());
        QCOMPARE(clearDialog->property("languages").toStringList(), QStringList{"title: fr"});
        const auto modified = QFileInfo(sidecarPath).lastModified();
        QVERIFY(QMetaObject::invokeMethod(clearDialog, "reject"));
        QTRY_VERIFY(!clearDialog->property("visible").toBool());
        QCOMPARE(fileBytes(sidecarPath), translated);
        QCOMPARE(QFileInfo(sidecarPath).lastModified(), modified);
        QVERIFY(banner->isVisible());

        // Load and clear normally. Approval applies only once, and the hash is checked again.
        for (int attempt = 0; attempt < 2; ++attempt) {
            QVERIFY(write(sidecarPath, translated.constData()));
            QCOMPARE(backend.loadSidecar(), QString());
            QCOMPARE(backend.setMetadataField("title", ""), QString());
            QVERIFY(QMetaObject::invokeMethod(writeButton, "clicked"));
            QTRY_VERIFY(clearDialog->property("opened").toBool());
            if (attempt == 1)
                QVERIFY(write(sidecarPath, foreign("Changed").constData()));
            QVERIFY(QMetaObject::invokeMethod(clearDialog, "accept"));
            QTRY_VERIFY(!clearDialog->property("visible").toBool() && !backend.sidecarWriting());
            if (attempt == 0) {
                QVERIFY(!fileBytes(sidecarPath).isEmpty());
                QVERIFY(!fileBytes(sidecarPath).contains("dc:title"));
            } else {
                QVERIFY(banner->isVisible());
                QCOMPARE(fileBytes(sidecarPath), foreign("Changed"));
                QCOMPARE(backend.loadSidecar(), QString());
            }
        }
        // A refusal says why under the button: a malformed sidecar is never replaced.
        QVERIFY(write(sidecarPath, "<x:xmpmeta><unclosed></x:xmpmeta>"));
        QVERIFY(QMetaObject::invokeMethod(writeButton, "clicked"));
        QTRY_COMPARE(item(window->contentItem(), "sidecarMessage")->property("text").toString(),
                     QString("Not written: the sidecar isn't valid XMP, so Photo Lab won't replace it."));
        QCOMPARE(fileBytes(sidecarPath), QByteArray("<x:xmpmeta><unclosed></x:xmpmeta>"));
        // XMP Photo Lab can't keep safely, such as a keyword with a language, has its own reason.
        const QByteArray qualified =
            "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
            "<rdf:Description rdf:about=\"\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\"><dc:subject><rdf:Bag>"
            "<rdf:li xml:lang=\"en\">Dog</rdf:li><rdf:li>Cat</rdf:li></rdf:Bag></dc:subject></rdf:Description>"
            "</rdf:RDF></x:xmpmeta>";
        QVERIFY(write(sidecarPath, qualified.constData()));
        QVERIFY(QMetaObject::invokeMethod(writeButton, "clicked"));
        QTRY_COMPARE(item(window->contentItem(), "sidecarMessage")->property("text").toString(),
                     QString("Not written: the sidecar holds content Photo Lab can't keep safely."));
        QCOMPARE(fileBytes(sidecarPath), qualified);
        backend.select(1);
        QTRY_VERIFY(backend.selected() == 1 && backend.sourceReady());
        QTRY_VERIFY(!item(window->contentItem(), "sidecarMessage")->isVisible());
        backend.select(0);
        QTRY_VERIFY(backend.selected() == 0 && backend.sourceReady() && !backend.catalogSaving());

        // Two photos in conflict: an overwrite half confirmed on one never carries over to the other,
        // which shows its own notice and needs both clicks.
        const QString secondSidecar = dir.filePath("second.xmp");
        QVERIFY(write(sidecarPath, foreign("Theirs again").constData()));
        QVERIFY(QMetaObject::invokeMethod(writeButton, "clicked"));
        QTRY_VERIFY(banner->isVisible());
        backend.select(1);
        QTRY_VERIFY(backend.selected() == 1 && backend.sourceReady());
        QVERIFY(write(secondSidecar, foreign("Changed second").constData()));
        QVERIFY(QMetaObject::invokeMethod(writeButton, "clicked"));
        QTRY_VERIFY(banner->isVisible());
        backend.select(0);
        QTRY_VERIFY(backend.selected() == 0 && backend.sourceReady());
        QTRY_VERIFY(banner->isVisible());
        QVERIFY(QMetaObject::invokeMethod(overwrite, "clicked"));
        QTRY_VERIFY(confirm->isVisible());
        backend.select(1);
        QTRY_VERIFY(backend.selected() == 1 && backend.sourceReady());
        QTRY_COMPARE(item(window->contentItem(), "sidecarConflictText")->property("text").toString(),
                     QString("second.xmp has changed since Photo Lab last read or wrote it. Nothing was written."));
        QVERIFY(banner->isVisible() && overwrite->isVisible() && !confirm->isVisible());
        const QByteArray secondBytes = fileBytes(secondSidecar);
        QVERIFY(QMetaObject::invokeMethod(overwrite, "clicked"));
        QTRY_VERIFY(confirm->isVisible());
        QCOMPARE(fileBytes(secondSidecar), secondBytes);
        QVERIFY(QMetaObject::invokeMethod(confirm, "clicked"));
        QTRY_COMPARE(sidecarStatus->property("text").toString(), QString("Written to sidecar second.xmp"));
        QVERIFY(fileBytes(secondSidecar) != secondBytes);
        // Back on the first photo, still in conflict and not confirming; its overwrite takes both clicks too.
        const QByteArray firstBytes = fileBytes(sidecarPath);
        backend.select(0);
        QTRY_VERIFY(backend.selected() == 0 && backend.sourceReady());
        QTRY_VERIFY(banner->isVisible());
        QVERIFY(overwrite->isVisible() && !confirm->isVisible());
        QVERIFY(QMetaObject::invokeMethod(overwrite, "clicked"));
        QTRY_VERIFY(confirm->isVisible());
        QCOMPARE(fileBytes(sidecarPath), firstBytes);
        QVERIFY(QMetaObject::invokeMethod(confirm, "clicked"));
        QTRY_COMPARE(sidecarStatus->property("text").toString(), QString("Written to sidecar photo.xmp"));
        QTRY_VERIFY(!backend.catalogSaving());

        // Its text and keyword chips run left to right.
        QCOMPARE(title->property("effectiveHorizontalAlignment").toInt(), int(Qt::AlignLeft));
        auto *chips = item(window->contentItem(), "keywordChips");
        QVERIFY(chips);
        QCOMPARE(chips->property("effectiveLayoutDirection").toInt(), int(Qt::LeftToRight));
    }

    // Issue #236: the Info tab's keyword tree builds a tree, moves a keyword under another parent, and
    // renames one, with the shown photo's keywords following; all of it is there after a reopen.
    void keywordTreePanelBuildsMovesAndRenamesThroughReopen() {
        QTemporaryDir dir;
        QImage image(32, 20, QImage::Format_RGB32);
        image.fill(Qt::gray);
        const auto photoPath = dir.filePath("photo.png");
        QVERIFY(image.save(photoPath));
        const auto catalogPath = dir.filePath("catalog.sqlite3");
        const auto treePaths = [](const QVariantList &tree) {
            QStringList paths;
            for (const auto &keyword : tree)
                paths.append(keyword.toMap().value("path").toString());
            return paths;
        };
        {
            InfoTabWindow w(dir.path());
            QVERIFY(w.open(catalogPath, {QUrl::fromLocalFile(photoPath)}));
            auto *newPath = w.find("keywordTreeNewPath");
            QVERIFY(newPath && newPath->isVisible() && newPath->isEnabled());
            QCOMPARE(w.accessibleName(newPath), QString("New keyword path"));
            QCOMPARE(w.accessibleName(w.find("keywordTreeCreate")), QString("Add keyword to tree"));
            QCOMPARE(w.accessibleName(w.find("keywordTreeRenameInput")), QString("New name for the selected keyword"));
            QCOMPARE(w.accessibleName(w.find("keywordTreeRename")), QString("Rename the selected keyword"));
            QCOMPARE(w.accessibleName(w.find("keywordTreeMoveTarget")), QString("Move the selected keyword under"));
            QCOMPARE(w.accessibleName(w.find("keywordTreeMove")), QString("Move the selected keyword"));
            // Nothing selected: rename and move are off.
            QVERIFY(!w.find("keywordTreeRenameInput")->isEnabled());
            QVERIFY(!w.find("keywordTreeMove")->isEnabled());

            // A path typed and confirmed with Return adds it with its parents, indented by depth, without
            // triggering single-key shortcuts.
            newPath->forceActiveFocus();
            for (const char key : std::string("Places|Canada|Edmonton"))
                QTest::keyClick(w.window, key);
            QTest::keyClick(w.window, Qt::Key_Return);
            QTRY_COMPARE(treePaths(w.backend.keywordTree()),
                         (QStringList{"Places", "Places|Canada", "Places|Canada|Edmonton"}));
            QCOMPARE(newPath->property("text").toString(), QString());
            QVERIFY(w.window->isVisible());
            QCOMPARE(w.find("adjustmentPanel")->property("showing").toString(), QString("info"));
            QQuickItem *places = nullptr, *canada = nullptr, *edmonton = nullptr;
            QTRY_VERIFY((edmonton = w.find("keywordTreeRow-Places|Canada|Edmonton")) && edmonton->isVisible());
            places = w.find("keywordTreeRow-Places");
            canada = w.find("keywordTreeRow-Places|Canada");
            QVERIFY(places && canada);
            QVERIFY(places->property("leftPadding").toReal() < canada->property("leftPadding").toReal());
            QVERIFY(canada->property("leftPadding").toReal() < edmonton->property("leftPadding").toReal());
            QCOMPARE(w.accessibleName(edmonton), QString("Keyword Edmonton, in Places|Canada"));
            QCOMPARE(w.accessibleName(places), QString("Keyword Places"));

            // The shown photo gets the keyword through the keyword field.
            w.enter("keywordInput", "Places|Canada|Edmonton");
            QTRY_COMPARE(w.backend.keywords(), QStringList({"Places|Canada|Edmonton"}));
            // Another top-level keyword, added with the button.
            newPath->setProperty("text", "Cities");
            QVERIFY(QMetaObject::invokeMethod(w.find("keywordTreeCreate"), "clicked"));
            QTRY_VERIFY(w.find("keywordTreeRow-Cities"));
            QTRY_VERIFY(!w.backend.catalogSaving());

            // Tab moves between rows; Return selects the focused one.
            places = w.find("keywordTreeRow-Places");
            canada = w.find("keywordTreeRow-Places|Canada");
            edmonton = w.find("keywordTreeRow-Places|Canada|Edmonton");
            QVERIFY(places && canada && edmonton);
            places->forceActiveFocus();
            QTest::keyClick(w.window, Qt::Key_Tab);
            QTRY_VERIFY(canada->hasActiveFocus());
            QTest::keyClick(w.window, Qt::Key_Tab);
            QTRY_VERIFY(edmonton->hasActiveFocus());
            QTest::keyClick(w.window, Qt::Key_Return);
            auto *editor = w.find("keywordTreeEditor");
            QTRY_COMPARE(editor->property("selectedPath").toString(), QString("Places|Canada|Edmonton"));
            QCOMPARE(w.find("keywordTreeRenameInput")->property("text").toString(), QString("Edmonton"));

            // Move: under Cities, picked in the list and confirmed with Return.
            auto *target = w.find("keywordTreeMoveTarget");
            QVERIFY(target->isEnabled());
            int index = -1;
            QVERIFY(QMetaObject::invokeMethod(target, "indexOfValue", Q_RETURN_ARG(int, index),
                                              Q_ARG(QVariant, QVariant(QString("Cities")))));
            QVERIFY(index > 0);
            // A keyword can't be offered a place under itself.
            int own = 0;
            QVERIFY(QMetaObject::invokeMethod(target, "indexOfValue", Q_RETURN_ARG(int, own),
                                              Q_ARG(QVariant, QVariant(QString("Places|Canada|Edmonton")))));
            QCOMPARE(own, -1);
            target->setProperty("currentIndex", index);
            target->forceActiveFocus();
            QTest::keyClick(w.window, Qt::Key_Return);
            QTRY_COMPARE(w.backend.keywords(), QStringList({"Cities|Edmonton"}));
            QTRY_VERIFY(w.find("keywordTreeRow-Cities|Edmonton"));
            QTRY_VERIFY(!w.find("keywordTreeRow-Places|Canada|Edmonton"));
            QTRY_VERIFY(w.find("keywordChip-Cities|Edmonton"));
            QCOMPARE(editor->property("selectedPath").toString(), QString("Cities|Edmonton"));
            QCOMPARE(editor->property("error").toString(), QString());

            // Rename: typed in the field and confirmed with Return, without the E shortcut switching tabs.
            auto *rename = w.find("keywordTreeRenameInput");
            rename->forceActiveFocus();
            QVERIFY(QMetaObject::invokeMethod(rename, "selectAll"));
            for (const char key : std::string("YEG"))
                QTest::keyClick(w.window, key);
            QTest::keyClick(w.window, Qt::Key_Return);
            QTRY_COMPARE(w.backend.keywords(), QStringList({"Cities|YEG"}));
            QCOMPARE(w.find("adjustmentPanel")->property("showing").toString(), QString("info"));
            QTRY_VERIFY(w.find("keywordTreeRow-Cities|YEG"));
            QTRY_VERIFY(!w.find("keywordTreeRow-Cities|Edmonton"));
            QTRY_VERIFY(w.find("keywordChip-Cities|YEG"));
            QCOMPARE(editor->property("selectedPath").toString(), QString("Cities|YEG"));
            QCOMPARE(treePaths(w.backend.keywordTree()),
                     (QStringList{"Cities", "Cities|YEG", "Places", "Places|Canada"}));
            QTRY_VERIFY(!w.backend.catalogSaving());
            QVERIFY2(w.backend.catalogSaveError().isEmpty(), qPrintable(w.backend.catalogSaveError()));
        }

        // Reopened: the same tree in the panel, and the photo keeps its moved and renamed keyword.
        InfoTabWindow w(dir.path());
        QVERIFY(w.open(catalogPath));
        QCOMPARE(w.backend.keywords(), QStringList({"Cities|YEG"}));
        QCOMPARE(treePaths(w.backend.keywordTree()), (QStringList{"Cities", "Cities|YEG", "Places", "Places|Canada"}));
        for (const auto &path : {"Cities", "Cities|YEG", "Places", "Places|Canada"})
            QTRY_VERIFY2(w.find(QString("keywordTreeRow-") + path), path);
        QVERIFY(!w.find("keywordTreeRow-Places|Canada|Edmonton"));
        QVERIFY(!w.find("keywordTreeRow-Cities|Edmonton"));
        QTRY_VERIFY(w.find("keywordChip-Cities|YEG"));
    }

    // Issue #236: a keyword set made in the panel adds its keywords to the shown photo in one click, and a
    // change the catalog refuses says why in the panel.
    void keywordSetsApplyInOneClickAndRefusalsAreShown() {
        QTemporaryDir dir;
        QImage image(32, 20, QImage::Format_RGB32);
        image.fill(Qt::gray);
        const auto photoPath = dir.filePath("photo.png");
        QVERIFY(image.save(photoPath));
        InfoTabWindow w(dir.path());
        QVERIFY(w.open(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(photoPath)}));
        auto *editor = w.find("keywordTreeEditor");
        auto *error = w.find("keywordTreeError");
        QVERIFY(editor && error && !error->isVisible());
        QCOMPARE(w.accessibleName(w.find("keywordSetName")), QString("New keyword set name"));
        QCOMPARE(w.accessibleName(w.find("keywordSetKeywords")), QString("Keywords of the new keyword set"));
        QCOMPARE(w.accessibleName(w.find("keywordSetCreate")), QString("Create keyword set"));

        // A set without keywords is refused and says why.
        w.enter("keywordSetName", "Trip");
        QTRY_VERIFY(error->isVisible());
        QCOMPARE(error->property("text").toString(),
                 QString("Not saved: a keyword set needs a name and at least one keyword of at most 256 characters, on one line."));
        QVERIFY(w.backend.keywordSets().isEmpty());

        // Its keywords, then Return: the set is made, and the photo isn't changed yet.
        w.enter("keywordSetKeywords", "Places|Canada, Beach");
        QQuickItem *apply = nullptr;
        QTRY_VERIFY((apply = w.find("keywordSetApply-Trip")) && apply->isVisible());
        QCOMPARE(w.accessibleName(apply), QString("Add keyword set Trip"));
        QCOMPARE(w.backend.keywordSets().size(), 1);
        QCOMPARE(w.find("keywordSetName")->property("text").toString(), QString());
        QVERIFY(!error->isVisible());
        QCOMPARE(w.backend.keywords(), QStringList());
        QTRY_VERIFY(w.find("keywordTreeRow-Places|Canada"));
        // One click adds them all.
        QVERIFY(QMetaObject::invokeMethod(apply, "clicked"));
        QTRY_COMPARE(w.backend.keywords(), QStringList({"Beach", "Places|Canada"}));
        QTRY_VERIFY(w.find("keywordChip-Beach") && w.find("keywordChip-Places|Canada"));

        // A rename onto a sibling's name is refused, says so, and changes nothing.
        w.enter("keywordTreeNewPath", "Places|Alberta");
        QTRY_VERIFY(w.find("keywordTreeRow-Places|Alberta"));
        QCOMPARE(editor->property("selectedPath").toString(), QString("Places|Alberta"));
        w.enter("keywordTreeRenameInput", "canada");
        QTRY_VERIFY(error->isVisible());
        QCOMPARE(error->property("text").toString(), QString("Not renamed: a keyword with that name is already there."));
        QVERIFY(w.find("keywordTreeRow-Places|Alberta"));
        QCOMPARE(w.backend.keywords(), QStringList({"Beach", "Places|Canada"}));
        // A name holding "|" is refused too.
        w.enter("keywordTreeRenameInput", "Al|berta");
        QTRY_COMPARE(error->property("text").toString(),
                     QString("Not renamed: a name can't be blank, contain \"|\", or be longer than 256 characters."));
        QVERIFY(w.find("keywordTreeRow-Places|Alberta"));
        // A later change that works clears the message.
        w.enter("keywordTreeRenameInput", "Alberta West");
        QTRY_VERIFY(w.find("keywordTreeRow-Places|Alberta West"));
        QTRY_VERIFY(!error->isVisible());
        QTRY_VERIFY(!w.backend.catalogSaving());
        QVERIFY2(w.backend.catalogSaveError().isEmpty(), qPrintable(w.backend.catalogSaveError()));
    }

    void libraryReview_data() {
        QTest::addColumn<QString>("feature");
        QTest::newRow("culling") << QString("culling");
        QTest::newRow("compare") << QString("compare");
        QTest::newRow("survey") << QString("survey");
        QTest::newRow("paste") << QString("paste");
        QTest::newRow("presets") << QString("presets");
    }

    void libraryReview() {
        QFETCH(QString, feature);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        // Edit presets are per user: keep them in the test's folder.
        const QByteArray previousConfig = qgetenv("XDG_CONFIG_HOME");
        const bool hadPreviousConfig = qEnvironmentVariableIsSet("XDG_CONFIG_HOME");
        const auto restoreConfig = qScopeGuard([&] {
            hadPreviousConfig ? qputenv("XDG_CONFIG_HOME", previousConfig) : qunsetenv("XDG_CONFIG_HOME");
        });
        qputenv("XDG_CONFIG_HOME", dir.filePath("config").toUtf8());
        Theme theme(dir.path());
        Backend backend;
        QQmlApplicationEngine engine;
        engine.addImageProvider("photos", new PhotoProvider(backend));
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        QList<QUrl> photos;
        const QList<QSize> sizes{QSize(180, 120), QSize(120, 160), QSize(160, 100)};
        const QList<QColor> colors{Qt::red, Qt::blue, Qt::green};
        for (int index = 0; index < sizes.size(); ++index) {
            QImage image(sizes[index], QImage::Format_RGB32);
            image.fill(colors[index]);
            const QString path = dir.filePath(QString("photo-%1.png").arg(index));
            QVERIFY(image.save(path));
            photos.append(QUrl::fromLocalFile(path));
        }
        backend.openCatalog(dir.filePath("catalog.sqlite3"), photos);
        QTRY_VERIFY(!backend.busy() && backend.sourceReady());
        QTRY_COMPARE(backend.photoModel()->rowCount(), photos.size());
        auto *status = item(window->contentItem(), "operationStatus");
        QVERIFY(status);
        if (feature == "paste") {
            // Issue #15: copy the open photo's settings with the keyboard.
            QVERIFY(!item(window->contentItem(), "pasteToMarked")->isVisible());
            backend.adjust(Adjustments::Exposure, 50);
            backend.adjust(Adjustments::Grain, 20);
            backend.finishAdjustment();
            QTest::keyClick(window, Qt::Key_C, Qt::ControlModifier | Qt::ShiftModifier);
            QTRY_VERIFY(backend.hasCopiedSettings());
            QTRY_COMPARE(status->property("text").toString(), QString("Settings copied."));
            // The panel's buttons: Paste waits for a copy; both fit the panel.
            auto *copyButton = item(window->contentItem(), "copySettings");
            auto *pasteButton = item(window->contentItem(), "pasteSettings");
            QVERIFY(copyButton && pasteButton);
            QTRY_VERIFY(copyButton->isVisible() && pasteButton->isEnabled());
            QVERIFY(QMetaObject::invokeMethod(pasteButton, "clicked"));
            auto *confirmCurrent = item(window->contentItem(), "confirmPaste");
            QVERIFY(confirmCurrent);
            QTRY_VERIFY(confirmCurrent->isVisible());
            QTest::keyClick(window, Qt::Key_Escape);
            QTRY_VERIFY(!confirmCurrent->isVisible());
        }
        CatalogTestPicker picker;
        if (feature == "presets") {
            // Issue #15: save the open photo's settings as a preset from the panel.
            backend.setPicker(&picker);
            backend.adjust(Adjustments::Exposure, 45);
            backend.finishAdjustment();
            backend.adjust(Adjustments::Grain, 30);
            backend.finishAdjustment();
            auto *showPresets = item(window->contentItem(), "showEditPresets");
            QVERIFY(showPresets);
            QTRY_VERIFY(showPresets->isEnabled());
            QVERIFY(QMetaObject::invokeMethod(showPresets, "clicked"));
            auto *name = item(window->contentItem(), "editPresetName");
            auto *save = item(window->contentItem(), "saveEditPreset");
            auto *presetStatus = item(window->contentItem(), "editPresetStatus");
            auto *effects = item(window->contentItem(), "presetGroup_effects");
            QVERIFY(name && save && presetStatus && effects);
            QTRY_VERIFY(name->isVisible());
            // A preset can't hold a camera profile (issue #144).
            QVERIFY(!item(window->contentItem(), "presetGroup_cameraProfile"));
            QVERIFY(!save->isEnabled());
            name->setProperty("text", "Bright");
            // Leave out effects: the preset brightens without grain.
            QVERIFY(QMetaObject::invokeMethod(effects, "toggle"));
            QVERIFY(QMetaObject::invokeMethod(effects, "toggled"));
            QTRY_VERIFY(save->isEnabled());
            QVERIFY(QMetaObject::invokeMethod(save, "clicked"));
            QTRY_COMPARE(presetStatus->property("text").toString(), QString("Preset saved."));
            QCOMPARE(backend.editPresets().size(), 1);
            QVERIFY(!backend.editPresets()[0].toMap()["groups"].toStringList().contains("effects"));
            // Export and Import ask the picker.
            auto *exportPreset = item(window->contentItem(), "exportEditPreset_0");
            auto *importPreset = item(window->contentItem(), "importEditPreset");
            QVERIFY(exportPreset && importPreset);
            QVERIFY(QMetaObject::invokeMethod(exportPreset, "clicked"));
            QCOMPARE(picker.presetExportRequests, 1);
            emit picker.editPresetDestinationSelected(QUrl::fromLocalFile(dir.filePath("bright.json")));
            QTRY_COMPARE(presetStatus->property("text").toString(), QString("Preset exported: Bright"));
            QVERIFY(QMetaObject::invokeMethod(importPreset, "clicked"));
            QCOMPARE(picker.presetImportRequests, 1);
            emit picker.editPresetSourceSelected(QUrl::fromLocalFile(dir.filePath("bright.json")));
            QTRY_COMPARE(presetStatus->property("text").toString(),
                         QString("A preset named Bright already exists. Delete it to import this one."));
            // Delete, then import it back.
            auto *deletePreset = item(window->contentItem(), "deleteEditPreset_0");
            QVERIFY(deletePreset);
            QVERIFY(QMetaObject::invokeMethod(deletePreset, "clicked"));
            QTRY_COMPARE(presetStatus->property("text").toString(), QString("Preset deleted."));
            QVERIFY(backend.editPresets().isEmpty());
            emit picker.editPresetSourceSelected(QUrl::fromLocalFile(dir.filePath("bright.json")));
            QTRY_COMPARE(presetStatus->property("text").toString(), QString("Preset imported: Bright"));
            QCOMPARE(backend.editPresets().size(), 1);
            QTest::keyClick(window, Qt::Key_Escape);
            QTRY_VERIFY(!name->isVisible());
        }
        auto *libraryToggle = item(window->contentItem(), "libraryModule");
        auto *grid = item(window->contentItem(), "libraryGrid");
        QVERIFY(libraryToggle && grid);
        QVERIFY(QMetaObject::invokeMethod(libraryToggle, "clicked"));
        QTRY_VERIFY(grid->isVisible() && grid->hasActiveFocus());
        QTRY_COMPARE(grid->property("currentIndex").toInt(), 0);

        if (feature == "presets") {
            auto *presetsToMarked = item(window->contentItem(), "presetsToMarked");
            QVERIFY(presetsToMarked);
            QTRY_VERIFY(presetsToMarked->isVisible() && !presetsToMarked->isEnabled());
            for (const int index : {1, 2}) {
                grid->setProperty("currentIndex", index);
                QTRY_COMPARE(grid->property("currentItem").value<QObject *>()->property("photoKey").toString(),
                             photoKey(backend.photoModel(), photos[index].toLocalFile()));
                QTest::keyClick(window, Qt::Key_Space);
            }
            QTRY_COMPARE(presetsToMarked->property("text").toString(), QString("Apply preset (2)…"));
            QVERIFY(QMetaObject::invokeMethod(presetsToMarked, "clicked"));
            auto *apply = item(window->contentItem(), "applyEditPreset_0");
            auto *name = item(window->contentItem(), "editPresetName");
            QVERIFY(apply && name);
            QTRY_VERIFY(apply->isVisible());
            // Nothing is open to save from in the library.
            QVERIFY(!name->isVisible());
            QVERIFY(QMetaObject::invokeMethod(apply, "clicked"));
            QTRY_VERIFY(!apply->isVisible());
            QTRY_COMPARE(status->property("text").toString(), QString("Preset applied to photos (2)."));
            QCOMPARE(backend.pastedCount(), 2);
            backend.select(2);
            QTRY_VERIFY(backend.sourceReady());
            QCOMPARE(backend.values().at(Adjustments::Exposure).toInt(), 45);
            QCOMPARE(backend.values().at(Adjustments::Grain).toInt(), 0);
            auto *undoPaste = item(window->contentItem(), "undoLibraryPaste");
            QVERIFY(undoPaste);
            QTRY_VERIFY(undoPaste->isVisible());
            QVERIFY(QMetaObject::invokeMethod(undoPaste, "clicked"));
            QTRY_COMPARE(status->property("text").toString(), QString("Paste undone (2)."));
            QCOMPARE(backend.values().at(Adjustments::Exposure).toInt(), 0);
            QTRY_VERIFY(!backend.catalogSaving());
            return;
        }

        if (feature == "paste") {
            auto *pasteToMarked = item(window->contentItem(), "pasteToMarked");
            QVERIFY(pasteToMarked);
            QTRY_VERIFY(pasteToMarked->isVisible() && !pasteToMarked->isEnabled());
            for (const int index : {1, 2}) {
                grid->setProperty("currentIndex", index);
                QTRY_COMPARE(grid->property("currentItem").value<QObject *>()->property("photoKey").toString(),
                             photoKey(backend.photoModel(), photos[index].toLocalFile()));
                QTest::keyClick(window, Qt::Key_Space);
            }
            QTRY_COMPARE(pasteToMarked->property("text").toString(), QString("Paste settings (2)"));
            QVERIFY(pasteToMarked->isEnabled());
            QVERIFY(QMetaObject::invokeMethod(pasteToMarked, "clicked"));
            auto *confirm = item(window->contentItem(), "confirmPaste");
            auto *tone = item(window->contentItem(), "pasteGroup_tone");
            auto *effects = item(window->contentItem(), "pasteGroup_effects");
            auto *crop = item(window->contentItem(), "pasteGroup_crop");
            auto *cameraProfile = item(window->contentItem(), "pasteGroup_cameraProfile");
            QVERIFY(confirm && tone && effects && crop && cameraProfile);
            QTRY_VERIFY(confirm->isVisible());
            // Everything but rotation, crop, and the camera profile starts chosen; leave out effects.
            QVERIFY(tone->property("checked").toBool() && effects->property("checked").toBool());
            QVERIFY(!crop->property("checked").toBool());
            QVERIFY(!cameraProfile->property("checked").toBool());
            QVERIFY(QMetaObject::invokeMethod(effects, "toggle"));
            QVERIFY(QMetaObject::invokeMethod(effects, "toggled"));
            QTRY_VERIFY(!effects->property("checked").toBool());
            QVERIFY(QMetaObject::invokeMethod(confirm, "clicked"));
            QTRY_VERIFY(!confirm->isVisible());
            QTRY_COMPARE(status->property("text").toString(), QString("Settings pasted to photos (2)."));
            QCOMPARE(backend.pastedCount(), 2);
            auto *undoPaste = item(window->contentItem(), "undoLibraryPaste");
            QVERIFY(undoPaste);
            QTRY_VERIFY(undoPaste->isVisible());
            // The keyboard opens the same dialog, with the choice kept for the session.
            QTest::keyClick(window, Qt::Key_V, Qt::ControlModifier | Qt::ShiftModifier);
            QTRY_VERIFY(confirm->isVisible());
            QVERIFY(!effects->property("checked").toBool());
            QTest::keyClick(window, Qt::Key_Escape);
            QTRY_VERIFY(!confirm->isVisible());
            QVERIFY(grid->isVisible());
            backend.select(1);
            QTRY_VERIFY(backend.sourceReady());
            QCOMPARE(backend.values().at(Adjustments::Exposure).toInt(), 50);
            QCOMPARE(backend.values().at(Adjustments::Grain).toInt(), 0);
            QVERIFY(QMetaObject::invokeMethod(undoPaste, "clicked"));
            QTRY_COMPARE(status->property("text").toString(), QString("Paste undone (2)."));
            QCOMPARE(backend.values().at(Adjustments::Exposure).toInt(), 0);
            QTRY_VERIFY(!undoPaste->isVisible());
            QTRY_VERIFY(!backend.catalogSaving());
            return;
        }

        if (feature == "culling") {
            QTest::keyClick(window, Qt::Key_5);
            QTest::keyClick(window, Qt::Key_X);
            QCOMPARE(backend.photoCulling(0).value("rating").toInt(), 5);
            QCOMPARE(backend.photoCulling(0).value("flag").toInt(), -1);
            QCOMPARE(backend.photoCulling(1).value("rating").toInt(), 0);
            backend.setPhotoCulling(0, 5, -1, 5);
            auto *tile = qobject_cast<QQuickItem *>(grid->property("currentItem").value<QObject *>());
            QVERIFY(tile);
            auto *label = item(tile, "libraryTileCulling");
            QVERIFY(label);
            QTRY_VERIFY(label->property("text").toString().startsWith("Rejected"));
            QVERIFY(label->property("text").toString().contains("Purple"));
            QTRY_VERIFY(label->width() > 0 &&
                        tile->boundingRect().contains(label->mapRectToItem(tile, label->boundingRect())));
            QTRY_VERIFY(!backend.catalogSaving());
            return;
        }

        const int count = feature == "compare" ? 2 : 3;
        auto *openSurvey = item(window->contentItem(), "openPhotoSurvey");
        QVERIFY(openSurvey);
        for (int index = 0; index < count; ++index) {
            grid->setProperty("currentIndex", index);
            const auto currentPath = [grid] {
                const auto *tile = grid->property("currentItem").value<QObject *>();
                return tile ? tile->property("photoKey").toString() : QString{};
            };
            QTRY_COMPARE(currentPath(), photoKey(backend.photoModel(), photos[index].toLocalFile()));
            QTest::keyClick(window, Qt::Key_Space);
            QTRY_COMPARE(openSurvey->property("text").toString(), QString("Survey (%1)").arg(index + 1));
        }
        if (feature == "compare") {
            auto *openCompare = item(window->contentItem(), "openPhotoCompare");
            QVERIFY(openCompare);
            QTRY_VERIFY(openCompare->isEnabled());
            QVERIFY(QMetaObject::invokeMethod(openCompare, "clicked"));
            QTRY_VERIFY(!backend.compareLoading() && backend.comparePreviewAvailable(0) &&
                        backend.comparePreviewAvailable(1));
            QCOMPARE(backend.comparePreview(0).pixelColor(0, 0), QColor(Qt::red));
            QCOMPARE(backend.comparePreview(1).pixelColor(0, 0), QColor(Qt::blue));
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
        } else {
            QVERIFY(openSurvey->isEnabled());
            QVERIFY(QMetaObject::invokeMethod(openSurvey, "clicked"));
            auto *survey = item(window->contentItem(), "photoSurvey");
            QVERIFY(survey);
            QTRY_COMPARE(survey->property("count").toInt(), 3);
            auto *removeSurveyPhoto = item(survey, "removeSurveyPhoto");
            QVERIFY(removeSurveyPhoto);
            QVERIFY(QMetaObject::invokeMethod(removeSurveyPhoto, "clicked"));
            QTRY_COMPARE(survey->property("count").toInt(), 2);
            QCOMPARE(backend.photoModel()->rowCount(), photos.size());
            for (const auto &photo : photos)
                QVERIFY(QFileInfo::exists(photo.toLocalFile()));
            QTest::keyClick(window, Qt::Key_Escape);
            QTRY_VERIFY(grid->isVisible() && grid->hasActiveFocus());
        }
    }

    // Issue #17: the crop box resizes from its corners and edges, moves from inside, locks an aspect
    // through every gesture, swaps it with X, cycles guides with O, and reopens with the stored aspect
    // after undo and redo.
    void cropToolResizesMovesAndLocksTheAspect() {
        QTemporaryDir dir;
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
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        window->resize(1400, 900);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        QImage photo(300, 200, QImage::Format_RGB32);
        photo.fill(Qt::gray);
        const auto path = dir.filePath("photo.png");
        QVERIFY(photo.save(path));
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(path)});
        QTRY_VERIFY(backend.sourceReady() && !backend.catalogSaving());

        QTest::keyClick(window, Qt::Key_C);
        auto *crop = item(window->contentItem(), "cropOverlay");
        QVERIFY(crop);
        QTRY_VERIFY(crop->isVisible() && crop->width() > 200);
        const auto box = [&] { return crop->property("selection").toRectF(); };
        const auto at = [&](qreal x, qreal y) {
            return crop->mapToScene(QPointF(x * crop->width(), y * crop->height())).toPoint();
        };
        const auto laidOut = [&] { return cropLaidOut(window->contentItem()); };
        const auto dragFrom = [&](QPointF from, QPointF to) {
            QTRY_VERIFY(laidOut());
            QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, at(from.x(), from.y()));
            for (int step = 1; step <= 4; ++step) {
                const QPointF p = from + (to - from) * step / 4.0;
                QTest::mouseMove(window, at(p.x(), p.y()));
            }
            QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, at(to.x(), to.y()));
        };
        const auto near = [](QRectF a, QRectF b) {
            const qreal e = 0.02;
            return qAbs(a.x() - b.x()) < e && qAbs(a.y() - b.y()) < e && qAbs(a.width() - b.width()) < e &&
                   qAbs(a.height() - b.height()) < e;
        };
        const auto describe = [](QRectF r) {
            return QString("%1,%2 %3x%4").arg(r.x()).arg(r.y()).arg(r.width()).arg(r.height());
        };

        // Crop usually opens on the whole photo: its handles work there too.
        dragFrom({0.995, 0.5}, {0.7, 0.5});
        QVERIFY2(near(box(), {0, 0, 0.7, 1}), qPrintable(describe(box())));
        auto *clear = item(window->contentItem(), "cropClear");
        QVERIFY(clear);
        QVERIFY(QMetaObject::invokeMethod(clear, "clicked"));
        dragFrom({0.99, 0.99}, {0.7, 0.7});
        QVERIFY2(near(box(), {0, 0, 0.7, 0.7}), qPrintable(describe(box())));
        QVERIFY(QMetaObject::invokeMethod(clear, "clicked"));
        QCOMPARE(box(), QRectF(0, 0, 1, 1));

        // The whole photo has nothing to move: a drag inside it, away from the handles, draws a box.
        dragFrom({0.2, 0.2}, {0.6, 0.7});
        QVERIFY2(near(box(), {0.2, 0.2, 0.4, 0.5}), qPrintable(describe(box())));
        // The bottom-right corner resizes; the top-left stays.
        dragFrom({0.6, 0.7}, {0.8, 0.9});
        QVERIFY2(near(box(), {0.2, 0.2, 0.6, 0.7}), qPrintable(describe(box())));
        // The left edge moves only the left.
        dragFrom({0.2, 0.5}, {0.1, 0.5});
        QVERIFY2(near(box(), {0.1, 0.2, 0.7, 0.7}), qPrintable(describe(box())));
        // Inside moves it, kept inside the photo.
        dragFrom({0.4, 0.5}, {0.9, 0.3});
        QVERIFY2(near(box(), {0.3, 0, 0.7, 0.7}), qPrintable(describe(box())));
        dragFrom({0.5, 0.5}, {0.9, 0.9});
        QVERIFY2(near(box(), {0.3, 0.3, 0.7, 0.7}), qPrintable(describe(box())));

        // 1:1, in the box's own orientation, fits the largest square inside it, centered.
        auto *aspect = item(window->contentItem(), "cropAspect");
        QVERIFY(aspect);
        const auto squareInPixels = [&] {
            const QRectF r = box();
            return qAbs(r.width() * crop->width() - r.height() * crop->height()) < 2;
        };
        QVERIFY(QMetaObject::invokeMethod(aspect, "activated", Q_ARG(int, 2)));
        QCOMPARE(aspect->property("currentIndex").toInt(), 2);
        QVERIFY2(squareInPixels(), qPrintable(describe(box())));
        // A locked box stays square through a corner, an edge, and a new box.
        // Press just inside each handle: the photo's own edge is outside the overlay.
        QRectF before = box();
        dragFrom({box().right() - 0.01, box().bottom() - 0.01}, {0.7, 0.6});
        QVERIFY2(box() != before && squareInPixels(), qPrintable(describe(box())));
        before = box();
        dragFrom({box().left() + 0.005, box().center().y()}, {box().left() - 0.1, box().center().y()});
        QVERIFY2(box() != before && squareInPixels(), qPrintable(describe(box())));
        QTest::keyClick(window, Qt::Key_X);  // A square has no orientation to swap.
        QVERIFY2(squareInPixels(), qPrintable(describe(box())));

        // 16:9 is landscape for a landscape box; X swaps it to 9:16.
        QVERIFY(QMetaObject::invokeMethod(aspect, "activated", Q_ARG(int, 6)));
        QCOMPARE(crop->property("aspectWidth").toInt(), 16);
        QCOMPARE(crop->property("aspectHeight").toInt(), 9);
        const auto ratioInPixels = [&] {
            const QRectF r = box();
            return r.width() * crop->width() / (r.height() * crop->height());
        };
        QVERIFY2(qAbs(ratioInPixels() - 16.0 / 9) < 0.03, qPrintable(describe(box())));
        QTest::keyClick(window, Qt::Key_X);
        QCOMPARE(crop->property("aspectWidth").toInt(), 9);
        QCOMPARE(crop->property("aspectHeight").toInt(), 16);
        QVERIFY2(qAbs(ratioInPixels() - 9.0 / 16) < 0.03, qPrintable(describe(box())));
        dragFrom({0.05, 0.05}, {0.5, 0.95});
        QVERIFY2(qAbs(ratioInPixels() - 9.0 / 16) < 0.03, qPrintable(describe(box())));

        // O cycles the guides and comes back round.
        auto *guide = item(window->contentItem(), "cropGuide");
        QVERIFY(guide);
        QCOMPARE(guide->property("text").toString(), QString("Guide: thirds"));
        QTest::keyClick(window, Qt::Key_O);
        QCOMPARE(guide->property("text").toString(), QString("Guide: grid"));
        for (int i = 0; i < 3; ++i)
            QTest::keyClick(window, Qt::Key_O);
        QCOMPARE(guide->property("text").toString(), QString("Guide: thirds"));

        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(!crop->isVisible());
        QCOMPARE(backend.cropAspect(), QSize(9, 16));
        const QSize kept = backend.dimensions();
        QVERIFY2(qAbs(kept.width() * 16 - kept.height() * 9) <= 16, qPrintable(QString("%1x%2").arg(kept.width()).arg(kept.height())));

        // A second crop, free; undo brings back 9:16, and the tool reopens with it.
        QTest::keyClick(window, Qt::Key_C);
        QTRY_VERIFY(crop->isVisible());
        QCOMPARE(aspect->property("currentIndex").toInt(), 6);
        QCOMPARE(crop->property("aspectWidth").toInt(), 9);
        QVERIFY(QMetaObject::invokeMethod(aspect, "activated", Q_ARG(int, 0)));
        dragFrom({0.1, 0.1}, {0.9, 0.4});
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(!crop->isVisible());
        QVERIFY(backend.cropAspect().isEmpty());
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(backend.cropAspect(), QSize(9, 16));
        QTest::keyClick(window, Qt::Key_C);
        QTRY_VERIFY(crop->isVisible());
        QCOMPARE(aspect->property("currentIndex").toInt(), 6);
        QCOMPARE(crop->property("aspectWidth").toInt(), 9);
        QCOMPARE(crop->property("aspectHeight").toInt(), 16);
        QTest::keyClick(window, Qt::Key_Escape);
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
        QVERIFY(backend.cropAspect().isEmpty());
        QTest::keyClick(window, Qt::Key_C);
        QTRY_VERIFY(crop->isVisible());
        QCOMPARE(aspect->property("currentIndex").toInt(), 0);
        QCOMPARE(crop->property("aspectWidth").toInt(), 0);

        // Original names the photo's own aspect; a custom one reopens as Custom with its terms. (7:5
        // would reopen as 5:7 turned landscape.)
        QVERIFY(QMetaObject::invokeMethod(aspect, "activated", Q_ARG(int, 1)));
        QCOMPARE(crop->property("aspectWidth").toInt(), 3);
        QCOMPARE(crop->property("aspectHeight").toInt(), 2);
        auto *customWidth = item(window->contentItem(), "cropCustomWidth");
        auto *customHeight = item(window->contentItem(), "cropCustomHeight");
        QVERIFY(customWidth && customHeight && !customWidth->isVisible());
        customWidth->setProperty("value", 7);
        customHeight->setProperty("value", 4);
        QVERIFY(QMetaObject::invokeMethod(aspect, "activated", Q_ARG(int, 7)));
        QVERIFY(customWidth->isVisible());
        QCOMPARE(crop->property("aspectWidth").toInt(), 7);
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(!crop->isVisible());
        QCOMPARE(backend.cropAspect(), QSize(7, 4));
        customWidth->setProperty("value", 1);
        QTest::keyClick(window, Qt::Key_C);
        QTRY_VERIFY(crop->isVisible());
        QCOMPARE(aspect->property("currentIndex").toInt(), 7);
        QCOMPARE(customWidth->property("value").toInt(), 7);
        QCOMPARE(customHeight->property("value").toInt(), 4);

        // Trying ratios in turn keeps the box's size rather than shrinking it each time.
        const auto areaInPixels = [&] { return box().width() * crop->width() * box().height() * crop->height(); };
        QVERIFY(QMetaObject::invokeMethod(aspect, "activated", Q_ARG(int, 6)));
        // Hiding the Custom fields rewraps the crop controls and resizes the photo: measure settled.
        QTest::qWait(250);
        const qreal wideArea = areaInPixels();
        for (const int choice : {2, 6, 2, 6})
            QVERIFY(QMetaObject::invokeMethod(aspect, "activated", Q_ARG(int, choice)));
        QTest::qWait(250);
        QVERIFY2(qAbs(areaInPixels() / wideArea - 1) < 0.02, qPrintable(describe(box())));
        // Original turned is no longer the photo's aspect: it becomes Custom with the turned terms.
        QVERIFY(QMetaObject::invokeMethod(aspect, "activated", Q_ARG(int, 1)));
        QTest::keyClick(window, Qt::Key_X);
        QCOMPARE(aspect->property("currentIndex").toInt(), 7);
        QCOMPARE(customWidth->property("value").toInt(), 2);
        QCOMPARE(customHeight->property("value").toInt(), 3);
        QCOMPARE(crop->property("aspectWidth").toInt(), 2);
        // A Custom term typed and applied with Enter at once is the one applied.
        customWidth->forceActiveFocus();
        QTRY_VERIFY(window->activeFocusItem() && customWidth->isAncestorOf(window->activeFocusItem()));
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        QTest::keyClick(window, Qt::Key_1);
        QTest::keyClick(window, Qt::Key_6);
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(!crop->isVisible());
        QCOMPARE(backend.cropAspect(), QSize(16, 3));
        QTest::keyClick(window, Qt::Key_C);
        QTRY_VERIFY(crop->isVisible());

        // Clear crop frees the box and covers the photo.
        QVERIFY(QMetaObject::invokeMethod(clear, "clicked"));
        QCOMPARE(aspect->property("currentIndex").toInt(), 0);
        QCOMPARE(box(), QRectF(0, 0, 1, 1));
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!crop->isVisible());
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join("\n")));
        QTRY_VERIFY(!backend.catalogSaving());
    }

    // Issue #17 slice 2: crop tries straighten, Level, and flips on its preview, keeps the box inside
    // the straightened photo, and stores them only on Apply, as one step that undo takes back.
    void cropToolStraightensLevelsAndFlips() {
        QTemporaryDir dir;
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
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        window->resize(1400, 900);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        QImage photo(300, 200, QImage::Format_RGB32);
        photo.fill(Qt::gray);
        const auto path = dir.filePath("photo.png");
        QVERIFY(photo.save(path));
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(path)});
        QTRY_VERIFY(backend.sourceReady() && !backend.catalogSaving());

        auto *view = window->findChild<QObject *>("photoView");
        auto *crop = item(window->contentItem(), "cropOverlay");
        auto *slider = item(window->contentItem(), "straightenSlider");
        auto *level = item(window->contentItem(), "levelTool");
        auto *flip = item(window->contentItem(), "flipHorizontal");
        QVERIFY(view && crop && slider && level && flip);
        const auto box = [&] { return crop->property("selection").toRectF(); };
        const auto pending = [&] { return view->property("straighten").toInt(); };
        const auto laidOut = [&] { return cropLaidOut(window->contentItem()); };
        const auto at = [&](qreal x, qreal y) {
            return crop->mapToScene(QPointF(x * crop->width(), y * crop->height())).toPoint();
        };
        const int steps = backend.historyStep();

        QTest::keyClick(window, Qt::Key_C);
        QTRY_VERIFY(crop->isVisible() && crop->width() > 200 && laidOut());
        // The slider tries an angle: the preview turns, the box shrinks inside, nothing is stored.
        const int before = backend.cropRevision();
        slider->forceActiveFocus();
        for (int i = 0; i < 5; ++i)
            QTest::keyClick(window, Qt::Key_Right);
        QCOMPARE(pending(), 5);
        QVERIFY(backend.cropRevision() > before);
        QVERIFY(box().width() < 1 && backend.cropFits(box(), {{"straighten", 5}}));
        QCOMPARE(backend.straighten(), 0);
        auto *value = item(window->contentItem(), "straightenValue");
        QVERIFY(value);
        QCOMPARE(value->property("text").toString(), QString("0.5°"));
        // Trying angles back to 0 regrows the box from the one drawn: it doesn't shrink step by step.
        for (int i = 0; i < 5; ++i)
            QTest::keyClick(window, Qt::Key_Left);
        QCOMPARE(pending(), 0);
        QCOMPARE(box(), QRectF(0, 0, 1, 1));
        // Trying ratios in turn while straightened doesn't shrink the box step by step either.
        view->setProperty("straighten", 30);
        QVERIFY(QMetaObject::invokeMethod(view, "showGeometry"));
        // (16:9 to 1:1 meets the photo's edge, as at no angle; after that the cycle repeats exactly.)
        for (const int ratio : {6, 2, 6})
            QVERIFY(QMetaObject::invokeMethod(view, "chooseAspect", Q_ARG(QVariant, ratio)));
        const QRectF wide = box();
        for (const int ratio : {2, 6, 2, 6})
            QVERIFY(QMetaObject::invokeMethod(view, "chooseAspect", Q_ARG(QVariant, ratio)));
        QVERIFY2(qAbs(box().width() * box().height() - wide.width() * wide.height()) < 0.01,
                 qPrintable(QString("%1 -> %2").arg(wide.width() * wide.height()).arg(box().width() * box().height())));
        QVERIFY(backend.cropFits(box(), {{"straighten", 30}}));
        // Clearing the crop while straightened regrows it to the whole photo at no angle.
        QVERIFY(QMetaObject::invokeMethod(view, "clearCrop"));
        QVERIFY(box().width() < 1);
        QVERIFY(QMetaObject::invokeMethod(view, "setStraighten", Q_ARG(QVariant, 0)));
        QCOMPARE(box(), QRectF(0, 0, 1, 1));

        // A drag past the straightened photo's edge stops at it.
        view->setProperty("straighten", 50);
        QVERIFY(QMetaObject::invokeMethod(view, "showGeometry"));
        const QRectF shrunk = box();
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, at(shrunk.right() - 0.005, shrunk.center().y()));
        QTest::mouseMove(window, at(0.999, shrunk.center().y()));
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, at(0.999, shrunk.center().y()));
        QVERIFY2(backend.cropFits(box(), {{"straighten", 50}}), qPrintable(QString("%1").arg(box().right())));

        // Flip mirrors what's shown: the angle turns the other way and the box mirrors.
        const QRectF unflipped = box();
        QVERIFY(QMetaObject::invokeMethod(flip, "clicked"));
        QCOMPARE(pending(), -50);
        QVERIFY(view->property("flipHorizontal").toBool());
        QVERIFY(qAbs(box().x() - (1 - unflipped.right())) < 0.01);

        // Level: a line drawn 3 degrees below level on screen turns the photo 3 degrees back.
        level->setProperty("checked", true);
        const qreal dx = 0.6 * crop->width(), dy = std::tan(qDegreesToRadians(3.0)) * dx;
        const QPoint from = at(0.2, 0.5);
        const QPoint to = from + QPoint(qRound(dx), qRound(dy));
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, from);
        QTest::mouseMove(window, (from + to) / 2);
        QTest::mouseMove(window, to);
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, to);
        QVERIFY2(qAbs(pending() - (-50 - 30)) <= 1, qPrintable(QString::number(pending())));
        QVERIFY(!level->property("checked").toBool());
        // A nearly upright line levels to upright, not by 87 degrees.
        level->setProperty("checked", true);
        const QPoint up = from + QPoint(qRound(std::tan(qDegreesToRadians(2.0)) * 200), -200);
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, from);
        QTest::mouseMove(window, up);
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, up);
        QVERIFY2(qAbs(pending() - (-80 - 20)) <= 1, qPrintable(QString::number(pending())));

        // Cancel stores nothing and shows the stored photo again.
        const int tried = backend.cropRevision();
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!crop->isVisible());
        QCOMPARE(backend.straighten(), 0);
        QVERIFY(!backend.flipHorizontal());
        QVERIFY(backend.cropRevision() > tried);
        QCOMPARE(backend.historyStep(), steps);

        // Apply stores the angle, the flip, and a crop inside, as one step; undo takes it all back.
        QTest::keyClick(window, Qt::Key_C);
        QTRY_VERIFY(crop->isVisible() && laidOut());
        QCOMPARE(pending(), 0);
        QVERIFY(!view->property("flipHorizontal").toBool());
        QVERIFY(QMetaObject::invokeMethod(view, "setStraighten", Q_ARG(QVariant, -123)));
        QVERIFY(QMetaObject::invokeMethod(flip, "clicked"));
        QCOMPARE(pending(), 123);
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(!crop->isVisible());
        QCOMPARE(backend.straighten(), 123);
        QVERIFY(backend.flipHorizontal());
        QCOMPARE(backend.historyStep(), steps + 1);
        QVERIFY(backend.dimensions().width() < 300);
        // Reopened, the tool shows what's stored.
        QTest::keyClick(window, Qt::Key_C);
        QTRY_VERIFY(crop->isVisible());
        QCOMPARE(pending(), 123);
        QVERIFY(view->property("flipHorizontal").toBool());
        QCOMPARE(slider->property("value").toDouble(), 12.3);
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!crop->isVisible());
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(backend.straighten(), 0);
        QVERIFY(!backend.flipHorizontal());
        QCOMPARE(backend.dimensions(), QSize(300, 200));
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join("\n")));
        QTRY_VERIFY(!backend.catalogSaving());
    }

    // Issues #177 and #254: where the top bar's whole row doesn't fit, its less-used actions go in
    // More, so the bar and the content below stay within the window, down to the smallest window. Every
    // action is reachable whether the bar is whole or collapsed.
    void toolbarFitsSmallWindows() {
        QTemporaryDir dir;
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
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        window->resize(900, 700);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));
        QImage photo(600, 400, QImage::Format_RGB32);
        photo.fill(Qt::gray);
        const auto path = dir.filePath("photo.png");
        QVERIFY(photo.save(path));
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(path)});
        QTRY_VERIFY(backend.sourceReady() && !backend.catalogSaving());

        auto *root = window->contentItem();
        auto *main = engine.rootObjects().first();
        auto *more = item(root, "moreActions");
        auto *help = main->findChild<QObject *>("help");
        QVERIFY(more && help);
        const QStringList buttons{"libraryModule", "developModule", "importButton", "importFolderButton",
                                  "catalogButton", "shortcutsButton", "settingsButton", "moreActions",
                                  "exportShownPhotos", "exportButton"};
        // What each menu must offer: the same actions, under Catalog and Settings or under More.
        const QStringList inCatalog{"catalogNew", "catalogOpen", "catalogRecent", "catalogBackup", "catalogRestore",
                                    "catalogBackupSchedule", "catalogWatchFolders"};
        const QStringList inMore{"moreImportFolder", "moreNewCatalog", "moreOpenCatalog", "moreRecentCatalogs",
                                 "moreBackUpCatalog", "moreRestoreCatalog", "moreBackupSchedule", "moreWatchFolders",
                                 "moreShortcuts", "moreFollowOmarchyTheme", "moreReduceMotion"};
        bool sawWhole = false, sawCollapsed = false;
        // Opens a button's menu and names the first action it doesn't show; a submenu shows as an item
        // with its title.
        const auto missing = [&](QQuickItem *button, const char *menuName, const QStringList &entries) -> QString {
            auto *menu = button->findChild<QObject *>(menuName);
            if (!menu || !QMetaObject::invokeMethod(button, "clicked")
                || !QTest::qWaitFor([&] { return menu->property("opened").toBool(); }))
                return menuName;
            for (const auto &name : entries) {
                auto *entry = menu->findChild<QObject *>(name);
                if (!entry)
                    return name;
                auto *row = qobject_cast<QQuickItem *>(entry);
                for (int index = 0; !row && index < menu->property("count").toInt(); ++index) {
                    QQuickItem *at = nullptr;
                    QMetaObject::invokeMethod(menu, "itemAt", Q_RETURN_ARG(QQuickItem *, at), Q_ARG(int, index));
                    if (at && at->property("subMenu").value<QObject *>() == entry)
                        row = at;
                }
                if (!row || !row->isVisible() || row->height() <= 0 || row->property("text").toString().isEmpty())
                    return name;
            }
            return {};
        };
        const auto closeMenu = [&](QQuickItem *button, const char *menuName) {
            auto *menu = button->findChild<QObject *>(menuName);
            QMetaObject::invokeMethod(menu, "close");
            QTRY_VERIFY(!menu->property("visible").toBool());
        };
        const auto check = [&](QSize windowSize, bool library) {
            const QString where = QString("%1x%2%3").arg(windowSize.width()).arg(windowSize.height())
                                      .arg(library ? " library" : "");
            window->resize(windowSize);
            QTRY_COMPARE(window->size(), windowSize);
            if (main->property("showLibrary").toBool() != library)
                QVERIFY(QMetaObject::invokeMethod(main, "toggleLibrary"));
            QTRY_COMPARE(main->property("showLibrary").toBool(), library);
            // Every action on the bar and the content below lie within the window's side margins
            // (8 px in a short window, 12 otherwise), once laid out for its size: the first that
            // doesn't, if any.
            const qreal margin = windowSize.height() < 660 ? 8 : 12;
            const QRectF inside(QPointF(margin - 0.5, 0), QSizeF(windowSize.width() - 2 * margin + 1, windowSize.height()));
            const auto pastTheWindow = [&]() -> QString {
                for (const auto &name : buttons + (library ? QStringList{"library"}
                                                           : QStringList{"photoView", "adjustmentPanel"})) {
                    auto *part = item(root, name);
                    if (!part)
                        return name + " (missing)";
                    if (part->isVisible() && !inside.contains(sceneRect(part)))
                        return name;
                }
                return {};
            };
            QTRY_VERIFY2(pastTheWindow().isEmpty(), qPrintable(where + ": " + pastTheWindow() + " runs past the window"));
            // More stands in for exactly the actions it holds.
            const bool collapsed = more->isVisible();
            QCOMPARE(item(root, "importFolderButton")->isVisible(), !collapsed);
            QCOMPARE(item(root, "shortcutsButton")->isVisible(), !collapsed);
            QVERIFY(item(root, "libraryModule")->isVisible() && item(root, "developModule")->isVisible()
                    && item(root, "importButton")->isVisible()
                    && item(root, "exportButton")->isVisible());
            QCOMPARE(item(root, "exportShownPhotos")->isVisible(), library);
            QCOMPARE(item(root, "catalogButton")->isVisible(), !collapsed);
            QCOMPARE(item(root, "settingsButton")->isVisible(), !collapsed);
            (collapsed ? sawCollapsed : sawWhole) = true;
            if (!collapsed) {
                auto *catalog = item(root, "catalogButton"), *settings = item(root, "settingsButton");
                const QString lost = missing(catalog, "catalogMenu", inCatalog);
                QVERIFY2(lost.isEmpty(), qPrintable(where + ": " + lost));
                closeMenu(catalog, "catalogMenu");
                const QString setting = missing(settings, "settingsMenu", {"followOmarchyTheme", "reduceMotion"});
                QVERIFY2(setting.isEmpty(), qPrintable(where + ": " + setting));
                closeMenu(settings, "settingsMenu");
                return;
            }
            // Its menu offers them, and Shortcuts from it shows the help.
            const QString lost = missing(more, "moreMenu", inMore);
            QVERIFY2(lost.isEmpty(), qPrintable(where + ": " + lost));
            auto *menu = more->findChild<QObject *>("moreMenu");
            QCOMPARE(menu->findChild<QQuickItem *>("moreShortcuts")->property("text").toString(),
                     item(root, "shortcutsButton")->property("text").toString());
            QVERIFY(QMetaObject::invokeMethod(menu->findChild<QObject *>("moreShortcuts"), "triggered"));
            QTRY_VERIFY(help->property("opened").toBool());
            QTest::keyClick(window, Qt::Key_Escape);
            QTRY_VERIFY(!help->property("opened").toBool());
            QTRY_VERIFY(!menu->property("opened").toBool());
        };

        for (const QSize size : {QSize(680, 540), QSize(720, 700), QSize(800, 600), QSize(900, 700), QSize(1400, 900)})
            for (const bool library : {false, true}) {
                check(size, library);
                if (QTest::currentTestFailed())
                    return;
            }
        QVERIFY(sawWhole && sawCollapsed);
        // Every width, pixel by pixel: near where More takes over, a row rounded to whole pixels
        // must still fit the margins (review of PR #179).
        if (main->property("showLibrary").toBool())
            QVERIFY(QMetaObject::invokeMethod(main, "toggleLibrary"));
        for (int width = 680; width <= 1000; ++width) {
            window->resize(width, 700);
            QTRY_COMPARE(window->width(), width);
            QCoreApplication::processEvents();
            const QRectF inside(QPointF(11.5, 0), QSizeF(width - 23, 700));
            for (const char *name : {"libraryModule", "exportButton", "photoView", "adjustmentPanel"})
                QTRY_VERIFY2(inside.contains(sceneRect(item(root, name))),
                             qPrintable(QString("%1: %2 runs into the margin").arg(width).arg(name)));
        }
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
    }

    // Issue #173: in crop mode the tools take the adjustments' place, beside the photo, so a short
    // window keeps the photo tall; every tool is in sight or scrolls into it, mouse or keyboard, down
    // to the smallest window.
    void cropToolsKeepThePhotoTallInSmallWindows() {
        QTemporaryDir dir;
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
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        window->resize(900, 700);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        const auto fixture = architectureFixture(QSize(600, 400), PhotoWarp{0, -30, 0});
        const auto path = dir.filePath("facade.png");
        QVERIFY(fixture.photo.save(path));
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(path)});
        QTRY_VERIFY(backend.sourceReady() && !backend.catalogSaving());

        auto *root = window->contentItem();
        auto *crop = item(root, "cropOverlay");
        auto *panel = item(root, "cropPanel");
        auto *scroll = item(root, "cropScroll");
        auto *strip = item(root, "filmstrip");
        QVERIFY(crop && panel && scroll);
        const QStringList tools{"straightenSlider", "perspectiveVerticalSlider", "perspectiveHorizontalSlider",
                                "uprightAuto", "uprightLevel", "uprightVertical", "uprightFull",
                                "cropAspect", "cropSwap", "levelTool", "guidedTool", "flipHorizontal",
                                "cropClear", "flipVertical", "cropGuide"};
        const QStringList actions{"cropHint", "cropApply", "cropCancel"};
        // Shown for Custom, where a field's text takes the focus inside each.
        const QStringList custom{"cropCustomWidth", "cropCustomHeight"};
        // The control holding the focus, or the one it is part of.
        const auto focused = [&]() -> QString {
            for (auto *inside = window->activeFocusItem(); inside; inside = inside->parentItem())
                if (tools.contains(inside->objectName()) || actions.contains(inside->objectName())
                    || custom.contains(inside->objectName()))
                    return inside->objectName();
            return {};
        };

        const auto check = [&](QSize windowSize) {
            const QString where = QString("%1x%2").arg(windowSize.width()).arg(windowSize.height());
            window->resize(windowSize);
            QTRY_COMPARE(window->size(), windowSize);
            QTest::keyClick(window, Qt::Key_C);
            QTRY_VERIFY2(cropLaidOut(root), qPrintable(where));
            // The photo keeps its height, and the filmstrip makes way.
            if (windowSize.width() >= 900)
                QVERIFY2(crop->height() >= 300, qPrintable(where + QString(": %1 px").arg(crop->height())));
            QVERIFY(!strip || !strip->isVisible());
            // The tools sit to the right of the photo.
            const QRectF photo = sceneRect(crop), column = sceneRect(panel), shown = sceneRect(scroll);
            QVERIFY2(column.left() >= photo.right(), qPrintable(where));
            // Only Shortcuts can act while cropping: the toolbar's other actions step aside.
            auto *modules = item(root, "moduleSwitcher");
            QVERIFY2(modules && !modules->isVisible(), qPrintable(where));
            // Nothing pushes the content past the window: long words in the toolbar give way first.
            QVERIFY2(QRectF(QPointF(0, 0), QSizeF(windowSize)).contains(sceneRect(item(root, "photoView"))),
                     qPrintable(where + QString(": %1").arg(sceneRect(item(root, "photoView")).right())));
            QVERIFY2(QRectF(QPointF(0, 0), QSizeF(windowSize)).contains(column), qPrintable(where));
            // Each is shown whole in the column, the hint and actions always and the tools within
            // the scroll's reach, and none overlaps another.
            QList<QPair<QString, QRectF>> placed;
            for (const auto &name : tools + actions) {
                auto *control = item(root, name);
                QVERIFY2(control && control->isVisible() && control->width() > 0 && control->height() > 0,
                         qPrintable(where + ": " + name));
                // Tools scroll together, so they are compared whole; against the hint and actions only
                // what shows of them can overlap.
                const QRectF whole = sceneRect(control);
                QVERIFY2(column.adjusted(-0.5, -0.5, 0.5, 0.5).contains(QRectF(whole.left(), column.top(), whole.width(), 1)),
                         qPrintable(where + ": " + name + " sticks out of the column"));
                if (actions.contains(name))
                    QVERIFY2(column.adjusted(-0.5, -0.5, 0.5, 0.5).contains(whole) && !whole.intersects(shown),
                             qPrintable(where + ": " + name));
                for (const auto &[other, otherRect] : std::as_const(placed)) {
                    const bool scrolled = tools.contains(name) != tools.contains(other);
                    const QRectF mine = scrolled && tools.contains(name) ? whole.intersected(shown) : whole;
                    const QRectF theirs = scrolled && tools.contains(other) ? otherRect.intersected(shown) : otherRect;
                    QVERIFY2(!mine.adjusted(0.5, 0.5, -0.5, -0.5).intersects(theirs),
                             qPrintable(where + ": " + name + " overlaps " + other));
                }
                placed.append({name, whole});
            }
            // Tools past the column show a scrollbar, so they're known to be there.
            auto *bar = item(root, "cropScrollBar");
            auto *list = item(root, "cropTools");
            QVERIFY(bar && list);
            QTRY_COMPARE(bar->isVisible() && bar->width() > 0 && bar->opacity() > 0.5, list->height() > scroll->height() + 1);
            // Through each guide's label, the longest words included, every tool stays clear of the
            // scrollbar, inside the tools' own width, with its words in it.
            for (int guide = 0; guide < 4; ++guide) {
                if (guide > 0)
                    QTest::keyClick(window, Qt::Key_O);
                const QString shown = item(root, "cropGuide")->property("text").toString();
                for (const auto &name : tools) {
                    auto *control = item(root, name);
                    const QRectF rect = sceneRect(control), inside = sceneRect(list);
                    QTRY_VERIFY2(rect.left() >= inside.left() - 0.5 && rect.right() <= inside.right() + 0.5,
                                 qPrintable(where + ": " + name + " runs past the tools with " + shown));
                    if (bar->isVisible())
                        QVERIFY2(!rect.adjusted(0.5, 0.5, -0.5, -0.5).intersects(sceneRect(bar)),
                                 qPrintable(where + ": " + name + " runs under the scrollbar with " + shown));
                    auto *words = control->property("contentItem").value<QQuickItem *>();
                    if (words && words->property("paintedWidth").isValid() && control->inherits("QQuickButton"))
                        QVERIFY2(words->property("paintedWidth").toReal() <= words->width() + 0.5,
                                 qPrintable(where + ": " + name + "'s words are cut off with " + shown));
                }
            }
            QTest::keyClick(window, Qt::Key_O);
            QVERIFY(item(root, "cropHint")->property("text").toString().startsWith("Drag on the photo"));
            // The keyboard reaches every control, Custom's fields too, and each scrolls into sight as it
            // does.
            auto *photoView = window->findChild<QObject *>("photoView");
            QVERIFY(QMetaObject::invokeMethod(photoView, "chooseAspect", Q_ARG(QVariant, 7)));
            QTRY_VERIFY(item(root, "cropCustomWidth")->isVisible());
            // Custom's fields lie in the column, apart from the other tools, with room for the
            // largest term they take.
            for (const auto &name : custom) {
                auto *field = item(root, name);
                QTRY_VERIFY2(field->width() > 0 && column.adjusted(-0.5, 0, 0.5, 0).left() <= sceneRect(field).left()
                                 && sceneRect(field).right() <= column.right() + 0.5,
                             qPrintable(where + ": " + name + " sticks out of the column"));
                for (const auto &other : tools + custom) {
                    if (other == name || !item(root, other)->isVisible())
                        continue;
                    // Laid out on the next polish after they show; an overlap that stays is real.
                    QTRY_VERIFY2(!sceneRect(field).adjusted(0.5, 0.5, -0.5, -0.5).intersects(sceneRect(item(root, other))),
                             qPrintable(where + ": " + name + " overlaps " + other));
                }
                const QVariant was = field->property("value");
                field->setProperty("value", 100000);
                auto *number = field->property("contentItem").value<QQuickItem *>();
                QVERIFY(number);
                QTRY_VERIFY2(number->width() + 0.5 >= number->implicitWidth(),
                             qPrintable(where + QString(": %1 shows %2 of %3 px").arg(name).arg(number->width())
                                                    .arg(number->implicitWidth())));
                field->setProperty("value", was);
            }
            // Swap orientation is unavailable without a locked ratio, and the hint takes no focus.
            QSet<QString> expected;
            for (const auto &name : tools + actions + custom)
                if (name != "cropSwap" && name != "cropHint")
                    expected.insert(name);
            QSet<QString> reached;
            for (int step = 0; step < 80 && !reached.contains(expected); ++step) {
                QTest::keyClick(window, Qt::Key_Tab);
                const QString name = focused();
                if (name.isEmpty())
                    continue;
                reached.insert(name);
                if (tools.contains(name) || custom.contains(name)) {
                    QTRY_VERIFY2(sceneRect(scroll).adjusted(-0.5, -0.5, 0.5, 0.5).contains(sceneRect(item(root, name))),
                                 qPrintable(where + ": " + name + " is out of sight"));
                }
            }
            // Back up the column: a slider comes into sight with its name and value above it.
            const QMap<QString, QString> values{{"straightenSlider", "straightenValue"},
                                                {"perspectiveVerticalSlider", "perspectiveVerticalValue"},
                                                {"perspectiveHorizontalSlider", "perspectiveHorizontalValue"}};
            QSet<QString> backedTo;
            for (int step = 0; step < 80 && backedTo.size() < values.size(); ++step) {
                QTest::keyClick(window, Qt::Key_Backtab, Qt::ShiftModifier);
                const QString name = focused();
                if (!values.contains(name))
                    continue;
                backedTo.insert(name);
                QTRY_VERIFY2(sceneRect(scroll).adjusted(-0.5, -0.5, 0.5, 0.5).contains(sceneRect(item(root, values.value(name)))),
                             qPrintable(where + ": " + name + "'s value is out of sight"));
            }
            QCOMPARE(backedTo.size(), values.size());
            for (const auto &name : std::as_const(expected))
                QVERIFY2(reached.contains(name), qPrintable(where + ": the keyboard doesn't reach " + name));
            QTest::keyClick(window, Qt::Key_Escape);
            QTRY_VERIFY(!crop->isVisible());
            QTRY_VERIFY(item(root, "adjustmentPanel")->isVisible());
        };

        // A failure inside a check returns from it alone: stop there rather than go on in crop mode.
        for (const QSize windowSize : {QSize(900, 700), QSize(1160, 760), QSize(680, 540)}) {
            check(windowSize);
            if (QTest::currentTestFailed())
                return;
        }
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
    }

    // Issue #17 slice 3: the perspective sliders try a tilt; Guided solves straighten and both tilts
    // from lines drawn along the architecture fixture's facade; flip mirrors the horizontal tilt;
    // Apply stores it all as one step, and undo takes it back.
    void cropToolCorrectsPerspective() {
        QTemporaryDir dir;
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
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        window->resize(1400, 900);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        const QSize size(480, 360);
        const PhotoWarp correction{28, -46, 15};
        const auto fixture = architectureFixture(size, correction);
        const auto path = dir.filePath("facade.png");
        QVERIFY(fixture.photo.save(path));
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(path)});
        QTRY_VERIFY(backend.sourceReady() && !backend.catalogSaving());

        auto *view = window->findChild<QObject *>("photoView");
        auto *crop = item(window->contentItem(), "cropOverlay");
        auto *vertical = item(window->contentItem(), "perspectiveVerticalSlider");
        auto *guided = item(window->contentItem(), "guidedTool");
        auto *flip = item(window->contentItem(), "flipHorizontal");
        auto *straighten = item(window->contentItem(), "straightenSlider");
        QVERIFY(view && crop && vertical && guided && flip && straighten);
        const auto pending = [&] {
            return PhotoWarp(view->property("straighten").toInt(), view->property("perspectiveVertical").toInt(),
                             view->property("perspectiveHorizontal").toInt());
        };
        const auto laidOut = [&] { return cropLaidOut(window->contentItem()); };
        const auto at = [&](QPointF photoPoint) {
            return crop->mapToScene(QPointF(photoPoint.x() / size.width() * crop->width(),
                                            photoPoint.y() / size.height() * crop->height())).toPoint();
        };
        const int steps = backend.historyStep();

        QTest::keyClick(window, Qt::Key_C);
        QTRY_VERIFY(crop->isVisible() && crop->width() > 200 && laidOut());
        // The slider tries a tilt; nothing is stored.
        const int before = backend.cropRevision();
        vertical->forceActiveFocus();
        for (int i = 0; i < 3; ++i)
            QTest::keyClick(window, Qt::Key_Right);
        QCOMPARE(pending(), PhotoWarp(0, 3, 0));
        QVERIFY(backend.cropRevision() > before);
        QCOMPARE(backend.perspectiveVertical(), 0);
        auto *value = item(window->contentItem(), "perspectiveVerticalValue");
        QVERIFY(value);
        QCOMPARE(value->property("text").toString(), QString("3"));
        QVERIFY(QMetaObject::invokeMethod(view, "setPerspective", Q_ARG(QVariant, 0), Q_ARG(QVariant, 0)));

        // Guided: two lines along one edge can't tell a tilt, and say so.
        guided->setProperty("checked", true);
        auto *hint = item(window->contentItem(), "cropHint");
        QVERIFY(hint && hint->property("text").toString().startsWith("Draw along two lines"));
        const auto line = [&](QPointF from, QPointF to) {
            QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, at(from));
            QTest::mouseMove(window, at((from + to) / 2));
            QTest::mouseMove(window, at(to));
            QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, at(to));
        };
        // A wobble too: the second stroke leans a degree and a half and crosses the first.
        line(QPointF(240, 60), QPointF(240, 300));
        line(QPointF(246, 60), QPointF(240, 300));
        QCOMPARE(pending().vertical, 0);
        QVERIFY(hint->property("text").toString().startsWith("Those lines are too close together"));
        // Leaving Guided clears them, and the message.
        guided->setProperty("checked", false);
        QVERIFY(hint->property("text").toString().startsWith("Drag on the photo"));
        QVERIFY(QMetaObject::invokeMethod(view, "setStraighten", Q_ARG(QVariant, 0)));

        // Two lines along the facade's sides solve the straighten and the vertical tilt...
        guided->setProperty("checked", true);
        QVERIFY(hint->property("text").toString().startsWith("Draw along two lines"));
        // Each line is drawn where the facade is shown now, after the lines before it.
        const auto draw = [&](const GuideLine &line) {
            const QPoint from = at(warpPoint(line.from, QSizeF(size), pending())),
                         to = at(warpPoint(line.to, QSizeF(size), pending()));
            QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, from);
            QTest::mouseMove(window, (from + to) / 2);
            QTest::mouseMove(window, to);
            QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, to);
        };
        draw(fixture.guides[0]);
        draw(fixture.guides[1]);
        const PhotoWarp upright = solveGuides(fixture.guides.mid(0, 2), QSizeF(size), {}, {true, true, false});
        QVERIFY2(qAbs(pending().straighten - upright.straighten) <= 3 && qAbs(pending().vertical - upright.vertical) <= 3 &&
                     pending().horizontal == 0,
                 qPrintable(QString("%1/%2/%3").arg(pending().straighten).arg(pending().vertical).arg(pending().horizontal)));
        // ...and two along its top and bottom the horizontal one too: the correction it was tilted by.
        draw(fixture.guides[2]);
        draw(fixture.guides[3]);
        QVERIFY2(qAbs(pending().straighten - correction.straighten) <= 3 && qAbs(pending().vertical - correction.vertical) <= 3 &&
                     qAbs(pending().horizontal - correction.horizontal) <= 3,
                 qPrintable(QString("%1/%2/%3").arg(pending().straighten).arg(pending().vertical).arg(pending().horizontal)));
        QCOMPARE(crop->property("guideLines").toList().size(), 4);
        QVERIFY(guided->property("checked").toBool());
        QVERIFY(backend.cropFits(crop->property("selection").toRectF(),
                                 {{"straighten", pending().straighten}, {"vertical", pending().vertical},
                                  {"horizontal", pending().horizontal}}));
        // A fifth upright line replaces the older one: still four.
        draw(fixture.guides[0]);
        QCOMPARE(crop->property("guideLines").toList().size(), 4);
        const PhotoWarp corrected = pending();

        // Flip mirrors what's shown: the angle and the horizontal tilt change sign, and the lines land
        // mirrored, still on the facade.
        const QVariantMap shownLine = crop->property("guideLines").toList().first().toMap();
        QVERIFY(QMetaObject::invokeMethod(flip, "clicked"));
        QCOMPARE(pending(), PhotoWarp(-corrected.straighten, corrected.vertical, -corrected.horizontal));
        const QVariantMap mirroredLine = crop->property("guideLines").toList().first().toMap();
        for (const auto &[from, to] : {std::pair{"x1", "x1"}, {"x2", "x2"}})
            QVERIFY2(qAbs(mirroredLine.value(to).toDouble() - (1 - shownLine.value(from).toDouble())) < 1e-6,
                     qPrintable(QString("%1 -> %2").arg(shownLine.value(from).toDouble()).arg(mirroredLine.value(to).toDouble())));
        QVERIFY(qAbs(mirroredLine.value("y1").toDouble() - shownLine.value("y1").toDouble()) < 1e-6);
        QVERIFY(QMetaObject::invokeMethod(flip, "clicked"));
        QCOMPARE(pending(), corrected);
        // Leaving Guided clears its lines and keeps the values.
        guided->setProperty("checked", false);
        QCOMPARE(crop->property("guideLines").toList().size(), 0);
        QCOMPARE(pending(), corrected);

        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(!crop->isVisible());
        QCOMPARE(PhotoWarp(backend.straighten(), backend.perspectiveVertical(), backend.perspectiveHorizontal()), corrected);
        QCOMPARE(backend.historyStep(), steps + 1);
        QVERIFY(backend.dimensions().width() < size.width());
        // Reopened, the tool shows what's stored.
        QTest::keyClick(window, Qt::Key_C);
        QTRY_VERIFY(crop->isVisible());
        QCOMPARE(pending(), corrected);
        QCOMPARE(vertical->property("value").toDouble(), double(corrected.vertical));
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!crop->isVisible());
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(backend.perspectiveVertical(), 0);
        QCOMPARE(backend.dimensions(), size);
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join("\n")));
        QTRY_VERIFY(!backend.catalogSaving());
    }

    // Issue #241: Crop's Upright buttons (Auto, Level, Vertical, Full) set Straighten and the
    // perspective from the photo's lines, each one undo step, and the sliders show it; a flip being
    // tried mirrors them; a photo without usable lines changes nothing and the status says so.
    void cropToolUprights() {
        QTemporaryDir dir;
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
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        window->resize(1400, 900);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        const QSize size(480, 360);
        const auto fixture = architectureFixture(size, {28, -46, 15});
        QVERIFY(fixture.photo.save(dir.filePath("facade.png")));
        QImage flat(size, QImage::Format_RGB32);
        flat.fill(QColor(110, 130, 150));
        QVERIFY(flat.save(dir.filePath("flat.png")));
        backend.openCatalog(dir.filePath("catalog.sqlite3"),
                            {QUrl::fromLocalFile(dir.filePath("facade.png")), QUrl::fromLocalFile(dir.filePath("flat.png"))});
        QTRY_VERIFY(backend.sourceReady() && !backend.catalogSaving() && !backend.busy());
        QTRY_COMPARE(backend.name(), QString("facade.png"));

        auto *root = window->contentItem();
        auto *view = window->findChild<QObject *>("photoView");
        auto *crop = item(root, "cropOverlay");
        auto *flip = item(root, "flipHorizontal");
        QVERIFY(view && crop && flip);
        const auto pending = [&] {
            return PhotoWarp(view->property("straighten").toInt(), view->property("perspectiveVertical").toInt(),
                             view->property("perspectiveHorizontal").toInt());
        };
        const auto stored = [&] {
            return PhotoWarp(backend.straighten(), backend.perspectiveVertical(), backend.perspectiveHorizontal());
        };
        const auto sliders = [&] {
            return PhotoWarp(qRound(item(root, "straightenSlider")->property("value").toDouble() * 10),
                             qRound(item(root, "perspectiveVerticalSlider")->property("value").toDouble()),
                             qRound(item(root, "perspectiveHorizontalSlider")->property("value").toDouble()));
        };
        const auto text = [](PhotoWarp w) { return QString("%1/%2/%3").arg(w.straighten).arg(w.vertical).arg(w.horizontal); };

        QTest::keyClick(window, Qt::Key_C);
        QTRY_VERIFY(crop->isVisible() && cropLaidOut(root));
        const QStringList names{"uprightAuto", "uprightLevel", "uprightVertical", "uprightFull"};
        const QStringList labels{"Auto", "Level", "Vertical", "Full"};
        for (int i = 0; i < 4; ++i) {
            auto *button = item(root, names[i]);
            QVERIFY2(button && button->isVisible() && button->isEnabled(), qPrintable(names[i]));
            QCOMPARE(button->property("text").toString(), labels[i]);
        }
        // Each mode is one step, the values those the photo's lines give, shown on the sliders.
        int step = backend.historyStep();
        // (Auto agrees with Full on this facade, so Full comes after Vertical below: the same values
        // again would be no step.)
        for (const int mode : {3, 1, 0, 2}) {
            QVERIFY(QMetaObject::invokeMethod(item(root, names[mode]), "clicked"));
            const auto expected = upright::solve(fixture.photo, upright::Mode(mode));
            QVERIFY(expected);
            QTRY_COMPARE(stored(), *expected);
            QCOMPARE(backend.historyStep(), ++step);
            QCOMPARE(pending(), *expected);
            QCOMPARE(sliders(), *expected);
            QVERIFY(crop->isVisible());
        }
        const PhotoWarp level = *upright::solve(fixture.photo, upright::Mode::Level);
        // Level straightens only (this facade's level lines converge, so it doesn't make them all level).
        QVERIFY2(level.vertical == 0 && level.horizontal == 0 && level.straighten > 0, qPrintable(text(level)));
        const PhotoWarp full = *upright::solve(fixture.photo, upright::Mode::Full);
        QVERIFY2(qAbs(full.straighten - 28) <= 2 && qAbs(full.vertical + 46) <= 2 && qAbs(full.horizontal - 15) <= 2,
                 qPrintable(text(full)));
        // A flip being tried: stored for the photo as stored, shown mirrored.
        QVERIFY(QMetaObject::invokeMethod(flip, "clicked"));
        QVERIFY(QMetaObject::invokeMethod(item(root, "uprightFull"), "clicked"));
        QTRY_COMPARE(stored(), full);
        QCOMPARE(pending(), PhotoWarp(-full.straighten, full.vertical, -full.horizontal));
        QCOMPARE(backend.historyStep(), ++step);
        // Applied, the flip and the mirrored values are one more step.
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(!crop->isVisible());
        QVERIFY(backend.flipHorizontal());
        QCOMPARE(stored(), PhotoWarp(-full.straighten, full.vertical, -full.horizontal));
        QCOMPARE(backend.historyStep(), ++step);
        // Undo goes back a step at a time: the flip, then Full, to Vertical.
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(stored(), full);
        QVERIFY(!backend.flipHorizontal());
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(stored(), *upright::solve(fixture.photo, upright::Mode::Vertical));
        QCOMPARE(backend.historyStep(), step - 2);

        // No usable lines: nothing changes, and the status says so.
        backend.select(1);
        QTRY_VERIFY(backend.sourceReady() && !backend.busy() && backend.name() == "flat.png");
        QTest::keyClick(window, Qt::Key_C);
        QTRY_VERIFY(crop->isVisible() && cropLaidOut(root));
        auto *status = item(root, "operationStatus");
        QVERIFY(status);
        const int flatStep = backend.historyStep();
        for (const auto &name : names) {
            QVERIFY(QMetaObject::invokeMethod(item(root, name), "clicked"));
            QCOMPARE(backend.historyStep(), flatStep);
            QCOMPARE(stored(), PhotoWarp());
            QCOMPARE(pending(), PhotoWarp());
            QTRY_COMPARE(status->property("text").toString(),
                         QString("Upright found no usable lines in this photo, so nothing changed."));
            QVERIFY(status->isVisible());
        }
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!crop->isVisible());
        QCOMPARE(backend.historyStep(), flatStep);
        // The status before it, the import's invalid file name template (issue #240), is its own.
        emit backend.statusChanged(44);
        QTRY_VERIFY(status->property("text").toString().startsWith("A file name template uses only"));
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join("\n")));
        QTRY_VERIFY(!backend.catalogSaving());
    }

    void masksTool() {
        // Issue #22: the Masks tab adds a mask, its handle drags on the photo as one step, a local
        // slider changes the photo, undo, redo, and reset work, and O shows the overlay.
        QTemporaryDir dir;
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
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window && QTest::qWaitForWindowExposed(window));
        window->resize(1160, 1200);
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        QImage photo(300, 200, QImage::Format_RGB32);
        for (int y = 0; y < 200; ++y)
            for (int x = 0; x < 300; ++x)
                photo.setPixel(x, y, qRgb(80 + x / 5, 90, 100));
        const auto path = dir.filePath("photo.png");
        QVERIFY(photo.save(path));
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(path)});
        QTRY_VERIFY(backend.sourceReady() && !backend.catalogSaving());

        auto *tabs = item(window->contentItem(), "adjustmentPanel");
        auto *panel = item(window->contentItem(), "maskPanel");
        auto *handles = item(window->contentItem(), "maskHandles");
        auto *overlay = item(window->contentItem(), "maskOverlayImage");
        QVERIFY(tabs && panel && handles && overlay && item(window->contentItem(), "masksTool"));
        QVERIFY(!panel->isVisible() && !handles->isVisible());
        showPanel(tabs, "masks");
        QTRY_VERIFY(panel->isVisible());
        auto *addRadial = item(window->contentItem(), "addRadialMask");
        QVERIFY(addRadial && addRadial->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(addRadial, "clicked"));
        QCOMPARE(backend.masks().size(), 1);
        QTRY_VERIFY(item(window->contentItem(), "mask0") && item(window->contentItem(), "mask0")->isVisible());
        QCOMPARE(panel->property("chosen").toInt(), 0);
        QTRY_VERIFY(handles->isVisible());
        QQuickItem *center = nullptr;
        QTRY_VERIFY((center = item(window->contentItem(), "maskHandle0")) && center->isVisible());
        // In the middle of the photo as painted.
        const QPointF middle = center->mapToScene(QPointF(center->width() / 2, center->height() / 2));
        const QPointF photoMiddle = handles->mapToScene(QPointF(handles->width() / 2, handles->height() / 2));
        QVERIFY(std::hypot(middle.x() - photoMiddle.x(), middle.y() - photoMiddle.y()) < 1.5);

        // A drag of the center is one undo step, and moves the mask where it is dropped.
        const int steps = backend.historySteps().size();
        const QPoint from = middle.toPoint(), to = (middle + QPointF(-handles->width() / 4, -handles->height() / 4)).toPoint();
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, from);
        QTest::mouseMove(window, (from + to) / 2);
        QTest::mouseMove(window, to);
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, to);
        QTRY_COMPARE(backend.historySteps().size(), steps + 1);
        const QPointF moved = backend.maskShape(0).value("handles").toList()[0].toPointF();
        QVERIFY2(std::hypot(moved.x() - 0.25, moved.y() - 0.25) < 0.02,
                 qPrintable(QString("%1,%2").arg(moved.x()).arg(moved.y())));
        QTRY_VERIFY(std::hypot(center->mapToScene(QPointF(center->width() / 2, center->height() / 2)).x() - to.x(),
                               center->mapToScene(QPointF(center->width() / 2, center->height() / 2)).y() - to.y()) < 2);

        // A local slider brightens the photo under the mask.
        auto *exposure = item(window->contentItem(), "maskLocal0");
        auto *value = item(window->contentItem(), "maskLocalValue0");
        QVERIFY(exposure && value && exposure->isVisible());
        const QImage before = backend.preview();
        exposure->setProperty("value", 50);
        QVERIFY(QMetaObject::invokeMethod(exposure, "moved"));
        QTRY_COMPARE(backend.masks()[0].toMap().value("local").toList()[0].toInt(), 50);
        QCOMPARE(value->property("text").toString(), QString("1.50 EV"));
        QVERIFY(backend.preview() != before);
        QCOMPARE(backend.historySteps().size(), steps + 2);

        // Undo and redo through the keyboard, and Reset mask.
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(backend.masks()[0].toMap().value("local").toList()[0].toInt(), 0);
        QTRY_COMPARE(exposure->property("value").toInt(), 0);
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_COMPARE(exposure->property("value").toInt(), 50);
        QVERIFY(QMetaObject::invokeMethod(item(window->contentItem(), "resetMask"), "clicked"));
        QTRY_COMPARE(exposure->property("value").toInt(), 0);
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(exposure->property("value").toInt(), 50);

        // Invert follows undo too.
        auto *invert = item(window->contentItem(), "maskInvert");
        QVERIFY(invert);
        QTRY_VERIFY(!QQuickTest::qIsPolishScheduled(window) && scrollIntoView(invert) &&
                    QRect(QPoint(0, 0), window->size()).contains(sceneRect(invert).center().toPoint()));
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          invert->mapToScene(QPointF(invert->width() / 2, invert->height() / 2)).toPoint());
        QTRY_VERIFY(backend.masks()[0].toMap().value("invert").toBool());
        QVERIFY(invert->property("checked").toBool());
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_VERIFY(!invert->property("checked").toBool());

        // O shows the overlay over the edited photo; Space (Original) hides it, as does leaving the tab.
        QVERIFY(!overlay->isVisible());
        QTest::keyClick(window, Qt::Key_O);
        QTRY_VERIFY(overlay->isVisible());
        QVERIFY(item(window->contentItem(), "maskOverlay")->property("checked").toBool());
        QTRY_COMPARE(overlay->property("status").toInt(), 1);  // Image.Ready
        QCOMPARE(overlay->property("sourceSize").toSize(), backend.preview().size());
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_VERIFY(!overlay->isVisible() && !handles->isVisible());
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_VERIFY(overlay->isVisible() && handles->isVisible());
        showPanel(tabs, "develop");
        QTRY_VERIFY(!overlay->isVisible() && !handles->isVisible());
        // O works only on the Masks tab, where its effect shows.
        QTest::keyClick(window, Qt::Key_O);
        QVERIFY(panel->property("showOverlay").toBool());
        showPanel(tabs, "masks");
        QTRY_VERIFY(overlay->isVisible());
        QTest::keyClick(window, Qt::Key_O);
        QTRY_VERIFY(!overlay->isVisible());

        // Renaming from the field; a second mask; delete; and Reset (all edits) takes every mask away.
        auto *name = item(window->contentItem(), "maskName");
        QVERIFY(name);
        QCOMPARE(name->property("text").toString(), QString("Radial 1"));
        name->forceActiveFocus();
        QVERIFY(panel->property("editingText").toBool());
        name->setProperty("text", "Sky");
        QVERIFY(QMetaObject::invokeMethod(name, "editingFinished"));
        QTRY_COMPARE(backend.masks()[0].toMap().value("name").toString(), QString("Sky"));
        window->contentItem()->forceActiveFocus();
        QVERIFY(QMetaObject::invokeMethod(item(window->contentItem(), "addLinearMask"), "clicked"));
        QTRY_COMPARE(panel->property("chosen").toInt(), 1);
        QTRY_VERIFY(!item(window->contentItem(), "maskFeather")->isVisible());
        QTRY_VERIFY(item(window->contentItem(), "maskHandle2"));
        QVERIFY(QMetaObject::invokeMethod(item(window->contentItem(), "deleteMask"), "clicked"));
        QCOMPARE(backend.masks().size(), 1);
        QTRY_COMPARE(panel->property("chosen").toInt(), 0);
        backend.reset();
        QTRY_COMPARE(backend.masks().size(), 0);
        QTRY_COMPARE(panel->property("chosen").toInt(), -1);
        QTRY_VERIFY(!handles->isVisible());
        backend.undo();
        QTRY_COMPARE(panel->property("chosen").toInt(), 0);

        // The tabs are a page tab list, as TabBar's were, and Left and Right move between them.
        const auto evaluate = [](QQuickItem *on, const QString &expression) {
            QQmlExpression read(qmlContext(on), on, expression);
            return read.evaluate();
        };
        auto *strip = item(window->contentItem(), "toolStrip");
        auto *masksTool = item(window->contentItem(), "masksTool");
        QCOMPARE(evaluate(strip, "Accessible.role").toInt(), int(QAccessible::ToolBar));
        QVERIFY(masksTool->property("checked").toBool());
        QVERIFY(!item(window->contentItem(), "developSection")->isVisible());
        // The tool's button opens and closes it by keyboard, Retouch takes its place, and Done or a
        // section's key goes back to the sections.
        masksTool->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE(tabs->property("showing").toString(), QString("develop"));
        QVERIFY(!masksTool->property("checked").toBool() && !panel->isVisible());
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE(tabs->property("showing").toString(), QString("masks"));
        auto *retouchTool = item(window->contentItem(), "retouchTool");
        retouchTool->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE(tabs->property("showing").toString(), QString("retouch"));
        QVERIFY(retouchTool->property("checked").toBool() && !masksTool->property("checked").toBool());
        QVERIFY(QMetaObject::invokeMethod(item(window->contentItem(), "closeTool"), "clicked"));
        QTRY_COMPARE(tabs->property("showing").toString(), QString("develop"));
        QVERIFY(!retouchTool->property("checked").toBool());
        showPanel(tabs, "masks");
        window->contentItem()->forceActiveFocus();
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join("\n")));
        QTRY_VERIFY(!backend.catalogSaving());
    }

    void masksToolPaintsWithTheBrush() {
        // Issue #22, slice 2: Add brush, a stroke painted with the mouse (one undo step), its outline
        // following the pointer, Erase, Size from the slider and [ and ], undo and reset.
        QTemporaryDir dir;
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
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window && QTest::qWaitForWindowExposed(window));
        window->resize(1160, 1400);
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        QImage photo(300, 200, QImage::Format_RGB32);
        for (int y = 0; y < 200; ++y)
            for (int x = 0; x < 300; ++x)
                photo.setPixel(x, y, qRgb(80 + x / 5, 90, 100));
        const auto path = dir.filePath("photo.png");
        QVERIFY(photo.save(path));
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(path)});
        QTRY_VERIFY(backend.sourceReady() && !backend.catalogSaving());

        auto *tabs = item(window->contentItem(), "adjustmentPanel");
        auto *panel = item(window->contentItem(), "maskPanel");
        auto *handles = item(window->contentItem(), "maskHandles");
        QVERIFY(tabs && panel && handles);
        showPanel(tabs, "masks");
        QTRY_VERIFY(panel->isVisible());
        auto *addBrush = item(window->contentItem(), "addBrushMask");
        QVERIFY(addBrush && addBrush->isVisible() && addBrush->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(addBrush, "clicked"));
        QCOMPARE(backend.masks().size(), 1);
        QCOMPARE(backend.masks()[0].toMap().value("kind").toString(), QString("brush"));
        QTRY_VERIFY(panel->property("brushChosen").toBool());
        auto *area = item(window->contentItem(), "brushArea");
        QTRY_VERIFY(area && area->isVisible() && handles->isVisible());
        QVERIFY(!item(window->contentItem(), "maskFeather")->isVisible());
        QVERIFY(item(window->contentItem(), "brushFlow")->isVisible());
        auto *local = item(window->contentItem(), "maskLocal0");
        local->setProperty("value", 60);
        QVERIFY(QMetaObject::invokeMethod(local, "moved"));
        backend.finishAdjustment();
        const QImage before = backend.preview();

        // The outline follows the pointer: round it, the brush's radius across.
        const auto at = [&](double x, double y) {
            return handles->mapToScene(QPointF(x * handles->width(), y * handles->height())).toPoint();
        };
        QTest::mouseMove(window, at(0.3, 0.5));
        QTRY_COMPARE(handles->property("brushOutline").toList().size(), 49);
        const double radius = panel->property("brushRadius").toDouble();
        QCOMPARE(radius, 0.05);
        const QPointF first = handles->property("brushOutline").toList()[0].toPointF();
        const double half = 0.5 * std::hypot(handles->width(), handles->height());
        QVERIFY2(std::abs(std::hypot((first.x() - 0.3) * handles->width(), (first.y() - 0.5) * handles->height()) -
                          radius * half) < 1.5,
                 qPrintable(QString("%1,%2").arg(first.x()).arg(first.y())));

        // A stroke across the middle: one step, painted as it is drawn.
        const int steps = backend.historySteps().size();
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, at(0.3, 0.5));
        for (int i = 1; i <= 10; ++i)
            QTest::mouseMove(window, at(0.3 + 0.04 * i, 0.5));
        QVERIFY(backend.preview() != before);
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, at(0.7, 0.5));
        QTRY_COMPARE(backend.historySteps().size(), steps + 1);
        QCOMPARE(backend.masks()[0].toMap().value("strokes").toInt(), 1);
        const QImage painted = backend.preview();
        const QPoint middle(painted.width() / 2, painted.height() / 2);
        QVERIFY(qGreen(painted.pixel(middle)) > qGreen(before.pixel(middle)) + 20);
        QCOMPARE(painted.pixel(painted.width() / 2, painted.height() / 10), before.pixel(painted.width() / 2, painted.height() / 10));

        // Erase over its middle.
        QVERIFY(scrollIntoView(item(window->contentItem(), "brushErase")));
        QTRY_VERIFY(!QQuickTest::qIsPolishScheduled(window));
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          item(window->contentItem(), "brushErase")->mapToScene(QPointF(10, 10)).toPoint());
        QTRY_VERIFY(panel->property("brushErase").toBool());
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, at(0.5, 0.3));
        for (int i = 1; i <= 8; ++i)
            QTest::mouseMove(window, at(0.5, 0.3 + 0.05 * i));
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, at(0.5, 0.7));
        QTRY_COMPARE(backend.historySteps().size(), steps + 2);
        QTRY_COMPARE(backend.preview().pixel(middle), before.pixel(middle));

        // Undo takes the erase away, then the stroke; redo brings the stroke back.
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(backend.preview(), painted);
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(backend.masks()[0].toMap().value("strokes").toInt(), 0);
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_COMPARE(backend.preview(), painted);

        // A drag taken away mid-stroke (review of #213), as when another window or a popup takes the
        // mouse: the stroke ends there, one undo step, and the rest of the drag paints nothing.
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          item(window->contentItem(), "brushPaint")->mapToScene(QPointF(10, 10)).toPoint());
        QTRY_VERIFY(!panel->property("brushErase").toBool());
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, at(0.3, 0.2));
        for (int i = 1; i <= 4; ++i)
            QTest::mouseMove(window, at(0.3 + 0.05 * i, 0.2));
        QVERIFY(area->property("pressed").toBool());
        area->ungrabMouse();
        QTRY_VERIFY(!area->property("pressed").toBool());
        QCOMPARE(backend.masks()[0].toMap().value("strokes").toInt(), 2);
        QCOMPARE(backend.extendBrushStroke(0.9, 0.9), -1);
        const QImage canceled = backend.preview();
        for (int i = 5; i <= 8; ++i)
            QTest::mouseMove(window, at(0.3 + 0.05 * i, 0.2));
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, at(0.7, 0.2));
        QCOMPARE(backend.preview(), canceled);
        QCOMPARE(backend.masks()[0].toMap().value("strokes").toInt(), 2);
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(backend.masks()[0].toMap().value("strokes").toInt(), 1);
        QTRY_COMPARE(backend.preview(), painted);

        // Size: the slider, and [ and ] on the Masks tab with a brush chosen.
        auto *size = item(window->contentItem(), "brushSize");
        QVERIFY(size);
        QCOMPARE(size->property("value").toInt(), 20);
        QTest::keyClick(window, Qt::Key_BracketRight);
        QTRY_COMPARE(panel->property("brushSize").toInt(), 25);
        QTest::keyClick(window, Qt::Key_BracketLeft);
        QTest::keyClick(window, Qt::Key_BracketLeft);
        QTRY_COMPARE(panel->property("brushSize").toInt(), 16);
        QCOMPARE(size->property("value").toInt(), 16);
        size->setProperty("value", 40);
        QVERIFY(QMetaObject::invokeMethod(size, "moved"));
        QCOMPARE(panel->property("brushRadius").toDouble(), 0.1);
        // Off the Masks tab, [ and ] leave the brush alone.
        showPanel(tabs, "develop");
        QTRY_VERIFY(!area->isVisible());
        QTest::keyClick(window, Qt::Key_BracketRight);
        QCOMPARE(panel->property("brushSize").toInt(), 40);
        showPanel(tabs, "masks");
        QTRY_VERIFY(area->isVisible());

        // Reset (all edits) takes the mask; undo brings it back with its stroke.
        backend.reset();
        QTRY_COMPARE(backend.masks().size(), 0);
        QTRY_VERIFY(!area->isVisible());
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(backend.masks().size(), 1);
        QTRY_COMPARE(backend.preview(), painted);
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join("\n")));
        QTRY_VERIFY(!backend.catalogSaving());
    }

    void masksToolPicksColorsAndRanges() {
        // Issue #22, slice 3: Add luminance and its sliders, Low held below High; Add color, a click
        // on the photo picking a color, Shift-click adding one, a sample removed, and Amount.
        QTemporaryDir dir;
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
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window && QTest::qWaitForWindowExposed(window));
        window->resize(1160, 1400);
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        // Red on the left half, blue on the right, a gray band below.
        QImage photo(300, 200, QImage::Format_RGB32);
        for (int y = 0; y < 200; ++y)
            for (int x = 0; x < 300; ++x)
                photo.setPixel(x, y, y >= 150 ? qRgb(120, 120, 120) : x < 150 ? qRgb(210, 40, 40) : qRgb(40, 60, 210));
        const auto path = dir.filePath("photo.png");
        QVERIFY(photo.save(path));
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(path)});
        QTRY_VERIFY(backend.sourceReady() && !backend.catalogSaving());

        auto *tabs = item(window->contentItem(), "adjustmentPanel");
        auto *panel = item(window->contentItem(), "maskPanel");
        auto *handles = item(window->contentItem(), "maskHandles");
        QVERIFY(tabs && panel && handles);
        showPanel(tabs, "masks");
        QTRY_VERIFY(panel->isVisible());

        // Luminance: Low and High, each end's smoothness.
        auto *addLuminance = item(window->contentItem(), "addLuminanceMask");
        QVERIFY(addLuminance && addLuminance->isVisible() && addLuminance->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(addLuminance, "clicked"));
        QCOMPARE(backend.masks().size(), 1);
        QCOMPARE(backend.masks()[0].toMap().value("kind").toString(), QString("luminance"));
        QTRY_VERIFY(panel->property("luminanceChosen").toBool());
        QTRY_VERIFY(item(window->contentItem(), "maskLow") && item(window->contentItem(), "maskLow")->isVisible());
        QVERIFY(!item(window->contentItem(), "maskFeather")->isVisible());
        QVERIFY(!item(window->contentItem(), "brushArea")->isVisible());
        QVERIFY(!item(window->contentItem(), "sampleArea")->isVisible());
        auto *low = item(window->contentItem(), "maskLow");
        auto *high = item(window->contentItem(), "maskHigh");
        QCOMPARE(low->property("value").toInt(), 50);
        low->setProperty("value", 70);
        QVERIFY(QMetaObject::invokeMethod(low, "moved"));
        QCOMPARE(backend.masks()[0].toMap().value("low").toInt(), 70);
        QTRY_COMPARE(item(window->contentItem(), "maskLowValue")->property("text").toString(), QString("70"));
        // High can't go below Low, nor Low above High.
        QTRY_COMPARE(high->property("from").toInt(), 70);
        QCOMPARE(low->property("to").toInt(), 100);
        high->setProperty("value", 90);
        QVERIFY(QMetaObject::invokeMethod(high, "moved"));
        QTRY_COMPARE(low->property("to").toInt(), 90);
        auto *smoothness = item(window->contentItem(), "maskHighSmoothness");
        smoothness->setProperty("value", 5);
        QVERIFY(QMetaObject::invokeMethod(smoothness, "moved"));
        const auto range = backend.masks()[0].toMap();
        QCOMPARE(range.value("high").toInt(), 90);
        QCOMPARE(range.value("highSmoothness").toInt(), 5);
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(backend.masks()[0].toMap().value("highSmoothness").toInt(), 25);
        QTRY_COMPARE(smoothness->property("value").toInt(), 25);

        // Color: picked by clicking the photo.
        auto *addColor = item(window->contentItem(), "addColorMask");
        QVERIFY(QMetaObject::invokeMethod(addColor, "clicked"));
        QCOMPARE(backend.masks().size(), 2);
        QTRY_VERIFY(panel->property("colorChosen").toBool());
        auto *sampling = item(window->contentItem(), "sampleArea");
        QTRY_VERIFY(sampling->isVisible());
        QTRY_VERIFY(!item(window->contentItem(), "maskLow") || !item(window->contentItem(), "maskLow")->isVisible());
        QTRY_COMPARE(item(window->contentItem(), "maskSampleCount")->property("text").toString(), QString("No color picked yet."));
        const auto at = [&](double x, double y) {
            return handles->mapToScene(QPointF(x * handles->width(), y * handles->height())).toPoint();
        };
        const auto samples = [&] { return backend.masks()[1].toMap().value("samples").toList(); };
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, at(0.25, 0.3));
        QTRY_COMPARE(samples().size(), 1);
        QVERIFY(samples()[0].toMap().value("a").toDouble() > 40);
        QTRY_VERIFY(item(window->contentItem(), "maskSample0"));
        QCOMPARE(item(window->contentItem(), "maskSample0")->property("color").value<QColor>(),
                 samples()[0].toMap().value("color").value<QColor>());
        QTest::mouseClick(window, Qt::LeftButton, Qt::ShiftModifier, at(0.75, 0.3));
        QTRY_COMPARE(samples().size(), 2);
        QVERIFY(samples()[1].toMap().value("b").toDouble() < -40);
        QTRY_COMPARE(item(window->contentItem(), "maskSampleCount")->property("text").toString(), QString("2 of 5 colors"));
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, at(0.75, 0.3));
        QTRY_COMPARE(samples().size(), 1);
        QVERIFY(samples()[0].toMap().value("b").toDouble() < -40);
        // Undo brings both back; Remove takes one.
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(samples().size(), 2);
        auto *remove = item(window->contentItem(), "removeSample0");
        QTRY_VERIFY(remove && remove->isVisible());
        QVERIFY(QMetaObject::invokeMethod(remove, "clicked"));
        QTRY_COMPARE(samples().size(), 1);
        QVERIFY(samples()[0].toMap().value("b").toDouble() < -40);
        // Amount.
        auto *amount = item(window->contentItem(), "maskAmount");
        QVERIFY(amount && amount->isVisible());
        amount->setProperty("value", 75);
        QVERIFY(QMetaObject::invokeMethod(amount, "moved"));
        QCOMPARE(backend.masks()[1].toMap().value("amount").toInt(), 75);
        // With a local adjustment the blue side changes and the red doesn't.
        const QImage before = backend.preview();
        auto *local = item(window->contentItem(), "maskLocal0");
        local->setProperty("value", 60);
        QVERIFY(QMetaObject::invokeMethod(local, "moved"));
        const QImage after = backend.preview();
        QVERIFY(qBlue(after.pixel(after.width() * 3 / 4, after.height() / 3)) >
                qBlue(before.pixel(before.width() * 3 / 4, before.height() / 3)) + 10);
        QCOMPARE(after.pixel(after.width() / 4, after.height() / 3), before.pixel(before.width() / 4, before.height() / 3));
        // Off the Masks tab, a click on the photo picks nothing.
        showPanel(tabs, "develop");
        QTRY_VERIFY(!sampling->isVisible());
        QTest::mouseClick(window, Qt::LeftButton, Qt::ShiftModifier, at(0.25, 0.3));
        QCOMPARE(samples().size(), 1);
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join("\n")));
        QTRY_VERIFY(!backend.catalogSaving());
    }

    void retouchToolPlacesAndEditsSpots() {
        // Issue #24: on the Retouch tab a click on the photo heals the dust there with a source found
        // nearby; the source and the spot drag, [ and ] size it, Heal or Clone, the sliders, and
        // Delete change it, each one undo step; the controls have accessible names.
        QTemporaryDir dir;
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
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window && QTest::qWaitForWindowExposed(window));
        window->resize(1160, 1400);
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        // A grainy gray with a speck of dust at a quarter of each side.
        QImage photo(600, 400, QImage::Format_RGB32);
        for (int y = 0; y < 400; ++y)
            for (int x = 0; x < 600; ++x) {
                const int tone = 120 + int((x * 7 + y * 13) % 9) - 4;
                photo.setPixel(x, y, std::hypot(x + 0.5 - 150, y + 0.5 - 100) < 4 ? qRgb(10, 10, 10) : qRgb(tone, tone, tone));
            }
        const auto path = dir.filePath("photo.png");
        QVERIFY(photo.save(path));
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(path)});
        QTRY_VERIFY(backend.sourceReady() && !backend.catalogSaving());
        const auto dusty = [](const QImage &image) {
            const QImage rgb = image.convertToFormat(QImage::Format_RGB32);
            for (int y = 0; y < rgb.height(); ++y)
                for (int x = 0; x < rgb.width(); ++x)
                    if (qRed(rgb.pixel(x, y)) < 60)
                        return true;
            return false;
        };
        QVERIFY(dusty(backend.preview()));

        auto *panel = item(window->contentItem(), "retouchPanel");
        auto *overlay = item(window->contentItem(), "retouchOverlay");
        QVERIFY(panel && overlay && !panel->isVisible() && !overlay->isVisible());
        const auto center = [&](QQuickItem *on) { return on->mapToScene(QPointF(on->width() / 2, on->height() / 2)).toPoint(); };
        const auto click = [&](const QString &name) {
            QQuickItem *button = nullptr;
            [&] {
                QTRY_VERIFY(!QQuickTest::qIsPolishScheduled(window) && (button = item(window->contentItem(), name)) &&
                            button->isVisible() && button->isEnabled() &&
                            QRect(QPoint(0, 0), window->size()).contains(center(button)));
            }();
            if (button)
                QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center(button));
            return button != nullptr;
        };
        QVERIFY(click("retouchTool"));
        QTRY_VERIFY(panel->isVisible() && overlay->isVisible() && overlay->width() > 0);
        QTRY_VERIFY(!QQuickTest::qIsPolishScheduled(window));
        const auto at = [&](double x, double y) {
            return overlay->mapToScene(QPointF(x * overlay->width(), y * overlay->height())).toPoint();
        };
        const auto drag = [&](QQuickItem *handle, QPoint to) {
            const QPoint from = center(handle);
            QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, from);
            for (int i = 1; i <= 8; ++i)
                QTest::mouseMove(window, from + (to - from) * i / 8);
            QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, to);
        };
        const auto spot = [&] { return backend.spots()[0].toMap(); };
        const auto shape = [&] { return backend.spotShapes()[0].toMap(); };
        const auto near = [](QPointF p, QPointF q, double tolerance) {
            return std::hypot(p.x() - q.x(), p.y() - q.y()) < tolerance;
        };
        QCOMPARE(item(window->contentItem(), "spotCount")->property("text").toString(), QString("No spots yet."));

        // A click on the dust heals it.
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, at(0.25, 0.25));
        QTRY_COMPARE(backend.spots().size(), 1);
        QCOMPARE(backend.historySteps().size(), 2);
        QCOMPARE(spot().value("type").toString(), QString("heal"));
        QCOMPARE(spot().value("size").toDouble(), 0.02);
        QTRY_COMPARE(panel->property("chosen").toInt(), 0);
        QCOMPARE(item(window->contentItem(), "spotCount")->property("text").toString(), QString("Spot 1 of 1"));
        QVERIFY(near(shape().value("target").toPointF(), {0.25, 0.25}, 0.01));
        QTRY_VERIFY(!dusty(backend.preview()));

        // Dragging the source moves it, one step; Ctrl+Z and Ctrl+Shift+Z undo and redo it.
        auto *source = item(window->contentItem(), "spotSource");
        QTRY_VERIFY(source && source->isVisible() && !QQuickTest::qIsPolishScheduled(window));
        const QPointF found = shape().value("source").toPointF();
        drag(source, at(0.7, 0.7));
        QTRY_VERIFY(near(shape().value("source").toPointF(), {0.7, 0.7}, 0.02));
        QCOMPARE(backend.historySteps().size(), 3);
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_VERIFY(near(shape().value("source").toPointF(), found, 1e-6));
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_VERIFY(near(shape().value("source").toPointF(), {0.7, 0.7}, 0.02));
        // Dragging the spot moves it, and the dust shows again.
        QTRY_VERIFY(!QQuickTest::qIsPolishScheduled(window));
        drag(item(window->contentItem(), "spotTarget0"), at(0.5, 0.6));
        QTRY_VERIFY(near(shape().value("target").toPointF(), {0.5, 0.6}, 0.02));
        QCOMPARE(backend.historySteps().size(), 4);
        QTRY_VERIFY(dusty(backend.preview()));
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_VERIFY(!dusty(backend.preview()));

        // ] and [: a quarter larger and smaller, one step each.
        QTest::keyClick(window, Qt::Key_BracketRight);
        QTRY_COMPARE(spot().value("size").toDouble(), 0.025);
        QCOMPARE(item(window->contentItem(), "spotSizeValue")->property("text").toString(), QString("25"));
        QTest::keyClick(window, Qt::Key_BracketLeft);
        QTRY_COMPARE(spot().value("size").toDouble(), 0.02);
        QCOMPARE(backend.historySteps().size(), 5);
        // Clone, and the opacity and feather sliders.
        QVERIFY(click("spotClone"));
        QTRY_COMPARE(spot().value("type").toString(), QString("clone"));
        QVERIFY(item(window->contentItem(), "spotClone")->property("checked").toBool());
        QVERIFY(!item(window->contentItem(), "spotHeal")->property("checked").toBool());
        for (const QString name : {"spotOpacity", "spotFeather"}) {
            auto *slider = item(window->contentItem(), name);
            slider->setProperty("value", 40);
            QVERIFY(QMetaObject::invokeMethod(slider, "moved"));
        }
        backend.finishAdjustment();
        QCOMPARE(spot().value("opacity").toInt(), 40);
        QCOMPARE(spot().value("feather").toInt(), 40);
        QCOMPARE(backend.historySteps().size(), 8);
        // The next spot is placed with them; choosing the first shows its settings again.
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, at(0.8, 0.8));
        QTRY_COMPARE(backend.spots().size(), 2);
        QCOMPARE(backend.spots()[1].toMap(), (QVariantMap{{"type", "clone"}, {"size", 0.02}, {"feather", 40}, {"opacity", 40}}));
        QTRY_COMPARE(panel->property("chosen").toInt(), 1);
        QCOMPARE(item(window->contentItem(), "spotCount")->property("text").toString(), QString("Spot 2 of 2"));
        // Delete deletes the chosen spot; undo brings it back.
        QTest::keyClick(window, Qt::Key_Delete);
        QTRY_COMPARE(backend.spots().size(), 1);
        QTRY_COMPARE(panel->property("chosen").toInt(), 0);
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(backend.spots().size(), 2);
        QVERIFY(click("deleteSpot"));
        QTRY_COMPARE(backend.spots().size(), 1);
        // A press dragged on the photo, past the drag distance, places nothing.
        QTRY_VERIFY(!QQuickTest::qIsPolishScheduled(window));
        const auto steps = backend.historySteps().size();
        {
            const QPoint from = at(0.6, 0.3), to = at(0.68, 0.36);
            QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, from);
            for (int i = 1; i <= 8; ++i)
                QTest::mouseMove(window, from + (to - from) * i / 8);
            QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, to);
        }
        QTest::qWait(50);
        QCOMPARE(backend.spots().size(), 1);
        QCOMPARE(backend.historySteps().size(), steps);
        // The original (Space) hides the spots, and [ ] and Delete don't reach them there.
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_VERIFY(!overlay->isVisible());
        QTest::keyClick(window, Qt::Key_BracketRight);
        QTest::keyClick(window, Qt::Key_Delete);
        QCOMPARE(backend.spots().size(), 1);
        QCOMPARE(spot().value("size").toDouble(), 0.02);
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_VERIFY(overlay->isVisible());

        // Accessible names.
        const auto accessibleName = [](QQuickItem *on) {
            QQmlExpression read(qmlContext(on), on, "Accessible.name");
            return read.evaluate().toString();
        };
        QCOMPARE(accessibleName(item(window->contentItem(), "spotHeal")), QString("Heal: match the surroundings"));
        QCOMPARE(accessibleName(item(window->contentItem(), "spotClone")), QString("Clone: copy the source"));
        QCOMPARE(accessibleName(item(window->contentItem(), "spotSize")), QString("Spot size"));
        QCOMPARE(accessibleName(item(window->contentItem(), "spotFeather")), QString("Spot feather"));
        QCOMPARE(accessibleName(item(window->contentItem(), "spotOpacity")), QString("Spot opacity"));
        QCOMPARE(accessibleName(item(window->contentItem(), "deleteSpot")), QString("Delete spot"));
        QTRY_VERIFY(item(window->contentItem(), "spotTarget0") && item(window->contentItem(), "spotSource"));
        QCOMPARE(accessibleName(item(window->contentItem(), "spotTarget0")), QString("Spot 1"));
        QCOMPARE(accessibleName(item(window->contentItem(), "spotSource")), QString("Source of spot 1"));
        // Another tab hides the spots; the Masks tab's [ ] don't reach them.
        QVERIFY(click("masksTool"));
        QTRY_VERIFY(!overlay->isVisible());
        QTest::keyClick(window, Qt::Key_BracketRight);
        QTest::keyClick(window, Qt::Key_Delete);
        QCOMPARE(backend.spots().size(), 1);
        QCOMPARE(spot().value("size").toDouble(), 0.02);
        QTRY_VERIFY(!backend.catalogSaving());
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
    }

    void photoHandlesTakeTheKeyboard() {
        // Follow-up of issues #22 and #24: the spot and mask handles take the focus by Tab while they
        // can be edited, show it, and the arrow keys move the focused one a pixel as shown (ten with
        // Shift), each press one undo step. Focusing a spot chooses it, so Delete acts on it.
        QTemporaryDir dir;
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
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window && QTest::qWaitForWindowExposed(window));
        window->resize(1160, 1400);
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        // Larger than the window at 1:1, so the 1:1 view can show only part of it.
        QImage photo(3000, 2000, QImage::Format_RGB32);
        for (int y = 0; y < 2000; ++y)
            for (int x = 0; x < 3000; ++x)
                photo.setPixel(x, y, qRgb(80 + x / 50, 90 + y / 50, 100));
        const auto path = dir.filePath("photo.png");
        QVERIFY(photo.save(path));
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(path)});
        QTRY_VERIFY(backend.sourceReady() && !backend.catalogSaving());

        const auto accessibleName = [](QQuickItem *on) {
            QQmlExpression read(qmlContext(on), on, "Accessible.name");
            return read.evaluate().toString();
        };
        const auto ringShown = [](QQuickItem *handle) {
            for (auto *child : handle->childItems())
                if (child->objectName() == "focusRing")
                    return child->isVisible();
            return false;
        };
        const auto near = [](QPointF p, QPointF q, double tolerance) {
            return std::hypot(p.x() - q.x(), p.y() - q.y()) < tolerance;
        };
        auto *tabs = item(window->contentItem(), "adjustmentPanel");
        auto *panel = item(window->contentItem(), "retouchPanel");
        auto *overlay = item(window->contentItem(), "retouchOverlay");
        QVERIFY(tabs && panel && overlay);
        QVERIFY(QMetaObject::invokeMethod(item(window->contentItem(), "retouchTool"), "clicked"));
        QTRY_VERIFY(panel->isVisible() && overlay->isVisible() && overlay->width() > 0);
        QTRY_VERIFY(!QQuickTest::qIsPolishScheduled(window));
        const auto at = [&](double x, double y) {
            return overlay->mapToScene(QPointF(x * overlay->width(), y * overlay->height())).toPoint();
        };
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, at(0.25, 0.25));
        QTRY_COMPARE(backend.spots().size(), 1);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, at(0.6, 0.6));
        QTRY_COMPARE(backend.spots().size(), 2);
        QTRY_COMPARE(panel->property("chosen").toInt(), 1);
        const auto target = [&](int i) { return backend.spotShapes()[i].toMap().value("target").toPointF(); };

        // Focusing the first spot chooses it and shows the ring; Tab goes to its source, then to the
        // second spot and its source, and Shift+Tab back.
        QQuickItem *first = nullptr, *second = nullptr;
        QTRY_VERIFY((first = item(overlay, "spotTarget0")) && (second = item(overlay, "spotTarget1")));
        QVERIFY(first->activeFocusOnTab() && second->activeFocusOnTab());
        first->forceActiveFocus(Qt::TabFocusReason);
        QTRY_COMPARE(panel->property("chosen").toInt(), 0);
        QVERIFY(ringShown(first) && !ringShown(second));
        QTest::keyClick(window, Qt::Key_Tab);
        QTRY_VERIFY(window->activeFocusItem() && window->activeFocusItem()->objectName() == "spotSource");
        QCOMPARE(accessibleName(window->activeFocusItem()), QString("Source of spot 1"));
        QCOMPARE(panel->property("chosen").toInt(), 0);
        QTest::keyClick(window, Qt::Key_Tab);
        QCOMPARE(window->activeFocusItem(), second);
        QTRY_COMPARE(panel->property("chosen").toInt(), 1);
        QVERIFY(ringShown(second) && !ringShown(first));
        QTest::keyClick(window, Qt::Key_Tab);
        QTRY_VERIFY(window->activeFocusItem() && window->activeFocusItem()->objectName() == "spotSource");
        QCOMPARE(accessibleName(window->activeFocusItem()), QString("Source of spot 2"));
        QTest::keyClick(window, Qt::Key_Tab, Qt::ShiftModifier);
        QCOMPARE(window->activeFocusItem(), second);
        // Shift+Tab is the exact reverse: from the second spot to the first's source, then its circle.
        QTest::keyClick(window, Qt::Key_Tab, Qt::ShiftModifier);
        QTRY_VERIFY(window->activeFocusItem() && window->activeFocusItem()->objectName() == "spotSource");
        QCOMPARE(accessibleName(window->activeFocusItem()), QString("Source of spot 1"));
        QCOMPARE(panel->property("chosen").toInt(), 0);
        QTest::keyClick(window, Qt::Key_Backtab, Qt::ShiftModifier);
        QCOMPARE(window->activeFocusItem(), first);
        // Past the last source Tab leaves the spots; with the first spot chosen by the mouse,
        // Shift+Tab from there comes back in at the last spot, not the chosen one's source.
        second->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyClick(window, Qt::Key_Tab);
        QTRY_VERIFY(window->activeFocusItem() && window->activeFocusItem()->objectName() == "spotSource");
        QTest::keyClick(window, Qt::Key_Tab);
        QQuickItem *after = window->activeFocusItem();
        QVERIFY(after && !after->property("spotHandle").toBool());
        QCOMPARE(after, second->nextItemInFocusChain(true));
        QTRY_VERIFY(!QQuickTest::qIsPolishScheduled(window));
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          first->mapToScene(QPointF(first->width() / 2, first->height() / 2)).toPoint());
        QTRY_COMPARE(panel->property("chosen").toInt(), 0);
        QCOMPARE(window->activeFocusItem(), after);
        QTest::keyClick(window, Qt::Key_Tab, Qt::ShiftModifier);
        QCOMPARE(window->activeFocusItem(), second);
        QTRY_COMPARE(panel->property("chosen").toInt(), 1);
        // Ctrl+Tab is left to the window.
        QTest::keyClick(window, Qt::Key_Tab, Qt::ControlModifier);
        QVERIFY(window->activeFocusItem() != item(overlay, "spotSource"));
        second->forceActiveFocus(Qt::TabFocusReason);
        QTRY_COMPARE(panel->property("chosen").toInt(), 1);
        // A spot chosen by the mouse takes the focus off the handles, so no ring marks another spot.
        QTRY_VERIFY(!QQuickTest::qIsPolishScheduled(window));
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          first->mapToScene(QPointF(first->width() / 2, first->height() / 2)).toPoint());
        QTRY_COMPARE(panel->property("chosen").toInt(), 0);
        QVERIFY(!second->hasActiveFocus() && !ringShown(second));
        // Only the chosen spot's source is a handle.
        QVERIFY(item(overlay, "spotSourceOf1") && !item(overlay, "spotSourceOf1")->isVisible());
        second->forceActiveFocus(Qt::TabFocusReason);
        QTRY_COMPARE(panel->property("chosen").toInt(), 1);

        // Right moves it a pixel, Shift+Down ten, each one step; Ctrl+Z undoes one.
        int steps = backend.historySteps().size();
        const QPointF was = target(1);
        QTest::keyClick(window, Qt::Key_Right);
        QTRY_VERIFY(near(target(1), was + QPointF(1 / overlay->width(), 0), 0.2 / overlay->width()));
        QCOMPARE(backend.historySteps().size(), steps + 1);
        QTest::keyClick(window, Qt::Key_Down, Qt::ShiftModifier);
        QTRY_VERIFY(near(target(1), was + QPointF(1 / overlay->width(), 10 / overlay->height()), 0.2 / overlay->width()));
        QCOMPARE(backend.historySteps().size(), steps + 2);
        QCOMPARE(target(0), backend.spotShapes()[0].toMap().value("target").toPointF());
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_VERIFY(near(target(1), was + QPointF(1 / overlay->width(), 0), 0.2 / overlay->width()));
        // The chosen spot's source moves the same way, not the spot.
        QQuickItem *source = nullptr;
        QTRY_VERIFY((source = item(overlay, "spotSource")) && source->isVisible());
        // Reached only from its circle, not by the window's focus chain.
        QVERIFY(!source->activeFocusOnTab());
        source->forceActiveFocus(Qt::TabFocusReason);
        const QPointF spotAt = target(1), sourceWas = backend.spotShapes()[1].toMap().value("source").toPointF();
        QTest::keyClick(window, Qt::Key_Left);
        QTRY_VERIFY(near(backend.spotShapes()[1].toMap().value("source").toPointF(),
                         sourceWas - QPointF(1 / overlay->width(), 0), 0.2 / overlay->width()));
        QCOMPARE(target(1), spotAt);
        QCOMPARE(panel->property("chosen").toInt(), 1);
        // Delete, from a focused spot, deletes it.
        second->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyClick(window, Qt::Key_Delete);
        QTRY_COMPARE(backend.spots().size(), 1);
        // On Original the handles are hidden and out of the Tab order, and the arrows move nothing.
        // (The handles are made again when the count changes.)
        QTRY_VERIFY((first = item(overlay, "spotTarget0")) && first->isVisible());
        first->forceActiveFocus(Qt::TabFocusReason);
        const QPointer<QQuickItem> focused = first;
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_VERIFY(!overlay->isVisible());
        QTRY_VERIFY(!focused || (!focused->hasActiveFocus() && !focused->isVisible()));
        steps = backend.historySteps().size();
        QTest::keyClick(window, Qt::Key_Right);
        QTest::qWait(50);
        QCOMPARE(backend.historySteps().size(), steps);
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_VERIFY(overlay->isVisible());

        // The chosen spot doesn't cover a later one inside it: a click on the later one chooses it.
        window->contentItem()->forceActiveFocus();
        QTRY_VERIFY(!QQuickTest::qIsPolishScheduled(window));
        {
            const QPointF big = target(0);
            const QPoint beside = overlay->mapToScene(QPointF(big.x() * overlay->width() + 30, big.y() * overlay->height())).toPoint();
            QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, beside);
            QTRY_COMPARE(backend.spots().size(), 2);
            QTRY_COMPARE(panel->property("chosen").toInt(), 1);
            // The sources (above every circle) out of the way.
            backend.moveSpot(0, true, 0.1, 0.9);
            backend.moveSpot(1, true, 0.9, 0.9);
            backend.finishAdjustment();
            QTRY_VERIFY(!QQuickTest::qIsPolishScheduled(window));
            QQuickItem *bigHandle = nullptr;
            QTRY_VERIFY((bigHandle = item(overlay, "spotTarget0")) && bigHandle->isVisible());
            QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                              bigHandle->mapToScene(QPointF(bigHandle->width() / 2, bigHandle->height() / 2)).toPoint());
            QTRY_COMPARE(panel->property("chosen").toInt(), 0);
            for (int i = 0; i < 8; ++i)
                QTest::keyClick(window, Qt::Key_BracketRight);
            QTRY_VERIFY(!QQuickTest::qIsPolishScheduled(window));
            QTRY_VERIFY(QRectF(bigHandle->mapToScene(QPointF(0, 0)), bigHandle->size()).contains(QPointF(beside)));
            QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, beside);
            QTRY_COMPARE(panel->property("chosen").toInt(), 1);
            QTest::keyClick(window, Qt::Key_Delete);
            QTRY_COMPARE(backend.spots().size(), 1);
        }

        // At 1:1 the view pans to show a handle the keyboard reaches outside it.
        auto *viewport = item(window->contentItem(), "detailViewport");
        auto *detail = item(window->contentItem(), "detailRetouchOverlay");
        QVERIFY(viewport && detail);
        QVERIFY(QMetaObject::invokeMethod(item(window->contentItem(), "detailZoom"), "clicked"));
        QTRY_VERIFY(viewport->isVisible() && detail->isVisible() && !QQuickTest::qIsPolishScheduled(window));
        QQuickItem *far = nullptr;
        QTRY_VERIFY((far = item(detail, "spotTarget0")) && far->isVisible());
        const auto shownInside = [&](QQuickItem *handle) {
            return QRectF(0, 0, detail->width(), detail->height())
                .contains(handle->mapToItem(detail, QPointF(handle->width() / 2, handle->height() / 2)));
        };
        QVERIFY2(!shownInside(far), "the spot at a quarter shows at 1:1 before it is focused");
        far->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY(shownInside(far));
        // A move there by the keyboard is a photo pixel at 1:1.
        const QPointF before = target(0);
        QTest::keyClick(window, Qt::Key_Right);
        QTRY_VERIFY(near(target(0), before + QPointF(1.0 / 3000, 0), 0.2 / 3000));
        QVERIFY(QMetaObject::invokeMethod(item(window->contentItem(), "detailZoom"), "clicked"));
        QTRY_VERIFY(!viewport->isVisible() && overlay->isVisible());

        // Masks: a radial mask's handles are named, take the focus, and move by the arrows.
        window->contentItem()->forceActiveFocus();
        QVERIFY(QMetaObject::invokeMethod(item(window->contentItem(), "masksTool"), "clicked"));
        auto *handles = item(window->contentItem(), "maskHandles");
        QTRY_VERIFY(handles && item(window->contentItem(), "maskPanel")->isVisible());
        QVERIFY(QMetaObject::invokeMethod(item(window->contentItem(), "addRadialMask"), "clicked"));
        QQuickItem *center = nullptr, *widthHandle = nullptr, *heightHandle = nullptr;
        QTRY_VERIFY(handles->isVisible() && (center = item(handles, "maskHandle0")) && center->isVisible() &&
                    (widthHandle = item(handles, "maskHandle1")) && (heightHandle = item(handles, "maskHandle2")));
        QCOMPARE(accessibleName(center), QString("Mask center"));
        QCOMPARE(accessibleName(widthHandle), QString("Mask width"));
        QCOMPARE(accessibleName(heightHandle), QString("Mask height"));
        QVERIFY(center->activeFocusOnTab());
        center->forceActiveFocus(Qt::TabFocusReason);
        QVERIFY(ringShown(center));
        const auto handle = [&](int i) { return backend.maskShape(0).value("handles").toList()[i].toPointF(); };
        steps = backend.historySteps().size();
        const QPointF middle = handle(0);
        QTest::keyClick(window, Qt::Key_Left, Qt::ShiftModifier);
        QTRY_VERIFY(near(handle(0), middle - QPointF(10 / handles->width(), 0), 0.2 / handles->width()));
        QCOMPARE(backend.historySteps().size(), steps + 1);
        QTest::keyClick(window, Qt::Key_Up);
        QTRY_VERIFY(near(handle(0), middle - QPointF(10 / handles->width(), 1 / handles->height()), 0.2 / handles->width()));
        QCOMPARE(backend.historySteps().size(), steps + 2);
        // Tab reaches the width handle next.
        QTest::keyClick(window, Qt::Key_Tab);
        QCOMPARE(window->activeFocusItem(), widthHandle);
        // A linear mask's handles have their own names.
        window->contentItem()->forceActiveFocus();
        QVERIFY(QMetaObject::invokeMethod(item(window->contentItem(), "addLinearMask"), "clicked"));
        QTRY_COMPARE(accessibleName(item(handles, "maskHandle0")), QString("Gradient start"));
        QCOMPARE(accessibleName(item(handles, "maskHandle1")), QString("Gradient end"));
        QCOMPARE(accessibleName(item(handles, "maskHandle2")), QString("Gradient middle"));
        QTRY_VERIFY(!backend.catalogSaving());
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
    }

    void retouchToolCorrectsEyes() {
        // Issue #24, slice 3: Red eye and Pet eye are modes on the Retouch tab; a click places an eye
        // spot without a source, its own settings show and change it, each one step; the mode of the
        // other family leaves the chosen spot alone; [ ], Delete, and 1:1 work as for spots.
        QTemporaryDir dir;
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
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window && QTest::qWaitForWindowExposed(window));
        window->resize(1160, 1400);
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));
        const auto center = [&](QQuickItem *on) { return on->mapToScene(QPointF(on->width() / 2, on->height() / 2)).toPoint(); };
        const auto click = [&](const QString &name) {
            QQuickItem *button = nullptr;
            [&] {
                QTRY_VERIFY(!QQuickTest::qIsPolishScheduled(window) && (button = item(window->contentItem(), name)) &&
                            button->isVisible() && button->isEnabled() &&
                            QRect(QPoint(0, 0), window->size()).contains(center(button)));
            }();
            if (button)
                QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center(button));
            return button != nullptr;
        };

        QImage photo(600, 400, QImage::Format_RGB32);
        photo.fill(qRgb(200, 150, 120));
        for (const auto &[center, pupil] : {std::pair{QPointF(150, 100), qRgb(210, 40, 45)},
                                            std::pair{QPointF(450, 300), qRgb(60, 220, 120)}})
            for (int y = 0; y < 400; ++y)
                for (int x = 0; x < 600; ++x) {
                    const double d = std::hypot(x + 0.5 - center.x(), y + 0.5 - center.y());
                    if (d < 16)
                        photo.setPixel(x, y, d < 8 ? pupil : qRgb(110, 70, 40));
                }
        const auto path = dir.filePath("eyes.png");
        QVERIFY(photo.save(path));
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(path)});
        QTRY_VERIFY(backend.sourceReady() && !backend.catalogSaving());
        const auto neutralAt = [&](QPointF p) {
            const QImage preview = backend.preview();
            const QRgb c = preview.pixel(int(p.x() * preview.width()), int(p.y() * preview.height()));
            return std::abs(qRed(c) - qGreen(c)) <= 3 && std::abs(qRed(c) - qBlue(c)) <= 3 && qRed(c) < 60;
        };
        const auto shown = [&](const QString &name) {
            auto *found = item(window->contentItem(), name);
            return found && found->isVisible();
        };
        // The current step: a change after an undo replaces the steps undone.
        const auto steps = [&] { return backend.historyStep(); };
        auto *panel = item(window->contentItem(), "retouchPanel");
        QVERIFY(click("retouchTool"));
        QTRY_VERIFY(panel->isVisible());
        QVERIFY(shown("spotFeather") && !shown("spotPupil"));
        QVERIFY(click("spotRedEye"));
        QTRY_VERIFY(shown("spotPupil") && shown("spotDarken") && !shown("spotFeather") && !shown("spotOpacity"));
        QVERIFY(!shown("spotCatchlight"));
        QVERIFY(item(window->contentItem(), "spotRedEye")->property("checked").toBool());
        // A circle about the eye: 60 thousandths of a half diagonal is about 22 pixels.
        auto *sizeSlider = item(window->contentItem(), "spotSize");
        sizeSlider->setProperty("value", 60);
        QVERIFY(QMetaObject::invokeMethod(sizeSlider, "moved"));
        auto *overlay = item(window->contentItem(), "retouchOverlay");
        QTRY_VERIFY(overlay->isVisible() && !QQuickTest::qIsPolishScheduled(window));
        const auto at = [&](QPointF p) {
            return overlay->mapToScene(QPointF(p.x() * overlay->width(), p.y() * overlay->height())).toPoint();
        };
        const int start = steps();
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, at({0.25, 0.25}));
        QTRY_COMPARE(backend.spots().size(), 1);
        QCOMPARE(steps(), start + 1);
        QCOMPARE(backend.spots()[0].toMap().value("type").toString(), QString("redeye"));
        QCOMPARE(backend.spots()[0].toMap().value("size").toDouble(), 0.06);
        QCOMPARE(backend.spots()[0].toMap().value("pupil").toInt(), 80);
        QTRY_COMPARE(panel->property("chosen").toInt(), 0);
        QTRY_VERIFY(neutralAt({0.25, 0.25}));
        // No source handle; the circle's handle is named for its type.
        QTRY_VERIFY(!QQuickTest::qIsPolishScheduled(window));
        QVERIFY(!item(overlay, "spotSource")->isVisible());
        const auto accessibleName = [](QQuickItem *on) {
            QQmlExpression read(qmlContext(on), on, "Accessible.name");
            return read.evaluate().toString();
        };
        QTRY_VERIFY(item(overlay, "spotTarget0"));
        QCOMPARE(accessibleName(item(overlay, "spotTarget0")), QString("Red eye 1"));
        QCOMPARE(accessibleName(item(window->contentItem(), "spotRedEye")), QString("Red eye: neutralize a red pupil"));
        QCOMPARE(accessibleName(item(window->contentItem(), "spotPetEye")), QString("Pet eye: darken an animal's eyeshine"));
        QCOMPARE(accessibleName(item(window->contentItem(), "spotPupil")), QString("Spot pupil"));
        QCOMPARE(accessibleName(item(window->contentItem(), "spotDarken")), QString("Spot darken"));
        // Pupil and Darken: one step each; ] one step.
        for (const auto &[name, value] : {std::pair{QString("spotPupil"), 60}, std::pair{QString("spotDarken"), 90}}) {
            auto *slider = item(window->contentItem(), name);
            slider->setProperty("value", value);
            QVERIFY(QMetaObject::invokeMethod(slider, "moved"));
        }
        QCOMPARE(backend.spots()[0].toMap().value("pupil").toInt(), 60);
        QCOMPARE(backend.spots()[0].toMap().value("darken").toInt(), 90);
        QCOMPARE(steps(), start + 3);
        QTest::keyClick(window, Qt::Key_BracketRight);
        QTRY_COMPARE(backend.spots()[0].toMap().value("size").toDouble(), 0.075);
        QCOMPARE(steps(), start + 4);
        // Pet eye, its own family: the chosen red eye becomes a pet eye, one step; undone, the mode
        // follows it back.
        QVERIFY(click("spotPetEye"));
        QTRY_COMPARE(backend.spots()[0].toMap().value("type").toString(), QString("peteye"));
        QCOMPARE(steps(), start + 5);
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(backend.spots()[0].toMap().value("type").toString(), QString("redeye"));
        QTRY_VERIFY(item(window->contentItem(), "spotRedEye")->property("checked").toBool());
        // Heal, another family: the red eye is left alone and unchosen.
        QVERIFY(click("spotHeal"));
        QTRY_VERIFY(shown("spotFeather") && !shown("spotPupil"));
        QCOMPARE(panel->property("chosen").toInt(), -1);
        QCOMPARE(backend.spots()[0].toMap().value("type").toString(), QString("redeye"));
        // With none chosen, Pet eye is the mode for the next click.
        QVERIFY(click("spotPetEye"));
        QTRY_VERIFY(shown("spotCatchlight") && !shown("spotDarken") && shown("spotPupil"));
        const int petStart = steps();
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, at({0.75, 0.75}));
        QTRY_COMPARE(backend.spots().size(), 2);
        QCOMPARE(backend.spots()[0].toMap().value("type").toString(), QString("redeye"));
        QCOMPARE(backend.spots()[1].toMap().value("type").toString(), QString("peteye"));
        // Placed with the pupil shown, the last chosen spot's.
        QCOMPARE(backend.spots()[1].toMap().value("pupil").toInt(), 60);
        QTRY_VERIFY(neutralAt({0.75, 0.75}));
        QVERIFY(click("spotCatchlight"));
        QTRY_VERIFY(backend.spots()[1].toMap().value("catchlight").toBool());
        QCOMPARE(steps(), petStart + 2);
        QTRY_COMPARE(panel->property("chosen").toInt(), 1);
        // Pressing an eye's circle chooses it, its settings follow, and Delete deletes it.
        QTRY_VERIFY(!QQuickTest::qIsPolishScheduled(window));
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center(item(overlay, "spotTarget0")));
        QTRY_COMPARE(panel->property("chosen").toInt(), 0);
        QTRY_VERIFY(shown("spotDarken"));
        QCOMPARE(item(window->contentItem(), "spotDarkenValue")->property("text").toString(), QString("90"));
        QCOMPARE(backend.spots().size(), 2);
        QTest::keyClick(window, Qt::Key_Delete);
        QTRY_COMPARE(backend.spots().size(), 1);
        QTRY_VERIFY(!neutralAt({0.25, 0.25}));
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(backend.spots().size(), 2);
        // At 1:1 too.
        QVERIFY(click("spotPetEye"));
        QVERIFY(click("detailZoom"));
        auto *detail = item(window->contentItem(), "detailRetouchOverlay");
        QTRY_VERIFY(detail->isVisible() && !QQuickTest::qIsPolishScheduled(window));
        const QRectF photoRect = detail->property("photoRect").toRectF();
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          detail->mapToScene(photoRect.topLeft() + QPointF(0.5 * photoRect.width(), 0.5 * photoRect.height())).toPoint());
        QTRY_COMPARE(backend.spots().size(), 3);
        QCOMPARE(backend.spots()[2].toMap().value("type").toString(), QString("peteye"));
        QTRY_VERIFY(!backend.catalogSaving());
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
    }

    void retouchVisualizesSpots() {
        // Issue #24, slice 2: Visualize spots, a check box on the Retouch tab and A while the tab
        // shows, lays the spot view over the photo at the Threshold slider's value; not over the
        // original; never an edit or a history step.
        QTemporaryDir dir;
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
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window && QTest::qWaitForWindowExposed(window));
        window->resize(1160, 1000);
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));
        const auto center = [&](QQuickItem *on) { return on->mapToScene(QPointF(on->width() / 2, on->height() / 2)).toPoint(); };
        const auto click = [&](const QString &name) {
            QQuickItem *button = nullptr;
            [&] {
                QTRY_VERIFY(!QQuickTest::qIsPolishScheduled(window) && (button = item(window->contentItem(), name)) &&
                            button->isVisible() && button->isEnabled() &&
                            QRect(QPoint(0, 0), window->size()).contains(center(button)));
            }();
            if (button)
                QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center(button));
            return button != nullptr;
        };

        QImage photo(600, 400, QImage::Format_RGB32);
        for (int y = 0; y < 400; ++y)
            for (int x = 0; x < 600; ++x) {
                const int tone = 120 + int((x * 7 + y * 13) % 9) - 4;
                photo.setPixel(x, y, std::hypot(x + 0.5 - 150, y + 0.5 - 100) < 4 ? qRgb(10, 10, 10) : qRgb(tone, tone, tone));
            }
        const auto path = dir.filePath("photo.png");
        QVERIFY(photo.save(path));
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(path)});
        QTRY_VERIFY(backend.sourceReady() && !backend.catalogSaving());
        const auto steps = backend.historySteps().size();
        auto *view = item(window->contentItem(), "spotView");
        auto *panel = item(window->contentItem(), "retouchPanel");
        QVERIFY(view && panel && !view->isVisible());
        // A does nothing off the Retouch tab.
        QTest::keyClick(window, Qt::Key_A);
        QVERIFY(!panel->property("visualize").toBool());
        QVERIFY(click("retouchTool"));
        QTRY_VERIFY(panel->isVisible());
        QVERIFY(!view->isVisible());
        QVERIFY(click("visualizeSpots"));
        QTRY_VERIFY(view->isVisible());
        QVERIFY(item(window->contentItem(), "visualizeSpots")->property("checked").toBool());
        QVERIFY(view->property("source").toString().contains("spots/50/"));
        QTRY_COMPARE(view->property("status").toInt(), 1);
        // The view of the photo: a gray image with the speck white.
        const QImage shown = backend.spotView(50);
        QCOMPARE(qRed(shown.pixel(shown.width() / 2, shown.height() * 3 / 4)), 128);
        QCOMPARE(qRed(shown.pixel(shown.width() / 4, shown.height() / 4)), 255);
        QVERIFY(backend.spotViewsHeld());
        // A turns it off, letting the views go, and on.
        QTest::keyClick(window, Qt::Key_A);
        QTRY_VERIFY(!view->isVisible());
        QVERIFY(!item(window->contentItem(), "visualizeSpots")->property("checked").toBool());
        QVERIFY(!backend.spotViewsHeld());
        QTest::keyClick(window, Qt::Key_A);
        QTRY_VERIFY(view->isVisible());
        // The threshold.
        auto *threshold = item(window->contentItem(), "spotThreshold");
        QTRY_VERIFY(threshold && threshold->isVisible());
        threshold->setProperty("value", 80);
        QVERIFY(QMetaObject::invokeMethod(threshold, "moved"));
        QTRY_VERIFY(view->property("source").toString().contains("spots/80/"));
        QCOMPARE(item(window->contentItem(), "spotThresholdValue")->property("text").toString(), QString("80"));
        // Not over the original (Space).
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_VERIFY(!view->isVisible());
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_VERIFY(view->isVisible());
        // The sections hide it and A does nothing there; back in Retouch it shows again.
        showPanel(item(window->contentItem(), "adjustmentPanel"), "color");
        QTRY_VERIFY(!view->isVisible());
        QTest::keyClick(window, Qt::Key_A);
        QVERIFY(panel->property("visualize").toBool());
        QVERIFY(click("retouchTool"));
        QTRY_VERIFY(view->isVisible());
        // Spots are still placed under it.
        auto *overlay = item(window->contentItem(), "retouchOverlay");
        QTRY_VERIFY(overlay->isVisible() && !QQuickTest::qIsPolishScheduled(window));
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          overlay->mapToScene(QPointF(0.25 * overlay->width(), 0.25 * overlay->height())).toPoint());
        QTRY_COMPARE(backend.spots().size(), 1);
        QTRY_VERIFY(view->property("source").toString().contains("spots/80/" + QString::number(backend.revision())));
        // Only the spot was a step; the view never was.
        QCOMPARE(backend.historySteps().size(), steps + 1);
        QTest::keyClick(window, Qt::Key_A);
        QTRY_VERIFY(!view->isVisible());
        QCOMPARE(backend.historySteps().size(), steps + 1);
        QVERIFY(!backend.spotViewsHeld());
        QTRY_VERIFY(!backend.catalogSaving());
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
    }

    void retouchAtActualPixels() {
        // Issue #24, slice 2: at 1:1 a click places a spot, a drag of its source moves it, and [, ],
        // and Delete work, at the same photo coordinates as when fitted, on a turned, straightened,
        // and cropped photo; a drag elsewhere pans; an edit keeps the view where it is.
        QTemporaryDir dir;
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
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window && QTest::qWaitForWindowExposed(window));
        window->resize(1160, 1000);
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));
        const auto center = [&](QQuickItem *on) { return on->mapToScene(QPointF(on->width() / 2, on->height() / 2)).toPoint(); };
        const auto click = [&](const QString &name) {
            QQuickItem *button = nullptr;
            [&] {
                QTRY_VERIFY(!QQuickTest::qIsPolishScheduled(window) && (button = item(window->contentItem(), name)) &&
                            button->isVisible() && button->isEnabled() &&
                            QRect(QPoint(0, 0), window->size()).contains(center(button)));
            }();
            if (button)
                QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center(button));
            return button != nullptr;
        };

        QImage photo(2400, 1600, QImage::Format_RGB32);
        for (int y = 0; y < 1600; ++y)
            for (int x = 0; x < 2400; ++x) {
                const int tone = 90 + 60 * x / 2400 + int((x * 7 + y * 13) % 9) - 4;
                photo.setPixel(x, y, qRgb(tone, tone, tone));
            }
        const auto path = dir.filePath("photo.png");
        QVERIFY(photo.save(path));
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(path)});
        QTRY_VERIFY(backend.sourceReady() && !backend.catalogSaving());
        backend.rotate(true);
        backend.applyCropGeometry(QRectF(0.05, 0.05, 0.85, 0.9), 0, 0, {{"straighten", 60}});
        QTRY_VERIFY(!backend.busy());
        const auto shape = [&](int i) { return backend.spotShapes()[i].toMap(); };
        const auto near = [](QPointF p, QPointF q, double tolerance) {
            return std::hypot(p.x() - q.x(), p.y() - q.y()) < tolerance;
        };
        const auto describe = [](QPointF p) { return QString("%1,%2").arg(p.x()).arg(p.y()); };
        const auto drag = [&](QPoint from, QPoint to) {
            QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, from);
            for (int i = 1; i <= 8; ++i)
                QTest::mouseMove(window, from + (to - from) * i / 8, 16);
            QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, to, 16);
        };
        QVERIFY(click("retouchTool"));
        const QPointF target(0.5, 0.45), source(0.53, 0.4);

        // Fitted: place a spot and drag its source.
        auto *fitted = item(window->contentItem(), "retouchOverlay");
        QTRY_VERIFY(fitted->isVisible() && !QQuickTest::qIsPolishScheduled(window));
        const auto fittedAt = [&](QPointF p) {
            return fitted->mapToScene(QPointF(p.x() * fitted->width(), p.y() * fitted->height())).toPoint();
        };
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, fittedAt(target));
        QTRY_COMPARE(backend.spots().size(), 1);
        QTRY_VERIFY(!QQuickTest::qIsPolishScheduled(window));
        auto *fittedSource = item(fitted, "spotSource");
        QTRY_VERIFY(fittedSource && fittedSource->isVisible());
        drag(center(fittedSource), fittedAt(source));
        QTRY_VERIFY(near(shape(0).value("source").toPointF(), source, 0.01));
        const QPointF fitTarget = shape(0).value("target").toPointF(), fitSource = shape(0).value("source").toPointF();
        QVERIFY2(near(fitTarget, target, 0.01), qPrintable(describe(fitTarget)));
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(backend.spots().size(), 0);

        // 1:1: the fitted overlay hides, the 1:1 one shows over the viewport.
        QVERIFY(click("detailZoom"));
        auto *viewport = item(window->contentItem(), "detailViewport");
        auto *detail = item(window->contentItem(), "detailRetouchOverlay");
        QTRY_VERIFY(viewport->isVisible() && detail->isVisible() && !fitted->isVisible());
        QTRY_VERIFY(!QQuickTest::qIsPolishScheduled(window));
        QVERIFY(viewport->property("contentWidth").toDouble() > viewport->width());
        const auto detailAt = [&](QPointF p) {
            const QRectF photoRect = detail->property("photoRect").toRectF();
            return detail->mapToScene(QPointF(photoRect.x() + p.x() * photoRect.width(),
                                              photoRect.y() + p.y() * photoRect.height())).toPoint();
        };
        const auto inside = [&](QPoint at) {
            return sceneRect(detail).contains(QPointF(at));
        };
        // Centered as the 1:1 image shows, before a frame could show it elsewhere.
        QVERIFY2(inside(detailAt(target)) && inside(detailAt(source)), qPrintable(describe(detailAt(target))));
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, detailAt(target));
        QTRY_COMPARE(backend.spots().size(), 1);
        QVERIFY2(near(shape(0).value("target").toPointF(), fitTarget, 0.004),
                 qPrintable(describe(shape(0).value("target").toPointF()) + " not " + describe(fitTarget)));
        QVERIFY(near(shape(0).value("target").toPointF(), target, 0.002));
        QTRY_VERIFY(!QQuickTest::qIsPolishScheduled(window));
        auto *detailSource = item(detail, "spotSource");
        QTRY_VERIFY(detailSource && detailSource->isVisible());
        const double contentX = viewport->property("contentX").toDouble(), contentY = viewport->property("contentY").toDouble();
        drag(center(detailSource), detailAt(source));
        QTRY_VERIFY2(near(shape(0).value("source").toPointF(), fitSource, 0.004),
                     qPrintable(describe(shape(0).value("source").toPointF()) + " not " + describe(fitSource)));
        QVERIFY(near(shape(0).value("source").toPointF(), source, 0.002));
        // Turned, cropped, the spot, and its source.
        QCOMPARE(backend.historySteps().size(), 5);
        // The view stays where it was while the edits develop, and after.
        QTRY_VERIFY(!backend.busy());
        QTest::qWait(100);
        QCOMPARE(viewport->property("contentX").toDouble(), contentX);
        QCOMPARE(viewport->property("contentY").toDouble(), contentY);
        // [ ] and Delete work at 1:1.
        QTest::keyClick(window, Qt::Key_BracketRight);
        QTRY_COMPARE(backend.spots()[0].toMap().value("size").toDouble(), 0.025);
        QTest::keyClick(window, Qt::Key_Delete);
        QTRY_COMPARE(backend.spots().size(), 0);
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(backend.spots().size(), 1);
        // A drag off the handles pans and places nothing.
        const auto before = backend.historySteps().size();
        const QPoint from = detailAt(target) + QPoint(-150, 150);
        QVERIFY(inside(from));
        drag(from, from - QPoint(120, 90));
        QTRY_VERIFY(viewport->property("contentX").toDouble() > contentX + 60);
        QVERIFY(viewport->property("contentY").toDouble() > contentY + 40);
        QCOMPARE(backend.spots().size(), 1);
        QCOMPARE(backend.historySteps().size(), before);
        // Panned, the circles and a click follow.
        QTRY_VERIFY(!QQuickTest::qIsPolishScheduled(window));
        const QPointF second(0.62, 0.55);
        QVERIFY(inside(detailAt(second)));
        const double pannedX = viewport->property("contentX").toDouble();
        const double pannedY = viewport->property("contentY").toDouble();
        const int shownDetail = backend.detailRevision();
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, detailAt(second));
        QTRY_COMPARE(backend.spots().size(), 2);
        QVERIFY(near(shape(1).value("target").toPointF(), second, 0.002));
        // Its 1:1 image develops and shows without moving the view.
        QVERIFY(viewport->isVisible());
        QTRY_VERIFY(backend.detailRevision() > shownDetail && !backend.busy());
        QTRY_VERIFY(item(window->contentItem(), "detailPhoto")->property("source").toString().contains(
            "detail/" + QString::number(backend.detailRevision()) + "/"));
        QTest::qWait(100);
        QCOMPARE(viewport->property("contentX").toDouble(), pannedX);
        QCOMPARE(viewport->property("contentY").toDouble(), pannedY);
        auto *secondHandle = item(detail, "spotTarget1");
        QTRY_VERIFY(secondHandle && secondHandle->isVisible());
        QVERIFY((QPointF(center(secondHandle)) - QPointF(detailAt(second))).manhattanLength() < 3);
        // The original at 1:1 hides the spots, and their keys.
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_VERIFY(!detail->isVisible());
        QTest::keyClick(window, Qt::Key_Delete);
        QCOMPARE(backend.spots().size(), 2);
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_VERIFY(detail->isVisible());
        // Visualize spots at 1:1.
        auto *detailView = item(window->contentItem(), "detailSpotView");
        QVERIFY(!detailView->isVisible());
        // The full-size view is made on a worker (issue #273), never on the GUI thread, and the view
        // shows it once it is ready.
        QStringList guiOverlays;
        edit_session_testing::setOverlayHook([&guiOverlays, gui = QThread::currentThread()](const char *what) {
            if (QThread::currentThread() == gui)
                guiOverlays.append(QString::fromLatin1(what));
        });
        const auto unhookOverlays = qScopeGuard([] { edit_session_testing::setOverlayHook({}); });
        QTest::keyClick(window, Qt::Key_A);
        QTRY_VERIFY(detailView->isVisible());
        QTRY_COMPARE(detailView->property("status").toInt(), 1);
        QCOMPARE(detailView->property("width").toDouble(), item(window->contentItem(), "detailPhoto")->width());
        QVERIFY(!item(window->contentItem(), "spotView")->isVisible());
        QTRY_VERIFY(!backend.overlaysWorking());
        QTRY_COMPARE(detailView->property("sourceSize").toSize(), backend.detailImage().size());
        QTRY_COMPARE(detailView->property("status").toInt(), 1);
        // Its threshold follows the slider once it rests: one full-size view, not one a step.
        const QString firstView = detailView->property("source").toString();
        QVERIFY(firstView.contains("detailspots/50/"));
        auto *threshold = item(window->contentItem(), "spotThreshold");
        for (const int value : {55, 60, 70}) {
            threshold->setProperty("value", value);
            QVERIFY(QMetaObject::invokeMethod(threshold, "moved"));
        }
        QCOMPARE(detailView->property("source").toString(), firstView);
        QTRY_VERIFY(detailView->property("source").toString().contains("detailspots/70/"));
        // The view of 70 is made on a worker too, and shown when ready: spotview's own pixels.
        QTRY_VERIFY(!backend.overlaysWorking());
        QTRY_VERIFY(detailView->property("source").toString().endsWith("/" + QString::number(backend.overlayRevision())));
        {
            const auto shown = backend.shownRendersOnly();
            QCOMPARE(backend.detailSpotView(70), spotview::visualize(backend.detailImage(), 70));
        }
        QVERIFY2(guiOverlays.isEmpty(), qPrintable(guiOverlays.join(", ")));
        QTest::keyClick(window, Qt::Key_A);
        QTRY_VERIFY(!detailView->isVisible());

        // The spots stay off the scroll bars.
        auto *verticalBar = item(window->contentItem(), "detailVerticalBar");
        auto *horizontalBar = item(window->contentItem(), "detailHorizontalBar");
        QVERIFY(verticalBar && verticalBar->isVisible() && horizontalBar && horizontalBar->isVisible());
        QVERIFY2(sceneRect(detail).right() <= sceneRect(verticalBar).left() + 0.5,
                 qPrintable(QString("%1 over %2").arg(sceneRect(detail).right()).arg(sceneRect(verticalBar).left())));
        QVERIFY(sceneRect(detail).bottom() <= sceneRect(horizontalBar).top() + 0.5);
        // Panning stops at the photo's edges.
        for (int i = 0; i < 6; ++i) {
            QTRY_VERIFY(!QQuickTest::qIsPolishScheduled(window));
            const QRectF area = sceneRect(detail);
            drag(area.bottomRight().toPoint() - QPoint(30, 30), area.topLeft().toPoint() + QPoint(30, 30));
        }
        QTRY_COMPARE(viewport->property("contentX").toDouble(),
                     viewport->property("contentWidth").toDouble() - viewport->width());
        QCOMPARE(viewport->property("contentY").toDouble(), viewport->property("contentHeight").toDouble() - viewport->height());
        QCOMPARE(backend.spots().size(), 2);

        // An edit that keeps the frame shows a busy cue while the next image develops.
        auto *developing = item(window->contentItem(), "detailDeveloping");
        QTRY_VERIFY(!developing->isVisible());
        QVERIFY(backend.setSpotOpacity(1, 50));
        backend.finishAdjustment();
        QVERIFY(developing->isVisible() && detail->isVisible());
        QTRY_VERIFY(!developing->isVisible());

        // A turn, or its undo, clears the 1:1 image at once: its spots and keys go with it, and the
        // fitted preview, of the new frame, shows (and takes a click there) until the 1:1 image of
        // the new frame shows; a click there lands where it shows.
        for (const bool undo : {false, true}) {
            QTRY_VERIFY(!QQuickTest::qIsPolishScheduled(window));
            const auto spots = backend.spots().size();
            // The fitted preview renders off the GUI thread too (issue #244), so the 1:1 image of the
            // new frame could be ready first; its load waits until the fitted one has taken a click.
            // The waiting worker gives up its place in the pool, so the render still runs.
            const auto holdDetail = std::make_shared<std::atomic_bool>(true);
            edit_session_testing::setDetailHook([holdDetail] {
                QThreadPool::globalInstance()->releaseThread();
                const QDeadlineTimer deadline(30000);
                while (holdDetail->load() && !deadline.hasExpired())
                    QThread::msleep(2);
                QThreadPool::globalInstance()->reserveThread();
            });
            auto releaseDetail = qScopeGuard([holdDetail] {
                holdDetail->store(false);
                edit_session_testing::setDetailHook({});
            });
            if (undo)
                QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
            else
                QTest::keyClick(window, Qt::Key_R, Qt::ControlModifier);
            QVERIFY(!detail->isVisible());
            QVERIFY(!backend.detailReady());
            QTRY_VERIFY(fitted->isVisible() && !QQuickTest::qIsPolishScheduled(window));
            const QPointF onFitted(0.3, 0.6), onDetail(0.45, 0.5);
            QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, fittedAt(onFitted));
            QTRY_COMPARE(backend.spots().size(), spots + 1);
            QVERIFY(near(shape(int(spots)).value("target").toPointF(), onFitted, 0.01));
            releaseDetail.dismiss();
            holdDetail->store(false);
            edit_session_testing::setDetailHook({});
            QTRY_VERIFY(detail->isVisible() && !fitted->isVisible());
            QTRY_VERIFY(!QQuickTest::qIsPolishScheduled(window));
            // Centered as the image of the new frame shows.
            QVERIFY(inside(detailAt(onDetail)));
            QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, detailAt(onDetail));
            QTRY_COMPARE(backend.spots().size(), spots + 2);
            QVERIFY2(near(shape(int(spots) + 1).value("target").toPointF(), onDetail, 0.002),
                     qPrintable(describe(shape(int(spots) + 1).value("target").toPointF())));
            // Back to the turn's step, so the next pass undoes it.
            QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
            QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
            QTRY_COMPARE(backend.spots().size(), spots);
        }
        QTRY_VERIFY(!backend.catalogSaving());
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
    }

    void masksToolCombinesParts() {
        // Issue #22, slice 4: a brush limited to a color range. Intersect offers every kind; the
        // parts list chooses a part, whose controls show, and painting, [ and ], and picking go to
        // it; a part's Invert and Remove; each change one undo step.
        QTemporaryDir dir;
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
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window && QTest::qWaitForWindowExposed(window));
        window->resize(1160, 1400);
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        // Red on the left half, blue on the right, a gray band below.
        QImage photo(300, 200, QImage::Format_RGB32);
        for (int y = 0; y < 200; ++y)
            for (int x = 0; x < 300; ++x)
                photo.setPixel(x, y, y >= 150 ? qRgb(120, 120, 120) : x < 150 ? qRgb(210, 40, 40) : qRgb(40, 60, 210));
        const auto path = dir.filePath("photo.png");
        QVERIFY(photo.save(path));
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(path)});
        QTRY_VERIFY(backend.sourceReady() && !backend.catalogSaving());

        auto *tabs = item(window->contentItem(), "adjustmentPanel");
        auto *panel = item(window->contentItem(), "maskPanel");
        auto *handles = item(window->contentItem(), "maskHandles");
        QVERIFY(tabs && panel && handles);
        showPanel(tabs, "masks");
        QTRY_VERIFY(panel->isVisible());
        const auto at = [&](double x, double y) {
            return handles->mapToScene(QPointF(x * handles->width(), y * handles->height())).toPoint();
        };
        const auto click = [&](const QString &name) {
            QQuickItem *button = nullptr;
            const auto center = [&] { return button->mapToScene(QPointF(button->width() / 2, button->height() / 2)).toPoint(); };
            [&] {
                // Laid out first (no polish pending), so the button's position is where it is drawn: the
                // parts list moves the panel's rows as it appears and changes.
                QTRY_VERIFY(!QQuickTest::qIsPolishScheduled(window) && (button = item(window->contentItem(), name)) &&
                            scrollIntoView(button) && button->isVisible() && button->isEnabled() &&
                            QRect(QPoint(0, 0), window->size()).contains(center()));
            }();
            if (button)
                QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center());
            return button != nullptr;
        };
        const auto parts = [&] { return backend.masks()[0].toMap().value("parts").toList(); };
        const auto partOf = [&](int p) { return parts()[p].toMap(); };

        // No mask: nothing to combine.
        QVERIFY(!item(window->contentItem(), "combineAdd")->isVisible());
        QVERIFY(click("addBrushMask"));
        QTRY_VERIFY(panel->property("brushChosen").toBool());
        auto *local = item(window->contentItem(), "maskLocal0");
        local->setProperty("value", 60);
        QVERIFY(QMetaObject::invokeMethod(local, "moved"));
        backend.finishAdjustment();
        const QImage before = backend.preview();
        // One part: no parts list.
        QVERIFY(!item(window->contentItem(), "maskPart0"));
        // A stroke across red and blue.
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, at(0.1, 0.4));
        for (int i = 1; i <= 16; ++i)
            QTest::mouseMove(window, at(0.1 + 0.05 * i, 0.4));
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, at(0.9, 0.4));
        QTRY_COMPARE(partOf(0).value("strokes").toInt(), 1);
        QTRY_VERIFY(backend.preview() != before);
        const QImage painted = backend.preview();
        const QPoint red(painted.width() / 4, painted.height() * 2 / 5), blue(painted.width() * 3 / 4, painted.height() * 2 / 5);
        QVERIFY(qGreen(painted.pixel(blue)) > qGreen(before.pixel(blue)) + 10);

        // Intersect with a color range, from the menu of every kind.
        const int steps = backend.historySteps().size();
        QVERIFY(click("combineIntersect"));
        for (int k = 0; k < 5; ++k)
            QTRY_VERIFY(item(window->contentItem(), "combineKind" + QString::number(k)));
        QCOMPARE(item(window->contentItem(), "combineKind3")->property("text").toString(), QString("Luminance range"));
        auto *menu = window->findChild<QObject *>("combineKinds");
        QVERIFY(menu);
        QTRY_VERIFY(menu->property("opened").toBool());
        QVERIFY(click("combineKind4"));
        QTRY_COMPARE(parts().size(), 2);
        QTRY_VERIFY(!menu->property("visible").toBool());
        QCOMPARE(backend.historySteps().size(), steps + 1);
        QCOMPARE(partOf(1).value("mode").toString(), QString("intersect"));
        QCOMPARE(partOf(1).value("kind").toString(), QString("color"));
        QTRY_COMPARE(panel->property("chosenPart").toInt(), 1);
        QTRY_VERIFY(panel->property("colorChosen").toBool());
        QVERIFY(!panel->property("brushChosen").toBool());
        QTRY_VERIFY(item(window->contentItem(), "sampleArea")->isVisible());
        QVERIFY(!item(window->contentItem(), "brushArea")->isVisible());
        QTRY_VERIFY(item(window->contentItem(), "maskPart1"));
        QCOMPARE(item(window->contentItem(), "maskPart0")->property("text").toString(), QString("Add Brush"));
        QCOMPARE(item(window->contentItem(), "maskPart1")->property("text").toString(), QString("Intersect Color range"));
        QVERIFY(item(window->contentItem(), "maskPart1")->property("checked").toBool());
        // Nothing picked: nothing in the intersection.
        QTRY_COMPARE(backend.preview(), before);
        // A click picks into the color part: the painted red brightens, the painted blue doesn't.
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, at(0.25, 0.4));
        QTRY_COMPARE(partOf(1).value("samples").toList().size(), 1);
        QCOMPARE(partOf(0).value("strokes").toInt(), 1);
        QTRY_VERIFY(qGreen(backend.preview().pixel(red)) > qGreen(before.pixel(red)) + 10);
        QCOMPARE(backend.preview().pixel(blue), before.pixel(blue));
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(partOf(1).value("samples").toList().size(), 0);
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_COMPARE(partOf(1).value("samples").toList().size(), 1);
        const QImage limited = backend.preview();

        // The brush part chosen: its controls, painting, and [ and ] go to it.
        QVERIFY(click("maskPart0"));
        QTRY_VERIFY(panel->property("brushChosen").toBool());
        QTRY_VERIFY(item(window->contentItem(), "brushArea")->isVisible());
        QVERIFY(!item(window->contentItem(), "sampleArea")->isVisible());
        QVERIFY(item(window->contentItem(), "brushFlow")->isVisible());
        const int size = panel->property("brushSize").toInt();
        QTest::keyClick(window, Qt::Key_BracketRight);
        QTRY_VERIFY(panel->property("brushSize").toInt() > size);
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, at(0.1, 0.1));
        for (int i = 1; i <= 8; ++i)
            QTest::mouseMove(window, at(0.1 + 0.05 * i, 0.1));
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, at(0.5, 0.1));
        QTRY_COMPARE(partOf(0).value("strokes").toInt(), 2);
        QCOMPARE(partOf(1).value("samples").toList().size(), 1);
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(partOf(0).value("strokes").toInt(), 1);
        QTRY_COMPARE(backend.preview(), limited);

        // Each part's button keeps the panel's width, with Invert and Remove under it inside the
        // same column, in the standard panel and the narrow one (review of #224: on one line, with
        // wide fonts, the button got no width, and a minimum on it pushed Remove out of view).
        const auto partRowFits = [&] {
            for (int i = 0; i < 2; ++i) {
                const QRectF part = sceneRect(item(window->contentItem(), QString("maskPart%1").arg(i)));
                const QRectF remove = sceneRect(item(window->contentItem(), QString("removePart%1").arg(i)));
                if (part.width() < 150 || remove.right() > part.right() + 0.5 || remove.top() < part.bottom() - 0.5)
                    return false;
            }
            return true;
        };
        QTRY_VERIFY(!QQuickTest::qIsPolishScheduled(window) && partRowFits());
        window->resize(800, 1400);
        QTRY_VERIFY(!QQuickTest::qIsPolishScheduled(window) && partRowFits());
        window->resize(1160, 1400);
        QTRY_VERIFY(!QQuickTest::qIsPolishScheduled(window));

        // The color part inverted: the painted blue, not the red; one step.
        QVERIFY(click("partInvert1"));
        QTRY_VERIFY(partOf(1).value("invert").toBool());
        QTRY_VERIFY(qGreen(backend.preview().pixel(blue)) > qGreen(before.pixel(blue)) + 10);
        QCOMPARE(backend.preview().pixel(red), before.pixel(red));
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_VERIFY(!partOf(1).value("invert").toBool());
        // The list's rows are made again as the masks change: looked up afresh.
        QTRY_VERIFY(item(window->contentItem(), "partInvert1") &&
                    !item(window->contentItem(), "partInvert1")->property("checked").toBool());
        QTRY_COMPARE(backend.preview(), limited);

        // The overlay is the combined weight.
        const QImage overlay = backend.maskOverlay(0);
        QVERIFY(qAlpha(overlay.pixel(red)) > 120);
        QCOMPARE(qAlpha(overlay.pixel(blue)), 0);

        // A brush added as a third part: painting goes to it, not to the first brush.
        QVERIFY(click("combineAdd"));
        QTRY_VERIFY(menu->property("opened").toBool());
        QVERIFY(click("combineKind2"));
        QTRY_COMPARE(parts().size(), 3);
        QTRY_VERIFY(!menu->property("visible").toBool());
        QTRY_COMPARE(panel->property("chosenPart").toInt(), 2);
        QTRY_VERIFY(panel->property("brushChosen").toBool());
        QTRY_VERIFY(item(window->contentItem(), "brushArea")->isVisible());
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, at(0.1, 0.8));
        for (int i = 1; i <= 8; ++i)
            QTest::mouseMove(window, at(0.1 + 0.05 * i, 0.8));
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, at(0.5, 0.8));
        QTRY_COMPARE(partOf(2).value("strokes").toInt(), 1);
        QCOMPARE(partOf(0).value("strokes").toInt(), 1);
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(partOf(2).value("strokes").toInt(), 0);
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(parts().size(), 2);
        QTRY_COMPARE(backend.preview(), limited);

        // Remove the chosen color part: the brush alone again and chosen, the list gone.
        QVERIFY(click("maskPart1"));
        QTRY_COMPARE(panel->property("chosenPart").toInt(), 1);
        QVERIFY(click("removePart1"));
        QTRY_COMPARE(parts().size(), 1);
        QTRY_VERIFY(!item(window->contentItem(), "maskPart0") || !item(window->contentItem(), "maskPart0")->isVisible());
        QTRY_COMPARE(panel->property("chosenPart").toInt(), 0);
        QTRY_COMPARE(backend.preview(), painted);
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(parts().size(), 2);
        QTRY_COMPARE(backend.preview(), limited);
        QTRY_COMPARE(panel->property("chosenPart").toInt(), 0);

        // Review of #215: the chosen part stays the same part as parts before it come and go, by
        // Remove, undo, and redo; removing the chosen part chooses the one before.
        QCOMPARE(backend.addMaskPart(0, 1, 1), 2);
        QCOMPARE(backend.addMaskPart(0, 0, 0), 3);
        QTRY_COMPARE(panel->property("chosenPart").toInt(), 0);
        const auto chosenKind = [&] { return panel->property("part").toMap().value("kind").toString(); };
        QVERIFY(click("maskPart2"));
        QTRY_COMPARE(chosenKind(), QString("radial"));
        QVERIFY(click("removePart0"));
        QTRY_COMPARE(parts().size(), 3);
        QTRY_COMPARE(panel->property("chosenPart").toInt(), 1);
        QCOMPARE(chosenKind(), QString("radial"));
        QTRY_COMPARE(handles->property("handles").toList().size(), 3);
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(parts().size(), 4);
        QTRY_COMPARE(panel->property("chosenPart").toInt(), 2);
        QCOMPARE(chosenKind(), QString("radial"));
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_COMPARE(parts().size(), 3);
        QTRY_COMPARE(panel->property("chosenPart").toInt(), 1);
        QVERIFY(click("removePart1"));
        QTRY_COMPARE(parts().size(), 2);
        QTRY_COMPARE(panel->property("chosenPart").toInt(), 0);
        QCOMPARE(chosenKind(), QString("color"));
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(parts().size(), 3);
        QTRY_COMPARE(panel->property("chosenPart").toInt(), 0);
        QCOMPARE(chosenKind(), QString("color"));
        // The chosen part made the first, its mode now add, and back by undo.
        QVERIFY(click("maskPart1"));
        QVERIFY(click("removePart0"));
        QTRY_COMPARE(parts().size(), 2);
        QTRY_COMPARE(panel->property("chosenPart").toInt(), 0);
        QCOMPARE(chosenKind(), QString("radial"));
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(parts().size(), 3);
        QTRY_COMPARE(panel->property("chosenPart").toInt(), 1);
        QCOMPARE(chosenKind(), QString("radial"));

        // A part's invert left alone in the mask becomes the mask's: its Invert checked, the
        // recipe version 1; undo brings the parts back.
        QVERIFY(click("partInvert1"));
        QTRY_VERIFY(partOf(1).value("invert").toBool());
        QVERIFY(click("removePart2"));
        QTRY_COMPARE(parts().size(), 2);
        QVERIFY(click("removePart0"));
        QTRY_COMPARE(parts().size(), 1);
        QCOMPARE(partOf(0).value("kind").toString(), QString("radial"));
        QVERIFY(!partOf(0).value("invert").toBool());
        QVERIFY(backend.masks()[0].toMap().value("invert").toBool());
        QTRY_VERIFY(item(window->contentItem(), "maskInvert")->property("checked").toBool());
        QTRY_VERIFY(!backend.catalogSaving());
        {
            auto database = QSqlDatabase::addDatabase("QSQLITE", "folded-invert");
            database.setDatabaseName(dir.filePath("catalog.sqlite3"));
            QVERIFY(database.open());
            QSqlQuery query(database);
            QVERIFY(query.exec("SELECT recipe FROM photos"));
            QVERIFY(query.next());
            const auto masks = QJsonDocument::fromJson(query.value(0).toString().toUtf8()).object().value("masks").toObject();
            QCOMPARE(masks.value("version").toInt(), 1);
            QVERIFY(!query.value(0).toString().contains("\"parts\""));
            query.finish();
            database.close();
        }
        QSqlDatabase::removeDatabase("folded-invert");
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(parts().size(), 2);
        QVERIFY(partOf(1).value("invert").toBool());
        QTRY_VERIFY(!item(window->contentItem(), "maskInvert")->property("checked").toBool());
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join("\n")));
        QTRY_VERIFY(!backend.catalogSaving());
    }

    void masksToolSelectsSubject() {
        // Issue #23: without a model, Select subject is off and the tab offers to choose the file,
        // which is checked (a file not in the list is refused) and kept; Select subject then runs in
        // the background and adds a Subject mask as one undo step, corrected with a brush subtracted;
        // a part comes from the combine menus; Cancel, a model gone, and another photo opened
        // change nothing.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray previousConfig = qgetenv("XDG_CONFIG_HOME");
        const bool hadPreviousConfig = qEnvironmentVariableIsSet("XDG_CONFIG_HOME");
        const auto restoreConfig = qScopeGuard([&] {
            hadPreviousConfig ? qputenv("XDG_CONFIG_HOME", previousConfig) : qunsetenv("XDG_CONFIG_HOME");
        });
        qputenv("XDG_CONFIG_HOME", dir.filePath("config").toUtf8());
        bool written = true;
        const auto modelFor = [&](const QString &name, const QByteArray &bytes, int side,
                                  const QString &selects = "subject") {
            written = write(dir.filePath(name), bytes) && written;
            automask::Model model;
            model.id = "test-" + QFileInfo(name).baseName();
            model.name = "Test model";
            model.license = "MIT";
            model.source = "https://example.invalid/test.onnx";
            model.sha256 = QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
            model.bytes = bytes.size();
            model.select = selects;
            model.inputSize = side;
            model.input = "input_image";
            model.output = "output_image";
            return model;
        };
        auto peopleModel = modelFor("people.onnx", onnxModel(TestModel::Brightness, 40), 40, "people");
        peopleModel.training = "trained on test data, for tests only";
        const std::vector<automask::Model> models{modelFor("bright.onnx", onnxModel(TestModel::Brightness, 64), 64),
                                                  modelFor("slow.onnx", onnxModel(TestModel::Slow, 512, 400), 512),
                                                  modelFor("sky.onnx", onnxModel(TestModel::Brightness, 48), 48, "sky"),
                                                  peopleModel};
        QVERIFY(written);
        QVERIFY(write(dir.filePath("other.onnx"), onnxModel(TestModel::Brightness, 32)));

        Theme theme(dir.path());
        Backend backend;
        backend.autoMasks().setModels(models);
        CatalogTestPicker picker;
        backend.setPicker(&picker);
        QQmlApplicationEngine engine;
        engine.addImageProvider("photos", new PhotoProvider(backend));
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window && QTest::qWaitForWindowExposed(window));
        window->resize(1160, 1400);
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        // A bright subject at the left on a black ground (the test model's coverage is brightness),
        // and a second photo.
        QImage photo(300, 200, QImage::Format_RGB32);
        photo.fill(qRgb(0, 0, 0));
        for (int y = 40; y < 160; ++y)
            for (int x = 30; x < 130; ++x)
                photo.setPixel(x, y, qRgb(225, 225, 225));
        const auto path = dir.filePath("photo.png"), second = dir.filePath("second.png");
        QVERIFY(photo.save(path));
        // Not the same bytes, or import skips it as a duplicate.
        QImage other = photo;
        other.setPixel(0, 0, qRgb(1, 0, 0));
        QVERIFY(other.save(second));
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(path), QUrl::fromLocalFile(second)});
        QTRY_VERIFY(backend.sourceReady() && !backend.catalogSaving());
        QTRY_COMPARE(backend.photoModel()->rowCount(), 2);

        auto *tabs = item(window->contentItem(), "adjustmentPanel");
        auto *panel = item(window->contentItem(), "maskPanel");
        QVERIFY(tabs && panel);
        showPanel(tabs, "masks");
        QTRY_VERIFY(panel->isVisible());
        const auto click = [&](const QString &name) {
            QQuickItem *button = nullptr;
            const auto center = [&] { return button->mapToScene(QPointF(button->width() / 2, button->height() / 2)).toPoint(); };
            [&] {
                QTRY_VERIFY(!QQuickTest::qIsPolishScheduled(window) && (button = item(window->contentItem(), name)) &&
                            scrollIntoView(button) && button->isVisible() && button->isEnabled() &&
                            QRect(QPoint(0, 0), window->size()).contains(center()));
            }();
            if (button)
                QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center());
            return button != nullptr;
        };

        // No model: Select subject is off, and the tab names the model and offers its file.
        auto *select = item(window->contentItem(), "addSubjectMask");
        QVERIFY(select && select->isVisible() && !select->isEnabled());
        QVERIFY(!backend.subjectModelReady());
        QVERIFY(!backend.selectAuto("subject"));
        QVERIFY(click("chooseAutoModel"));
        QCOMPARE(picker.maskModelRequests, 1);
        // A file not in the list is refused, and nothing is kept.
        backend.chooseAutoModelFrom(QUrl::fromLocalFile(dir.filePath("other.onnx")));
        QTRY_VERIFY(!backend.autoModelChecking());
        QVERIFY(!backend.subjectModelReady());
        QVERIFY(backend.autoMaskMessage().contains("isn't a model Photo Lab knows"));
        // Each kind's model by name and file: "A, B and C".
        QVERIFY2(backend.autoMaskMessage().endsWith("It knows Test model (test.onnx), Test model (test.onnx) and Test model (test.onnx)."),
                 qPrintable(backend.autoMaskMessage()));
        QVERIFY(!QFile::exists(AutoMasks::settingsPath()));
        // The model: ready, and kept for the next start.
        backend.chooseAutoModelFrom(QUrl::fromLocalFile(dir.filePath("bright.onnx")));
        QTRY_VERIFY(!backend.autoModelChecking());
        QVERIFY2(backend.subjectModelReady(), qPrintable(backend.autoMaskMessage()));
        QVERIFY(QFile::exists(AutoMasks::settingsPath()));
        QTRY_VERIFY(select->isEnabled());
        // The sky's model is still missing, so the button stays for it.
        QTRY_VERIFY(!item(window->contentItem(), "subjectModelNeeded")->isVisible());
        QVERIFY(item(window->contentItem(), "skyModelNeeded")->isVisible());
        QVERIFY(item(window->contentItem(), "chooseAutoModel")->isVisible());
        QVERIFY(!item(window->contentItem(), "addSkyMask")->isEnabled());
        QVERIFY(item(window->contentItem(), "addBackgroundMask")->isEnabled());
        QVERIFY(!backend.selectAuto("sky"));
        QVERIFY(!backend.selectAuto("people"));
        QVERIFY(item(window->contentItem(), "peopleModelNeeded")->isVisible());
        // The data that trained a model is named beside its license, and only when given.
        QCOMPARE(item(window->contentItem(), "peopleModelNeeded")->property("text").toString(),
                 QString("Select people needs the Test model model file (MIT license; trained on test data, for tests only)."));
        QVERIFY(item(window->contentItem(), "skyModelNeeded")->property("text").toString().endsWith("(MIT license)."));
        QVERIFY(!item(window->contentItem(), "addPeopleMask")->isEnabled());

        // Select subject: one step, a Subject mask over the bright subject.
        const int steps = backend.historySteps().size();
        const QImage before = backend.preview();
        QSignalSpy selected(&backend, &Backend::autoMaskSelected);
        QVERIFY(click("addSubjectMask"));
        QTRY_COMPARE(selected.size(), 1);
        QCOMPARE(selected[0][0].toInt(), 0);
        QCOMPARE(backend.masks().size(), 1);
        const auto mask = backend.masks()[0].toMap();
        QCOMPARE(mask.value("name").toString(), QString("Subject 1"));
        QCOMPARE(mask.value("kind").toString(), QString("subject"));
        QCOMPARE(backend.historySteps().size(), steps + 1);
        QCOMPARE(panel->property("chosen").toInt(), 0);
        QTRY_VERIFY(panel->property("autoChosen").toBool());
        QVERIFY(!item(window->contentItem(), "maskHandle0") || !item(window->contentItem(), "maskHandle0")->isVisible());
        // Brightened where the subject is, not elsewhere.
        auto *local = item(window->contentItem(), "maskLocal0");
        QVERIFY(local);
        local->setProperty("value", 60);
        QVERIFY(QMetaObject::invokeMethod(local, "moved"));
        backend.finishAdjustment();
        QTRY_VERIFY(backend.preview() != before);
        const QImage lit = backend.preview();
        const QPoint subject(lit.width() * 80 / 300, lit.height() / 2), ground(lit.width() * 250 / 300, lit.height() / 2);
        QVERIFY(qGreen(lit.pixel(subject)) > qGreen(before.pixel(subject)) + 5);
        QCOMPARE(lit.pixel(ground), before.pixel(ground));
        // Undo removes it in one step; redo brings it back.
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(backend.masks().size(), 0);
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_COMPARE(backend.masks().size(), 1);
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_COMPARE(backend.masks()[0].toMap().value("local").toList()[0].toInt(), 60);

        // Corrected with the brush: Subtract offers it, and the subject's part stays.
        QVERIFY(click("combineSubtract"));
        QVERIFY(click("combineKind2"));
        QTRY_COMPARE(backend.masks()[0].toMap().value("parts").toList().size(), 2);
        QTRY_VERIFY(panel->property("brushChosen").toBool());
        // The combine menus offer Subject too: intersected, a third part, chosen.
        QTRY_VERIFY(!window->findChild<QObject *>("combineKinds")->property("visible").toBool());
        selected.clear();
        QVERIFY(click("combineIntersect"));
        QTRY_VERIFY(item(window->contentItem(), "combineKind5"));
        QCOMPARE(item(window->contentItem(), "combineKind5")->property("text").toString(), QString("Subject"));
        QVERIFY(click("combineKind5"));
        QTRY_COMPARE(selected.size(), 1);
        const auto parts = backend.masks()[0].toMap().value("parts").toList();
        QCOMPARE(parts.size(), 3);
        QCOMPARE(parts[2].toMap().value("kind").toString(), QString("subject"));
        QCOMPARE(parts[2].toMap().value("mode").toString(), QString("intersect"));
        QTRY_COMPARE(panel->property("chosenPart").toInt(), 2);

        // Cancel while the slow model runs: nothing changes.
        const QString slowPath = dir.filePath("slow.onnx");
        backend.chooseAutoModelFrom(QUrl::fromLocalFile(slowPath));
        QTRY_VERIFY(!backend.autoModelChecking());
        QVERIFY(backend.subjectModelReady());
        const auto masksBefore = backend.masks();
        const int stepsBefore = backend.historySteps().size();
        selected.clear();
        QVERIFY(click("addSubjectMask"));
        QTRY_VERIFY(backend.autoMaskRunning());
        QVERIFY(!select->isEnabled());
        QVERIFY(click("cancelAutoMask"));
        QTRY_COMPARE(selected.size(), 1);
        QCOMPARE(selected[0][0].toInt(), -1);
        QVERIFY(!backend.autoMaskRunning());
        QVERIFY(backend.autoMaskMessage().contains("canceled"));
        QCOMPARE(backend.masks(), masksBefore);
        QCOMPARE(backend.historySteps().size(), stepsBefore);
        // Another photo opened while it runs: dropped, nothing changes on either photo.
        selected.clear();
        QVERIFY(backend.selectAuto("subject"));
        backend.select(1);
        QTRY_COMPARE(selected.size(), 1);
        QCOMPARE(selected[0][0].toInt(), -1);
        QVERIFY(backend.masks().isEmpty());
        backend.select(0);
        QTRY_COMPARE(backend.masks(), masksBefore);
        // The model file gone: Select subject is off again, and offers the file.
        QVERIFY(QFile::remove(slowPath));
        QVERIFY(!backend.subjectModelReady());
        QVERIFY(!backend.selectAuto("subject"));
        QCOMPARE(backend.masks(), masksBefore);
        // A fresh start reads the kept choice.
        {
            backend.chooseAutoModelFrom(QUrl::fromLocalFile(dir.filePath("bright.onnx")));
            QTRY_VERIFY(backend.subjectModelReady());
            Backend again;
            QCOMPARE(again.autoMasks().modelPath("subject"), dir.filePath("bright.onnx"));
        }
        // Four selections on the photo: a fifth is refused before the model runs (review of #220).
        // The photo opened again above must be developed first: a selection runs on its preview
        // (it failed on a busy CI runner without this).
        QTRY_VERIFY(backend.sourceReady() && !backend.busy());
        QCOMPARE(panel->property("autoMaskCount").toInt(), 2);
        for (int n = 0; n < 2; ++n) {
            selected.clear();
            QVERIFY(backend.selectAuto("subject"));
            QTRY_COMPARE(selected.size(), 1);
            QVERIFY(selected[0][0].toInt() >= 0);
        }
        QTRY_COMPARE(panel->property("autoMaskCount").toInt(), 4);
        QTRY_VERIFY(!select->isEnabled());
        QVERIFY(!backend.selectAuto("subject"));
        QVERIFY(!backend.autoMaskRunning());
        QVERIFY(backend.autoMaskMessage().contains("at most 4 automatic selections"));

        // Slice 2 on the second photo: the sky's model, chosen with the same button, is kept beside
        // the subject's; Select sky and Select background each add a mask in one step, and the
        // combine menus offer both.
        backend.select(1);
        QTRY_VERIFY(backend.masks().isEmpty());
        backend.chooseAutoModelFrom(QUrl::fromLocalFile(dir.filePath("sky.onnx")));
        QTRY_VERIFY(!backend.autoModelChecking());
        QVERIFY2(backend.skyModelReady(), qPrintable(backend.autoMaskMessage()));
        QVERIFY(backend.subjectModelReady());
        // The people's model is still missing, so the button stays for it.
        QTRY_VERIFY(!item(window->contentItem(), "skyModelNeeded")->isVisible());
        QVERIFY(item(window->contentItem(), "peopleModelNeeded")->isVisible());
        QVERIFY(item(window->contentItem(), "chooseAutoModel")->isVisible());
        {
            Backend again;
            QCOMPARE(again.autoMasks().modelPath("subject"), dir.filePath("bright.onnx"));
            QCOMPARE(again.autoMasks().modelPath("sky"), dir.filePath("sky.onnx"));
        }
        // A later Photo Lab's key in models.json stays when this build saves its own.
        {
            QFile file(AutoMasks::settingsPath());
            QVERIFY(file.open(QIODevice::ReadOnly));
            QJsonObject settings = QJsonDocument::fromJson(file.readAll()).object();
            file.close();
            settings.insert("animals", "/later/animals.onnx");
            QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
            QVERIFY(file.write(QJsonDocument(settings).toJson()) > 0);
            file.close();
            Backend again;
            again.autoMasks().setModels(models);
            again.chooseAutoModelFrom(QUrl::fromLocalFile(dir.filePath("bright.onnx")));
            QTRY_VERIFY(!again.autoModelChecking());
            QVERIFY(again.subjectModelReady());
            QVERIFY(file.open(QIODevice::ReadOnly));
            const QJsonObject saved = QJsonDocument::fromJson(file.readAll()).object();
            QCOMPARE(saved.value("animals").toString(), QString("/later/animals.onnx"));
            QCOMPARE(saved.value("sky").toString(), dir.filePath("sky.onnx"));
            QCOMPARE(saved.value("subject").toString(), dir.filePath("bright.onnx"));
        }
        // A models.json over 64 KiB is read whole, and one that isn't a JSON object is never
        // replaced: choosing a model says so and leaves the file's bytes as they were.
        {
            QFile file(AutoMasks::settingsPath());
            QVERIFY(file.open(QIODevice::ReadOnly));
            const QByteArray good = file.readAll();
            QJsonObject settings = QJsonDocument::fromJson(good).object();
            file.close();
            settings.insert("notes", QString(100 * 1024, 'x'));
            QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
            QVERIFY(file.write(QJsonDocument(settings).toJson()) > 100 * 1024);
            file.close();
            {
                Backend again;
                QCOMPARE(again.autoMasks().modelPath("sky"), dir.filePath("sky.onnx"));
                again.autoMasks().setModels(models);
                again.chooseAutoModelFrom(QUrl::fromLocalFile(dir.filePath("bright.onnx")));
                QTRY_VERIFY(!again.autoModelChecking());
                QVERIFY(again.subjectModelReady());
                QVERIFY(file.open(QIODevice::ReadOnly));
                QCOMPARE(QJsonDocument::fromJson(file.readAll()).object().value("notes").toString().size(), 100 * 1024);
                file.close();
            }
            const QByteArray broken = good.left(good.size() / 2);
            QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
            QVERIFY(file.write(broken) == broken.size());
            file.close();
            {
                Backend again;
                QVERIFY(!again.subjectModelReady());
                again.autoMasks().setModels(models);
                again.chooseAutoModelFrom(QUrl::fromLocalFile(dir.filePath("bright.onnx")));
                QTRY_VERIFY(!again.autoModelChecking());
                QVERIFY(!again.subjectModelReady());
                QVERIFY2(again.autoMaskMessage().contains("couldn't read its settings file"),
                         qPrintable(again.autoMaskMessage()));
                QVERIFY(file.open(QIODevice::ReadOnly));
                QCOMPARE(file.readAll(), broken);
                file.close();
            }
            QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
            QVERIFY(file.write(good) == good.size());
            file.close();
        }
        const int skySteps = backend.historySteps().size();
        selected.clear();
        QVERIFY(click("addSkyMask"));
        QTRY_COMPARE(selected.size(), 1);
        QCOMPARE(selected[0][0].toInt(), 0);
        QCOMPARE(backend.historySteps().size(), skySteps + 1);
        auto sky = backend.masks()[0].toMap();
        QCOMPARE(sky.value("name").toString(), QString("Sky 1"));
        QCOMPARE(sky.value("kind").toString(), QString("sky"));
        QTRY_VERIFY(panel->property("autoChosen").toBool());
        selected.clear();
        QVERIFY(click("addBackgroundMask"));
        QTRY_COMPARE(selected.size(), 1);
        QCOMPARE(selected[0][0].toInt(), 1);
        const auto background = backend.masks()[1].toMap();
        QCOMPARE(background.value("name").toString(), QString("Background 1"));
        QCOMPARE(background.value("kind").toString(), QString("subject"));
        // One part: inverted as a whole, so it stays a version 1 mask.
        QVERIFY(background.value("invert").toBool());
        QVERIFY(!background.value("parts").toList()[0].toMap().value("invert").toBool());
        // The weights: the sky's map is the test model's (the bright figure), the background's the
        // rest of the photo.
        const auto weight = [&](int index, double x, double y) {
            const QImage overlay = backend.maskOverlay(index);
            return qAlpha(overlay.pixel(int(x * overlay.width()), int(y * overlay.height())));
        };
        // (The overlay is at most half opaque, and the figure's brightness, 225, is 0.88 coverage.)
        QVERIFY(weight(0, 80 / 300.0, 0.5) > 100);
        QCOMPARE(weight(0, 250 / 300.0, 0.5), 0);
        QVERIFY(weight(1, 80 / 300.0, 0.5) < 20);
        QCOMPARE(weight(1, 250 / 300.0, 0.5), 128);
        // The hint: the background's says a brush added takes away from it; an inverted sky's doesn't.
        const auto hint = [&] { return item(window->contentItem(), "maskHint")->property("text").toString(); };
        QTRY_VERIFY(hint().contains("everything else"));
        panel->setProperty("chosen", 0);
        QVERIFY(backend.setMaskInvert(0, true));
        QTRY_VERIFY(hint().contains("found this sky"));
        QVERIFY(backend.setMaskInvert(0, false));
        // The combine menus: Sky added, Background subtracted from the sky mask.
        panel->setProperty("chosen", 0);
        selected.clear();
        QVERIFY(click("combineAdd"));
        QTRY_VERIFY(item(window->contentItem(), "combineKind6"));
        QCOMPARE(item(window->contentItem(), "combineKind6")->property("text").toString(), QString("Sky"));
        QVERIFY(click("combineKind6"));
        QTRY_COMPARE(selected.size(), 1);
        QTRY_VERIFY(!window->findChild<QObject *>("combineKinds")->property("visible").toBool());
        selected.clear();
        QVERIFY(click("combineSubtract"));
        QTRY_VERIFY(item(window->contentItem(), "combineKind8"));
        QCOMPARE(item(window->contentItem(), "combineKind8")->property("text").toString(), QString("Background"));
        // People is listed, and off without its model.
        QCOMPARE(item(window->contentItem(), "combineKind7")->property("text").toString(), QString("People"));
        QVERIFY(!item(window->contentItem(), "combineKind7")->isEnabled());
        QVERIFY(click("combineKind8"));
        QTRY_COMPARE(selected.size(), 1);
        const auto skyParts = backend.masks()[0].toMap().value("parts").toList();
        QCOMPARE(skyParts.size(), 3);
        QCOMPARE(skyParts[1].toMap().value("kind").toString(), QString("sky"));
        QCOMPARE(skyParts[1].toMap().value("mode").toString(), QString("add"));
        QVERIFY(!skyParts[1].toMap().value("invert").toBool());
        QCOMPARE(skyParts[2].toMap().value("kind").toString(), QString("subject"));
        QCOMPARE(skyParts[2].toMap().value("mode").toString(), QString("subtract"));
        QVERIFY(skyParts[2].toMap().value("invert").toBool());
        // The hints of a mask with more than one part (follow-up of #222): an inverted part says it
        // covers everything else; only a Background mask's first part gets the background's hint.
        panel->setProperty("chosen", 0);
        panel->setProperty("chosenPart", 2);
        QTRY_VERIFY(hint().contains("found the subject, and this part is inverted"));
        panel->setProperty("chosenPart", 1);
        QTRY_VERIFY(hint().contains("found this sky"));
        QVERIFY(backend.setMaskPartInvert(0, 1, true));
        QTRY_VERIFY(hint().contains("found the sky, and this part is inverted"));
        QVERIFY(backend.setMaskPartInvert(0, 1, false));
        QVERIFY(backend.setMaskInvert(0, true));
        panel->setProperty("chosenPart", 2);
        QTRY_VERIFY(hint().contains("found the subject, and this part is inverted"));
        panel->setProperty("chosenPart", 1);
        QTRY_VERIFY(hint().contains("found this sky"));
        QVERIFY(backend.setMaskPartInvert(0, 2, false));
        panel->setProperty("chosenPart", 2);
        QTRY_VERIFY(hint().contains("found this subject"));
        QVERIFY(backend.setMaskPartInvert(0, 2, true));
        QVERIFY(backend.setMaskInvert(0, false));
        // The Background mask with a brush below: still the background's hint. Its subject part
        // inverted as well cancels out, so the part's own hint shows.
        QCOMPARE(backend.addMaskPart(1, 2, 0), 1);
        panel->setProperty("chosen", 1);
        panel->setProperty("chosenPart", 0);
        QTRY_VERIFY(hint().contains("takes away from the background"));
        panel->setProperty("chosenPart", 1);
        QTRY_VERIFY(hint().contains("Paint on the photo"));
        panel->setProperty("chosenPart", 0);
        QVERIFY(backend.setMaskPartInvert(1, 0, true));
        QTRY_VERIFY(hint().contains("found the subject, and this part is inverted"));
        QTRY_COMPARE(panel->property("autoMaskCount").toInt(), 4);
        QTRY_VERIFY(!item(window->contentItem(), "addSkyMask")->isEnabled());
        // A selection runs only its own kind's model: the subject's file replaced by the sky's
        // model is refused, and nothing changes.
        QVERIFY(backend.removeMask(1));
        QVERIFY(QFile::remove(dir.filePath("bright.onnx")));
        QVERIFY(QFile::copy(dir.filePath("sky.onnx"), dir.filePath("bright.onnx")));
        const auto skyMasks = backend.masks();
        selected.clear();
        QVERIFY(backend.selectAuto("subject"));
        QTRY_COMPARE(selected.size(), 1);
        QCOMPARE(selected[0][0].toInt(), -1);
        QVERIFY(backend.autoMaskMessage().contains("changed"));
        QCOMPARE(backend.masks(), skyMasks);

        // Slice 3: the people's model, chosen with the same button; Select people adds a People
        // mask in one step, over the bright figure, and the combine menu offers it.
        QTRY_COMPARE(panel->property("autoMaskCount").toInt(), 3);
        backend.chooseAutoModelFrom(QUrl::fromLocalFile(dir.filePath("people.onnx")));
        QTRY_VERIFY(!backend.autoModelChecking());
        QVERIFY2(backend.peopleModelReady(), qPrintable(backend.autoMaskMessage()));
        QVERIFY(backend.skyModelReady());
        QTRY_VERIFY(!item(window->contentItem(), "peopleModelNeeded")->isVisible());
        // Select object's files are still missing, so the button stays for them.
        QVERIFY(item(window->contentItem(), "objectModelNeeded")->isVisible());
        QVERIFY(item(window->contentItem(), "chooseAutoModel")->isVisible());
        {
            Backend again;
            QCOMPARE(again.autoMasks().modelPath("people"), dir.filePath("people.onnx"));
        }
        const int peopleSteps = backend.historySteps().size();
        selected.clear();
        QVERIFY(click("addPeopleMask"));
        QTRY_COMPARE(selected.size(), 1);
        QCOMPARE(selected[0][0].toInt(), 1);
        QCOMPARE(backend.historySteps().size(), peopleSteps + 1);
        const auto people = backend.masks()[1].toMap();
        QCOMPARE(people.value("name").toString(), QString("People 1"));
        QCOMPARE(people.value("kind").toString(), QString("people"));
        QVERIFY(!people.value("invert").toBool());
        QVERIFY(weight(1, 80 / 300.0, 0.5) > 100);
        QCOMPARE(weight(1, 250 / 300.0, 0.5), 0);
        panel->setProperty("chosen", 1);
        QTRY_VERIFY(hint().contains("found the people in this photo"));
        QTRY_COMPARE(panel->property("autoMaskCount").toInt(), 4);
        QTRY_VERIFY(!item(window->contentItem(), "addPeopleMask")->isEnabled());
        // With room again, People from the combine menu adds a part to the chosen mask.
        QVERIFY(backend.removeMask(0));
        QTRY_COMPARE(panel->property("autoMaskCount").toInt(), 1);
        panel->setProperty("chosen", 0);
        // The panel shows the People mask before its menu opens.
        QTRY_VERIFY(hint().contains("found the people in this photo"));
        selected.clear();
        // Offscreen, a click here right after the masks change is lost about one run in six (the menu
        // never shows: no aboutToShow), so it is clicked again until the menu opens.
        auto *kinds = window->findChild<QObject *>("combineKinds");
        for (int tries = 0; tries < 5 && !kinds->property("opened").toBool(); ++tries) {
            QVERIFY(click("combineAdd"));
            QTest::qWaitFor([&] { return kinds->property("opened").toBool(); }, 1000);
        }
        QVERIFY(kinds->property("opened").toBool());
        QTRY_VERIFY(item(window->contentItem(), "combineKind7")->isEnabled());
        QVERIFY(click("combineKind7"));
        QTRY_COMPARE(selected.size(), 1);
        const auto peopleParts = backend.masks()[0].toMap().value("parts").toList();
        QCOMPARE(peopleParts.size(), 2);
        QCOMPARE(peopleParts[1].toMap().value("kind").toString(), QString("people"));
        QCOMPARE(peopleParts[1].toMap().value("mode").toString(), QString("add"));
        // A photo with nothing to select (darkened until the test model finds nothing): no empty
        // mask is added, and the message says so (review of #224).
        backend.adjust(Adjustments::Exposure, -300);
        backend.finishAdjustment();
        const auto beforeEmpty = backend.masks();
        const int emptySteps = backend.historySteps().size();
        selected.clear();
        QVERIFY(backend.selectAuto("people"));
        QTRY_COMPARE(selected.size(), 1);
        QCOMPARE(selected[0][0].toInt(), -1);
        QCOMPARE(backend.autoMaskMessage(), QString("The model found no people in this photo. Nothing changed."));
        QCOMPARE(backend.masks(), beforeEmpty);
        QCOMPARE(backend.historySteps().size(), emptySteps);
        // (The subject's file is the sky's model since the check above: put it back.)
        QVERIFY(QFile::remove(dir.filePath("bright.onnx")));
        QVERIFY(write(dir.filePath("bright.onnx"), onnxModel(TestModel::Brightness, 64)));
        selected.clear();
        QVERIFY(backend.selectAuto("subject", -1, 0, true));
        QTRY_COMPARE(selected.size(), 1);
        QCOMPARE(selected[0][0].toInt(), -1);
        QVERIFY(backend.autoMaskMessage().contains("found no subject"));
        QCOMPARE(backend.masks(), beforeEmpty);
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
    }

    void effectsSectionMakesLensBlur() {
        // Issue #25: without the depth model, the Effects tab's Lens blur names it (with its training
        // data) and offers its file, whose messages stay on this tab; Make depth map then runs it and
        // keeps the map as one undo step, blurring the far half; a slider drag is one step; Focus is
        // set by a pick; Visualize depth shows the map; Remove and undo take it away; a model that
        // finds no depth changes nothing.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray previousConfig = qgetenv("XDG_CONFIG_HOME");
        const bool hadPreviousConfig = qEnvironmentVariableIsSet("XDG_CONFIG_HOME");
        const auto restoreConfig = qScopeGuard([&] {
            hadPreviousConfig ? qputenv("XDG_CONFIG_HOME", previousConfig) : qunsetenv("XDG_CONFIG_HOME");
        });
        qputenv("XDG_CONFIG_HOME", dir.filePath("config").toUtf8());
        const auto depthModel = [&](const QString &name, const QByteArray &bytes) {
            automask::Model model;
            model.id = "test-" + QFileInfo(name).baseName();
            model.name = "Test depth";
            model.license = "Apache-2.0";
            model.training = "trained on test data, for tests only";
            model.source = "https://example.invalid/model.onnx";
            model.sha256 = QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
            model.bytes = bytes.size();
            model.select = "depth";
            model.inputSize = 518;
            model.input = "pixel_values";
            model.output = "predicted_depth";
            return write(dir.filePath(name), bytes) ? model : automask::Model{};
        };
        const std::vector<automask::Model> models{depthModel("depth.onnx", onnxDepthModel()),
                                                  depthModel("flat.onnx", onnxDepthModel(true))};
        QVERIFY(!models[0].id.isEmpty() && !models[1].id.isEmpty());

        Theme theme(dir.path());
        Backend backend;
        backend.autoMasks().setModels(models);
        CatalogTestPicker picker;
        backend.setPicker(&picker);
        QQmlApplicationEngine engine;
        engine.addImageProvider("photos", new PhotoProvider(backend));
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window && QTest::qWaitForWindowExposed(window));
        window->resize(1160, 1400);
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        // A bright (near, by the test model) checkerboard at the left, a dark (far) one at the right.
        QImage photo(320, 200, QImage::Format_RGB32);
        for (int y = 0; y < photo.height(); ++y)
            for (int x = 0; x < photo.width(); ++x) {
                const bool check = ((x / 4) + (y / 4)) % 2;
                photo.setPixel(x, y, x < 160 ? (check ? qRgb(255, 255, 255) : qRgb(190, 190, 190))
                                             : (check ? qRgb(70, 70, 70) : qRgb(0, 0, 0)));
            }
        const auto path = dir.filePath("photo.png");
        QVERIFY(photo.save(path));
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(path)});
        QTRY_VERIFY(backend.sourceReady() && !backend.catalogSaving());

        auto *tabs = item(window->contentItem(), "adjustmentPanel");
        auto *panel = item(window->contentItem(), "lensBlurPanel");
        QVERIFY(tabs && panel);
        showPanel(tabs, "effects");
        QTRY_VERIFY(panel->isVisible());
        const auto click = [&](const QString &name) {
            QQuickItem *button = nullptr;
            const auto center = [&] { return button->mapToScene(QPointF(button->width() / 2, button->height() / 2)).toPoint(); };
            [&] {
                QTRY_VERIFY(!QQuickTest::qIsPolishScheduled(window) && (button = item(window->contentItem(), name)) &&
                            scrollIntoView(button) && button->isVisible() && button->isEnabled() &&
                            QRect(QPoint(0, 0), window->size()).contains(center()));
            }();
            if (button)
                QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center());
            return button != nullptr;
        };
        const auto spreadAt = [](const QImage &image, int left, int right) {
            double sum = 0, squares = 0;
            int n = 0;
            for (int y = image.height() / 4; y < image.height() * 3 / 4; ++y)
                for (int x = image.width() * left / 320; x < image.width() * right / 320; ++x) {
                    const double v = qGray(image.pixel(x, y));
                    sum += v;
                    squares += v * v;
                    ++n;
                }
            return std::sqrt(std::max(0.0, squares / n - (sum / n) * (sum / n)));
        };

        // No model: it is named, with its license and training data, and its file is offered.
        QVERIFY(!backend.depthModelReady());
        QVERIFY(!item(window->contentItem(), "makeDepthMap")->isVisible());
        QTRY_VERIFY(item(window->contentItem(), "depthModelNeeded")->isVisible());
        QVERIFY2(item(window->contentItem(), "depthModelNeeded")->property("text").toString().startsWith(
                     "Lens blur needs the Test depth model file (Apache-2.0 license; trained on test data, for tests only)."),
                 qPrintable(item(window->contentItem(), "depthModelNeeded")->property("text").toString()));
        QVERIFY(!backend.makeDepthMap());
        QVERIFY(click("chooseDepthModel"));
        QCOMPARE(picker.maskModelRequests, 1);
        backend.chooseAutoModelFrom(QUrl::fromLocalFile(dir.filePath("depth.onnx")));
        QTRY_VERIFY(!backend.autoModelChecking());
        QVERIFY2(backend.depthModelReady(), qPrintable(backend.depthMessage()));
        // Its message is this tab's, not the Masks tab's.
        QVERIFY(backend.depthMessage().contains("is ready"));
        QVERIFY(backend.autoMaskMessage().isEmpty());
        QCOMPARE(backend.autoMasks().modelPath("depth"), dir.filePath("depth.onnx"));
        QTRY_VERIFY(!item(window->contentItem(), "depthModelNeeded")->isVisible());

        // Make depth map: one step, the far half blurred and the near half as it was.
        const int steps = backend.historySteps().size();
        const QImage before = backend.preview();
        QVERIFY(!backend.lensBlur().value("present").toBool());
        QVERIFY(click("makeDepthMap"));
        QTRY_VERIFY(backend.lensBlur().value("present").toBool());
        QTRY_VERIFY(!backend.depthRunning());
        QVERIFY2(backend.depthMessage().isEmpty(), qPrintable(backend.depthMessage()));
        QCOMPARE(backend.historySteps().size(), steps + 1);
        QCOMPARE(backend.lensBlur().value("amount").toInt(), 50);
        // History names the step.
        QCOMPARE(backend.historySteps().last().toMap().value("groups").toStringList(), QStringList{"Lens blur"});
        QTRY_VERIFY(backend.preview() != before);
        const QImage blurred = backend.preview();
        QVERIFY2(spreadAt(blurred, 220, 300) < spreadAt(before, 220, 300) / 3,
                 qPrintable(QString("%1 %2").arg(spreadAt(blurred, 220, 300)).arg(spreadAt(before, 220, 300))));
        QCOMPARE(blurred.copy(0, 0, blurred.width() / 4, blurred.height()), before.copy(0, 0, before.width() / 4, before.height()));

        // A slider drag is one step.
        auto *amount = item(window->contentItem(), "lensBlurSlider0");
        QVERIFY(amount && scrollIntoView(amount));
        QTRY_VERIFY(amount->isVisible());
        // The slider moved once, released: one step.
        amount->setProperty("value", 60);
        QVERIFY(QMetaObject::invokeMethod(amount, "moved"));
        QTRY_COMPARE(backend.lensBlur().value("amount").toInt(), 60);
        QCOMPARE(backend.historySteps().size(), steps + 2);
        // A drag: calls for one field are one step until it ends.
        for (const int value : {70, 75, 80})
            QVERIFY(backend.setLensBlur(0, value));
        backend.finishAdjustment();
        QCOMPARE(backend.lensBlur().value("amount").toInt(), 80);
        QCOMPARE(backend.historySteps().size(), steps + 3);
        QTRY_COMPARE(item(window->contentItem(), "lensBlurValue0")->property("text").toString(), QString("80"));
        QVERIFY(!backend.setLensBlur(0, 101));
        QVERIFY(!backend.setLensBlur(4, 10));

        // Pick: the picker turns on, and a pick on the far half focuses there, one step.
        QVERIFY(click("pickFocus"));
        QTRY_VERIFY(window->property("pickingFocus").toBool());
        QTRY_VERIFY(item(window->contentItem(), "focusHint")->isVisible());
        QCOMPARE(backend.depthAt(-1, 0.5), -1);
        const int far = backend.depthAt(0.9, 0.5), near = backend.depthAt(0.1, 0.5);
        QVERIFY2(far < 25 && near > 70, qPrintable(QString("%1 %2").arg(far).arg(near)));
        auto *pointPicker = item(window->contentItem(), "neutralPicker");
        QTRY_VERIFY(pointPicker && pointPicker->isVisible());
        // A click lands on a whole pixel, and the photo's texture has another depth a pixel away: take one
        // by the point whose depth is the one meant, wherever the layout puts the photo.
        QPoint clicked = pointPicker->mapToScene(QPointF(pointPicker->width() * 0.9, pointPicker->height() / 2)).toPoint();
        const auto depthUnder = [&](QPoint at) {
            const QPointF within = pointPicker->mapFromScene(at);
            return backend.depthAt(within.x() / pointPicker->width(), within.y() / pointPicker->height());
        };
        const QPoint middle = clicked;
        for (int place = 0; place < 169 && depthUnder(clicked) != far; ++place)
            clicked = middle + QPoint(place % 13 - 6, place / 13 - 6);
        QCOMPARE(depthUnder(clicked), far);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, clicked);
        QTRY_VERIFY(!window->property("pickingFocus").toBool());
        QTRY_COMPARE(backend.lensBlur().value("focus").toInt(), far);
        // Another tab ends picking.
        QVERIFY(click("pickFocus"));
        QTRY_VERIFY(window->property("pickingFocus").toBool());
        showPanel(tabs, "develop");
        QTRY_VERIFY(!window->property("pickingFocus").toBool());
        showPanel(tabs, "effects");
        QCOMPARE(backend.historySteps().size(), steps + 4);
        QTRY_VERIFY(spreadAt(backend.preview(), 20, 80) < spreadAt(before, 20, 80) / 3);

        // Visualize depth: the map over the photo, near light and far dark, the far half kept sharp green.
        QVERIFY(click("visualizeDepth"));
        QTRY_VERIFY(item(window->contentItem(), "depthViewImage")->isVisible());
        const QImage view = backend.depthView();
        QVERIFY(!view.isNull());
        const QRgb nearPixel = view.pixel(view.width() / 10, view.height() / 2),
                   farPixel = view.pixel(view.width() * 9 / 10, view.height() / 2);
        QVERIFY(qGray(nearPixel) > qGray(farPixel));
        QVERIFY(qGreen(farPixel) > qRed(farPixel) + 50);
        QCOMPARE(qRed(nearPixel), qGreen(nearPixel));
        QVERIFY(click("visualizeDepth"));
        QTRY_VERIFY(!item(window->contentItem(), "depthViewImage")->isVisible());
        // Off, its image goes (review of #228).
        QTRY_VERIFY(!backend.depthViewHeld());

        // Turned a quarter clockwise, the near (left) half is at the top (review of #228).
        backend.rotate(true);
        QTRY_VERIFY(backend.depthAt(0.5, 0.1) > 70);
        QVERIFY(backend.depthAt(0.5, 0.9) < 25);
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_VERIFY(backend.depthAt(0.1, 0.5) > 70);

        // Undo steps back through each; Remove takes the blur away in one step.
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(backend.lensBlur().value("focus").toInt(), 100);
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_COMPARE(backend.lensBlur().value("focus").toInt(), far);
        // Refine (slice 2): with the focus far, the near half is blurred. The Focus brush dragged over
        // it is one step, drawn as a trail but not developed while painted, and keeps it sharp once
        // done; the Blur brush over the sharp far half blurs it; Erase takes Focus's back; undo each.
        auto *brushOverlay = item(window->contentItem(), "depthBrushOverlay");
        QVERIFY(brushOverlay && !brushOverlay->isVisible());
        panel->setProperty("brushSize", 100);
        QVERIFY(click("focusBrush"));
        QTRY_VERIFY(brushOverlay->isVisible());
        QTRY_VERIFY(item(window->contentItem(), "depthBrushSize")->isVisible());
        const auto on = [&](double x, double y) {
            return brushOverlay->mapToScene(QPointF(x * brushOverlay->width(), y * brushOverlay->height())).toPoint();
        };
        const auto drag = [&](double fromX, double toX) {
            QTest::mouseMove(window, on(fromX, 0.5));
            QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, on(fromX, 0.5));
            for (int i = 1; i <= 8; ++i)
                QTest::mouseMove(window, on(fromX + (toX - fromX) * i / 8, 0.5));
        };
        // The spread of a region well inside a stroke along the middle, in the 320 x 200 photo's pixels.
        const auto spreadIn = [](const QImage &image, int left, int right) {
            double sum = 0, squares = 0;
            int n = 0;
            for (int y = image.height() * 85 / 200; y < image.height() * 115 / 200; ++y)
                for (int x = image.width() * left / 320; x < image.width() * right / 320; ++x) {
                    const double v = qGray(image.pixel(x, y));
                    sum += v;
                    squares += v * v;
                    ++n;
                }
            return std::sqrt(std::max(0.0, squares / n - (sum / n) * (sum / n)));
        };
        const QImage unbrushed = backend.preview();
        const int brushSteps = backend.historyStep();
        QVERIFY(spreadIn(unbrushed, 45, 85) < spreadIn(before, 45, 85) / 3);
        drag(0.1, 0.3);
        QVERIFY(backend.paintingDepth());
        QCOMPARE(backend.preview(), unbrushed);
        QVERIFY(brushOverlay->property("trail").toList().size() > 2);
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, on(0.3, 0.5));
        QTRY_VERIFY(!backend.paintingDepth());
        QCOMPARE(backend.lensBlur().value("focusStrokes").toInt(), 1);
        QCOMPARE(backend.historyStep(), brushSteps + 1);
        QCOMPARE(backend.historySteps().last().toMap().value("groups").toStringList(), QStringList{"Lens blur"});
        QTRY_VERIFY(spreadIn(backend.preview(), 45, 85) > spreadIn(before, 45, 85) * 0.8);
        QTRY_VERIFY(brushOverlay->property("trail").toList().isEmpty());
        // The Blur brush over the sharp far half.
        QVERIFY(click("blurBrush"));
        QTRY_COMPARE(panel->property("brush").toInt(), 1);
        QVERIFY(spreadIn(backend.preview(), 235, 285) > spreadIn(before, 235, 285) * 0.8);
        drag(0.7, 0.9);
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, on(0.9, 0.5));
        QTRY_COMPARE(backend.lensBlur().value("blurStrokes").toInt(), 1);
        QTRY_VERIFY(spreadIn(backend.preview(), 235, 285) < spreadIn(before, 235, 285) / 3);
        // Making the depth map again clears both brushes, keeping the settings, in one step; one undo
        // brings the brushes back.
        {
            const QVariantMap brushed = backend.lensBlur();
            const int step = backend.historyStep();
            QVERIFY(backend.makeDepthMap());
            QTRY_VERIFY(!backend.depthRunning());
            QVERIFY2(backend.depthMessage().isEmpty(), qPrintable(backend.depthMessage()));
            QCOMPARE(backend.lensBlur().value("focusStrokes").toInt(), 0);
            QCOMPARE(backend.lensBlur().value("blurStrokes").toInt(), 0);
            QCOMPARE(backend.historyStep(), step + 1);
            for (const char *key : {"amount", "focus", "range", "transition"})
                QCOMPARE(backend.lensBlur().value(key), brushed.value(key));
            backend.undo();
            QCOMPARE(backend.historyStep(), step);
            QCOMPARE(backend.lensBlur(), brushed);
            QTRY_VERIFY(spreadIn(backend.preview(), 235, 285) < spreadIn(before, 235, 285) / 3);
        }
        // Visualize depth shows them: the Focus stroke green in the near half, the Blur stroke gray in
        // the far half, and the far half above them still green.
        {
            const QImage brushedView = backend.depthView();
            const auto green = [&](double x, double y) {
                const QRgb c = brushedView.pixel(int(x * brushedView.width()), int(y * brushedView.height()));
                return qGreen(c) > qRed(c) + 50;
            };
            QVERIFY(green(0.2, 0.5));
            QVERIFY(!green(0.05, 0.1));
            QVERIFY(!green(0.8, 0.5));
            QVERIFY(green(0.8, 0.1));
        }
        // Erase with the Focus brush where it painted: blurred again.
        QVERIFY(click("focusBrush"));
        QVERIFY(click("depthBrushErase"));
        QTRY_VERIFY(panel->property("brushErase").toBool());
        drag(0.1, 0.3);
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, on(0.3, 0.5));
        QTRY_COMPARE(backend.lensBlur().value("focusStrokes").toInt(), 2);
        QTRY_VERIFY(spreadIn(backend.preview(), 45, 85) < spreadIn(before, 45, 85) / 3);
        QCOMPARE(backend.historyStep(), brushSteps + 3);
        // Undo while the button is still down ends and undoes the stroke; the release clears its trail.
        {
            QVERIFY(click("depthBrushErase"));
            QTRY_VERIFY(!panel->property("brushErase").toBool());
            const int strokes = backend.lensBlur().value("focusStrokes").toInt();
            drag(0.4, 0.6);
            QVERIFY(backend.paintingDepth());
            const int marks = brushOverlay->property("trail").toList().size();
            // One outline for each point the stroke kept, not one per move.
            QVERIFY2(marks >= 2 && marks <= 6, qPrintable(QString::number(marks)));
            QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
            QTRY_VERIFY(!backend.paintingDepth());
            QCOMPARE(backend.lensBlur().value("focusStrokes").toInt(), strokes);
            QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, on(0.6, 0.5));
            QTRY_VERIFY(brushOverlay->property("trail").toList().isEmpty());
            QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
            QTRY_COMPARE(backend.lensBlur().value("focusStrokes").toInt(), strokes + 1);
            QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
            QTRY_COMPARE(backend.lensBlur().value("focusStrokes").toInt(), strokes);
        }
        // Picking the focus puts the brush down; another tab does too.
        QVERIFY(click("pickFocus"));
        QTRY_COMPARE(panel->property("brush").toInt(), -1);
        QTRY_VERIFY(!brushOverlay->isVisible());
        QVERIFY(click("pickFocus"));
        QTRY_VERIFY(!window->property("pickingFocus").toBool());
        QVERIFY(click("blurBrush"));
        showPanel(tabs, "develop");
        QTRY_COMPARE(panel->property("brush").toInt(), -1);
        showPanel(tabs, "effects");
        // Undo each stroke: back to the blur without brushes.
        for (int n = 0; n < 3; ++n)
            QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(backend.lensBlur().value("focusStrokes").toInt(), 0);
        QCOMPARE(backend.lensBlur().value("blurStrokes").toInt(), 0);
        QTRY_COMPARE(backend.preview(), unbrushed);

        // Without the model file, the blur can still be removed (review of #228), and Remove ends
        // picking, as the Pick button goes with the map.
        QVERIFY(QFile::rename(dir.filePath("depth.onnx"), dir.filePath("moved.onnx")));
        QVERIFY(!backend.depthModelReady());
        // The panel learns of it at the next model change: here, a file that can't be read.
        backend.chooseAutoModel("depth");
        backend.chooseAutoModelFrom(QUrl::fromLocalFile(dir.filePath("missing.onnx")));
        QTRY_VERIFY(!backend.autoModelChecking());
        QVERIFY(backend.depthMessage().contains("can't be read"));
        QTRY_VERIFY(item(window->contentItem(), "depthModelNeeded")->isVisible());
        QVERIFY(item(window->contentItem(), "depthModelNeeded")->property("text").toString().startsWith("Making the depth map again needs"));
        QVERIFY(!item(window->contentItem(), "makeDepthMap")->isVisible());
        QVERIFY(click("pickFocus"));
        QTRY_VERIFY(window->property("pickingFocus").toBool());
        QVERIFY(click("removeLensBlur"));
        QTRY_VERIFY(!backend.lensBlur().value("present").toBool());
        QTRY_VERIFY(!window->property("pickingFocus").toBool());
        QCOMPARE(backend.historySteps().size(), steps + 5);
        QTRY_COMPARE(backend.preview(), before);
        QVERIFY(!backend.setLensBlur(0, 40));
        QCOMPARE(backend.depthAt(0.5, 0.5), -1);

        // A model that finds no depth: nothing changes, and the tab says so.
        backend.chooseAutoModelFrom(QUrl::fromLocalFile(dir.filePath("flat.onnx")));
        QTRY_VERIFY(!backend.autoModelChecking());
        QVERIFY(backend.makeDepthMap());
        QTRY_VERIFY(!backend.depthRunning());
        QVERIFY(backend.depthMessage().contains("found no depth"));
        QTRY_VERIFY(item(window->contentItem(), "depthMessage")->isVisible());
        QVERIFY(!backend.lensBlur().value("present").toBool());
        QCOMPARE(backend.historySteps().size(), steps + 5);

        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join("\n")));
        QTRY_VERIFY(!backend.catalogSaving());
    }

    void masksToolSelectsAnObject() {
        // Issue #23 slice 4: Select object names its two missing files, then shows a box on the
        // photo in place of the mask's handles; Escape and Cancel leave it, changing nothing. A drag
        // draws the box, the arrow keys move a focused corner, and Enter there (or Select) runs the
        // model: an Object mask over the box, one undo step. From a combine menu, the box adds a part
        // to the chosen mask. Cancel while the encoder runs changes nothing.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray previousConfig = qgetenv("XDG_CONFIG_HOME");
        const bool hadPreviousConfig = qEnvironmentVariableIsSet("XDG_CONFIG_HOME");
        const auto restoreConfig = qScopeGuard([&] {
            hadPreviousConfig ? qputenv("XDG_CONFIG_HOME", previousConfig) : qunsetenv("XDG_CONFIG_HOME");
        });
        qputenv("XDG_CONFIG_HOME", dir.filePath("config").toUtf8());
        std::vector<automask::Model> models;
        for (const auto &[file, part, bytes] : {std::tuple<QString, QString, QByteArray>("encoder.onnx", "encoder", onnxSamEncoder()),
                                                std::tuple<QString, QString, QByteArray>("decoder.onnx", "decoder", onnxSamDecoder()),
                                                std::tuple<QString, QString, QByteArray>("slow.onnx", "encoder", onnxSamEncoder(300))}) {
            QVERIFY(write(dir.filePath(file), bytes));
            automask::Model model;
            model.id = "test-sam";
            model.name = part == "encoder" ? "Test encoder" : "Test decoder";
            model.license = "MIT";
            model.training = "trained on test data";
            model.source = "https://example.invalid/" + file;
            model.sha256 = QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
            model.bytes = bytes.size();
            model.select = "object";
            model.inputSize = 1024;
            model.part = part;
            model.input = part == "encoder" ? "input_image" : "image_embeddings";
            model.output = part == "encoder" ? "image_embeddings" : "masks";
            models.push_back(model);
        }

        Theme theme(dir.path());
        Backend backend;
        backend.autoMasks().setModels(models);
        QQmlApplicationEngine engine;
        engine.addImageProvider("photos", new PhotoProvider(backend));
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window && QTest::qWaitForWindowExposed(window));
        window->resize(1160, 1400);
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        QImage photo(300, 200, QImage::Format_RGB32);
        photo.fill(qRgb(120, 120, 120));
        const auto path = dir.filePath("photo.png");
        QVERIFY(photo.save(path));
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(path)});
        QTRY_VERIFY(backend.sourceReady() && !backend.catalogSaving());

        auto *tabs = item(window->contentItem(), "adjustmentPanel");
        auto *panel = item(window->contentItem(), "maskPanel");
        QVERIFY(tabs && panel);
        showPanel(tabs, "masks");
        QTRY_VERIFY(panel->isVisible());
        const auto click = [&](const QString &name) {
            QQuickItem *button = nullptr;
            const auto center = [&] { return button->mapToScene(QPointF(button->width() / 2, button->height() / 2)).toPoint(); };
            [&] {
                QTRY_VERIFY(!QQuickTest::qIsPolishScheduled(window) && (button = item(window->contentItem(), name)) &&
                            scrollIntoView(button) && button->isVisible() && button->isEnabled() &&
                            QRect(QPoint(0, 0), window->size()).contains(center()));
            }();
            if (button)
                QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center());
            return button != nullptr;
        };
        const auto needed = [&] { return item(window->contentItem(), "objectModelNeeded"); };

        // Its two files, named while missing, chosen one at a time.
        auto *button = item(window->contentItem(), "addObjectMask");
        QVERIFY(button && button->isVisible() && !button->isEnabled());
        QCOMPARE(needed()->property("text").toString(),
                 QString("Select object needs two files, the Test encoder and the Test decoder (MIT license; trained on test data)."));
        backend.chooseAutoModelFrom(QUrl::fromLocalFile(dir.filePath("encoder.onnx")));
        QTRY_VERIFY(!backend.autoModelChecking());
        QTRY_COMPARE(needed()->property("text").toString(),
                     QString("Select object also needs the Test decoder file (MIT license; trained on test data)."));
        QVERIFY(!button->isEnabled());
        backend.chooseAutoModelFrom(QUrl::fromLocalFile(dir.filePath("decoder.onnx")));
        QTRY_VERIFY(!backend.autoModelChecking());
        QTRY_VERIFY(!needed()->isVisible());
        QTRY_VERIFY(button->isEnabled());

        // The box tool: shown, with the box on the middle of the photo; Escape leaves it.
        auto *overlay = item(window->contentItem(), "objectBoxOverlay");
        QVERIFY(overlay);
        QVERIFY(!overlay->isVisible());
        QVERIFY(click("addObjectMask"));
        QTRY_VERIFY(overlay->isVisible() && overlay->width() > 100);
        QVERIFY(item(window->contentItem(), "objectBoxTool")->isVisible());
        QVERIFY(!button->isEnabled());
        QCOMPARE(panel->property("objectBox").toList(), (QVariantList{0.25, 0.25, 0.75, 0.75}));
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!overlay->isVisible());
        QVERIFY(!panel->property("drawingBox").toBool());
        QVERIFY(backend.masks().isEmpty());
        // Cancel leaves it too.
        QVERIFY(click("addObjectMask"));
        QTRY_VERIFY(overlay->isVisible());
        QVERIFY(click("cancelObjectBox"));
        QTRY_VERIFY(!overlay->isVisible());
        QVERIFY(backend.masks().isEmpty());

        // A drag draws the box; a click alone keeps it.
        QVERIFY(click("addObjectMask"));
        QTRY_VERIFY(overlay->isVisible() && !QQuickTest::qIsPolishScheduled(window));
        const auto at = [&](double x, double y) {
            return overlay->mapToScene(QPointF(x * overlay->width(), y * overlay->height())).toPoint();
        };
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, at(0.1, 0.1));
        QCOMPARE(panel->property("objectBox").toList(), (QVariantList{0.25, 0.25, 0.75, 0.75}));
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, at(0.6, 0.75));
        QTest::mouseMove(window, at(0.4, 0.5));
        QTest::mouseMove(window, at(0.2, 0.25));
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, at(0.2, 0.25));
        auto box = panel->property("objectBox").toList();
        const double pixel = 1.5 / overlay->width(), row = 1.5 / overlay->height();
        QVERIFY2(std::abs(box[0].toDouble() - 0.2) < pixel && std::abs(box[1].toDouble() - 0.25) < row &&
                 std::abs(box[2].toDouble() - 0.6) < pixel && std::abs(box[3].toDouble() - 0.75) < row,
                 qPrintable(QJsonDocument::fromVariant(box).toJson(QJsonDocument::Compact)));
        // The bottom right corner by keyboard: ten pixels left with Shift, one up.
        auto *corner = item(window->contentItem(), "objectBoxCorner1");
        QVERIFY(corner);
        corner->forceActiveFocus();
        QTRY_VERIFY(corner->hasActiveFocus());
        const double right = box[2].toDouble(), bottom = box[3].toDouble();
        QTest::keyClick(window, Qt::Key_Left, Qt::ShiftModifier);
        QTest::keyClick(window, Qt::Key_Up);
        box = panel->property("objectBox").toList();
        QVERIFY(std::abs(box[2].toDouble() - (right - 10 / overlay->width())) < 1e-6);
        QVERIFY(std::abs(box[3].toDouble() - (bottom - 1 / overlay->height())) < 1e-6);
        // Enter selects: one step, an Object mask, the box kept as drawn (the photo isn't turned).
        QSignalSpy selected(&backend, &Backend::autoMaskSelected);
        const int steps = backend.historySteps().size();
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE(selected.size(), 1);
        QVERIFY2(selected[0][0].toInt() == 0, qPrintable(backend.autoMaskMessage()));
        QCOMPARE(backend.historySteps().size(), steps + 1);
        QTRY_VERIFY(!overlay->isVisible());
        QTRY_VERIFY(item(window->contentItem(), "maskHandles")->isVisible());
        // The keyboard focus comes back to the Object button (review of #226).
        QTRY_VERIFY(button->hasActiveFocus());
        auto object = backend.masks()[0].toMap();
        QCOMPARE(object.value("name").toString(), QString("Object 1"));
        const auto stored = object.value("parts").toList()[0].toMap().value("box").toList();
        for (int i = 0; i < 4; ++i)
            QVERIFY2(std::abs(stored[i].toDouble() - box[i].toDouble()) < 1e-5, qPrintable(QString::number(i)));
        auto *hint = item(window->contentItem(), "maskHint");
        QTRY_VERIFY(hint->property("text").toString().contains("found the object in your box"));

        // A part from the Subtract menu: the box, then Select.
        auto *kinds = window->findChild<QObject *>("combineKinds");
        for (int tries = 0; tries < 5 && !kinds->property("opened").toBool(); ++tries) {
            QVERIFY(click("combineSubtract"));
            QTest::qWaitFor([&] { return kinds->property("opened").toBool(); }, 1000);
        }
        QVERIFY(kinds->property("opened").toBool());
        QTRY_VERIFY(item(window->contentItem(), "combineKind9"));
        QCOMPARE(item(window->contentItem(), "combineKind9")->property("text").toString(), QString("Object"));
        QVERIFY(click("combineKind9"));
        QTRY_VERIFY(overlay->isVisible());
        // In place of the chosen mask's handles.
        QVERIFY(!item(window->contentItem(), "maskHandles")->isVisible());
        selected.clear();
        QVERIFY(click("selectObjectBox"));
        QTRY_COMPARE(selected.size(), 1);
        QCOMPARE(selected[0][0].toInt(), 0);
        auto parts = backend.masks()[0].toMap().value("parts").toList();
        QCOMPARE(parts.size(), 2);
        QCOMPARE(parts[1].toMap().value("kind").toString(), QString("object"));
        QCOMPARE(parts[1].toMap().value("mode").toString(), QString("subtract"));
        QCOMPARE(parts[1].toMap().value("box").toList(), (QVariantList{0.25, 0.25, 0.75, 0.75}));
        QTRY_COMPARE(panel->property("chosenPart").toInt(), 1);
        QTRY_VERIFY(item(window->contentItem(), "maskPart1"));
        QCOMPARE(item(window->contentItem(), "maskPart1")->property("text").toString(), QString("Subtract Object"));

        // Another kind of mask closes the box (review of #226).
        QVERIFY(click("addObjectMask"));
        QTRY_VERIFY(overlay->isVisible());
        QVERIFY(click("addLinearMask"));
        QTRY_VERIFY(!panel->property("drawingBox").toBool());
        QCOMPARE(backend.masks().size(), 2);
        // A part's box goes with its mask: the Object mask chosen, its box open, then the mask
        // deleted, so the linear mask takes its index; the box doesn't move to it.
        panel->setProperty("chosen", 0);
        kinds = window->findChild<QObject *>("combineKinds");
        for (int tries = 0; tries < 5 && !kinds->property("opened").toBool(); ++tries) {
            QVERIFY(click("combineAdd"));
            QTest::qWaitFor([&] { return kinds->property("opened").toBool(); }, 1000);
        }
        QVERIFY(kinds->property("opened").toBool());
        QVERIFY(click("combineKind9"));
        QTRY_VERIFY(overlay->isVisible());
        QVERIFY(backend.removeMask(0));
        QTRY_VERIFY(!panel->property("drawingBox").toBool());
        QCOMPARE(backend.masks().size(), 1);
        QCOMPARE(backend.masks()[0].toMap().value("parts").toList().size(), 1);
        backend.undo();
        QTRY_COMPARE(backend.masks().size(), 2);

        // Leaving the tab leaves the box tool.
        QVERIFY(click("addObjectMask"));
        QTRY_VERIFY(overlay->isVisible());
        showPanel(tabs, "develop");
        QTRY_VERIFY(!panel->property("drawingBox").toBool());
        showPanel(tabs, "masks");
        QTRY_VERIFY(panel->isVisible());
        QVERIFY(!overlay->isVisible());

        // Cancel while the (slow) encoder runs on a changed photo: nothing changes.
        backend.chooseAutoModelFrom(QUrl::fromLocalFile(dir.filePath("slow.onnx")));
        QTRY_VERIFY(!backend.autoModelChecking());
        backend.adjust(Adjustments::Exposure, 50);
        backend.finishAdjustment();
        QTRY_VERIFY(!backend.autoMasks().embeddingKept());
        const auto before = backend.masks();
        const int stepsBefore = backend.historySteps().size();
        QVERIFY(click("addObjectMask"));
        QTRY_VERIFY(overlay->isVisible());
        selected.clear();
        QVERIFY(click("selectObjectBox"));
        QTRY_VERIFY(backend.autoMaskRunning());
        QVERIFY(item(window->contentItem(), "cancelAutoMask")->isVisible());
        QCOMPARE(backend.autoMaskMessage(), QString("Finding the object…"));
        QVERIFY(click("cancelAutoMask"));
        QTRY_COMPARE(selected.size(), 1);
        QCOMPARE(selected[0][0].toInt(), -1);
        QCOMPARE(backend.autoMaskMessage(), QString("Select object canceled. Nothing changed."));
        QCOMPARE(backend.masks(), before);
        QCOMPARE(backend.historySteps().size(), stepsBefore);
        QVERIFY(!backend.autoMasks().embeddingKept());
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
    }

    void backendSelectsAnObject() {
        // Issue #23 slice 4: Select object's two files are chosen one at a time and kept together; a
        // box drawn on the photo as shown becomes an Object mask in one step, the box kept on the
        // unturned photo; another box on the photo as it is runs only the decoder, and a changed
        // photo the encoder again; a box with nothing in it changes nothing.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray previousConfig = qgetenv("XDG_CONFIG_HOME");
        const bool hadPreviousConfig = qEnvironmentVariableIsSet("XDG_CONFIG_HOME");
        const auto restoreConfig = qScopeGuard([&] {
            hadPreviousConfig ? qputenv("XDG_CONFIG_HOME", previousConfig) : qunsetenv("XDG_CONFIG_HOME");
        });
        qputenv("XDG_CONFIG_HOME", dir.filePath("config").toUtf8());
        std::vector<automask::Model> models;
        for (const auto &[file, part, bytes] : {std::tuple<QString, QString, QByteArray>("encoder.onnx", "encoder", onnxSamEncoder()),
                                                std::tuple<QString, QString, QByteArray>("decoder.onnx", "decoder", onnxSamDecoder()),
                                                std::tuple<QString, QString, QByteArray>("empty.onnx", "decoder", onnxSamDecoder(-30))}) {
            QVERIFY(write(dir.filePath(file), bytes));
            automask::Model model;
            model.id = "test-sam";
            model.name = "Test " + part;
            model.license = "MIT";
            model.source = "https://example.invalid/" + file;
            model.sha256 = QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
            model.bytes = bytes.size();
            model.select = "object";
            model.inputSize = 1024;
            model.part = part;
            model.input = part == "encoder" ? "input_image" : "image_embeddings";
            model.output = part == "encoder" ? "image_embeddings" : "masks";
            models.push_back(model);
        }
        QImage photo(300, 200, QImage::Format_RGB32);
        photo.fill(qRgb(120, 120, 120));
        const auto path = dir.filePath("photo.png");
        QVERIFY(photo.save(path));
        Backend backend;
        backend.autoMasks().setModels(models);
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(path)});
        QTRY_VERIFY(backend.sourceReady() && !backend.catalogSaving());
        QSignalSpy selected(&backend, &Backend::autoMaskSelected);
        const auto box = [&](int index) { return backend.masks()[index].toMap().value("box").toList(); };

        // Neither file: refused. The encoder alone: kept, and the other asked for.
        QVERIFY(!backend.objectModelReady());
        QVERIFY(!backend.selectObject(0.2, 0.25, 0.6, 0.75));
        backend.chooseAutoModelFrom(QUrl::fromLocalFile(dir.filePath("encoder.onnx")));
        QTRY_VERIFY(!backend.autoModelChecking());
        QVERIFY(backend.objectEncoderReady() && !backend.objectDecoderReady() && !backend.objectModelReady());
        QVERIFY2(backend.autoMaskMessage().contains("Choose the other file"), qPrintable(backend.autoMaskMessage()));
        QVERIFY(!backend.selectObject(0.2, 0.25, 0.6, 0.75));
        backend.chooseAutoModelFrom(QUrl::fromLocalFile(dir.filePath("decoder.onnx")));
        QTRY_VERIFY(!backend.autoModelChecking());
        QVERIFY2(backend.objectModelReady(), qPrintable(backend.autoMaskMessage()));
        QVERIFY(backend.autoMaskMessage().contains("is ready"));
        {
            QFile file(AutoMasks::settingsPath());
            QVERIFY(file.open(QIODevice::ReadOnly));
            const QJsonObject object = QJsonDocument::fromJson(file.readAll()).object().value("object").toObject();
            QCOMPARE(object.value("encoder").toString(), dir.filePath("encoder.onnx"));
            QCOMPARE(object.value("decoder").toString(), dir.filePath("decoder.onnx"));
            Backend again;
            QVERIFY(again.objectModelReady());
        }
        // An object needs a box: not through selectAuto.
        QVERIFY(!backend.selectAuto("object"));

        // A box: one step, an Object mask over it.
        const int steps = backend.historySteps().size();
        QVERIFY(!backend.autoMasks().embeddingKept());
        QVERIFY(backend.selectObject(0.2, 0.25, 0.6, 0.75));
        QTRY_COMPARE(selected.size(), 1);
        QVERIFY2(selected[0][0].toInt() == 0, qPrintable(backend.autoMaskMessage()));
        QCOMPARE(backend.historySteps().size(), steps + 1);
        auto object = backend.masks()[0].toMap();
        QCOMPARE(object.value("name").toString(), QString("Object 1"));
        QCOMPARE(object.value("kind").toString(), QString("object"));
        QCOMPARE(box(0), (QVariantList{0.2, 0.25, 0.6, 0.75}));
        const auto weight = [&](int index, double x, double y) {
            const QImage overlay = backend.maskOverlay(index);
            return qAlpha(overlay.pixel(int(x * overlay.width()), int(y * overlay.height())));
        };
        QCOMPARE(weight(0, 0.4, 0.5), 128);
        QCOMPARE(weight(0, 0.1, 0.5), 0);
        QCOMPARE(weight(0, 0.4, 0.9), 0);
        // The embedding is kept: with the encoder's file replaced by other bytes, another box still
        // runs, as a part subtracted from the mask, since the encoder doesn't.
        QVERIFY(backend.autoMasks().embeddingKept());
        QVERIFY(QFile::remove(dir.filePath("encoder.onnx")));
        QVERIFY(write(dir.filePath("encoder.onnx"), "not the encoder"));
        selected.clear();
        QVERIFY(backend.selectObject(0.3, 0.3, 0.5, 0.7, 0, 1));
        QTRY_COMPARE(selected.size(), 1);
        QCOMPARE(selected[0][0].toInt(), 0);
        const auto parts = backend.masks()[0].toMap().value("parts").toList();
        QCOMPARE(parts.size(), 2);
        QCOMPARE(parts[1].toMap().value("mode").toString(), QString("subtract"));
        QCOMPARE(parts[1].toMap().value("box").toList(), (QVariantList{0.3, 0.3, 0.5, 0.7}));
        // A changed photo needs the encoder again: its file changed, so nothing changes.
        backend.adjust(Adjustments::Exposure, 100);
        backend.finishAdjustment();
        QTRY_VERIFY(!backend.autoMasks().embeddingKept());
        const auto before = backend.masks();
        selected.clear();
        QVERIFY(backend.selectObject(0.1, 0.1, 0.3, 0.3));
        QTRY_COMPARE(selected.size(), 1);
        QCOMPARE(selected[0][0].toInt(), -1);
        QCOMPARE(backend.autoMaskMessage(), QString("The model file changed and isn't one Photo Lab knows. Choose it again."));
        QCOMPARE(backend.masks(), before);
        QVERIFY(QFile::remove(dir.filePath("encoder.onnx")));
        QVERIFY(write(dir.filePath("encoder.onnx"), onnxSamEncoder()));

        // On a turned photo, the box drawn on it as shown is kept around the same place unturned:
        // turned clockwise, the shown top left quarter is the unturned bottom left.
        backend.rotate(true);
        QTRY_VERIFY(!backend.catalogSaving());
        selected.clear();
        QVERIFY(backend.selectObject(0, 0, 0.5, 0.5));
        QTRY_COMPARE(selected.size(), 1);
        QCOMPARE(selected[0][0].toInt(), 1);
        QCOMPARE(box(1), (QVariantList{0.0, 0.5, 0.5, 1.0}));
        // A box off the photo, or empty: refused before anything runs.
        QVERIFY(!backend.selectObject(1.2, 0.1, 1.5, 0.3));
        QVERIFY(!backend.selectObject(0.4, 0.1, 0.4, 0.3));

        // Nothing in the box: no mask, and the message says so.
        backend.chooseAutoModelFrom(QUrl::fromLocalFile(dir.filePath("empty.onnx")));
        QTRY_VERIFY(!backend.autoModelChecking());
        const auto beforeEmpty = backend.masks();
        selected.clear();
        QVERIFY(backend.selectObject(0.2, 0.2, 0.4, 0.4));
        QTRY_COMPARE(selected.size(), 1);
        QCOMPARE(selected[0][0].toInt(), -1);
        QCOMPARE(backend.autoMaskMessage(), QString("The model found no object in the box. Nothing changed."));
        QCOMPARE(backend.masks(), beforeEmpty);
    }

    void masksToolKeepsNewerMasks() {
        // Masks from a newer Photo Lab (review of #211): the tab says they're kept, and nothing on it
        // can add to or change them.
        QTemporaryDir dir;
        Theme theme(dir.path());
        const QString catalog = dir.filePath("catalog.sqlite3");
        QImage photo(60, 40, QImage::Format_RGB32);
        photo.fill(qRgb(90, 100, 110));
        const auto path = dir.filePath("photo.png");
        QVERIFY(photo.save(path));
        {
            Backend backend;
            backend.openCatalog(catalog, {QUrl::fromLocalFile(path)});
            QTRY_VERIFY(backend.sourceReady() && !backend.catalogSaving());
        }
        {
            auto database = QSqlDatabase::addDatabase("QSQLITE", "newer-masks-ui");
            database.setDatabaseName(catalog);
            QVERIFY(database.open());
            QSqlQuery query(database);
            QVERIFY(query.exec(R"(UPDATE photos SET recipe = '{"masks":{"version":3,"list":[]}}')"));
            query.finish();
            database.close();
        }
        QSqlDatabase::removeDatabase("newer-masks-ui");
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
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window && QTest::qWaitForWindowExposed(window));
        backend.openCatalog(catalog, {});
        QTRY_VERIFY(backend.sourceReady() && !backend.catalogSaving());
        QVERIFY(backend.masksUnknown());
        auto *tabs = item(window->contentItem(), "adjustmentPanel");
        QVERIFY(tabs);
        showPanel(tabs, "masks");
        QQuickItem *note = nullptr;
        QTRY_VERIFY((note = item(window->contentItem(), "masksUnknown")) && note->isVisible());
        QVERIFY(note->property("text").toString().contains("keeps them as they are"));
        QVERIFY(!item(window->contentItem(), "addLinearMask")->isEnabled());
        QVERIFY(!item(window->contentItem(), "addRadialMask")->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(item(window->contentItem(), "addRadialMask"), "clicked"));
        QVERIFY(backend.masks().isEmpty() && backend.masksUnknown());
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join("\n")));
        QTRY_VERIFY(!backend.catalogSaving());
    }

    void scopesAndClippingOverlay() {
        // Issue #20: the histogram's modes, the clipped fractions, and J showing the clipping overlay
        // over the edited photo only.
        QTemporaryDir dir;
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
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window && QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        // A quarter white, the rest mid gray.
        QImage photo(40, 20, QImage::Format_RGB32);
        photo.fill(qRgb(128, 128, 128));
        for (int y = 0; y < 20; ++y)
            for (int x = 0; x < 10; ++x)
                photo.setPixel(x, y, qRgb(255, 255, 255));
        const auto path = dir.filePath("photo.png");
        QVERIFY(photo.save(path));
        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(path)});
        QTRY_VERIFY(backend.sourceReady() && !backend.catalogSaving());

        auto *readout = item(window->contentItem(), "clippingReadout");
        auto *mode = item(window->contentItem(), "scopeMode");
        auto *graph = item(window->contentItem(), "scopeGraph");
        auto *toggle = item(window->contentItem(), "showClipping");
        auto *overlay = item(window->contentItem(), "clippingOverlay");
        QVERIFY(readout && mode && graph && toggle && overlay);
        QVERIFY(readout->isVisible() && graph->isVisible() && toggle->isVisible());
        QTRY_COMPARE(readout->property("text").toString(), QString("Shadows 0.0%\nHighlights 25.0%"));
        QVERIFY(!overlay->isVisible());

        // J shows the overlay; Original hides it; J again turns it off, as does the button.
        QTest::keyClick(window, Qt::Key_J);
        QTRY_VERIFY(overlay->isVisible());
        QVERIFY(toggle->property("checked").toBool());
        QTRY_COMPARE(overlay->property("status").toInt(), 1);  // Image.Ready
        QCOMPARE(overlay->property("sourceSize").toSize(), backend.preview().size());
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_VERIFY(!overlay->isVisible());
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_VERIFY(overlay->isVisible());
        QTest::keyClick(window, Qt::Key_J);
        QTRY_VERIFY(!overlay->isVisible());
        QVERIFY(!toggle->property("checked").toBool());
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          toggle->mapToScene(QPointF(toggle->width() / 2, toggle->height() / 2)).toPoint());
        QTRY_VERIFY(overlay->isVisible());

        // Darkening the photo moves the readout; undo brings it back.
        backend.adjust(Adjustments::Exposure, -100);
        backend.finishAdjustment();
        QTRY_VERIFY(readout->property("text").toString() != QString("Shadows 0.0%\nHighlights 25.0%"));
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(readout->property("text").toString(), QString("Shadows 0.0%\nHighlights 25.0%"));

        // C hides the overlay while cropping; Escape brings it back. 1:1 hides it too.
        QTest::keyClick(window, Qt::Key_C);
        QTRY_VERIFY(!overlay->isVisible());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(overlay->isVisible());
        auto *actual = item(window->contentItem(), "detailZoom");
        QVERIFY(actual);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          actual->mapToScene(QPointF(actual->width() / 2, actual->height() / 2)).toPoint());
        QTRY_VERIFY(!overlay->isVisible());
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          actual->mapToScene(QPointF(actual->width() / 2, actual->height() / 2)).toPoint());
        QTRY_VERIFY(overlay->isVisible());

        // The vectorscope is square; RGB and luminance are a strip. The mode is chosen from the box's
        // list, as a click would.
        const double strip = graph->height();
        QMetaObject::invokeMethod(mode, "activated", Q_ARG(int, 2));
        QTRY_VERIFY(graph->height() > strip * 1.5);
        QVERIFY(qAbs(graph->height() - graph->width()) < 2 || graph->height() < graph->width());
        QCOMPARE(mode->property("currentIndex").toInt(), 2);

        // RGB is a strip again.
        QMetaObject::invokeMethod(mode, "activated", Q_ARG(int, 1));
        QTRY_COMPARE(graph->height(), strip);
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
    }

    void windowLoadsAndAnswersTheKeyboard() {
        // A temp theme, so the test never depends on the desktop's.
        QTemporaryDir dir;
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
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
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
        QTRY_VERIFY(crop->isVisible() && crop->width() > 100 && cropLaidOut(window->contentItem()));
        // Taken again each time crop opens: a frame between Escape and C lays the photo out for editing.
        const auto start = [crop] { return crop->mapToScene(QPointF(crop->width() / 4, crop->height() / 4)).toPoint(); };
        const auto end = [crop] {
            return crop->mapToScene(QPointF(crop->width() * 3 / 4, crop->height() * 3 / 4)).toPoint();
        };
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, start());
        QTest::mouseMove(window, end());
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, end());
        QTest::keyClick(window, Qt::Key_Escape);
        QVERIFY(!crop->isVisible());
        QCOMPARE(backend.dimensions(), QSize(20, 32));

        QTest::keyClick(window, Qt::Key_C);
        QTRY_VERIFY(crop->isVisible() && cropLaidOut(window->contentItem()));
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, start());
        QTest::mouseMove(window, end());
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, end());
        QTest::keyClick(window, Qt::Key_Return);
        QVERIFY(!crop->isVisible());
        QCOMPARE(backend.dimensions(), QSize(10, 16));

        auto *tabs = item(window->contentItem(), "adjustmentPanel");
        QVERIFY(tabs);
        QCOMPARE(tabs->property("showing").toString(), QString("develop"));
        // E cycles Develop, Color, and Effects (issue #14).
        QTest::keyClick(window, Qt::Key_E);
        QTRY_COMPARE(tabs->property("showing").toString(), QString("color"));
        QVERIFY(!item(window->contentItem(), "detailHeading")->isVisible());
        QTest::keyClick(window, Qt::Key_E);
        QTRY_COMPARE(tabs->property("showing").toString(), QString("effects"));
        // Detail (issue #19) is under the effects, with a heading: its radius reads in pixels, from
        // 1.0 px at its neutral 0, and a note says to look at 1:1.
        QVERIFY(item(window->contentItem(), "detailHeading")->isVisible());
        QVERIFY(item(window->contentItem(), "detailHint")->isVisible());
        auto *radius = item(window->contentItem(), QString("adjustmentSlider%1").arg(Adjustments::SharpenRadius));
        auto *radiusValue = item(window->contentItem(), QString("adjustmentValue%1").arg(Adjustments::SharpenRadius));
        QVERIFY(radius && radius->isVisible() && radiusValue);
        QCOMPARE(radius->property("from").toInt(), -5);
        QCOMPARE(radius->property("to").toInt(), 20);
        QCOMPARE(radiusValue->property("text").toString(), QString("1.0 px"));
        radius->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Right);
        QCOMPARE(backend.values()[Adjustments::SharpenRadius].toInt(), 1);
        QCOMPARE(radiusValue->property("text").toString(), QString("1.1 px"));
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(backend.values()[Adjustments::SharpenRadius].toInt(), 0);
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
        // A popup may animate out: `opened` drops at once, `visible` after.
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
        const QString section = tabs->property("showing").toString();
        QTest::keyClick(window, Qt::Key_Space);
        QTest::keyClick(window, Qt::Key_C);
        QTest::keyClick(window, Qt::Key_R, Qt::ControlModifier);
        QTest::keyClick(window, Qt::Key_E);
        QCOMPARE(compare->property("text").toString(), compareText);
        QVERIFY(!window->property("cropping").toBool());
        QCOMPARE(backend.dimensions(), QSize(10, 16));
        QCOMPARE(tabs->property("showing").toString(), section);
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
        QTRY_VERIFY_WITH_TIMEOUT(!backend.busy(), 30000);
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

        auto *libraryToggle = item(window->contentItem(), "libraryModule");
        auto *grid = item(window->contentItem(), "libraryGrid");
        QVERIFY(libraryToggle && grid);
        QVERIFY(QMetaObject::invokeMethod(libraryToggle, "clicked"));
        QTRY_VERIFY(grid->isVisible() && grid->hasActiveFocus());
        auto *folderList = item(window->contentItem(), "libraryFolders");
        QVERIFY(folderList);
        QVERIFY(chooseEntry(folderList, folder));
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
        // libraryReview covers compare and survey; mark two photos for the stack check.
        QTRY_VERIFY(grid->hasActiveFocus());
        const auto currentGridPath = [grid] {
            const auto *current = grid->property("currentItem").value<QObject *>();
            return current ? current->property("photoKey").toString() : QString{};
        };
        for (int row = currentTile + 1; row <= currentTile + 2; ++row) {
            grid->setProperty("currentIndex", row);
            QTRY_COMPARE(currentGridPath(), photoKey(backend.photoModel(), roll[row].toLocalFile()));
            QTest::keyClick(window, Qt::Key_Space);
        }
        auto *stackMarked = item(window->contentItem(), "createLibraryStack");
        auto *expandStack = item(window->contentItem(), "toggleLibraryStack");
        auto *unstack = item(window->contentItem(), "unstackLibraryPhotos");
        QVERIFY(stackMarked && expandStack && unstack);
        backend.libraryModel()->setFolder({});
        QTRY_COMPARE(grid->property("count").toInt(), 1 + roll.size());
        QTRY_VERIFY(stackMarked->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(stackMarked, "clicked"));
        QTRY_COMPARE(grid->property("count").toInt(), roll.size());
        QTRY_VERIFY(expandStack->isEnabled());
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
        // Paced like a hand: unpaced, the Flickable never took the drag, and the old check passed on
        // half a pixel of centering when the viewport's height was odd.
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, center);
        for (int step = 1; step <= 9; ++step)
            QTest::mouseMove(window, center - QPoint(0, 10 * step), 16);
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, center - QPoint(0, 90), 16);
        QTRY_VERIFY2(viewport->property("contentY").toDouble() > centeredY + 40,
                     qPrintable(QString("%1 from %2").arg(viewport->property("contentY").toDouble()).arg(centeredY)));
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
    }

    // Issue #243: the Catalog menu makes a new catalog, opens a recent one, and sets scheduled backups,
    // and quitting writes a due backup without asking before the window closes.
    void windowSwitchesCatalogsAndBacksUpOnQuit() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ConfigHome config(dir.filePath("config"));
        Theme theme(dir.path());
        CatalogTestPicker picker;
        Backend backend;
        backend.setPicker(&picker);

        QQmlApplicationEngine engine;
        engine.addImageProvider("photos", new PhotoProvider(backend));
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        const QString first = dir.filePath("first.sqlite3"), second = dir.filePath("second.sqlite3");
        const QString photo = dir.filePath("photo.bmp"), folder = dir.filePath("backups");
        QVERIFY(QDir().mkpath(folder));
        QImage image(30, 24, QImage::Format_RGB32);
        image.fill(Qt::yellow);
        QVERIFY(image.save(photo));
        backend.openStartupCatalog(first, {QUrl::fromLocalFile(photo)});
        QTRY_VERIFY(!backend.busy() && backend.sourceReady());
        QTRY_VERIFY(!backend.catalogSaving());

        auto *openName = window->findChild<QObject *>("catalogOpenName");
        auto *newCatalog = window->findChild<QObject *>("catalogNew");
        auto *openCatalog = window->findChild<QObject *>("catalogOpen");
        auto *recentMenu = window->findChild<QObject *>("catalogRecent");
        auto *scheduleItem = window->findChild<QObject *>("catalogBackupSchedule");
        auto *operationStatus = window->findChild<QObject *>("operationStatus");
        QVERIFY(openName && newCatalog && openCatalog && recentMenu && scheduleItem && operationStatus);
        QCOMPARE(openName->property("text").toString(), QString("Open: first.sqlite3"));
        QVERIFY(newCatalog->property("enabled").toBool() && openCatalog->property("enabled").toBool());
        QVERIFY(!recentMenu->property("enabled").toBool());
        QVERIFY(QMetaObject::invokeMethod(openCatalog, "triggered"));
        QCOMPARE(picker.openCatalogRequests, 1);
        QVERIFY(QMetaObject::invokeMethod(newCatalog, "triggered"));
        QCOMPARE(picker.newCatalogRequests, 1);
        emit picker.newCatalogSelected(QUrl::fromLocalFile(second));
        QTRY_VERIFY(!backend.catalogTransfer() && backend.catalogPath() == second);
        QTRY_COMPARE(operationStatus->property("text").toString(), QString("Catalog opened: %1.").arg(second));
        QCOMPARE(openName->property("text").toString(), QString("Open: second.sqlite3"));
        QVERIFY(backend.photos().isEmpty());

        // The recent catalogs, the open one first and not chosen again.
        QTRY_VERIFY(recentMenu->property("enabled").toBool());
        QTRY_COMPARE(recentMenu->property("count").toInt(), 2);
        QQuickItem *openEntry = nullptr, *firstEntry = nullptr;
        QVERIFY(QMetaObject::invokeMethod(recentMenu, "itemAt", Q_RETURN_ARG(QQuickItem *, openEntry), Q_ARG(int, 0)));
        QVERIFY(QMetaObject::invokeMethod(recentMenu, "itemAt", Q_RETURN_ARG(QQuickItem *, firstEntry), Q_ARG(int, 1)));
        QVERIFY(openEntry && firstEntry);
        QCOMPARE(openEntry->property("text").toString(), QString("%1 (open)").arg(second));
        QVERIFY(!openEntry->property("enabled").toBool());
        QCOMPARE(firstEntry->property("text").toString(), first);
        QVERIFY(QMetaObject::invokeMethod(firstEntry, "triggered"));
        QTRY_VERIFY(!backend.catalogTransfer() && backend.catalogPath() == first);
        QTRY_VERIFY(backend.sourceReady());
        QCOMPARE(backend.photos(), QVariantList{"photo.bmp"});

        // Scheduled backups: every time Photo Lab quits, into the chosen folder, keeping every backup.
        auto *scheduleDialog = window->findChild<QObject *>("backupScheduleDialog");
        QVERIFY(scheduleDialog);
        QVERIFY(QMetaObject::invokeMethod(scheduleItem, "triggered"));
        QTRY_VERIFY(scheduleDialog->property("opened").toBool());
        auto *interval = scheduleDialog->findChild<QObject *>("backupInterval");
        auto *chooseFolder = scheduleDialog->findChild<QObject *>("chooseBackupFolder");
        auto *limit = scheduleDialog->findChild<QObject *>("backupLimit");
        auto *save = scheduleDialog->findChild<QObject *>("saveBackupSchedule");
        QVERIFY(interval && chooseFolder && limit && save);
        QCOMPARE(interval->property("currentIndex").toInt(), 0);
        QVERIFY(!limit->property("checked").toBool());
        interval->setProperty("currentIndex", 1);
        QVERIFY(QMetaObject::invokeMethod(chooseFolder, "clicked"));
        QCOMPARE(picker.backupFolderRequests, 1);
        emit picker.backupFolderSelected(QUrl::fromLocalFile(folder));
        QTRY_COMPARE(scheduleDialog->property("folder").toString(), folder);
        QVERIFY(QMetaObject::invokeMethod(save, "clicked"));
        QTRY_VERIFY(!scheduleDialog->property("visible").toBool());
        QCOMPARE(backend.backupSchedule().value("interval").toString(), QString("exit"));
        QCOMPARE(backend.backupSchedule().value("keep").toInt(), 0);

        // Quitting backs the catalog up without asking, then closes.
        QSignalSpy finished(&backend, &Backend::scheduledBackupFinished);
        QTest::keyClick(window, Qt::Key_Q);
        QTRY_VERIFY(!window->isVisible());
        QCOMPARE(finished.size(), 1);
        const QString backup = finished.first().at(0).toString();
        QVERIFY2(finished.first().at(1).toString().isEmpty(), qPrintable(finished.first().at(1).toString()));
        QCOMPARE(QFileInfo(backup).absolutePath(), folder);
        QCOMPARE(validateCatalogBackup(backup), QString());
        QVERIFY(backend.catalogTransferError().isEmpty());
    }

    // Issue #240: the import dialog's rename template and date folders for copies, with a live preview
    // of the names the import then writes; and the Catalog menu's watch folders, added and removed.
    void windowRenamesCopiesAndManagesWatchFolders() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Theme theme(dir.path());
        CatalogTestPicker picker;
        Backend backend;
        backend.setPicker(&picker);
        backend.watchFolderPart().setTiming(0, 0);

        QQmlApplicationEngine engine;
        engine.addImageProvider("photos", new PhotoProvider(backend));
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        backend.openCatalog(dir.filePath("catalog.sqlite3"));
        QTRY_VERIFY(!backend.busy() && backend.catalogLoadError().isEmpty());

        const QString source = dir.filePath("in/beach.bmp"), out = dir.filePath("out");
        QVERIFY(QDir().mkpath(dir.filePath("in")) && QDir().mkpath(out));
        QImage photo(30, 24, QImage::Format_RGB32);
        photo.fill(Qt::yellow);
        QVERIFY(photo.save(source));

        auto *importDialog = window->findChild<QObject *>("importSelectionDialog");
        QVERIFY(importDialog);
        auto *confirmImport = importDialog->findChild<QObject *>("confirmImport");
        auto *mode = importDialog->findChild<QObject *>("importMode");
        auto *rename = importDialog->findChild<QObject *>("importRename");
        auto *nameTemplate = importDialog->findChild<QObject *>("importNameTemplate");
        auto *dateFolders = importDialog->findChild<QObject *>("importDateFolders");
        auto *preview = importDialog->findChild<QObject *>("importNamePreview");
        QVERIFY(confirmImport && mode && rename && nameTemplate && dateFolders && preview);
        emit picker.openSelected({QUrl::fromLocalFile(source)});
        QTRY_VERIFY(importDialog->property("opened").toBool());
        // Renaming and date folders are for copies only.
        QVERIFY(!rename->property("visible").toBool() && !dateFolders->property("visible").toBool());
        mode->setProperty("currentIndex", 1);
        QTRY_VERIFY(rename->property("visible").toBool() && dateFolders->property("visible").toBool());
        QVERIFY(!nameTemplate->property("visible").toBool());
        rename->setProperty("checked", true);
        dateFolders->setProperty("checked", true);
        QTRY_VERIFY(nameTemplate->property("visible").toBool() && preview->property("visible").toBool());
        QCOMPARE(preview->property("text").toString(), QString("Choose a destination folder to preview the names."));
        emit picker.importDestinationSelected(QUrl::fromLocalFile(out));
        nameTemplate->setProperty("text", "trip-{name}");
        QTRY_COMPARE(preview->property("text").toString(), QString("Copies will be named:\nundated/trip-beach.bmp"));
        // An invalid template hides the preview and can't be imported.
        nameTemplate->setProperty("text", "trip/{name}");
        QTRY_VERIFY(!preview->property("visible").toBool() && !confirmImport->property("enabled").toBool());
        nameTemplate->setProperty("text", "trip-{name}");
        QTRY_VERIFY(confirmImport->property("enabled").toBool());
        QVERIFY(QMetaObject::invokeMethod(confirmImport, "clicked"));
        QTRY_VERIFY(!backend.busy() && !importDialog->property("visible").toBool());
        const QString copied = QDir(out).filePath("undated/trip-beach.bmp");
        QVERIFY(QFileInfo::exists(copied));
        QVERIFY(backend.photoModel()->rowForPath(QFileInfo(copied).canonicalFilePath()) >= 0);
        // Reset for the next import.
        emit picker.openSelected({QUrl::fromLocalFile(source)});
        QTRY_VERIFY(importDialog->property("opened").toBool());
        QCOMPARE(mode->property("currentIndex").toInt(), 0);
        QVERIFY(!rename->property("checked").toBool() && !dateFolders->property("checked").toBool());
        importDialog->setProperty("visible", false);
        QTRY_VERIFY(!importDialog->property("opened").toBool());

        // Watch folders, from the Catalog menu.
        auto *watchDialog = window->findChild<QObject *>("watchFoldersDialog");
        auto *menuItem = window->findChild<QObject *>("catalogWatchFolders");
        QVERIFY(watchDialog && menuItem);
        QVERIFY(QMetaObject::invokeMethod(menuItem, "triggered"));
        QTRY_VERIFY(watchDialog->property("opened").toBool());
        auto *choose = watchDialog->findChild<QObject *>("chooseWatchFolder");
        auto *watchMode = watchDialog->findChild<QObject *>("watchMode");
        auto *chooseDestination = watchDialog->findChild<QObject *>("chooseWatchDestination");
        auto *watchRename = watchDialog->findChild<QObject *>("watchRename");
        auto *watchTemplate = watchDialog->findChild<QObject *>("watchNameTemplate");
        auto *watchDateFolders = watchDialog->findChild<QObject *>("watchDateFolders");
        auto *add = watchDialog->findChild<QObject *>("addWatchFolder");
        auto *message = watchDialog->findChild<QObject *>("watchFolderMessage");
        QVERIFY(choose && watchMode && chooseDestination && watchRename && watchTemplate && watchDateFolders && add
                && message);
        QVERIFY(!add->property("enabled").toBool());
        const QString card = dir.filePath("card");
        QVERIFY(QDir().mkpath(card));
        QVERIFY(QMetaObject::invokeMethod(choose, "clicked"));
        QCOMPARE(picker.watchFolderRequests, 1);
        emit picker.watchFolderSelected(QUrl::fromLocalFile(card));
        QTRY_COMPARE(watchDialog->property("folder").toString(), card);
        QTRY_VERIFY(add->property("enabled").toBool());
        watchMode->setProperty("currentIndex", 1);
        QTRY_VERIFY(!add->property("enabled").toBool());
        QVERIFY(QMetaObject::invokeMethod(chooseDestination, "clicked"));
        emit picker.importDestinationSelected(QUrl::fromLocalFile(out));
        QTRY_COMPARE(watchDialog->property("destination").toString(), out);
        watchRename->setProperty("checked", true);
        watchTemplate->setProperty("text", "{date}-{counter}");
        watchDateFolders->setProperty("checked", true);
        QTRY_VERIFY(add->property("enabled").toBool());
        QVERIFY(QMetaObject::invokeMethod(add, "clicked"));
        QTRY_COMPARE(backend.watchFolders().size(), 1);
        const auto watch = backend.watchFolders().first().toMap();
        QVERIFY(watch.value("copy").toBool());
        QCOMPARE(watch.value("nameTemplate").toString(), QString("{date}-{counter}"));
        QVERIFY(watch.value("dateFolders").toBool());
        QVERIFY(message->property("text").toString().startsWith("Watching "));
        // Listed, with a Remove button.
        auto *list = watchDialog->findChild<QQuickItem *>("watchFolderList");
        QVERIFY(list);
        QTRY_COMPARE(list->property("count").toInt(), 1);
        // The same folder again is refused, saying why.
        emit picker.watchFolderSelected(QUrl::fromLocalFile(card));
        QTRY_VERIFY(add->property("enabled").toBool());
        QVERIFY(QMetaObject::invokeMethod(add, "clicked"));
        QTRY_COMPARE(message->property("text").toString(), QString("That folder is already watched."));
        QQuickItem *remove = nullptr;
        QTRY_VERIFY((remove = item(list, "removeWatchFolder")) != nullptr);
        // Removing destroys the clicked delegate; the handler must not touch its context afterwards.
        QTest::failOnWarning(QRegularExpression("ReferenceError"));
        QVERIFY(QMetaObject::invokeMethod(remove, "clicked"));
        QTRY_VERIFY(backend.watchFolders().isEmpty());
        QTRY_COMPARE(list->property("count").toInt(), 0);
        QTRY_COMPARE(message->property("text").toString(), QString("Stopped watching %1.").arg(card));
        QVERIFY(backend.watchFolderPart().watchedDirectories().isEmpty());
        QTRY_VERIFY(!backend.catalogSaving());
        QVERIFY(backend.catalogSaveError().isEmpty());
    }

    // =========================================================================
    // Regression tests: dialog shortcut isolation (Task 1) and ComboBox /
    // CheckBox runtime binding integrity after user interaction (Task 2).
    // =========================================================================

    void dialogShortcutsDoNotLeak_data() {
        QTest::addColumn<QString>("dialogKind");
        QTest::addColumn<bool>("inLibrary");

        QTest::newRow("help") << QStringLiteral("help") << false;
        QTest::newRow("importSelectionDialog") << QStringLiteral("importSelectionDialog") << false;
        QTest::newRow("exportOptionsDialog") << QStringLiteral("exportOptionsDialog") << false;
        QTest::newRow("exportQueue") << QStringLiteral("exportQueue") << false;
        QTest::newRow("restoreCatalogDialog") << QStringLiteral("restoreCatalogDialog") << false;
        QTest::newRow("catalogQuit") << QStringLiteral("catalogQuit") << false;
        QTest::newRow("pasteDialog") << QStringLiteral("pasteDialog") << false;
        QTest::newRow("presetsDialog") << QStringLiteral("presetsDialog") << false;
        QTest::newRow("metadataPresetsDialog") << QStringLiteral("metadataPresetsDialog") << false;
        QTest::newRow("watchFoldersDialog") << QStringLiteral("watchFoldersDialog") << false;
        QTest::newRow("backupScheduleDialog") << QStringLiteral("backupScheduleDialog") << false;
        QTest::newRow("discard") << QStringLiteral("discard") << false;
        QTest::newRow("renamePhotoDialog") << QStringLiteral("renamePhotoDialog") << true;
        QTest::newRow("deletePhotosDialog") << QStringLiteral("deletePhotosDialog") << true;
        QTest::newRow("folderNameDialog") << QStringLiteral("folderNameDialog") << true;
        QTest::newRow("moveFolderDialog") << QStringLiteral("moveFolderDialog") << true;
        QTest::newRow("newAlbumDialog") << QStringLiteral("newAlbumDialog") << true;
        QTest::newRow("addToAlbumDialog") << QStringLiteral("addToAlbumDialog") << true;
        QTest::newRow("removeVirtualCopyDialog") << QStringLiteral("removeVirtualCopyDialog") << false;
        QTest::newRow("removeFromStoreDialog") << QStringLiteral("removeFromStoreDialog") << false;
    }

    // Every modal dialog in src/ui/ must block main-window shortcuts (Q, ?, Ctrl+Z, Ctrl+R,
    // Ctrl+S, Ctrl+O) from leaking into the main window while open, and restore them once closed.
    void dialogShortcutsDoNotLeak() {
        QFETCH(QString, dialogKind);
        QFETCH(bool, inLibrary);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ConfigHome config(dir.filePath("config"));
        Theme theme(dir.path());

        struct TrackingPicker : CatalogTestPicker {
            int openPhotosRequests = 0;
            void openPhotos() override { ++openPhotosRequests; }
        } picker;

        Backend backend;
        backend.setPicker(&picker);
        QQmlApplicationEngine engine;
        engine.addImageProvider("photos", new PhotoProvider(backend));
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window && QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        const QString photoFolder = dir.filePath("photos/in");
        const QString otherFolder = dir.filePath("photos/elsewhere");
        QVERIFY(QDir().mkpath(photoFolder) && QDir().mkpath(otherFolder));
        const QString photoPath = photoFolder + "/photo.png";
        const QString extraPath = otherFolder + "/extra.png";
        QImage photo(32, 20, QImage::Format_RGB32);
        photo.fill(Qt::gray);
        QVERIFY(photo.save(photoPath));
        QImage extra(24, 16, QImage::Format_RGB32);
        extra.fill(Qt::darkCyan);
        QVERIFY(extra.save(extraPath));

        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(photoPath)});
        QTRY_VERIFY(backend.sourceReady() && !backend.catalogSaving());

        const auto findDialogByTitle = [&](const QString &title) -> QObject * {
            for (QObject *child : window->findChildren<QObject *>()) {
                if (child->property("title").toString() == title && child->property("opened").isValid())
                    return child;
            }
            return nullptr;
        };

        auto *helpDialog = window->findChild<QObject *>("help");
        auto *importDialog = window->findChild<QObject *>("importSelectionDialog");
        auto *exportDialog = window->findChild<QObject *>("exportOptionsDialog");
        auto *discardDialog = findDialogByTitle(QStringLiteral("Discard unexported edits?"));
        auto *catalogQuitDialog = findDialogByTitle(QStringLiteral("Quit without saving catalog changes?"));
        QVERIFY(helpDialog && importDialog && exportDialog && discardDialog && catalogQuitDialog);

        // Prepare an undoable edit unless we are about to create a virtual copy (which starts
        // with fresh history, so the edit is applied on the copy right before opening its dialog).
        if (dialogKind != QLatin1String("removeVirtualCopyDialog")) {
            backend.adjust(Adjustments::Exposure, 50);
            backend.finishAdjustment();
            QTRY_VERIFY(!backend.catalogSaving());
            QVERIFY(backend.canUndo());
            QCOMPARE(backend.values().at(Adjustments::Exposure).toInt(), 50);
        }

        const QSize initialDimensions = backend.dimensions();
        QCOMPARE(initialDimensions, QSize(32, 20));

        QObject *dialog = nullptr;
        if (dialogKind == QLatin1String("help")) {
            dialog = helpDialog;
            auto *button = item(window->contentItem(), "shortcutsButton");
            QVERIFY(button);
            QVERIFY(QMetaObject::invokeMethod(button, "clicked"));
        } else if (dialogKind == QLatin1String("importSelectionDialog")) {
            dialog = importDialog;
            emit picker.openSelected({QUrl::fromLocalFile(extraPath)});
        } else if (dialogKind == QLatin1String("exportOptionsDialog")) {
            dialog = exportDialog;
            QVERIFY(QMetaObject::invokeMethod(window, "exportPhoto"));
        } else if (dialogKind == QLatin1String("exportQueue")) {
            dialog = window->findChild<QObject *>("exportQueue");
            QVERIFY(dialog);
            QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
        } else if (dialogKind == QLatin1String("restoreCatalogDialog")) {
            dialog = window->findChild<QObject *>("restoreCatalogDialog");
            QVERIFY(dialog);
            QTRY_VERIFY(backend.canRestoreCatalog());
            emit picker.catalogBackupSourceSelected(QUrl::fromLocalFile(dir.filePath("backup.sqlite3")));
        } else if (dialogKind == QLatin1String("catalogQuit")) {
            // Opened directly: forcing a SQLite write failure via permissions is unreliable under
            // root/container environments, and opening the real modal dialog exercises Main.qml's
            // shortcut gating identically.
            dialog = catalogQuitDialog;
            QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
        } else if (dialogKind == QLatin1String("pasteDialog")) {
            dialog = findDialogByTitle(QStringLiteral("Paste settings"));
            QVERIFY(dialog);
            QVERIFY(backend.copySettings());
            auto *button = item(window->contentItem(), "pasteSettings");
            QVERIFY(button);
            QTRY_VERIFY(button->isEnabled());
            QVERIFY(QMetaObject::invokeMethod(button, "clicked"));
        } else if (dialogKind == QLatin1String("presetsDialog")) {
            dialog = findDialogByTitle(QStringLiteral("Edit presets"));
            QVERIFY(dialog);
            auto *button = item(window->contentItem(), "showEditPresets");
            QVERIFY(button);
            QVERIFY(QMetaObject::invokeMethod(button, "clicked"));
        } else if (dialogKind == QLatin1String("metadataPresetsDialog")) {
            dialog = window->findChild<QObject *>("metadataPresetsDialog");
            QVERIFY(dialog);
            QVERIFY(QMetaObject::invokeMethod(dialog, "openFor", Q_ARG(QVariant, QVariant::fromValue(QVariantList{}))));
        } else if (dialogKind == QLatin1String("watchFoldersDialog")) {
            dialog = window->findChild<QObject *>("watchFoldersDialog");
            auto *menuItem = window->findChild<QObject *>("catalogWatchFolders");
            QVERIFY(dialog && menuItem);
            QVERIFY(QMetaObject::invokeMethod(menuItem, "triggered"));
        } else if (dialogKind == QLatin1String("backupScheduleDialog")) {
            dialog = window->findChild<QObject *>("backupScheduleDialog");
            auto *menuItem = window->findChild<QObject *>("catalogBackupSchedule");
            QVERIFY(dialog && menuItem);
            QVERIFY(QMetaObject::invokeMethod(menuItem, "triggered"));
        } else if (dialogKind == QLatin1String("discard")) {
            // Opened directly on the catalog-backed window so a leaked Q visibly closes the window.
            dialog = discardDialog;
            QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
        } else if (dialogKind == QLatin1String("renamePhotoDialog")) {
            window->setProperty("showLibrary", true);
            auto *button = item(window->contentItem(), "renameLibraryPhoto");
            dialog = window->findChild<QObject *>("renamePhotoDialog");
            QVERIFY(button && dialog);
            QTRY_VERIFY(button->isVisible() && button->isEnabled());
            QVERIFY(QMetaObject::invokeMethod(button, "clicked"));
        } else if (dialogKind == QLatin1String("deletePhotosDialog")) {
            window->setProperty("showLibrary", true);
            auto *button = item(window->contentItem(), "deleteMarkedPhotos");
            dialog = window->findChild<QObject *>("deletePhotosDialog");
            QVERIFY(button && dialog);
            QObject *library = button->parent();
            while (library && !library->property("reviewKeys").isValid())
                library = library->parent();
            QVERIFY(library);
            library->setProperty("reviewKeys", QStringList{backend.libraryModel()->keyAt(0)});
            QTRY_VERIFY(button->isVisible() && button->isEnabled());
            QVERIFY(QMetaObject::invokeMethod(button, "clicked"));
        } else if (dialogKind == QLatin1String("folderNameDialog")) {
            window->setProperty("showLibrary", true);
            backend.libraryModel()->setFolder(photoFolder);
            auto *button = item(window->contentItem(), "newLibraryFolder");
            dialog = window->findChild<QObject *>("folderNameDialog");
            QVERIFY(button && dialog);
            QTRY_VERIFY(button->isVisible() && button->isEnabled());
            QVERIFY(QMetaObject::invokeMethod(button, "clicked"));
        } else if (dialogKind == QLatin1String("moveFolderDialog")) {
            window->setProperty("showLibrary", true);
            backend.libraryModel()->setFolder(photoFolder);
            auto *button = item(window->contentItem(), "moveLibraryFolder");
            dialog = window->findChild<QObject *>("moveFolderDialog");
            QVERIFY(button && dialog);
            QTRY_VERIFY(button->isVisible() && button->isEnabled());
            QVERIFY(QMetaObject::invokeMethod(button, "clicked"));
        } else if (dialogKind == QLatin1String("newAlbumDialog")) {
            window->setProperty("showLibrary", true);
            auto *button = item(window->contentItem(), "createLibraryAlbum");
            dialog = window->findChild<QObject *>("newAlbumDialog");
            QVERIFY(button && dialog);
            QTRY_VERIFY(button->isVisible() && button->isEnabled());
            QVERIFY(QMetaObject::invokeMethod(button, "clicked"));
        } else if (dialogKind == QLatin1String("addToAlbumDialog")) {
            window->setProperty("showLibrary", true);
            backend.createAlbum(QStringLiteral("Trip"));
            auto *button = item(window->contentItem(), "addLibraryPhotoToAlbum");
            dialog = window->findChild<QObject *>("addToAlbumDialog");
            QVERIFY(button && dialog);
            QTRY_VERIFY(button->isVisible() && button->isEnabled());
            QVERIFY(QMetaObject::invokeMethod(button, "clicked"));
        } else if (dialogKind == QLatin1String("removeVirtualCopyDialog")) {
            QTRY_VERIFY(item(window->contentItem(), "historyPanel")->isVisible());
            QVERIFY(backend.createVirtualCopy());
            QTRY_VERIFY(backend.sourceReady() && backend.isVirtualCopy() && !backend.catalogSaving());
            backend.adjust(Adjustments::Exposure, 50);
            backend.finishAdjustment();
            QTRY_VERIFY(!backend.catalogSaving());
            QVERIFY(backend.canUndo());
            auto *button = item(window->contentItem(), "removeVirtualCopy");
            dialog = window->findChild<QObject *>("removeVirtualCopyDialog");
            QVERIFY(button && dialog);
            QTRY_VERIFY(button->isVisible() && button->isEnabled());
            QVERIFY(QMetaObject::invokeMethod(button, "clicked"));
        } else if (dialogKind == QLatin1String("removeFromStoreDialog")) {
            dialog = window->findChild<QObject *>("removeFromStoreDialog");
            QVERIFY(dialog);
            QVERIFY(QMetaObject::invokeMethod(dialog, "ask", Q_ARG(QVariant, QStringLiteral("look")),
                                              Q_ARG(QVariant, QStringLiteral("test-id")),
                                              Q_ARG(QVariant, QStringLiteral("Test Look"))));
        }

        QVERIFY(dialog);
        QTRY_VERIFY(dialog->property("opened").toBool());
        QCOMPARE(picker.openPhotosRequests, 0);

        const bool isHelp = (dialog == helpDialog);
        const bool isImport = (dialog == importDialog);
        const bool isExport = (dialog == exportDialog);
        const bool isDiscard = (dialog == discardDialog);
        const bool isCatalogQuit = (dialog == catalogQuitDialog);

        // 1. Q must not quit/close the window or open the discard/catalog-quit dialogs.
        QTest::keyClick(window, Qt::Key_Q);
        QCoreApplication::processEvents();
        if (!window->isVisible()) {
            QFAIL(qPrintable(QString("Q shortcut leaked and closed the window while %1 was open").arg(dialogKind)));
        }
        if (!isDiscard)
            QVERIFY2(!discardDialog->property("opened").toBool(),
                     qPrintable(QString("Q opened DiscardDialog while %1 was open").arg(dialogKind)));
        if (!isCatalogQuit)
            QVERIFY2(!catalogQuitDialog->property("opened").toBool(),
                     qPrintable(QString("Q opened CatalogQuitDialog while %1 was open").arg(dialogKind)));
        QVERIFY2(dialog->property("opened").toBool(),
                 qPrintable(QString("%1 closed unexpectedly after Q").arg(dialogKind)));

        // 2. ? must not open Help over another dialog.
        QTest::keyClick(window, Qt::Key_Question);
        QCoreApplication::processEvents();
        if (!isHelp)
            QVERIFY2(!helpDialog->property("opened").toBool(),
                     qPrintable(QString("? shortcut opened Help while %1 was open").arg(dialogKind)));
        QVERIFY2(dialog->property("opened").toBool(),
                 qPrintable(QString("%1 closed unexpectedly after ?").arg(dialogKind)));

        // 3. Ctrl+Z must not undo the photo edit behind the dialog.
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QCoreApplication::processEvents();
        QCOMPARE(backend.values().at(Adjustments::Exposure).toInt(), 50);
        QVERIFY(backend.canUndo());
        QVERIFY2(dialog->property("opened").toBool(),
                 qPrintable(QString("%1 closed unexpectedly after Ctrl+Z").arg(dialogKind)));

        // 4. Ctrl+R must not rotate the photo behind the dialog.
        QTest::keyClick(window, Qt::Key_R, Qt::ControlModifier);
        QCoreApplication::processEvents();
        QCOMPARE(backend.dimensions(), initialDimensions);
        QVERIFY2(dialog->property("opened").toBool(),
                 qPrintable(QString("%1 closed unexpectedly after Ctrl+R").arg(dialogKind)));

        // 5. Ctrl+S must not open the Export dialog behind another dialog.
        QTest::keyClick(window, Qt::Key_S, Qt::ControlModifier);
        QCoreApplication::processEvents();
        if (!isExport)
            QVERIFY2(!exportDialog->property("opened").toBool(),
                     qPrintable(QString("Ctrl+S opened ExportDialog while %1 was open").arg(dialogKind)));
        QVERIFY2(dialog->property("opened").toBool(),
                 qPrintable(QString("%1 closed unexpectedly after Ctrl+S").arg(dialogKind)));

        // 6. Ctrl+O must not trigger the import picker or open ImportDialog behind another dialog.
        QTest::keyClick(window, Qt::Key_O, Qt::ControlModifier);
        QCoreApplication::processEvents();
        QCOMPARE(picker.openPhotosRequests, 0);
        if (!isImport)
            QVERIFY2(!importDialog->property("opened").toBool(),
                     qPrintable(QString("Ctrl+O opened ImportDialog while %1 was open").arg(dialogKind)));
        QVERIFY2(dialog->property("opened").toBool(),
                 qPrintable(QString("%1 closed unexpectedly after Ctrl+O").arg(dialogKind)));

        // Close the dialog and verify main-window shortcuts work again afterwards.
        QVERIFY(QMetaObject::invokeMethod(dialog, "reject"));
        QTRY_VERIFY(!dialog->property("visible").toBool());
        if (inLibrary) {
            window->setProperty("showLibrary", false);
            QTRY_VERIFY(!window->property("showLibrary").toBool());
        }

        QTest::keyClick(window, Qt::Key_R, Qt::ControlModifier);
        QTRY_COMPARE(backend.dimensions(), initialDimensions.transposed());

        QTest::keyClick(window, Qt::Key_Question);
        QTRY_VERIFY(helpDialog->property("opened").toBool());
        QVERIFY(QMetaObject::invokeMethod(helpDialog, "reject"));
        QTRY_VERIFY(!helpDialog->property("visible").toBool());
        QTRY_VERIFY(!backend.catalogSaving());
    }

    void dialogTextFieldsCaptureShortcuts_data() {
        QTest::addColumn<QString>("dialogKind");
        QTest::addColumn<QString>("fieldName");

        QTest::newRow("exportWatermarkText") << QStringLiteral("exportOptionsDialog") << QStringLiteral("exportWatermarkText");
        QTest::newRow("exportNameTemplate") << QStringLiteral("exportOptionsDialog") << QStringLiteral("exportNameTemplate");
        QTest::newRow("exportPresetName") << QStringLiteral("exportOptionsDialog") << QStringLiteral("exportPresetName");
        QTest::newRow("importPrefix") << QStringLiteral("importSelectionDialog") << QStringLiteral("importPrefix");
        QTest::newRow("importNameTemplate") << QStringLiteral("importSelectionDialog") << QStringLiteral("importNameTemplate");
        QTest::newRow("editPresetName") << QStringLiteral("presetsDialog") << QStringLiteral("editPresetName");
        QTest::newRow("metadataPresetName") << QStringLiteral("metadataPresetsDialog") << QStringLiteral("metadataPresetName");
        QTest::newRow("watchNameTemplate") << QStringLiteral("watchFoldersDialog") << QStringLiteral("watchNameTemplate");
        QTest::newRow("renamePhotoName") << QStringLiteral("renamePhotoDialog") << QStringLiteral("renamePhotoName");
        QTest::newRow("folderName") << QStringLiteral("folderNameDialog") << QStringLiteral("folderName");
        QTest::newRow("newAlbumName") << QStringLiteral("newAlbumDialog") << QStringLiteral("newAlbumName");
    }

    // Typing 'q', '?', and Ctrl+Z into a focused TextField inside a modal dialog must enter text
    // into the field without quitting the window, opening Help, or undoing the photo edit behind it.
    void dialogTextFieldsCaptureShortcuts() {
        QFETCH(QString, dialogKind);
        QFETCH(QString, fieldName);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ConfigHome config(dir.filePath("config"));
        Theme theme(dir.path());
        CatalogTestPicker picker;
        Backend backend;
        backend.setPicker(&picker);

        QQmlApplicationEngine engine;
        engine.addImageProvider("photos", new PhotoProvider(backend));
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window && QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        const QString photoFolder = dir.filePath("photos/in");
        QVERIFY(QDir().mkpath(photoFolder));
        const QString photoPath = photoFolder + "/photo.png";
        const QString extraPath = dir.filePath("extra.png");
        QImage photo(32, 20, QImage::Format_RGB32);
        photo.fill(Qt::gray);
        QVERIFY(photo.save(photoPath));
        QImage extra(24, 16, QImage::Format_RGB32);
        extra.fill(Qt::darkGreen);
        QVERIFY(extra.save(extraPath));

        backend.openCatalog(dir.filePath("catalog.sqlite3"), {QUrl::fromLocalFile(photoPath)});
        QTRY_VERIFY(backend.sourceReady() && !backend.catalogSaving());

        backend.adjust(Adjustments::Exposure, 50);
        backend.finishAdjustment();
        QTRY_VERIFY(!backend.catalogSaving());
        QVERIFY(backend.canUndo());

        auto *helpDialog = window->findChild<QObject *>("help");
        QVERIFY(helpDialog);

        QObject *dialog = nullptr;
        if (dialogKind == QLatin1String("exportOptionsDialog")) {
            dialog = window->findChild<QObject *>("exportOptionsDialog");
            QVERIFY(dialog);
            QVERIFY(QMetaObject::invokeMethod(window, "exportPhoto"));
            QTRY_VERIFY(dialog->property("opened").toBool());
        } else if (dialogKind == QLatin1String("importSelectionDialog")) {
            dialog = window->findChild<QObject *>("importSelectionDialog");
            QVERIFY(dialog);
            emit picker.openSelected({QUrl::fromLocalFile(extraPath)});
            QTRY_VERIFY(dialog->property("opened").toBool());
            auto *mode = dialog->findChild<QObject *>("importMode");
            auto *rename = dialog->findChild<QObject *>("importRename");
            QVERIFY(mode && rename);
            mode->setProperty("currentIndex", 1);
            rename->setProperty("checked", fieldName == QLatin1String("importNameTemplate"));
        } else if (dialogKind == QLatin1String("presetsDialog")) {
            for (QObject *child : window->findChildren<QObject *>()) {
                if (child->property("title").toString() == QLatin1String("Edit presets")
                        && child->property("opened").isValid()) {
                    dialog = child;
                    break;
                }
            }
            QVERIFY(dialog);
            auto *button = item(window->contentItem(), "showEditPresets");
            QVERIFY(button);
            QVERIFY(QMetaObject::invokeMethod(button, "clicked"));
            QTRY_VERIFY(dialog->property("opened").toBool());
        } else if (dialogKind == QLatin1String("metadataPresetsDialog")) {
            dialog = window->findChild<QObject *>("metadataPresetsDialog");
            QVERIFY(dialog);
            QVERIFY(QMetaObject::invokeMethod(dialog, "openFor", Q_ARG(QVariant, QVariant::fromValue(QVariantList{}))));
            QTRY_VERIFY(dialog->property("opened").toBool());
        } else if (dialogKind == QLatin1String("watchFoldersDialog")) {
            dialog = window->findChild<QObject *>("watchFoldersDialog");
            auto *menuItem = window->findChild<QObject *>("catalogWatchFolders");
            QVERIFY(dialog && menuItem);
            QVERIFY(QMetaObject::invokeMethod(menuItem, "triggered"));
            QTRY_VERIFY(dialog->property("opened").toBool());
            auto *mode = dialog->findChild<QObject *>("watchMode");
            auto *rename = dialog->findChild<QObject *>("watchRename");
            QVERIFY(mode && rename);
            mode->setProperty("currentIndex", 1);
            rename->setProperty("checked", true);
        } else if (dialogKind == QLatin1String("renamePhotoDialog")) {
            window->setProperty("showLibrary", true);
            auto *button = item(window->contentItem(), "renameLibraryPhoto");
            dialog = window->findChild<QObject *>("renamePhotoDialog");
            QVERIFY(button && dialog);
            QTRY_VERIFY(button->isVisible() && button->isEnabled());
            QVERIFY(QMetaObject::invokeMethod(button, "clicked"));
            QTRY_VERIFY(dialog->property("opened").toBool());
        } else if (dialogKind == QLatin1String("folderNameDialog")) {
            window->setProperty("showLibrary", true);
            backend.libraryModel()->setFolder(photoFolder);
            auto *button = item(window->contentItem(), "newLibraryFolder");
            dialog = window->findChild<QObject *>("folderNameDialog");
            QVERIFY(button && dialog);
            QTRY_VERIFY(button->isVisible() && button->isEnabled());
            QVERIFY(QMetaObject::invokeMethod(button, "clicked"));
            QTRY_VERIFY(dialog->property("opened").toBool());
        } else if (dialogKind == QLatin1String("newAlbumDialog")) {
            window->setProperty("showLibrary", true);
            auto *button = item(window->contentItem(), "createLibraryAlbum");
            dialog = window->findChild<QObject *>("newAlbumDialog");
            QVERIFY(button && dialog);
            QTRY_VERIFY(button->isVisible() && button->isEnabled());
            QVERIFY(QMetaObject::invokeMethod(button, "clicked"));
            QTRY_VERIFY(dialog->property("opened").toBool());
        }

        QVERIFY(dialog);
        auto *field = dialog->findChild<QQuickItem *>(fieldName);
        if (!field)
            field = window->findChild<QQuickItem *>(fieldName);
        QVERIFY2(field, qPrintable(QString("Field %1 not found in %2").arg(fieldName, dialogKind)));
        QTRY_VERIFY(field->isVisible());

        const QString savedText = field->property("text").toString();
        field->forceActiveFocus();
        QTRY_VERIFY(field->hasActiveFocus());
        field->setProperty("text", QString());
        QCOMPARE(field->property("text").toString(), QString());

        QTest::keyClick(window, Qt::Key_Q);
        QCoreApplication::processEvents();
        if (!window->isVisible())
            QFAIL(qPrintable(QString("Typing 'q' in %1 closed the window").arg(fieldName)));

        QTest::keyClick(window, Qt::Key_Question);
        QCoreApplication::processEvents();
        QVERIFY2(!helpDialog->property("opened").toBool(),
                 qPrintable(QString("Typing '?' in %1 opened Help").arg(fieldName)));
        QCOMPARE(field->property("text").toString(), QStringLiteral("q?"));

        // Ctrl+Z while focused in the field must not undo the photo edit behind the dialog.
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QCoreApplication::processEvents();
        QCOMPARE(backend.values().at(Adjustments::Exposure).toInt(), 50);
        QVERIFY(backend.canUndo());

        // Restore the field and close the dialog cleanly.
        field->setProperty("text", savedText);
        QVERIFY(QMetaObject::invokeMethod(dialog, "reject"));
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QTRY_VERIFY(!backend.catalogSaving());
    }

    // Task 2: Library Rating, Flag, and Color label ComboBoxes must keep following the model
    // after user-style selection across photo switches, backend updates, and refused changes
    // (when canCull is false).
    void libraryCullingPickersStayBoundAfterSelection() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Theme theme(dir.path());
        CatalogTestPicker picker;
        Backend backend;
        backend.setPicker(&picker);

        QQmlApplicationEngine engine;
        engine.addImageProvider("photos", new PhotoProvider(backend));
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window && QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        const QString firstPath = dir.filePath("a.png");
        const QString secondPath = dir.filePath("b.png");
        QImage first(32, 20, QImage::Format_RGB32);
        first.fill(Qt::gray);
        QVERIFY(first.save(firstPath));
        QImage second(32, 20, QImage::Format_RGB32);
        second.fill(Qt::darkBlue);
        QVERIFY(second.save(secondPath));

        backend.openCatalog(dir.filePath("catalog.sqlite3"),
                            {QUrl::fromLocalFile(firstPath), QUrl::fromLocalFile(secondPath)});
        QTRY_VERIFY(backend.photos().size() == 2 && backend.sourceReady() && !backend.catalogSaving());

        // Give photo 1 distinct culling values: 4 stars, Picked (flag +1 -> index 2), Green (label 3).
        backend.setPhotoCulling(1, 4, 1, 3);
        QTRY_VERIFY(!backend.catalogSaving());

        window->setProperty("showLibrary", true);
        auto *libraryItem = item(window->contentItem(), "library");
        auto *grid = window->findChild<QObject *>("libraryGrid");
        QVERIFY(libraryItem && grid);
        QTRY_VERIFY(libraryItem->isVisible());

        const auto findByAccessibleName = [&](const QString &target) -> QQuickItem * {
            QQuickItem *found = nullptr;
            const std::function<void(QQuickItem *)> walk = [&](QQuickItem *node) {
                if (found || !node)
                    return;
                if (node->property("currentIndex").isValid()) {
                    if (auto *ctx = qmlContext(node)) {
                        QQmlExpression expr(ctx, node, QStringLiteral("Accessible.name"));
                        if (!expr.hasError() && expr.evaluate().toString() == target) {
                            found = node;
                            return;
                        }
                    }
                }
                for (QQuickItem *child : node->childItems())
                    walk(child);
            };
            walk(libraryItem);
            return found;
        };

        auto *ratingPicker = findByAccessibleName(QStringLiteral("Rating"));
        auto *flagPicker = findByAccessibleName(QStringLiteral("Flag"));
        auto *colorPicker = findByAccessibleName(QStringLiteral("Color label"));
        QVERIFY(ratingPicker && flagPicker && colorPicker);

        grid->setProperty("currentIndex", 0);
        QTRY_COMPARE(ratingPicker->property("currentIndex").toInt(), 0);
        QCOMPARE(flagPicker->property("currentIndex").toInt(), 1);  // Unflagged
        QCOMPARE(colorPicker->property("currentIndex").toInt(), 0); // No label

        // User-style selection on photo 0: 2 stars, Rejected (index 0 -> flag -1), Red (index 1).
        ratingPicker->setProperty("currentIndex", 2);
        QVERIFY(QMetaObject::invokeMethod(ratingPicker, "activated", Q_ARG(int, 2)));
        flagPicker->setProperty("currentIndex", 0);
        QVERIFY(QMetaObject::invokeMethod(flagPicker, "activated", Q_ARG(int, 0)));
        colorPicker->setProperty("currentIndex", 1);
        QVERIFY(QMetaObject::invokeMethod(colorPicker, "activated", Q_ARG(int, 1)));
        QCOMPARE(backend.photoCulling(0).value("rating").toInt(), 2);
        QCOMPARE(backend.photoCulling(0).value("flag").toInt(), -1);
        QCOMPARE(backend.photoCulling(0).value("label").toInt(), 1);

        // Switching to photo 1 must update all three pickers to photo 1's stored values.
        grid->setProperty("currentIndex", 1);
        QTRY_COMPARE(ratingPicker->property("currentIndex").toInt(), 4);
        QCOMPARE(flagPicker->property("currentIndex").toInt(), 2);
        QCOMPARE(colorPicker->property("currentIndex").toInt(), 3);

        // Switching back to photo 0 must restore photo 0's values.
        grid->setProperty("currentIndex", 0);
        QTRY_COMPARE(ratingPicker->property("currentIndex").toInt(), 2);
        QCOMPARE(flagPicker->property("currentIndex").toInt(), 0);
        QCOMPARE(colorPicker->property("currentIndex").toInt(), 1);

        // Programmatic backend culling update (culling is outside edit undo/reset) must be reflected.
        backend.setPhotoCulling(0, 5, 1, 4);
        QTRY_COMPARE(ratingPicker->property("currentIndex").toInt(), 5);
        QCOMPARE(flagPicker->property("currentIndex").toInt(), 2);
        QCOMPARE(colorPicker->property("currentIndex").toInt(), 4);

        backend.setPhotoCulling(0, 0, 0, 0);
        QTRY_COMPARE(ratingPicker->property("currentIndex").toInt(), 0);
        QCOMPARE(flagPicker->property("currentIndex").toInt(), 1);
        QCOMPARE(colorPicker->property("currentIndex").toInt(), 0);

        // Refused change: with no current photo (canCull == false), activation is ignored and the
        // pickers must stay aligned with currentCulling (0 / 1 / 0), then follow photo 1 again.
        grid->setProperty("currentIndex", -1);
        QTRY_VERIFY(!ratingPicker->isEnabled() && !flagPicker->isEnabled() && !colorPicker->isEnabled());
        ratingPicker->setProperty("currentIndex", 3);
        QVERIFY(QMetaObject::invokeMethod(ratingPicker, "activated", Q_ARG(int, 3)));
        flagPicker->setProperty("currentIndex", 2);
        QVERIFY(QMetaObject::invokeMethod(flagPicker, "activated", Q_ARG(int, 2)));
        colorPicker->setProperty("currentIndex", 5);
        QVERIFY(QMetaObject::invokeMethod(colorPicker, "activated", Q_ARG(int, 5)));
        QTRY_COMPARE(ratingPicker->property("currentIndex").toInt(), 0);
        QCOMPARE(flagPicker->property("currentIndex").toInt(), 1);
        QCOMPARE(colorPicker->property("currentIndex").toInt(), 0);

        grid->setProperty("currentIndex", 1);
        QTRY_COMPARE(ratingPicker->property("currentIndex").toInt(), 4);
        QCOMPARE(flagPicker->property("currentIndex").toInt(), 2);
        QCOMPARE(colorPicker->property("currentIndex").toInt(), 3);
        QTRY_VERIFY(!backend.catalogSaving());
    }

    // Task 2: The "Black and white" CheckBox ("monochrome") must stay bound to backend.values
    // after a real user click across undo, redo, reset, photo switching, and a refused/disabled click.
    void monochromeCheckBoxStaysBoundAfterToggle() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Theme theme(dir.path());
        CatalogTestPicker picker;
        Backend backend;
        backend.setPicker(&picker);

        QQmlApplicationEngine engine;
        engine.addImageProvider("photos", new PhotoProvider(backend));
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window && QTest::qWaitForWindowExposed(window));
        window->resize(1160, 900);
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        const QString firstPath = dir.filePath("a.png");
        const QString secondPath = dir.filePath("b.png");
        QImage first(32, 20, QImage::Format_RGB32);
        first.fill(Qt::red);
        QVERIFY(first.save(firstPath));
        QImage second(32, 20, QImage::Format_RGB32);
        second.fill(Qt::blue);
        QVERIFY(second.save(secondPath));

        backend.openCatalog(dir.filePath("catalog.sqlite3"),
                            {QUrl::fromLocalFile(firstPath), QUrl::fromLocalFile(secondPath)});
        QTRY_VERIFY(backend.photos().size() == 2 && backend.sourceReady() && !backend.catalogSaving());

        // Set photo 1 to Black and white so the two photos differ.
        backend.select(1);
        QTRY_VERIFY(backend.sourceReady());
        backend.adjust(Adjustments::Monochrome, 1);
        backend.finishAdjustment();
        backend.select(0);
        QTRY_VERIFY(backend.sourceReady());

        auto *tabs = item(window->contentItem(), "adjustmentPanel");
        auto *monochrome = item(window->contentItem(), "monochrome");
        QVERIFY(tabs && monochrome);
        showPanel(tabs, "color");
        QTRY_VERIFY(monochrome->isVisible());
        QVERIFY(scrollIntoView(monochrome));
        QTRY_VERIFY(!QQuickTest::qIsPolishScheduled(window));
        QCOMPARE(monochrome->property("checked").toBool(), false);

        // User-like toggle (flips checked and emits toggled, matching a real click) to enable Black and white on photo 0.
        QVERIFY(QMetaObject::invokeMethod(monochrome, "toggle"));
        QVERIFY(QMetaObject::invokeMethod(monochrome, "toggled"));
        QTRY_COMPARE(backend.values().at(Adjustments::Monochrome).toInt(), 1);
        QCOMPARE(monochrome->property("checked").toBool(), true);

        // Undo (Ctrl+Z) must uncheck the box; Redo (Ctrl+Shift+Z) must re-check it.
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(backend.values().at(Adjustments::Monochrome).toInt(), 0);
        QCOMPARE(monochrome->property("checked").toBool(), false);

        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_COMPARE(backend.values().at(Adjustments::Monochrome).toInt(), 1);
        QCOMPARE(monochrome->property("checked").toBool(), true);

        // Reset must uncheck the box.
        backend.reset();
        QTRY_COMPARE(backend.values().at(Adjustments::Monochrome).toInt(), 0);
        QCOMPARE(monochrome->property("checked").toBool(), false);

        // Switching to photo 1 (monochrome == 1) and back to photo 0 (monochrome == 0).
        backend.select(1);
        QTRY_VERIFY(backend.sourceReady());
        QCOMPARE(backend.values().at(Adjustments::Monochrome).toInt(), 1);
        QCOMPARE(monochrome->property("checked").toBool(), true);

        backend.select(0);
        QTRY_VERIFY(backend.sourceReady());
        QCOMPARE(backend.values().at(Adjustments::Monochrome).toInt(), 0);
        QCOMPARE(monochrome->property("checked").toBool(), false);

        // Refused change: while cropping, monochrome is disabled and cannot be toggled; after
        // cancelling crop, it must still follow backend changes.
        QTest::keyClick(window, Qt::Key_C);
        QTRY_VERIFY(window->property("cropping").toBool());
        QVERIFY(!monochrome->isEnabled());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!window->property("cropping").toBool());
        QTRY_VERIFY(monochrome->isEnabled());

        backend.adjust(Adjustments::Monochrome, 1);
        backend.finishAdjustment();
        QTRY_COMPARE(monochrome->property("checked").toBool(), true);
        QTRY_VERIFY(!backend.catalogSaving());
    }

    // Task 2: The crop aspect ComboBox ("cropAspect") must stay bound to view.aspectChoice after
    // user-style selection across undo, reset, photo switches, and cancelled (Escape) / cleared crops.
    void cropAspectComboBoxStaysBoundAfterSelection() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Theme theme(dir.path());
        CatalogTestPicker picker;
        Backend backend;
        backend.setPicker(&picker);

        QQmlApplicationEngine engine;
        engine.addImageProvider("photos", new PhotoProvider(backend));
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window && QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        const QString firstPath = dir.filePath("a.png");
        const QString secondPath = dir.filePath("b.png");
        QImage first(40, 30, QImage::Format_RGB32);
        first.fill(Qt::gray);
        QVERIFY(first.save(firstPath));
        QImage second(40, 30, QImage::Format_RGB32);
        second.fill(Qt::darkGreen);
        QVERIFY(second.save(secondPath));

        backend.openCatalog(dir.filePath("catalog.sqlite3"),
                            {QUrl::fromLocalFile(firstPath), QUrl::fromLocalFile(secondPath)});
        QTRY_VERIFY(backend.photos().size() == 2 && backend.sourceReady() && !backend.catalogSaving());

        // Give photo 1 a 1:1 crop (aspect index 2).
        backend.select(1);
        QTRY_VERIFY(backend.sourceReady());
        backend.applyCrop(QRectF(0.1, 0.1, 0.5, 0.5), 1, 1);
        QCOMPARE(backend.cropAspect(), QSize(1, 1));
        backend.select(0);
        QTRY_VERIFY(backend.sourceReady());
        QVERIFY(backend.cropAspect().isEmpty());

        auto *cropAspect = item(window->contentItem(), "cropAspect");
        QVERIFY(cropAspect);

        // Start crop on photo 0, select "1:1" (index 2), and apply with Return.
        QTest::keyClick(window, Qt::Key_C);
        QTRY_VERIFY(window->property("cropping").toBool() && cropAspect->isVisible());
        QCOMPARE(cropAspect->property("currentIndex").toInt(), 0);
        cropAspect->setProperty("currentIndex", 2);
        QVERIFY(QMetaObject::invokeMethod(cropAspect, "activated", Q_ARG(int, 2)));
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(!window->property("cropping").toBool());
        QCOMPARE(backend.cropAspect(), QSize(1, 1));

        // Undo (Ctrl+Z) reverts photo 0's crop to Free (0); re-entering crop must show index 0.
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_VERIFY(backend.cropAspect().isEmpty());
        QTest::keyClick(window, Qt::Key_C);
        QTRY_VERIFY(window->property("cropping").toBool());
        QCOMPARE(cropAspect->property("currentIndex").toInt(), 0);

        // Refused/cancelled change: choose "16:9" (index 6), cancel with Escape; re-entering crop
        // must show Free (0), not stay stuck on 6.
        cropAspect->setProperty("currentIndex", 6);
        QVERIFY(QMetaObject::invokeMethod(cropAspect, "activated", Q_ARG(int, 6)));
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!window->property("cropping").toBool());
        QVERIFY(backend.cropAspect().isEmpty());

        QTest::keyClick(window, Qt::Key_C);
        QTRY_VERIFY(window->property("cropping").toBool());
        QCOMPARE(cropAspect->property("currentIndex").toInt(), 0);

        // Clear crop inside crop mode after selecting "4:5" (index 3) must also reset index to 0.
        cropAspect->setProperty("currentIndex", 3);
        QVERIFY(QMetaObject::invokeMethod(cropAspect, "activated", Q_ARG(int, 3)));
        auto *cropClear = item(window->contentItem(), "cropClear");
        QVERIFY(cropClear);
        QVERIFY(QMetaObject::invokeMethod(cropClear, "clicked"));
        QCOMPARE(cropAspect->property("currentIndex").toInt(), 0);
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!window->property("cropping").toBool());

        // Switching to photo 1 (1:1 crop) must show index 2 when entering crop.
        backend.select(1);
        QTRY_VERIFY(backend.sourceReady());
        QTest::keyClick(window, Qt::Key_C);
        QTRY_VERIFY(window->property("cropping").toBool());
        QCOMPARE(cropAspect->property("currentIndex").toInt(), 2);
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!window->property("cropping").toBool());

        // Reset on photo 1 reverts its crop to Free (0); re-entering crop must show index 0.
        backend.reset();
        QTRY_VERIFY(backend.cropAspect().isEmpty());
        QTest::keyClick(window, Qt::Key_C);
        QTRY_VERIFY(window->property("cropping").toBool());
        QCOMPARE(cropAspect->property("currentIndex").toInt(), 0);
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!window->property("cropping").toBool());
        QTRY_VERIFY(!backend.catalogSaving());
    }

    // Task 2: Stored-choice pickers ("lookChoice" on Color tab and "importPreset" in ImportDialog)
    // must keep following their model after user-style selection across photo switches, undo,
    // reset, and refused changes (missing look file / deleted edit preset).
    void lookAndImportPresetPickersStayBoundAfterSelection() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ConfigHome config(dir.filePath("config"));
        const QByteArray previousData = qgetenv("XDG_DATA_HOME");
        const bool hadPreviousData = qEnvironmentVariableIsSet("XDG_DATA_HOME");
        const auto restoreData = qScopeGuard([&] {
            hadPreviousData ? qputenv("XDG_DATA_HOME", previousData) : qunsetenv("XDG_DATA_HOME");
        });
        qputenv("XDG_DATA_HOME", dir.filePath("data").toUtf8());

        // Create two distinct 2x2x2 .cube looks in the isolated look store before Backend loads.
        const QString coolCube = dir.filePath("cool.cube");
        const QString warmCube = dir.filePath("warm.cube");
        QVERIFY(write(coolCube,
                      "TITLE \"Cool\"\nLUT_3D_SIZE 2\n"
                      "0.0 0.0 0.1\n1.0 0.0 0.1\n0.0 1.0 0.1\n1.0 1.0 0.1\n"
                      "0.0 0.0 1.0\n1.0 0.0 1.0\n0.0 1.0 1.0\n1.0 1.0 1.0\n"));
        QVERIFY(write(warmCube,
                      "TITLE \"Warm\"\nLUT_3D_SIZE 2\n"
                      "0.1 0.0 0.0\n1.0 0.0 0.0\n0.1 1.0 0.0\n1.0 1.0 0.0\n"
                      "0.1 0.0 1.0\n1.0 0.0 1.0\n0.1 1.0 1.0\n1.0 1.0 1.0\n"));
        const LookImport cool = importLook(coolCube);
        const LookImport warm = importLook(warmCube);
        QCOMPARE(cool.status, CubeStatus::Read);
        QCOMPARE(warm.status, CubeStatus::Read);
        QVERIFY(cool.look.id != warm.look.id);

        // Also save an edit preset for the ImportDialog "importPreset" check.
        Adjustments presetEdits;
        presetEdits.values[Adjustments::Exposure] = 40;
        const auto preset = makeEditPreset("Bright", {"tone"}, QSize(10, 10), presetEdits);
        QVERIFY(preset && saveEditPresets(editPresetsPath(), {*preset}).isEmpty());

        Theme theme(dir.path());
        CatalogTestPicker picker;
        Backend backend;
        backend.setPicker(&picker);

        QQmlApplicationEngine engine;
        engine.addImageProvider("photos", new PhotoProvider(backend));
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window && QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        const QString firstPath = dir.filePath("a.png");
        const QString secondPath = dir.filePath("b.png");
        const QString extraPath = dir.filePath("c.png");
        for (const auto &[path, color] : {std::pair<QString, QColor>{firstPath, Qt::gray},
                                          {secondPath, Qt::darkCyan},
                                          {extraPath, Qt::darkMagenta}}) {
            QImage img(32, 20, QImage::Format_RGB32);
            img.fill(color);
            QVERIFY(img.save(path));
        }

        backend.openCatalog(dir.filePath("catalog.sqlite3"),
                            {QUrl::fromLocalFile(firstPath), QUrl::fromLocalFile(secondPath)});
        QTRY_VERIFY(backend.photos().size() == 2 && backend.sourceReady() && !backend.catalogSaving());

        // Set photo 1 to "Cool" so photo 0 (None) and photo 1 (Cool) differ.
        backend.select(1);
        QTRY_VERIFY(backend.sourceReady());
        QVERIFY(backend.setLook(cool.look.id));
        backend.select(0);
        QTRY_VERIFY(backend.sourceReady());

        auto *tabs = item(window->contentItem(), "adjustmentPanel");
        auto *lookChoice = item(window->contentItem(), "lookChoice");
        QVERIFY(tabs && lookChoice);
        showPanel(tabs, "color");
        QTRY_VERIFY(lookChoice->isVisible());
        // Sorted by name: 0 None, 1 Cool, 2 Warm.
        QCOMPARE(lookChoice->property("count").toInt(), 3);
        QCOMPARE(lookChoice->property("currentIndex").toInt(), 0);

        // User-style selection of "Cool" (index 1) on photo 0.
        lookChoice->setProperty("currentIndex", 1);
        QVERIFY(QMetaObject::invokeMethod(lookChoice, "activated", Q_ARG(int, 1)));
        QCOMPARE(backend.lookId(), cool.look.id);
        QCOMPARE(lookChoice->property("currentIndex").toInt(), 1);

        // Undo (Ctrl+Z) must return lookChoice to "None" (0).
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(backend.lookId(), QString());
        QCOMPARE(lookChoice->property("currentIndex").toInt(), 0);

        // Redo (Ctrl+Shift+Z) must return lookChoice to "Cool" (1), then reset to "None" (0).
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_COMPARE(backend.lookId(), cool.look.id);
        QCOMPARE(lookChoice->property("currentIndex").toInt(), 1);

        backend.reset();
        QTRY_COMPARE(backend.lookId(), QString());
        QCOMPARE(lookChoice->property("currentIndex").toInt(), 0);

        // Switching to photo 1 ("Cool", index 1) and back to photo 0 ("None", index 0).
        backend.select(1);
        QTRY_VERIFY(backend.sourceReady());
        QCOMPARE(backend.lookId(), cool.look.id);
        QCOMPARE(lookChoice->property("currentIndex").toInt(), 1);

        backend.select(0);
        QTRY_VERIFY(backend.sourceReady());
        QCOMPARE(backend.lookId(), QString());
        QCOMPARE(lookChoice->property("currentIndex").toInt(), 0);

        // Refused change on lookChoice: remove "Warm"'s file from disk while it is still listed in
        // the ComboBox; activating index 2 is refused by backend.setLook and must revert to 0.
        QVERIFY(QFile::remove(QDir(lookStorePath()).filePath(warm.look.id)));
        lookChoice->setProperty("currentIndex", 2);
        QVERIFY(QMetaObject::invokeMethod(lookChoice, "activated", Q_ARG(int, 2)));
        QCOMPARE(backend.lookId(), QString());
        QCOMPARE(lookChoice->property("currentIndex").toInt(), 0);

        // Refused change on ImportDialog "importPreset": user selects "Bright" (index 1), the
        // preset is deleted while the dialog is open, and clicking Import refuses and resets
        // presetName to "", so importPreset.currentIndex must return to 0 ("None").
        auto *importDialog = window->findChild<QObject *>("importSelectionDialog");
        QVERIFY(importDialog);
        auto *importPreset = importDialog->findChild<QObject *>("importPreset");
        auto *confirmImport = importDialog->findChild<QObject *>("confirmImport");
        QVERIFY(importPreset && confirmImport);
        emit picker.openSelected({QUrl::fromLocalFile(extraPath)});
        QTRY_VERIFY(importDialog->property("opened").toBool());
        QCOMPARE(importPreset->property("count").toInt(), 2);
        importPreset->setProperty("currentIndex", 1);
        QVERIFY(QMetaObject::invokeMethod(importPreset, "activated", Q_ARG(int, 1)));
        QCOMPARE(importDialog->property("presetName").toString(), QStringLiteral("Bright"));

        QCOMPARE(backend.deleteEditPreset(QStringLiteral("Bright")), QStringLiteral("deleted"));
        QVERIFY(QMetaObject::invokeMethod(confirmImport, "clicked"));
        QTRY_COMPARE(importDialog->property("presetName").toString(), QString());
        QCOMPARE(importPreset->property("currentIndex").toInt(), 0);

        QVERIFY(QMetaObject::invokeMethod(importDialog, "reject"));
        QTRY_VERIFY(!importDialog->property("visible").toBool());
        QTRY_VERIFY(!backend.catalogSaving());
    }

    // Task 2: The mask "Overlay" CheckBox ("maskOverlay") must stay bound to maskPanel.showOverlay
    // (win.showMaskOverlay) after a real user click across O shortcut toggles, photo switches,
    // undo, reset, and cropping (where O cycles the crop guide instead of the mask overlay).
    void maskOverlayCheckBoxStaysBoundAfterClick() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Theme theme(dir.path());
        CatalogTestPicker picker;
        Backend backend;
        backend.setPicker(&picker);

        QQmlApplicationEngine engine;
        engine.addImageProvider("photos", new PhotoProvider(backend));
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window && QTest::qWaitForWindowExposed(window));
        window->resize(1160, 900);
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        const QString firstPath = dir.filePath("a.png");
        const QString secondPath = dir.filePath("b.png");
        QImage first(40, 30, QImage::Format_RGB32);
        first.fill(Qt::gray);
        QVERIFY(first.save(firstPath));
        QImage second(40, 30, QImage::Format_RGB32);
        second.fill(Qt::darkRed);
        QVERIFY(second.save(secondPath));

        backend.openCatalog(dir.filePath("catalog.sqlite3"),
                            {QUrl::fromLocalFile(firstPath), QUrl::fromLocalFile(secondPath)});
        QTRY_VERIFY(backend.photos().size() == 2 && backend.sourceReady() && !backend.catalogSaving());

        auto *tabs = item(window->contentItem(), "adjustmentPanel");
        QVERIFY(tabs);
        showPanel(tabs, "masks");

        const auto ensureFirstMaskChosen = [&] {
            if (backend.masks().isEmpty())
                QVERIFY(backend.addMask(0) >= 0);
            QQuickItem *maskBtn = nullptr;
            QTRY_VERIFY((maskBtn = item(window->contentItem(), "mask0")) != nullptr);
            QVERIFY(QMetaObject::invokeMethod(maskBtn, "clicked"));
        };

        ensureFirstMaskChosen();
        auto *maskOverlay = item(window->contentItem(), "maskOverlay");
        QVERIFY(maskOverlay);
        QTRY_VERIFY(maskOverlay->isVisible());
        QVERIFY(scrollIntoView(maskOverlay));
        QTRY_VERIFY(!QQuickTest::qIsPolishScheduled(window));
        QCOMPARE(window->property("showMaskOverlay").toBool(), false);
        QCOMPARE(maskOverlay->property("checked").toBool(), false);

        // User-like click (flips checked and emits clicked, matching CheckBox's click handling)
        // turns the overlay on.
        QVERIFY(QMetaObject::invokeMethod(maskOverlay, "toggle"));
        QVERIFY(QMetaObject::invokeMethod(maskOverlay, "clicked"));
        QTRY_COMPARE(window->property("showMaskOverlay").toBool(), true);
        QCOMPARE(maskOverlay->property("checked").toBool(), true);

        // Pressing O toggles win.showMaskOverlay off and on again; maskOverlay.checked must follow.
        QTest::keyClick(window, Qt::Key_O);
        QTRY_COMPARE(window->property("showMaskOverlay").toBool(), false);
        QCOMPARE(maskOverlay->property("checked").toBool(), false);

        QTest::keyClick(window, Qt::Key_O);
        QTRY_COMPARE(window->property("showMaskOverlay").toBool(), true);
        QCOMPARE(maskOverlay->property("checked").toBool(), true);

        // Switching photos: choose a mask on photo 1 and verify O still updates maskOverlay.
        backend.select(1);
        QTRY_VERIFY(backend.sourceReady());
        ensureFirstMaskChosen();
        QTRY_VERIFY(maskOverlay->isVisible());
        QCOMPARE(maskOverlay->property("checked").toBool(), true);
        QTest::keyClick(window, Qt::Key_O);
        QTRY_COMPARE(window->property("showMaskOverlay").toBool(), false);
        QCOMPARE(maskOverlay->property("checked").toBool(), false);

        // Switch back to photo 0, add a second mask, undo (Ctrl+Z), and reset (backend.reset()):
        // maskOverlay must stay synced with win.showMaskOverlay throughout.
        backend.select(0);
        QTRY_VERIFY(backend.sourceReady());
        ensureFirstMaskChosen();
        QVERIFY(backend.addMask(1) >= 0);
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(backend.masks().size(), 1);
        QTest::keyClick(window, Qt::Key_O);
        QTRY_COMPARE(window->property("showMaskOverlay").toBool(), true);
        QCOMPARE(maskOverlay->property("checked").toBool(), true);

        backend.reset();
        QTRY_COMPARE(backend.masks().size(), 0);
        ensureFirstMaskChosen();
        QTRY_VERIFY(maskOverlay->isVisible());
        QCOMPARE(maskOverlay->property("checked").toBool(), true);

        // Refused/inactive toggle while cropping: O cycles the crop guide, not showMaskOverlay.
        QTest::keyClick(window, Qt::Key_C);
        QTRY_VERIFY(window->property("cropping").toBool());
        QTest::keyClick(window, Qt::Key_O);
        QCoreApplication::processEvents();
        QCOMPARE(window->property("showMaskOverlay").toBool(), true);
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!window->property("cropping").toBool());
        QCOMPARE(maskOverlay->property("checked").toBool(), true);
        QTest::keyClick(window, Qt::Key_O);
        QTRY_COMPARE(window->property("showMaskOverlay").toBool(), false);
        QCOMPARE(maskOverlay->property("checked").toBool(), false);
        QTRY_VERIFY(!backend.catalogSaving());
    }

    // Issue #291: a click in Library marks its photo and stays; Develop opens the marked photos, and a
    // double-click or Enter opens one.
    void libraryClickMarksAndStays() {
        QTemporaryDir dir;
        ClickWindow w(dir.path(), dir.filePath("ui-settings.json"));
        QVERIFY(w.openLibrary(dir.path(), 5));
        const QString open = w.backend.photoKey();

        w.clickOn(w.keys[2]);
        QCOMPARE(w.marks(), QStringList{w.keys[2]});
        QCOMPARE(w.current(), w.keys[2]);
        w.clickOn(w.keys[0]);
        QCOMPARE(w.marks(), (QStringList{w.keys[2], w.keys[0]}));
        QCOMPARE(w.current(), w.keys[0]);
        // The same mark as Space's: either takes off the other's.
        QTest::keyClick(w.window, Qt::Key_Space);
        QCOMPARE(w.marks(), QStringList{w.keys[2]});
        w.clickOn(w.keys[2]);
        QVERIFY(w.marks().isEmpty());
        QCOMPARE(w.current(), w.keys[2]);
        QTest::keyClick(w.window, Qt::Key_Space);
        QCOMPARE(w.marks(), QStringList{w.keys[2]});
        QVERIFY(w.library->isVisible());
        QCOMPARE(w.backend.photoKey(), open);

        // The actions on marked photos take clicked ones.
        w.clickOn(w.keys[4]);
        auto *survey = w.find("openPhotoSurvey");
        QTRY_COMPARE(survey->property("text").toString(), QString("Survey (2)"));
        QVERIFY(w.click("openPhotoSurvey"));
        QTRY_VERIFY(w.library->property("reviewing").toBool());
        // Develop opens them from there too.
        QTest::keyClick(w.window, Qt::Key_D);
        QTRY_VERIFY(w.showsDevelop());
        QCOMPARE(w.backend.photoKey(), w.keys[2]);
        QCOMPARE(w.stripKeys(), (QStringList{w.keys[2], w.keys[4]}));
        QTest::keyClick(w.window, Qt::Key_G);
        QTRY_VERIFY(w.showsGrid());
        QVERIFY(!w.library->property("reviewing").toBool());
        QCOMPARE(w.backend.createVirtualCopies(w.marks()), 2);
        QTRY_VERIFY(!w.backend.catalogSaving());
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
    }

    void developOpensMarkedPhotos() {
        QTemporaryDir dir;
        ClickWindow w(dir.path(), dir.filePath("ui-settings.json"));
        QVERIFY(w.openLibrary(dir.path(), 6));

        // Marked last first: the order is Library's, not the clicks'.
        w.clickOn(w.keys[4]);
        w.clickOn(w.keys[3]);
        w.clickOn(w.keys[1]);
        QVERIFY(w.click("developModule"));
        QTRY_VERIFY(w.showsDevelop());
        const QStringList marked{w.keys[1], w.keys[3], w.keys[4]};
        QCOMPARE(w.backend.photoKey(), w.keys[1]);
        QCOMPARE(w.stripKeys(), marked);
        QTRY_COMPARE(w.strip->property("currentIndex").toInt(), 0);
        QVERIFY(w.shows("filmstripShowAll") && w.shows("filmstripMarked"));
        QCOMPARE(w.find("filmstripMarked")->property("text").toString(), QString("Marked photos (3)"));
        // Only the marked photos' tiles are made, each with its own thumbnail, and the open one is chosen.
        QStringList requested;
        QTRY_VERIFY((requested = w.requested(), requested.sort(), requested) ==
                    [&] { QStringList sorted = marked; sorted.sort(); return sorted; }());
        for (auto *tile : w.strip->property("contentItem").value<QQuickItem *>()->childItems()) {
            const QString key = tile->property("photoKey").toString();
            if (key.isEmpty())
                continue;
            QCOMPARE(tile->property("sourceRow").toInt(), int(w.keys.indexOf(key)));
            QCOMPARE(partOf(tile, "background")->property("chosen").toBool(), key == w.keys[1]);
        }

        // The arrows and a click go between the marked photos, and stop at the ends.
        w.strip->forceActiveFocus();
        QTest::keyClick(w.window, Qt::Key_Left);
        QCOMPARE(w.backend.photoKey(), w.keys[1]);
        QTest::keyClick(w.window, Qt::Key_Right);
        QCOMPARE(w.backend.photoKey(), w.keys[3]);
        QQuickItem *last = nullptr;
        QTRY_VERIFY(QMetaObject::invokeMethod(w.strip, "itemAtIndex", Q_RETURN_ARG(QQuickItem *, last), Q_ARG(int, 2)) && last);
        QTest::mouseClick(w.window, Qt::LeftButton, {}, sceneRect(last).center().toPoint());
        QCOMPARE(w.backend.photoKey(), w.keys[4]);
        QTest::keyClick(w.window, Qt::Key_Right);
        QCOMPARE(w.backend.photoKey(), w.keys[4]);
        QCOMPARE(w.stripKeys(), marked);

        // Ctrl+L goes to Library and back to the open photo, among those marked now.
        QTest::keyClick(w.window, Qt::Key_L, Qt::ControlModifier);
        QTRY_VERIFY(w.showsGrid());
        QCOMPARE(w.current(), w.keys[4]);
        w.clickOn(w.keys[3]);
        QTest::keyClick(w.window, Qt::Key_L, Qt::ControlModifier);
        QTRY_VERIFY(w.showsDevelop());
        QCOMPARE(w.backend.photoKey(), w.keys[4]);
        QCOMPARE(w.stripKeys(), (QStringList{w.keys[1], w.keys[4]}));
        // The strip's place moves up with the photo, so the arrows go to the ones now beside it.
        QTRY_COMPARE(w.stripCurrentKey(), w.keys[4]);
        w.strip->forceActiveFocus();
        QTest::keyClick(w.window, Qt::Key_Left);
        QCOMPARE(w.backend.photoKey(), w.keys[1]);
        QTest::keyClick(w.window, Qt::Key_Right);
        QCOMPARE(w.backend.photoKey(), w.keys[4]);

        // The way back: every photo, the open one still open and in view, and the marks kept.
        QVERIFY(w.click("filmstripShowAll"));
        QCOMPARE(w.stripKeys(), w.keys);
        QVERIFY(!w.shows("filmstripShowAll") && !w.shows("filmstripMarked"));
        QCOMPARE(w.backend.photoKey(), w.keys[4]);
        QTRY_COMPARE(w.strip->property("currentIndex").toInt(), 4);
        QVERIFY(w.strip->hasActiveFocus());
        QTest::keyClick(w.window, Qt::Key_Right);
        QCOMPARE(w.backend.photoKey(), w.keys[5]);
        QTest::keyClick(w.window, Qt::Key_G);
        QTRY_VERIFY(w.showsGrid());
        QCOMPARE(w.marks(), (QStringList{w.keys[4], w.keys[1]}));

        // Newest first turns the order around, for the D key too.
        w.sortBy(1);
        QTRY_COMPARE(w.backend.libraryModel()->keyAt(0), w.keys[5]);
        QTRY_VERIFY(w.showsGrid());
        QTest::keyClick(w.window, Qt::Key_D);
        QTRY_VERIFY(w.showsDevelop());
        QCOMPARE(w.backend.photoKey(), w.keys[4]);
        QCOMPARE(w.stripKeys(), (QStringList{w.keys[4], w.keys[1]}));
        // Whatever opens a photo that isn't marked, as an import does, shows all photos again.
        w.backend.select(0);
        QTRY_VERIFY(!w.shows("filmstripShowAll"));
        QCOMPARE(w.stripKeys(), w.keys);

        // With nothing marked, Develop opens the photo the grid is on, among all of them.
        QTest::keyClick(w.window, Qt::Key_G);
        QTRY_VERIFY(w.showsGrid());
        w.clickOn(w.keys[4]);
        w.clickOn(w.keys[1]);
        w.clickOn(w.keys[2]);
        w.clickOn(w.keys[2]);
        QVERIFY(w.marks().isEmpty());
        QTest::keyClick(w.window, Qt::Key_D);
        QTRY_VERIFY(w.showsDevelop());
        QCOMPARE(w.backend.photoKey(), w.keys[2]);
        QCOMPARE(w.stripKeys(), w.keys);
        QTRY_VERIFY(!w.backend.catalogSaving());
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
    }

    // Marked photos a filter hides stay marked, and come after the ones Library shows.
    void markedFilmstripFollowsItsPhotos() {
        QTemporaryDir dir;
        ClickWindow w(dir.path(), dir.filePath("ui-settings.json"));
        QVERIFY(w.openLibrary(dir.path(), 6));
        for (const int photo : {1, 2, 3, 4})
            w.clickOn(w.keys[photo]);
        QTest::keyClick(w.window, Qt::Key_D);
        QTRY_VERIFY(w.showsDevelop());
        w.strip->forceActiveFocus();
        for (int step = 0; step < 3; ++step)
            QTest::keyClick(w.window, Qt::Key_Right);
        QCOMPARE(w.backend.photoKey(), w.keys[4]);
        QTRY_COMPARE(w.stripCurrentKey(), w.keys[4]);

        // The open photo stays the strip's current one, and the arrows go to its neighbors, when a photo
        // before it leaves the catalog,
        QTRY_VERIFY(!w.backend.catalogSaving() && w.backend.sourceReady());
        QCOMPARE(w.backend.removePhotos({w.keys[1]}), QString());
        QTRY_COMPARE(w.stripKeys(), (QStringList{w.keys[2], w.keys[3], w.keys[4]}));
        QTRY_VERIFY(!w.backend.catalogSaving() && w.backend.sourceReady());
        QCOMPARE(w.backend.photoKey(), w.keys[4]);
        QTRY_COMPARE(w.stripCurrentKey(), w.keys[4]);
        QTest::keyClick(w.window, Qt::Key_Left);
        QCOMPARE(w.backend.photoKey(), w.keys[3]);
        // it comes back, which opens it,
        QTRY_VERIFY(!w.backend.catalogSaving() && w.backend.canBackupCatalog());
        QCOMPARE(w.backend.undoFileOperation(), QString());
        QTRY_COMPARE(w.stripKeys(), (QStringList{w.keys[1], w.keys[2], w.keys[3], w.keys[4]}));
        QTRY_VERIFY(!w.backend.catalogSaving() && w.backend.sourceReady());
        QCOMPARE(w.backend.photoKey(), w.keys[1]);
        QTRY_COMPARE(w.stripCurrentKey(), w.keys[1]);
        QTest::keyClick(w.window, Qt::Key_Right);
        QCOMPARE(w.backend.photoKey(), w.keys[2]);

        // or Library puts them in another order. The photo that came back is no longer marked.
        QTest::keyClick(w.window, Qt::Key_L, Qt::ControlModifier);
        QTRY_VERIFY(w.showsGrid());
        w.sortBy(1);
        QTRY_COMPARE(w.backend.libraryModel()->keyAt(0), w.keys[5]);
        QTRY_VERIFY(w.showsGrid());
        QTest::keyClick(w.window, Qt::Key_L, Qt::ControlModifier);
        QTRY_VERIFY(w.showsDevelop());
        QCOMPARE(w.stripKeys(), (QStringList{w.keys[4], w.keys[3], w.keys[2]}));
        QCOMPARE(w.backend.photoKey(), w.keys[2]);
        QTRY_COMPARE(w.stripCurrentKey(), w.keys[2]);
        w.strip->forceActiveFocus();
        QTest::keyClick(w.window, Qt::Key_Left);
        QCOMPARE(w.backend.photoKey(), w.keys[3]);
        QTRY_VERIFY(!w.backend.catalogSaving());
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
    }
    void developKeepsMarkedPhotosAFilterHides() {
        QTemporaryDir dir;
        ClickWindow w(dir.path(), dir.filePath("ui-settings.json"));
        QVERIFY(w.openLibrary(dir.path(), 5));
        w.clickOn(w.keys[0]);
        w.clickOn(w.keys[2]);
        w.clickOn(w.keys[3]);
        auto *search = w.find("librarySearch");
        const auto searchFor = [&](const QString &name, int count) {
            search->setProperty("text", name);
            return QMetaObject::invokeMethod(search, "accepted") &&
                   QTest::qWaitFor([&] { return w.grid->property("count").toInt() == count && w.showsGrid(); });
        };
        QVERIFY(searchFor("photo03", 1));
        QTest::keyClick(w.window, Qt::Key_D);
        QTRY_VERIFY(w.showsDevelop());
        QCOMPARE(w.backend.photoKey(), w.keys[3]);
        QCOMPARE(w.stripKeys(), (QStringList{w.keys[3], w.keys[0], w.keys[2]}));

        // With every one hidden they open still, and the grid stays where it was.
        QTest::keyClick(w.window, Qt::Key_G);
        QTRY_VERIFY(w.showsGrid());
        QVERIFY(searchFor("photo04", 1));
        QTest::keyClick(w.window, Qt::Key_D);
        QTRY_VERIFY(w.showsDevelop());
        QCOMPARE(w.backend.photoKey(), w.keys[0]);
        QCOMPARE(w.stripKeys(), (QStringList{w.keys[0], w.keys[2], w.keys[3]}));
        QTest::keyClick(w.window, Qt::Key_G);
        QTRY_VERIFY(w.showsGrid());
        QCOMPARE(w.current(), w.keys[4]);
        QCOMPARE(w.marks().size(), 3);
        QTRY_VERIFY(!w.backend.catalogSaving());
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
    }

    void doubleClickOpensWhereItsFirstClickWas_data() {
        QTest::addColumn<QList<int>>("marked");
        QTest::addColumn<int>("photo");
        QTest::addColumn<bool>("top");
        QTest::newRow("top of the first photo, one marked") << QList<int>{1} << 0 << true;
        QTest::newRow("top of another photo, one marked") << QList<int>{1} << 3 << true;
        QTest::newRow("bottom of a marked photo, two marked") << QList<int>{6, 7} << 6 << false;
    }

    // Both clicks at one place in the window, whatever the first one changes.
    void doubleClickOpensWhereItsFirstClickWas() {
        QFETCH(QList<int>, marked);
        QFETCH(int, photo);
        QFETCH(bool, top);
        QTemporaryDir dir;
        ClickWindow w(dir.path(), dir.filePath("ui-settings.json"));
        QVERIFY(w.openLibrary(dir.path(), 8, QSize(1160, 760)));
        for (const int row : marked)
            w.clickOn(w.keys[row]);
        w.settle();
        const QStringList marks = w.marks();
        QCOMPARE(marks.size(), marked.size());
        QQuickItem *tile = w.tileAt(w.at(w.keys[photo]));
        QVERIFY(tile);
        const QRectF bounds = sceneRect(tile);
        const QPoint point(int(bounds.center().x()), int(top ? bounds.top() + 6 : bounds.bottom() - 6));
        const QRectF before = w.photosRect();
        QTest::mouseClick(w.window, Qt::LeftButton, {}, point);
        w.settle();
        QCOMPARE(w.photosRect(), before);
        w.secondClickAt(point);
        QTRY_VERIFY(w.showsDevelop());
        QCOMPARE(w.backend.photoKey(), w.keys[photo]);
        QCOMPARE(w.marks(), marks);
        for (int row = 0; row < w.keys.size(); ++row)
            QVERIFY(w.backend.photoStack(row).isEmpty());
        QTRY_VERIFY(!w.backend.catalogSaving());
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
    }

    // At any width, where the buttons above the photos take one more line or one less.
    void clicksNeverMoveThePhotos() {
        QTemporaryDir dir;
        ClickWindow w(dir.path(), dir.filePath("ui-settings.json"));
        QVERIFY(w.openLibrary(dir.path(), 12, QSize(1160, 900)));
        // One stack collapsed, one expanded, and one photo rated, flagged, and labeled.
        const QString first = w.backend.createStack({w.keys[0], w.keys[1]});
        const QString second = w.backend.createStack({w.keys[2], w.keys[3], w.keys[4]});
        QVERIFY(!first.isEmpty() && !second.isEmpty());
        const auto expanded = [&](int row) { return w.backend.photoStack(row).value("expanded").toBool(); };
        if (expanded(0))
            w.backend.toggleStack(w.backend.photoStack(0).value("id").toString());
        if (!expanded(2))
            w.backend.toggleStack(w.backend.photoStack(2).value("id").toString());
        QVERIFY(!expanded(0) && expanded(2));
        w.backend.setPhotoCulling(6, 5, -1, 5);
        QTRY_COMPARE(w.grid->property("count").toInt(), 11);
        for (int width = w.window->minimumWidth(); width <= 1400; width += 40) {
            w.window->resize(width, 900);
            QTRY_COMPARE(w.window->width(), width);
            QTRY_VERIFY(w.showsGrid());
            w.settle();
            const QRectF before = w.photosRect();
            const double controls = w.find("libraryControls")->height();
            // Every photo marked, past nine marks where a count gets wider, then unmarked.
            for (int pass = 0; pass < 2; ++pass) {
                for (int row = 0; row < 11; ++row) {
                    const QString key = w.backend.libraryModel()->keyAt(row);
                    const QPoint point = w.at(key);
                    if (w.keyAt(point) != key) // Out of view.
                        continue;
                    QTest::mouseClick(w.window, Qt::LeftButton, {}, point);
                    QCOMPARE(w.current(), key);
                    QCOMPARE(w.marks().contains(key), pass == 0);
                    QTRY_VERIFY(!QQuickTest::qIsPolishScheduled(w.window));
                    QVERIFY2(w.photosRect() == before && w.find("libraryControls")->height() == controls,
                             qPrintable(QString("width %1, photo %2, %3 marked, moved %4")
                                            .arg(width).arg(row).arg(w.marks().size()).arg(w.photosRect().y() - before.y())));
                }
            }
            QVERIFY(w.marks().isEmpty());
        }
        QTRY_VERIFY(!w.backend.catalogSaving());
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
    }

    void doubleClickAndEnterOpenOnePhoto() {
        QTemporaryDir dir;
        ClickWindow w(dir.path(), dir.filePath("ui-settings.json"));
        // Short enough that the grid scrolls.
        QVERIFY(w.openLibrary(dir.path(), 40, QSize(1160, 640)));
        w.clickOn(w.keys[1]);
        w.clickOn(w.keys[3]);
        const QStringList marks{w.keys[1], w.keys[3]};
        QCOMPARE(w.marks(), marks);

        // A double-click opens its photo, among all of them, and leaves every mark as it was, whether or not
        // the photo is marked.
        for (const int row : {2, 1}) {
            // Its first click, which marks, included.
            QTest::mouseDClick(w.window, Qt::LeftButton, {}, w.at(w.keys[row]));
            QTRY_VERIFY(w.showsDevelop());
            QCOMPARE(w.backend.photoKey(), w.keys[row]);
            QCOMPARE(w.marks(), marks);
            QCOMPARE(w.stripKeys(), w.keys);
            QVERIFY(!w.shows("filmstripShowAll"));
            QTest::keyClick(w.window, Qt::Key_Escape);
            QTRY_VERIFY(w.showsGrid());
            QCOMPARE(w.current(), w.keys[row]);
        }
        // So does Enter.
        QTest::keyClick(w.window, Qt::Key_Right);
        QTRY_COMPARE(w.current(), w.keys[2]);
        QTest::keyClick(w.window, Qt::Key_Return);
        QTRY_VERIFY(w.showsDevelop());
        QCOMPARE(w.backend.photoKey(), w.keys[2]);
        QCOMPARE(w.marks(), marks);
        QCOMPARE(w.stripKeys(), w.keys);
        QTest::keyClick(w.window, Qt::Key_G);
        QTRY_VERIFY(w.showsGrid());

        // A photo partly out of view stays where it is on the first click, so the second is over it too.
        const QPoint edge = w.lowEdge();
        const QString key = w.keyAt(edge);
        QVERIFY(!key.isEmpty());
        const QRectF before = w.photosRect();
        QTest::mouseClick(w.window, Qt::LeftButton, {}, edge);
        QCOMPARE(w.current(), key);
        QCOMPARE(w.marks(), (QStringList{w.keys[1], w.keys[3], key}));
        w.settle();
        QCOMPARE(w.photosRect(), before);
        w.secondClickAt(edge);
        QTRY_VERIFY(w.showsDevelop());
        QCOMPARE(w.backend.photoKey(), key);
        QCOMPARE(w.marks(), marks);
        // The arrows still bring the photo they go to into view.
        QTest::keyClick(w.window, Qt::Key_G);
        QTRY_VERIFY(w.showsGrid());
        for (int step = 0; step < 4; ++step)
            QTest::keyClick(w.window, Qt::Key_Down);
        QTRY_VERIFY(w.photosRect().top() < before.top() - 100);
        QTRY_VERIFY(!w.backend.catalogSaving());
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
    }

    void draggingAPhotoKeepsItsMark() {
        QTemporaryDir dir;
        ClickWindow w(dir.path(), dir.filePath("ui-settings.json"));
        QVERIFY(w.openLibrary(dir.path(), 4));
        w.sortBy(5);
        QTRY_VERIFY(w.library->property("canReorder").toBool() && w.showsGrid());
        w.clickOn(w.keys[3]);
        QCOMPARE(w.marks(), QStringList{w.keys[3]});
        const auto drag = [&](const QString &key, const QPoint &to) {
            const QPoint from = w.at(key);
            QTest::mousePress(w.window, Qt::LeftButton, {}, from);
            for (int step = 1; step <= 10; ++step)
                QTest::mouseMove(w.window, from + (to - from) * step / 10);
            QTest::mouseRelease(w.window, Qt::LeftButton, {}, to);
        };
        const auto order = [&] { return w.backend.libraryModel()->shownKeys(); };
        // An unmarked photo stays unmarked, and a marked one marked.
        drag(w.keys[0], w.at(w.keys[2]));
        QTRY_COMPARE(order(), (QStringList{w.keys[1], w.keys[2], w.keys[0], w.keys[3]}));
        QCOMPARE(w.marks(), QStringList{w.keys[3]});
        QTRY_VERIFY(w.showsGrid());
        drag(w.keys[3], w.at(w.keys[1]));
        QTRY_COMPARE(order(), (QStringList{w.keys[3], w.keys[1], w.keys[2], w.keys[0]}));
        QCOMPARE(w.marks(), QStringList{w.keys[3]});
        // A drag let go over its own place is no click.
        QTRY_VERIFY(w.showsGrid());
        drag(w.keys[1], w.at(w.keys[1]) + QPoint(30, 0));
        QCOMPARE(w.marks(), QStringList{w.keys[3]});
        QVERIFY(w.library->isVisible());
        // Develop follows the order the drags made.
        w.clickOn(w.keys[0]);
        w.clickOn(w.keys[1]);
        QTest::keyClick(w.window, Qt::Key_D);
        QTRY_VERIFY(w.showsDevelop());
        QCOMPARE(w.stripKeys(), (QStringList{w.keys[3], w.keys[1], w.keys[0]}));
        QTRY_VERIFY(!w.backend.catalogSaving());
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
    }

    // Issue #291's follow-up: every marked photo in the grid, and no other, has a check on it and says so to a
    // screen reader, however its mark came or went.
    void markedPhotosHaveACheck() {
        QTemporaryDir dir;
        TrashEnvironment trash(dir.path());
        ClickWindow w(dir.path(), dir.filePath("ui-settings.json"));
        QVERIFY(w.openLibrary(dir.path(), 6));
        // The photos with a check, and those a screen reader hears are marked, in library order.
        const auto checked = [&] {
            QStringList found;
            for (const QString &key : std::as_const(w.keys))
                if (auto *tile = w.tileAt(w.at(key)); tile && item(tile, "libraryTileMark"))
                    found << key;
            return found;
        };
        const auto heard = [&] {
            QStringList found;
            for (const QString &key : std::as_const(w.keys)) {
                auto *tile = w.tileAt(w.at(key));
                auto *spoken = tile ? QAccessible::queryAccessibleInterface(tile) : nullptr;
                const QString name = tile ? tile->property("photoName").toString() : QString();
                if (spoken && spoken->text(QAccessible::Name) == name + ", marked")
                    found << key;
                else if (!spoken || spoken->text(QAccessible::Name) != name)
                    found << "unnamed " + key;
            }
            return found;
        };
        const auto shows = [&](const QList<int> &rows) {
            QStringList expected;
            for (const int row : rows)
                expected << w.keys[row];
            return QTest::qWaitFor([&] { return checked() == expected && heard() == expected; });
        };
        QVERIFY(shows({}));
        w.clickOn(w.keys[1]);
        QVERIFY(shows({1}));
        w.clickOn(w.keys[4]);
        QVERIFY(shows({1, 4}));
        w.clickOn(w.keys[1]);
        QVERIFY(shows({4}));
        QTest::keyClick(w.window, Qt::Key_Space);
        QVERIFY(shows({1, 4}));
        QTest::keyClick(w.window, Qt::Key_Space);
        QVERIFY(shows({4}));
        QVERIFY(w.click("markLibraryPhoto"));
        QVERIFY(shows({1, 4}));
        QVERIFY(w.click("markLibraryPhoto"));
        QVERIFY(shows({4}));

        // A double-click puts the marks back as they were, on a marked photo and on another.
        for (const int row : {4, 2}) {
            QTest::mouseDClick(w.window, Qt::LeftButton, {}, w.at(w.keys[row]));
            QTRY_VERIFY(w.showsDevelop());
            QTest::keyClick(w.window, Qt::Key_Escape);
            QTRY_VERIFY(w.showsGrid());
            QVERIFY(shows({4}));
        }

        // A filter that hides a marked photo and shows it again leaves its check.
        auto *search = w.find("librarySearch");
        for (const auto &[text, count] : {std::pair<const char *, int>{"photo02", 1}, {"", 6}}) {
            search->setProperty("text", text);
            QVERIFY(QMetaObject::invokeMethod(search, "accepted"));
            QTRY_COMPARE(w.grid->property("count").toInt(), count);
            QTRY_VERIFY(w.showsGrid());
        }
        QVERIFY(shows({4}));

        // Survey's Remove takes the mark off the photo it leaves out.
        w.clickOn(w.keys[2]);
        QVERIFY(w.click("openPhotoSurvey"));
        QTRY_VERIFY(w.library->property("reviewing").toBool() && w.shows("removeSurveyPhoto"));
        QVERIFY(w.click("removeSurveyPhoto"));
        QCOMPARE(w.marks(), QStringList{w.keys[2]});
        QVERIFY(QMetaObject::invokeMethod(w.library, "closeReview"));
        QTRY_VERIFY(w.showsGrid());
        QVERIFY(shows({2}));
        w.clickOn(w.keys[2]);
        w.clickOn(w.keys[4]);

        // Stacking photos, removing them, and moving them to the trash clear the marks, also once undone.
        w.clickOn(w.keys[5]);
        QVERIFY(shows({4, 5}));
        QVERIFY(w.click("createLibraryStack"));
        QTRY_VERIFY(w.marks().isEmpty());
        QVERIFY(checked().isEmpty());
        QTRY_VERIFY(w.showsGrid() && !w.backend.catalogSaving() && w.backend.canBackupCatalog());
        w.clickOn(w.keys[0]);
        QTRY_COMPARE(checked(), QStringList{w.keys[0]});
        QVERIFY(w.click("removeMarkedPhotos"));
        QTRY_VERIFY(w.backend.libraryModel()->rowForKey(w.keys[0]) < 0);
        QVERIFY(w.marks().isEmpty() && checked().isEmpty());
        QTRY_VERIFY(!w.backend.catalogSaving() && w.backend.canBackupCatalog());
        QVERIFY(w.click("undoFileOperation"));
        QTRY_VERIFY(w.backend.libraryModel()->rowForKey(w.keys[0]) >= 0);
        QVERIFY(checked().isEmpty());
        QTRY_VERIFY(!w.backend.catalogSaving() && w.backend.canBackupCatalog() && w.showsGrid());
        w.clickOn(w.keys[0]);
        QTRY_COMPARE(checked(), QStringList{w.keys[0]});
        QVERIFY(w.click("deleteMarkedPhotos"));
        QTRY_VERIFY(w.shows("confirmDeletePhotos"));
        QVERIFY(QMetaObject::invokeMethod(w.find("confirmDeletePhotos"), "clicked"));
        QTRY_VERIFY(w.backend.libraryModel()->rowForKey(w.keys[0]) < 0 && !w.backend.catalogTransfer());
        QCOMPARE(trash.trashedFiles(), QStringList{"photo00.png"});
        QTRY_VERIFY(w.marks().isEmpty() && checked().isEmpty());
        QTRY_VERIFY(!w.backend.catalogSaving() && w.backend.canBackupCatalog());
        QVERIFY(w.click("undoFileOperation"));
        QTRY_VERIFY(w.backend.libraryModel()->rowForKey(w.keys[0]) >= 0 && !w.backend.catalogTransfer());
        QVERIFY(checked().isEmpty());
        QTRY_VERIFY(!w.backend.catalogSaving());
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
    }

    // Issue #298: in the smallest window, the controls scroll to why Undo was refused, whole, or to its start when
    // it is taller than they are; again for the same words after a scroll, and not without a message.
    void undoRefusalIsWholeInASmallWindow_data() {
        QTest::addColumn<QString>("how");
        QTest::newRow("another file in the trash") << "swapped";
        QTest::newRow("one of three is gone") << "gone";
        QTest::newRow("a trash that can't be read") << "unreadable";
        QTest::newRow("a message taller than the controls") << "tall";
    }
    void undoRefusalIsWholeInASmallWindow() {
        QFETCH(QString, how);
        if (how == "unreadable" && ::geteuid() == 0)
            QSKIP("Root can read any folder.");
        QTemporaryDir dir;
        TrashEnvironment trash(dir.path());
        ConfigHome config(dir.filePath("config"));
        ClickWindow w(dir.path(), dir.filePath("ui-settings.json"));
        const int photos = how == "tall" ? 7 : 4, trashed = photos - 1;
        if (how == "tall")
            for (int index = 0; index < photos; ++index)
                w.names << QString("a long name ").repeated(18) + QString::number(index);
        QVERIFY(w.openLibrary(dir.path(), photos, QSize(680, 540)));
        QCOMPARE(w.window->size(), QSize(680, 540));
        auto *controls = w.find("libraryControls"), *message = w.find("libraryFileMessage");
        auto *status = w.find("operationStatus");
        QVERIFY(controls && message && status);
        auto *flick = controls->property("contentItem").value<QQuickItem *>();
        const auto top = [&] { return flick->property("contentY").toDouble(); };
        const auto whole = [&] {
            return message->isVisible() && message->height() >= message->implicitHeight() &&
                   sceneRect(controls).adjusted(-1, -1, 1, 1).contains(sceneRect(message));
        };
        const auto idle = [&] { return !w.backend.catalogSaving() && w.backend.canBackupCatalog(); };

        w.library->setProperty("reviewKeys", w.keys.mid(0, trashed));
        QTRY_VERIFY(idle());
        QVERIFY(w.click("deleteMarkedPhotos"));
        QTRY_VERIFY(w.shows("confirmDeletePhotos"));
        QVERIFY(QMetaObject::invokeMethod(w.find("confirmDeletePhotos"), "clicked"));
        QTRY_VERIFY(w.backend.photos().size() == 1 && !w.backend.catalogTransfer() && idle());
        QCOMPARE(status->property("text").toString(), QString("Moved to the trash."));
        const QString files = trash.trash() + "/files";
        const QStringList names = trash.trashedFiles();
        QCOMPARE(names.size(), trashed);
        if (how == "unreadable") {
            QCOMPARE(::chmod(QFile::encodeName(files).constData(), 0), 0);
        } else {
            for (const auto &name : how == "tall" ? names : names.mid(0, 1))
                QVERIFY(QFile::remove(files + "/" + name));
            if (how == "swapped")
                QVERIFY(write(files + "/" + names[0], "another file"));
        }
        const auto readable = qScopeGuard([&] { ::chmod(QFile::encodeName(files).constData(), 0700); });

        QVERIFY(w.click("undoFileOperation"));
        QTRY_VERIFY(message->isVisible());
        w.settle();
        const QString words = message->property("text").toString();
        const QString shown = QString("%1 px of message at %2, controls %3 px at %4: %5").arg(message->height())
            .arg(sceneRect(message).top()).arg(controls->height()).arg(sceneRect(controls).top()).arg(words);
        if (how == "tall") {
            QVERIFY2(message->height() > controls->height(), qPrintable(shown));
            QVERIFY2(qAbs(sceneRect(message).top() - sceneRect(controls).top()) <= 1, qPrintable(shown));
            return;
        }
        QVERIFY2(whole(), qPrintable(shown));
        // The status line no longer says that the photos moved to the trash.
        QVERIFY2(!status->isVisible(), qPrintable(status->property("text").toString()));

        // It scrolls once: the controls stay where the user takes them, until the same refusal comes again.
        if (how == "unreadable") {
            flick->setProperty("contentY", 0);
            w.settle();
            QCOMPARE(top(), 0.0);
            QVERIFY(!whole());
            QVERIFY(w.click("undoFileOperation"));
            w.settle();
            QCOMPARE(message->property("text").toString(), words);
            QVERIFY(whole());
            QCOMPARE(::chmod(QFile::encodeName(files).constData(), 0700), 0);
        }

        // An Undo that works shows no message and scrolls no further.
        QTRY_VERIFY(idle());
        const double before = top();
        QVERIFY(w.click("undoFileOperation"));
        QTRY_VERIFY(w.backend.photos().size() == (how == "unreadable" ? 4 : 3) && !w.backend.catalogTransfer() && idle());
        w.settle();
        QVERIFY(!message->isVisible());
        QVERIFY(top() <= before);
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
    }

    // Issue #298 (QA of PR #326): with many photos that can't go back, the message leaves room in the smallest
    // window, and the Undo button brings the photos back. Long file names only make the message scroll.
    void stoppedTrashKeepsUndoInReach_data() {
        QTest::addColumn<QSize>("size");
        QTest::addColumn<bool>("longNames");
        QTest::newRow("smallest window") << QSize(680, 540) << false;
        QTest::newRow("larger window") << QSize(1160, 760) << false;
        QTest::newRow("long names, smallest window") << QSize(680, 540) << true;
    }
    void stoppedTrashKeepsUndoInReach() {
        QFETCH(QSize, size);
        QFETCH(bool, longNames);
        if (::geteuid() == 0)
            QSKIP("Root can read any folder.");
        QTemporaryDir dir;
        TrashEnvironment trash(dir.path());
        ConfigHome config(dir.filePath("config"));
        ClickWindow w(dir.path(), dir.filePath("ui-settings.json"));
        QVERIFY(QDir(dir.path()).mkpath("photos"));
        for (int index = 0; index < 24; ++index)
            w.names << "photos/" + (longNames ? QString("a long name ").repeated(18) : QString("J")) +
                           QString("%1").arg(index, 2, 10, QChar('0'));
        QVERIFY(w.openLibrary(dir.path(), 24, size));
        QCOMPARE(w.window->size(), size);
        const QByteArray folder = QFile::encodeName(dir.filePath("photos"));
        const auto readable = qScopeGuard([&] { ::chmod(folder.constData(), 0700); });
        int moves = 0;
        trash_move::afterMove = [&](const QString &path, const QString &trashPath) {
            // The folder loses all access while the 21st photo is in the trash and still in the folder.
            if (++moves == 21)
                QVERIFY(::link(QFile::encodeName(trashPath).constData(), QFile::encodeName(path).constData()) == 0 &&
                        ::chmod(folder.constData(), 0) == 0);
        };
        const auto unhook = qScopeGuard([] { trash_move::afterMove = {}; });
        w.library->setProperty("reviewKeys", w.keys);
        QTRY_VERIFY(!w.backend.catalogSaving() && w.backend.canBackupCatalog());
        QVERIFY(w.click("deleteMarkedPhotos"));
        QTRY_VERIFY(w.shows("confirmDeletePhotos"));
        QVERIFY(QMetaObject::invokeMethod(w.find("confirmDeletePhotos"), "clicked"));
        QTRY_VERIFY(!w.backend.catalogTransferError().isEmpty() && w.backend.photos().size() == 3);
        QTRY_VERIFY(!w.backend.catalogSaving() && w.backend.canBackupCatalog());
        w.settle();
        if (const QByteArray to = qgetenv("PHOTOLAB_STATES_DIR"); !to.isEmpty())
            QVERIFY(w.window->grabWindow().save(QString::fromLocal8Bit(to) + "/stopped-" + (longNames ? "long-" : "") +
                                               QString::number(size.width()) + ".png"));

        // The controls have their room above the message, and the message is in the window, whole or scrolling.
        const QRectF view(0, 0, size.width(), size.height());
        auto *controls = w.find("libraryControls");
        const QString room = QString("controls %1 to %2").arg(sceneRect(controls).top()).arg(sceneRect(controls).bottom());
        QVERIFY2(view.contains(sceneRect(controls)) && controls->height() >= 100, qPrintable(room));
        auto *area = w.find("catalogTransferError"), *message = w.find("catalogTransferErrorText");
        QVERIFY(area && message);
        const QString shown = QString("%1, message %2 to %3, text %4 px").arg(room).arg(sceneRect(area).top())
                                  .arg(sceneRect(area).bottom()).arg(message->height());
        QVERIFY2(view.contains(sceneRect(area)) && sceneRect(area).top() >= sceneRect(controls).bottom(),
                 qPrintable(shown));
        QVERIFY2((message->height() <= area->height() + 1) == !longNames, qPrintable(shown));

        QCOMPARE(::chmod(folder.constData(), 0700), 0);
        QVERIFY(w.click("undoFileOperation"));
        auto *undo = w.find("undoFileOperation");
        QVERIFY(sceneRect(controls).adjusted(-1, -1, 1, 1).contains(sceneRect(undo)));
        QTRY_VERIFY2(w.backend.photos().size() == 24, qPrintable(w.find("libraryFileMessage")->property("text").toString()));
        QTRY_VERIFY(!w.backend.catalogTransfer() && !w.backend.catalogSaving());
        // The 21st keeps its extra entry in the trash, and a notice says so.
        QVERIFY(trash.trashedFiles().size() == 1 && !w.shows("catalogTransferError"));
        w.settle();
        if (const QByteArray to = qgetenv("PHOTOLAB_STATES_DIR"); !to.isEmpty())
            QVERIFY(w.window->grabWindow().save(QString::fromLocal8Bit(to) + "/undone-" + (longNames ? "long-" : "") +
                                               QString::number(size.width()) + ".png"));
        QVERIFY(w.shows("catalogNotice"));
        QCOMPARE(w.find("catalogNotice")->property("text").toString(),
                 "An extra entry for “" + trash.trashedFiles().first() +
                     "” was left in the trash, as the file itself was in its folder.");
        QVERIFY(view.contains(sceneRect(w.find("catalogNotice"))) && view.contains(sceneRect(controls)));
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
    }

    // Issue #298: when the files changed while the trash confirmation is open, it stays, says so, and shows the new
    // list, from its start in a small window. Only a new confirmation moves them: not the second click of a
    // double-click, nor a Return key still held down.
    void trashConfirmationAsksAgain_data() {
        QTest::addColumn<QSize>("size");
        QTest::addColumn<QString>("how");
        QTest::newRow("double-click") << QSize(1160, 900) << "click";
        QTest::newRow("double-click, smallest window") << QSize(680, 540) << "click";
        QTest::newRow("held Return, smallest window") << QSize(680, 540) << "key";
        QTest::newRow("long list, smallest window") << QSize(680, 540) << "long";
    }
    void trashConfirmationAsksAgain() {
        QFETCH(QSize, size);
        QFETCH(QString, how);
        QTemporaryDir dir;
        TrashEnvironment trash(dir.path());
        ConfigHome config(dir.filePath("config"));
        ClickWindow w(dir.path(), dir.filePath("ui-settings.json"));
        const int photos = how == "long" ? 8 : 3, marked = photos - 1;
        if (how == "long")
            for (int index = 0; index < photos; ++index)
                w.names << QString("a long name ").repeated(18) + QString::number(index);
        QVERIFY(w.openLibrary(dir.path(), photos, size));
        QCOMPARE(w.window->size(), size);
        w.library->setProperty("reviewKeys", w.keys.mid(0, marked));
        QTRY_VERIFY(!w.backend.catalogSaving() && w.backend.canBackupCatalog());
        QVERIFY(w.click("deleteMarkedPhotos"));
        QTRY_VERIFY(w.shows("confirmDeletePhotos"));
        w.settle();
        auto *dialog = w.window->findChild<QObject *>("deletePhotosDialog");
        auto *confirm = w.find("confirmDeletePhotos"), *text = w.find("deletePhotosText");
        QVERIFY(dialog && dialog->property("opened").toBool() && text);
        const QString asked = text->property("text").toString();

        // As in the review: another photo in place of the first, and a sidecar beside it.
        const QString first = w.backend.libraryModel()->pathAt(0);
        const QString sidecar = first.chopped(4) + ".xmp", name = QFileInfo(sidecar).fileName();
        QVERIFY(QFile::remove(first) && write(first, "another photo") && write(sidecar, "another sidecar"));
        if (how == "key") {
            confirm->forceActiveFocus(Qt::TabFocusReason);
            // A Return held down for longer than a double-click takes.
            for (int i = 0; i < 30; ++i) {
                QKeyEvent press(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier, "\r", i > 0);
                QCoreApplication::sendEvent(w.window, &press);
                QTest::qWait(30);
            }
            QTest::keyRelease(w.window, Qt::Key_Return);
        } else {
            QVERIFY(w.click("confirmDeletePhotos"));
            w.secondClickAt(sceneRect(confirm).center().toPoint());
        }
        w.settle();
        QCOMPARE(trash.trashedFiles(), QStringList());
        QVERIFY(QFileInfo::exists(first) && QFileInfo::exists(sidecar) && !w.backend.catalogTransfer());
        QCOMPARE(w.backend.photos().size(), photos);
        QVERIFY(dialog->property("opened").toBool());
        auto *notice = w.find("deletePhotosNotice");
        QVERIFY(notice && notice->isVisible());
        QVERIFY2(notice->property("text").toString().startsWith("The files changed while this was open"),
                 qPrintable(notice->property("text").toString()));
        const QString asks = text->property("text").toString();
        QVERIFY2(asks != asked && asks.contains("“" + name + "”"), qPrintable(asks));

        // All of the message is in view, and all of the list where it can be; else the list scrolls.
        auto *body = dialog->property("contentItem").value<QQuickItem *>();
        const QRectF view = sceneRect(body).adjusted(-1, -1, 1, 1);
        const QString shown = QString("message %1 to %2, list to %3, view %4 to %5").arg(sceneRect(notice).top())
            .arg(sceneRect(notice).bottom()).arg(sceneRect(text).bottom()).arg(view.top()).arg(view.bottom());
        QVERIFY2(QRectF(QPointF(), QSizeF(size)).contains(sceneRect(body)), qPrintable(shown));
        QVERIFY2(view.contains(sceneRect(notice)) && notice->height() >= notice->implicitHeight(), qPrintable(shown));
        QCOMPARE(view.contains(sceneRect(text)) && view.contains(sceneRect(confirm)), how != "long");
        QVERIFY(text->height() >= text->implicitHeight());
        if (const QByteArray to = qgetenv("PHOTOLAB_STATES_DIR"); !to.isEmpty())
            QVERIFY(w.window->grabWindow().save(QString::fromLocal8Bit(to) + "/asks-again-" + how +
                                               QString::number(size.width()) + ".png"));

        // Confirmed again, exactly the new list goes.
        QTRY_VERIFY(confirm->isEnabled());
        if (how == "key") {
            confirm->forceActiveFocus(Qt::TabFocusReason);
            QTest::keyClick(w.window, Qt::Key_Return);
        } else {
            QVERIFY(w.click("confirmDeletePhotos"));
        }
        QTRY_VERIFY(w.backend.photos().size() == 1 && !w.backend.catalogTransfer());
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QCOMPARE(trash.trashedFiles().size(), marked + 1);
        QVERIFY(trash.trashedFiles().contains(name));
        QTRY_VERIFY(!w.backend.catalogSaving() && w.backend.canBackupCatalog());

        // The next confirmation starts without the message.
        QVERIFY(w.click("undoFileOperation"));
        QTRY_VERIFY(w.backend.photos().size() == photos && !w.backend.catalogTransfer());
        QTRY_VERIFY(!w.backend.catalogSaving() && w.backend.canBackupCatalog());
        w.library->setProperty("reviewKeys", QStringList{w.keys[1]});
        QVERIFY(w.click("deleteMarkedPhotos"));
        QTRY_VERIFY(w.shows("confirmDeletePhotos") && confirm->isEnabled());
        QVERIFY(!notice->isVisible());
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
    }

    void markChecksShowOnAnyPhoto_data() {
        QTest::addColumn<bool>("omarchy");
        QTest::addColumn<QSize>("size");
        QTest::newRow("photolab") << false << QSize(1160, 900);
        QTest::newRow("omarchy-light") << true << QSize(1160, 900);
        QTest::newRow("photolab-smallest") << false << QSize(680, 540);
        QTest::newRow("omarchy-light-smallest") << true << QSize(680, 540);
    }

    // On photos of any brightness and shape, the check is in the picture's top left corner, inside its tile,
    // and covers no text. With PHOTOLAB_STATES_DIR set, it saves the window there with each photo in view.
    void markChecksShowOnAnyPhoto() {
        QFETCH(bool, omarchy);
        QFETCH(QSize, size);
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("theme"));
        QVERIFY(write(dir.path() + "/theme/colors.toml",
                      "mode = \"light\"\naccent = \"#1e66f5\"\nbg = \"#eff1f5\"\nforeground = \"#4c4f69\"\n"));
        ClickWindow w(dir.path(), dir.filePath("ui-settings.json"));
        w.theme.setFollowOmarchyTheme(omarchy);
        const QColor accent = w.theme.accent();
        QCOMPARE(accent, omarchy ? QColor("#1e66f5") : QColor("#FFD60A"));
        const QList<std::tuple<QString, QColor, QSize>> photos{
            {"NEAR_WHITE", QColor("#f8f8f8"), QSize(300, 200)}, {"NEAR_BLACK", QColor("#080808"), QSize(300, 200)},
            {"ACCENT", accent, QSize(300, 200)}, {"GRAY", QColor("#808080"), QSize(300, 200)},
            {"UPRIGHT", QColor("#f8f8f8"), QSize(200, 300)}, {"PANORAMA", QColor("#080808"), QSize(900, 100)}};
        for (const auto &[name, fill, shape] : photos) {
            QImage image(shape, QImage::Format_RGB32);
            image.fill(fill);
            QVERIFY(image.save(dir.filePath(name + ".png")));
            w.names << name;
        }
        QVERIFY(w.openLibrary(dir.path(), int(photos.size()), size));
        QCOMPARE(w.window->size(), size);
        QTest::mouseMove(w.window, QPoint(2, 2));
        // As much text as a tile can have.
        for (int row = 0; row < photos.size(); ++row) {
            w.backend.setPhotoCulling(row, 5, -1, 5);
            QVERIFY(QMetaObject::invokeMethod(w.library, "toggleMark", Q_ARG(QVariant, w.keys[row])));
        }
        for (int row = 0; row < photos.size(); ++row) {
            // GridView.Contain
            QVERIFY(QMetaObject::invokeMethod(w.grid, "positionViewAtIndex", Q_ARG(int, row), Q_ARG(int, 4)));
            w.settle();
            auto *tile = w.tileAt(w.at(w.keys[row]));
            auto *mark = tile ? item(tile, "libraryTileMark") : nullptr;
            QVERIFY(mark && mark->isVisible());
            const QRectF at = sceneRect(mark);
            QVERIFY(sceneRect(tile).contains(at) && sceneRect(w.grid).contains(at));
            int texts = 0, pictures = 0;
            for (auto *part : partOf(tile, "contentItem")->childItems()) {
                if (!part->property("text").toString().isEmpty()) {
                    ++texts;
                    QVERIFY(part->isVisible() && !sceneRect(part).intersects(at));
                } else if (part->property("paintedWidth").toDouble() > 0) {
                    ++pictures;
                    const QRectF room = sceneRect(part);
                    const QSizeF painted(part->property("paintedWidth").toDouble(), part->property("paintedHeight").toDouble());
                    QVERIFY(qAbs(at.left() - (room.center().x() - painted.width() / 2)) <= 1);
                    QVERIFY(at.top() >= room.top() && at.bottom() <= room.bottom());
                    // A panorama can be too thin for the check to start at its top.
                    if (painted.height() > at.height())
                        QVERIFY(qAbs(at.top() - (room.center().y() - painted.height() / 2)) <= 1);
                }
            }
            QCOMPARE(texts, 2);
            QCOMPARE(pictures, 1);
            // The disc in the accent, and a tick on it that reads at 3:1 or more, whatever the photo.
            const QImage window = w.window->grabWindow();
            const double ratio = double(window.width()) / w.window->width();
            const QImage shot = window.copy(QRectF(at.topLeft() * ratio, at.size() * ratio).toAlignedRect());
            const QRect inside = shot.rect().adjusted(shot.width() / 6, shot.height() / 6, -shot.width() / 6, -shot.height() / 6);
            int disc = 0, drawn = 0;
            for (int y = inside.top(); y <= inside.bottom(); ++y)
                for (int x = inside.left(); x <= inside.right(); ++x) {
                    disc += shot.pixelColor(x, y) == accent;
                    drawn += contrastRatio(shot.pixelColor(x, y), accent) >= 3.0;
                }
            QVERIFY2(disc > inside.width() * inside.height() / 2 && drawn >= 8,
                     qPrintable(QString("%1: %2 disc, %3 tick").arg(w.names[row]).arg(disc).arg(drawn)));
            if (const QString folder = qEnvironmentVariable("PHOTOLAB_STATES_DIR"); !folder.isEmpty())
                QVERIFY(window.save(QString("%1/mark-%2-%3.png").arg(folder, QTest::currentDataTag(), w.names[row])));
        }
        QTRY_VERIFY(!w.backend.catalogSaving());
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
    }

    // The photo the grid is on looks different marked and unmarked, by the mouse and with the keyboard's ring,
    // and unlike a plain and a marked one. With PHOTOLAB_STATES_DIR set, it saves the window there.
    void highlightedPhotosShowTheirMark() {
        QTemporaryDir dir;
        ClickWindow w(dir.path(), dir.filePath("ui-settings.json"));
        w.names = QStringList{"PLAIN", "MARKED", "HIGHLIGHTED"};
        for (int photo = 0; photo < w.names.size(); ++photo) {
            QImage image(300, 200, QImage::Format_RGB32);
            image.fill(QColor(60 + photo, 110, 150)); // As good as one picture, but no duplicates.
            QVERIFY(image.save(dir.filePath(w.names[photo] + ".png")));
        }
        QVERIFY(w.openLibrary(dir.path(), int(w.names.size())));
        w.clickOn(w.keys[1]);
        for (const bool keyboard : {false, true}) {
            if (keyboard) {
                QTest::keyClick(w.window, Qt::Key_Left);
                QTest::keyClick(w.window, Qt::Key_Right);
            } else {
                w.clickOn(w.keys[2]);
                w.clickOn(w.keys[2]);
            }
            QTest::mouseMove(w.window, QPoint(2, 2));
            QImage pictures[2];
            for (const bool marked : {false, true}) {
                if (marked)
                    QVERIFY(QMetaObject::invokeMethod(w.library, "toggleMark", Q_ARG(QVariant, w.keys[2])));
                w.settle();
                QCOMPARE(w.current(), w.keys[2]);
                QCOMPARE(w.marks().contains(w.keys[2]), marked);
                for (int photo = 0; photo < 3; ++photo) {
                    auto *tile = w.tileAt(w.at(w.keys[photo]));
                    QVERIFY(tile);
                    QCOMPARE(item(tile, "libraryTileMark") != nullptr, photo == 1 || (photo == 2 && marked));
                    QCOMPARE(partOf(tile, "background")->property("chosen").toBool(), photo == 2);
                    QCOMPARE(item(partOf(tile, "background"), "focusRing")->isVisible(), photo == 2 && keyboard);
                }
                const QImage window = w.window->grabWindow();
                const double ratio = double(window.width()) / w.window->width();
                const QRectF at = sceneRect(w.tileAt(w.at(w.keys[2])));
                pictures[marked] = window.copy(QRectF(at.topLeft() * ratio, at.size() * ratio).toAlignedRect());
                if (const QString folder = qEnvironmentVariable("PHOTOLAB_STATES_DIR"); !folder.isEmpty())
                    QVERIFY(window.save(QString("%1/states-%2-%3.png").arg(folder, keyboard ? "keyboard" : "mouse",
                                                                          marked ? "marked" : "unmarked")));
            }
            int changed = 0;
            for (int y = 0; y < pictures[0].height(); ++y)
                for (int x = 0; x < pictures[0].width(); ++x)
                    changed += pictures[0].pixel(x, y) != pictures[1].pixel(x, y);
            QVERIFY2(changed >= 200, qPrintable(QString::number(changed)));
            QVERIFY(QMetaObject::invokeMethod(w.library, "toggleMark", Q_ARG(QVariant, w.keys[2])));
        }
        QTRY_VERIFY(!w.backend.catalogSaving());
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
    }

    // The check is part of its tile for the mouse: clicks, double-clicks, drags, and hover on it are the
    // tile's, and neither it nor anything in a tile moves as it comes and goes.
    void markChecksLeaveTheMouseToTheirTile() {
        const HoverOn hover;
        QTemporaryDir dir;
        ClickWindow w(dir.path(), dir.filePath("ui-settings.json"));
        QVERIFY(w.openLibrary(dir.path(), 4));
        w.sortBy(5);
        QTRY_VERIFY(w.library->property("canReorder").toBool() && w.showsGrid());
        const auto places = [&] {
            QList<QRectF> found{w.photosRect()};
            for (const QString &key : std::as_const(w.keys)) {
                auto *tile = w.tileAt(w.at(key));
                found << sceneRect(tile);
                for (auto *part : partOf(tile, "contentItem")->childItems())
                    found << sceneRect(part);
            }
            return found;
        };
        w.clickOn(w.keys[1]);
        w.clickOn(w.keys[1]);
        w.settle();
        const auto before = places();
        w.clickOn(w.keys[1]);
        w.settle();
        QCOMPARE(places(), before);
        const auto tile = [&] { return w.tileAt(w.at(w.keys[1])); };
        const auto onMark = [&] {
            auto *mark = item(tile(), "libraryTileMark");
            return mark ? sceneRect(mark).center().toPoint() : QPoint(-1, -1);
        };
        const QPoint mark = onMark();
        QVERIFY(mark.x() >= 0);

        QTest::mouseMove(w.window, QPoint(2, 2));
        QTRY_VERIFY(!tile()->property("hovered").toBool());
        QTest::mouseMove(w.window, mark);
        QTRY_VERIFY(tile()->property("hovered").toBool());
        QTest::mouseClick(w.window, Qt::LeftButton, {}, mark);
        QVERIFY(w.marks().isEmpty());
        QTRY_VERIFY(!item(tile(), "libraryTileMark"));
        QCOMPARE(places(), before);
        w.settle();
        QTest::mouseClick(w.window, Qt::LeftButton, {}, mark);
        QCOMPARE(w.marks(), QStringList{w.keys[1]});
        w.settle();
        // Its first click takes the check away, and the second still opens the photo.
        QTest::mouseDClick(w.window, Qt::LeftButton, {}, mark);
        QTRY_VERIFY(w.showsDevelop());
        QCOMPARE(w.backend.photoKey(), w.keys[1]);
        QCOMPARE(w.marks(), QStringList{w.keys[1]});
        QTest::keyClick(w.window, Qt::Key_Escape);
        QTRY_VERIFY(w.showsGrid());

        // A drag from the check moves the photo and keeps its mark.
        const QPoint from = onMark(), to = w.at(w.keys[3]);
        QTest::mousePress(w.window, Qt::LeftButton, {}, from);
        for (int step = 1; step <= 10; ++step)
            QTest::mouseMove(w.window, from + (to - from) * step / 10);
        QTest::mouseRelease(w.window, Qt::LeftButton, {}, to);
        QTRY_COMPARE(w.backend.libraryModel()->shownKeys(), (QStringList{w.keys[0], w.keys[2], w.keys[3], w.keys[1]}));
        QCOMPARE(w.marks(), QStringList{w.keys[1]});
        QTRY_VERIFY(w.showsGrid() && onMark().x() >= 0);
        QTRY_VERIFY(!w.backend.catalogSaving());
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
    }

    void helpDescribesLibraryClicks() {
        QTemporaryDir dir;
        LayoutWindow w(dir.path(), dir.filePath("ui-settings.json"));
        QVERIFY(w.open(dir.path(), 1));
        auto *help = w.window->findChild<QObject *>("help");
        QVERIFY(help && QMetaObject::invokeMethod(help, "open"));
        QTRY_VERIFY(help->property("opened").toBool());
        QStringList texts;
        const std::function<void(QQuickItem *)> read = [&](QQuickItem *in) {
            if (const QString text = in->property("text").toString(); !text.isEmpty())
                texts << text;
            for (auto *child : in->childItems())
                read(child);
        };
        read(help->property("contentItem").value<QQuickItem *>());
        const auto shows = [&](const QString &action, const QString &keys) {
            const int at = texts.indexOf(action);
            return at >= 0 && texts.value(at + 1) == keys;
        };
        QVERIFY(shows("Mark or unmark a photo (Library)", "Click, Space"));
        QVERIFY(shows("Open one photo (Library)", "Double-click, Enter"));
        QVERIFY(shows("Develop, with the marked photos if any", "D"));
    }

    // Issue #254: the module switcher, G and D, Ctrl+L, and Esc move between Library and Develop, keeping
    // the selection, and G, D, and the layout's keys wait while a field, a dialog, or a list has the keys.
    void modulesSwitchByButtonAndKey() {
        QTemporaryDir dir;
        LayoutWindow w(dir.path(), dir.filePath("ui-settings.json"));
        QVERIFY(w.open(dir.path(), 3));
        auto *window = w.window;
        w.backend.select(1);
        QTRY_VERIFY(w.backend.sourceReady());
        const QString open = w.backend.photoKey();

        QVERIFY(w.click("libraryModule"));
        QTRY_VERIFY(w.library());
        auto *grid = w.find("libraryGrid"), *library = w.find("library");
        QTRY_VERIFY(grid->hasActiveFocus());
        QVERIFY(w.click("libraryModule")); // Already there: nothing changes.
        QVERIFY(w.library());
        // The grid is on the photo that was open.
        QTRY_COMPARE(library->property("currentKey").toString(), open);
        QVERIFY(w.click("developModule"));
        QTRY_VERIFY(!w.library());
        QCOMPARE(w.backend.photoKey(), open);

        QTest::keyClick(window, Qt::Key_D);
        QVERIFY(!w.library());
        QTest::keyClick(window, Qt::Key_G);
        QTRY_VERIFY(w.library() && grid->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_G);
        QVERIFY(w.library());
        // D opens the photo the grid is on.
        QTest::keyClick(window, Qt::Key_Left);
        QTRY_VERIFY(library->property("currentKey").toString() != open);
        const QString other = library->property("currentKey").toString();
        QTest::keyClick(window, Qt::Key_D);
        QTRY_VERIFY(!w.library());
        QCOMPARE(w.backend.photoKey(), other);
        QTRY_VERIFY(w.backend.sourceReady());
        // Opened from the library, Esc goes back to it; Ctrl+L goes either way.
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(w.library());
        QTRY_VERIFY(grid->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!w.library());
        QTest::keyClick(window, Qt::Key_L, Qt::ControlModifier);
        QTRY_VERIFY(w.library());

        const auto pressLayoutKeys = [&] {
            for (const auto key : {Qt::Key_G, Qt::Key_D, Qt::Key_F6, Qt::Key_F7, Qt::Key_F8})
                QTest::keyClick(window, key);
            for (const auto key : {Qt::Key_1, Qt::Key_2, Qt::Key_5})
                QTest::keyClick(window, key, Qt::ControlModifier);
        };
        const auto state = [&] {
            return QVariantList{w.library(), w.layout.developLeftOpen(), w.layout.developRightOpen(),
                                w.layout.libraryLeftOpen(), w.layout.filmstripOpen(), w.layout.sections()};
        };
        // Typing in the search.
        auto *search = w.find("librarySearch");
        search->forceActiveFocus();
        QTRY_VERIFY(search->hasActiveFocus());
        auto before = state();
        pressLayoutKeys();
        QCOMPARE(search->property("text").toString(), QString("gd"));
        QCOMPARE(state(), before);
        search->setProperty("text", QString());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(grid->hasActiveFocus());
        // An open list.
        auto *sort = w.find("librarySort");
        QVERIFY(w.click("librarySort"));
        auto *list = sort->property("popup").value<QObject *>();
        QTRY_VERIFY(list->property("opened").toBool());
        pressLayoutKeys();
        QCOMPARE(state(), before);
        QMetaObject::invokeMethod(list, "close");
        QTRY_VERIFY(!list->property("visible").toBool());
        // A slider's number, which takes no letters either.
        QTest::keyClick(window, Qt::Key_L, Qt::ControlModifier);
        QTRY_VERIFY(!w.library());
        auto *number = w.find("adjustmentValue1");
        QVERIFY(w.click("adjustmentValue1"));
        QTRY_VERIFY(number->hasActiveFocus());
        before = state();
        pressLayoutKeys();
        QTest::keyClick(window, Qt::Key_E);
        QCOMPARE(state(), before);
        QCOMPARE(number->property("text").toString(), QString("0"));
        // A snapshot's name.
        auto *name = w.find("snapshotName");
        name->forceActiveFocus();
        pressLayoutKeys();
        QCOMPARE(name->property("text").toString(), QString("gd"));
        QCOMPARE(state(), before);
        name->setProperty("text", QString());
        w.find("adjustmentSlider0")->forceActiveFocus();
        // An open list in Develop, where E waits too.
        auto *panel = w.find("adjustmentPanel");
        const QString showing = panel->property("showing").toString();
        QVERIFY(w.click("scopeMode"));
        auto *scopes = w.find("scopeMode")->property("popup").value<QObject *>();
        QTRY_VERIFY(scopes->property("opened").toBool());
        pressLayoutKeys();
        QTest::keyClick(window, Qt::Key_E);
        QCOMPARE(state(), before);
        QCOMPARE(panel->property("showing").toString(), showing);
        QMetaObject::invokeMethod(scopes, "close");
        QTRY_VERIFY(!scopes->property("visible").toBool());
        QTest::keyClick(window, Qt::Key_E);
        QTRY_VERIFY(panel->property("showing").toString() != showing);
        showPanel(panel, "develop");
        w.find("adjustmentSlider0")->forceActiveFocus();
        before = state();
        // A dialog.
        auto *help = window->findChild<QObject *>("help");
        QTest::keyClick(window, '?');
        QTRY_VERIFY(help->property("opened").toBool());
        pressLayoutKeys();
        QCOMPARE(state(), before);
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!help->property("visible").toBool());
        // And cropping, where only the crop tools show.
        QTest::keyClick(window, Qt::Key_C);
        QTRY_VERIFY(w.shows("cropPanel"));
        pressLayoutKeys();
        QCOMPARE(state(), before);
        // X and O are the crop tools', but not while a number is typed.
        auto *view = w.find("photoView"), *overlay = w.find("cropOverlay"), *angle = w.find("straightenValue");
        QVERIFY(QMetaObject::invokeMethod(view, "chooseAspect", Q_ARG(QVariant, 3))); // 4:5
        const auto crop = [&] {
            return QVariantList{overlay->property("aspectWidth"), overlay->property("aspectHeight"),
                                overlay->property("guide")};
        };
        const auto chosen = crop();
        QVERIFY(chosen[0] != chosen[1]);
        angle->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_X);
        QTest::keyClick(window, Qt::Key_O);
        QCOMPARE(crop(), chosen);
        view->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_X);
        QTest::keyClick(window, Qt::Key_O);
        QCOMPARE(crop(), (QVariantList{chosen[1], chosen[0], chosen[2].toInt() + 1}));
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!w.shows("cropPanel"));
        // Then they work again.
        QTest::keyClick(window, Qt::Key_G);
        QTRY_VERIFY(w.library());
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
        QTRY_VERIFY(!w.backend.catalogSaving());
    }

    // Issue #254: panels and sections collapse by click and by key, panels resize by drag and by arrows
    // within their limits, and another start of the app shows them as they were left.
    void layoutPersistsAcrossARestart() {
        QTemporaryDir dir;
        const QString settingsPath = dir.filePath("ui-settings.json");
        {
            LayoutWindow w(dir.path(), settingsPath);
            QVERIFY(w.open(dir.path(), 2, QSize(1400, 900)));
            auto *window = w.window;
            const auto drag = [&](const QString &grip, QPoint by) {
                // Where the grip is once laid out, as a person would see it. Until its first layout, the library
                // has no width and its panel is at the least one (issue #294).
                QTRY_VERIFY(!QQuickTest::qIsPolishScheduled(window));
                const QPoint from = sceneRect(w.find(grip)).center().toPoint();
                QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, from);
                QTest::mouseMove(window, from + by / 2);
                QTest::mouseMove(window, from + by);
                QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, from + by);
            };
            QVERIFY(w.shows("developPanel") && w.shows("adjustmentPanel") && w.shows("filmstrip"));
            QCOMPARE(w.find("developPanel")->width(), 220.0);
            QCOMPARE(w.find("adjustmentPanel")->width(), 272.0);
            // Each grip follows the pointer, away from its panel's far edge.
            drag("developLeftGrip", QPoint(40, 0));
            QTRY_COMPARE(w.find("developPanel")->width(), 260.0);
            drag("developRightGrip", QPoint(-48, 0));
            QTRY_COMPARE(w.find("adjustmentPanel")->width(), 320.0);
            drag("filmstripGrip", QPoint(0, -23));
            QTRY_COMPARE(w.layout.filmstripHeight(), 100);
            // By keyboard, and no further than the limits.
            w.find("developRightGrip")->forceActiveFocus();
            QTest::keyClick(window, Qt::Key_Left);
            QCOMPARE(w.layout.developRightWidth(), 330);
            QTest::keyClick(window, Qt::Key_Right);
            QCOMPARE(w.layout.developRightWidth(), 320);
            drag("developLeftGrip", QPoint(400, 0));
            QTRY_COMPARE(w.layout.developLeftWidth(), 360);
            drag("developLeftGrip", QPoint(-330, 0));
            QTRY_COMPARE(w.layout.developLeftWidth(), 180);

            // Hidden by its button, a panel leaves a rail that shows it again; so do the keys.
            QVERIFY(w.click("hideDevelopLeft"));
            QTRY_VERIFY(!w.shows("developPanel") && w.shows("showDevelopLeft"));
            QVERIFY(w.click("showDevelopLeft"));
            QTRY_VERIFY(w.shows("developPanel") && !w.shows("showDevelopLeft"));
            QVERIFY(w.click("hideDevelopRight"));
            QTRY_VERIFY(!w.shows("adjustmentPanel"));
            QTest::keyClick(window, Qt::Key_F8);
            QTRY_VERIFY(w.shows("adjustmentPanel"));
            QTest::keyClick(window, Qt::Key_F7);
            QTRY_VERIFY(!w.shows("developPanel"));

            // Sections, by click, by key, and with Return on their headers.
            QVERIFY(w.shows("adjustmentSlider0") && !w.shows("mixerRow"));
            QVERIFY(w.click("developSection"));
            QTRY_VERIFY(!w.shows("adjustmentSlider0"));
            QTest::keyClick(window, Qt::Key_3, Qt::ControlModifier);
            QTRY_VERIFY(w.shows("detailHeading"));
            auto *info = w.find("infoSection");
            info->forceActiveFocus();
            QTest::keyClick(window, Qt::Key_Return);
            QTRY_VERIFY(w.shows("metadataPanel"));
            // A section's key shows a hidden panel first, expanded.
            QTest::keyClick(window, Qt::Key_F8);
            QTRY_VERIFY(!w.shows("adjustmentPanel"));
            QTest::keyClick(window, Qt::Key_4, Qt::ControlModifier);
            QTRY_VERIFY(w.shows("metadataPanel"));
            QTest::keyClick(window, Qt::Key_4, Qt::ControlModifier);
            QTRY_VERIFY(!w.shows("metadataPanel"));

            // The library's panel, of its own width.
            QTest::keyClick(window, Qt::Key_G);
            QTRY_VERIFY(w.shows("libraryPanel"));
            drag("libraryPanelGrip", QPoint(60, 0));
            QTRY_COMPARE(w.find("libraryPanel")->width(), 280.0);
            QTest::keyClick(window, Qt::Key_2, Qt::ControlModifier);
            QTRY_VERIFY(!w.shows("createLibraryAlbum"));
            QVERIFY(w.click("hideLibraryPanel"));
            QTRY_VERIFY(!w.shows("libraryPanel") && w.shows("showLibraryPanel"));
            QTest::keyClick(window, Qt::Key_F7);
            QTRY_VERIFY(w.shows("libraryPanel"));
            QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
            QTRY_VERIFY(!w.backend.catalogSaving());
        }
        QFile file(settingsPath);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto kept = QJsonDocument::fromJson(file.readAll()).object().value("workspace").toObject();
        QCOMPARE(kept.value("developLeft").toObject().value("open"), QJsonValue(false));
        QCOMPARE(kept.value("filmstrip").toObject().value("height").toInt(), 100);

        LayoutWindow again(dir.path(), settingsPath);
        QVERIFY(again.open(dir.path(), 2, QSize(1400, 900)));
        QVERIFY(!again.shows("developPanel") && again.shows("adjustmentPanel"));
        QCOMPARE(again.find("adjustmentPanel")->width(), 320.0);
        QCOMPARE(again.layout.developLeftWidth(), 180);
        QVERIFY(!again.shows("adjustmentSlider0") && again.shows("detailHeading") && !again.shows("metadataPanel"));
        QTest::keyClick(again.window, Qt::Key_G);
        QTRY_VERIFY(again.shows("libraryPanel") && !QQuickTest::qIsPolishScheduled(again.window));
        QCOMPARE(again.find("libraryPanel")->width(), 280.0);
        QVERIFY(!again.shows("createLibraryAlbum") && again.shows("newLibraryFolder"));
        QTRY_VERIFY(!again.backend.catalogSaving());
    }

    // In a window too narrow for both of Develop's panels, one shows at a time and the photo keeps its room.
    void narrowWindowsShowOneSidePanel() {
        QTemporaryDir dir;
        LayoutWindow w(dir.path(), dir.filePath("ui-settings.json"));
        QVERIFY(w.open(dir.path(), 1, QSize(680, 540)));
        QTRY_VERIFY(w.shows("adjustmentPanel") && !w.shows("developPanel"));
        QVERIFY(w.click("showDevelopLeft"));
        QTRY_VERIFY(w.shows("developPanel") && !w.shows("adjustmentPanel"));
        QTRY_VERIFY(w.find("photoView")->width() >= 380);
        QVERIFY(w.click("showDevelopRight"));
        QTRY_VERIFY(w.shows("adjustmentPanel") && !w.shows("developPanel"));
        // The other wasn't hidden for good: a wider window shows both.
        w.window->resize(1160, 760);
        QTRY_VERIFY(w.shows("adjustmentPanel") && w.shows("developPanel"));
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
        QTRY_VERIFY(!w.backend.catalogSaving());
    }

    // Issue #254: a slider's number can be typed. It takes numbers only, stays in the slider's range, and
    // each one committed is one undo step.
    void sliderNumbersCanBeTyped() {
        QTemporaryDir dir;
        LayoutWindow w(dir.path(), dir.filePath("ui-settings.json"));
        QVERIFY(w.open(dir.path(), 2));
        auto *window = w.window;
        const auto type = [&](const QString &field, const QByteArray &text, Qt::Key end) {
            auto *input = w.find(field);
            QVERIFY(input);
            input->forceActiveFocus();
            QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
            for (const char key : text)
                QTest::keyClick(window, key);
            QTest::keyClick(window, end);
        };
        const auto value = [&](int control) { return w.backend.values()[control].toInt(); };
        const auto steps = [&] { return w.backend.historySteps().size(); };
        const auto start = steps();
        auto *contrast = w.find("adjustmentValue1");
        QCOMPARE(contrast->property("text").toString(), QString("0"));

        type("adjustmentValue1", "35", Qt::Key_Return);
        QCOMPARE(value(1), 35);
        QCOMPARE(steps(), start + 1);
        // The slider has the focus next, so the window's keys work again.
        QVERIFY(w.find("adjustmentSlider1")->hasActiveFocus());
        // Past either end, the end.
        type("adjustmentValue1", "900", Qt::Key_Return);
        QCOMPARE(value(1), 100);
        QCOMPARE(contrast->property("text").toString(), QString("100"));
        type("adjustmentValue1", "-900", Qt::Key_Tab);
        QCOMPARE(value(1), -100);
        QCOMPARE(steps(), start + 3);
        // Letters aren't taken, and what is no number changes nothing.
        type("adjustmentValue1", "abc", Qt::Key_Return);
        QCOMPARE(value(1), -100);
        type("adjustmentValue1", "-", Qt::Key_Return);
        QCOMPARE(value(1), -100);
        contrast->forceActiveFocus();
        contrast->setProperty("text", "12x");
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(value(1), -100);
        contrast->forceActiveFocus();
        contrast->setProperty("text", "");
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(value(1), -100);
        QCOMPARE(contrast->property("text").toString(), QString("-100"));
        // Escape puts the value back, and stays in Develop.
        type("adjustmentValue1", "7", Qt::Key_Escape);
        QCOMPARE(value(1), -100);
        // The same number is no step.
        type("adjustmentValue1", "-100", Qt::Key_Return);
        QCOMPARE(steps(), start + 3);
        // Exposure is typed in EV, finer than the slider's own steps, and shown with its unit.
        type("adjustmentValue0", "0.33", Qt::Key_Return);
        QCOMPARE(value(0), 33);
        QCOMPARE(w.find("adjustmentValue0")->property("text").toString(), QString("0.33 EV"));
        QCOMPARE(steps(), start + 4);
        w.backend.undo();
        QCOMPARE(value(0), 0);
        w.backend.undo();
        QCOMPARE(value(1), 100);
        w.backend.undo();
        QCOMPARE(value(1), 35);
        w.backend.undo();
        QCOMPARE(value(1), 0);
        QVERIFY(!w.backend.canUndo());
        // A number left in the field while another photo opens isn't given to that photo.
        contrast->forceActiveFocus();
        contrast->setProperty("text", "44");
        w.backend.select(1);
        QTRY_VERIFY(w.backend.sourceReady());
        w.find("adjustmentSlider0")->forceActiveFocus();
        QVERIFY(!contrast->hasActiveFocus());
        QCOMPARE(value(1), 0);
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
        QTRY_VERIFY(!w.backend.catalogSaving());
    }

    // Issue #254: a double-click on a slider resets it in one step, wherever it is clicked; a drag and a
    // click are still one step each.
    void doubleClickResetsASlider() {
        QTemporaryDir dir;
        LayoutWindow w(dir.path(), dir.filePath("ui-settings.json"));
        QVERIFY(w.open(dir.path(), 1));
        auto *window = w.window;
        const auto value = [&] { return w.backend.values()[1].toInt(); };
        const auto steps = [&] { return w.backend.historyStep(); };
        auto *slider = w.find("adjustmentSlider1");
        const auto at = [&](double part) {
            const QRectF bounds = sceneRect(slider);
            return QPointF(bounds.left() + bounds.width() * part, bounds.center().y()).toPoint();
        };
        const auto start = steps();
        w.backend.adjust(1, 40);
        w.backend.finishAdjustment();
        QCOMPARE(steps(), start + 1);
        const int settled = QGuiApplication::styleHints()->mouseDoubleClickInterval() + 100;
        for (const double part : {0.7, 0.2}) {
            const auto before = steps();
            QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, at(part));
            QTest::mouseDClick(window, Qt::LeftButton, Qt::NoModifier, at(part));
            QTRY_COMPARE(value(), 0);
            QTest::qWait(settled);
            QCOMPARE(value(), 0);
            QCOMPARE(steps(), before + 1);
            w.backend.undo();
            QCOMPARE(value(), 40);
        }
        // Back at its default already, a double-click leaves no step.
        w.backend.adjust(1, 0);
        w.backend.finishAdjustment();
        auto before = steps();
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, at(0.7));
        QTest::mouseDClick(window, Qt::LeftButton, Qt::NoModifier, at(0.7));
        QTest::qWait(settled);
        QCOMPARE(value(), 0);
        QCOMPARE(steps(), before);
        // A click, once it can't become a double-click, and a drag.
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, at(0.8));
        QTest::qWait(settled);
        QVERIFY(value() > 40);
        QCOMPARE(steps(), before + 1);
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, at(0.8));
        QTest::mouseMove(window, at(0.6));
        QTest::mouseMove(window, at(0.3));
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, at(0.3));
        QTRY_VERIFY(value() < 0);
        QCOMPARE(steps(), before + 2);
        // One undo takes back the drag alone.
        w.backend.undo();
        QVERIFY(value() > 40);
        // A click here and a drag of another slider right after it are a step each, however long the drag.
        before = steps();
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, at(0.6));
        const QRectF next = sceneRect(w.find("adjustmentSlider2"));
        const auto along = [&](double part) {
            return QPointF(next.left() + next.width() * part, next.center().y()).toPoint();
        };
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, along(0.5));
        QTest::mouseMove(window, along(0.6));
        QTest::mouseMove(window, along(0.7));
        QTest::qWait(settled);
        QTest::mouseMove(window, along(0.9));
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, along(0.9));
        QTRY_VERIFY(w.backend.values()[2].toInt() > 50);
        QCOMPARE(steps(), before + 2);
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
        QTRY_VERIFY(!w.backend.catalogSaving());
    }

    // Issue #254: a double-click on a slider already at its default, away from the handle, leaves no step
    // and keeps the one to redo, whatever the slider changes.
    void doubleClickAtDefaultKeepsRedo_data() {
        QTest::addColumn<QString>("panelName");
        QTest::addColumn<QString>("sliderName");
        QTest::addColumn<double>("part");
        QTest::newRow("contrast") << "develop" << "adjustmentSlider1" << 0.7;
        QTest::newRow("sampled color") << "color" << "sampledSlider5" << 0.7;
        QTest::newRow("mask") << "masks" << "maskLocal1" << 0.7;
        QTest::newRow("spot") << "retouch" << "spotOpacity" << 0.3;
    }
    void doubleClickAtDefaultKeepsRedo() {
        QFETCH(QString, panelName);
        QFETCH(QString, sliderName);
        QFETCH(double, part);
        QTemporaryDir dir;
        LayoutWindow w(dir.path(), dir.filePath("ui-settings.json"));
        QVERIFY(w.open(dir.path(), 1));
        QCOMPARE(w.backend.sampleColor(0.5, 0.5), 0);
        QCOMPARE(w.backend.addMask(1), 0);
        QCOMPARE(w.backend.addSpot(0.5, 0.5, 0.05, 0), 0);
        auto *panel = w.find("adjustmentPanel");
        showPanel(panel, panelName.toUtf8().constData());
        if (panelName == "retouch")
            QVERIFY(QMetaObject::invokeMethod(panel, "chooseSpot", Q_ARG(QVariant, 0)));
        w.backend.adjust(0, 25);
        w.backend.finishAdjustment();
        w.backend.undo();
        QVERIFY(w.backend.canRedo());
        const int step = w.backend.historyStep(), count = w.backend.historySteps().size();

        QTRY_VERIFY(w.shows(sliderName));
        auto *slider = w.find(sliderName);
        QVERIFY(QQuickTest::qWaitForPolish(w.window));
        QVERIFY(scrollIntoView(slider));
        const double standard = slider->property("value").toDouble();
        const QRectF bounds = sceneRect(slider);
        const QPoint at = QPointF(bounds.left() + bounds.width() * part, bounds.center().y()).toPoint();
        QTest::mouseClick(w.window, Qt::LeftButton, Qt::NoModifier, at);
        // The first click did change it.
        QVERIFY(w.find(sliderName)->property("value").toDouble() != standard);
        QVERIFY(!w.backend.canRedo());
        QTest::mouseDClick(w.window, Qt::LeftButton, Qt::NoModifier, at);
        QTRY_VERIFY(w.backend.canRedo());
        QTRY_COMPARE(w.find(sliderName)->property("value").toDouble(), standard);
        QCOMPARE(w.backend.historyStep(), step);
        QCOMPARE(w.backend.historySteps().size(), count);
        w.backend.redo();
        QCOMPARE(w.backend.values()[0].toInt(), 25);
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
        QTRY_VERIFY(!w.backend.catalogSaving());
    }

    // Issue #254: every slider of Develop has its number beside it, in each section, tool, and crop.
    void everySliderHasANumber() {
        QTemporaryDir dir;
        LayoutWindow w(dir.path(), dir.filePath("ui-settings.json"));
        QVERIFY(w.open(dir.path(), 1));
        QVERIFY(w.backend.addMask(1) >= 0); // Radial: its feather too.
        int seen = 0;
        const std::function<QString(QQuickItem *)> without = [&](QQuickItem *from) -> QString {
            for (auto *child : from->childItems()) {
                if (child->isVisible() && child->inherits("QQuickSlider")) {
                    ++seen;
                    const QString number = child->parentItem()->property("valueName").toString();
                    auto *field = number.isEmpty() ? nullptr : item(child->parentItem(), number);
                    if (!field || !field->isVisible() || !field->inherits("QQuickTextField")
                        || field->property("text").toString().isEmpty())
                        return child->objectName() + " has no number";
                }
                if (const QString found = without(child); !found.isEmpty())
                    return found;
            }
            return {};
        };
        auto *panel = w.find("adjustmentPanel");
        for (const char *name : {"develop", "color", "effects", "masks", "retouch"}) {
            showPanel(panel, name);
            QTRY_COMPARE(panel->property("showing").toString(), QString(name));
            seen = 0;
            const QString found = without(w.window->contentItem());
            QVERIFY2(found.isEmpty(), qPrintable(found));
            QVERIFY2(seen > 0, name);
        }
        QTest::keyClick(w.window, Qt::Key_C);
        QTRY_VERIFY(cropLaidOut(w.window->contentItem()));
        seen = 0;
        const QString found = without(w.window->contentItem());
        QVERIFY2(found.isEmpty(), qPrintable(found));
        QCOMPARE(seen, 3);
        // Straighten is typed in degrees, and Return takes the number rather than applying the crop.
        auto *angle = w.find("straightenValue");
        angle->forceActiveFocus();
        QTest::keyClick(w.window, Qt::Key_A, Qt::ControlModifier);
        for (const char key : QByteArray("2.5"))
            QTest::keyClick(w.window, key);
        QTest::keyClick(w.window, Qt::Key_Return);
        QVERIFY(w.window->property("cropping").toBool());
        QCOMPARE(w.find("photoView")->property("straighten").toInt(), 25);
        QCOMPARE(angle->property("text").toString(), QString("2.5°"));
        QTest::keyClick(w.window, Qt::Key_Escape);
        QTRY_VERIFY(!w.window->property("cropping").toBool());
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
        QTRY_VERIFY(!w.backend.catalogSaving());
    }

    // Issue #254: the filmstrip hides by its button and F6 and resizes within its limits, and only the
    // tiles in view hold a thumbnail, none while it is hidden.
    void filmstripHidesResizesAndStaysLazy() {
        QTemporaryDir dir;
        LayoutWindow w(dir.path(), dir.filePath("ui-settings.json"));
        QVERIFY(w.open(dir.path(), 24, QSize(900, 800)));
        auto *window = w.window;
        auto *strip = w.find("filmstrip");
        const auto inView = [&] {
            QStringList keys;
            for (auto *tile : strip->property("contentItem").value<QQuickItem *>()->childItems())
                if (const QString key = tile->property("photoKey").toString(); !key.isEmpty() && tile->isVisible()
                        && sceneRect(tile).intersects(sceneRect(strip)))
                    keys << key;
            return keys;
        };
        const auto sorted = [](QStringList keys) { keys.sort(); return keys; };
        QTRY_VERIFY(w.requested().size() > 3);
        QTRY_COMPARE(sorted(w.requested()), sorted(inView()));
        const auto many = w.requested().size();
        QVERIFY(many < 12);
        // Scrolled, the tiles that left let go of theirs.
        const QString first = w.requested().first();
        strip->setProperty("contentX", 1200);
        QTRY_VERIFY(!w.requested().isEmpty() && !w.requested().contains(first));
        QTRY_COMPARE(sorted(w.requested()), sorted(inView()));

        // Hidden, no tile holds one, and the photo has its room.
        const qreal photoHeight = w.find("photoView")->height();
        QVERIFY(w.click("filmstripToggle"));
        QTRY_VERIFY(!strip->isVisible());
        QTRY_VERIFY(w.requested().isEmpty());
        QTRY_VERIFY(w.find("photoView")->height() > photoHeight + 60);
        QTest::keyClick(window, Qt::Key_F6);
        QTRY_VERIFY(strip->isVisible() && !w.requested().isEmpty());
        QTRY_COMPARE(sorted(w.requested()), sorted(inView()));
        QTest::keyClick(window, Qt::Key_F6);
        QTRY_VERIFY(!strip->isVisible() && w.requested().isEmpty());
        QVERIFY(w.click("filmstripToggle"));
        QTRY_VERIFY(strip->isVisible());

        // Larger tiles, fewer of them; and no larger or smaller than the limits.
        strip->setProperty("contentX", 0);
        w.find("filmstripGrip")->forceActiveFocus();
        for (int press = 0; press < 12; ++press)
            QTest::keyClick(window, Qt::Key_Up);
        QCOMPARE(w.layout.filmstripHeight(), 120);
        QTRY_COMPARE(strip->height(), 124.0);
        QTRY_VERIFY(w.requested().size() < many);
        QTRY_COMPARE(sorted(w.requested()), sorted(inView()));
        for (int press = 0; press < 12; ++press)
            QTest::keyClick(window, Qt::Key_Down);
        QCOMPARE(w.layout.filmstripHeight(), 60);
        QTRY_VERIFY(w.requested().size() > many);
        QTRY_COMPARE(sorted(w.requested()), sorted(inView()));

        // By keyboard the strip is one stop, whose arrows open the photo beside.
        strip->forceActiveFocus();
        QCOMPARE(w.backend.selected(), 0);
        QTest::keyClick(window, Qt::Key_Right);
        QCOMPARE(w.backend.selected(), 1);
        QTest::keyClick(window, Qt::Key_Left);
        QTest::keyClick(window, Qt::Key_Left);
        QCOMPARE(w.backend.selected(), 0);
        QTRY_VERIFY(w.backend.sourceReady());
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
        QTRY_VERIFY(!w.backend.catalogSaving());
    }

    // Issue #254: the library's left panel holds what the folder and album lists above the grid did.
    void libraryPanelChoosesFoldersAlbumsAndCollections() {
        QTemporaryDir dir;
        LayoutWindow w(dir.path(), dir.filePath("ui-settings.json"));
        QVERIFY(QDir(dir.path()).mkpath("trip"));
        QImage image(30, 20, QImage::Format_RGB32);
        image.fill(Qt::darkRed);
        QVERIFY(image.save(dir.filePath("trip/away.png")));
        QVERIFY(w.open(dir.path(), 3));
        w.backend.importPhotos({QUrl::fromLocalFile(dir.filePath("trip/away.png"))});
        QTRY_COMPARE(w.backend.photoModel()->rowCount(), 4);
        QTRY_VERIFY(!w.backend.busy() && !w.backend.catalogSaving());
        w.backend.createAlbum("Portfolio");
        QTest::keyClick(w.window, Qt::Key_G);
        auto *grid = w.find("libraryGrid"), *folders = w.find("libraryFolders");
        auto *albums = w.find("libraryAlbums"), *collections = w.find("libraryCollections");
        QTRY_VERIFY(grid->isVisible() && folders->isVisible());
        QVERIFY(!w.find("libraryFolder") && !w.find("libraryAlbum"));
        QTRY_COMPARE(grid->property("count").toInt(), 4);
        QCOMPARE(folders->property("count").toInt(), 3);
        QCOMPARE(albums->property("count").toInt(), 1);
        QVERIFY(!w.find("renameLibraryFolder")->isEnabled());

        // A folder, by the keyboard: the arrows move in the list, and Return chooses.
        const QString trip = dir.filePath("trip");
        const int row = w.backend.libraryModel()->folders().indexOf(trip) + 1;
        QVERIFY(row > 0);
        folders->forceActiveFocus();
        for (int press = 0; press < row; ++press)
            QTest::keyClick(w.window, Qt::Key_Down);
        QCOMPARE(w.backend.libraryModel()->folder(), QString());
        QTest::keyClick(w.window, Qt::Key_Return);
        QCOMPARE(w.backend.libraryModel()->folder(), trip);
        QTRY_COMPARE(grid->property("count").toInt(), 1);
        QTRY_VERIFY(w.find("renameLibraryFolder")->isEnabled());

        // An album has its photos from every folder, and choosing a folder leaves it.
        QVERIFY(chooseEntry(albums, albums->property("entries").toList().first().toMap()["id"].toString()));
        QTRY_VERIFY(!w.backend.activeAlbum().isEmpty());
        QTRY_COMPARE(grid->property("count").toInt(), 0);
        QVERIFY(!w.find("renameLibraryFolder")->isEnabled());
        QVERIFY(chooseEntry(collections, QuickCollectionId));
        QTRY_COMPARE(w.backend.activeAlbum(), QuickCollectionId);
        QVERIFY(chooseEntry(folders, trip));
        QTRY_COMPARE(w.backend.activeAlbum(), QString());
        QTRY_COMPARE(grid->property("count").toInt(), 1);
        QVERIFY(chooseEntry(folders, QString()));
        QTRY_COMPARE(grid->property("count").toInt(), 4);
        // With the filters open in the smallest window, the photos keep a row and the filters scroll.
        w.window->resize(680, 540);
        QTRY_COMPARE(w.window->contentItem()->height(), 540.0);
        QVERIFY(w.click("libraryFilterToggle"));
        QTRY_VERIFY(w.shows("libraryIsoMin"));
        QTRY_VERIFY(grid->height() >= 112);
        QVERIFY(sceneRect(grid).bottom() <= 540);
        w.find("libraryCapturedTo")->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY(sceneRect(w.find("libraryControls")).adjusted(-1, -1, 1, 1).contains(sceneRect(w.find("libraryCapturedTo"))));
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
        QTRY_VERIFY(!w.backend.catalogSaving());
    }

    // Issue #254: a preset is applied from Develop's left panel, in one step.
    void developPanelAppliesPresets() {
        QTemporaryDir dir;
        ConfigHome config(dir.filePath("config"));
        LayoutWindow w(dir.path(), dir.filePath("ui-settings.json"));
        QVERIFY(w.open(dir.path(), 1));
        auto *list = w.find("developPresets");
        QVERIFY(list && !list->isVisible());
        w.backend.adjust(1, 30);
        w.backend.finishAdjustment();
        QCOMPARE(w.backend.saveEditPreset("Punchy", QStringList{"tone"}), QString("saved"));
        QTRY_VERIFY(list->isVisible());
        w.backend.undo();
        QCOMPARE(w.backend.values()[1].toInt(), 0);
        const auto steps = w.backend.historySteps().size();
        QVERIFY(chooseEntry(list, "Punchy"));
        QTRY_COMPARE(w.backend.values()[1].toInt(), 30);
        QCOMPARE(w.backend.historySteps().size(), steps);
        QVERIFY(w.click("showEditPresets"));
        QTRY_VERIFY(w.find("editPresetList"));
        QTRY_VERIFY(w.find("editPresetList")->isVisible());
        QTest::keyClick(w.window, Qt::Key_Escape);
        QTRY_VERIFY(!w.backend.catalogSaving());
    }

    // Issue #254: a small window's More menu has Recent catalogs, which opens one.
    void moreMenuOpensRecentCatalogs() {
        QTemporaryDir dir;
        ConfigHome config(dir.filePath("config"));
        LayoutWindow w(dir.path(), dir.filePath("ui-settings.json"));
        w.remembers = true;
        const QString first = dir.filePath("catalog.sqlite3"), second = dir.filePath("second.sqlite3");
        QVERIFY(w.open(dir.path(), 1, QSize(680, 540)));
        QTRY_VERIFY(!w.backend.busy() && w.backend.canSwitchCatalog());
        emit w.picker.newCatalogSelected(QUrl::fromLocalFile(second));
        QTRY_COMPARE(w.backend.catalogPath(), second);
        QTRY_VERIFY(!w.backend.busy() && w.backend.canSwitchCatalog());
        auto *more = w.find("moreActions");
        QTRY_VERIFY(more->isVisible());
        QVERIFY(w.click("moreActions"));
        auto *menu = more->findChild<QObject *>("moreMenu");
        auto *recent = more->findChild<QObject *>("moreRecentCatalogs");
        QVERIFY(menu && recent);
        QTRY_VERIFY(menu->property("opened").toBool());
        QTRY_VERIFY(recent->property("enabled").toBool());
        // Opened from its place in the menu, with the keyboard.
        int row = -1;
        for (int index = 0; index < menu->property("count").toInt(); ++index) {
            QQuickItem *at = nullptr;
            QMetaObject::invokeMethod(menu, "itemAt", Q_RETURN_ARG(QQuickItem *, at), Q_ARG(int, index));
            if (at && at->property("subMenu").value<QObject *>() == recent) {
                row = index;
                QCOMPARE(at->property("text").toString(), QString("Recent catalogs"));
                QVERIFY(at->isVisible());
            }
        }
        QVERIFY(row >= 0);
        menu->setProperty("currentIndex", row);
        QTest::keyClick(w.window, Qt::Key_Right);
        QTRY_VERIFY(recent->property("opened").toBool());
        QQuickItem *entry = nullptr;
        for (int index = 0; index < recent->property("count").toInt(); ++index) {
            QQuickItem *at = nullptr;
            QMetaObject::invokeMethod(recent, "itemAt", Q_RETURN_ARG(QQuickItem *, at), Q_ARG(int, index));
            if (at && at->property("text").toString() == first)
                entry = at;
        }
        QVERIFY(entry && entry->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(entry, "triggered"));
        QTRY_COMPARE(w.backend.catalogPath(), first);
        QTRY_VERIFY(!w.backend.busy() && !w.backend.catalogSaving());
    }

    // Issue #254: Tab reaches the module switcher, the panels' headers and sections, each slider's number
    // and the slider, and the filmstrip, in the order they are laid out, and each one shows its focus.
    void tabReachesTheLayoutInOrder() {
        QTemporaryDir dir;
        LayoutWindow w(dir.path(), dir.filePath("ui-settings.json"));
        QVERIFY(w.open(dir.path(), 2, QSize(1160, 760)));
        const auto walk = [&](const QString &from, Qt::KeyboardModifiers modifiers) {
            QStringList order;
            w.find(from)->forceActiveFocus(Qt::TabFocusReason);
            auto *start = w.window->activeFocusItem();
            for (int step = 0; step < 300; ++step) {
                auto *at = w.window->activeFocusItem();
                if (!at || (step > 0 && at == start))
                    break;
                // A list has the focus through its current row.
                auto *named = at;
                for (auto *up = at; up; up = up->parentItem())
                    if (up->inherits("QQuickItemView"))
                        named = up;
                if (!named->objectName().isEmpty())
                    order << named->objectName();
                // What Tab reaches in a panel is scrolled into its view.
                for (const char *panel : {"developLeftScroll", "developRightScroll"})
                    if (auto *scroll = w.find(panel); scroll->isAncestorOf(at)
                            && !sceneRect(scroll).adjusted(-1, -1, 1, 1).contains(sceneRect(at)))
                        order << "HIDDEN " + at->objectName();
                QTest::keyClick(w.window, Qt::Key_Tab, modifiers);
            }
            return order;
        };
        const auto inOrder = [](const QStringList &order, const QStringList &wanted) -> QString {
            qsizetype last = -1;
            for (const QString &name : wanted) {
                const auto at = order.indexOf(name);
                if (at <= last)
                    return name + (at < 0 ? " isn't reached" : " is out of order");
                last = at;
            }
            return {};
        };
        const QStringList develop{"libraryModule", "developModule", "importButton", "exportButton",
            "hideDevelopLeft", "presetsSection", "showEditPresets", "snapshotsSection", "versionsSection",
            "historySection", "developLeftGrip", "scopeMode", "hideDevelopRight", "cropTool", "masksTool",
            "retouchTool", "developSection", "adjustmentValue0", "adjustmentSlider0", "adjustmentValue1",
            "adjustmentSlider1", "colorSection", "effectsSection", "infoSection", "developRightGrip",
            "filmstripGrip", "filmstripToggle", "filmstrip"};
        const QStringList forward = walk("libraryModule", Qt::NoModifier);
        QVERIFY2(forward.filter("HIDDEN").isEmpty(), qPrintable(forward.filter("HIDDEN").join(", ")));
        QString wrong = inOrder(forward, develop);
        QVERIFY2(wrong.isEmpty(), qPrintable(wrong + ": " + forward.join(", ")));
        // Shift+Tab goes back the same way.
        QStringList backward = walk("filmstrip", Qt::ShiftModifier);
        std::reverse(backward.begin(), backward.end());
        wrong = inOrder(backward, develop);
        QVERIFY2(wrong.isEmpty(), qPrintable(wrong + ": " + backward.join(", ")));
        // The filmstrip is one stop, whatever the number of photos.
        QCOMPARE(forward.count("filmstrip"), 1);

        // Hiding a panel with the keyboard leaves the focus on the rail that shows it again.
        w.find("hideDevelopLeft")->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyClick(w.window, Qt::Key_Return);
        QTRY_VERIFY(w.shows("showDevelopLeft") && w.find("showDevelopLeft")->hasActiveFocus());
        QTest::keyClick(w.window, Qt::Key_Return);
        QTRY_VERIFY(w.shows("developPanel") && w.find("hideDevelopLeft")->hasActiveFocus());

        QTest::keyClick(w.window, Qt::Key_G);
        QTRY_VERIFY(w.library());
        const QStringList library = walk("libraryModule", Qt::NoModifier);
        wrong = inOrder(library, {"libraryModule", "developModule", "hideLibraryPanel", "foldersSection", "libraryFolders",
                                  "albumsSection", "createLibraryAlbum", "collectionsSection", "libraryCollections",
                                  "libraryPanelGrip", "librarySearch", "librarySort", "libraryGrid"});
        QVERIFY2(wrong.isEmpty(), qPrintable(wrong + ": " + library.join(", ")));
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
        QTRY_VERIFY(!w.backend.catalogSaving());
    }

    // Issue #255: a slider on both sides of 0 is filled from 0 and any other from its start, to the thumb.
    void slidersFillFromZeroOrTheirStart() {
        QTemporaryDir dir;
        LayoutWindow w(dir.path(), dir.filePath("ui-settings.json"));
        QVERIFY(w.open(dir.path(), 1));
        auto *panel = w.find("adjustmentPanel");
        int bipolar = 0, oneSided = 0;
        for (const char *section : {"develop", "effects"}) {
            showPanel(panel, section);
            QTRY_COMPARE(panel->property("showing").toString(), QString(section));
            QTRY_VERIFY(!QQuickTest::qIsPolishScheduled(w.window));
            for (int control = 0; control < w.backend.controlLabels().size(); ++control) {
                auto *slider = w.find(QString("adjustmentSlider%1").arg(control));
                if (!slider || !slider->isVisible() || (bipolar > 2 && oneSided > 2))
                    continue;
                const double from = slider->property("from").toDouble(), to = slider->property("to").toDouble();
                auto *track = partOf(slider, "background"), *thumb = partOf(slider, "handle");
                auto *fill = partOf(slider, "background", "sliderFill"), *origin = partOf(slider, "background", "sliderOrigin");
                QVERIFY(track && thumb && fill && origin);
                const auto thumbAt = [&] { return track->mapFromItem(thumb, QPointF(thumb->width() / 2, 0)).x(); };
                const bool both = from < 0 && to > 0;
                ++(both ? bipolar : oneSided);
                QCOMPARE(slider->property("bipolar").toBool(), both);
                QCOMPARE(origin->isVisible(), both);
                const double zero = both ? thumb->width() / 2 + (-from / (to - from)) * (track->width() - thumb->width()) : 0;
                for (const double value : {0.0, to, to / 2, from / 2, from}) {
                    if (value < from)
                        continue;
                    w.backend.adjust(control, value);
                    w.backend.finishAdjustment();
                    QTRY_COMPARE(slider->property("value").toDouble(), w.backend.values()[control].toDouble());
                    const double left = std::min(zero, thumbAt()), right = std::max(zero, thumbAt());
                    QVERIFY2(std::abs(fill->x() - left) < .01 && std::abs(fill->x() + fill->width() - right) < .01,
                             qPrintable(QString("%1 at %2: %3 to %4, not %5 to %6").arg(slider->objectName()).arg(value)
                                            .arg(fill->x()).arg(fill->x() + fill->width()).arg(left).arg(right)));
                }
                w.backend.adjust(control, 0);
                w.backend.finishAdjustment();
                if (both)
                    QTRY_VERIFY(fill->width() < .01);
            }
        }
        QVERIFY2(bipolar > 2 && oneSided > 2, qPrintable(QString("%1 and %2").arg(bipolar).arg(oneSided)));
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
        QTRY_VERIFY(!w.backend.catalogSaving());
    }

    // Issue #255: the keyboard's focus shows its ring, and a click on the same control leaves none behind.
    void focusRingFollowsTheKeyboard() {
        QTemporaryDir dir;
        LayoutWindow w(dir.path(), dir.filePath("ui-settings.json"));
        QVERIFY(w.open(dir.path(), 2, QSize(1160, 900)));
        const auto edge = [](QQuickItem *of) { return QQmlProperty(partOf(of, "background"), "border.width").read().toDouble(); };
        // Tab, as a person presses it, and every control it reaches shows a ring.
        w.find("libraryModule")->forceActiveFocus(Qt::MouseFocusReason);
        auto *start = w.window->activeFocusItem();
        QVERIFY(!w.ringed(start));
        int reached = 0;
        for (int step = 0; step < 300; ++step) {
            QTest::keyClick(w.window, Qt::Key_Tab);
            auto *at = w.window->activeFocusItem();
            if (!at || at == start)
                break;
            ++reached;
            // The text inside a field, a row of a list, and the curve's area leave the ring to what they are in.
            QStringList names;
            bool shown = false;
            for (auto *up = at; up && !shown && names.size() < 4; up = up->parentItem()) {
                names << up->objectName() + " " + up->metaObject()->className();
                shown = w.ringed(up) || QQmlProperty(up, "border.width").read().toDouble() >= 2;
            }
            QVERIFY2(shown, qPrintable(names.join(" in ")));
        }
        QVERIFY(reached > 30);

        for (const char *name : {"autoTone", "showClipping", "masksTool", "developSection", "adjustmentSlider1",
                                 "scopeMode", "developModule", "settingsButton"}) {
            auto *control = w.find(name);
            QVERIFY2(control && control->isVisible() && scrollIntoView(control), name);
            control->forceActiveFocus(Qt::MouseFocusReason);
            QTest::keyClick(w.window, Qt::Key_Tab, Qt::ShiftModifier);
            QTest::keyClick(w.window, Qt::Key_Tab);
            QVERIFY2(control->hasActiveFocus() && w.ringed(control), name);
            QTRY_VERIFY(!QQuickTest::qIsPolishScheduled(w.window));
            QTest::mouseClick(w.window, Qt::LeftButton, {}, sceneRect(control).center().toPoint());
            QVERIFY2(!w.ringed(control), name);
            QCoreApplication::processEvents();
            QVERIFY2(!w.ringed(control), name);
            // Back from the menu or list it opened, by the keyboard, the ring shows where the focus is.
            const bool opens = QByteArray(name) == "scopeMode" || QByteArray(name) == "settingsButton";
            QTest::mouseMove(w.window, QPoint(2, 2));
            if (opens) {
                QTest::keyClick(w.window, Qt::Key_Escape);
                QTRY_VERIFY(control->hasActiveFocus());
                QVERIFY2(w.ringed(control), name);
            } else if (QByteArray(name) == "developSection" || QByteArray(name) == "masksTool"
                       || QByteArray(name) == "showClipping") {
                QTest::mouseClick(w.window, Qt::LeftButton, {}, sceneRect(control).center().toPoint());
                QVERIFY2(!w.ringed(control), name);
            }
        }
        // A field clicked shows where typing goes by its edge's color; the ring is the keyboard's.
        auto *number = w.find("adjustmentValue1");
        QVERIFY(scrollIntoView(number));
        QTest::mouseClick(w.window, Qt::LeftButton, {}, sceneRect(number).center().toPoint());
        QVERIFY(number->hasActiveFocus());
        QCOMPARE(edge(number), 1.0);
        QTest::keyClick(w.window, Qt::Key_Return);
        QVERIFY(w.find("adjustmentSlider1")->hasActiveFocus() && w.ringed(w.find("adjustmentSlider1")));
        QTest::keyClick(w.window, Qt::Key_Tab, Qt::ShiftModifier);
        QCOMPARE(edge(number), 2.0);
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
        QTRY_VERIFY(!w.backend.catalogSaving());
    }

    // Issue #255: removing a keyword moves the focus to the next one, with the ring only when a key removed it.
    void removedKeywordsRingTheNextOnlyByKey() {
        QTemporaryDir dir;
        LayoutWindow w(dir.path(), dir.filePath("ui-settings.json"));
        QVERIFY(w.open(dir.path(), 1, QSize(1160, 900)));
        QCOMPARE(w.backend.addKeyword("Alder, Birch, Cedar, Dogwood, Elm", w.backend.photoKey()), QString());
        showPanel(w.find("adjustmentPanel"), "info");
        const auto chip = [&](const char *name) { return w.find(QString("keywordChip-") + name); };
        // Each key follows a click, so the ring it shows is its own and not left from the key before.
        struct Step { const char *clicked, *next; Qt::Key key; const char *after; };
        for (const Step &step : {Step{"Alder", "Birch", Qt::Key_Delete, "Cedar"},
                                 Step{"Cedar", "Dogwood", Qt::Key_Backspace, "Elm"}}) {
            const QString button = QString("removeKeyword-") + step.clicked;
            QTRY_VERIFY2(w.shows(button), step.clicked);
            // Scrolls to the button only once the panel is laid out: before that, it is not yet where it will be.
            QVERIFY2(w.click(button), step.clicked);
            QTRY_VERIFY2(!chip(step.clicked), step.clicked);
            QTRY_VERIFY2(chip(step.next) && chip(step.next)->hasActiveFocus(), step.next);
            QVERIFY2(!w.ringed(chip(step.next)), step.next);
            QTest::keyClick(w.window, step.key);
            QTRY_VERIFY2(!chip(step.next) && chip(step.after) && chip(step.after)->hasActiveFocus(), step.after);
            QVERIFY2(w.ringed(chip(step.after)), step.after);
        }
        QCOMPARE(w.backend.keywords(), QStringList({"Elm"}));
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
        QTRY_VERIFY(!w.backend.catalogSaving());
    }

    // Issue #255: in the filmstrip and the grid, the chosen tile with the keyboard on it doesn't look like
    // one that is only chosen, and a click leaves it only chosen.
    void focusedTilesDifferFromChosenOnes() {
        const HoverOn hover;
        QTemporaryDir dir;
        LayoutWindow w(dir.path(), dir.filePath("ui-settings.json"));
        QVERIFY(w.open(dir.path(), 3));
        const auto check = [&](const char *name) {
            auto *view = w.find(name);
            QTRY_VERIFY(view->isVisible() && !QQuickTest::qIsPolishScheduled(w.window));
            QQuickItem *tile = nullptr, *other = nullptr;
            const auto find = [&] {
                tile = other = nullptr;
                for (auto *child : view->property("contentItem").value<QQuickItem *>()->childItems())
                    if (auto *frame = partOf(child, "background"); frame && child->isVisible())
                        (frame->property("chosen").toBool() ? tile : other) = child;
                return tile && other;
            };
            QTRY_VERIFY(find());
            const auto grab = [&](QQuickItem *of) {
                const QImage shot = w.window->grabWindow();
                const double ratio = double(shot.width()) / w.window->width();
                const QRectF at = sceneRect(of);
                return shot.copy(QRectF(at.topLeft() * ratio, at.size() * ratio).toAlignedRect());
            };
            auto *ring = item(partOf(tile, "background"), "focusRing");
            QVERIFY(ring);
            // Elsewhere, as if by the mouse.
            w.find("libraryModule")->forceActiveFocus(Qt::MouseFocusReason);
            QTest::mouseMove(w.window, QPoint(2, 2));
            QTRY_VERIFY(!tile->property("hovered").toBool());
            QVERIFY(!ring->isVisible());
            const QImage chosen = grab(tile);
            QVERIFY(chosen != grab(other));
            view->forceActiveFocus(Qt::TabFocusReason);
            QVERIFY(ring->isVisible() && !item(partOf(other, "background"), "focusRing")->isVisible());
            QVERIFY(QQmlProperty(ring, "border.width").read().toInt() >= 2);
            QTRY_VERIFY(grab(tile) != chosen);
            // The mouse on the open photo's own tile: chosen, focused, and no ring.
            if (QByteArray(name) == "filmstrip") {
                QTest::mouseClick(w.window, Qt::LeftButton, {}, sceneRect(tile).center().toPoint());
                QVERIFY(view->hasActiveFocus() && !ring->isVisible());
                QTest::mouseMove(w.window, QPoint(2, 2));
                QTRY_COMPARE(grab(tile), chosen);
            }
        };
        check("filmstrip");
        if (QTest::currentTestFailed())
            return;
        QTest::keyClick(w.window, Qt::Key_G);
        QTRY_VERIFY(w.library());
        check("libraryGrid");
        if (QTest::currentTestFailed())
            return;
        // The grid is one stop: Tab leaves it instead of going through its tiles.
        auto *grid = w.find("libraryGrid");
        QTest::keyClick(w.window, Qt::Key_Tab);
        QVERIFY(!grid->hasActiveFocus());
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
        QTRY_VERIFY(!w.backend.catalogSaving());
    }

    // Issue #255: Reduce motion in the settings menu, and in More, turns every duration to 0 at once and is
    // kept; PHOTOLAB_REDUCE_MOTION does too, whatever the setting.
    void reduceMotionTurnsEveryDurationOff() {
        QTemporaryDir dir;
        const QString path = dir.filePath("ui-settings.json");
        // A Behavior that is off from the start has made no animation at all.
        const auto still = [](const Durations &now) {
            const QSet<int> none{0};
            return none.contains(now.feedback) && none.contains(now.reveal) && none.contains(now.turn);
        };
        {
            const MotionOn motion;
            LayoutWindow w(dir.path(), path);
            // As main.cpp does.
            connect(&w.theme, &Theme::motionChanged, &w.theme, [&] { w.settings.setReduceMotion(w.theme.reduceMotion()); });
            QVERIFY(w.open(dir.path(), 1, QSize(1500, 900)));
            const auto moving = durationsIn(w.window);
            QVERIFY(!moving.feedback.isEmpty() && !moving.reveal.isEmpty() && !moving.turn.isEmpty());
            for (const int duration : moving.feedback)
                QVERIFY2(duration > 0 && duration <= 100, qPrintable(QString::number(duration)));
            for (const int duration : moving.reveal)
                QVERIFY2(duration >= 120 && duration <= 200, qPrintable(QString::number(duration)));
            const auto toggle = [&](const char *button, const char *menuName, const char *entryName, bool on) {
                QVERIFY(w.click(button));
                auto *menu = w.find(button)->findChild<QObject *>(menuName);
                QTRY_VERIFY(menu && menu->property("opened").toBool());
                auto *entry = menu->findChild<QQuickItem *>(entryName);
                QVERIFY(entry && entry->isEnabled());
                QCOMPARE(entry->property("checked").toBool(), !on);
                QTest::mouseClick(w.window, Qt::LeftButton, {}, sceneRect(entry).center().toPoint());
                QTRY_COMPARE(w.theme.reduceMotion(), on);
                QCOMPARE(entry->property("checked").toBool(), on);
                QCOMPARE(still(durationsIn(w.window)), on);
                QCOMPARE(UiSettings(path).reduceMotion(), on);
                QTRY_VERIFY(!menu->property("visible").toBool());
            };
            toggle("settingsButton", "settingsMenu", "reduceMotion", true);
            if (QTest::currentTestFailed())
                return;
            toggle("settingsButton", "settingsMenu", "reduceMotion", false);
            if (QTest::currentTestFailed())
                return;
            w.window->resize(680, 700);
            QTRY_VERIFY(w.shows("moreActions"));
            toggle("moreActions", "moreMenu", "moreReduceMotion", true);
            if (QTest::currentTestFailed())
                return;
            emit w.theme.reduceMotionNotSaved();
            QVERIFY(w.window->property("pasteMessage").toString().contains("Reduce motion"));
            QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
            QTRY_VERIFY(!w.backend.catalogSaving());
        }
        QVERIFY(UiSettings(path).reduceMotion());
        // By the environment: still, and the menu says so rather than offering a choice without effect.
        QCOMPARE(qgetenv("PHOTOLAB_REDUCE_MOTION"), QByteArray("1"));
        QTemporaryDir fresh;
        LayoutWindow w(fresh.path(), fresh.filePath("ui-settings.json"));
        QVERIFY(w.open(fresh.path(), 1, QSize(1500, 900)));
        QVERIFY(!w.theme.reduceMotion() && still(durationsIn(w.window)));
        QCOMPARE(w.theme.motion().feedback, 0);
        QCOMPARE(w.theme.motion().reveal, 0);
        QCOMPARE(w.theme.motion().busy, 0);
        auto *entry = w.find("settingsButton")->findChild<QQuickItem *>("reduceMotion");
        QVERIFY(entry && !entry->isEnabled() && entry->property("checked").toBool());
        QTRY_VERIFY(!w.backend.catalogSaving());
    }

    // Issue #255: with motion on, a slider, its number, and the edit follow the pointer at once, and a panel
    // or section takes its place at once and only fades in.
    void motionLeavesThePhotoAndSlidersAlone() {
        const MotionOn motion;
        QTemporaryDir dir;
        LayoutWindow w(dir.path(), dir.filePath("ui-settings.json"));
        QVERIFY(w.open(dir.path(), 2, QSize(1160, 900)));
        QVERIFY(w.theme.motion().reveal > 0);
        auto *slider = w.find("adjustmentSlider1");
        QVERIFY(scrollIntoView(slider));
        QTRY_VERIFY(!QQuickTest::qIsPolishScheduled(w.window));
        auto *track = partOf(slider, "background"), *thumb = partOf(slider, "handle");
        auto *fill = partOf(slider, "background", "sliderFill");
        const QRectF at = sceneRect(slider);
        const auto point = [&](double share) { return QPoint(int(at.left() + share * at.width()), int(at.center().y())); };
        QSignalSpy changed(&w.backend, &Backend::changed);
        QTest::mousePress(w.window, Qt::LeftButton, {}, point(.5));
        for (const double share : {.6, .8, .9, .3}) {
            const auto before = changed.count();
            QTest::mouseMove(w.window, point(share));
            // No event loop runs between the move and these.
            const double value = slider->property("value").toDouble();
            QVERIFY(std::abs(value - (share * 200 - 100)) < 12);
            QCOMPARE(w.backend.values()[1].toDouble(), value);
            QVERIFY(changed.count() > before);
            const double middle = track->mapFromItem(thumb, QPointF(thumb->width() / 2, 0)).x();
            // The thumb is under the pointer, between whole values, which the value is rounded to.
            const double step = (track->width() - thumb->width()) / 200;
            const double expected = thumb->width() / 2 + (value + 100) * step;
            QVERIFY(std::abs(middle - expected) <= step);
            QVERIFY(std::abs((value > 0 ? fill->x() + fill->width() : fill->x()) - middle) < .01);
            QCOMPARE(w.find("adjustmentValue1")->property("text").toString(), QString::number(value));
        }
        QTest::mouseRelease(w.window, Qt::LeftButton, {}, point(.3));

        // The photo is laid out once as a panel shows, not on the way.
        auto *photo = w.find("photoView");
        QTest::keyClick(w.window, Qt::Key_F7);
        QTRY_VERIFY(!w.shows("developPanel"));
        QTRY_VERIFY(!QQuickTest::qIsPolishScheduled(w.window));
        const double wide = photo->width();
        QTest::keyClick(w.window, Qt::Key_F7);
        QVERIFY(w.shows("developPanel"));
        QVERIFY(w.find("developPanel")->parentItem()->opacity() < 1);
        QTRY_VERIFY(photo->width() < wide);
        const double narrow = photo->width();
        QSignalSpy resized(photo, &QQuickItem::widthChanged);
        QTRY_COMPARE(w.find("developPanel")->parentItem()->opacity(), 1.0);
        QCOMPARE(photo->width(), narrow);
        QCOMPARE(resized.count(), 0);
        for (auto *up = photo; up; up = up->parentItem())
            QCOMPARE(up->opacity(), 1.0);

        // A section's rows are there, and take the mouse, from the start.
        setSection(photo, "color", true);
        auto *rows = w.find("colorSectionRows");
        QVERIFY(rows && rows->isVisible() && rows->isEnabled() && rows->opacity() < 1);
        QTRY_COMPARE(rows->opacity(), 1.0);
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
        QTRY_VERIFY(!w.backend.catalogSaving());
    }

    // Issue #255: a button without words says what it does, to a screen reader and in a tooltip, which keeps
    // no key from the window.
    void iconButtonsHaveNamesAndTooltips() {
        const HoverOn hover;
        QTemporaryDir dir;
        LayoutWindow w(dir.path(), dir.filePath("ui-settings.json"));
        QVERIFY(w.open(dir.path(), 2, QSize(1500, 900)));
        QCOMPARE(w.backend.addKeyword("Harbor", w.backend.photoKey()), QString());
        w.layout.setDevelopLeftOpen(false);
        showPanel(w.find("adjustmentPanel"), "info");
        QTRY_VERIFY(w.find("removeKeyword-Harbor"));
        const auto evaluated = [](QQuickItem *in, const char *what) {
            return QQmlExpression(qmlContext(in), in, what).evaluate();
        };
        QStringList named;
        const std::function<QString(QQuickItem *)> silent = [&](QQuickItem *in) -> QString {
            for (auto *child : in->childItems()) {
                // Without words but with an icon, whatever it is made from.
                if (child->inherits("QQuickAbstractButton") && child->property("text").toString().isEmpty()
                    && !child->property("photoKey").isValid()) {
                    const QString name = evaluated(child, "Accessible.name").toString();
                    QString tip;
                    for (auto *part : child->childItems())
                        if (part->property("done").isValid())
                            tip = evaluated(part, "ToolTip.text").toString();
                    if (name.isEmpty() || tip != name)
                        return child->objectName() + " says \"" + name + "\" and \"" + tip + "\"";
                    named << name;
                }
                if (const QString found = silent(child); !found.isEmpty())
                    return found;
            }
            return {};
        };
        const QString found = silent(w.window->contentItem());
        QVERIFY2(found.isEmpty(), qPrintable(found));
        for (const char *name : {"Settings", "Hide the right panel", "Show the left panel", "Hide the filmstrip",
                                 "Remove keyword Harbor"})
            QVERIFY2(named.contains(name), qPrintable(QString(name) + " is not in " + named.join(", ")));

        // Resting on one shows it, and the window's keys still work, Escape among them.
        const auto tipShown = [&](QQuickItem *button) {
            for (auto *part : button->childItems())
                if (part->property("done").isValid())
                    return evaluated(part, "ToolTip.toolTip.visible").toBool()
                        && evaluated(part, "ToolTip.toolTip.text").toString() == evaluated(button, "Accessible.name").toString();
            return false;
        };
        auto *hide = w.find("hideDevelopRight");
        QVERIFY(w.hover(hide));
        QTRY_VERIFY(tipShown(hide));
        QTest::keyClick(w.window, Qt::Key_F6);
        QTRY_VERIFY(!w.layout.filmstripOpen());
        QVERIFY(tipShown(hide));
        QTest::keyClick(w.window, Qt::Key_C);
        QTRY_VERIFY(w.window->property("cropping").toBool());
        QTest::keyClick(w.window, Qt::Key_Escape);
        QTRY_VERIFY(!w.window->property("cropping").toBool());
        auto *settings = w.find("settingsButton");
        QVERIFY(w.hover(settings));
        QTRY_VERIFY(tipShown(settings));
        // With the tooltip up, one Escape goes back to the library.
        QTest::keyClick(w.window, Qt::Key_G);
        QTRY_VERIFY(w.library());
        QTRY_VERIFY(w.find("libraryGrid")->hasActiveFocus());
        QTest::keyClick(w.window, Qt::Key_Return);
        QTRY_VERIFY(!w.library());
        QTest::mouseMove(w.window, QPoint(2, 2));
        QTRY_VERIFY(!tipShown(settings));
        QVERIFY(w.hover(settings));
        QTRY_VERIFY(tipShown(settings));
        QTest::keyClick(w.window, Qt::Key_Escape);
        QTRY_VERIFY(w.library());
        // Pressing it puts the tooltip away.
        QVERIFY(w.hover(settings));
        QTest::mouseClick(w.window, Qt::LeftButton, {}, sceneRect(settings).center().toPoint());
        QTRY_VERIFY(!tipShown(settings));
        QTest::qWait(800);
        QVERIFY(!tipShown(settings));
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
        QTRY_VERIFY(!w.backend.catalogSaving());
    }

    // Issue #255: each kind of control, under a real pointer and keyboard, looks different at rest, hovered,
    // focused, pressed, and disabled. With PHOTOLAB_STATES_DIR set, it saves a sheet of them there.
    void controlStatesLookDifferent_data() {
        QTest::addColumn<QSize>("size");
        QTest::newRow("desktop") << QSize(1160, 760);
        QTest::newRow("small") << QSize(700, 560);
    }

    void controlStatesLookDifferent() {
        const HoverOn hover;
        QFETCH(QSize, size);
        QTemporaryDir dir;
        LayoutWindow w(dir.path(), dir.filePath("ui-settings.json"));
        QVERIFY(w.open(dir.path(), 4, size));
        const QStringList states{"rest", "hover", "focus", "pressed", "disabled"};
        struct Row {
            QString name;
            QHash<QString, QImage> shots;
        };
        QList<Row> sheet;
        double ratio = 1;
        const auto away = QPoint(1, 1);
        // The control under each state; focus is where the keyboard goes for it, or none for one it can't
        // reach on its own.
        const auto capture = [&](const QString &name, QQuickItem *control, QQuickItem *focus) {
            QVERIFY2(control && control->isVisible(), qPrintable(name));
            QTRY_VERIFY(!QQuickTest::qIsPolishScheduled(w.window));
            scrollIntoView(control);
            QTRY_VERIFY(!QQuickTest::qIsPolishScheduled(w.window));
            QObject *menu = control->property("menu").value<QObject *>();
            const auto rest = [&] {
                QTest::mouseMove(w.window, away);
                if (menu)
                    menu->setProperty("currentIndex", -1);
                else
                    w.find(name.startsWith("module") ? "exportButton" : "libraryModule")->forceActiveFocus(Qt::MouseFocusReason);
            };
            const auto shot = [&] {
                const QImage whole = w.window->grabWindow();
                ratio = double(whole.width()) / w.window->width();
                const QRectF at = sceneRect(control).adjusted(-5, -5, 5, 5) & QRectF(QPointF(), QSizeF(w.window->size()));
                return whole.copy(QRectF(at.topLeft() * ratio, at.size() * ratio).toAlignedRect());
            };
            const auto thumb = partOf(control, "handle");
            const auto middle = [&] { return sceneRect(thumb ? thumb : control).center().toPoint(); };
            Row row{name, {}};
            rest();
            QTRY_VERIFY(!control->property("hovered").toBool());
            row.shots["rest"] = shot();
            QTest::mouseMove(w.window, middle());
            QTRY_VERIFY2(control->property("hovered").toBool(), qPrintable(name));
            row.shots["hover"] = shot();
            rest();
            QTRY_VERIFY(!control->property("hovered").toBool());
            if (menu) {
                QTest::keyClick(w.window, Qt::Key_Down);
                for (int step = 0; step < 20 && !control->property("highlighted").toBool(); ++step)
                    QTest::keyClick(w.window, Qt::Key_Down);
                row.shots["focus"] = shot();
            } else if (focus) {
                focus->forceActiveFocus(Qt::TabFocusReason);
                row.shots["focus"] = shot();
            }
            rest();
            // A field that scrolls takes the focus as the button is let go: it is pressed while it is edited.
            const bool field = control->inherits("QQuickTextInput");
            QTest::mousePress(w.window, Qt::LeftButton, {}, middle());
            if (field)
                QTest::mouseRelease(w.window, Qt::LeftButton, {}, middle());
            row.shots["pressed"] = shot();
            // Let go elsewhere, so nothing is chosen.
            if (!field) {
                if (!thumb)
                    QTest::mouseMove(w.window, away);
                QTest::mouseRelease(w.window, Qt::LeftButton, {}, thumb ? middle() : away);
            }
            if (!menu) {
                rest();
                control->setEnabled(false);
                row.shots["disabled"] = shot();
                control->setEnabled(true);
            }
            for (int i = 0; i < states.size(); ++i)
                for (int j = 0; j < i; ++j)
                    if (row.shots.contains(states[i]) && row.shots.contains(states[j]))
                        QVERIFY2(row.shots[states[i]] != row.shots[states[j]],
                                 qPrintable(name + ": " + states[i] + " looks like " + states[j]));
            sheet << row;
        };
        const auto itself = [&](const QString &name, const char *objectName) {
            auto *control = w.find(objectName);
            capture(name, control, control);
        };
        const auto tiles = [&](const QString &name, const char *viewName) {
            auto *view = w.find(viewName);
            QQuickItem *chosen = nullptr, *other = nullptr;
            for (auto *child : view->property("contentItem").value<QQuickItem *>()->childItems())
                if (auto *frame = partOf(child, "background"); frame && child->isVisible()
                        && sceneRect(view).contains(sceneRect(child)))
                    (frame->property("chosen").toBool() ? chosen : other) = child;
            QTRY_VERIFY(chosen && other);
            capture(name, other, nullptr);
            if (!QTest::currentTestFailed())
                capture(name + ", chosen", chosen, view);
        };
        const auto failed = [] { return QTest::currentTestFailed(); };

        w.backend.adjust(1, 40);
        w.backend.finishAdjustment();
        showPanel(w.find("adjustmentPanel"), "develop");
        const QList<std::pair<QString, const char *>> develop{
            {"button", "autoTone"}, {"button, main", "exportButton"}, {"tool button", "hideDevelopRight"},
            {"tool strip", "retouchTool"}, {"module", "libraryModule"}, {"module, open", "developModule"},
            {"section header", "developSection"}, {"slider, from zero", "adjustmentSlider1"},
            {"number field", "adjustmentValue1"}, {"combo box", "scopeMode"}};
        for (const auto &[name, objectName] : develop) {
            itself(name, objectName);
            if (failed())
                return;
        }
        // A slider with nothing below 0, and a check box off and on.
        showPanel(w.find("adjustmentPanel"), "effects");
        QTRY_VERIFY(!QQuickTest::qIsPolishScheduled(w.window));
        QString oneSided;
        for (int control = 0; control < w.backend.controlLabels().size() && oneSided.isEmpty(); ++control)
            if (auto *slider = w.find(QString("adjustmentSlider%1").arg(control));
                    slider && slider->isVisible() && slider->property("from").toDouble() == 0) {
                oneSided = slider->objectName();
                w.backend.adjust(control, slider->property("to").toDouble() / 2);
                w.backend.finishAdjustment();
            }
        QVERIFY(!oneSided.isEmpty());
        itself("slider, from its start", oneSided.toLatin1().constData());
        if (failed())
            return;
        showPanel(w.find("adjustmentPanel"), "color");
        itself("check box", "monochrome");
        if (failed())
            return;
        w.backend.adjust(w.backend.property("monochromeControl").toInt(), 1);
        w.backend.finishAdjustment();
        itself("check box, checked", "monochrome");
        if (failed())
            return;
        tiles("filmstrip tile", "filmstrip");
        if (failed())
            return;
        {
            const bool whole = w.shows("settingsButton");
            auto *button = w.find(whole ? "settingsButton" : "moreActions");
            auto *menu = button->findChild<QObject *>(whole ? "settingsMenu" : "moreMenu");
            QVERIFY(QMetaObject::invokeMethod(menu, "open"));
            QTRY_VERIFY(menu->property("opened").toBool());
            auto *entry = menu->findChild<QQuickItem *>(whole ? "followOmarchyTheme" : "moreFollowOmarchyTheme");
            capture("menu item", entry, entry);
            if (failed())
                return;
            // The menu closed as the press was let go outside it.
            QVERIFY(QMetaObject::invokeMethod(menu, "open"));
            QTRY_VERIFY(menu->property("opened").toBool());
            menu->setProperty("currentIndex", -1);
            // Reduce motion, which the environment has set, stands for a disabled entry.
            auto *off = menu->findChild<QQuickItem *>(whole ? "reduceMotion" : "moreReduceMotion");
            const QImage window = w.window->grabWindow();
            const QRectF at = sceneRect(off).adjusted(-5, -5, 5, 5);
            sheet.last().shots["disabled"] = window.copy(QRectF(at.topLeft() * ratio, at.size() * ratio).toAlignedRect());
            QVERIFY(QMetaObject::invokeMethod(menu, "close"));
            QTRY_VERIFY(!menu->property("visible").toBool());
        }
        QTest::keyClick(w.window, Qt::Key_G);
        QTRY_VERIFY(w.library());
        QTRY_VERIFY(!QQuickTest::qIsPolishScheduled(w.window));
        tiles("grid tile", "libraryGrid");
        if (failed())
            return;
        itself("text field", "librarySearch");
        if (failed())
            return;
        {
            auto *dialog = w.window->findChild<QObject *>("newAlbumDialog");
            QVERIFY(dialog && QMetaObject::invokeMethod(dialog, "open"));
            QTRY_VERIFY(dialog->property("opened").toBool());
            auto *footer = dialog->property("footer").value<QQuickItem *>();
            QQuickItem *cancel = nullptr;
            const std::function<void(QQuickItem *)> look = [&](QQuickItem *in) {
                for (auto *child : in->childItems()) {
                    if (child->inherits("QQuickAbstractButton") && child->property("text").toString().contains("Cancel"))
                        cancel = child;
                    look(child);
                }
            };
            look(footer);
            capture("dialog button", cancel, cancel);
            if (failed())
                return;
            QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
            QTRY_VERIFY(!dialog->property("visible").toBool());
        }
        QTest::keyClick(w.window, Qt::Key_D);
        QTRY_VERIFY(!w.library() && w.backend.sourceReady());
        QTest::keyClick(w.window, Qt::Key_C);
        QTRY_VERIFY(cropLaidOut(w.window->contentItem()));
        QVERIFY(QMetaObject::invokeMethod(w.find("photoView"), "chooseAspect", Q_ARG(QVariant, 7)));
        QTRY_VERIFY(w.shows("cropCustomWidth"));
        itself("spin box", "cropCustomWidth");
        if (failed())
            return;
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));

        const QString folder = qEnvironmentVariable("PHOTOLAB_STATES_DIR");
        if (!folder.isEmpty()) {
            // Two columns of controls, each a line of its states.
            int cell = 0;
            for (const auto &row : sheet)
                for (const auto &shot : row.shots)
                    cell = std::max(cell, shot.width());
            const int gap = int(8 * ratio), label = int(160 * ratio), head = int(28 * ratio);
            int height = head;
            for (const auto &row : sheet)
                height += row.shots["rest"].height() + gap;
            QImage image(label + int(states.size()) * (cell + gap) + gap, height, QImage::Format_RGB32);
            const auto &surface = w.theme.tokens().surface;
            image.fill(surface.window);
            QPainter painter(&image);
            QFont font = painter.font();
            font.setPixelSize(int(13 * ratio));
            painter.setFont(font);
            painter.setPen(w.theme.tokens().text.primary);
            for (int i = 0; i < states.size(); ++i)
                painter.drawText(QRect(label + i * (cell + gap), 0, cell, head), Qt::AlignVCenter, states[i]);
            int y = head;
            for (const auto &row : sheet) {
                const int tall = row.shots["rest"].height();
                painter.drawText(QRect(gap, y, label - gap, tall), Qt::AlignVCenter | Qt::TextWordWrap, row.name);
                for (int i = 0; i < states.size(); ++i) {
                    const QRect at(label + i * (cell + gap), y, cell, tall);
                    if (row.shots.contains(states[i]))
                        painter.drawImage(at.topLeft(), row.shots[states[i]]);
                    else
                        painter.drawText(at, Qt::AlignVCenter, "not on its own");
                }
                y += tall + gap;
            }
            painter.end();
            const QString path = QString("%1/control-states-%2x%3-%4.png").arg(folder).arg(size.width()).arg(size.height())
                                     .arg(qRound(ratio * 100));
            QVERIFY2(image.save(path), qPrintable(path));
        }
        QTRY_VERIFY(!w.backend.catalogSaving());
    }
};

QTEST_MAIN(UiTests)
#include "ui_tests.moc"
