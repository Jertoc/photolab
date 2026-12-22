// Theme watching follows Omacut (MIT, David Heinemeier Hansson).
#include "theme.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QRegularExpression>
#include <QStandardPaths>
#include <algorithm>

namespace {

constexpr int firstReconnect = 1000;

// Set to anything but 0, as PHOTOLAB_REDUCE_MOTION=1.
bool motionOffInEnvironment() {
    const QByteArray value = qgetenv("PHOTOLAB_REDUCE_MOTION").trimmed();
    return !value.isEmpty() && value != "0";
}

// The keys that move the focus or act on what has it. Letters don't count: they are shortcuts, which
// shouldn't put a ring on the control clicked last.
bool usesFocus(int key) {
    switch (key) {
    case Qt::Key_Tab: case Qt::Key_Backtab: case Qt::Key_Left: case Qt::Key_Right: case Qt::Key_Up:
    case Qt::Key_Down: case Qt::Key_Home: case Qt::Key_End: case Qt::Key_PageUp: case Qt::Key_PageDown:
    case Qt::Key_Return: case Qt::Key_Enter: case Qt::Key_Escape:
    // Hide or show the panel the focus may be in.
    case Qt::Key_F6: case Qt::Key_F7: case Qt::Key_F8:
        return true;
    default:
        return false;
    }
}

// Older and hand-made themes name some colors differently. Each key takes the
// first of its other names the theme has, in the order omarchy-theme-color
// (Omarchy's full resolver) tries them.
const QList<QStringList> &aliases() {
    static const QList<QStringList> aliases{
        {"background", "bg", "color0"}, {"foreground", "fg", "color7"}, {"red", "color1"},
        {"green", "color2"}, {"yellow", "color3"}, {"blue", "color4"}, {"magenta", "color5", "purple"},
        {"cyan", "color6"}, {"muted", "color8", "dark_foreground"},
        {"selection", "selection_background", "color8", "background"}, {"orange", "yellow"},
    };
    return aliases;
}

} // namespace

Theme::Theme(const QString &directory, QObject *parent, const QString &hyprctl, const QString &hyprlandEvents)
    : QObject(parent), m_motionOff(motionOffInEnvironment()), m_givenDirectory(directory), m_givenHyprctl(hyprctl), m_givenEvents(hyprlandEvents) {
    qApp->installEventFilter(this);
    // Only connected here: startFollowing sets them going.
    m_debounce.setSingleShot(true);
    m_debounce.setInterval(80);
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, [this] { if (m_follow) m_debounce.start(); });
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, [this] { if (m_follow) m_debounce.start(); });
    connect(&m_debounce, &QTimer::timeout, this, &Theme::reload);

    m_roundingTimeout.setSingleShot(true);
    m_roundingTimeout.setInterval(500);
    connect(&m_roundingTimeout, &QTimer::timeout, &m_roundingProcess, &QProcess::kill);
    connect(&m_roundingProcess, &QProcess::errorOccurred, this, [this] { m_roundingTimeout.stop(); });
    connect(&m_roundingProcess, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
        m_roundingTimeout.stop();
        const auto value = QJsonDocument::fromJson(m_roundingProcess.readAllStandardOutput()).object().value("int");
        // An answer that comes after following ended is dropped.
        if (!m_follow)
            return;
        if (code == 0 && status == QProcess::NormalExit && value.isDouble() && value.toInt(-1) >= 0
            && value.toInt() != m_rounding) {
            m_rounding = value.toInt();
            updateTokens();
        }
        if (m_roundingAgain) {
            m_roundingAgain = false;
            refreshRounding();
        }
    });

    // Hyprland announces a reload on its event socket once the new values are
    // in effect (a theme switch, the user's own config), so ask again then
    // rather than polling.
    connect(&m_events, &QLocalSocket::readyRead, this, [this] {
        while (m_events.canReadLine())
            if (m_events.readLine().startsWith("configreloaded>>"))
                refreshRounding();
    });
    // Asked again on every connection, since a reload may have come between.
    connect(&m_events, &QLocalSocket::connected, this, [this] {
        m_reconnect.setInterval(firstReconnect);
        refreshRounding();
    });
    // A socket that can't be reached or drops is tried again, less often each time.
    m_reconnect.setSingleShot(true);
    const auto reconnectLater = [this] {
        if (m_follow)
            m_reconnect.start();
    };
    connect(&m_events, &QLocalSocket::disconnected, this, reconnectLater);
    connect(&m_events, &QLocalSocket::errorOccurred, this, reconnectLater);
    connect(&m_reconnect, &QTimer::timeout, this, [this] {
        m_reconnect.setInterval(std::min(m_reconnect.interval() * 2, 60000));
        m_events.abort();
        m_events.connectToServer(m_eventSocket, QIODevice::ReadOnly);
    });
}

