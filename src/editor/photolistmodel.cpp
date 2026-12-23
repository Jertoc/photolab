#include "photolistmodel.h"

#include <QRegularExpression>
#include <QFileInfo>
#include <QVariant>
#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

int PhotoListModel::rowCount(const QModelIndex &parent) const {
    return parent.isValid() ? 0 : m_paths.size();
}

QVariant PhotoListModel::data(const QModelIndex &index, int role) const {
    if (!index.isValid() || index.row() < 0 || index.row() >= m_paths.size())
        return {};
    const auto &path = m_paths[index.row()];
    if (role == NameRole || role == Qt::DisplayRole)
        return name(index.row());
    if (role == PathRole)
        return path;
    if (role == KeyRole)
        return m_keys[index.row()];
    if (role == FolderRole)
        return m_folderOf[index.row()];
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
    if (role == FactsRole)
        return m_facts[index.row()].edited;
    if (role == ThumbnailRole)
        return m_thumbnailRevisions[index.row()];
    return {};
}

QHash<int, QByteArray> PhotoListModel::roleNames() const {
    return {{NameRole, "photoName"}, {PathRole, "photoPath"},
            {FolderRole, "folder"}, {SourceRowRole, "sourceRow"},
            {RatingRole, "rating"}, {FlagRole, "flag"}, {ColorLabelRole, "colorLabel"},
            {KeywordsRole, "keywords"}, {KeyRole, "photoKey"}, {FactsRole, "edited"},
            {ThumbnailRole, "thumbnailRevision"}};
}

bool PhotoListModel::countNames(const LibraryPhotoFacts &facts, int change) {
    if (!facts.source)
        return false;
    bool changed = false;
    const auto count = [&](QHash<QString, std::pair<QString, int>> &names, const QString &name) {
        if (name.isEmpty())
            return;
        const QString key = name.toCaseFolded();
        const auto entry = names.find(key);
        if (change > 0) {
            if (entry == names.end()) {
                names.insert(key, {name, 1});
                changed = true;
            } else {
                ++entry->second;
            }
        } else if (entry != names.end() && --entry->second <= 0) {
            names.erase(entry);
            changed = true;
        }
    };
    count(m_cameras, libraryCameraName(*facts.source));
    count(m_lenses, facts.source->lens.trimmed());
    return changed;
}

QStringList PhotoListModel::sortedNames(const QHash<QString, std::pair<QString, int>> &names) {
    QStringList result;
    for (const auto &entry : names)
        result.append(entry.first);
    std::sort(result.begin(), result.end(), [](const QString &left, const QString &right) {
        const int compared = QString::compare(left, right, Qt::CaseInsensitive);
        return compared != 0 ? compared < 0 : left < right;
    });
    return result;
}

void PhotoListModel::setFacts(int row, const LibraryPhotoFacts &facts) {
    if (row < 0 || row >= m_facts.size() || m_facts[row] == facts)
        return;
    bool namesChanged = countNames(m_facts[row], -1);
    m_facts[row] = facts;
    m_captureKeys[row] = libraryCaptureKey(facts);
    namesChanged |= countNames(facts, 1);
    emit dataChanged(index(row, 0), index(row, 0), {FactsRole});
    if (namesChanged)
        emit metadataValuesChanged();
}

QString PhotoListModel::name(int row) const {
    const QString &version = m_versionNames[row];
    const QString &name = m_fileNames[row];
    return version.isEmpty() ? name : QStringLiteral("%1 · %2").arg(name, version);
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
    const QStringList cameras = this->cameras(), lenses = this->lenses();
    beginInsertRows({}, m_paths.size(), m_paths.size() + entries.size() - 1);
    addEntries(entries, keywords);
    endInsertRows();
    if (m_folders.size() != previousFolderCount)
        emit foldersChanged();
    if (this->cameras() != cameras || this->lenses() != lenses)
        emit metadataValuesChanged();
}

