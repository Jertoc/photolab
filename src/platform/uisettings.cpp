#include "uisettings.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>
#include <algorithm>
#include <optional>

namespace {
constexpr int fileVersion = 1;
// Far more than a few settings; a larger file isn't a settings file.
constexpr qint64 maximumFileBytes = 1024 * 1024;
const QString versionKey = QStringLiteral("version");
const QString followKey = QStringLiteral("followOmarchyTheme");
const QString reduceMotionKey = QStringLiteral("reduceMotion");
const QString workspaceKey = QStringLiteral("workspace");
const QString sectionsKey = QStringLiteral("sections");
const QString openKey = QStringLiteral("open");

// A panel's object in the file: its key, the key of its size, and the size's limits.
struct PanelEntry {
    QString key, sizeKey;
    PanelSettings WorkspaceSettings::*panel;
    PanelLimits limits;
};
const QList<PanelEntry> &panelEntries() {
    static const QList<PanelEntry> entries{
        {"developLeft", "width", &WorkspaceSettings::developLeft, WorkspaceSettings::leftLimits},
        {"developRight", "width", &WorkspaceSettings::developRight, WorkspaceSettings::rightLimits},
        {"libraryLeft", "width", &WorkspaceSettings::libraryLeft, WorkspaceSettings::leftLimits},
        {"filmstrip", "height", &WorkspaceSettings::filmstrip, WorkspaceSettings::filmstripLimits},
    };
    return entries;
}

bool isObjectOrMissing(const QJsonValue &value) { return value.isUndefined() || value.isObject(); }
bool isBoolOrMissing(const QJsonValue &value) { return value.isUndefined() || value.isBool(); }

// The layout in the file, or nullopt where one of its values isn't of its kind. What is missing keeps
// its default, and a size out of its limits is brought within them.
std::optional<WorkspaceSettings> readWorkspace(const QJsonObject &root) {
    WorkspaceSettings workspace;
    if (!isObjectOrMissing(root.value(workspaceKey)))
        return std::nullopt;
    const auto stored = root.value(workspaceKey).toObject();
    for (const auto &entry : panelEntries()) {
        const auto value = stored.value(entry.key);
        const auto open = value.toObject().value(openKey), size = value.toObject().value(entry.sizeKey);
        if (!isObjectOrMissing(value) || !isBoolOrMissing(open) || !(size.isUndefined() || size.isDouble()))
            return std::nullopt;
        auto &panel = workspace.*entry.panel;
        panel.open = open.toBool(panel.open);
        // Limited as a double, so a huge number can't wrap.
        panel.size = int(std::clamp(size.toDouble(panel.size), double(entry.limits.minimum),
                                    double(entry.limits.maximum)));
    }
    const auto sections = stored.value(sectionsKey);
    if (!isObjectOrMissing(sections))
        return std::nullopt;
    for (auto it = workspace.sections.begin(); it != workspace.sections.end(); ++it) {
        const auto open = sections.toObject().value(it.key());
        if (!isBoolOrMissing(open))
            return std::nullopt;
        it.value() = open.toBool(it.value());
    }
    return workspace;
}

// The file's JSON: the empty settings when there is no file, or nullopt when there is one this version
// can't use.
std::optional<QJsonObject> readFile(const QString &path) {
    const QFileInfo info(path);
    if (!info.exists() && !info.isSymLink())
        return QJsonObject{{versionKey, fileVersion}};
    QFile file(path);
    if (!info.isFile() || file.size() > maximumFileBytes || !file.open(QIODevice::ReadOnly))
        return std::nullopt;
    QJsonParseError parse;
    const auto document = QJsonDocument::fromJson(file.readAll(), &parse);
    if (parse.error != QJsonParseError::NoError || !document.isObject())
        return std::nullopt;
    const auto root = document.object();
    if (root.value(versionKey).toInt(-1) != fileVersion || !isBoolOrMissing(root.value(followKey))
        || !isBoolOrMissing(root.value(reduceMotionKey)) || !readWorkspace(root))
        return std::nullopt;
    return root;
}
} // namespace

UiSettings::UiSettings(const QString &path) : m_path(path) {
    if (const auto root = readFile(path)) {
        m_followOmarchyTheme = root->value(followKey).toBool(false);
        m_reduceMotion = root->value(reduceMotionKey).toBool(false);
        m_workspace = *readWorkspace(*root);
    }
}

QString UiSettings::defaultPath() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/photolab/ui-settings.json";
}

bool UiSettings::setFollowOmarchyTheme(bool follow) {
    m_followOmarchyTheme = follow;
    return store(followKey, follow);
}

bool UiSettings::setReduceMotion(bool reduce) {
    m_reduceMotion = reduce;
    return store(reduceMotionKey, reduce);
}

bool UiSettings::store(const QString &key, bool value) const {
    // Read again, so that only this setting changes in the file as it is now.
    auto root = readFile(m_path);
    if (!root)
        return false;
    root->insert(key, value);
    return write(*root);
}

bool UiSettings::setWorkspace(const WorkspaceSettings &workspace) {
    m_workspace = workspace;
    auto root = readFile(m_path);
    if (!root)
        return false;
    // Set key by key, at every level, so what this version doesn't know stays.
    auto stored = root->value(workspaceKey).toObject();
    for (const auto &entry : panelEntries()) {
        auto panel = stored.value(entry.key).toObject();
        panel.insert(openKey, (workspace.*entry.panel).open);
        panel.insert(entry.sizeKey, (workspace.*entry.panel).size);
        stored.insert(entry.key, panel);
    }
    auto sections = stored.value(sectionsKey).toObject();
    for (auto it = workspace.sections.begin(); it != workspace.sections.end(); ++it)
        sections.insert(it.key(), it.value());
    stored.insert(sectionsKey, sections);
    root->insert(workspaceKey, stored);
    return write(*root);
}

bool UiSettings::write(const QJsonObject &root) const {
    if (!QDir().mkpath(QFileInfo(m_path).absolutePath()))
        return false;
    QSaveFile file(m_path);
    return file.open(QIODevice::WriteOnly) && file.write(QJsonDocument(root).toJson()) >= 0 && file.commit();
}
