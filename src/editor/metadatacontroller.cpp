#include "metadatacontroller.h"

#include <QEventLoopLocker>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QHash>
#include <QMap>
#include <QMutex>
#include <QRegularExpression>
#include <QSet>
#include <QUuid>
#include <QtConcurrentRun>
#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <utility>

#include "catalogsession.h"
#include "importcopy.h"
#include "metadata/metadata.h"
#include "offlinepreview.h"
#include "originalcheck.h"
#include "photolibrary.h"
#include "sidecarimport.h"
#include "sidecarwrite.h"

namespace {
QMutex readerMutex;
std::function<SourceMetadataRecord(const QString &)> testReader;

// "1/250 s" when the time is within 1% of a whole-number fraction of a second, otherwise
// decimal seconds ("0.6 s", "2 s"), as `photolab check` prints it.
QString exposureText(double seconds) {
    if (seconds < 1) {
        const double reciprocal = 1 / seconds;
        const double nearest = std::round(reciprocal);
        if (nearest >= 2 && std::abs(reciprocal - nearest) <= 0.01 * reciprocal)
            return QString("1/%1 s").arg(qint64(nearest));
    }
    return QString::number(seconds, 'g', 4) + " s";
}

QString utcOffsetText(int minutes) {
    return QString::asprintf("%c%02d:%02d", minutes < 0 ? '-' : '+', std::abs(minutes) / 60, std::abs(minutes) % 60);
}

// Drops a high surrogate left at the end by a cut, so a character is never split.
QString limited(QString text, int length) {
    if (text.size() > length) {
        text.truncate(length);
        if (!text.isEmpty() && text.back().isHighSurrogate())
            text.chop(1);
    }
    return text.trimmed();
}

// Removes what XML can't hold, so a sidecar could never carry the text: the noncharacters U+FFFE
// and U+FFFF, and a surrogate that isn't half of a pair. Control characters are each field's own rule.
QString withoutUnencodable(const QString &value) {
    QString text;
    text.reserve(value.size());
    for (qsizetype i = 0; i < value.size(); ++i) {
        const QChar c = value.at(i);
        if (c.isHighSurrogate() && i + 1 < value.size() && value.at(i + 1).isLowSurrogate()) {
            text.append(c);
            text.append(value.at(++i));
        } else if (!c.isSurrogate() && c.unicode() != 0xFFFE && c.unicode() != 0xFFFF) {
            text.append(c);
        }
    }
    return text;
}
} // namespace

namespace metadata_controller_testing {
void setSourceReader(std::function<SourceMetadataRecord(const QString &)> reader) {
    QMutexLocker lock(&readerMutex);
    testReader = std::move(reader);
}
}

SourceMetadataRecord readSourceRecord(const QString &path) {
    std::function<SourceMetadataRecord(const QString &)> reader;
    {
        QMutexLocker lock(&readerMutex);
        reader = testReader;
    }
    if (reader)
        return reader(path);
    const SourceMetadata metadata = readSourceMetadata(path);
    SourceMetadataRecord record;
    record.readOk = metadata.readOk;
    if (!metadata.readOk)
        return record;
    record.capturedAt = metadata.capturedAt;
    record.utcOffsetMinutes = metadata.utcOffsetMinutes;
    record.make = metadata.make;
    record.model = metadata.model;
    record.lens = metadata.lens;
    record.focalLengthMm = metadata.focalLengthMm;
    record.fNumber = metadata.fNumber;
    record.exposureSeconds = metadata.exposureSeconds;
    record.iso = metadata.iso;
    record.focalLength35mm = metadata.focalLength35mm;
    record.gpsLatitude = metadata.gpsLatitude;
    record.gpsLongitude = metadata.gpsLongitude;
    return record;
}

QString MetadataController::photoKey(const PhotoLibrary::Photo &photo) {
    return photo.key();
}

MetadataController::MetadataController(PhotoLibrary &library, CatalogSession &catalog)
    : m_library(library), m_catalog(catalog) {}

QVariantMap MetadataController::metadata() const {
    if (m_library.selected() < 0)
        return {};
    const auto &photo = m_library.selectedPhoto();
    const auto &metadata = photo.metadata;
    // Import's finding this session. For a photo loaded from the catalog only a recorded stamp says
    // anything (its name isn't stored); without one nothing is known, so nothing is claimed.
    QString sidecar;
    if (photo.sidecarConflict)
        sidecar = QStringLiteral("conflict");
    else if (photo.sidecarState == PhotoLibrary::SidecarWritten)
        sidecar = QStringLiteral("written");
    else if (photo.sidecarState == PhotoLibrary::SidecarRead ||
        (photo.sidecarState == PhotoLibrary::SidecarUnknown && !metadata.sidecarSha256.isEmpty()))
        sidecar = QStringLiteral("read");
    else if (photo.sidecarState == PhotoLibrary::SidecarUnreadable)
        sidecar = QStringLiteral("unreadable");
    else if (photo.sidecarState == PhotoLibrary::SidecarNone)
        sidecar = QStringLiteral("none");
    QVariantMap result{{"photo", photoKey(photo)}, {"title", metadata.title}, {"caption", metadata.caption},
                       {"creator", metadata.creator}, {"copyright", metadata.copyright},
                       {"captureOverride", metadata.captureOverride}, {"keywords", metadata.keywords},
                       {"sidecar", sidecar}, {"sidecarName", photo.sidecarName}};
    for (int field = 0; field < iptc::FieldCount; ++field)
        result.insert(QLatin1String(iptc::fields[field].key), metadata.iptc[field]);
    return result;
}

