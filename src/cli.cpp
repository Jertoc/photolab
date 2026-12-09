#include "cli.h"
#include "photo.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTextStream>

namespace {
const char *help = R"(Photo Lab 0.1.0
photolab open [PHOTO...]
photolab check INPUT [--json]
photolab export INPUT OUTPUT [--exposure EV] [--contrast N] [--highlights N]
    [--shadows N] [--saturation N] [--warmth N] [--rotate DEGREES] [--json]
photolab skill install [--json]

OUTPUT must end in .jpg, .jpeg, or .png. Exposure is -3 to 3 EV, other
adjustments are -100 to 100, and rotation is 0, 90, 180, or 270 degrees.
)";

int fail(const QString &message, bool json) {
    QTextStream err(stderr);
    if (json)
        err << QJsonDocument(QJsonObject{{"error", message}}).toJson(QJsonDocument::Compact);
    else
        err << message.toUtf8();
    err << '\n';
    return 1;
}

void report(const QJsonObject &result, const QString &message, bool json) {
    QTextStream out(stdout);
    if (json)
        out << QJsonDocument(result).toJson(QJsonDocument::Compact);
    else
        out << message;
    out << '\n';
}

int installSkill(bool json) {
    const QString codexHome = qEnvironmentVariable("CODEX_HOME", QDir::homePath() + "/.codex");
    const QString target = codexHome + "/skills/photolab/SKILL.md";
    if (QFileInfo::exists(target) || !QDir().mkpath(QFileInfo(target).absolutePath()))
        return fail("The skill already exists or its directory cannot be created.", json);
    QFile resource(":/agent-skill.md");
    QSaveFile output(target);
    output.setDirectWriteFallback(false);
    if (!resource.open(QIODevice::ReadOnly) || !output.open(QIODevice::WriteOnly))
        return fail("Could not open the skill for installation.", json);
    const auto content = resource.readAll();
    if (output.write(content) != content.size() || !output.commit())
        return fail("Could not install the skill.", json);
    report({{"path", target}}, target, json);
    return 0;
}
}

bool isCommand(const QString &arg) {
    return QStringList{"check", "export", "skill", "--help", "-h", "--version"}.contains(arg);
}

int runCommand(QStringList args) {
    const bool json = args.removeAll("--json") > 0;
    const QString command = args.takeFirst();
    if (command == "--help" || command == "-h") {
        report({{"help", help}}, QString::fromUtf8(help).trimmed(), json);
        return 0;
    }
    if (command == "--version") {
        report({{"version", "0.1.0"}}, "0.1.0", json);
        return 0;
    }
    if (command == "skill")
        return args == QStringList{"install"} ? installSkill(json) : fail("Use photolab skill install.", json);
    if ((command == "check" && args.size() != 1) || (command == "export" && args.size() < 2))
        return fail("Invalid arguments. See photolab --help.", json);

    const QString input = args.takeFirst();
    QString output;
    Adjustments edits;
    if (command == "export") {
        output = args.takeFirst();
        if (sameFile(input, output))
            return fail("Choose a different filename to protect the original.", json);
        const QStringList controls{"--exposure", "--contrast", "--highlights", "--shadows", "--saturation", "--warmth"};
        while (args.size() >= 2) {
            const auto option = args.takeFirst();
            bool ok;
            const auto value = args.takeFirst().toDouble(&ok);
            const auto index = controls.indexOf(option);
            if (!ok || !qIsFinite(value))
                return fail("Invalid value for " + option, json);
            if (option == "--rotate" && (value == 0 || value == 90 || value == 180 || value == 270))
                edits.rotation = int(value) / 90;
            else if (index == 0 && qAbs(value) <= 3)
                edits.values[index] = qRound(value * 100);
            else if (index > 0 && qAbs(value) <= 100)
                edits.values[index] = qRound(value);
            else
                return fail("Invalid option or value: " + option, json);
        }
        if (!args.isEmpty())
            return fail("Missing value for " + args.first(), json);
    }
    const QImage source = readPhoto(input);
    if (source.isNull())
        return fail("Could not open the input photo.", json);
    const QImage result = output.isEmpty() ? source : developPhoto(source, edits);
    if (!output.isEmpty() && !writePhoto(result, output))
        return fail("Export failed. Choose a writable JPEG or PNG destination.", json);
    report({{"path", output.isEmpty() ? input : output}, {"width", result.width()}, {"height", result.height()}},
           QString("%1 × %2").arg(result.width()).arg(result.height()), json);
    return 0;
}
