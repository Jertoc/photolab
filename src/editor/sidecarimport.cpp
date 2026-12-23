#include "sidecarimport.h"

#include <QDir>
#include <QFileInfo>

#include <algorithm>
#include <cstdlib>

#include "metadata/metadata.h"
#include "metadatacontroller.h"

namespace {
// The sidecar's keywords as the catalog holds them (issue #233): every entry of Lightroom's hierarchy at
// its path, and the plain keywords of dc:subject. Lightroom also lists a nested keyword's parts as plain
// ones, so a plain keyword that is a part of a nested one is left out.
QStringList sidecarKeywords(const SidecarRead &sidecar) {
    QStringList nested;
    QSet<QString> nestedParts;
    for (const auto &path : sidecar.hierarchy) {
        if (!isValidKeywordPath(path))
            continue;
        nested.append(path);
        const QStringList parts = keywordPathParts(path);
        if (parts.size() < 2)
            continue;
        for (const auto &part : parts)
            nestedParts.insert(keywordKey(part));
    }
    QStringList keywords;
    for (const auto &keyword : sidecar.keywords) {
        if (isValidKeyword(keyword) && !nestedParts.contains(keywordKey(keyword)))
            keywords.append(keyword);
    }
    return orderedKeywords(keywords + nested);
}
}

QStringList SidecarFinder::candidates(const QString &photoPath) {
    const QFileInfo photo(photoPath);
    const QString folder = photo.absolutePath();
    auto listing = m_listings.find(folder);
    if (listing == m_listings.end()) {
        // Files, symlinks, and special files, but not folders: a folder named like a sidecar is
        // no sidecar. Symlinks are listed so that one is reported rather than skipped silently.
        const auto names = QDir(folder).entryList(QDir::Files | QDir::System | QDir::Hidden | QDir::NoDotAndDotDot);
        listing = m_listings.insert(folder, QSet<QString>(names.cbegin(), names.cend()));
    }
    QStringList result;
    for (const QString &name : {photo.completeBaseName() + ".xmp", photo.fileName() + ".xmp"}) {
        if (listing->contains(name) && !result.contains(name))
            result.append(name);
    }
    return result;
}

SidecarImport SidecarFinder::read(const QString &photoPath, const QString &sourceCapturedAt, bool recordStamp) {
    SidecarImport result;
    const QStringList names = candidates(photoPath);
    if (names.isEmpty())
        return result;
    const QDir folder = QFileInfo(photoPath).absoluteDir();
    result.name = names.first();
    const SidecarRead sidecar = readSidecar(folder.filePath(result.name));
    if (names.size() > 1 && !sidecar.sha256.isEmpty()) {
        const QString other = readSidecar(folder.filePath(names[1])).sha256;
        result.differing = !other.isEmpty() && other != sidecar.sha256;
    }
    if (!sidecar.readOk) {
        result.state = SidecarImport::Unreadable;
        result.error = sidecar.error;
        return result;
    }
    result.state = SidecarImport::Read;
    // A reject (-1) is another app's flag, not a star rating, and sets no flag here.
    result.rating = std::max(sidecar.rating.value_or(0), 0);
    PhotoMetadata &metadata = result.metadata;
    // The reader already applies the limits; the controller's rules are applied again so that a
    // seeded value is always one an edit could have stored.
    metadata.title = MetadataController::cleanedValue("title", sidecar.title).value_or(QString());
    metadata.caption = MetadataController::cleanedValue("caption", sidecar.caption).value_or(QString());
    metadata.creator = MetadataController::cleanedValue("creator", sidecar.creator).value_or(QString());
    metadata.copyright = MetadataController::cleanedValue("copyright", sidecar.copyright).value_or(QString());
    // Every IPTC field is read, so the catalog owns them all (issue #235).
    metadata.iptcUnread = 0;
    for (int field = 0; field < iptc::FieldCount; ++field)
        metadata.iptc[field] =
            MetadataController::cleanedValue(QLatin1String(iptc::fields[field].key), sidecar.iptc[field]).value_or(QString());
    metadata.keywords = sidecarKeywords(sidecar);
    // A sidecar date that names the file's own capture second adds nothing; one that differs, for
    // example a time corrected in another app, becomes the override, with its offset if stated.
    if (!sidecar.capturedAt.isEmpty() && sidecar.capturedAt.left(19) != sourceCapturedAt.left(19)) {
        QString text = sidecar.capturedAt;
        if (sidecar.utcOffsetMinutes) {
            const int minutes = *sidecar.utcOffsetMinutes;
            text += QString::asprintf("%c%02d:%02d", minutes < 0 ? '-' : '+', std::abs(minutes) / 60,
                                      std::abs(minutes) % 60);
        }
        if (isValidCaptureOverride(text))
            metadata.captureOverride = text;
    }
    if (recordStamp) {
        metadata.sidecarSha256 = sidecar.sha256;
        metadata.sidecarSize = sidecar.size;
        metadata.sidecarMtimeNs = sidecar.mtimeNs;
    }
    return result;
}