QVariantMap MetadataController::sourceMetadata() const {
    if (m_library.selected() < 0 || !m_library.selectedPhoto().source)
        return {{"cached", false}};
    const auto &source = *m_library.selectedPhoto().source;
    // Many cameras repeat the make in the model ("Canon" and "Canon EOS R5"); the library's camera
    // filter names cameras the same way (issue #234).
    const QString camera = libraryCameraName(source);
    QString captured = source.capturedAt;
    captured.replace('T', ' ');
    return {{"cached", true},
            {"readOk", source.readOk},
            {"capturedAt", captured},
            {"utcOffset", source.utcOffsetMinutes ? utcOffsetText(*source.utcOffsetMinutes) : QString()},
            {"camera", camera},
            {"lens", source.lens},
            {"focalLength", source.focalLengthMm ? QString::number(*source.focalLengthMm, 'g', 4) + " mm" : QString()},
            {"aperture", source.fNumber ? "f/" + QString::number(*source.fNumber, 'g', 3) : QString()},
            {"shutter", source.exposureSeconds ? exposureText(*source.exposureSeconds) : QString()},
            {"iso", source.iso ? QString::number(*source.iso) : QString()},
            {"hasLocation", source.gpsLatitude.has_value() && source.gpsLongitude.has_value()}};
}

QVariantMap MetadataController::sourceLocation() const {
    if (m_library.selected() < 0 || !m_library.selectedPhoto().source)
        return {};
    const auto &source = *m_library.selectedPhoto().source;
    if (!source.gpsLatitude || !source.gpsLongitude)
        return {};
    return {{"latitude", *source.gpsLatitude}, {"longitude", *source.gpsLongitude},
            {"text", QString("%1, %2").arg(QString::number(*source.gpsLatitude, 'f', 6),
                                           QString::number(*source.gpsLongitude, 'f', 6))}};
}

std::optional<QString> MetadataController::cleanedValue(const QString &field, const QString &value) {
    const int iptcField = iptc::fieldIndex(field);
    if (field == "caption" || (iptcField >= 0 && iptc::fields[iptcField].multiline)) {
        QString text = withoutUnencodable(value);
        text.replace("\r\n", "\n").replace('\r', '\n');
        // Line breaks and tabs stay; other control characters are removed.
        text.removeIf([](QChar c) { return c.category() == QChar::Other_Control && c != '\n' && c != '\t'; });
        return limited(text.trimmed(), MaxCaptionLength);
    }
    if (field == "title" || field == "creator" || field == "copyright" || iptcField >= 0) {
        QString text = withoutUnencodable(value);
        // One line: line breaks and other control characters become spaces.
        for (auto &c : text) {
            if (c.category() == QChar::Other_Control)
                c = ' ';
        }
        return limited(text.trimmed(), MaxLineLength);
    }
    if (field == "captureOverride") {
        QString text = value.trimmed();
        if (text.isEmpty())
            return text;
        // Accept a space for the "T", and minutes without seconds: "2024-06-15 14:30".
        static const QRegularExpression date(QStringLiteral("^(\\d{4}-\\d{2}-\\d{2})[ T](\\d{2}:\\d{2})(.*)$"));
        static const QRegularExpression seconds(QStringLiteral("^:\\d{2}"));
        if (const auto match = date.match(text); match.hasMatch()) {
            const QString rest = match.captured(3);
            text = match.captured(1) + 'T' + match.captured(2) + (seconds.match(rest).hasMatch() ? "" : ":00") + rest;
        }
        if (!isValidCaptureOverride(text))
            return std::nullopt;
        return text;
    }
    return std::nullopt;
}

int MetadataController::rowFor(const QString &key) const {
    if (key.isEmpty())
        return m_library.selected();
    const auto &photos = m_library.photos();
    const auto found = std::find_if(photos.cbegin(), photos.cend(), [&](const PhotoLibrary::Photo &photo) {
        return MetadataController::photoKey(photo) == key;
    });
    return found == photos.cend() ? -1 : int(found - photos.cbegin());
}

QString MetadataController::setField(const QString &field, const QString &value, const QString &photoKey) {
    const int row = rowFor(photoKey);
    if (row < 0)
        return QStringLiteral("missing");
    if (!m_catalog.writable())
        return QStringLiteral("readOnly");
    const auto cleaned = cleanedValue(field, value);
    if (!cleaned)
        return QStringLiteral("invalid");
    auto &photo = m_library.photo(row);
    PhotoMetadata metadata = photo.metadata;
    if (const int iptcField = iptc::fieldIndex(field); iptcField >= 0) {
        // A changed field is the catalog's to write from now on (issue #235); leaving a field as it was
        // keeps a sidecar property the catalog never read.
        if (metadata.iptc[iptcField] == *cleaned)
            return {};
        metadata.iptc[iptcField] = *cleaned;
        metadata.iptcUnread &= ~iptc::bit(iptcField);
        photo.metadata = metadata;
        saveMetadata(row);
        return {};
    }
    QString &target = field == "title"     ? metadata.title
                      : field == "caption" ? metadata.caption
                      : field == "creator" ? metadata.creator
                      : field == "copyright" ? metadata.copyright
                                             : metadata.captureOverride;
    if (target == *cleaned)
        return {};
    target = *cleaned;
    photo.metadata = metadata;
    MetadataParts parts;
    parts.history = false;
    parts.edited = true;
    m_catalog.enqueuePhoto(photo, parts);
    m_catalog.queueSave();
    // A capture-time override moves the photo in a capture date filter or order at once (issue #234).
    m_library.refreshFacts(row);
    if (row == m_library.selected())
        emit metadataChanged();
    return {};
}

