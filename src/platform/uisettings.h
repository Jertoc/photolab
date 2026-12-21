#pragma once

#include <QString>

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

private:
    QString m_path;
    bool m_followOmarchyTheme = false;
};
