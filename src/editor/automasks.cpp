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

#include <algorithm>

namespace {
const automask::Model *modelFor(const std::vector<automask::Model> &models, const QString &select) {
    for (const auto &model : models)
        if (model.select == select)
            return &model;
    return nullptr;
}

// The selections, in the order the Masks tab shows them.
const QStringList &selections() {
    static const QStringList all{QStringLiteral("subject"), QStringLiteral("sky"), QStringLiteral("people")};
    return all;
}
// Whether a coverage map (Format_Grayscale8) selects anything: some pixel at least half covered.
bool selectsAnything(const QImage &coverage) {
    for (int y = 0; y < coverage.height(); ++y) {
        const uchar *line = coverage.constScanLine(y);
        if (std::any_of(line, line + coverage.width(), [](uchar value) { return value >= 128; }))
            return true;
    }
    return false;
}
}  // namespace

AutoMasks::AutoMasks(EditSession &edit, PhotoLibrary &library, QObject *parent)
    : QObject(parent), m_edit(edit), m_library(library), m_models(automask::knownModels()) {
    load();
    connect(&m_watcher, &QFutureWatcher<automask::Result>::finished, this, &AutoMasks::ran);
    connect(&m_checker, &QFutureWatcher<std::pair<automask::Status, automask::Model>>::finished, this, [this] {
        m_checking = false;
        const auto [status, model] = m_checker.result();
        if (status == automask::Status::Ok && selections().contains(model.select)) {
            m_message = save(model.select, m_checkedPath)
                            ? tr("%1 is ready. It runs on this computer only.").arg(model.name)
                            : m_settingsUnreadable
                                ? tr("The model is fine, but Photo Lab couldn't read its settings file %1, so it left it unchanged. Fix or remove that file, then choose the model again.").arg(QDir::toNativeSeparators(settingsPath()))
                                : tr("The model is fine, but Photo Lab couldn't save the setting.");
        } else if (status == automask::Status::NoModel) {
            m_message = tr("That file can't be read.");
        } else {
            // Each selection's model, by name and file.
            QStringList wanted;
            for (const QString &select : selections())
                if (const automask::Model *model = modelFor(m_models, select))
                    wanted << tr("%1 (%2)").arg(model->name, QFileInfo(model->source).fileName());
            // "A", "A and B", "A, B and C".
            const QString last = wanted.isEmpty() ? QString() : wanted.takeLast();
            const QString all = wanted.isEmpty() ? last : tr("%1 and %2").arg(wanted.join(tr(", ")), last);
            m_message = tr("That file isn't a model Photo Lab knows. It knows %1.").arg(all);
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
    // A settings file that is there but can't be read as a JSON object is left alone: save()
    // refuses to replace it, so nothing the user (or a later Photo Lab) wrote there is lost.
    m_settings = {};
    m_paths.clear();
    m_settingsUnreadable = false;
    QFile file(settingsPath());
    if (!file.exists())
        return;
    if (!file.open(QIODevice::ReadOnly) || file.size() > MaxSettingsBytes) {
        m_settingsUnreadable = true;
        return;
    }
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) {
        m_settingsUnreadable = true;
        return;
    }
    m_settings = document.object();
    for (const QString &select : selections())
        if (const auto path = m_settings.value(select); path.isString())
            m_paths.insert(select, path.toString());
}

bool AutoMasks::save(const QString &select, const QString &path) {
    // Read again first: the file may have been fixed, or changed by another Photo Lab, since.
    load();
    if (m_settingsUnreadable)
        return false;
    // Keys this build doesn't know (a later Photo Lab's models) are written back as they were.
    QJsonObject object = m_settings;
    object.insert(select, path);
    QDir().mkpath(QFileInfo(settingsPath()).absolutePath());
    QSaveFile file(settingsPath());
    if (!file.open(QIODevice::WriteOnly) || file.write(QJsonDocument(object).toJson()) < 0 || !file.commit())
        return false;
    m_settings = object;
    m_paths.insert(select, path);
    return true;
}

QString AutoMasks::modelName(const QString &select) const {
    const automask::Model *model = modelFor(m_models, select);
    return model ? model->name : QString();
}

QString AutoMasks::modelTraining(const QString &select) const {
    const automask::Model *model = modelFor(m_models, select);
    return model ? model->training : QString();
}

QString AutoMasks::modelLicense(const QString &select) const {
    const automask::Model *model = modelFor(m_models, select);
    return model ? model->license : QString();
}

bool AutoMasks::modelReady(const QString &select) const {
    const QString path = m_paths.value(select);
    return !path.isEmpty() && QFileInfo(path).isFile();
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

bool AutoMasks::select(const QString &select, int index, int mode, bool invert) {
    if (m_running || m_checking || m_library.selected() < 0 || !modelFor(m_models, select))
        return false;
    if (!modelReady(select)) {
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
    m_select = select;
    m_photo = photo.key();
    m_mask = index < 0 ? QString() : masks[std::size_t(index)].id;
    m_mode = index < 0 ? 0 : mode;
    m_invert = invert;
    m_cancel = std::make_shared<automask::Cancel>();
    m_running = true;
    m_message = select == QLatin1String("sky")    ? tr("Finding the sky…")
                : select == QLatin1String("people") ? tr("Finding people…")
                : invert                            ? tr("Finding the background…")
                                                 : tr("Finding the subject…");
    emit changed();
    const auto cancel = m_cancel;
    // Only this selection's models: a file that became the other's model is no longer this one.
    std::vector<automask::Model> models;
    for (const auto &model : m_models)
        if (model.select == select)
            models.push_back(model);
    const QString path = m_paths.value(select);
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
        m_message = m_select == QLatin1String("sky")    ? tr("Select sky canceled. Nothing changed.")
                    : m_select == QLatin1String("people") ? tr("Select people canceled. Nothing changed.")
                    : m_invert                            ? tr("Select background canceled. Nothing changed.")
                                                     : tr("Select subject canceled. Nothing changed.");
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
    } else if (!selectsAnything(result.coverage)) {
        // An empty mask would only look like a selection (review of #224); the background of no
        // subject is no selection either.
        m_message = m_select == QLatin1String("sky")      ? tr("The model found no sky in this photo. Nothing changed.")
                    : m_select == QLatin1String("people") ? tr("The model found no people in this photo. Nothing changed.")
                                                          : tr("The model found no subject in this photo. Nothing changed.");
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
                       ? m_edit.addAutoMask(index, m_mode, result.coverage, result.model.select, m_invert,
                                            result.model.id, result.model.sha256)
                       : -1;
            m_message = made >= 0         ? QString()
                        : !why.isEmpty() ? why
                                         : tr("Photo Lab couldn't add the selection to this photo. Nothing changed.");
        }
    }
    emit changed();
    emit finished(made, m_message);
}
