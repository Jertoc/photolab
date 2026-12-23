#pragma once

#include "catalog.h"

#include <QAbstractListModel>
#include <QHash>
#include <QStringList>
#include <QSet>
#include <QSortFilterProxyModel>
#include <QVariantMap>
#include <utility>

class PhotoListModel : public QAbstractListModel {
    Q_OBJECT
public:
    using QAbstractListModel::QAbstractListModel;

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    // KeyRole ("photoKey") identifies a photo: its catalog id, or its path without a catalog. Two
    // photos can share a file (issue #16), so PathRole is for the file, never for identity.
    // FactsRole ("edited") reports a change to a row's LibraryPhotoFacts; as data it is whether the
    // photo is edited. ThumbnailRole ("thumbnailRevision") counts the row's thumbnail changes, so a
    // view's tile reloads only its own (issue #244) instead of every tile hearing of every thumbnail.
    enum Role { NameRole = Qt::UserRole + 1, PathRole, FolderRole, SourceRowRole, RatingRole, FlagRole, ColorLabelRole,
                KeywordsRole, KeyRole, FactsRole, ThumbnailRole };
    static int folderRole() { return FolderRole; }
    // The folders holding photos, and those created this session (issue #232), sorted.
    QStringList folders() const;
    // Lists a folder created this session, which holds no photo yet, until clearCreatedFolders.
    void addCreatedFolder(const QString &folder);
    // A created folder, or one inside it, renamed or moved from from to to on disk.
    void moveCreatedFolders(const QString &from, const QString &to);
    // Forgets the created folders, for a new catalog.
    void clearCreatedFolders();
    int rowForKey(const QString &key) const;
    // The first row whose photo is this file, for checks on the file itself.
    int rowForPath(const QString &path) const;
    struct Entry {
        QString key;
        QString path;
        // A virtual copy's version name, shown after the file name (issue #16).
        QString versionName = {};
        // What metadata filters and the capture-time order read (issue #234).
        LibraryPhotoFacts facts = {};
    };
    // keywords, when given, holds one list per entry.
    void append(const QList<Entry> &entries, const QList<QStringList> &keywords = {});
    void replace(const QList<Entry> &entries, const QList<Culling> &culling = {}, const QList<QStringList> &keywords = {});
    void setCulling(int row, const Culling &culling);
    // The photo's thumbnail changed: its row's ThumbnailRole counts up.
    void thumbnailChanged(const QString &key);
    // Replaces the row's keywords; a library filter with a keyword rule re-evaluates the row.
    void setKeywords(int row, const QStringList &keywords);
    // Whether the row carries every keyword in keys, which are keywordKey forms of keyword paths: a
    // keyword or any of its children, at any depth (see keywordMatchKeys).
    bool hasKeywords(int row, const QStringList &keys) const;
    // Replaces the row's facts (issue #234); a filter or order that reads them re-evaluates the row.
    void setFacts(int row, const LibraryPhotoFacts &facts);
    const LibraryPhotoFacts &facts(int row) const { return m_facts[row]; }
    // The row's NameRole, its key, and its rating, without a QVariant: sorts read them for every
    // comparison (issue #244).
    QString name(int row) const;
    const QString &key(int row) const { return m_keys[row]; }
    int rating(int row) const { return m_culling[row].rating; }
    const LibraryCaptureKey &captureKey(int row) const { return m_captureKeys[row]; }
    // The cameras (libraryCameraName) and lenses of the photos whose source metadata has been read,
    // each once ignoring case, sorted.
    QStringList cameras() const { return sortedNames(m_cameras); }
    QStringList lenses() const { return sortedNames(m_lenses); }

signals:
    void foldersChanged();
    // The cameras or lenses changed.
    void metadataValuesChanged();

private:
    void addEntries(const QList<Entry> &entries, const QList<QStringList> &keywords);
    static QSet<QString> keywordKeys(const QStringList &keywords);
    // Counts a row's camera and lens in or out (by +1 or -1); true when a name appeared or went.
    bool countNames(const LibraryPhotoFacts &facts, int change);
    static QStringList sortedNames(const QHash<QString, std::pair<QString, int>> &names);

