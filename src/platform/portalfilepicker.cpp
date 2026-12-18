// Adapted from Omacut (https://github.com/omacom/omacut), under the MIT license.
#include "portalfilepicker.h"
#include "imaging/photo_io.h"

#include <QDBusConnection>
#include <QDBusArgument>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusObjectPath>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDir>
#include <QFileInfo>
#include <QRandomGenerator>
#include <QStandardPaths>

namespace {
struct PortalFilterRule {
    uint type;
    QString pattern;
};

using PortalFilterRules = QList<PortalFilterRule>;

struct PortalFileFilter {
    QString name;
    PortalFilterRules rules;
};

using PortalFileFilters = QList<PortalFileFilter>;

QDBusArgument &operator<<(QDBusArgument &argument, const PortalFilterRule &rule) {
    argument.beginStructure();
    argument << rule.type << rule.pattern;
    argument.endStructure();
    return argument;
}

const QDBusArgument &operator>>(const QDBusArgument &argument, PortalFilterRule &rule) {
    argument.beginStructure();
    argument >> rule.type >> rule.pattern;
    argument.endStructure();
    return argument;
}

QDBusArgument &operator<<(QDBusArgument &argument, const PortalFileFilter &filter) {
    argument.beginStructure();
    argument << filter.name << filter.rules;
    argument.endStructure();
    return argument;
}

const QDBusArgument &operator>>(const QDBusArgument &argument, PortalFileFilter &filter) {
    argument.beginStructure();
    argument >> filter.name >> filter.rules;
    argument.endStructure();
    return argument;
}

void registerPortalFilterTypes() {
    static const bool registered = [] {
        qDBusRegisterMetaType<PortalFilterRule>();
        qDBusRegisterMetaType<PortalFilterRules>();
        qDBusRegisterMetaType<PortalFileFilter>();
        qDBusRegisterMetaType<PortalFileFilters>();
        return true;
    }();
    Q_UNUSED(registered);
}

PortalFileFilters photoFilters() {
    PortalFilterRules rules{{1, QStringLiteral("image/*")}, {0, QStringLiteral("*.[aA][vV][iI][fF]")}};
    for (const auto &extension : rawPhotoExtensions()) {
        // Match every letter in either case, so DSC.NeF and dsc.NEF both appear.
        QString glob = QStringLiteral("*.");
        for (const QChar letter : extension)
            glob += letter.isLetter() ? QStringLiteral("[%1%2]").arg(letter, letter.toUpper()) : QString(letter);
        rules.append({0, glob});
    }
    return {{PortalFilePicker::tr("Photos"), rules},
            {PortalFilePicker::tr("All files"), {{0, QStringLiteral("*")}}}};
}

PortalFileFilters catalogFilters() {
    return {{PortalFilePicker::tr("Photo Lab catalog backups"),
             {{0, QStringLiteral("*.[sS][qQ][lL][iI][tT][eE]3")},
              {0, QStringLiteral("*.[sS][qQ][lL][iI][tT][eE]")}}},
            {PortalFilePicker::tr("All files"), {{0, QStringLiteral("*")}}}};
}

PortalFileFilters presetFilters() {
    return {{PortalFilePicker::tr("Photo Lab edit presets"), {{0, QStringLiteral("*.[jJ][sS][oO][nN]")}}},
            {PortalFilePicker::tr("All files"), {{0, QStringLiteral("*")}}}};
}

PortalFileFilters lookFilters() {
    return {{PortalFilePicker::tr("Looks"), {{0, QStringLiteral("*.[cC][uU][bB][eE]")}}},
            {PortalFilePicker::tr("All files"), {{0, QStringLiteral("*")}}}};
}

PortalFileFilters maskModelFilters() {
    return {{PortalFilePicker::tr("ONNX models"), {{0, QStringLiteral("*.[oO][nN][nN][xX]")}}},
            {PortalFilePicker::tr("All files"), {{0, QStringLiteral("*")}}}};
}

PortalFileFilters cameraProfileFilters() {
    return {{PortalFilePicker::tr("Camera profiles"),
             {{0, QStringLiteral("*.[dD][cC][pP]")}, {0, QStringLiteral("*.[iI][cC][cC]")},
              {0, QStringLiteral("*.[iI][cC][mM]")}}},
            {PortalFilePicker::tr("All files"), {{0, QStringLiteral("*")}}}};
}

QString portalToken() {
    return QStringLiteral("photolab_%1").arg(QRandomGenerator::global()->generate());
}

QByteArray portalPathBytes(const QString &path) {
    QByteArray bytes = path.toUtf8();
    bytes.append('\0');
    return bytes;
}

QString openFolder() {
    const QString pictures = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
    return QDir(pictures).exists() ? pictures : QDir::homePath();
}
}

