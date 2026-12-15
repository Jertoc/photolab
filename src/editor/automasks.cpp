#include "automasks.h"

#include "editsession.h"
#include "photolibrary.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>
#include <QtConcurrent>

namespace {
const automask::Model *modelFor(const std::vector<automask::Model> &models, const QString &select) {
    for (const auto &model : models)
        if (model.select == select)
            return &model;
    return nullptr;
}
}  // namespace

AutoMasks::AutoMasks(EditSession &edit, PhotoLibrary &library, QObject *parent)
    : QObject(parent), m_edit(edit), m_library(library), m_models(automask::knownModels()) {
    load();
    connect(&m_watcher, &QFutureWatcher<automask::Result>::finished, this, &AutoMasks::ran);
    connect(&m_checker, &QFutureWatcher<std::pair<automask::Status, automask::Model>>::finished, this, [this] {
        m_checking = false;
        const auto [status, model] = m_checker.result();
        if (status == automask::Status::Ok && model.select == QLatin1String("subject")) {
            m_message = save(m_checkedPath)
                            ? tr("%1 is ready. It runs on this computer only.").arg(model.name)
                            : tr("The model is fine, but Photo Lab couldn't save the setting.");
        } else {
            const automask::Model *wanted = modelFor(m_models, QStringLiteral("subject"));
            m_message = status == automask::Status::NoModel
                            ? tr("That file can't be read.")
                            : tr("That file isn't a model Photo Lab knows. Select subject needs %1 (%2).")
                                  .arg(wanted ? wanted->name : QString(),
                                       wanted ? QFileInfo(wanted->source).fileName() : QString());
        }
        emit changed();
    });
}

AutoMasks::~AutoMasks() {
    if (m_cancel)
        m_cancel->cancel();
    m_watcher.waitForFinished();
    m_checker.waitForFinished();
}

QString AutoMasks::settingsPath() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/photolab/models.json";
}

void AutoMasks::load() {
    QFile file(settingsPath());
    if (!file.open(QIODevice::ReadOnly))
        return;
    const auto subject = QJsonDocument::fromJson(file.read(64 * 1024)).object().value("subject");
    if (subject.isString())
        m_path = subject.toString();
}

bool AutoMasks::save(const QString &path) {
    QDir().mkpath(QFileInfo(settingsPath()).absolutePath());
    QSaveFile file(settingsPath());
    if (!file.open(QIODevice::WriteOnly) ||
        file.write(QJsonDocument(QJsonObject{{"subject", path}}).toJson()) < 0 || !file.commit())
        return false;
    m_path = path;
    return true;
}

QString AutoMasks::modelName() const {
    const automask::Model *model = modelFor(m_models, QStringLiteral("subject"));
    return model ? model->name : QString();
}

QString AutoMasks::modelLicense() const {
    const automask::Model *model = modelFor(m_models, QStringLiteral("subject"));
    return model ? model->license : QString();
}

bool AutoMasks::modelReady() const {
    return !m_path.isEmpty() && QFileInfo(m_path).isFile();
}

void AutoMasks::chooseModel(const QString &path) {
    if (m_checking || path.isEmpty())
        return;
    m_checking = true;
    m_checkedPath = path;
    m_message = tr("Checking the model…");
    emit changed();
    const auto models = m_models;
    m_checker.setFuture(QtConcurrent::run([path, models] {
        automask::Model model;
        const automask::Status status = automask::identify(path, models, &model);
        return std::make_pair(status, model);
    }));
}

bool AutoMasks::selectSubject(int index, int mode) {
    if (m_running || m_checking || m_library.selected() < 0)
        return false;
    if (!modelReady()) {
        m_message = tr("Choose the model file first.");
        emit changed();
        return false;
    }
    const auto &photo = m_library.selectedPhoto();
    const auto &masks = photo.edits().masks;
    if (index >= int(masks.size()) || mode < 0 || mode > 2)
        return false;
    // Checked before the model runs, not after (review of #220).
    if (const QString why = noRoom(index); !why.isEmpty()) {
        m_message = why;
        emit changed();
        return false;
    }
    const QImage input = m_edit.autoMaskInput();
    if (input.isNull())
        return false;
    m_photo = photo.key();
    m_mask = index < 0 ? QString() : masks[std::size_t(index)].id;
    m_mode = index < 0 ? 0 : mode;
    m_cancel = std::make_shared<automask::Cancel>();
    m_running = true;
    m_message = tr("Finding the subject…");
    emit changed();
    const auto cancel = m_cancel;
    const auto models = m_models;
    const QString path = m_path;
    m_watcher.setFuture(QtConcurrent::run([path, models, input, cancel] {
        return automask::select(path, models, input, *cancel);
    }));
    return true;
}

QString AutoMasks::noRoom(int index) const {
    const Adjustments &edits = m_library.selectedPhoto().edits();
    if (edits.hasUnknownMasks())
        return tr("This photo has masks from a newer Photo Lab, so it can't take another.");
    if (edits.autoParts() >= Adjustments::Mask::MaxAutoParts)
        return tr("A photo holds at most %1 automatic selections.").arg(Adjustments::Mask::MaxAutoParts);
    if (index < 0 && edits.masks.size() >= std::size_t(Adjustments::MaxMasks))
        return tr("A photo holds at most %1 masks.").arg(Adjustments::MaxMasks);
    if (index >= 0 && edits.masks[std::size_t(index)].partCount() >= Adjustments::Mask::MaxParts)
        return tr("A mask holds at most %1 parts.").arg(Adjustments::Mask::MaxParts);
    return {};
}

void AutoMasks::cancel() {
    if (m_cancel)
        m_cancel->cancel();
}

void AutoMasks::ran() {
    m_running = false;
    const automask::Result result = m_watcher.result();
    const bool canceled = m_cancel && m_cancel->canceled();
    m_cancel.reset();
    int made = -1;
    using automask::Status;
    if (canceled || result.status == Status::Canceled) {
        m_message = tr("Select subject canceled. Nothing changed.");
    } else if (result.status == Status::NoModel) {
        m_message = tr("The model file is gone. Choose it again.");
    } else if (result.status == Status::Unrecognized) {
        m_message = tr("The model file changed and isn't one Photo Lab knows. Choose it again.");
    } else if (result.status == Status::InvalidOutput) {
        m_message = tr("The model gave an unusable result. Nothing changed.");
    } else if (result.status != Status::Ok) {
        m_message = result.detail.isEmpty() ? tr("The model couldn't run. Nothing changed.")
                                            : tr("The model couldn't run (%1). Nothing changed.").arg(result.detail);
    } else if (m_library.selected() < 0 || m_library.selectedPhoto().key() != m_photo) {
        m_message = tr("Another photo was opened, so the selection was dropped.");
    } else {
        // The mask it was asked for, wherever it is now.
        int index = -1;
        const auto &masks = m_library.selectedPhoto().edits().masks;
        for (std::size_t i = 0; i < masks.size(); ++i)
            if (masks[i].id == m_mask)
                index = int(i);
        if (!m_mask.isEmpty() && index < 0) {
            m_message = tr("The mask was removed, so the selection was dropped.");
        } else {
            // Room taken while it ran, or the photo not editable now.
            const QString why = noRoom(index);
            made = why.isEmpty()
                       ? m_edit.addAutoMask(index, m_mode, result.coverage, result.model.id, result.model.sha256)
                       : -1;
            m_message = made >= 0         ? QString()
                        : !why.isEmpty() ? why
                                         : tr("Photo Lab couldn't add the selection to this photo. Nothing changed.");
        }
    }
    emit changed();
    emit finished(made, m_message);
}