int MetadataController::applyPreset(const MetadataPreset &preset, const QStringList &photoKeys) {
    if (!m_catalog.writable())
        return -1;
    int changed = 0;
    for (const auto &key : photoKeys) {
        if (key.isEmpty())
            continue;
        const int row = rowFor(key);
        if (row < 0)
            continue;
        PhotoMetadata metadata = m_library.photo(row).metadata;
        if (!applyMetadataPreset(metadata, preset))
            continue;
        m_library.photo(row).metadata = metadata;
        saveMetadata(row);
        ++changed;
    }
    return changed;
}

QStringList MetadataController::keywords() const {
    return m_library.selected() < 0 ? QStringList() : m_library.selectedPhoto().metadata.keywords;
}

namespace {
// The order loadCatalog returns keywords in: by key, in code point order as SQLite compares text.
void sortKeywords(QStringList &keywords) {
    std::sort(keywords.begin(), keywords.end(), [](const QString &left, const QString &right) {
        return keywordKey(left).toUcs4() < keywordKey(right).toUcs4();
    });
}

// Adds path and each of its parents to known, keeping a spelling already there.
void addKnownKeyword(QHash<QString, QString> &known, const QString &path) {
    // A known path came with its parents.
    if (known.contains(keywordKey(path)))
        return;
    known.insert(keywordKey(path), path);
    QStringList parts = keywordPathParts(path);
    while (!parts.isEmpty()) {
        const QString prefix = keywordPath(parts);
        if (!known.contains(keywordKey(prefix)))
            known.insert(keywordKey(prefix), prefix);
        parts.removeLast();
    }
}
}

QStringList orderedKeywords(const QStringList &keywords) {
    QStringList result;
    QSet<QString> keys;
    for (const auto &keyword : keywords) {
        const QString key = keywordKey(keyword);
        if (!keys.contains(key)) {
            keys.insert(key);
            result.append(keywordName(keyword));
        }
    }
    sortKeywords(result);
    return result;
}

QHash<QString, QString> knownKeywords(const PhotoLibrary &library) {
    QHash<QString, QString> known;
    for (const auto &keyword : library.keywordTree())
        addKnownKeyword(known, keyword.path);
    for (const auto &photo : library.photos()) {
        for (const auto &keyword : photo.metadata.keywords)
            addKnownKeyword(known, keyword);
    }
    return known;
}

QString spelledPath(const QString &path, const QHash<QString, QString> &known) {
    if (const auto whole = known.constFind(keywordKey(path)); whole != known.cend())
        return *whole;
    const QStringList parts = keywordPathParts(path);
    QStringList spelled;
    for (const auto &part : parts) {
        const QString prefix = keywordPath(spelled + QStringList{part});
        const auto found = known.constFind(keywordKey(prefix));
        spelled.append(found != known.cend() ? keywordLeaf(*found) : part);
    }
    return keywordPath(spelled);
}

QStringList spelledKeywords(const QStringList &keywords, QHash<QString, QString> &known, QStringList *newPaths) {
    QStringList result;
    for (const auto &keyword : keywords) {
        const bool isNew = !known.contains(keywordKey(keyword));
        const QString spelled = spelledPath(keyword, known);
        addKnownKeyword(known, spelled);
        if (isNew && keywordPathParts(spelled).size() > 1)
            newPaths->append(spelled);
        result.append(spelled);
    }
    // Two keywords can become one path here: a plain "A | B" is the nested "A|B".
    return orderedKeywords(result);
}

void addToKeywordTree(PhotoLibrary &library, const QStringList &paths) {
    // The tree is always in this order, so each path's place is found without going through all of it: an
    // import calls this for every batch.
    auto &tree = library.keywordTree();
    for (const auto &path : paths) {
        const QStringList parts = keywordPathParts(path);
        for (qsizetype count = 1; count <= parts.size(); ++count) {
            const QString prefix = count == parts.size() ? path : keywordPath(parts.mid(0, count));
            const QList<uint> key = keywordKey(prefix).toUcs4();
            const auto place = std::lower_bound(tree.cbegin(), tree.cend(), key,
                                                [](const CatalogKeyword &keyword, const QList<uint> &wanted) {
                return keywordKey(keyword.path).toUcs4() < wanted;
            });
            if (place == tree.cend() || keywordKey(place->path).toUcs4() != key)
                tree.insert(place, CatalogKeyword{prefix, {}});
        }
    }
}