Theme::~Theme() {
    // Nothing reconnects or asks again while the members go.
    m_events.disconnect();
    m_roundingProcess.disconnect();
    if (m_roundingProcess.state() != QProcess::NotRunning) {
        m_roundingProcess.kill();
        m_roundingProcess.waitForFinished(1000);
    }
}

void Theme::setReduceMotion(bool reduce) {
    if (reduce == m_reduceMotion)
        return;
    m_reduceMotion = reduce;
    emit motionChanged();
}

bool Theme::eventFilter(QObject *watched, QEvent *event) {
    bool visible = m_focusVisible;
    switch (event->type()) {
    // A key taken by a shortcut comes only as ShortcutOverride.
    case QEvent::ShortcutOverride:
    case QEvent::KeyPress:
        visible = visible || usesFocus(static_cast<QKeyEvent *>(event)->key());
        break;
    case QEvent::MouseButtonPress:
    case QEvent::TouchBegin:
    case QEvent::TabletPress:
        visible = false;
        break;
    // What the app focuses as if by Tab shows it too.
    case QEvent::FocusIn: {
        const auto reason = static_cast<QFocusEvent *>(event)->reason();
        visible = visible || reason == Qt::TabFocusReason || reason == Qt::BacktabFocusReason;
        break;
    }
    default:
        break;
    }
    if (visible != m_focusVisible) {
        m_focusVisible = visible;
        emit focusVisibleChanged();
    }
    return QObject::eventFilter(watched, event);
}

void Theme::setFollowOmarchyTheme(bool follow) {
    if (follow == m_follow)
        return;
    m_follow = follow;
    if (follow)
        startFollowing();
    else
        stopFollowing();
    updateTokens();
    emit followOmarchyThemeChanged();
}

void Theme::startFollowing() {
    m_directory = m_givenDirectory.isEmpty() ? QDir::homePath() + "/.local/state/omarchy/current" : m_givenDirectory;

    // Corners follow Hyprland's effective rounding, which themes and personal
    // overrides can both set, so ask hyprctl rather than reading its config.
    // Without Hyprland the corners stay sharp, like Omarchy's default.
    const QString instance = qEnvironmentVariable("HYPRLAND_INSTANCE_SIGNATURE");
    const bool hyprland = m_givenDirectory.isEmpty() && !instance.isEmpty();
    m_hyprctl = !m_givenHyprctl.isEmpty() ? m_givenHyprctl
              : hyprland ? QStandardPaths::findExecutable("hyprctl") : QString();
    m_eventSocket = !m_givenEvents.isEmpty() ? m_givenEvents
                  : hyprland ? qEnvironmentVariable("XDG_RUNTIME_DIR") + "/hypr/" + instance + "/.socket2.sock"
                             : QString();
    m_reconnect.setInterval(firstReconnect);
    if (!m_eventSocket.isEmpty())
        m_events.connectToServer(m_eventSocket, QIODevice::ReadOnly);
    refreshRounding();
    reload();
}

void Theme::stopFollowing() {
    m_debounce.stop();
    unwatch();
    m_events.abort();
    m_reconnect.stop();
    m_roundingAgain = false;
    m_roundingTimeout.stop();
    if (m_roundingProcess.state() != QProcess::NotRunning)
        m_roundingProcess.kill();
    m_colors.clear();
    m_light = false;
    m_rounding = 0;
}