PortalFilePicker::PortalFilePicker(QObject *parent) : FilePicker(parent) {
    registerPortalFilterTypes();
}

PortalFilePicker::~PortalFilePicker() {
    closePendingRequest();
}

void PortalFilePicker::openPhotos() {
    QVariantMap options;
    options.insert(QStringLiteral("accept_label"), tr("Open"));
    options.insert(QStringLiteral("modal"), true);
    options.insert(QStringLiteral("multiple"), true);
    options.insert(QStringLiteral("current_folder"), portalPathBytes(openFolder()));
    options.insert(QStringLiteral("filters"), QVariant::fromValue(photoFilters()));
    options.insert(QStringLiteral("current_filter"), QVariant::fromValue(photoFilters().first()));

    requestFile(QStringLiteral("OpenFile"), tr("Import photos"), options, Action::Open);
}

void PortalFilePicker::openReplacementPhoto() {
    QVariantMap options;
    options.insert(QStringLiteral("modal"), true);
    options.insert(QStringLiteral("current_folder"), portalPathBytes(openFolder()));
    options.insert(QStringLiteral("filters"), QVariant::fromValue(photoFilters()));
    requestFile(QStringLiteral("OpenFile"), tr("Locate original"), options, Action::Relink);
}

void PortalFilePicker::openImportDestination() {
    requestFolder(tr("Choose a destination folder"), Action::ImportDestination);
}

void PortalFilePicker::openImportFolder() {
    requestFolder(tr("Import folder"), Action::ImportFolder);
}

void PortalFilePicker::openWatchFolder() {
    requestFolder(tr("Choose a folder to watch"), Action::WatchFolder);
}

void PortalFilePicker::openExportFolder() {
    requestFolder(tr("Export photos to folder"), Action::ExportFolder);
}

void PortalFilePicker::requestFolder(const QString &title, Action action) {
    QVariantMap options;
    options.insert(QStringLiteral("modal"), true);
    options.insert(QStringLiteral("directory"), true);
    options.insert(QStringLiteral("current_folder"), portalPathBytes(openFolder()));
    requestFile(QStringLiteral("OpenFile"), title, options, action);
}

void PortalFilePicker::exportPhoto(const QUrl &suggestedUrl) {
    const QFileInfo target(suggestedUrl.toLocalFile());

    QVariantMap options;
    options.insert(QStringLiteral("accept_label"), tr("Export"));
    options.insert(QStringLiteral("modal"), true);
    options.insert(QStringLiteral("current_folder"), portalPathBytes(target.absolutePath()));
    options.insert(QStringLiteral("current_name"), target.fileName());
    requestFile(QStringLiteral("SaveFile"), tr("Export photo"),
                options, Action::Export);
}

void PortalFilePicker::saveCatalogBackup(const QUrl &suggestedUrl) {
    const QFileInfo target(suggestedUrl.toLocalFile());
    QVariantMap options;
    options.insert(QStringLiteral("modal"), true);
    options.insert(QStringLiteral("current_folder"), portalPathBytes(target.absolutePath()));
    options.insert(QStringLiteral("current_name"), target.fileName());
    options.insert(QStringLiteral("filters"), QVariant::fromValue(catalogFilters()));
    requestFile(QStringLiteral("SaveFile"), tr("Back up catalog"), options, Action::CatalogBackup);
}

void PortalFilePicker::openCatalogBackup() {
    QVariantMap options;
    options.insert(QStringLiteral("modal"), true);
    options.insert(QStringLiteral("filters"), QVariant::fromValue(catalogFilters()));
    requestFile(QStringLiteral("OpenFile"), tr("Choose a catalog backup"), options, Action::CatalogRestore);
}

void PortalFilePicker::saveNewCatalog(const QUrl &suggestedUrl) {
    const QFileInfo target(suggestedUrl.toLocalFile());
    QVariantMap options;
    options.insert(QStringLiteral("accept_label"), tr("Create"));
    options.insert(QStringLiteral("modal"), true);
    options.insert(QStringLiteral("current_folder"), portalPathBytes(target.absolutePath()));
    options.insert(QStringLiteral("current_name"), target.fileName());
    options.insert(QStringLiteral("filters"), QVariant::fromValue(catalogFilters()));
    requestFile(QStringLiteral("SaveFile"), tr("New catalog"), options, Action::NewCatalog);
}