void MetadataController::saveKeywords(int row, const QStringList &keywords) {
    auto &photo = m_library.photo(row);
    m_library.setKeywords(row, keywords);
    // The catalog removes top-level keywords nothing uses any more in the same save.
    pruneKeywordTree();
    MetadataParts parts;
    parts.history = false;
    parts.edited = true;
    m_catalog.enqueuePhoto(photo, parts);
    m_catalog.queueSave();
    if (row == m_library.selected())
        emit metadataChanged();
}

namespace {
// A keyword path the user may add: each part a keyword name without the separator. A top-level keyword
// stored before the tree whose name holds it is still found by that name.
bool isNewKeywordPath(const QString &path) {
    const QStringList parts = keywordPathParts(path);
    return std::all_of(parts.cbegin(), parts.cend(), isValidKeywordNodeName);
}

// The paths in comma-separated (or Arabic-comma-separated) text, as typed paths; nullopt when one
// isn't valid. A name holding the separator, as a suggestion offers it, is taken only when known.
std::optional<QStringList> typedKeywordPaths(const QString &text, const QHash<QString, QString> &known) {
    QStringList paths;
    static const QRegularExpression separator(QStringLiteral("[,\\x{060C}]"));
    for (const auto &part : text.split(separator)) {
        const QString path = keywordPathText(part);
        if (path.isEmpty())
            continue;
        if (!isNewKeywordPath(path) && !(path.startsWith(KeywordLiteralMark) && known.contains(keywordKey(path))))
            return std::nullopt;
        paths.append(path);
    }
    return paths;
}
} // namespace

void MetadataController::pruneKeywordTree() {
    QSet<QString> kept;
    for (const auto &photo : m_library.photos()) {
        for (const auto &keyword : photo.metadata.keywords)
            kept.insert(keywordKey(keyword));
    }
    for (const auto &set : m_library.keywordSets()) {
        for (const auto &keyword : set.keywords)
            kept.insert(keywordKey(keyword));
    }
    auto &tree = m_library.keywordTree();
    for (const auto &keyword : std::as_const(tree)) {
        if (!keyword.synonyms.isEmpty())
            kept.insert(keywordKey(keyword.path));
        if (keywordPathParts(keyword.path).size() > 1)
            kept.insert(keywordKey(keywordParent(keyword.path)));
    }
    tree.removeIf([&](const CatalogKeyword &keyword) {
        return keywordPathParts(keyword.path).size() == 1 && !kept.contains(keywordKey(keyword.path));
    });
}

void MetadataController::addKeywordPaths(int row, const QStringList &paths) {
    QStringList keywords = m_library.photo(row).metadata.keywords;
    QSet<QString> keys;
    for (const auto &keyword : std::as_const(keywords))
        keys.insert(keywordKey(keyword));
    // The spellings the library already uses, which the catalog would keep.
    const QHash<QString, QString> known = knownKeywords(m_library);
    bool added = false;
    for (const auto &path : paths) {
        const QString key = keywordKey(path);
        if (keys.contains(key))
            continue;
        keys.insert(key);
        const QString spelled = spelledPath(path, known);
        keywords.append(spelled);
        addToKeywordTree(m_library, {spelled});
        added = true;
    }
    if (!added)
        return;
    sortKeywords(keywords);
    saveKeywords(row, keywords);
}

QString MetadataController::addKeyword(const QString &text, const QString &photoKey) {
    const int row = rowFor(photoKey);
    if (row < 0)
        return QStringLiteral("missing");
    if (!m_catalog.writable())
        return QStringLiteral("readOnly");
    // A comma separates keywords, the Arabic comma (U+060C) too.
    const auto paths = typedKeywordPaths(withoutUnencodable(text), knownKeywords(m_library));
    if (!paths)
        return QStringLiteral("invalid");
    addKeywordPaths(row, *paths);
    return {};
}

QVariantList MetadataController::keywordTree() const {
    QHash<QString, QString> known = knownKeywords(m_library);
    QHash<QString, QStringList> synonyms;
    for (const auto &keyword : m_library.keywordTree()) {
        known.insert(keywordKey(keyword.path), keyword.path);
        synonyms.insert(keywordKey(keyword.path), keyword.synonyms);
    }
    QMap<QList<uint>, QString> ordered;
    for (auto it = known.cbegin(); it != known.cend(); ++it)
        ordered.insert(it.key().toUcs4(), it.value());
    QVariantList result;
    for (const auto &path : std::as_const(ordered)) {
        const QStringList parts = keywordPathParts(path);
        result.append(QVariantMap{{"path", path}, {"name", parts.constLast()},
                                  {"parent", keywordParent(path)}, {"depth", int(parts.size() - 1)},
                                  {"synonyms", synonyms.value(keywordKey(path))}});
    }
    return result;
}

QString MetadataController::createKeyword(const QString &path) {
    if (!m_catalog.writable())
        return QStringLiteral("readOnly");
    const QString typed = keywordPathText(withoutUnencodable(path));
    if (typed.isEmpty() || !isNewKeywordPath(typed))
        return QStringLiteral("invalid");
    const QString spelled = spelledPath(typed, knownKeywords(m_library));
    const auto &tree = m_library.keywordTree();
    if (std::any_of(tree.cbegin(), tree.cend(),
                    [&](const CatalogKeyword &keyword) { return keywordKey(keyword.path) == keywordKey(spelled); }))
        return {};
    addToKeywordTree(m_library, {spelled});
    m_catalog.enqueueKeywordChange({CatalogKeywordChange::Create, spelled, {}, {}});
    m_catalog.queueSave();
    emit metadataChanged();
    return {};
}

