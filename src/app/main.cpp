// Photo Lab — desktop photo development.

#include <QDir>
#include <QGuiApplication>
#include <QLocale>
#include <QIcon>
#include <QKeySequence>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrl>
#include <optional>

#include "cli.h"
#include "editor/backend.h"
#include "platform/portalfilepicker.h"
#include "platform/theme.h"
#include "platform/uisettings.h"
#include "platform/workspacelayout.h"
#include "ui/photoprovider.h"

namespace {
// A setting of the screenshot run: PHOTOLAB_LOOK_<name>, or OMARCHY_LOOK_<name>, which
// `omarchy agent look app` sets, when that one is unset or empty.
QString lookSetting(const char *name) {
    const QString own = qEnvironmentVariable(QByteArray("PHOTOLAB_LOOK_").append(name).constData());
    return !own.isEmpty() ? own : qEnvironmentVariable(QByteArray("OMARCHY_LOOK_").append(name).constData());
}
} // namespace

int main(int argc, char *argv[]) {
    QStringList args;
    for (int i = 1; i < argc; ++i)
        args.append(QString::fromLocal8Bit(argv[i]));
    if (isCommandLine(args)) {
        // Export may draw a watermark, from a flag or a preset, and drawing text needs the fonts of a
        // QGuiApplication; the offscreen platform gives them without a display. Other commands need
        // no more than the core.
        // Qt is given only the program name, so it never takes one of the command's arguments (such as
        // -reverse or -session) as its own.
        if (commandName(args) == QLatin1String("export")) {
            qputenv("QT_QPA_PLATFORM", "offscreen");
            int guiArgc = 1;
            QGuiApplication app(guiArgc, argv);
            return runCommand(args);
        }
        QCoreApplication app(argc, argv);
        return runCommand(app.arguments().mid(1));
    }
    QGuiApplication app(argc, argv);
    app.setApplicationName("photolab");
    app.setApplicationVersion("0.1.0");

    // Matches the window to photolab.desktop, so the compositor (Wayland app_id)
    // and the launcher pick up the installed icon. The compiled-in copy covers
    // a run from build/, and needs qt6-svg's icon engine.
    app.setDesktopFileName("photolab");
    app.setWindowIcon(QIcon::fromTheme("photolab", QIcon(":/photolab.svg")));

    // The plainest style: the app's own controls draw themselves from the design tokens.
    QQuickStyle::setStyle("Basic");

    // English only: dates and numbers are formatted in US English whatever the system's locale.
    QLocale::setDefault(QLocale(QLocale::English, QLocale::UnitedStates));

    const QString shot = lookSetting("SCREENSHOT");
    std::optional<QTemporaryDir> screenshotCatalog;
    if (!shot.isEmpty()) {
        screenshotCatalog.emplace();
        if (!screenshotCatalog->isValid())
            return 1;
    }
    const auto dataDir = screenshotCatalog ? screenshotCatalog->path()
        : QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);

    UiSettings settings;
    Theme theme;
    theme.setFollowOmarchyTheme(settings.followOmarchyTheme());
    QObject::connect(&theme, &Theme::followOmarchyThemeChanged, &theme, [&theme, &settings] {
        if (!settings.setFollowOmarchyTheme(theme.followOmarchyTheme()))
            emit theme.followOmarchyThemeNotSaved();
    });
    theme.setReduceMotion(settings.reduceMotion());
    QObject::connect(&theme, &Theme::motionChanged, &theme, [&theme, &settings] {
        if (!settings.setReduceMotion(theme.reduceMotion()))
            emit theme.reduceMotionNotSaved();
    });
    // A screenshot shows the default layout, and what its keys change isn't kept.
    WorkspaceLayout workspace(nullptr, shot.isEmpty() ? &settings : nullptr);
    Backend backend;
    PortalFilePicker picker;
    backend.setPicker(&picker);

    QQmlApplicationEngine engine;
    engine.addImageProvider("photos", new PhotoProvider(backend));
    engine.rootContext()->setContextProperty("theme", &theme);
    engine.rootContext()->setContextProperty("workspace", &workspace);
    engine.rootContext()->setContextProperty("backend", &backend);
    engine.load(QUrl("qrc:/Main.qml"));
    if (engine.rootObjects().isEmpty())
        return 1;
    QList<QUrl> photos;
    for (const auto &arg : app.arguments().mid(app.arguments().value(1) == "open" ? 2 : 1))
        photos.append(QUrl::fromLocalFile(arg));
    // The catalog open last (issue #243), remembered under ~/.config/photolab, or the default one; a
    // screenshot uses its own temporary catalog and remembers nothing.
    if (screenshotCatalog)
        backend.openCatalog(QDir(dataDir).filePath("catalog.sqlite3"), photos);
    else
        backend.openStartupCatalog(QDir(dataDir).filePath("catalog.sqlite3"), photos);

    // A run with PHOTOLAB_LOOK_SCREENSHOT set, usually offscreen, shows the
    // window without a display: size it to PHOTOLAB_LOOK_SIZE when given,
    // press the keys in PHOTOLAB_LOOK_KEYS through the window's Shortcuts,
    // save it once it has settled, and quit. OMARCHY_LOOK_* work the same.
    if (!shot.isEmpty()) {
        const QStringList size = lookSetting("SIZE").split('x');
        if (auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst()); window && size.size() == 2)
            window->resize(size[0].toInt(), size[1].toInt());
        const QStringList keys = lookSetting("KEYS").split(' ', Qt::SkipEmptyParts);
        for (int i = 0; i < keys.size(); ++i) {
            QTimer::singleShot(800 + i * 300, &app, [&engine, key = QKeySequence(keys[i])] {
                for (QObject *shortcut : engine.rootObjects().constFirst()->findChildren<QObject *>()) {
                    if (qstrcmp(shortcut->metaObject()->className(), "QQuickShortcut") == 0
                        && shortcut->property("enabled").toBool()
                        && QKeySequence(shortcut->property("sequence").toString()) == key) {
                        QMetaObject::invokeMethod(shortcut, "activated");
                        break;
                    }
                }
            });
        }
        const QString delaySetting = lookSetting("DELAY_MS");
        const int delay = delaySetting.isEmpty() ? 1500 : delaySetting.toInt();
        QTimer::singleShot(800 + keys.size() * 300 + delay, &app, [&engine, shot] {
            if (auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst()))
                window->grabWindow().save(shot);
            QCoreApplication::exit(0);
        });
    }

    return app.exec();
}