void PortalFilePicker::openExistingCatalog() {
    QVariantMap options;
    options.insert(QStringLiteral("accept_label"), tr("Open"));
    options.insert(QStringLiteral("modal"), true);
    options.insert(QStringLiteral("filters"), QVariant::fromValue(catalogFilters()));
    requestFile(QStringLiteral("OpenFile"), tr("Open catalog"), options, Action::OpenCatalog);
}

void PortalFilePicker::openBackupFolder() {
    requestFolder(tr("Choose a folder for catalog backups"), Action::BackupFolder);
}

void PortalFilePicker::saveEditPreset(const QUrl &suggestedUrl) {
    const QFileInfo target(suggestedUrl.toLocalFile());
    QVariantMap options;
    options.insert(QStringLiteral("modal"), true);
    options.insert(QStringLiteral("current_folder"), portalPathBytes(target.absolutePath()));
    options.insert(QStringLiteral("current_name"), target.fileName());
    options.insert(QStringLiteral("filters"), QVariant::fromValue(presetFilters()));
    requestFile(QStringLiteral("SaveFile"), tr("Export edit preset"), options, Action::EditPresetExport);
}

void PortalFilePicker::openEditPreset() {
    QVariantMap options;
    options.insert(QStringLiteral("modal"), true);
    options.insert(QStringLiteral("filters"), QVariant::fromValue(presetFilters()));
    requestFile(QStringLiteral("OpenFile"), tr("Import edit preset"), options, Action::EditPresetImport);
}

void PortalFilePicker::openCameraProfile() {
    QVariantMap options;
    options.insert(QStringLiteral("modal"), true);
    options.insert(QStringLiteral("filters"), QVariant::fromValue(cameraProfileFilters()));
    requestFile(QStringLiteral("OpenFile"), tr("Add camera profile"), options, Action::CameraProfile);
}

void PortalFilePicker::openLook() {
    QVariantMap options;
    options.insert(QStringLiteral("modal"), true);
    options.insert(QStringLiteral("filters"), QVariant::fromValue(lookFilters()));
    requestFile(QStringLiteral("OpenFile"), tr("Add look"), options, Action::Look);
}

void PortalFilePicker::openMaskModel() {
    QVariantMap options;
    options.insert(QStringLiteral("modal"), true);
    options.insert(QStringLiteral("filters"), QVariant::fromValue(maskModelFilters()));
    requestFile(QStringLiteral("OpenFile"), tr("Choose a selection model"), options, Action::MaskModel);
}

bool PortalFilePicker::connectToRequestPath(const QString &path) {
    m_pendingPath = path;
    return QDBusConnection::sessionBus().connect(
        QStringLiteral("org.freedesktop.portal.Desktop"), m_pendingPath,
        QStringLiteral("org.freedesktop.portal.Request"), QStringLiteral("Response"),
        this, SLOT(handleResponse(uint,QVariantMap)));
}

void PortalFilePicker::closePendingRequest() {
    if (m_pendingPath.isEmpty())
        return;
    // Send directly rather than through QDBusInterface, whose constructor
    // blocks on synchronous Introspect and could stall shutdown if the portal hung.
    QDBusConnection::sessionBus().send(QDBusMessage::createMethodCall(
        QStringLiteral("org.freedesktop.portal.Desktop"), m_pendingPath,
        QStringLiteral("org.freedesktop.portal.Request"), QStringLiteral("Close")));
}