    QList<LibraryPhotoFacts> m_facts;
    QList<LibraryCaptureKey> m_captureKeys;
    // By case-folded name: the first spelling seen and how many rows have it.
    QHash<QString, std::pair<QString, int>> m_cameras;
    QHash<QString, std::pair<QString, int>> m_lenses;
    QStringList m_keys;
    QStringList m_paths;
    // Each row's file name and folder, made once: filters and sorts read them for every row (issue #244).
    QStringList m_fileNames;
    QStringList m_folderOf;
    QList<int> m_thumbnailRevisions;
    QStringList m_versionNames;
    QList<Culling> m_culling;
    QList<QStringList> m_keywords;
    QList<QSet<QString>> m_keywordKeys;
    QHash<QString, int> m_rows;
    QHash<QString, int> m_pathRows;
    QSet<QString> m_folders;
    QSet<QString> m_createdFolders;
};

class LibraryPhotoModel : public QSortFilterProxyModel {
    Q_OBJECT
    Q_PROPERTY(QStringList folders READ folders NOTIFY foldersChanged)
    Q_PROPERTY(QString folder READ folder WRITE setFolder NOTIFY folderChanged)
    // The cameras and lenses a metadata filter can choose (issue #234).
    Q_PROPERTY(QStringList cameras READ cameras NOTIFY metadataValuesChanged)
    Q_PROPERTY(QStringList lenses READ lenses NOTIFY metadataValuesChanged)
    // How many photos the current filter or capture-time order can't place yet, because their source
    // metadata hasn't been read (issue #234): a filter leaves them out, the order puts them last.
    Q_PROPERTY(int unreadCount READ unreadCount NOTIFY unreadChanged)
    // The open smart collection's rule is from a newer Photo Lab (issue #234, D3): no photo is shown.
    Q_PROPERTY(bool ruleUnsupported READ ruleUnsupported NOTIFY ruleUnsupportedChanged)

public:
    explicit LibraryPhotoModel(PhotoListModel &photos);
    QStringList folders() const;
    QString folder() const { return m_folder; }
    void setFolder(const QString &folder);
    // keys are photo keys (KeyRole), in the album's order.
    void setAlbumKeys(bool active, const QStringList &keys);
    struct StackDisplay {
        QStringList keys;
        bool expanded;
    };
    void setStacks(const QList<StackDisplay> &stacks);
    const LibraryFilter &libraryFilter() const { return m_filter; }
    // keywords are names a photo must all carry; blank ones are dropped and repeats by keywordKey
    // removed. A keyword the catalog couldn't store leaves the filter unchanged.
    // conditions holds issue #234's conditions, each left out when not one: camera and lens (names),
    // isoMin, isoMax, focalMin, focalMax, apertureMin, and apertureMax (numbers), capturedFrom and
    // capturedTo ("YYYY-MM-DD"), fileTypes (libraryFileTypes), and edited (0 unedited, 1 edited, -1
    // any). Returns false, leaving the filter unchanged, for a filter the catalog couldn't store.
    Q_INVOKABLE bool setLibraryFilter(const QString &search, int minimumRating, int flag, int label, int order,
                                      const QStringList &keywords = {}, const QVariantMap &conditions = {});
    // Applies a whole filter, as a smart collection's; an invalid one changes nothing and returns false.
    bool setFilter(LibraryFilter filter);
    // Shows no photo while a smart collection's rule is unsupported.
    void setRuleUnsupported(bool unsupported);
    bool ruleUnsupported() const { return m_ruleUnsupported; }
    QStringList cameras() const { return m_photos.cameras(); }
    QStringList lenses() const { return m_photos.lenses(); }
    int unreadCount() const { return int(m_unread.size()); }
    // The keys of the photos unreadCount counts, in library order.
    Q_INVOKABLE QStringList unreadKeys() const { return m_unread; }
    // The custom orders as photo keys (see CatalogOrders): All Photos', and the folders' sequence.
    void setCustomOrders(const QStringList &library, const QStringList &folders);
    // The keys of the rows shown, in order.
    QStringList shownKeys() const;
    Q_INVOKABLE int rowForKey(const QString &key) const;
    Q_INVOKABLE QString keyAt(int row) const;
    // The row's file, which other photos may share; for identity use keyAt.
    Q_INVOKABLE QString pathAt(int row) const;
    Q_INVOKABLE int sourceRowForKey(const QString &key) const;
    // The photo's name as the library shows it, or empty for an unknown key.
    Q_INVOKABLE QString nameForKey(const QString &key) const;

signals:
    void foldersChanged();
    void folderChanged();
    void metadataValuesChanged();
    void unreadChanged();
    void ruleUnsupportedChanged();

protected:
    bool filterAcceptsRow(int sourceRow, const QModelIndex &parent) const override;
    bool lessThan(const QModelIndex &left, const QModelIndex &right) const override;

private:
    // Whether the row is in the folder or album and passes the filter's conditions other than issue
    // #234's metadata, file type, and edited ones.
    bool passesBasics(int sourceRow) const;
    // Whether the filter or order reads the rows' facts.
    bool readsFacts() const;
    // Applies a changed filter and order.
    void refilter();
    // Recounts the photos whose metadata isn't read yet, emitting unreadChanged when they change.
    void updateUnread();