void MetadataController::replaceKeywordPaths(const QString &from, const QString &to) {
    const QString fromKey = keywordKey(from);
    const qsizetype count = keywordPathParts(from).size();
    const auto moved = [&](const QString &path) {
        const QString key = keywordKey(path);
        if (key != fromKey && !key.startsWith(fromKey + KeywordPathSeparator))
            return path;
        return keywordPath(keywordPathParts(to) + keywordPathParts(path).mid(count));
    };
    for (auto &keyword : m_library.keywordTree())
        keyword.path = moved(keyword.path);
    std::sort(m_library.keywordTree().begin(), m_library.keywordTree().end(),
              [](const CatalogKeyword &left, const CatalogKeyword &right) {
        return keywordKey(left.path).toUcs4() < keywordKey(right.path).toUcs4();
    });
    for (auto &set : m_library.keywordSets()) {
        for (auto &keyword : set.keywords)
            keyword = moved(keyword);
    }
    for (int row = 0; row < m_library.count(); ++row) {
        const QStringList &keywords = m_library.photo(row).metadata.keywords;
        QStringList changed;
        for (const auto &keyword : keywords)
            changed.append(moved(keyword));
        if (changed != keywords)
            m_library.setKeywords(row, orderedKeywords(changed));
    }
}

QString MetadataController::renameKeyword(const QString &path, const QString &name) {
    if (!m_catalog.writable())
        return QStringLiteral("readOnly");
    const auto known = knownKeywords(m_library);
    const auto found = known.constFind(keywordKey(keywordPathText(path)));
    if (found == known.cend())
        return QStringLiteral("missing");
    const QString from = *found;
    const QString newName = keywordName(withoutUnencodable(name));
    if (!isValidKeywordNodeName(newName))
        return QStringLiteral("invalid");
    const QString parent = keywordParent(from);
    const QString to = parent.isEmpty() ? newName : parent + KeywordPathSeparator + newName;
    if (to == from)
        return {};
    if (keywordKey(to) != keywordKey(from) && known.contains(keywordKey(to)))
        return QStringLiteral("taken");
    addToKeywordTree(m_library, {from});
    replaceKeywordPaths(from, to);
    // The catalog finds the keyword by its path as stored, before this change; queued photos take
    // their keywords from the library, as after it.
    m_catalog.enqueueKeywordChange({CatalogKeywordChange::Rename, from, newName, {}});
    m_catalog.queueSave();
    emit metadataChanged();
    return {};
}

QString MetadataController::moveKeyword(const QString &path, const QString &parent) {
    if (!m_catalog.writable())
        return QStringLiteral("readOnly");
    const auto known = knownKeywords(m_library);
    const auto found = known.constFind(keywordKey(keywordPathText(path)));
    if (found == known.cend())
        return QStringLiteral("missing");
    const QString from = *found;
    const QString target = keywordPathText(withoutUnencodable(parent));
    const QString name = keywordLeaf(from);
    // At the top level a name holding "|" stays marked as one name.
    QString to = keywordPath({name});
    QString spelledTarget;
    if (!target.isEmpty()) {
        spelledTarget = spelledPath(target, known);
        const QString targetKey = keywordKey(spelledTarget), fromKey = keywordKey(from);
        // Never under itself or one of its children; a name holding "|" can't sit under a parent.
        if (!isNewKeywordPath(spelledTarget) || !isValidKeywordNodeName(name) || targetKey == fromKey ||
            targetKey.startsWith(fromKey + KeywordPathSeparator))
            return QStringLiteral("invalid");
        to = spelledTarget + KeywordPathSeparator + name;
    }
    if (keywordKey(to) == keywordKey(from))
        return {};
    if (known.contains(keywordKey(to)))
        return QStringLiteral("taken");
    addToKeywordTree(m_library, {from});
    if (!spelledTarget.isEmpty())
        addToKeywordTree(m_library, {spelledTarget});
    replaceKeywordPaths(from, to);
    m_catalog.enqueueKeywordChange({CatalogKeywordChange::Move, from, spelledTarget, {}});
    m_catalog.queueSave();
    emit metadataChanged();
    return {};
}

QString MetadataController::setKeywordSynonyms(const QString &path, const QString &text) {
    if (!m_catalog.writable())
        return QStringLiteral("readOnly");
    const auto known = knownKeywords(m_library);
    const auto found = known.constFind(keywordKey(keywordPathText(path)));
    if (found == known.cend())
        return QStringLiteral("missing");
    QStringList synonyms;
    QSet<QString> keys;
    static const QRegularExpression separator(QStringLiteral("[,\\x{060C}]"));
    for (const auto &part : withoutUnencodable(text).split(separator)) {
        const QString name = keywordName(part);
        if (name.isEmpty() || keys.contains(keywordKey(name)))
            continue;
        if (!isValidKeyword(name))
            return QStringLiteral("invalid");
        keys.insert(keywordKey(name));
        synonyms.append(name);
    }
    addToKeywordTree(m_library, {*found});
    for (auto &keyword : m_library.keywordTree()) {
        if (keywordKey(keyword.path) != keywordKey(*found))
            continue;
        if (keyword.synonyms == synonyms)
            return {};
        keyword.synonyms = synonyms;
    }
    m_catalog.enqueueKeywordChange({CatalogKeywordChange::SetSynonyms, *found, {}, synonyms});
    m_catalog.queueSave();
    emit metadataChanged();
    return {};
}