void Theme::refreshRounding() {
    if (!m_follow || m_hyprctl.isEmpty())
        return;
    // A query still running may have read the value from before the reload.
    if (m_roundingProcess.state() != QProcess::NotRunning) {
        m_roundingAgain = true;
        return;
    }
    m_roundingProcess.start(m_hyprctl, {"-j", "getoption", "decoration:rounding"});
    m_roundingTimeout.start();
}

// Every `key = "#rrggbb"` in a colors.toml, quoted or bare, with or without a
// trailing comment, and whether the theme is light: its `mode`, a light.mode
// file beside it, or failing both a light background, as Omarchy decides it.
Theme::Palette Theme::readThemeColors(const QString &path) {
    Palette palette;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return palette;
    static const QRegularExpression entry(R"re(^\s*([a-z0-9_]+)\s*=\s*(["']?)(#[0-9a-fA-F]{6}|light|dark)\2\s*(#.*)?$)re");
    QHash<QString, QString> modes;
    while (!file.atEnd()) {
        const auto match = entry.match(QString::fromUtf8(file.readLine()).trimmed());
        if (!match.hasMatch())
            continue;
        const QString key = match.captured(1), value = match.captured(3);
        if (value.startsWith('#'))
            palette.colors.insert(key, QColor(value));
        else
            modes.insert(key, value);
    }
    for (const QStringList &names : aliases())
        for (const QString &name : names.mid(1))
            if (!palette.colors.contains(names.first()) && palette.colors.contains(name))
                palette.colors.insert(names.first(), palette.colors.value(name));

    QString mode = modes.value("mode", modes.value("theme_type"));
    if (mode.isEmpty() && QFileInfo::exists(QFileInfo(path).absolutePath() + "/light.mode"))
        mode = "light";
    if (mode.isEmpty() && palette.colors.contains("background")) {
        const QColor background = palette.colors.value("background");
        mode = background.red() + background.green() + background.blue() > 382 ? "light" : "dark";
    }
    palette.light = mode == "light";
    return palette;
}

QVariantMap Theme::colors() const {
    QVariantMap colors;
    for (auto it = m_colors.begin(); it != m_colors.end(); ++it)
        colors.insert(it.key(), it.value());
    return colors;
}

void Theme::unwatch() {
    const auto paths = m_watcher.files() + m_watcher.directories();
    if (!paths.isEmpty())
        m_watcher.removePaths(paths);
}

void Theme::reload() {
    if (!m_follow)
        return;
    unwatch();

    // A theme switch replaces symlinks and files, so watch the parents too and
    // re-arm after every change. Watching the nearest existing ancestor means
    // installing Omarchy later works without restarting the app.
    QString ancestor = m_directory;
    while (!QFileInfo::exists(ancestor) && ancestor != "/")
        ancestor = QFileInfo(ancestor).absolutePath();
    QStringList candidates{ancestor, QFileInfo(ancestor).absolutePath(), m_directory,
                           m_directory + "/theme", m_directory + "/theme/colors.toml"};
    candidates.removeDuplicates();
    for (const auto &path : candidates)
        if (QFileInfo::exists(path))
            m_watcher.addPath(path);

    const Palette palette = readThemeColors(m_directory + "/theme/colors.toml");
    const bool light = palette.colors.isEmpty() ? false : palette.light;
    if (palette.colors != m_colors || light != m_light) {
        m_colors = palette.colors;
        m_light = light;
        updateTokens();
    }
}

void Theme::updateTokens() {
    m_tokens = DesignTokens::photoLabDark();
    if (m_follow) {
        // A colour the Omarchy theme lacks, or all of them without one, stays Photo Lab's.
        m_tokens = DesignTokens::fromPalette(m_colors.value("background", m_tokens.surface.window),
                                             m_colors.value("foreground", m_tokens.text.primary),
                                             m_colors.value("accent", m_tokens.accent), m_light, m_rounding);
    }
    emit changed();
}