    PhotoListModel &m_photos;
    bool m_ruleUnsupported = false;
    QStringList m_unread;
    QHash<QString, qsizetype> m_libraryRanks;
    QHash<QString, qsizetype> m_folderRanks;
    bool m_albumActive = false;
    QHash<QString, qsizetype> m_albumRanks;
    QString m_folder;
    LibraryFilter m_filter;
    // m_filter.keywords as keywordKey forms.
    QStringList m_keywordKeys;
    struct StackPosition {
        QString head;
        qsizetype offset;
        bool hidden;
    };
    QHash<QString, StackPosition> m_stacks;
    bool groupsStacks() const;
    void updateSort();
};

// The marked photos the filmstrip shows (issue #291), in the order of their keys. Without keys it has no
// source model and no rows, so a library that marks nothing doesn't pay for it.
class MarkedPhotoModel : public QSortFilterProxyModel {
    Q_OBJECT
    Q_PROPERTY(QStringList keys READ keys WRITE setKeys NOTIFY keysChanged)
    // Counts the changes to which photo is in which row, each after the rows have it. A binding on
    // rowForKey reads it to follow them.
    Q_PROPERTY(int rowsRevision READ rowsRevision NOTIFY rowsRevisionChanged)

public:
    explicit MarkedPhotoModel(PhotoListModel &photos);
    int rowsRevision() const { return m_rowsRevision; }
    QStringList keys() const { return m_keys; }
    void setKeys(const QStringList &keys);
    // The row showing the photo, or -1.
    Q_INVOKABLE int rowForKey(const QString &key) const;
    // The row's place among all photos, as Backend::select takes it, or -1.
    Q_INVOKABLE int sourceRowAt(int row) const { return mapToSource(index(row, 0)).row(); }

signals:
    void keysChanged();
    void rowsRevisionChanged();

protected:
    bool filterAcceptsRow(int sourceRow, const QModelIndex &parent) const override;
    bool lessThan(const QModelIndex &left, const QModelIndex &right) const override;

private:
    PhotoListModel &m_photos;
    int m_rowsRevision = 0;
    QStringList m_keys;
    QHash<QString, qsizetype> m_ranks;
};