void PhotoListModel::replace(const QList<Entry> &entries, const QList<Culling> &culling,
                             const QList<QStringList> &keywords) {
    const QStringList cameras = this->cameras(), lenses = this->lenses();
    beginResetModel();
    m_facts.clear();
    m_captureKeys.clear();
    m_cameras.clear();
    m_lenses.clear();
    m_keys.clear();
    m_versionNames.clear();
    m_pathRows.clear();
    m_paths.clear();
    m_fileNames.clear();
    m_folderOf.clear();
    m_thumbnailRevisions.clear();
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
    if (this->cameras() != cameras || this->lenses() != lenses)
        emit metadataValuesChanged();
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
        const QFileInfo info(path);
        m_fileNames.append(info.fileName());
        m_folderOf.append(info.absolutePath());
        m_thumbnailRevisions.append(0);
        m_culling.append(Culling{});
        m_keywords.append(withKeywords ? keywords[i] : QStringList());
        m_keywordKeys.append(keywordKeys(m_keywords.constLast()));
        m_folders.insert(m_folderOf.constLast());
        m_facts.append(entries[i].facts);
        m_captureKeys.append(libraryCaptureKey(entries[i].facts));
        countNames(entries[i].facts, 1);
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

void PhotoListModel::thumbnailChanged(const QString &key) {
    const int row = rowForKey(key);
    if (row < 0)
        return;
    ++m_thumbnailRevisions[row];
    emit dataChanged(index(row, 0), index(row, 0), {ThumbnailRole});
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
    // So does a change to a row's facts (issue #234), its source metadata read, capture time
    // overridden, or edits made, when the filter or order reads them.
    connect(&photos, &PhotoListModel::dataChanged, this,
            [this](const QModelIndex &, const QModelIndex &, const QList<int> &roles) {
                // A new thumbnail changes nothing a filter, order, or unread count reads (issue #244).
                if (roles == QList<int>{PhotoListModel::ThumbnailRole})
                    return;
                if ((!m_keywordKeys.isEmpty() && roles.contains(PhotoListModel::KeywordsRole)) ||
                    (readsFacts() && roles.contains(PhotoListModel::FactsRole))) {
                    invalidate();
                    updateSort();
                }
                updateUnread();
            });
    connect(&photos, &PhotoListModel::modelReset, this, &LibraryPhotoModel::updateUnread);
    connect(&photos, &PhotoListModel::rowsInserted, this, &LibraryPhotoModel::updateUnread);
    connect(&photos, &PhotoListModel::metadataValuesChanged, this, &LibraryPhotoModel::metadataValuesChanged);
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
    // A folder's custom order differs from All Photos', so the rows are sorted again.
    if (m_filter.order == LibraryFilter::CustomOrder && !m_albumActive)
        invalidate();
    updateUnread();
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
    updateUnread();
}

void LibraryPhotoModel::setCustomOrders(const QStringList &library, const QStringList &folders) {
    const auto ranks = [](const QStringList &keys) {
        QHash<QString, qsizetype> result;
        for (qsizetype index = 0; index < keys.size(); ++index)
            result.insert(keys[index], index);
        return result;
    };
    auto libraryRanks = ranks(library), folderRanks = ranks(folders);
    if (libraryRanks == m_libraryRanks && folderRanks == m_folderRanks)
        return;
    m_libraryRanks = std::move(libraryRanks);
    m_folderRanks = std::move(folderRanks);
    if (m_filter.order == LibraryFilter::CustomOrder)
        invalidate();
}

QStringList LibraryPhotoModel::shownKeys() const {
    QStringList keys;
    for (int row = 0; row < rowCount(); ++row)
        keys.append(keyAt(row));
    return keys;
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

bool LibraryPhotoModel::setLibraryFilter(const QString &search, int minimumRating, int flag, int label, int order,
                                         const QStringList &keywords, const QVariantMap &conditions) {
    LibraryFilter filter;
    filter.search = search.trimmed();
    filter.minimumRating = minimumRating;
    filter.flag = flag;
    filter.label = label;
    filter.order = order;
    filter.keywords = keywords;
    bool ok = true;
    // A value left out, null, or blank is no condition; anything else must be a number or a date.
    const auto present = [&](const char *name) {
        const QVariant value = conditions.value(QLatin1String(name));
        return value.isValid() && !value.isNull() && !value.toString().trimmed().isEmpty();
    };
    const auto number = [&](const char *name) -> std::optional<double> {
        if (!present(name))
            return std::nullopt;
        bool converted = false;
        const double value = conditions.value(QLatin1String(name)).toString().trimmed().toDouble(&converted);
        ok &= converted;
        return converted ? std::optional{value} : std::nullopt;
    };
    const auto date = [&](const char *name) {
        if (!present(name))
            return QDate();
        const QDate value = QDate::fromString(conditions.value(QLatin1String(name)).toString().trimmed(), Qt::ISODate);
        ok &= value.isValid();
        return value;
    };
    filter.camera = conditions.value("camera").toString().trimmed();
    filter.lens = conditions.value("lens").toString().trimmed();
    for (const auto &[name, bound] : {std::pair{"isoMin", &filter.iso.minimum}, std::pair{"isoMax", &filter.iso.maximum}}) {
        if (const auto value = number(name)) {
            ok &= *value == std::trunc(*value) && std::abs(*value) < 1e12;
            *bound = int(std::clamp(*value, -1e9, 1e9));
        }
    }
    filter.focalLength = {number("focalMin"), number("focalMax")};
    filter.aperture = {number("apertureMin"), number("apertureMax")};
    filter.capturedFrom = date("capturedFrom");
    filter.capturedTo = date("capturedTo");
    filter.fileTypes = conditions.value("fileTypes").toStringList();
    filter.fileTypes.removeAll(QString());
    filter.edited = conditions.value("edited", int(LibraryFilter::AnyEdits)).toInt();
    return ok && setFilter(filter);
}

bool LibraryPhotoModel::setFilter(LibraryFilter filter) {
    // Blank keywords are dropped and repeats by keywordKey removed.
    QStringList names, keys;
    for (const auto &keyword : std::as_const(filter.keywords)) {
        const QString name = keywordPathText(keyword);
        const QString key = keywordKey(name);
        if (name.isEmpty() || keys.contains(key))
            continue;
        names.append(name);
        keys.append(key);
    }
    filter.keywords = names;
    if (!filter.isValid())
        return false;
    // Keywords compare by key, so another spelling of the same keywords changes nothing.
    LibraryFilter current = m_filter;
    current.keywords = filter.keywords;
    if (current == filter && keys == m_keywordKeys)
        return true;
    m_filter = filter;
    m_keywordKeys = keys;
    refilter();
    return true;
}

void LibraryPhotoModel::setRuleUnsupported(bool unsupported) {
    if (m_ruleUnsupported == unsupported)
        return;
    m_ruleUnsupported = unsupported;
    refilter();
    emit ruleUnsupportedChanged();
}

void LibraryPhotoModel::refilter() {
    invalidate();
    updateSort();
    updateUnread();
}

bool LibraryPhotoModel::readsFacts() const {
    return m_filter.needsSource() || m_filter.needsCaptureTime() || !m_filter.fileTypes.isEmpty() ||
           m_filter.edited != LibraryFilter::AnyEdits || m_filter.order == LibraryFilter::CaptureTime;
}

void LibraryPhotoModel::updateUnread() {
    QStringList unread;
    // Only the source metadata conditions and the capture-time order wait for a read.
    const bool needsRead = m_filter.needsSource() || m_filter.needsCaptureTime() ||
                           m_filter.order == LibraryFilter::CaptureTime;
    if (needsRead && !m_ruleUnsupported) {
        for (int row = 0; row < m_photos.rowCount(); ++row) {
            if (!passesBasics(row))
                continue;
            const auto &facts = m_photos.facts(row);
            const auto match = libraryMetadataMatch(m_filter, facts, m_photos.index(row, 0).data(PhotoListModel::PathRole).toString());
            // Sorted by capture time, a photo whose time can't be known yet goes last until it is read.
            if (match == LibraryMatch::NotRead ||
                (match == LibraryMatch::Matches && m_filter.order == LibraryFilter::CaptureTime && !facts.source &&
                 facts.captureOverride.isEmpty()))
                unread.append(m_photos.index(row, 0).data(PhotoListModel::KeyRole).toString());
        }
    }
    if (unread == m_unread)
        return;
    m_unread = unread;
    emit unreadChanged();
}

bool LibraryPhotoModel::passesBasics(int sourceRow) const {
    if (!QSortFilterProxyModel::filterAcceptsRow(sourceRow, {}))
        return false;
    const auto index = m_photos.index(sourceRow, 0);
    const QString key = index.data(PhotoListModel::KeyRole).toString();
    if (m_albumActive && !m_albumRanks.contains(key))
        return false;
    return (m_filter.search.isEmpty() || index.data(PhotoListModel::NameRole).toString().contains(m_filter.search, Qt::CaseInsensitive)) &&
           (m_filter.minimumRating == 0 || index.data(PhotoListModel::RatingRole).toInt() >= m_filter.minimumRating) &&
           (m_filter.flag == 2 || index.data(PhotoListModel::FlagRole).toInt() == m_filter.flag) &&
           (m_filter.label == -1 || index.data(PhotoListModel::ColorLabelRole).toInt() == m_filter.label) &&
           m_photos.hasKeywords(sourceRow, m_keywordKeys);
}

bool LibraryPhotoModel::filterAcceptsRow(int sourceRow, const QModelIndex &parent) const {
    if (m_ruleUnsupported || parent.isValid() || !passesBasics(sourceRow))
        return false;
    if (groupsStacks()) {
        const auto stack = m_stacks.constFind(m_photos.index(sourceRow, 0).data(PhotoListModel::KeyRole).toString());
        if (stack != m_stacks.cend() && stack->hidden)
            return false;
    }
    return libraryMetadataMatch(m_filter, m_photos.facts(sourceRow),
                                m_photos.index(sourceRow, 0).data(PhotoListModel::PathRole).toString()) ==
           LibraryMatch::Matches;
}

bool LibraryPhotoModel::lessThan(const QModelIndex &left, const QModelIndex &right) const {
    if (m_filter.order == LibraryFilter::NewestFirst)
        return left.row() > right.row();
    // Issue #234, D2: offsets first by instant, then local times, then none; library order breaks ties.
    if (m_filter.order == LibraryFilter::CaptureTime) {
        const auto &leftKey = m_photos.captureKey(left.row());
        const auto &rightKey = m_photos.captureKey(right.row());
        if (leftKey.group != rightKey.group)
            return leftKey.group < rightKey.group;
        if (leftKey.group != LibraryCaptureKey::None && leftKey.milliseconds != rightKey.milliseconds)
            return leftKey.milliseconds < rightKey.milliseconds;
        return left.row() < right.row();
    }
    // A manual album's custom order is its own, below; a folder's and All Photos' are stored apart.
    if (m_filter.order == LibraryFilter::CustomOrder && !m_albumActive) {
        const auto &ranks = m_folder.isEmpty() ? m_libraryRanks : m_folderRanks;
        const qsizetype unranked = std::numeric_limits<qsizetype>::max();
        const qsizetype leftRank = ranks.value(m_photos.key(left.row()), unranked);
        const qsizetype rightRank = ranks.value(m_photos.key(right.row()), unranked);
        if (leftRank != rightRank)
            return leftRank < rightRank;
        return left.row() < right.row();
    }
    if (m_filter.order == LibraryFilter::NameAscending) {
        const int names = QString::compare(m_photos.name(left.row()), m_photos.name(right.row()), Qt::CaseInsensitive);
        if (names != 0)
            return names < 0;
    }
    if (m_filter.order == LibraryFilter::RatingDescending) {
        const int leftRating = m_photos.rating(left.row());
        const int rightRating = m_photos.rating(right.row());
        if (leftRating != rightRating)
            return leftRating > rightRating;
    }
    // Keys are read only where they order the rows.
    if (!m_albumActive && (m_stacks.isEmpty() || !groupsStacks()))
        return left.row() < right.row();
    const QString &leftKey = m_photos.key(left.row());
    const QString &rightKey = m_photos.key(right.row());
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

MarkedPhotoModel::MarkedPhotoModel(PhotoListModel &photos) : m_photos(photos) {
    const auto moved = [this] {
        ++m_rowsRevision;
        emit rowsRevisionChanged();
    };
    connect(this, &QAbstractItemModel::modelReset, this, moved);
    connect(this, &QAbstractItemModel::layoutChanged, this, moved);
    connect(this, &QAbstractItemModel::rowsInserted, this, moved);
    connect(this, &QAbstractItemModel::rowsRemoved, this, moved);
    connect(this, &QAbstractItemModel::rowsMoved, this, moved);
}

void MarkedPhotoModel::setKeys(const QStringList &keys) {
    if (m_keys == keys)
        return;
    m_keys = keys;
    m_ranks.clear();
    for (qsizetype index = 0; index < keys.size(); ++index)
        m_ranks.insert(keys[index], index);
    if (keys.isEmpty()) {
        setSourceModel(nullptr);
    } else if (!sourceModel()) {
        setSourceModel(&m_photos);
        sort(0);
    } else {
        invalidate();
    }
    emit keysChanged();
}

int MarkedPhotoModel::rowForKey(const QString &key) const {
    return m_ranks.contains(key) ? mapFromSource(m_photos.index(m_photos.rowForKey(key), 0)).row() : -1;
}

bool MarkedPhotoModel::filterAcceptsRow(int sourceRow, const QModelIndex &) const {
    return m_ranks.contains(m_photos.key(sourceRow));
}

bool MarkedPhotoModel::lessThan(const QModelIndex &left, const QModelIndex &right) const {
    return m_ranks.value(m_photos.key(left.row())) < m_ranks.value(m_photos.key(right.row()));
}
