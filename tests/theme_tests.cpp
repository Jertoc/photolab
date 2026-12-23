// The design system (issue #253): the tokens' contrast and neutrality, the interface settings file, the
// Follow Omarchy theme switch, and the QML, icons, and desktop file that use them.
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QHash>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMetaProperty>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSet>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QScopeGuard>
#include <QtTest>
#include <algorithm>

#include "editor/backend.h"
#include "imaging/photo_io.h"
#include "imaging/scopes.h"
#include "platform/designtokens.h"
#include "platform/theme.h"
#include "platform/workspacelayout.h"
#include "platform/uisettings.h"
#include "ui/photoprovider.h"

#include "test_helpers.h"

using namespace photolab_test;

namespace {

const QString sourceDir = QStringLiteral(PHOTOLAB_SOURCE_DIR);

struct Named {
    QString name;
    QColor color;
};

// Every colour of a group of tokens, by name.
template <typename Tokens>
QList<Named> colorsOf(const Tokens &tokens) {
    QList<Named> colors;
    const QMetaObject &meta = Tokens::staticMetaObject;
    for (int i = 0; i < meta.propertyCount(); ++i) {
        const QMetaProperty property = meta.property(i);
        if (property.metaType() == QMetaType::fromType<QColor>())
            colors << Named{QString::fromLatin1(property.name()), property.readOnGadget(&tokens).template value<QColor>()};
    }
    return colors;
}

// A partly transparent colour as it looks over an opaque one.
QColor over(const QColor &color, const QColor &under) {
    const auto channel = [&](int top, int bottom) { return qRound(top * color.alphaF() + bottom * (1 - color.alphaF())); };
    return QColor(channel(color.red(), under.red()), channel(color.green(), under.green()),
                  channel(color.blue(), under.blue()));
}

bool neutral(const QColor &color) { return color.red() == color.green() && color.green() == color.blue(); }

QString text(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString();
}

QStringList filesUnder(const QString &path, const QString &pattern) {
    QStringList files;
    QDirIterator found(path, {pattern}, QDir::Files, QDirIterator::Subdirectories);
    while (found.hasNext())
        files << found.next();
    files.sort();
    return files;
}

// A line of QML without its comment. "//" after a colon belongs to a URL.
QString withoutComment(const QString &line) {
    static const QRegularExpression comment(R"re((^|[^:])//.*$)re");
    return QString(line).replace(comment, "\\1");
}

bool writeOmarchyPalette(const QString &directory, const QByteArray &accent) {
    return QDir(directory).mkpath("theme")
        && write(directory + "/theme/colors.toml", "mode = \"dark\"\naccent = \"" + accent
                                                       + "\"\nbackground = \"#101820\"\nforeground = \"#e0e8f0\"\n");
}

} // namespace

class ThemeTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { QQuickStyle::setStyle("Basic"); }

    void contrastFollowsWcag() {
        QCOMPARE(contrastRatio(Qt::black, Qt::white), 21.0);
        QCOMPARE(contrastRatio(Qt::white, Qt::black), 21.0);
        QCOMPARE(contrastRatio(Qt::red, Qt::red), 1.0);
        // The usual example: #767676 is the lightest gray that reads on white.
        QVERIFY(contrastRatio(QColor("#767676"), Qt::white) >= 4.5);
        QVERIFY(contrastRatio(QColor("#777777"), Qt::white) < 4.5);
    }

    // Every pair of tokens the UI draws beside or on each other. A new token or pair belongs here.
    void tokenPairsMeetWcag() {
        const DesignTokens t = DesignTokens::photoLabDark();
        const PhotoTokens photo = photoTokens();
        const auto &s = t.surface;
        const auto check = [](const char *role, const QColor &color, const QList<Named> &against, double minimum) {
            for (const auto &[name, other] : against) {
                const double ratio = contrastRatio(color, other);
                QVERIFY2(ratio >= minimum, qPrintable(QString("%1 on %2: %3, not %4").arg(role, name)
                                                          .arg(ratio, 0, 'f', 2).arg(minimum)));
            }
        };

        // Everything text or a control is drawn on. A pane's caption lies over any photo, so it is
        // checked over white and black.
        const QList<Named> surfaces{{"window", s.window}, {"panel", s.panel}, {"canvas", s.canvas},
                                    {"dialog", s.dialog}, {"card", s.card}, {"menu", s.menu}, {"raised", s.raised},
                                    {"sunken", s.sunken}, {"hover", s.hover}, {"pressed", s.pressed},
                                    {"selected", s.selected}};
        const QList<Named> captions{{"caption over white", over(s.caption, Qt::white)},
                                    {"caption over black", over(s.caption, Qt::black)}};
        // Each surface is in that list, or is one of these.
        QSet<QString> covered{"caption", "scrim", "clear"};
        for (const auto &surface : surfaces)
            covered << surface.name;
        for (const auto &surface : colorsOf(s))
            QVERIFY2(covered.contains(surface.name), qPrintable(surface.name + " is not checked"));

        check("text.primary", t.text.primary, surfaces + captions, 7.0);
        // Slider values, explanations, and placeholders.
        check("text.secondary", t.text.secondary, surfaces, 4.5);
        // The accent as words: the chosen tab, a checked button, messages, and the help's keys.
        check("accent text", t.accent, surfaces, 4.5);
        // Words, check marks, and the inner focus ring on the accent.
        const QList<Named> accents{{"accent", t.accent}, {"accentHover", t.state.accentHover},
                                   {"accentPressed", t.state.accentPressed}};
        check("text.onAccent", t.text.onAccent, accents, 7.0);
        check("focus.onAccent", t.focus.onAccent, accents, 3.0);

        // A control's edge against its fill and against what it stands on. Scroll bars are the same gray.
        check("border.control", t.border.control, surfaces, 3.0);
        check("border.hover", t.border.hover, surfaces, 3.0);
        for (const auto &accent : accents)
            check(qPrintable(accent.name), accent.color, surfaces, 3.0);
        check("focus.ring", t.focus.ring, surfaces, 3.0);
        check("photo.swatchBorder", photo.swatchBorder, {{"panel", s.panel}}, 3.0);

        // Sliders are on the panel, and beside the photo while cropping.
        const QList<Named> behindSliders{{"panel", s.panel}, {"canvas", s.canvas}};
        check("state.track", t.state.track, behindSliders, 3.0);
        check("state.trackFill", t.state.trackFill, behindSliders + QList<Named>{{"track", t.state.track}}, 3.0);
        check("state.thumb", t.state.thumb, behindSliders, 3.0);
        check("state.thumbHover", t.state.thumbHover, behindSliders, 3.0);
        check("state.thumbPressed", t.state.thumbPressed, behindSliders, 3.0);
        // The thumb's dark edge parts it from the groove on either side.
        check("state.thumbBorder", t.state.thumbBorder,
              {{"thumb", t.state.thumb}, {"thumbHover", t.state.thumbHover}, {"thumbPressed", t.state.thumbPressed}, {"track", t.state.track}, {"trackFill", t.state.trackFill}}, 3.0);

        // The tone curve's lines.
        for (const auto &[name, color] : QList<Named>{{"curveRed", photo.curveRed}, {"curveGreen", photo.curveGreen},
                                                      {"curveBlue", photo.curveBlue}})
            check(qPrintable(name), color, {{"sunken", s.sunken}}, 3.0);

        // WCAG 2.2 exempts what is disabled and what only decorates. These, and nothing else, are held
        // to no minimum.
        const QSet<QString> exemptText{"disabled"};
        const QSet<QString> exemptBorders{"disabled", "subtle"};
        const QSet<QString> checkedText{"primary", "secondary", "onAccent"};
        const QSet<QString> checkedBorders{"control", "hover"};
        for (const auto &color : colorsOf(t.text))
            QVERIFY2(checkedText.contains(color.name) != exemptText.contains(color.name), qPrintable(color.name));
        for (const auto &color : colorsOf(t.border))
            QVERIFY2(checkedBorders.contains(color.name) != exemptBorders.contains(color.name), qPrintable(color.name));
        QCOMPARE(colorsOf(t.focus).size(), 2);
        QCOMPARE(colorsOf(t.state).size(), 8);
    }

    // Issue #255: each kind of control in each of its states, as docs/architecture.md lists them: what is
    // drawn, on its own fill, and its edge or ring against that fill and what the control stands on.
    void controlStatesMeetWcag_data() {
        const DesignTokens t = DesignTokens::photoLabDark();
        const auto &s = t.surface;
        const QColor none;
        QTest::addColumn<QColor>("ink");
        QTest::addColumn<QColor>("fill");
        QTest::addColumn<QColor>("edge");
        QTest::addColumn<QList<QColor>>("around");
        QTest::addColumn<bool>("disabled");
        const auto row = [](const char *control, const char *state, const QColor &ink, const QColor &fill,
                            const QColor &edge, const QList<QColor> &around, bool disabled = false) {
            QTest::addRow("%s, %s", control, state) << ink << fill << edge << around << disabled;
        };
        const QList<QColor> everywhere{s.window, s.panel, s.dialog, s.canvas};

        // Buttons, the module switcher, and a dialog's buttons are one control.
        for (const char *control : {"button", "module switcher", "dialog button"}) {
            row(control, "rest", t.text.primary, s.raised, t.border.control, everywhere);
            row(control, "hover", t.text.primary, s.hover, t.border.control, everywhere);
            row(control, "pressed", t.text.primary, s.pressed, t.border.control, everywhere);
            row(control, "focus", t.text.primary, s.raised, t.focus.ring, everywhere);
            row(control, "chosen", t.accent, s.selected, t.border.control, everywhere);
            row(control, "chosen, hover", t.accent, s.hover, t.border.control, everywhere);
            row(control, "chosen, pressed", t.accent, s.pressed, t.border.control, everywhere);
            row(control, "chosen, focus", t.accent, s.selected, t.focus.ring, everywhere);
            for (int i = 0; i < everywhere.size(); ++i)
                QTest::addRow("%s, disabled on %s (%d)", control, qPrintable(everywhere[i].name()), i)
                    << t.text.disabled << everywhere[i] << none << QList<QColor>{} << true;
        }
        for (const char *control : {"main button", "dialog button, main"}) {
            row(control, "rest", t.text.onAccent, t.accent, none, {});
            row(control, "hover", t.text.onAccent, t.state.accentHover, none, {});
            row(control, "pressed", t.text.onAccent, t.state.accentPressed, none, {});
            // The ring lies inside the fill.
            row(control, "focus", t.text.onAccent, t.accent, t.focus.onAccent, {t.accent});
            row(control, "fill", t.accent, s.window, none, {});
        }
        for (const QColor &around : {s.window, s.panel, s.canvas, s.menu}) {
            const QByteArray control = "tool button on " + around.name().toLatin1();
            row(control, "rest", t.text.primary, around, none, {});
            row(control, "hover", t.text.primary, s.hover, none, {});
            row(control, "pressed", t.text.primary, s.pressed, none, {});
            row(control, "focus", t.text.primary, around, t.focus.ring, {around});
            row(control, "disabled", t.text.disabled, around, none, {}, true);
        }
        row("section header", "rest", t.text.primary, s.raised, none, {});
        row("section header", "hover", t.text.primary, s.hover, none, {});
        row("section header", "pressed", t.text.primary, s.pressed, none, {});
        row("section header", "focus", t.text.primary, s.raised, t.focus.ring, {s.panel});
        row("section header", "disabled", t.text.disabled, s.panel, none, {}, true);

        // Sliders stand on the panel, and on the window while cropping.
        const QList<QColor> under{s.panel, s.canvas, s.window};
        for (const QColor &around : under) {
            const QByteArray control = "slider on " + around.name().toLatin1();
            row(control, "track", t.state.track, around, none, {});
            row(control, "fill, from zero or the start", t.state.trackFill, around, t.state.trackFill, {t.state.track});
            row(control, "thumb", t.state.thumb, around, t.state.thumbBorder, {t.state.thumb});
            row(control, "thumb, hover", t.state.thumbHover, around, t.state.thumbBorder, {t.state.thumbHover});
            row(control, "thumb, pressed", t.state.thumbPressed, around, t.state.thumbBorder, {t.state.thumbPressed});
            row(control, "focus", t.focus.ring, around, t.focus.ring, {t.state.thumbBorder});
            row(control, "thumb, disabled", t.text.disabled, around, none, {}, true);
        }

        for (const char *control : {"text or number field", "combo box"}) {
            const bool field = control[0] == 't';
            const QColor rest = field ? s.sunken : s.raised;
            row(control, "rest", t.text.primary, rest, t.border.control, everywhere);
            row(control, "hover", t.text.primary, field ? s.sunken : s.hover, field ? t.border.hover : t.border.control,
                everywhere);
            row(control, "pressed", t.text.primary, field ? s.sunken : s.pressed, field ? t.accent : t.border.control,
                everywhere);
            row(control, "focus", t.text.primary, rest, t.focus.ring, everywhere);
            row(control, "disabled", t.text.disabled, s.panel, none, {}, true);
        }
        row("text or number field", "placeholder", t.text.secondary, s.sunken, none, {});
        row("text or number field", "selected text", t.text.onAccent, t.accent, none, {});
        // A slider's number says where the field is, so its edge at rest only decorates.
        row("slider's number", "rest", t.text.secondary, s.sunken, none, {});
        row("slider's number", "hover", t.text.secondary, s.sunken, t.border.hover, {s.panel, s.window});

        row("check box", "rest", t.text.primary, s.panel, t.border.control, {s.sunken, s.panel, s.dialog});
        row("check box", "hover", t.text.primary, s.panel, t.border.control, {s.hover});
        row("check box", "pressed", t.text.primary, s.panel, t.border.control, {s.pressed});
        row("check box", "focus", t.text.primary, s.panel, t.focus.ring, {s.panel, s.dialog});
        row("check box", "checked", t.text.onAccent, t.accent, t.accent, {s.panel, s.dialog});
        row("check box", "checked, hover", t.text.onAccent, t.state.accentHover, t.state.accentHover, {s.panel, s.dialog});
        row("check box", "checked, pressed", t.text.onAccent, t.state.accentPressed, t.state.accentPressed,
            {s.panel, s.dialog});
        row("check box", "disabled", t.text.disabled, s.panel, none, {}, true);

        row("menu item", "rest", t.text.primary, s.menu, none, {});
        row("menu item", "hover", t.text.primary, s.hover, none, {});
        row("menu item", "pressed", t.text.primary, s.pressed, none, {});
        row("menu item", "focus", t.text.primary, s.hover, t.focus.ring, {s.menu});
        row("menu item", "checked", t.text.onAccent, t.accent, t.accent, {s.menu, s.hover});
        row("menu item", "disabled", t.text.disabled, s.menu, none, {}, true);

        // One background, on the window in either place.
        for (const char *control : {"filmstrip tile", "grid tile"}) {
            row(control, "rest", t.text.primary, s.card, none, {});
            row(control, "hover", t.text.primary, s.hover, none, {});
            row(control, "pressed", t.text.primary, s.pressed, none, {});
            row(control, "chosen", t.text.primary, s.selected, t.accent, {s.window});
            row(control, "chosen and focus", t.text.primary, s.selected, t.focus.ring, {s.selected, s.window});
            row(control, "disabled", t.text.disabled, s.window, none, {}, true);
        }
        // On the photo; markChecksShowOnAnyPhoto in the UI tests has the pictures.
        row("mark on a grid tile", "marked", t.text.onAccent, t.accent, none, {});
    }

    // Issue #291: a marked photo's check is drawn from the tokens checked above, and on a photo of any
    // brightness its accent or its edge stands out.
    void theMarkShowsOnAnyPhoto() {
        const DesignTokens t = DesignTokens::photoLabDark();
        const QString source = text(sourceDir + "/src/ui/LibraryGrid.qml");
        const qsizetype start = source.indexOf("objectName: \"libraryTileMark\"");
        QVERIFY(start >= 0);
        const QString badge = source.mid(start, 600);
        QVERIFY(badge.contains(" color: theme.accent\n") && badge.contains("border.color: theme.text.onAccent\n")
                && badge.contains(QRegularExpression(R"re(name: "check"\s+color: theme\.text\.onAccent\n)re")));
        QVERIFY(contrastRatio(t.text.onAccent, t.accent) >= 3.0);
        for (int gray = 0; gray <= 255; ++gray) {
            const QColor photo(gray, gray, gray);
            QVERIFY2(std::max(contrastRatio(t.accent, photo), contrastRatio(t.text.onAccent, photo)) >= 3.0,
                     qPrintable(photo.name()));
        }
    }

    void controlStatesMeetWcag() {
        QFETCH(QColor, ink);
        QFETCH(QColor, fill);
        QFETCH(QColor, edge);
        QFETCH(QList<QColor>, around);
        QFETCH(bool, disabled);
        QCOMPARE(ink.alpha(), 255);
        // Words need 4.5, and icons and parts of controls 3. WCAG asks nothing of what is disabled, but
        // Photo Lab still keeps it legible.
        const bool part = QByteArray(QTest::currentDataTag()).startsWith("slider on");
        const double ratio = contrastRatio(ink, fill);
        QVERIFY2(ratio >= (disabled || part ? 3.0 : 4.5), qPrintable(QString::number(ratio)));
        if (!edge.isValid())
            return;
        for (const QColor &other : around + (part ? QList<QColor>{} : QList<QColor>{fill})) {
            // The checked box's edge is its fill.
            if (other == edge)
                continue;
            QVERIFY2(contrastRatio(edge, other) >= 3.0,
                     qPrintable(QString("%1 beside %2: %3").arg(edge.name(), other.name()).arg(contrastRatio(edge, other))));
        }
    }

    // Each state looks unlike the one it is reached from.
    void controlStatesDiffer() {
        const DesignTokens t = DesignTokens::photoLabDark();
        const auto &s = t.surface;
        for (const auto &fills : {QList<QColor>{s.raised, s.selected, s.hover, s.pressed}, QList<QColor>{s.card, s.selected, s.hover, s.pressed},
                                  QList<QColor>{t.accent, t.state.accentHover, t.state.accentPressed},
                                  QList<QColor>{t.state.thumb, t.state.thumbHover, t.state.thumbPressed, t.text.disabled},
                                  QList<QColor>{t.border.subtle, t.border.control, t.border.hover, t.focus.ring}})
            for (int i = 0; i < fills.size(); ++i)
                for (int j = 0; j < i; ++j)
                    QVERIFY2(fills[i] != fills[j], qPrintable(fills[i].name()));
        QVERIFY(t.focus.width >= 2);
        // Over a photo the ring has a dark line around it, so one of the two shows on any photo.
        for (int gray = 0; gray <= 255; ++gray) {
            const QColor photo(gray, gray, gray), line = over(photoTokens().outlineDark, photo);
            QVERIFY2(std::max(contrastRatio(t.focus.ring, photo), contrastRatio(t.focus.ring, line)) >= 3.0,
                     qPrintable(photo.name()));
        }
    }

    // Issue #255: hover and press within 100 ms, panels, sections, and menus within 120 to 200, and nothing
    // at all with either way of turning motion off.
    void motionStaysShortAndTurnsOff() {
        const auto restore = qScopeGuard([was = qgetenv("PHOTOLAB_REDUCE_MOTION"),
                                          set = qEnvironmentVariableIsSet("PHOTOLAB_REDUCE_MOTION")] {
            set ? qputenv("PHOTOLAB_REDUCE_MOTION", was) : qunsetenv("PHOTOLAB_REDUCE_MOTION");
        });
        const auto still = [](const MotionTokens &motion) {
            const QMetaObject &meta = MotionTokens::staticMetaObject;
            for (int i = 0; i < meta.propertyCount(); ++i)
                if (meta.property(i).readOnGadget(&motion).toInt() != 0)
                    return false;
            return meta.propertyCount() == 3;
        };
        for (const char *off : {"", "0"}) {
            qputenv("PHOTOLAB_REDUCE_MOTION", off);
            Theme theme;
            QVERIFY(!theme.motionOffByEnvironment() && !theme.reduceMotion());
            QVERIFY(theme.motion().feedback > 0 && theme.motion().feedback <= 100);
            QVERIFY(theme.motion().reveal >= 120 && theme.motion().reveal <= 200);
            QSignalSpy changed(&theme, &Theme::motionChanged);
            theme.setReduceMotion(true);
            QCOMPARE(changed.count(), 1);
            QVERIFY(theme.reduceMotion() && still(theme.motion()));
            theme.setReduceMotion(true);
            QCOMPARE(changed.count(), 1);
            theme.setReduceMotion(false);
            QVERIFY(!still(theme.motion()));
        }
        qputenv("PHOTOLAB_REDUCE_MOTION", "1");
        Theme theme;
        QVERIFY(theme.motionOffByEnvironment() && still(theme.motion()));
        // The variable leaves the user's own choice as it is.
        QVERIFY(!theme.reduceMotion());
    }

    void reduceMotionSurvivesAReload() {
        QTemporaryDir dir;
        const QString path = dir.filePath("ui-settings.json");
        QVERIFY(!UiSettings(path).reduceMotion());
        QVERIFY(!QFileInfo::exists(path));
        QVERIFY(write(path, R"({"version": 1, "followOmarchyTheme": true, "later": [1, 2],
            "workspace": {"theirs": 1, "developRight": {"open": false, "width": 300}}})"));
        QVERIFY(!UiSettings(path).reduceMotion());
        for (const bool reduce : {true, false}) {
            QVERIFY(UiSettings(path).setReduceMotion(reduce));
            QCOMPARE(UiSettings(path).reduceMotion(), reduce);
            const auto json = QJsonDocument::fromJson(text(path).toUtf8()).object();
            QCOMPARE(json.value("version").toInt(), 1);
            QCOMPARE(json.value("reduceMotion"), QJsonValue(reduce));
            QCOMPARE(json.value("followOmarchyTheme"), QJsonValue(true));
            QCOMPARE(json.value("later").toArray().size(), 2);
            QCOMPARE(json.value("workspace").toObject().value("theirs").toInt(), 1);
            QCOMPARE(UiSettings(path).workspace().developRight.size, 300);
            QVERIFY(!UiSettings(path).workspace().developRight.open);
        }
        // And the others, saved on their own, keep it.
        QVERIFY(UiSettings(path).setReduceMotion(true));
        QVERIFY(UiSettings(path).setFollowOmarchyTheme(false));
        QVERIFY(UiSettings(path).setWorkspace({}));
        QVERIFY(UiSettings(path).reduceMotion());
    }

    void unusableReduceMotionIsLeftAlone_data() {
        QTest::addColumn<QByteArray>("contents");
        QTest::newRow("corrupt") << QByteArray(R"({"version": 1, "reduceMotion": tr)");
        QTest::newRow("newer version") << QByteArray(R"({"version": 2, "reduceMotion": true})");
        QTest::newRow("another type") << QByteArray(R"({"version": 1, "reduceMotion": 1})");
    }

    void unusableReduceMotionIsLeftAlone() {
        QFETCH(QByteArray, contents);
        QTemporaryDir dir;
        const QString path = dir.filePath("ui-settings.json");
        QVERIFY(write(path, contents));
        const FileState before = fileState(path);
        UiSettings settings(path);
        QVERIFY(!settings.reduceMotion());
        // The choice holds until Photo Lab quits, and the file is as it was.
        QVERIFY(!settings.setReduceMotion(true));
        QVERIFY(settings.reduceMotion());
        QVERIFY(fileState(path) == before);
    }

    // The ring follows the keyboard: the keys that move the focus show it, and a press hides it.
    void focusShowsForTheKeyboardOnly() {
        Theme theme;
        QObject target;
        const auto key = [&](int code, QEvent::Type type = QEvent::KeyPress) {
            QKeyEvent event(type, code, Qt::NoModifier);
            QCoreApplication::sendEvent(&target, &event);
        };
        const auto press = [&] {
            QMouseEvent event(QEvent::MouseButtonPress, {}, QPointF(), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QCoreApplication::sendEvent(&target, &event);
        };
        QVERIFY(!theme.focusVisible());
        // A letter is a shortcut, not a way to a control.
        key(Qt::Key_J);
        QVERIFY(!theme.focusVisible());
        for (const int code : {Qt::Key_Tab, Qt::Key_Backtab, Qt::Key_Left, Qt::Key_Return}) {
            key(code);
            QVERIFY(theme.focusVisible());
            press();
            QVERIFY(!theme.focusVisible());
        }
        // A key a shortcut takes comes no further than this.
        key(Qt::Key_F7, QEvent::ShortcutOverride);
        QVERIFY(theme.focusVisible());
    }

    // Nothing around the photo tints how its colours look.
    void surfacesAreNeutralGray() {
        const DesignTokens t = DesignTokens::photoLabDark();
        const auto surfaces = colorsOf(t.surface);
        QCOMPARE(surfaces.size(), 14);
        for (const auto &[name, color] : surfaces)
            QVERIFY2(neutral(color), qPrintable(name + " is " + color.name()));
        for (const auto &[name, color] : colorsOf(t.border))
            QVERIFY2(neutral(color), qPrintable(name + " is " + color.name()));
        QCOMPARE(t.accent, QColor("#FFD60A"));
        QVERIFY(!t.light);
    }

    void typeScaleHasAtMostFiveSizes() {
        QSet<int> sizes;
        const FontSizeTokens tokens;
        const QMetaObject &meta = FontSizeTokens::staticMetaObject;
        for (int i = 0; i < meta.propertyCount(); ++i)
            sizes << meta.property(i).readOnGadget(&tokens).toInt();
        QVERIFY(!sizes.isEmpty() && sizes.size() <= 5);
        for (const int size : sizes)
            QVERIFY(size >= 11);
    }

    // The overlay is drawn by the imaging code, which doesn't know the tokens.
    void clippingTokensMatchTheOverlay() {
        QImage image(3, 1, QImage::Format_RGB32);
        image.setPixel(0, 0, qRgb(255, 255, 255));
        image.setPixel(1, 0, qRgb(0, 0, 0));
        image.setPixel(2, 0, qRgb(255, 0, 40));
        const QImage overlay = clippingOverlay(image);
        const PhotoTokens photo = photoTokens();
        QCOMPARE(overlay.pixelColor(0, 0), photo.clippedHighlights);
        QCOMPARE(overlay.pixelColor(1, 0), photo.clippedShadows);
        QCOMPARE(overlay.pixelColor(2, 0), photo.clippedBoth);
    }

    void settingsDefaultWithoutAFile() {
        QTemporaryDir dir;
        const ConfigHome config(dir.path());
        QCOMPARE(UiSettings::defaultPath(), dir.filePath("photolab/ui-settings.json"));
        QVERIFY(!UiSettings().followOmarchyTheme());
        // Reading makes no file.
        QVERIFY(!QFileInfo::exists(UiSettings::defaultPath()));
    }

    void settingsSurviveAReload() {
        QTemporaryDir dir;
        const ConfigHome config(dir.path());
        for (const bool follow : {true, false}) {
            QVERIFY(UiSettings().setFollowOmarchyTheme(follow));
            const auto json = QJsonDocument::fromJson(text(UiSettings::defaultPath()).toUtf8()).object();
            QCOMPARE(json.value("version").toInt(), 1);
            QCOMPARE(json.value("followOmarchyTheme"), QJsonValue(follow));
            QCOMPARE(UiSettings().followOmarchyTheme(), follow);
        }
    }

    void settingsKeepWhatTheyDontKnow() {
        QTemporaryDir dir;
        const QString path = dir.filePath("ui-settings.json");
        QVERIFY(write(path, R"({"version": 1, "later": [1, 2]})"));
        UiSettings settings(path);
        QVERIFY(!settings.followOmarchyTheme());
        QVERIFY(settings.setFollowOmarchyTheme(true));
        const auto json = QJsonDocument::fromJson(text(path).toUtf8()).object();
        QCOMPARE(json.value("later").toArray().size(), 2);
        QVERIFY(UiSettings(path).followOmarchyTheme());
    }

    void unusableSettingsAreLeftAlone_data() {
        QTest::addColumn<QByteArray>("contents");
        QTest::newRow("empty") << QByteArray();
        QTest::newRow("corrupt") << QByteArray(R"({"version": 1, "followOmarchyTheme": tr)");
        QTest::newRow("not an object") << QByteArray("[true]");
        QTest::newRow("no version") << QByteArray(R"({"followOmarchyTheme": true})");
        QTest::newRow("newer version") << QByteArray(R"({"version": 2, "followOmarchyTheme": true})");
        QTest::newRow("version of another type") << QByteArray(R"({"version": "1", "followOmarchyTheme": true})");
        QTest::newRow("setting of another type") << QByteArray(R"({"version": 1, "followOmarchyTheme": "yes"})");
    }

    void unusableSettingsAreLeftAlone() {
        QFETCH(QByteArray, contents);
        QTemporaryDir dir;
        const QString path = dir.filePath("ui-settings.json");
        QVERIFY(write(path, contents));
        const FileState before = fileState(path);
        UiSettings settings(path);
        QVERIFY(!settings.followOmarchyTheme());
        QVERIFY(fileState(path) == before);
        // A choice made then holds until Photo Lab quits, and says that it wasn't saved.
        QVERIFY(!settings.setFollowOmarchyTheme(true));
        QVERIFY(settings.followOmarchyTheme());
        QVERIFY(fileState(path) == before);
        QCOMPARE(QDir(dir.path()).entryList(QDir::Files | QDir::Hidden), QStringList{"ui-settings.json"});
    }

    void unreadableSettingsAreLeftAlone() {
        QTemporaryDir dir;
        // A folder in its place can't be read as a file by anyone, root included.
        const QString path = dir.filePath("ui-settings.json");
        QVERIFY(QDir().mkpath(path));
        UiSettings settings(path);
        QVERIFY(!settings.followOmarchyTheme());
        QVERIFY(!settings.setFollowOmarchyTheme(true));
        QVERIFY(QFileInfo(path).isDir());
    }

    // The layout (issue #254): kept in the same file, beside what is already there.
    void layoutSurvivesAReload() {
        QTemporaryDir dir;
        const QString path = dir.filePath("ui-settings.json");
        QVERIFY(write(path, R"({"version": 1, "followOmarchyTheme": true, "later": 5,
            "workspace": {"theirs": 1, "filmstrip": {"dock": "top"}, "sections": {"future": false}}})"));
        {
            UiSettings settings(path);
            WorkspaceLayout layout(nullptr, &settings);
            QVERIFY(layout.developLeftOpen() && layout.developRightOpen() && layout.libraryLeftOpen()
                    && layout.filmstripOpen());
            QCOMPARE(layout.developLeftWidth(), 220);
            QCOMPARE(layout.developRightWidth(), 272);
            QCOMPARE(layout.libraryLeftWidth(), 220);
            QCOMPARE(layout.filmstripHeight(), 77);
            QVERIFY(layout.sections()["develop"].toBool() && !layout.sections()["color"].toBool());
            layout.setDevelopLeftOpen(false);
            layout.setDevelopRightWidth(300);
            // Sizes stay within their limits.
            layout.setLibraryLeftWidth(5000);
            layout.setFilmstripHeight(1);
            layout.setFilmstripOpen(false);
            layout.setSection("color", true);
            layout.setSection("nonsense", true);
            QVERIFY(!layout.sections().contains("nonsense"));
            // Written a moment later, once.
            QVERIFY(!text(path).contains("developLeft"));
            QTRY_VERIFY(text(path).contains("developLeft"));
            // And what is still waiting is written on quitting.
            layout.setSection("history", false);
        }
        const auto json = QJsonDocument::fromJson(text(path).toUtf8()).object();
        const auto kept = json.value("workspace").toObject();
        QCOMPARE(json.value("version").toInt(), 1);
        QCOMPARE(json.value("later").toInt(), 5);
        QCOMPARE(json.value("followOmarchyTheme"), QJsonValue(true));
        QCOMPARE(kept.value("theirs").toInt(), 1);
        QCOMPARE(kept.value("filmstrip").toObject().value("dock").toString(), QString("top"));
        QCOMPARE(kept.value("sections").toObject().value("future"), QJsonValue(false));
        QCOMPARE(kept.value("developRight").toObject().value("width").toInt(), 300);

        UiSettings settings(path);
        QVERIFY(settings.followOmarchyTheme());
        WorkspaceLayout layout(nullptr, &settings);
        QVERIFY(!layout.developLeftOpen() && layout.developRightOpen() && !layout.filmstripOpen());
        QCOMPARE(layout.developRightWidth(), 300);
        QCOMPARE(layout.libraryLeftWidth(), 360);
        QCOMPARE(layout.filmstripHeight(), 60);
        QVERIFY(layout.sections()["color"].toBool() && !layout.sections()["history"].toBool());
        // The theme's choice, saved on its own, keeps the layout.
        QVERIFY(UiSettings(path).setFollowOmarchyTheme(false));
        QCOMPARE(UiSettings(path).workspace().developRight.size, 300);
    }

    void layoutReadsSizesWithinTheirLimits() {
        QTemporaryDir dir;
        const QString path = dir.filePath("ui-settings.json");
        QVERIFY(write(path, R"({"version": 1, "workspace": {"developLeft": {"width": 3}, "developRight": {"width": 9999},
            "filmstrip": {"height": 1e300}}})"));
        const UiSettings settings(path);
        QCOMPARE(settings.workspace().developLeft.size, WorkspaceSettings::leftLimits.minimum);
        QCOMPARE(settings.workspace().developRight.size, WorkspaceSettings::rightLimits.maximum);
        QCOMPARE(settings.workspace().filmstrip.size, WorkspaceSettings::filmstripLimits.maximum);
        QVERIFY(settings.workspace().developLeft.open);
    }

    void unusableLayoutsAreLeftAlone_data() {
        QTest::addColumn<QByteArray>("contents");
        QTest::newRow("corrupt") << QByteArray(R"({"version": 1, "workspace": {)");
        QTest::newRow("newer version") << QByteArray(R"({"version": 2, "workspace": {"developLeft": {"open": false}}})");
        QTest::newRow("layout of another type") << QByteArray(R"({"version": 1, "workspace": []})");
        QTest::newRow("panel of another type") << QByteArray(R"({"version": 1, "workspace": {"developLeft": false}})");
        QTest::newRow("size of another type") << QByteArray(R"({"version": 1, "workspace": {"developLeft": {"width": "9"}}})");
        QTest::newRow("section of another type") << QByteArray(R"({"version": 1, "workspace": {"sections": {"color": 1}}})");
    }

    void unusableLayoutsAreLeftAlone() {
        QFETCH(QByteArray, contents);
        QTemporaryDir dir;
        const QString path = dir.filePath("ui-settings.json");
        QVERIFY(write(path, contents));
        const FileState before = fileState(path);
        {
            UiSettings settings(path);
            WorkspaceLayout layout(nullptr, &settings);
            QSignalSpy notSaved(&layout, &WorkspaceLayout::notSaved);
            QVERIFY(layout.developLeftOpen());
            QCOMPARE(layout.developLeftWidth(), 220);
            // A change holds until Photo Lab quits, and says once that it isn't saved.
            layout.setDevelopLeftOpen(false);
            QTRY_COMPARE(notSaved.count(), 1);
            layout.setSection("color", true);
            QTest::qWait(400);
            QCOMPARE(notSaved.count(), 1);
            QVERIFY(!layout.developLeftOpen() && layout.sections()["color"].toBool());
        }
        QVERIFY(fileState(path) == before);
    }

    // Off, which is the default, nothing of Omarchy or Hyprland is read, run, or connected to.
    void ignoresOmarchyByDefault() {
        QTemporaryDir dir, hypr;
        QVERIFY(writeOmarchyPalette(dir.path(), "#112233"));
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));

        QTest::failOnWarning();
        Theme theme(dir.path(), nullptr, command, events.fullServerName());
        QSignalSpy changed(&theme, &Theme::changed);
        QVERIFY(!theme.followOmarchyTheme());
        QVERIFY(writeOmarchyPalette(dir.path(), "#445566"));
        QTest::qWait(300);
        QCOMPARE(theme.accent(), QColor("#FFD60A"));
        QCOMPARE(theme.background(), DesignTokens::photoLabDark().surface.window);
        QCOMPARE(theme.radius(), RadiusTokens().control);
        QVERIFY(theme.colors().isEmpty());
        QCOMPARE(changed.count(), 0);
        QCOMPARE(lines(hypr.filePath("calls")), 0);
        QVERIFY(!events.hasPendingConnections());
    }

    void followsOmarchyLiveAndLetsGo() {
        QTemporaryDir dir, hypr;
        QVERIFY(writeOmarchyPalette(dir.path(), "#112233"));
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));
        Theme theme(dir.path(), nullptr, command, events.fullServerName());
        QSignalSpy toggled(&theme, &Theme::followOmarchyThemeChanged);

        theme.setFollowOmarchyTheme(true);
        QCOMPARE(toggled.count(), 1);
        QCOMPARE(theme.accent(), QColor("#112233"));
        QCOMPARE(theme.background(), QColor("#101820"));
        QCOMPARE(theme.foreground(), QColor("#e0e8f0"));
        QTRY_COMPARE(theme.radius(), 4);
        QTRY_VERIFY(events.hasPendingConnections());
        QLocalSocket *hyprland = events.nextPendingConnection();
        // Asked at the start and on connecting; settled before it is let go.
        QTRY_COMPARE(lines(hypr.filePath("calls")), 2);
        QVERIFY(writeOmarchyPalette(dir.path(), "#445566"));
        QTRY_COMPARE(theme.accent(), QColor("#445566"));

        // Off again: Photo Lab's own at once, and no more watching.
        theme.setFollowOmarchyTheme(false);
        QCOMPARE(toggled.count(), 2);
        const DesignTokens own = DesignTokens::photoLabDark();
        QCOMPARE(theme.accent(), own.accent);
        QCOMPARE(theme.background(), own.surface.window);
        QCOMPARE(theme.foreground(), own.text.primary);
        QCOMPARE(theme.radius(), own.radii.control);
        QVERIFY(theme.colors().isEmpty());
        QTRY_COMPARE(hyprland->state(), QLocalSocket::UnconnectedState);
        const int calls = lines(hypr.filePath("calls"));
        QSignalSpy changed(&theme, &Theme::changed);
        QVERIFY(writeOmarchyPalette(dir.path(), "#778899"));
        // Past the first reconnect too.
        QTest::qWait(1300);
        QCOMPARE(changed.count(), 0);
        QCOMPARE(lines(hypr.filePath("calls")), calls);
        QVERIFY(!events.hasPendingConnections());

        // And on once more, with the theme as it is by then.
        theme.setFollowOmarchyTheme(true);
        QCOMPARE(theme.accent(), QColor("#778899"));
        QTRY_COMPARE(theme.radius(), 4);
    }

    // The switch in the window's settings menu, and the same one in More where the toolbar is collapsed.
    void theMenuSwitchesTheThemeLive() {
        QTemporaryDir dir;
        QVERIFY(writeOmarchyPalette(dir.path(), "#112233"));
        Theme theme(dir.path());
        Backend backend;
        CatalogTestPicker picker;
        backend.setPicker(&picker);
        QQmlApplicationEngine engine;
        engine.addImageProvider("photos", new PhotoProvider(backend));
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("workspace", new WorkspaceLayout(&engine));
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        window->resize(1500, 900);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        QCOMPARE(window->color(), DesignTokens::photoLabDark().surface.window);

        // With a catalog, as the app runs: without one there is no Catalog button, and the whole toolbar
        // can fit even the smallest window.
        backend.openCatalog(dir.filePath("catalog.sqlite3"));
        QTRY_VERIFY(backend.catalogEnabled() && !backend.busy() && !backend.catalogSaving());

        auto *settings = item(window->contentItem(), "settingsButton");
        auto *more = item(window->contentItem(), "moreActions");
        QVERIFY(settings && more);
        const auto toggle = [&](QQuickItem *opener, const char *menuName, const char *entryName, bool expected) {
            QVERIFY(QMetaObject::invokeMethod(opener, "clicked"));
            auto *menu = opener->findChild<QObject *>(menuName);
            QVERIFY2(menu, menuName);
            QTRY_VERIFY(menu->property("opened").toBool());
            auto *entry = menu->findChild<QQuickItem *>(entryName);
            QVERIFY2(entry, entryName);
            QCOMPARE(entry->property("checked").toBool(), !expected);
            QTest::mouseClick(window, Qt::LeftButton, {}, sceneRect(entry).center().toPoint());
            QTRY_COMPARE(theme.followOmarchyTheme(), expected);
            QCOMPARE(entry->property("checked").toBool(), expected);
            QCOMPARE(window->color(), expected ? QColor("#101820") : DesignTokens::photoLabDark().surface.window);
            QTRY_VERIFY(!menu->property("visible").toBool());
        };
        QTRY_VERIFY(settings->isVisible() && !more->isVisible());
        toggle(settings, "settingsMenu", "followOmarchyTheme", true);
        if (QTest::currentTestFailed())
            return;
        toggle(settings, "settingsMenu", "followOmarchyTheme", false);
        if (QTest::currentTestFailed())
            return;
        window->resize(680, 700);
        QTRY_VERIFY(more->isVisible() && !settings->isVisible());
        toggle(more, "moreMenu", "moreFollowOmarchyTheme", true);
        if (QTest::currentTestFailed())
            return;

        // A choice that couldn't be saved says so.
        emit theme.followOmarchyThemeNotSaved();
        QVERIFY(!window->property("pasteMessage").toString().isEmpty());
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
    }

    // Colours, corners, type sizes, and glyph icons come from the tokens and the icons, never a panel.
    void qmlUsesTheTokens() {
        const QStringList files = filesUnder(sourceDir + "/src/ui", "*.qml");
        QVERIFY(files.size() > 40);
        struct Rule {
            const char *what;
            QRegularExpression pattern;
        };
        // \x22 and \x27 are the quotes. Written out in these raw strings, they could leave moc looking for
        // the end of a literal, and it then skips the whole class.
        const QList<Rule> rules{
            {"a hex colour", QRegularExpression(R"re([\x22\x27`]#[0-9a-fA-F]{3,8}\b)re")},
            {"a colour function", QRegularExpression(R"re(\b(rgba?|hsla?)\s*\(|\bQt\.(rgba|tint|lighter|darker)\s*\()re")},
            {"a numeric font size", QRegularExpression(R"re(\b(pixelSize|pointSize)\s*:\s*[0-9.])re")},
            {"a numeric radius", QRegularExpression(R"re((^|[\s;{])radius\s*:\s*[0-9.])re")},
            {"a glyph for an icon", QRegularExpression(R"re([\x22\x27][×✕✖−+▾▼▸▶⚙][\x22\x27]|\\u(00d7|2212|25[0-9a-f]{2}))re",
                                                       QRegularExpression::CaseInsensitiveOption)},
            {"the Material style", QRegularExpression(R"re(\bMaterial\b)re")},
            {"a letter for an icon", QRegularExpression(R"re(\btext\s*:\s*(qsTr\()?[\x22\x27][xX<>*+-][\x22\x27])re")},
            {"a numeric duration", QRegularExpression(R"re(\bduration\s*:\s*[0-9])re")},
        };
        static const QRegularExpression literal(R"re("([a-z]+)"|'([a-z]+)')re");
        QStringList problems;
        for (const QString &file : files) {
            const QStringList source = text(file).split('\n');
            for (int i = 0; i < source.size(); ++i) {
                const QString line = withoutComment(source[i]);
                const QString where = QString("%1:%2: ").arg(QFileInfo(file).fileName()).arg(i + 1);
                for (const auto &[what, pattern] : rules)
                    if (line.contains(pattern))
                        problems << where + what;
                auto words = literal.globalMatch(line);
                while (words.hasNext()) {
                    const auto word = words.next();
                    const QString name = word.captured(1) + word.captured(2);
                    if (QColor::isValidColorName(name))
                        problems << where + "the colour name " + name;
                }
            }
        }
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    // Issue #255: the only things that move are a fill's colour, a panel, section, or menu fading in, a
    // section's chevron, a scroll bar, and the busy arc. Nothing moves the photo, a slider, or a size.
    void onlyTheInterfaceMoves() {
        static const QRegularExpression moves(R"re(\b(Behavior|[A-Z]\w*(Animation|Animator)|Transition)\b(\s+on\s+([\w.]+))?)re");
        const QSet<QString> shared{"FeedbackBehavior.qml", "RevealAnimation.qml", "MenuTransition.qml"};
        const QHash<QString, QStringList> allowed{{"PanelSection.qml", {"rotation"}}, {"AppScrollBar.qml", {"opacity"}},
                                                  {"AppBusyIndicator.qml", {"rotation"}}};
        int found = 0;
        for (const QString &file : filesUnder(sourceDir + "/src/ui", "*.qml")) {
            const QString name = QFileInfo(file).fileName();
            for (const QString &line : text(file).split('\n')) {
                const auto match = moves.match(withoutComment(line));
                if (!match.hasMatch() || shared.contains(name))
                    continue;
                ++found;
                const QString type = match.captured(1), on = match.captured(4);
                const bool ours = type == "RevealAnimation" || type == "MenuTransition" || type == "Transition"
                    || (type == "NumberAnimation" && allowed.contains(name)) || allowed.value(name).contains(on);
                QVERIFY2(ours, qPrintable(name + ": " + line));
            }
            for (const QString &line : text(file).split('\n'))
                if (line.contains("FeedbackBehavior on"))
                    QVERIFY2(line.contains("FeedbackBehavior on color {}"), qPrintable(name + ": " + line));
        }
        QVERIFY(found > 5);
    }

    // Every icon-only button says what it does, which its tooltip repeats, and the ones that remove stay out
    // of the Tab order, since Delete does the same.
    void iconButtonsAreNamed() {
        int buttons = 0, removers = 0;
        for (const QString &file : filesUnder(sourceDir + "/src/ui", "*.qml")) {
            const QString source = text(file);
            static const QRegularExpression start(R"re(\bIconButton \{)re");
            auto found = start.globalMatch(source);
            while (found.hasNext()) {
                const auto at = found.next();
                int depth = 1;
                qsizetype end = at.capturedEnd();
                while (end < source.size() && depth > 0) {
                    depth += source[end] == '{' ? 1 : source[end] == '}' ? -1 : 0;
                    ++end;
                }
                const QString body = source.mid(at.capturedStart(), end - at.capturedStart());
                ++buttons;
                QVERIFY2(body.contains("Accessible.name:") && body.contains("iconName:"), qPrintable(file + ": " + body));
                if (body.contains("iconName: \"close\"")) {
                    ++removers;
                    QVERIFY2(body.contains("focusPolicy: Qt.NoFocus"), qPrintable(file + ": " + body));
                }
            }
        }
        QVERIFY(buttons >= 9);
        QCOMPARE(removers, 3);
        QVERIFY(text(sourceDir + "/src/ui/IconButton.qml").contains("IconTip { control: button }"));
    }

    // A token misspelled in QML is only undefined there, so each is looked up here.
    void qmlNamesRealTokens() {
        const QHash<QString, const QMetaObject *> groups{
            {"surface", &SurfaceTokens::staticMetaObject}, {"text", &TextTokens::staticMetaObject},
            {"border", &BorderTokens::staticMetaObject}, {"focus", &FocusTokens::staticMetaObject},
            {"state", &StateTokens::staticMetaObject}, {"photo", &PhotoTokens::staticMetaObject},
            {"spacing", &SpacingTokens::staticMetaObject}, {"radii", &RadiusTokens::staticMetaObject},
            {"fontSize", &FontSizeTokens::staticMetaObject}, {"fontWeight", &FontWeightTokens::staticMetaObject},
            {"motion", &MotionTokens::staticMetaObject}};
        static const QRegularExpression use(R"re(\btheme\.([a-zA-Z]+)(?:\.([a-zA-Z]+))?)re");
        int uses = 0;
        for (const QString &file : filesUnder(sourceDir + "/src/ui", "*.qml")) {
            const QStringList source = text(file).split('\n');
            for (int i = 0; i < source.size(); ++i) {
                auto found = use.globalMatch(withoutComment(source[i]));
                while (found.hasNext()) {
                    const auto token = found.next();
                    const QByteArray group = token.captured(1).toLatin1(), name = token.captured(2).toLatin1();
                    const QString where = QString("%1:%2: %3").arg(QFileInfo(file).fileName()).arg(i + 1)
                                              .arg(token.captured());
                    ++uses;
                    QVERIFY2(Theme::staticMetaObject.indexOfProperty(group) >= 0, qPrintable(where));
                    if (const QMetaObject *tokens = groups.value(token.captured(1)))
                        QVERIFY2(tokens->indexOfProperty(name) >= 0, qPrintable(where));
                }
            }
        }
        QVERIFY(uses > 100);
    }

    // What isn't in the resources loads from the source tree in no build.
    void resourcesHoldEveryQmlFileAndIcon() {
        const QDir ui(sourceDir + "/src/ui");
        for (const QString &file : filesUnder(ui.path(), "*.qml") + filesUnder(ui.path(), "*.svg"))
            QVERIFY2(QFile::exists(":/" + ui.relativeFilePath(file)), qPrintable(file));
        for (const QString &icon : filesUnder(ui.path() + "/icons", "*.svg")) {
            // One set: the same grid and stroke, and drawn by the SVG plugin at any size.
            QVERIFY2(text(icon).contains(R"(viewBox="0 0 16 16")") && text(icon).contains(R"(stroke-width="1.5")"),
                     qPrintable(icon));
            QImageReader reader(icon);
            reader.setScaledSize(QSize(32, 32));
            const QImage image = reader.read();
            QCOMPARE(image.size(), QSize(32, 32));
            QVERIFY(image.hasAlphaChannel());
        }
        // Every icon named in QML is one of them.
        static const QRegularExpression named(R"re(\b(?:iconName|name)\s*:\s*"([a-z-]+)"\s*$)re");
        for (const QString &file : {ui.filePath("AppComboBox.qml"), ui.filePath("AppMenuItem.qml"),
                                    ui.filePath("AppSpinBox.qml"), ui.filePath("EditorToolbar.qml"),
                                    ui.filePath("KeywordEditor.qml"), ui.filePath("MaskPanel.qml"),
                                    ui.filePath("PhotoReview.qml"), ui.filePath("AdjustmentPanel.qml"),
                                    ui.filePath("PanelHeader.qml")})
            for (const QString &line : text(file).split('\n'))
                if (const auto match = named.match(line); match.hasMatch())
                    QVERIFY2(QFile::exists(":/icons/" + match.captured(1) + ".svg"), qPrintable(file + ": " + line));
    }

    void desktopFileListsWhatOpens() {
        const QStringList entry = text(sourceDir + "/share/photolab.desktop").split('\n', Qt::SkipEmptyParts);
        QCOMPARE(entry.value(0), QString("[Desktop Entry]"));
        QStringList types;
        for (const QString &line : entry) {
            // English only, so no key has a language.
            QVERIFY2(!line.section('=', 0, 0).contains('[') || line == entry.first(), qPrintable(line));
            if (line.startsWith("MimeType="))
                types = line.mid(9).split(';', Qt::SkipEmptyParts);
        }
        QCOMPARE(entry.count("Exec=photolab open %F"), 1);
        QCOMPARE(QSet<QString>(types.begin(), types.end()).size(), types.size());

        // A RAW type ends in its extension; .raw is Panasonic's.
        QStringList expected{"image/jpeg", "image/png", "image/tiff", "image/webp", "image/bmp", "image/gif",
                             "image/avif"};
        QStringList raw;
        for (const QString &type : types)
            if (type.startsWith("image/x-"))
                raw << type.section('-', -1);
            else
                QVERIFY2(expected.removeOne(type), qPrintable(type));
        QVERIFY2(expected.isEmpty(), qPrintable(expected.join(' ')));
        QStringList extensions = rawPhotoExtensions();
        raw.sort();
        extensions.sort();
        QCOMPARE(raw, extensions);
    }
};

QTEST_MAIN(ThemeTests)
#include "theme_tests.moc"