QVariantList MetadataController::keywordSets() const {
    QVariantList result;
    for (const auto &set : m_library.keywordSets())
        result.append(QVariantMap{{"id", set.id}, {"name", set.name}, {"keywords", set.keywords}});
    return result;
}

QString MetadataController::createKeywordSet(const QString &name, const QString &keywords) {
    if (!m_catalog.writable())
        return QStringLiteral("readOnly");
    const QString trimmed = withoutUnencodable(name).trimmed();
    const auto known = knownKeywords(m_library);
    const auto paths = typedKeywordPaths(withoutUnencodable(keywords), known);
    if (!isValidKeywordSetName(trimmed) || !paths || paths->isEmpty())
        return QStringLiteral("invalid");
    CatalogKeywordSet set{QUuid::createUuid().toString(QUuid::WithoutBraces), trimmed, {}};
    QSet<QString> keys;
    for (const auto &path : *paths) {
        const QString spelled = spelledPath(path, known);
        if (keys.contains(keywordKey(spelled)))
            continue;
        keys.insert(keywordKey(spelled));
        set.keywords.append(spelled);
        addToKeywordTree(m_library, {spelled});
    }
    m_library.keywordSets().append(set);
    m_catalog.markKeywordSetsDirty();
    m_catalog.queueSave();
    emit metadataChanged();
    return set.id;
}

QString MetadataController::applyKeywordSet(const QString &id, const QString &photoKey) {
    const auto &sets = m_library.keywordSets();
    const auto set = std::find_if(sets.cbegin(), sets.cend(), [&](const CatalogKeywordSet &each) { return each.id == id; });
    if (set == sets.cend())
        return QStringLiteral("missing");
    const int row = rowFor(photoKey);
    if (row < 0)
        return QStringLiteral("missing");
    if (!m_catalog.writable())
        return QStringLiteral("readOnly");
    addKeywordPaths(row, set->keywords);
    return {};
}

QString MetadataController::removeKeyword(const QString &text, const QString &photoKey) {
    const int row = rowFor(photoKey);
    if (row < 0)
        return QStringLiteral("missing");
    if (!m_catalog.writable())
        return QStringLiteral("readOnly");
    const QString key = keywordKey(text);
    QStringList keywords = m_library.photo(row).metadata.keywords;
    if (keywords.removeIf([&](const QString &keyword) { return keywordKey(keyword) == key; }) == 0)
        return {};
    saveKeywords(row, keywords);
    return {};
}

QStringList MetadataController::keywordSuggestions(const QString &prefix) const {
    const QString start = keywordKey(prefix);
    QSet<QString> own;
    for (const auto &keyword : keywords())
        own.insert(keywordKey(keyword));
    QMap<QList<uint>, QString> found;
    const auto offer = [&](const QString &keyword) {
        const QString key = keywordKey(keyword);
        // A keyword in the tree is found by its path or its own name (issue #236).
        if ((key.startsWith(start) || keywordKey(keywordLeaf(keyword)).startsWith(start)) && !own.contains(key))
            found.insert(key.toUcs4(), keyword);
    };
    for (const auto &photo : m_library.photos()) {
        for (const auto &keyword : photo.metadata.keywords)
            offer(keyword);
    }
    for (const auto &keyword : m_library.keywordTree())
        offer(keyword.path);
    QStringList result;
    for (auto it = found.cbegin(); it != found.cend() && result.size() < MaxSuggestions; ++it)
        result.append(it.value());
    return result;
}

void MetadataController::saveMetadata(int row) {
    MetadataParts parts;
    parts.history = false;
    parts.edited = true;
    m_catalog.enqueuePhoto(m_library.photo(row), parts);
    m_catalog.queueSave();
    // A capture-time override moves the photo in a capture date filter or order (issue #234).
    m_library.refreshFacts(row);
    if (row == m_library.selected())
        emit metadataChanged();
}

QString MetadataController::writeSidecar(const QString &photoKey) { return write(photoKey, false); }

QString MetadataController::overwriteSidecar(const QString &photoKey) { return write(photoKey, true); }

QString MetadataController::confirmLanguageClear(const QString &photoKey, const QStringList &languages,
                                                 const QString &sha256) {
    if (languages.isEmpty() || sha256.isEmpty())
        return QStringLiteral("failed");
    return write(photoKey, true, languages, sha256);
}