void PortalFilePicker::requestFile(const QString &method, const QString &title,
                                   QVariantMap options, Action action) {
    // A request whose Response never arrives (the portal crashed or was
    // killed with the dialog up) must not wedge every later dialog behind
    // it: close the stuck one best-effort and replace it.
    if (m_pendingAction != Action::None) {
        closePendingRequest();
        clearPending();
    }

    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) {
        emit failed(tr("The XDG desktop portal file chooser is not available."));
        return;
    }

    // Subscribe to the Response signal at the request path the portal will
    // derive from our handle_token *before* making the call, so a response
    // can't slip past while our match rule is still being installed.
    const QString token = portalToken();
    options.insert(QStringLiteral("handle_token"), token);
    QString sender = bus.baseService().mid(1);
    sender.replace(QLatin1Char('.'), QLatin1Char('_'));
    const QString predictedPath =
        QStringLiteral("/org/freedesktop/portal/desktop/request/%1/%2").arg(sender, token);

    m_pendingAction = action;
    if (!connectToRequestPath(predictedPath)) {
        clearPending();
        emit failed(tr("Could not listen for the portal file picker response."));
        return;
    }

    const int generation = ++m_pendingGeneration;
    auto call = QDBusMessage::createMethodCall(QStringLiteral("org.freedesktop.portal.Desktop"),
        QStringLiteral("/org/freedesktop/portal/desktop"),
        QStringLiteral("org.freedesktop.portal.FileChooser"), method);
    call << QString() << title << options;
    auto *watcher = new QDBusPendingCallWatcher(bus.asyncCall(call), this);
    m_pendingWatcher = watcher;

    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher, generation]() {
        QDBusPendingReply<QDBusObjectPath> reply = *watcher;
        watcher->deleteLater();
        if (m_pendingWatcher == watcher)
            m_pendingWatcher = nullptr;

        // Superseded by a newer request, or a response may already have
        // been handled while the reply was in flight.
        if (generation != m_pendingGeneration || m_pendingAction == Action::None)
            return;

        if (reply.isError()) {
            clearPending();
            emit failed(tr("The portal file picker failed: %1")
                            .arg(reply.error().message()));
            return;
        }

        // Old portal versions can hand back a different request path than the
        // handle_token predicts; move our subscription over if so.
        const QString actualPath = reply.value().path();
        if (actualPath != m_pendingPath) {
            QDBusConnection::sessionBus().disconnect(
                QStringLiteral("org.freedesktop.portal.Desktop"), m_pendingPath,
                QStringLiteral("org.freedesktop.portal.Request"), QStringLiteral("Response"),
                this, SLOT(handleResponse(uint,QVariantMap)));
            if (!connectToRequestPath(actualPath)) {
                clearPending();
                emit failed(tr("Could not listen for the portal file picker response."));
            }
        }
    });
}

void PortalFilePicker::handleResponse(uint response, const QVariantMap &results) {
    const Action action = m_pendingAction;
    clearPending();

    if (response != 0)
        return;

    const QStringList uris = results.value(QStringLiteral("uris")).toStringList();
    if (uris.isEmpty())
        return;

    if (action == Action::Open) {
        QList<QUrl> urls;
        for (const QString &uri : uris)
            urls.append(QUrl(uri));
        emit openSelected(urls);
    } else if (action == Action::Relink) {
        emit replacementPhotoSelected(QUrl(uris.first()));
    } else if (action == Action::ImportFolder) {
        emit importFolderSelected(QUrl(uris.first()));
    } else if (action == Action::ImportDestination) {
        emit importDestinationSelected(QUrl(uris.first()));
    } else if (action == Action::Export) {
        emit exportSelected(QUrl(uris.first()));
    } else if (action == Action::ExportFolder) {
        emit exportFolderSelected(QUrl(uris.first()));
    } else if (action == Action::CatalogBackup) {
        emit catalogBackupDestinationSelected(QUrl(uris.first()));
    } else if (action == Action::CatalogRestore) {
        emit catalogBackupSourceSelected(QUrl(uris.first()));
    } else if (action == Action::NewCatalog) {
        emit newCatalogSelected(QUrl(uris.first()));
    } else if (action == Action::OpenCatalog) {
        emit existingCatalogSelected(QUrl(uris.first()));
    } else if (action == Action::BackupFolder) {
        emit backupFolderSelected(QUrl(uris.first()));
    } else if (action == Action::EditPresetExport) {
        emit editPresetDestinationSelected(QUrl(uris.first()));
    } else if (action == Action::EditPresetImport) {
        emit editPresetSourceSelected(QUrl(uris.first()));
    } else if (action == Action::CameraProfile) {
        emit cameraProfileSelected(QUrl(uris.first()));
    } else if (action == Action::Look) {
        emit lookSelected(QUrl(uris.first()));
    } else if (action == Action::MaskModel) {
        emit maskModelSelected(QUrl(uris.first()));
    } else if (action == Action::WatchFolder) {
        emit watchFolderSelected(QUrl(uris.first()));
    }
}

void PortalFilePicker::clearPending() {
    // A caller that never gets its reply must not outlive the request it
    // belonged to (repeated stuck requests would otherwise pile them up).
    if (m_pendingWatcher) {
        m_pendingWatcher->deleteLater();
        m_pendingWatcher = nullptr;
    }
    if (!m_pendingPath.isEmpty()) {
        QDBusConnection::sessionBus().disconnect(
            QStringLiteral("org.freedesktop.portal.Desktop"), m_pendingPath,
            QStringLiteral("org.freedesktop.portal.Request"), QStringLiteral("Response"),
            this, SLOT(handleResponse(uint,QVariantMap)));
    }

    m_pendingPath.clear();
    m_pendingAction = Action::None;
}
