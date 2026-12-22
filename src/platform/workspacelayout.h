#pragma once

#include <QObject>
#include <QTimer>
#include <QVariantMap>

#include "uisettings.h"

// The window's layout for QML (issue #254): which side panels, filmstrip, and sections show, and the
// panels' sizes, always within their limits. Changes are kept in UiSettings, a moment after the last
// one, since a drag changes a size many times a second; any still waiting are written on destruction.
class WorkspaceLayout : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool developLeftOpen READ developLeftOpen WRITE setDevelopLeftOpen NOTIFY changed)
    Q_PROPERTY(int developLeftWidth READ developLeftWidth WRITE setDevelopLeftWidth NOTIFY changed)
    Q_PROPERTY(bool developRightOpen READ developRightOpen WRITE setDevelopRightOpen NOTIFY changed)
    Q_PROPERTY(int developRightWidth READ developRightWidth WRITE setDevelopRightWidth NOTIFY changed)
    Q_PROPERTY(bool libraryLeftOpen READ libraryLeftOpen WRITE setLibraryLeftOpen NOTIFY changed)
    Q_PROPERTY(int libraryLeftWidth READ libraryLeftWidth WRITE setLibraryLeftWidth NOTIFY changed)
    Q_PROPERTY(bool filmstripOpen READ filmstripOpen WRITE setFilmstripOpen NOTIFY changed)
    Q_PROPERTY(int filmstripHeight READ filmstripHeight WRITE setFilmstripHeight NOTIFY changed)
    // Each section by name, such as sections.develop, and whether it is expanded.
    Q_PROPERTY(QVariantMap sections READ sections NOTIFY sectionsChanged)
    Q_PROPERTY(int leftMinimum READ leftMinimum CONSTANT)
    Q_PROPERTY(int leftMaximum READ leftMaximum CONSTANT)
    Q_PROPERTY(int rightMinimum READ rightMinimum CONSTANT)
    Q_PROPERTY(int rightMaximum READ rightMaximum CONSTANT)
    Q_PROPERTY(int filmstripMinimum READ filmstripMinimum CONSTANT)
    Q_PROPERTY(int filmstripMaximum READ filmstripMaximum CONSTANT)

public:
    // Without settings the layout starts from the defaults and isn't kept, as for a screenshot or a
    // test. The settings must outlive this.
    explicit WorkspaceLayout(QObject *parent = nullptr, UiSettings *settings = nullptr);
    ~WorkspaceLayout() override;

    bool developLeftOpen() const { return m_layout.developLeft.open; }
    int developLeftWidth() const { return m_layout.developLeft.size; }
    bool developRightOpen() const { return m_layout.developRight.open; }
    int developRightWidth() const { return m_layout.developRight.size; }
    bool libraryLeftOpen() const { return m_layout.libraryLeft.open; }
    int libraryLeftWidth() const { return m_layout.libraryLeft.size; }
    bool filmstripOpen() const { return m_layout.filmstrip.open; }
    int filmstripHeight() const { return m_layout.filmstrip.size; }

    void setDevelopLeftOpen(bool open) { setOpen(m_layout.developLeft, open); }
    void setDevelopLeftWidth(int width) { setSize(m_layout.developLeft, width, WorkspaceSettings::leftLimits); }
    void setDevelopRightOpen(bool open) { setOpen(m_layout.developRight, open); }
    void setDevelopRightWidth(int width) { setSize(m_layout.developRight, width, WorkspaceSettings::rightLimits); }
    void setLibraryLeftOpen(bool open) { setOpen(m_layout.libraryLeft, open); }
    void setLibraryLeftWidth(int width) { setSize(m_layout.libraryLeft, width, WorkspaceSettings::leftLimits); }
    void setFilmstripOpen(bool open) { setOpen(m_layout.filmstrip, open); }
    void setFilmstripHeight(int height) { setSize(m_layout.filmstrip, height, WorkspaceSettings::filmstripLimits); }

    QVariantMap sections() const;
    // Expands or collapses one section; an unknown name changes nothing.
    Q_INVOKABLE void setSection(const QString &name, bool open);
    // Expands the section name and collapses the others of group.
    Q_INVOKABLE void showOnly(const QString &name, const QStringList &group);

    int leftMinimum() const { return WorkspaceSettings::leftLimits.minimum; }
    int leftMaximum() const { return WorkspaceSettings::leftLimits.maximum; }
    int rightMinimum() const { return WorkspaceSettings::rightLimits.minimum; }
    int rightMaximum() const { return WorkspaceSettings::rightLimits.maximum; }
    int filmstripMinimum() const { return WorkspaceSettings::filmstripLimits.minimum; }
    int filmstripMaximum() const { return WorkspaceSettings::filmstripLimits.maximum; }

signals:
    void changed();
    void sectionsChanged();
    // The layout applies until Photo Lab quits, but its settings file couldn't be written. Said once.
    void notSaved();

private:
    void setOpen(PanelSettings &panel, bool open);
    void setSize(PanelSettings &panel, int size, const PanelLimits &limits);
    void saveLater();
    bool save();

    UiSettings *m_settings;
    WorkspaceSettings m_layout;
    QTimer m_saveDelay;
    bool m_saidNotSaved = false;
};
