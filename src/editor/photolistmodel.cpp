#include "photolistmodel.h"

#include <QRegularExpression>
#include <QFileInfo>
#include <QVariant>
#include <algorithm>
#include <utility>

int PhotoListModel::rowCount(const QModelIndex &parent) const {
    return parent.isValid() ? 0 : m_paths.size();
}

QVariant PhotoListModel::data(const QModelIndex &index, int role) const {
    if (!index.isValid() || index.row() < 0 || index.row() >= m_paths.size())
        return {};
    const auto &path = m_paths[index.row()];
    if (role == NameRole || role == Qt::DisplayRole) {
        const QString &version = m_versionNames[index.row()];
        return version.isEmpty() ? QFileInfo(path).fileName()
                                 : QStringLiteral("%1 · %2").arg(QFileInfo(path).fileName(), version);
    }
    if (role == PathRole)
        return path;
    if (role == KeyRole)
        return m_keys[index.row()];
    if (role == FolderRole)
        return QFileInfo(path).absolutePath();
    if (role == SourceRowRole)
        return index.row();
    if (role == RatingRole)
        return m_culling[index.row()].rating;
    if (role == FlagRole)
        return m_culling[index.row()].flag;
    if (role == ColorLabelRole)
        return m_culling[index.row()].label;
    if (role == KeywordsRole)
        return m_keywords[index.row()];
    return {};
}

QHash<int, QByteArray> PhotoListModel::roleNames() const {
    return {{NameRole, "photoName"}, {PathRole, "photoPath"},
            {FolderRole, "folder"}, {SourceRowRole, "sourceRow"},
            {RatingRole, "rating"}, {FlagRole, "flag"}, {ColorLabelRole, "colorLabel"},
            {KeywordsRole, "keywords"}, {KeyRole, "photoKey"}};
}

int PhotoListModel::rowForKey(const QString &key) const {
    return m_rows.value(key, -1);
}

int PhotoListModel::rowForPath(const QString &path) const {
    return m_pathRows.value(path, -1);
}

void PhotoListModel::append(const QList<Entry> &entries, const QList<QStringList> &keywords) {
    if (entries.isEmpty())
        return;
    const auto previousFolderCount = m_folders.size();
    beginInsertRows({}, m_paths.size(), m_paths.size() + entries.size() - 1);
    addEntries(entries, keywords);
    endInsertRows();
    if (m_folders.size() != previousFolderCount)
        emit foldersChanged();
}

void PhotoListModel::replace(const QList<Entry> &entries, const QList<Culling> &culling,
                             const QList<QStringList> &keywords) {
    beginResetModel();
    m_keys.clear();
    m_versionNames.clear();
    m_pathRows.clear();
    m_paths.clear();
    m_culling.clear();
    m_keywords.clear();
    m_keywordKeys.clear();
    m_rows.clear();
    m_folders.clear();
    addEntries(entries, keywords);
    if (culling.size() == entries.size())
        m_culling = culling;
    endResetModel();
    emit foldersChanged();
}

void PhotoListModel::addEntries(const QList<Entry> &entries, const QList<QStringList> &keywords) {
    const bool withKeywords = keywords.size() == entries.size();
    for (qsizetype i = 0; i < entries.size(); ++i) {
        const auto &path = entries[i].path;
        m_rows.insert(entries[i].key, m_paths.size());
        if (!m_pathRows.contains(path))
            m_pathRows.insert(path, m_paths.size());
        m_keys.append(entries[i].key);
        m_versionNames.append(entries[i].versionName);
        m_paths.append(path);
        m_culling.append(Culling{});
        m_keywords.append(withKeywords ? keywords[i] : QStringList());
        m_keywordKeys.append(keywordKeys(m_keywords.constLast()));
        m_folders.insert(QFileInfo(path).absolutePath());
    }
}

QSet<QString> PhotoListModel::keywordKeys(const QStringList &keywords) {
    QSet<QString> keys;
    // Every key a filter can match each keyword by, its parents' included (issue #236).
    for (const auto &keyword : keywords)
        keys.unite(keywordMatchKeys(keyword));
    return keys;
}

void PhotoListModel::setKeywords(int row, const QStringList &keywords) {
    if (row < 0 || row >= m_keywords.size() || m_keywords[row] == keywords)
        return;
    m_keywords[row] = keywords;
    m_keywordKeys[row] = keywordKeys(keywords);
    emit dataChanged(index(row, 0), index(row, 0), {KeywordsRole});
}

