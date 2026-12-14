#include "metadatacontroller.h"

#include <QEventLoopLocker>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QHash>
#include <QMap>
#include <QMutex>
#include <QRegularExpression>
#include <QSet>
#include <QtConcurrentRun>
#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>

#include "catalogsession.h"
#include "importcopy.h"
#include "metadata/metadata.h"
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
    return {{"photo", photoKey(photo)}, {"title", metadata.title}, {"caption", metadata.caption}, {"creator", metadata.creator},
            {"copyright", metadata.copyright}, {"captureOverride", metadata.captureOverride},
            {"keywords", metadata.keywords}, {"sidecar", sidecar}, {"sidecarName", photo.sidecarName}};
}

QVariantMap MetadataController::sourceMetadata() const {
    if (m_library.selected() < 0 || !m_library.selectedPhoto().source)
        return {{"cached", false}};
    const auto &source = *m_library.selectedPhoto().source;
    QString camera = source.model;
    // Many cameras repeat the make in the model ("Canon" and "Canon EOS R5").
    if (!source.make.isEmpty() && !camera.startsWith(source.make, Qt::CaseInsensitive))
        camera = QStringList{source.make, camera}.join(' ').trimmed();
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
    if (field == "caption") {
        QString text = withoutUnencodable(value);
        text.replace("\r\n", "\n").replace('\r', '\n');
        // Line breaks and tabs stay; other control characters are removed.
        text.removeIf([](QChar c) { return c.category() == QChar::Other_Control && c != '\n' && c != '\t'; });
        return limited(text.trimmed(), MaxCaptionLength);
    }
    if (field == "title" || field == "creator" || field == "copyright") {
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
    if (row == m_library.selected())
        emit metadataChanged();
    return {};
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

void MetadataController::saveKeywords(int row, const QStringList &keywords) {
    auto &photo = m_library.photo(row);
    m_library.setKeywords(row, keywords);
    MetadataParts parts;
    parts.history = false;
    parts.edited = true;
    m_catalog.enqueuePhoto(photo, parts);
    m_catalog.queueSave();
    if (row == m_library.selected())
        emit metadataChanged();
}

QString MetadataController::addKeyword(const QString &text, const QString &photoKey) {
    const int row = rowFor(photoKey);
    if (row < 0)
        return QStringLiteral("missing");
    if (!m_catalog.writable())
        return QStringLiteral("readOnly");
    QStringList names;
    // A comma separates keywords, the Arabic comma (U+060C) too.
    static const QRegularExpression separator(QStringLiteral("[,\\x{060C}]"));
    for (const auto &part : withoutUnencodable(text).split(separator)) {
        const QString name = keywordName(part);
        if (name.isEmpty())
            continue;
        if (!isValidKeyword(name))
            return QStringLiteral("invalid");
        names.append(name);
    }
    QStringList keywords = m_library.photo(row).metadata.keywords;
    QSet<QString> keys;
    for (const auto &keyword : std::as_const(keywords))
        keys.insert(keywordKey(keyword));
    // The spellings the library already uses, which the catalog would keep.
    QHash<QString, QString> spellings;
    for (const auto &photo : m_library.photos()) {
        for (const auto &keyword : photo.metadata.keywords)
            spellings.insert(keywordKey(keyword), keyword);
    }
    bool added = false;
    for (const auto &name : std::as_const(names)) {
        const QString key = keywordKey(name);
        if (keys.contains(key))
            continue;
        keys.insert(key);
        keywords.append(spellings.value(key, name));
        added = true;
    }
    if (!added)
        return {};
    sortKeywords(keywords);
    saveKeywords(row, keywords);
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
    for (const auto &photo : m_library.photos()) {
        for (const auto &keyword : photo.metadata.keywords) {
            const QString key = keywordKey(keyword);
            if (key.startsWith(start) && !own.contains(key))
                found.insert(key.toUcs4(), keyword);
        }
    }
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
    if (row == m_library.selected())
        emit metadataChanged();
}

QString MetadataController::writeSidecar(const QString &photoKey) { return write(photoKey, false); }

QString MetadataController::overwriteSidecar(const QString &photoKey) { return write(photoKey, true); }

QString MetadataController::write(const QString &photoKey, bool overwrite) {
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
                emit sidecarWriteFinished(key, outcome);
            });
    // The metadata as it is now: an edit made during the write is written next time.
    watcher->setFuture(QtConcurrent::run([path = photo.path, metadata = photo.metadata, expected] {
        return writeSidecarFile(path, metadata, expected);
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
    QHash<QString, QString> spellings;
    for (const auto &other : m_library.photos()) {
        for (const auto &keyword : other.metadata.keywords)
            spellings.insert(keywordKey(keyword), keyword);
    }
    QStringList keywords;
    for (const auto &keyword : std::as_const(metadata.keywords))
        keywords.append(spellings.value(keywordKey(keyword), keyword));
    metadata.keywords = orderedKeywords(keywords);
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
        if (request.generation != m_library.generation() || !m_library.contains(request.row))
            continue;
        const auto &photo = m_library.photo(request.row);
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

void MetadataController::originalLoaded(int row) {
    if (!m_library.contains(row) || m_library.photo(row).source)
        return;
    const auto &photo = m_library.photo(row);
    const Request request{m_library.generation(), row, photo.id, photo.path};
    if (m_reading)
        m_pending = request;
    else
        startRead(request);
}

void MetadataController::startRead(const Request &request) {
    m_reading = true;
    auto *watcher = new QFutureWatcher<std::optional<SourceMetadataRecord>>(this);
    auto eventLock = std::make_shared<QEventLoopLocker>();
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, eventLock, request] {
        const auto record = watcher->result();
        watcher->deleteLater();
        m_reading = false;
        // Drop a result from an earlier catalog, for a moved original, or for a photo whose
        // record arrived another way meanwhile.
        if (record && request.generation == m_library.generation() && m_library.contains(request.row)) {
            auto &photo = m_library.photo(request.row);
            if (photo.id == request.id && photo.path == request.path && !photo.source) {
                photo.source = *record;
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
                if (request.row == m_library.selected())
                    emit metadataChanged();
            }
        }
        if (const auto next = std::exchange(m_pending, std::nullopt)) {
            if (next->generation == m_library.generation() && m_library.contains(next->row) &&
                !m_library.photo(next->row).source && m_library.photo(next->row).path == next->path)
                startRead(*next);
        }
    });
    watcher->setFuture(QtConcurrent::run([path = request.path]() -> std::optional<SourceMetadataRecord> {
        QFileInfo before(path);
        before.stat();
        auto record = readSourceRecord(path);
        // A file rewritten during the read may no longer be the verified original.
        if (!sameFileVersion(before, QFileInfo(path)))
            return std::nullopt;
        return record;
    }));
}
