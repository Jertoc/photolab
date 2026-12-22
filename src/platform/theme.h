#pragma once

#include <QColor>
#include <QFileSystemWatcher>
#include <QHash>
#include <QLocalSocket>
#include <QObject>
#include <QProcess>
#include <QTimer>
#include <QVariantMap>

#include "designtokens.h"

// The design tokens in force: Photo Lab's own dark, neutral theme, or, while followOmarchyTheme is on,
// the Omarchy theme's palette and Hyprland's window rounding, followed live. Off, which is the
// default, nothing of Omarchy or Hyprland is read, watched, or run.
class Theme : public QObject {
    Q_OBJECT
    Q_PROPERTY(SurfaceTokens surface READ surface NOTIFY changed)
    Q_PROPERTY(TextTokens text READ text NOTIFY changed)
    Q_PROPERTY(BorderTokens border READ border NOTIFY changed)
    Q_PROPERTY(FocusTokens focus READ focus NOTIFY changed)
    Q_PROPERTY(StateTokens state READ state NOTIFY changed)
    Q_PROPERTY(RadiusTokens radii READ radii NOTIFY changed)
    Q_PROPERTY(PhotoTokens photo READ photo CONSTANT)
    Q_PROPERTY(SpacingTokens spacing READ spacing CONSTANT)
    Q_PROPERTY(FontSizeTokens fontSize READ fontSize CONSTANT)
    Q_PROPERTY(FontWeightTokens fontWeight READ fontWeight CONSTANT)
    Q_PROPERTY(MotionTokens motion READ motion NOTIFY motionChanged)
    Q_PROPERTY(QColor accent READ accent NOTIFY changed)
    Q_PROPERTY(bool light READ light NOTIFY changed)
    Q_PROPERTY(bool followOmarchyTheme READ followOmarchyTheme WRITE setFollowOmarchyTheme
                   NOTIFY followOmarchyThemeChanged)
    // The user's choice to have no motion (issue #255), and whether PHOTOLAB_REDUCE_MOTION asks for it
    // whatever the choice. Either one makes every duration in motion 0.
    Q_PROPERTY(bool reduceMotion READ reduceMotion WRITE setReduceMotion NOTIFY motionChanged)
    Q_PROPERTY(bool motionOffByEnvironment READ motionOffByEnvironment CONSTANT)
    // Whether the focused control shows its focus ring: the keyboard was used last, not the mouse. A
    // control's own visualFocus is lost when a menu or dialog gives the focus back, and lists and
    // handles have none, so every ring follows this.
    Q_PROPERTY(bool focusVisible READ focusVisible NOTIFY focusVisibleChanged)

public:
    // Tests pass a temp directory, a fake hyprctl, and their own event socket.
    explicit Theme(const QString &currentDirectory = {}, QObject *parent = nullptr, const QString &hyprctl = {},
                   const QString &hyprlandEvents = {});
    ~Theme() override;

    const DesignTokens &tokens() const { return m_tokens; }
    SurfaceTokens surface() const { return m_tokens.surface; }
    TextTokens text() const { return m_tokens.text; }
    BorderTokens border() const { return m_tokens.border; }
    FocusTokens focus() const { return m_tokens.focus; }
    StateTokens state() const { return m_tokens.state; }
    RadiusTokens radii() const { return m_tokens.radii; }
    PhotoTokens photo() const { return m_photo; }
    SpacingTokens spacing() const { return {}; }
    FontSizeTokens fontSize() const { return {}; }
    FontWeightTokens fontWeight() const { return {}; }
    MotionTokens motion() const { return m_reduceMotion || m_motionOff ? MotionTokens::none() : MotionTokens(); }

    QColor accent() const { return m_tokens.accent; }
    QColor accentForeground() const { return m_tokens.text.onAccent; }
    QColor background() const { return m_tokens.surface.window; }
    QColor foreground() const { return m_tokens.text.primary; }
    bool light() const { return m_tokens.light; }
    // The corners of controls.
    int radius() const { return m_tokens.radii.control; }
    // The followed Omarchy palette, empty while not following or without one.
    QVariantMap colors() const;

    bool followOmarchyTheme() const { return m_follow; }
    void setFollowOmarchyTheme(bool follow);

    bool reduceMotion() const { return m_reduceMotion; }
    void setReduceMotion(bool reduce);
    bool motionOffByEnvironment() const { return m_motionOff; }
    bool focusVisible() const { return m_focusVisible; }
    // Watches the app's keys, presses, and focus changes for focusVisible.
    bool eventFilter(QObject *watched, QEvent *event) override;

    struct Palette {
        QHash<QString, QColor> colors;
        bool light = false;
    };
    static Palette readThemeColors(const QString &path);

signals:
    void changed();
    void followOmarchyThemeChanged();
    // The choice applies until Photo Lab quits, but its settings file couldn't be written.
    void followOmarchyThemeNotSaved();
    void motionChanged();
    // As followOmarchyThemeNotSaved.
    void reduceMotionNotSaved();
    void focusVisibleChanged();

private:
    void startFollowing();
    void stopFollowing();
    void unwatch();
    void reload();
    void refreshRounding();
    void updateTokens();

    DesignTokens m_tokens = DesignTokens::photoLabDark();
    const PhotoTokens m_photo = photoTokens();
    bool m_follow = false;
    bool m_reduceMotion = false;
    const bool m_motionOff;
    bool m_focusVisible = false;

    // As given to the constructor; empty means the user's own Omarchy and Hyprland.
    const QString m_givenDirectory;
    const QString m_givenHyprctl;
    const QString m_givenEvents;

    // The Omarchy theme followed.
    QString m_directory;
    QHash<QString, QColor> m_colors;
    bool m_light = false;
    QFileSystemWatcher m_watcher;
    QTimer m_debounce;

    // Hyprland's rounding.
    QString m_hyprctl;
    QString m_eventSocket;
    int m_rounding = 0;
    bool m_roundingAgain = false;
    QProcess m_roundingProcess;
    QTimer m_roundingTimeout;
    QLocalSocket m_events;
    QTimer m_reconnect;
};