bool PhotoListModel::hasKeywords(int row, const QStringList &keys) const {
    if (row < 0 || row >= m_keywordKeys.size())
        return keys.isEmpty();
    const auto &carried = m_keywordKeys[row];
    return std::all_of(keys.cbegin(), keys.cend(), [&](const QString &key) { return carried.contains(key); });
}

void PhotoListModel::setCulling(int row, const Culling &culling) {
    if (row < 0 || row >= m_culling.size())
        return;
    m_culling[row] = culling;
    emit dataChanged(index(row, 0), index(row, 0), {RatingRole, FlagRole, ColorLabelRole});
}

QStringList PhotoListModel::folders() const {
    QStringList result = (m_folders + m_createdFolders).values();
    result.sort();
    return result;
}

void PhotoListModel::addCreatedFolder(const QString &folder) {
    if (folder.isEmpty() || m_createdFolders.contains(folder))
        return;
    m_createdFolders.insert(folder);
    emit foldersChanged();
}

void PhotoListModel::moveCreatedFolders(const QString &from, const QString &to) {
    QSet<QString> moved;
    for (const auto &folder : std::as_const(m_createdFolders))
        moved.insert(folder == from || folder.startsWith(from + '/') ? to + folder.mid(from.size()) : folder);
    if (moved == m_createdFolders)
        return;
    m_createdFolders = moved;
    emit foldersChanged();
}

void PhotoListModel::clearCreatedFolders() {
    if (m_createdFolders.isEmpty())
        return;
    m_createdFolders.clear();
    emit foldersChanged();
}

LibraryPhotoModel::LibraryPhotoModel(PhotoListModel &photos) : m_photos(photos) {
    setFilterRole(PhotoListModel::FolderRole);
    setSourceModel(&photos);
    // A keyword change re-evaluates a keyword rule at once, so a smart collection follows it live.
    connect(&photos, &PhotoListModel::dataChanged, this,
            [this](const QModelIndex &, const QModelIndex &, const QList<int> &roles) {
                if (!m_keywordKeys.isEmpty() && roles.contains(PhotoListModel::KeywordsRole)) {
                    invalidate();
                    updateSort();
                }
            });
    connect(&photos, &PhotoListModel::foldersChanged, this, [this] {
        if (!m_folder.isEmpty() && !folders().contains(m_folder))
            setFolder({});
        emit foldersChanged();
    });
}

QStringList LibraryPhotoModel::folders() const {
    return m_photos.folders();
}

void LibraryPhotoModel::setFolder(const QString &folder) {
    if (folder == m_folder)
        return;
    m_folder = folder;
    const QString pattern = folder.isEmpty() ? QString()
        : QRegularExpression::anchoredPattern(QRegularExpression::escape(folder));
    setFilterRegularExpression(pattern);
    updateSort();
    emit folderChanged();
}

int LibraryPhotoModel::rowForKey(const QString &key) const {
    const int sourceRow = sourceRowForKey(key);
    return sourceRow < 0 ? -1 : mapFromSource(m_photos.index(sourceRow, 0)).row();
}

QString LibraryPhotoModel::keyAt(int row) const {
    return data(index(row, 0), PhotoListModel::KeyRole).toString();
}

QString LibraryPhotoModel::pathAt(int row) const {
    return data(index(row, 0), PhotoListModel::PathRole).toString();
}

int LibraryPhotoModel::sourceRowForKey(const QString &key) const {
    return m_photos.rowForKey(key);
}

QString LibraryPhotoModel::nameForKey(const QString &key) const {
    return m_photos.index(m_photos.rowForKey(key), 0).data(PhotoListModel::NameRole).toString();
}


void LibraryPhotoModel::setAlbumKeys(bool active, const QStringList &keys) {
    QHash<QString, qsizetype> ranks;
    for (qsizetype index = 0; index < keys.size(); ++index)
        ranks.insert(keys[index], index);
    if (m_albumActive == active && m_albumRanks == ranks)
        return;
    m_albumActive = active;
    m_albumRanks = std::move(ranks);
    invalidate();
    updateSort();
}