QString MetadataController::write(const QString &photoKey, bool overwrite, const QStringList &approvedClears,
                                  const QString &confirmedHash) {
    const int row = rowFor(photoKey);
    if (row < 0)
        return QStringLiteral("missing");
    // The new stamp must be saved, or the next write would see Photo Lab's own file as a conflict.
    if (!m_catalog.writable())
        return QStringLiteral("readOnly");
    if (m_writing)
        return QStringLiteral("busy");
    const auto &photo = m_library.photo(row);
    // A sidecar belongs to the file, which a virtual copy shares with its original (issue #16).
    if (!photo.copyOf.isEmpty())
        return QStringLiteral("virtualCopy");
    // An offline original's folder may be an empty mount point; nothing is written there.
    if (photo.missing || !QFileInfo(photo.path).isFile())
        return QStringLiteral("offline");
    const QString expected =
        overwrite && photo.sidecarConflict ? photo.sidecarConflictSha256 : photo.metadata.sidecarSha256;
    if (!approvedClears.isEmpty() && expected != confirmedHash)
        return QStringLiteral("failed");
    // One write at a time; the catalog's transfer gate keeps a restore or backup out until the
    // result is recorded.
    setWriting(true);
    auto *watcher = new QFutureWatcher<SidecarWrite>(this);
    auto eventLock = std::make_shared<QEventLoopLocker>();
    connect(watcher, &QFutureWatcherBase::finished, this,
            [this, watcher, eventLock, generation = m_library.generation(), key = MetadataController::photoKey(photo), id = photo.id,
             path = photo.path] {
                const SidecarWrite result = watcher->result();
                watcher->deleteLater();
                const QString outcome = applyWrite(generation, id, path, result);
                setWriting(false);
                emit sidecarWriteFinished(key, outcome, result.otherLanguages,
                                          result.otherLanguages.isEmpty() ? QString() : result.sha256);
            });
    // The metadata as it is now: an edit made during the write is written next time.
    watcher->setFuture(QtConcurrent::run([path = photo.path, metadata = photo.metadata, expected, approvedClears] {
        return writeSidecarFile(path, metadata, expected, approvedClears);
    }));
    return QStringLiteral("started");
}

void MetadataController::setWriting(bool writing) {
    m_writing = writing;
    emit writingChanged();
}

QString MetadataController::applyWrite(int generation, const QString &id, const QString &path,
                                       const SidecarWrite &result) {
    // The photo, by identity, in the library the write started in.
    int row = -1;
    if (generation == m_library.generation()) {
        const auto &photos = m_library.photos();
        const auto found = std::find_if(photos.cbegin(), photos.cend(), [&](const PhotoLibrary::Photo &photo) {
            return photo.id == id && photo.path == path;
        });
        if (found != photos.cend())
            row = int(found - photos.cbegin());
    }
    if (row < 0)
        return QStringLiteral("missing");
    // The catalog is still writable: the transfer gate keeps restores out while writing() is true,
    // and a load error is set only by opening or restoring.
    auto &photo = m_library.photo(row);
    switch (result.status) {
    case SidecarWrite::Written:
        photo.metadata.sidecarSha256 = result.sha256;
        photo.metadata.sidecarSize = result.size;
        photo.metadata.sidecarMtimeNs = result.mtimeNs;
        photo.sidecarState = PhotoLibrary::SidecarWritten;
        photo.sidecarName = result.name;
        photo.sidecarConflict = false;
        photo.sidecarConflictSha256.clear();
        saveMetadata(row);
        return {};
    case SidecarWrite::Conflict:
        photo.sidecarConflict = true;
        photo.sidecarConflictSha256 = result.sha256;
        photo.sidecarName = result.name;
        if (row == m_library.selected())
            emit metadataChanged();
        return QStringLiteral("conflict");
    case SidecarWrite::OtherLanguages:
        return QStringLiteral("otherLanguages");
    case SidecarWrite::Refused:
        // Overwriting can't help: the file is refused whatever its bytes.
        if (photo.sidecarConflict) {
            photo.sidecarConflict = false;
            photo.sidecarConflictSha256.clear();
            if (row == m_library.selected())
                emit metadataChanged();
        }
        return result.reason;
    case SidecarWrite::Failed:
        break;
    }
    return QStringLiteral("failed");
}

QString MetadataController::loadSidecar(const QString &photoKey) {
    const int row = rowFor(photoKey);
    if (row < 0)
        return QStringLiteral("missing");
    if (!m_catalog.writable())
        return QStringLiteral("readOnly");
    // A running write would record a stamp for a file this load didn't read.
    if (m_writing)
        return QStringLiteral("busy");
    auto &photo = m_library.photo(row);
    if (!photo.copyOf.isEmpty())
        return QStringLiteral("virtualCopy");
    SidecarFinder finder;
    const SidecarImport found =
        finder.read(photo.path, photo.source ? photo.source->capturedAt : QString(), true);
    if (found.state == SidecarImport::None)
        return QStringLiteral("none");
    if (found.state == SidecarImport::Unreadable)
        return QStringLiteral("unreadable");
    PhotoMetadata metadata = found.metadata;
    // Keywords in the spelling the library already uses, as the catalog would store them.
    QHash<QString, QString> known = knownKeywords(m_library);
    QStringList newPaths;
    metadata.keywords = spelledKeywords(metadata.keywords, known, &newPaths);
    addToKeywordTree(m_library, newPaths);
    photo.metadata = metadata;
    photo.sidecarState = PhotoLibrary::SidecarRead;
    photo.sidecarName = found.name;
    photo.sidecarConflict = false;
    photo.sidecarConflictSha256.clear();
    // Updates the photo model too, so a keyword rule follows the loaded keywords.
    m_library.setKeywords(row, photo.metadata.keywords);
    saveMetadata(row);
    return {};
}

