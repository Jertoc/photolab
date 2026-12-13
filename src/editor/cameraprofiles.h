#pragma once

#include <QList>
#include <QObject>
#include <QString>
#include <QUrl>

#include "profilestore.h"

// The camera profiles in the store (issue #144), listed and added off the GUI thread, since both
// read and hash every file they touch.
class CameraProfiles : public QObject {
    Q_OBJECT

public:
    // How adding a profile ended.
    enum class Added {
        Added,        // In the store
        NotProfile,   // Unreadable, or not a DNG camera profile or ICC profile
        Damaged,      // A DCP or ICC profile Photo Lab can't read
        Unsupported,  // Not three-color, or an illuminant Photo Lab can't interpolate
        NotSaved,     // Read, but the store couldn't be written
    };
    Q_ENUM(Added)

    explicit CameraProfiles(QObject *parent = nullptr);

    QList<StoredCameraProfile> profiles() const { return m_profiles; }
    bool adding() const { return m_adding; }
    // Reads the store's list again; listChanged follows when it changed.
    void reload();
    // Copies the profile at url into the store; added follows, then listChanged when it was stored.
    // Refused, with nothing emitted, while another is being added.
    bool add(const QUrl &url);
    // Takes the item with id out of the store and the list (slice 5c): false, with nothing changed,
    // while one is being added or when the file couldn't be removed.
    bool remove(const QString &id);

signals:
    void listChanged();
    void addingChanged();
    void added(CameraProfiles::Added result, const StoredCameraProfile &profile);

private:
    QList<StoredCameraProfile> m_profiles;
    bool m_loading = false;
    bool m_reloadAgain = false;
    bool m_adding = false;
};