void LibraryPhotoModel::setStacks(const QList<StackDisplay> &stacks) {
    m_stacks.clear();
    for (const auto &stack : stacks) {
        for (qsizetype index = 0; index < stack.keys.size(); ++index)
            m_stacks.insert(stack.keys[index], {stack.keys.first(), index, index > 0 && !stack.expanded});
    }
    invalidate();
    updateSort();
}

bool LibraryPhotoModel::groupsStacks() const {
    return !m_albumActive && m_folder.isEmpty() && !m_filter.hasConditions() &&
           m_filter.order == LibraryFilter::LibraryOrder;
}

void LibraryPhotoModel::updateSort() {
    sort(m_albumActive || m_filter.order != LibraryFilter::LibraryOrder ||
         (!m_stacks.isEmpty() && groupsStacks()) ? 0 : -1);
}

void LibraryPhotoModel::setLibraryFilter(const QString &search, int minimumRating, int flag, int label, int order,
                                         const QStringList &keywords) {
    LibraryFilter filter{search.trimmed(), minimumRating, flag, label, order, {}};
    QStringList keys;
    for (const auto &keyword : keywords) {
        const QString name = keywordPathText(keyword);
        const QString key = keywordKey(name);
        if (name.isEmpty() || keys.contains(key))
            continue;
        filter.keywords.append(name);
        keys.append(key);
    }
    if (!filter.isValid() ||
        (filter.search == m_filter.search && filter.minimumRating == m_filter.minimumRating &&
         filter.flag == m_filter.flag && filter.label == m_filter.label && filter.order == m_filter.order &&
         keys == m_keywordKeys))
        return;
    m_filter = filter;
    m_keywordKeys = keys;
    invalidate();
    updateSort();
}

bool LibraryPhotoModel::filterAcceptsRow(int sourceRow, const QModelIndex &parent) const {
    if (!QSortFilterProxyModel::filterAcceptsRow(sourceRow, parent))
        return false;
    const auto index = m_photos.index(sourceRow, 0, parent);
    const QString key = index.data(PhotoListModel::KeyRole).toString();
    if (m_albumActive && !m_albumRanks.contains(key))
        return false;
    if (groupsStacks()) {
        const auto stack = m_stacks.constFind(key);
        if (stack != m_stacks.cend() && stack->hidden)
            return false;
    }
    return (m_filter.search.isEmpty() || index.data(PhotoListModel::NameRole).toString().contains(m_filter.search, Qt::CaseInsensitive)) &&
           (m_filter.minimumRating == 0 || index.data(PhotoListModel::RatingRole).toInt() >= m_filter.minimumRating) &&
           (m_filter.flag == 2 || index.data(PhotoListModel::FlagRole).toInt() == m_filter.flag) &&
           (m_filter.label == -1 || index.data(PhotoListModel::ColorLabelRole).toInt() == m_filter.label) &&
           m_photos.hasKeywords(sourceRow, m_keywordKeys);
}

bool LibraryPhotoModel::lessThan(const QModelIndex &left, const QModelIndex &right) const {
    if (m_filter.order == LibraryFilter::NewestFirst)
        return left.row() > right.row();
    if (m_filter.order == LibraryFilter::NameAscending) {
        const int names = QString::compare(left.data(PhotoListModel::NameRole).toString(),
                                           right.data(PhotoListModel::NameRole).toString(), Qt::CaseInsensitive);
        if (names != 0)
            return names < 0;
    }
    if (m_filter.order == LibraryFilter::RatingDescending) {
        const int leftRating = left.data(PhotoListModel::RatingRole).toInt();
        const int rightRating = right.data(PhotoListModel::RatingRole).toInt();
        if (leftRating != rightRating)
            return leftRating > rightRating;
    }
    const QString leftKey = left.data(PhotoListModel::KeyRole).toString();
    const QString rightKey = right.data(PhotoListModel::KeyRole).toString();
    if (m_albumActive)
        return m_albumRanks.value(leftKey) < m_albumRanks.value(rightKey);
    if (groupsStacks() && !m_stacks.isEmpty()) {
        const auto rank = [this](const QString &key, int row) {
            const auto stack = m_stacks.constFind(key);
            if (stack != m_stacks.cend())
                return std::pair{m_photos.rowForKey(stack->head), stack->offset};
            return std::pair{row, qsizetype{0}};
        };
        return rank(leftKey, left.row()) < rank(rightKey, right.row());
    }
    return left.row() < right.row();
}
