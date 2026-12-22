#include "workspacelayout.h"

#include <algorithm>

WorkspaceLayout::WorkspaceLayout(QObject *parent, UiSettings *settings) : QObject(parent), m_settings(settings) {
    if (m_settings)
        m_layout = m_settings->workspace();
    m_saveDelay.setSingleShot(true);
    m_saveDelay.setInterval(250);
    connect(&m_saveDelay, &QTimer::timeout, this, [this] {
        if (!save() && !m_saidNotSaved) {
            m_saidNotSaved = true;
            emit notSaved();
        }
    });
}

WorkspaceLayout::~WorkspaceLayout() {
    if (m_saveDelay.isActive())
        save();
}

QVariantMap WorkspaceLayout::sections() const {
    QVariantMap sections;
    for (auto it = m_layout.sections.begin(); it != m_layout.sections.end(); ++it)
        sections.insert(it.key(), it.value());
    return sections;
}

void WorkspaceLayout::setSection(const QString &name, bool open) {
    const auto section = m_layout.sections.find(name);
    if (section == m_layout.sections.end() || *section == open)
        return;
    *section = open;
    saveLater();
    emit sectionsChanged();
}

void WorkspaceLayout::showOnly(const QString &name, const QStringList &group) {
    const auto before = m_layout.sections;
    for (auto it = m_layout.sections.begin(); it != m_layout.sections.end(); ++it)
        if (it.key() == name || group.contains(it.key()))
            it.value() = it.key() == name;
    if (m_layout.sections == before)
        return;
    saveLater();
    emit sectionsChanged();
}

void WorkspaceLayout::setOpen(PanelSettings &panel, bool open) {
    if (panel.open == open)
        return;
    panel.open = open;
    saveLater();
    emit changed();
}

void WorkspaceLayout::setSize(PanelSettings &panel, int size, const PanelLimits &limits) {
    size = std::clamp(size, limits.minimum, limits.maximum);
    if (panel.size == size)
        return;
    panel.size = size;
    saveLater();
    emit changed();
}

void WorkspaceLayout::saveLater() {
    if (m_settings)
        m_saveDelay.start();
}

bool WorkspaceLayout::save() {
    return m_settings->setWorkspace(m_layout);
}