void MetadataController::transferFinished() {
    const auto unsaved = std::exchange(m_unsaved, {});
    if (!m_catalog.writable())
        return;
    bool queued = false;
    for (const auto &request : unsaved) {
        // A restore replaced the library: its photos keep the restored records, or none, and are
        // read again when they next load.
        const int row = rowOf(request);
        if (row < 0)
            continue;
        const auto &photo = m_library.photo(row);
        if (photo.id != request.id || !photo.source)
            continue;
        MetadataParts parts;
    parts.history = false;
        parts.source = true;
        m_catalog.enqueuePhoto(photo, parts);
        queued = true;
    }
    if (queued)
        m_catalog.queueSave();
}

int MetadataController::rowOf(const Request &request) const {
    if (request.generation != m_library.photosGeneration())
        return -1;
    const int row = m_library.rowForKey(request.id.isEmpty() ? request.path : request.id);
    return m_library.contains(row) ? row : -1;
}

void MetadataController::originalLoaded(int row) {
    if (!m_library.contains(row) || m_library.photo(row).source)
        return;
    const auto &photo = m_library.photo(row);
    const Request request{m_library.photosGeneration(), photo.id, photo.path};
    if (m_reading)
        m_pending = request;
    else
        startRead(request);
}

void MetadataController::readMissingSources(const QStringList &keys) {
    // Photos tried in an earlier catalog may be tried again in this one.
    if (m_triedGeneration != m_library.photosGeneration()) {
        m_tried.clear();
        m_triedGeneration = m_library.photosGeneration();
    }
    m_queue.clear();
    for (const auto &key : keys) {
        const int row = m_library.rowForKey(key);
        if (!m_library.contains(row))
            continue;
        const auto &photo = m_library.photo(row);
        if (photo.source || m_tried.contains(photo.key()))
            continue;
        m_queue.append(Request{m_library.photosGeneration(), photo.id, photo.path, true});
    }
    if (!m_reading && !m_applying)
        startNext();
}

void MetadataController::startNext() {
    // A photo whose original just loaded comes first; then the background reads, in library order.
    if (const auto next = std::exchange(m_pending, std::nullopt)) {
        if (const int row = rowOf(*next);
            row >= 0 && !m_library.photo(row).source && m_library.photo(row).path == next->path) {
            startRead(*next);
            return;
        }
    }
    while (!m_queue.isEmpty()) {
        const Request next = m_queue.takeFirst();
        const int row = rowOf(next);
        if (row >= 0 && !m_library.photo(row).source && m_library.photo(row).path == next.path &&
            !m_tried.contains(m_library.photo(row).key())) {
            m_tried.insert(m_library.photo(row).key());
            startRead(next);
            return;
        }
    }
}

void MetadataController::startRead(const Request &request) {
    m_reading = true;
    auto *watcher = new QFutureWatcher<std::optional<SourceMetadataRecord>>(this);
    auto eventLock = std::make_shared<QEventLoopLocker>();
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, eventLock, request] {
        const auto record = watcher->result();
        watcher->deleteLater();
        m_reading = false;
        // A source arriving can change what a library filter reports unread, which asks for more reads;
        // they start below, after this one is applied.
        m_applying = true;
        // Drop a result from an earlier catalog, for a moved original, or for a photo whose
        // record arrived another way meanwhile.
        // The photo is found by its key: a remove or its undo meanwhile may have moved its row.
        if (const int row = record ? rowOf(request) : -1; row >= 0) {
            auto &photo = m_library.photo(row);
            if (photo.id == request.id && photo.path == request.path && !photo.source) {
                photo.source = *record;
                // Applied here, on the GUI thread, and saved through the session's queue like any other
                // change, so a background read never writes the catalog itself or races a save.
                if (m_catalog.writable()) {
                    MetadataParts parts;
                    parts.history = false;
                    parts.source = true;
                    m_catalog.enqueuePhoto(photo, parts);
                    m_catalog.queueSave();
                } else if (m_catalog.transfer()) {
                    // Nothing is queued during a transfer, or a restore would receive it. It is
                    // saved once the transfer ends, if the catalog wasn't replaced.
                    m_unsaved.append(request);
                }
                // A metadata filter or the capture-time order now places the photo (issue #234).
                m_library.refreshFacts(row);
                if (row == m_library.selected())
                    emit metadataChanged();
            }
        }
        m_applying = false;
        startNext();
    });
    // A background read first checks that the file is still the cataloged original, as loading it would;
    // one that is missing or changed is left unread.
    watcher->setFuture(QtConcurrent::run([path = request.path, verify = request.verify, catalog = m_catalog.path(),
                                          id = request.id]() -> std::optional<SourceMetadataRecord> {
        QFileInfo before(path);
        before.stat();
        if (verify && (!before.isFile() ||
                       (!catalog.isEmpty() && !id.isEmpty() &&
                        !sourceMatches(catalog, id, readOfflinePreview(catalog, id, false), before))))
            return std::nullopt;
        auto record = readSourceRecord(path);
        // A file rewritten during the read may no longer be the verified original.
        if (!sameFileVersion(before, QFileInfo(path)))
            return std::nullopt;
        return record;
    }));
}
