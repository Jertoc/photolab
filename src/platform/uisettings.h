#pragma once

#include <QJsonObject>
#include <QMap>
#include <QString>

// A panel of the window that can be hidden and resized (issue #254).
struct PanelSettings {
    bool open = true;
    // Its width, or for the filmstrip its thumbnails' height, in pixels.
    int size = 0;
    bool operator==(const PanelSettings &other) const { return open == other.open && size == other.size; }
    bool operator!=(const PanelSettings &other) const { return !(*this == other); }
};

// The least, default, and most size of a panel, in pixels. docs/architecture.md lists them.
struct PanelLimits {
    int minimum, standard, maximum;
};

// How the window is laid out (issue #254): its panels, and which of their sections are expanded.
struct WorkspaceSettings {
    static constexpr PanelLimits leftLimits{180, 220, 360};
    static constexpr PanelLimits rightLimits{225, 272, 420};
    // The filmstrip's tiles. The thumbnails are 136 x 88 at most, so a larger tile would only blur them.
    static constexpr PanelLimits filmstripLimits{60, 77, 120};

    PanelSettings developLeft{true, leftLimits.standard};
    PanelSettings developRight{true, rightLimits.standard};
    PanelSettings libraryLeft{true, leftLimits.standard};
    PanelSettings filmstrip{true, filmstripLimits.standard};
    // Every section by its key in the file, and whether it is expanded.
    QMap<QString, bool> sections{
        {"develop", true}, {"color", false}, {"effects", false}, {"info", false},
        {"presets", true}, {"snapshots", true}, {"versions", true}, {"history", true},
        {"folders", true}, {"albums", true}, {"collections", true}};

    bool operator==(const WorkspaceSettings &other) const {
        return developLeft == other.developLeft && developRight == other.developRight &&
               libraryLeft == other.libraryLeft && filmstrip == other.filmstrip && sections == other.sections;
    }
};

// Settings of the interface itself (issue #253), kept per user as versioned JSON in the config
// directory, apart from any catalog. A file that is missing gives the defaults. So does one that can't
// be read, isn't valid, or comes from a newer version, and such a file is never written over.
class UiSettings {
public:
    // Tests pass a path of their own.
    explicit UiSettings(const QString &path = defaultPath());
    static QString defaultPath();

    bool followOmarchyTheme() const { return m_followOmarchyTheme; }
    // Writes the setting at once; false when it couldn't be saved, and the file is as it was.
    bool setFollowOmarchyTheme(bool follow);

    // Reduce motion (issue #255), off by default.
    bool reduceMotion() const { return m_reduceMotion; }
    // As setFollowOmarchyTheme.
    bool setReduceMotion(bool reduce);

    // The window's layout (issue #254). Sizes read are brought within their limits.
    const WorkspaceSettings &workspace() const { return m_workspace; }
    // As setFollowOmarchyTheme.
    bool setWorkspace(const WorkspaceSettings &workspace);

private:
    // Changes one of the file's own settings.
    bool store(const QString &key, bool value) const;
    bool write(const QJsonObject &root) const;

    QString m_path;
    bool m_followOmarchyTheme = false;
    bool m_reduceMotion = false;
    WorkspaceSettings m_workspace;
};
