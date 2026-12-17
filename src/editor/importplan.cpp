#include "importplan.h"

#include "catalog.h"
#include "importcopy.h"
#include "metadatacontroller.h"
#include "sidecarimport.h"

#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>

QString importDateFolder(const QString &capturedAt) {
    static const QRegularExpression pattern("^(\\d{4})-(\\d{2})-(\\d{2})T");
    const auto match = pattern.match(capturedAt);
    if (!match.hasMatch())
        return QStringLiteral("undated");
    return match.captured(1) + '/' + match.captured(1) + '-' + match.captured(2) + '-' + match.captured(3);
}

CopySource readCopySource(const QString &path, const std::optional<MetadataPreset> &metadataPreset) {
    CopySource source;
    source.path = path;
    const QFileInfo info(path);
    source.fields.name = info.completeBaseName();
    const SourceMetadataRecord record = readSourceRecord(path);
    source.fields.capturedAt = record.capturedAt;
    // The title the new photo gets: its sidecar's, then the metadata preset's, as the import applies them.
    SidecarFinder sidecars;
    const SidecarImport sidecar = sidecars.read(path, record.capturedAt, false);
    PhotoMetadata metadata = sidecar.state == SidecarImport::Read ? sidecar.metadata : PhotoMetadata{};
    if (metadataPreset)
        applyMetadataPreset(metadata, *metadataPreset);
    source.fields.title = metadata.title;
    return source;
}

QString plannedCopyPath(const QString &destination, const CopyNaming &naming, const CopySource &source,
                        const QSet<QString> &reserved) {
    if (!naming.isValid())
        return {};
    const QFileInfo original(source.path);
    const QString folder = naming.dateFolders
        ? QDir(destination).filePath(importDateFolder(source.fields.capturedAt)) : destination;
    // The original's suffix, as it is spelled: a copy stays the same kind of file.
    const QString suffix = original.suffix();
    if (!naming.nameTemplate.isEmpty())
        return availableExportPath(folder, naming.nameTemplate, source.fields, suffix, reserved);
    const QDir dir(folder);
    const QString extension = suffix.isEmpty() ? QString{} : "." + suffix;
    for (int attempt = 1; attempt <= 9999; ++attempt) {
        const QString name = attempt == 1 ? naming.prefix + original.fileName()
                                          : naming.prefix + original.completeBaseName() +
                                                QString(" (%1)").arg(attempt) + extension;
        const QString path = dir.filePath(name);
        const QFileInfo info(path);
        if (!info.exists() && !info.isSymLink() && !reserved.contains(importPathKey(QDir::cleanPath(path))))
            return path;
    }
    return {};
}

QStringList planCopyPaths(const QList<CopySource> &sources, const QString &destination, const CopyNaming &naming,
                          QSet<QString> &reserved) {
    QStringList paths;
    paths.reserve(sources.size());
    for (const auto &source : sources) {
        const QString path = plannedCopyPath(destination, naming, source, reserved);
        if (!path.isEmpty())
            reserved.insert(importPathKey(QDir::cleanPath(path)));
        paths.append(path);
    }
    return paths;
}
