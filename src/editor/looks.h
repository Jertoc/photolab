#pragma once

#include <QList>
#include <QObject>
#include <QString>
#include <QUrl>

#include "lookstore.h"

// The looks in the store (issue #144, slice 4), listed and added off the GUI thread, since both read
// and hash every file they touch.
class Looks : public QObject {
    Q_OBJECT

public:
    // How adding a look ended.
    enum class Added {
        Added,        // In the store
        NotLook,      // Unreadable, or not a .cube file
        Damaged,      // A .cube file Photo Lab can't read
        Unsupported,  // A 1D table, or more than 129 points a side
        NotSaved,     // Read, but the store couldn't be written
    };
    Q_ENUM(Added)

    explicit Looks(QObject *parent = nullptr);

    QList<StoredLook> looks() const { return m_looks; }
    bool adding() const { return m_adding; }
    // Reads the store's list again; listChanged follows when it changed.
    void reload();
    // Copies the look at url into the store; listChanged, when it was stored, then added follow.
    // Refused, with nothing emitted, while another is being added.
    bool add(const QUrl &url);
    // Takes the item with id out of the store and the list (slice 5c): false, with nothing changed,
    // while one is being added or when the file couldn't be removed.
    bool remove(const QString &id);

signals:
    void listChanged();
    void addingChanged();
    void added(Looks::Added result, const StoredLook &look);

private:
    QList<StoredLook> m_looks;
    bool m_loading = false;
    bool m_reloadAgain = false;
    bool m_adding = false;
};
