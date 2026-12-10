#include "cli.h"
#include "imaging/develop.h"
#include "imaging/photo_io.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTextStream>
#include <limits>

namespace {
const char *help = R"(Photo Lab 0.1.0
photolab open [PHOTO...]
photolab check INPUT [--json]
photolab export INPUT OUTPUT [--exposure EV] [--contrast N] [--highlights N]
    [--shadows N] [--saturation N] [--warmth N] [--rotate DEGREES]
    [--crop X,Y,WIDTH,HEIGHT] [--texture N] [--clarity N] [--dehaze N]
    [--vignette N] [--grain N] [--glow N] [--overwrite] [--json]
photolab skill install [--json]

OUTPUT must end in .jpg, .jpeg, or .png. Export refuses an existing OUTPUT
unless --overwrite is given, and never replaces INPUT. Exposure is -3 to 3 EV, other
adjustments are -100 to 100 (grain and glow are 0 to 100).
Rotation is 0, 90, 180, or 270 degrees.
Crop uses zero-based pixel coordinates after rotation.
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

bool isCommandLine(const QStringList &args) {
    // Global flags may come before the command, so they do not decide between the CLI and the GUI.
    for (const auto &arg : args) {
        if (arg != "--json" && arg != "--overwrite")
            return isCommand(arg);
    }
    return false;
}

int runCommand(QStringList args) {
    const bool json = args.removeAll("--json") > 0;
    const bool overwrite = args.removeAll("--overwrite") > 0;
    if (args.isEmpty())
        return fail("Invalid arguments. See photolab --help.", json);
    const QString command = args.takeFirst();
    if (overwrite && command != "export")
        return fail("--overwrite only applies to export.", json);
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
    const bool exporting = command == "export";
    if ((command == "check" && args.size() != 1) || (exporting && args.size() < 2))
        return fail("Invalid arguments. See photolab --help.", json);

    const QString input = args.takeFirst();
    QString output;
    Adjustments edits;
    if (exporting) {
        output = args.takeFirst();
        if (output.isEmpty())
            return fail("Choose a destination filename for export.", json);
        if (sameFile(input, output))
            return fail("Choose a different filename to protect the original.", json);
        const QFileInfo destination(output);
        if (!overwrite && (destination.exists() || destination.isSymLink()))
            return fail("The destination already exists. Choose a new filename or pass --overwrite.", json);
        const QStringList controls{"--exposure", "--contrast", "--highlights", "--shadows", "--saturation", "--warmth",
                                   "--texture", "--clarity", "--dehaze", "--vignette", "--grain", "--glow"};
        while (args.size() >= 2) {
            const auto option = args.takeFirst();
            const auto argument = args.takeFirst();
            if (option == "--crop") {
                const auto parts = argument.split(',');
                std::array<int, 4> coordinates{};
                bool valid = parts.size() == qsizetype(coordinates.size());
                for (qsizetype i = 0; valid && i < parts.size(); ++i) {
                    bool ok;
                    coordinates[i] = parts[i].toInt(&ok);
                    valid = ok && coordinates[i] >= (i < 2 ? 0 : 1);
                }
                if (!valid)
                    return fail("Crop requires X,Y,WIDTH,HEIGHT.", json);
                if (coordinates[2] > std::numeric_limits<int>::max() - coordinates[0] ||
                    coordinates[3] > std::numeric_limits<int>::max() - coordinates[1])
                    return fail("Crop exceeds the photo bounds.", json);
                edits.crop = QRect(coordinates[0], coordinates[1], coordinates[2], coordinates[3]);
                continue;
            }
            bool ok;
            const auto value = argument.toDouble(&ok);
            const auto index = controls.indexOf(option);
            if (!ok || !qIsFinite(value))
                return fail("Invalid value for " + option, json);
            if (option == "--rotate" && (value == 0 || value == 90 || value == 180 || value == 270))
                edits.rotation = int(value) / 90;
            else if (index >= 0) {
                const auto control = static_cast<Adjustments::Control>(index);
                const double sliderValue = control == Adjustments::Exposure ? value * 100 : value;
                if (sliderValue < Adjustments::minimum(control) || sliderValue > Adjustments::maximum(control))
                    return fail("Invalid option or value: " + option, json);
                edits.values[index] = qRound(sliderValue);
            } else {
                return fail("Invalid option or value: " + option, json);
            }
        }
        if (!args.isEmpty())
            return fail("Missing value for " + args.first(), json);
    }
    const QImage source = readPhoto(input);
    if (source.isNull())
        return fail("Could not open the input photo.", json);
    const QRect bounds(QPoint(), rotatedSize(source.size(), edits.rotation));
    if (!edits.crop.isEmpty() && !bounds.contains(edits.crop))
        return fail("Crop exceeds the photo bounds.", json);
    const QImage result = exporting ? developPhoto(source, edits) : source;
    if (exporting && !writePhoto(result, output, overwrite)) {
        const QFileInfo destination(output);
        if (!overwrite && (destination.exists() || destination.isSymLink()))
            return fail("The destination already exists. Choose a new filename or pass --overwrite.", json);
        return fail("Export failed. Choose a writable JPEG or PNG destination.", json);
    }
    report({{"path", exporting ? output : input}, {"width", result.width()}, {"height", result.height()}},
           QString("%1 × %2").arg(result.width()).arg(result.height()), json);
    return 0;
}
