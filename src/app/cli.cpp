#include "cli.h"
#include "buildinfo.h"
#include "editor/catalog.h"
#include "editor/exportfile.h"
#include "editor/exportpresets.h"
#include "editor/metadatacontroller.h"
#include "editor/sidecarimport.h"
#include "imaging/cubelut.h"
#include "imaging/autotone.h"
#include "imaging/curves.h"
#include "imaging/develop.h"
#include "imaging/lens.h"
#include "imaging/lensprofile.h"
#include "imaging/photo_io.h"
#include "metadata/metadata.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QTransform>
#include <QTextStream>
#include <algorithm>
#include <cmath>
#include <limits>

namespace {
// The export options, wrapped as `photolab --help` has always shown them:
// develop controls, auto tone, the color mixer, rotation and crop, the effects, detail, the lens, then
// calibration.
QString exportUsage() {
    QStringList options;
    const auto add = [&](AdjustmentGroup group) {
        for (const auto &row : adjustmentTable)
            if (row.group == group)
                options << QString("[%1 %2]").arg(row.flag, row.cliUnit);
    };
    add(AdjustmentGroup::Develop);
    for (const char *flag : curveFlags)
        options << QString("[%1 X:Y,X:Y,...]").arg(QLatin1String(flag));
    options << "[--auto-tone]";
    add(AdjustmentGroup::Color);
    options << "[--sampled-color H,S,V,WIDTH,HUE,SATURATION,LUMINANCE]";
    options << "[--rotate DEGREES]" << "[--straighten DEGREES]" << "[--flip horizontal|vertical|both]"
            << "[--perspective-vertical -100..100]" << "[--perspective-horizontal -100..100]"
            << "[--crop X,Y,WIDTH,HEIGHT]";
    add(AdjustmentGroup::Effects);
    add(AdjustmentGroup::Detail);
    add(AdjustmentGroup::Lens);
    options << "[--lens-profile auto|none]";
    add(AdjustmentGroup::Calibration);
    options << "[--preset NAME]" << "[--name-template TEMPLATE]" << "[--format jpg|png|tif|avif|jxl]"
            << "[--quality 1-100]" << "[--sharpen off|low|standard|high]" << "[--watermark TEXT]"
            << "[--watermark-position bottom-right|bottom-left|top-right|top-left|center]"
            << "[--watermark-size 1-20]" << "[--watermark-opacity 10-100]"
            << "[--profile srgb|display-p3|adobe-rgb]" << "[--camera-profile FILE]" << "[--look FILE]" << "[--look-amount 1-100]" << "[--bit-depth 8|16]" << "[--long-edge PIXELS]" << "[--include-metadata]"
            << "[--include-location]"
            << "[--overwrite]" << "[--json]";

    QString usage, line = "photolab export INPUT OUTPUT";
    for (const auto &option : options) {
        if (line.size() + 1 + option.size() > 79) {
            usage += line + '\n';
            line = "   ";
        }
        line += ' ' + option;
    }
    return usage + line + '\n';
}

const QString &help() {
    static const QString text = QStringLiteral("Photo Lab 0.1.0\n"
                                               "photolab open [PHOTO...]\n"
                                               "photolab check INPUT [--include-location] [--json]\n")
        + exportUsage() + QStringLiteral(R"(photolab skill install [--json]
photolab catalog-version [--json]
photolab --version [--json]

OUTPUT must end in .jpg, .jpeg, .png, .tif, .tiff, .avif, .jxl, or .dng, or be
a folder (see below). TIFF is RGB, compressed losslessly. JPEG and TIFF flatten
transparency onto white; PNG, AVIF, and JPEG XL keep it. Export writes 8 bits a
channel; --bit-depth 16 reads, edits, and writes at 16 bits (AVIF holds 10),
for a PNG, TIFF, AVIF, or JPEG XL OUTPUT. A .dng OUTPUT keeps a Bayer camera RAW
INPUT's sensor data: the rotation, flips, and crop are stored as its orientation
and default crop (a photo straightened, tilted, corrected for distortion or
fringes, or through a lens profile can't be), the other adjustments are
recorded in its XMP but not applied, the metadata flags apply as for other
formats, and it takes no --long-edge, --sharpen, --watermark, --profile, or
--bit-depth 16. Export refuses an existing OUTPUT unless --overwrite is given,
and never replaces INPUT.
Exposure is -3 to 3 EV, other adjustments are -100 to 100 (grain, glow, and the
grading saturations and --lens-vignetting-midpoint are 0 to 100, the grading
hues 0 to 359, --monochrome is 0 or 1, and the detail options are as below).
--glow-style shapes the glow: glow (the default) blurs the highlights into
their surroundings; bloom spreads a broad, soft halo from the bright areas;
halation puts a narrow red-orange fringe around strong highlights, as on film;
diffusion blends in a blur of the whole photo, softening contrast and lifting
the shadows. --glow-spread widens (positive) or narrows the halo, up to 4 times
either way, and --glow-warmth tints it warmer (positive) or cooler. All three
need --glow, which sets how strong the style is.
--grain-size makes the grain coarser (positive, up to 4 times) or finer;
--grain-roughness makes it rougher, with finer specks mixed in (positive), or
smoother and softly clumped. --vignette-midpoint starts the vignette further out
(positive) or nearer the center, --vignette-feather widens (positive) or
narrows its fall-off, and --vignette-roundness takes its shape from the frame's
ellipse toward a circle (positive) or the frame's rectangle. They need --grain
or --vignette, and like them follow the cropped frame.
--lens-distortion corrects barrel (positive) or pincushion (negative)
distortion, scaling the photo up to keep it filled; --fringe-red-cyan and
--fringe-blue-yellow move the red or blue light toward or away from the center
to remove color fringes; --lens-vignetting brightens (positive) or darkens the
corners, starting further out as --lens-vignetting-midpoint rises. They correct
the whole of INPUT about its center, before the tone, rotation, and crop.
--lens-profile auto corrects INPUT's distortion, color fringes, and vignetting
first, through the Lensfun profile that matches the camera and lens in its
EXIF, at its focal length and aperture; the flags above then adjust on top. It
reports the profile, or that none matched, and is "none" when not given.
--defringe-purple and --defringe-green (0 to 100) remove purple or green
fringes along high-contrast edges, with the effects; --defringe-purple-hue and
--defringe-green-hue move the hues they take.
--sharpen-amount (0 to 150), --sharpen-radius (0.5 to 3 pixels of INPUT, 1 when
not given), --sharpen-masking, --noise-reduction, and --color-noise-reduction
(0 to 100) sharpen and reduce noise before the effects, at INPUT's full size;
--sharpen sharpens the output for its medium, after --long-edge.
--rotate turns by quarter turns (0, 90, 180, 270); --flip mirrors across the
turned photo's axes; --straighten turns it by up to 45 degrees either way
(clockwise positive, steps of 0.1); --perspective-vertical tilts it so the top
widens (positive) or narrows, and --perspective-horizontal so the right side
heightens or shortens. --crop is measured on the photo after them and must lie
inside it when straightened or tilted; without --crop, such a photo is cropped
to the largest of its own aspect.
--auto-tone sets exposure, highlights, shadows, whites, and blacks for a fuller
range, as the desktop's Auto tone does; those flags given keep their values and
the rest is found around them.
--curve-rgb, then --curve-red, --curve-green, and --curve-blue, bend the tones
through 2 to 16 X:Y points from 0 to 255, X increasing; outside the first and
last X the curve is flat.
--vibrance saturates muted colors more than vivid ones, and skin tones less.
The color mixer's --red-hue through --magenta-luminance change one color range:
red, orange, yellow, green, aqua, blue, purple, or magenta, blending into the
neighboring ranges. Hue turns the range's colors up to 30 degrees, saturation
-100 makes them gray, and luminance darkens or lightens them by up to half.
--sampled-color, up to 4 times, changes a narrow range around one color: its
HSV hue (0 to 359), saturation and value (0 to 100), the hue distance where the
range fades out (5 to 60), and the hue, saturation, and luminance shifts as
above. Colors far from its saturation or value are left alone.
--monochrome 1 makes the photo black and white; --red-gray through
--magenta-gray make each range's colors lighter or darker in it.
Color grading tints and lifts the shadows, midtones, and highlights, by
brightness, last of all: --shadow-hue, --shadow-saturation, and
--shadow-luminance, and the same for midtone and highlight. --grading-balance
gives the highlights (positive) or shadows more of the range, and
--grading-blending widens (positive) or narrows the overlap between zones.
Calibration fine-tunes how INPUT's colors develop, on top of its camera profile
or look, before the tone: --red-primary-hue, --green-primary-hue, and
--blue-primary-hue move red toward orange, green toward cyan, and blue toward
purple (positive) or the other way; --red-primary-saturation and the green and
blue ones make colors made of that primary richer (positive) or more muted.
They keep grays neutral. --shadow-tint tints the shadows magenta (positive) or
green.
Rotation is 0, 90, 180, or 270 degrees.
Crop uses zero-based pixel coordinates after rotation.
Check reports the photo's capture metadata; it includes the GPS location only
with --include-location.
Export never copies INPUT's own metadata. --include-metadata embeds the title,
caption, creator, copyright, IPTC Core fields, and keywords from INPUT's XMP
sidecar and the capture time, as XMP only; --include-location adds the GPS
location and the sidecar's place names (sublocation, city, state, country) and
implies it.
--quality sets a JPEG, AVIF, or JPEG XL OUTPUT's quality, 1 to 100 (default 95;
100 is lossless in JPEG XL). --long-edge scales the result down so its longer
side is at most PIXELS (1 to 65535); it never enlarges. An AVIF holds at most
32768 pixels a side and 268 megapixels. --preset starts from an export preset
saved in the desktop app's Export dialog, kept in $XDG_CONFIG_HOME/photolab (by
default ~/.config/photolab). --quality, --long-edge, and --sharpen override its
values, and the metadata flags add to its choices. --sharpen sharpens the
result at its final size (default off).
--watermark draws TEXT (up to 100 characters; "" for none) in white with a soft
shadow, after sharpening: at --watermark-position (default bottom-right),
--watermark-size percent of the shorter side tall (default 4), and
--watermark-opacity percent (default 60).
--profile converts the result to that color profile and embeds it (default
srgb). Display P3 and Adobe RGB read and edit INPUT in that profile, so colors
outside sRGB in INPUT or a camera RAW are kept; use one when a printer or
client asks for it.
--camera-profile develops a camera RAW INPUT through FILE, a DNG camera profile
(.dcp) or an ICC profile for the camera, instead of the built-in camera color.
--look applies FILE, a .cube 3D look, before the other adjustments, by
--look-amount percent (1 to 100, default 100).
OUTPUT may be an existing folder: the file is then named by --name-template
(or the preset's; default {name}-edited) from {name}, {date}, {time}, {title},
and {counter}, as --format (default jpg). A taken name gets the next counter,
or -2, -3, and so on, unless --overwrite.
)");
    return text;
}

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

QJsonValue jsonValue(const QString &text) { return text.isEmpty() ? QJsonValue() : QJsonValue(text); }

template <typename T> QJsonValue jsonValue(const std::optional<T> &value) {
    return value ? QJsonValue(*value) : QJsonValue();
}

// Every field is present, null when the photo doesn't record it. The location
// is personal, so it appears only when asked for.
QJsonObject metadataJson(const SourceMetadata &metadata, bool includeLocation) {
    QJsonObject object{{"capturedAt", jsonValue(metadata.capturedAt)},
                       {"utcOffsetMinutes", jsonValue(metadata.utcOffsetMinutes)},
                       {"make", jsonValue(metadata.make)},
                       {"model", jsonValue(metadata.model)},
                       {"lens", jsonValue(metadata.lens)},
                       {"focalLengthMm", jsonValue(metadata.focalLengthMm)},
                       {"fNumber", jsonValue(metadata.fNumber)},
                       {"exposureSeconds", jsonValue(metadata.exposureSeconds)},
                       {"iso", jsonValue(metadata.iso)}};
    if (includeLocation) {
        object.insert("gpsLatitude", jsonValue(metadata.gpsLatitude));
        object.insert("gpsLongitude", jsonValue(metadata.gpsLongitude));
    }
    if (!metadata.readOk)
        object.insert("error", metadata.error);
    return object;
}

// Exposure time as photographers write it: "1/250 s" when the time is within 1% of a
// whole-number fraction of a second, otherwise decimal seconds ("0.6 s", "2 s").
QString exposureText(double seconds) {
    if (seconds < 1) {
        const double reciprocal = 1 / seconds;
        const double nearest = std::round(reciprocal);
        if (nearest >= 2 && std::abs(reciprocal - nearest) <= 0.01 * reciprocal)
            return QString("1/%1 s").arg(qint64(nearest));
    }
    return QString::number(seconds, 'g', 4) + " s";
}

QString utcOffset(int minutes) {
    return QString::asprintf("%c%02d:%02d", minutes < 0 ? '-' : '+', std::abs(minutes) / 60, std::abs(minutes) % 60);
}

// One line per known detail, after the dimensions.
QString metadataText(const SourceMetadata &metadata, bool includeLocation) {
    QStringList lines;
    if (!metadata.capturedAt.isEmpty())
        lines << "Captured: " + metadata.capturedAt +
                     (metadata.utcOffsetMinutes ? utcOffset(*metadata.utcOffsetMinutes) : QString(" (no time zone)"));
    const QString camera = QStringList{metadata.make, metadata.model}.join(' ').trimmed();
    if (!camera.isEmpty())
        lines << "Camera: " + camera;
    if (!metadata.lens.isEmpty())
        lines << "Lens: " + metadata.lens;
    QStringList exposure;
    if (metadata.focalLengthMm)
        exposure << QString::number(*metadata.focalLengthMm, 'g', 4) + " mm";
    if (metadata.fNumber)
        exposure << "f/" + QString::number(*metadata.fNumber, 'g', 3);
    if (metadata.exposureSeconds)
        exposure << exposureText(*metadata.exposureSeconds);
    if (metadata.iso)
        exposure << QString("ISO %1").arg(*metadata.iso);
    if (!exposure.isEmpty())
        lines << "Exposure: " + exposure.join(", ");
    if (includeLocation && metadata.gpsLatitude && metadata.gpsLongitude)
        lines << QString("Location: %1, %2")
                     .arg(QString::number(*metadata.gpsLatitude, 'f', 6), QString::number(*metadata.gpsLongitude, 'f', 6));
    if (!metadata.readOk)
        lines << "Metadata: " + metadata.error;
    return lines.isEmpty() ? QString() : '\n' + lines.join('\n');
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
    return QStringList{"check", "export", "skill", "catalog-version", "--help", "-h", "--version"}.contains(arg);
}

QString commandName(const QStringList &args) {
    // Global flags may come before the command, so they do not decide between the CLI and the GUI.
    for (const auto &arg : args) {
        if (arg != "--json" && arg != "--overwrite" && arg != "--include-location" && arg != "--include-metadata" &&
            arg != "--auto-tone")
            return isCommand(arg) ? arg : QString();
    }
    return {};
}

bool isCommandLine(const QStringList &args) {
    return !commandName(args).isEmpty();
}

int runCommand(QStringList args) {
    const bool json = args.removeAll("--json") > 0;
    const bool overwrite = args.removeAll("--overwrite") > 0;
    const bool includeLocation = args.removeAll("--include-location") > 0;
    const bool includeMetadata = args.removeAll("--include-metadata") > 0;
    const bool autoToneRequested = args.removeAll("--auto-tone") > 0;
    if (args.isEmpty())
        return fail("Invalid arguments. See photolab --help.", json);
    const QString command = args.takeFirst();
    if (overwrite && command != "export")
        return fail("--overwrite only applies to export.", json);
    if (includeLocation && command != "check" && command != "export")
        return fail("--include-location only applies to check and export.", json);
    if (includeMetadata && command != "export")
        return fail("--include-metadata only applies to export.", json);
    if (autoToneRequested && command != "export")
        return fail("--auto-tone only applies to export.", json);
    if (command == "--help" || command == "-h") {
        report({{"help", help()}}, help().trimmed(), json);
        return 0;
    }
    if (command == "--version") {
        if (!args.isEmpty())
            return fail("Use photolab --version.", json);
        const int schema = catalogSchemaVersion();
        const QString exiv2 = exiv2Version();
        report({{"version", "0.1.0"}, {"commit", PHOTOLAB_COMMIT}, {"catalogVersion", schema}, {"exiv2", exiv2}},
               QString("Photo Lab 0.1.0\nCommit: %1\nCatalog schema: %2\nExiv2: %3")
                   .arg(PHOTOLAB_COMMIT)
                   .arg(schema)
                   .arg(exiv2),
               json);
        return 0;
    }
    if (command == "catalog-version") {
        if (!args.isEmpty())
            return fail("Use photolab catalog-version.", json);
        const int version = catalogSchemaVersion();
        report({{"catalogVersion", version}}, QString::number(version), json);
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
    // The adjustments given as flags, which --auto-tone leaves as given.
    QSet<int> givenControls;
    ExportOptions exportOptions;
    std::optional<int> quality, longEdge, sharpening, watermarkPosition, watermarkSize, watermarkOpacity, profile;
    // 16 reads, develops, and writes at 16 bits (issue #12).
    bool highBitDepth = false;
    std::optional<QString> watermarkText;
    std::optional<QString> nameTemplate, format;
    bool folderOutput = false;
    std::optional<QString> presetName;
    // A camera profile to develop a RAW through (issue #144).
    std::optional<ProfileRead> cameraProfile;
    // A look to develop through, and how much of it (issue #144, slice 5).
    std::optional<CubeLut> look;
    std::optional<int> lookAmount;
    // --lens-profile auto (issue #18, slice 3): match INPUT's lens in Lensfun's database.
    bool autoLensProfile = false, lensProfileGiven = false;
    // What export embeds: the flags, plus a preset's choices.
    bool embedMetadata = includeMetadata, embedLocation = includeLocation;
    if (exporting) {
        output = args.takeFirst();
        if (output.isEmpty())
            return fail("Choose a destination filename for export.", json);
        if (sameFile(input, output))
            return fail("Choose a different filename to protect the original.", json);
        const QFileInfo destination(output);
        // A folder is named into after the options are known; a file is checked now.
        folderOutput = destination.isDir();
        if (!folderOutput && output.endsWith('/'))
            return fail("The folder " + output + " doesn't exist.", json);
        if (!folderOutput && !overwrite && (destination.exists() || destination.isSymLink()))
            return fail("The destination already exists. Choose a new filename or pass --overwrite.", json);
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
            if (option == "--flip") {
                if (argument != "horizontal" && argument != "vertical" && argument != "both")
                    return fail("Flip requires horizontal, vertical, or both.", json);
                edits.flipHorizontal = argument != "vertical";
                edits.flipVertical = argument != "horizontal";
                continue;
            }
            if (option == "--preset") {
                presetName = argument;
                continue;
            }
            // Sampled colors (issue #14): up to 4, each H,S,V,WIDTH,HUE,SATURATION,LUMINANCE.
            if (option == "--sampled-color") {
                const auto parts = argument.split(',');
                std::array<int, Adjustments::SampledColor::FieldCount> fields{};
                bool valid = parts.size() == qsizetype(fields.size()) &&
                             edits.sampledColors.size() < std::size_t(Adjustments::MaxSampledColors);
                for (qsizetype i = 0; valid && i < parts.size(); ++i)
                    fields[i] = parts[i].trimmed().toInt(&valid);
                const auto color = Adjustments::SampledColor::fromFields(fields);
                if (!valid || !color.valid())
                    return fail("--sampled-color needs H,S,V,WIDTH,HUE,SATURATION,LUMINANCE: a hue of 0 to 359, "
                                "saturation and value of 0 to 100, a width of 5 to 60, and shifts of -100 to 100; "
                                "at most 4 of them.",
                                json);
                edits.sampledColors.push_back(color);
                continue;
            }
            // Point curves (issue #13): 2 to 16 points from 0 to 255, x increasing.
            if (const auto flag = std::find(curveFlags.cbegin(), curveFlags.cend(), option); flag != curveFlags.cend()) {
                const auto points = parseCurve(argument);
                if (!points)
                    return fail(QString("%1 needs 2 to 16 X:Y points from 0 to 255, X increasing.").arg(option), json);
                edits.curves[std::size_t(flag - curveFlags.cbegin())] = *points;
                continue;
            }
            if (option == "--name-template") {
                if (!isValidNameTemplate(argument))
                    return fail("The name template must be 1 to 200 characters without /, using only {name}, "
                                "{date}, {time}, {title}, and {counter}.",
                                json);
                nameTemplate = argument;
                continue;
            }
            if (option == "--watermark") {
                watermarkText = argument.trimmed();
                if (!isValidWatermarkText(*watermarkText))
                    return fail("The watermark must be at most 100 characters, on one line.", json);
                continue;
            }
            if (option == "--watermark-position") {
                static const QStringList positions{"bottom-right", "bottom-left", "top-right", "top-left", "center"};
                if (!positions.contains(argument))
                    return fail("The watermark position must be bottom-right, bottom-left, top-right, top-left, or "
                                "center.",
                                json);
                watermarkPosition = int(positions.indexOf(argument));
                continue;
            }
            if (option == "--watermark-size" || option == "--watermark-opacity") {
                bool ok;
                const int value = argument.toInt(&ok);
                if (option == "--watermark-size") {
                    if (!ok || value < Watermark::minimumSize || value > Watermark::maximumSize)
                        return fail("The watermark size must be a whole percent from 1 to 20.", json);
                    watermarkSize = value;
                } else {
                    if (!ok || value < Watermark::minimumOpacity || value > Watermark::maximumOpacity)
                        return fail("The watermark opacity must be a whole percent from 10 to 100.", json);
                    watermarkOpacity = value;
                }
                continue;
            }
            if (option == "--bit-depth") {
                if (argument != "8" && argument != "16")
                    return fail("The bit depth must be 8 or 16.", json);
                highBitDepth = argument == "16";
                continue;
            }
            if (option == "--profile") {
                static const QStringList profiles{"srgb", "display-p3", "adobe-rgb"};
                if (!profiles.contains(argument))
                    return fail("The profile must be srgb, display-p3, or adobe-rgb.", json);
                profile = int(profiles.indexOf(argument));
                continue;
            }
            if (option == "--camera-profile") {
                if (!rawPhotoExtensions().contains(QFileInfo(input).suffix().toLower()))
                    return fail("--camera-profile applies only to a camera RAW photo.", json);
                cameraProfile = readProfileFile(argument);
                switch (cameraProfile->status) {
                case ProfileStatus::Read: break;
                case ProfileStatus::Unreadable: return fail("Could not read the camera profile " + argument + ".", json);
                case ProfileStatus::NotProfile:
                    return fail("The camera profile must be a DNG camera profile (.dcp) or an ICC profile.", json);
                case ProfileStatus::Malformed: return fail("The camera profile " + argument + " is damaged.", json);
                case ProfileStatus::Unsupported:
                    return fail("Photo Lab develops only through three-color DNG camera profiles and RGB ICC profiles.",
                                json);
                }
                continue;
            }
            if (option == "--look") {
                QFile file(argument);
                if (!file.open(QIODevice::ReadOnly))
                    return fail("Could not read the look " + argument + ".", json);
                CubeRead read = readCube(file.read(maximumCubeBytes + 1));
                switch (read.status) {
                case CubeStatus::Read: break;
                case CubeStatus::Unreadable: return fail("Could not read the look " + argument + ".", json);
                case CubeStatus::NotCube: return fail("The look must be a .cube file.", json);
                case CubeStatus::Malformed: return fail("The look " + argument + " is damaged.", json);
                case CubeStatus::Unsupported:
                    return fail("Photo Lab takes only 3D .cube looks of up to 129 points a side.", json);
                }
                look = std::move(read.lut);
                continue;
            }
            if (option == "--look-amount") {
                bool ok = false;
                const int value = argument.toInt(&ok);
                if (!ok || value < Adjustments::LookChoice::MinAmount || value > Adjustments::LookChoice::MaxAmount)
                    return fail("The look amount must be a whole percent from 1 to 100.", json);
                lookAmount = value;
                continue;
            }
            if (option == "--lens-profile") {
                if (argument != "auto" && argument != "none")
                    return fail("--lens-profile must be auto or none.", json);
                autoLensProfile = argument == "auto";
                lensProfileGiven = true;
                continue;
            }
            if (option == "--glow-style") {
                // The table's only control named rather than numbered (issue #21).
                const auto &names = Adjustments::glowStyleNames;
                const auto named = std::find(names.cbegin(), names.cend(), argument);
                if (named == names.cend())
                    return fail("The glow style must be glow, bloom, halation, or diffusion.", json);
                edits.values[Adjustments::GlowStyle] = int(named - names.cbegin());
                givenControls.insert(Adjustments::GlowStyle);
                continue;
            }
            if (option == "--sharpen") {
                static const QStringList levels{"off", "low", "standard", "high"};
                if (!levels.contains(argument))
                    return fail("Sharpening must be off, low, standard, or high.", json);
                sharpening = int(levels.indexOf(argument));
                continue;
            }
            if (option == "--format") {
                if (argument != "jpg" && argument != "png" && argument != "tif" && argument != "avif" &&
                    argument != "jxl")
                    return fail("The format must be jpg, png, tif, avif, or jxl.", json);
                format = argument;
                continue;
            }
            if (option == "--perspective-vertical" || option == "--perspective-horizontal") {
                bool ok;
                const int value = argument.toInt(&ok);
                if (!ok || std::abs(value) > Adjustments::MaxPerspective)
                    return fail("Perspective is a whole number from -100 to 100.", json);
                (option == "--perspective-vertical" ? edits.perspectiveVertical : edits.perspectiveHorizontal) = value;
                continue;
            }
            if (option == "--quality" || option == "--long-edge") {
                bool ok;
                const int value = argument.toInt(&ok);
                if (option == "--quality") {
                    if (!ok || value < ExportOptions::minimumQuality || value > ExportOptions::maximumQuality)
                        return fail("Quality must be a whole number from 1 to 100.", json);
                    quality = value;
                } else {
                    if (!ok || value < 1 || value > ExportOptions::maximumLongEdge)
                        return fail("Long edge must be a whole number of pixels from 1 to 65535.", json);
                    longEdge = value;
                }
                continue;
            }
            bool ok;
            const auto value = argument.toDouble(&ok);
            const auto row = std::find_if(adjustmentTable.cbegin(), adjustmentTable.cend(),
                                          [&](const AdjustmentDescriptor &d) { return option == QLatin1String(d.flag); });
            if (!ok || !qIsFinite(value))
                return fail("Invalid value for " + option, json);
            if (option == "--rotate" && (value == 0 || value == 90 || value == 180 || value == 270))
                edits.rotation = int(value) / 90;
            else if (option == "--straighten") {
                // Tenths of a degree, as the editor's slider.
                const double tenths = value * 10;
                if (std::abs(tenths) > Adjustments::MaxStraighten || std::abs(tenths - std::round(tenths)) > 1e-6)
                    return fail("Straighten is -45 to 45 degrees in steps of 0.1.", json);
                edits.straighten = int(std::lround(tenths));
            }
            else if (row != adjustmentTable.cend()) {
                const double sliderValue = (value - row->cliOffset) * row->cliScale;
                if (sliderValue < row->minimum || sliderValue > row->maximum)
                    return fail("Invalid option or value: " + option, json);
                edits.values[row->control] = qRound(sliderValue);
                givenControls.insert(row->control);
            } else {
                return fail("Invalid option or value: " + option, json);
            }
        }
        if (!args.isEmpty())
            return fail("Missing value for " + args.first(), json);
        if (!folderOutput && (nameTemplate || format))
            return fail(QString("%1 needs a folder as OUTPUT.").arg(nameTemplate ? "--name-template" : "--format"),
                        json);
        // PNG and TIFF are lossless, so a quality for them would silently do nothing.
        const QString suffix = folderOutput ? format.value_or("jpg") : QFileInfo(output).suffix().toLower();
        if (quality && suffix != "jpg" && suffix != "jpeg" && suffix != "avif" && suffix != "jxl")
            return fail("--quality only applies to a JPEG, AVIF, or JPEG XL OUTPUT.", json);
        // JPEG holds 8 bits, and a DNG keeps the sensor's own data.
        if (highBitDepth && (suffix == "jpg" || suffix == "jpeg" || suffix == "dng"))
            return fail("--bit-depth 16 only applies to a PNG, TIFF, AVIF, or JPEG XL OUTPUT.", json);
        if (presetName) {
            // The preset's choices, then what the flags say. A preset's quality is for JPEG, AVIF, and
            // JPEG XL; a PNG or TIFF ignores it, as the desktop export does.
            const ExportPresets saved = loadExportPresets(exportPresetsPath());
            if (!saved.error.isEmpty())
                return fail(saved.error, json);
            const ExportPreset *preset = findExportPreset(saved.presets, *presetName);
            if (!preset)
                return fail(QString("No export preset is named \"%1\".").arg(*presetName), json);
            exportOptions = preset->options;
            embedMetadata = embedMetadata || preset->options.includeMetadata;
            embedLocation = embedLocation || preset->options.includeLocation;
        }
        exportOptions.quality = quality.value_or(exportOptions.quality);
        exportOptions.longEdge = longEdge.value_or(exportOptions.longEdge);
        exportOptions.nameTemplate = nameTemplate.value_or(exportOptions.nameTemplate);
        exportOptions.sharpening = sharpening.value_or(exportOptions.sharpening);
        exportOptions.colorProfile = profile.value_or(exportOptions.colorProfile);
        if (lookAmount && !look)
            return fail("--look-amount needs --look.", json);
        // Presets don't hold it: only the flag asks for 16 bits.
        exportOptions.highBitDepth = highBitDepth;
        exportOptions.watermark.text = watermarkText.value_or(exportOptions.watermark.text);
        exportOptions.watermark.position = watermarkPosition.value_or(exportOptions.watermark.position);
        exportOptions.watermark.size = watermarkSize.value_or(exportOptions.watermark.size);
        exportOptions.watermark.opacity = watermarkOpacity.value_or(exportOptions.watermark.opacity);
        // A DNG keeps the RAW data: nothing that renders pixels applies to it.
        if (!folderOutput && isDngExport(output)) {
            if (!dngKeepsOptions(exportOptions) || cameraProfile || look) {
                QStringList set;
                if (exportOptions.longEdge)
                    set << "--long-edge";
                if (exportOptions.sharpening)
                    set << "--sharpen";
                if (!exportOptions.watermark.text.isEmpty())
                    set << "--watermark";
                if (exportOptions.colorProfile)
                    set << "--profile";
                if (cameraProfile)
                    set << "--camera-profile";
                if (look)
                    set << "--look";
                const QString named = set.size() > 1 ? set.mid(0, set.size() - 1).join(", ") + " or " + set.last()
                                                     : set.first();
                return fail(QString("A DNG keeps the camera RAW data, so it can't take %1. Leave %2 out%3.")
                                .arg(named, set.size() > 1 ? "them" : "it",
                                     presetName && std::any_of(set.cbegin(), set.cend(), [](const QString &flag) {
                                         return flag != "--camera-profile" && flag != "--look";
                                     })
                                         ? ", or use a preset without them"
                                         : ""),
                            json);
            }
        }
    }
    const bool dngOutput = exporting && !folderOutput && isDngExport(output);
    // The lens profile, from INPUT's EXIF, as the editor's Apply profile chooses it.
    QJsonValue lensProfileReport;
    QString lensProfileNote;
    if (autoLensProfile) {
        const SourceMetadata exif = readSourceMetadata(input);
        const auto found = lensprofile::match(exif.make, exif.model, exif.lens, exif.focalLengthMm, exif.fNumber,
                                              exif.focalLength35mm ? std::optional<double>(*exif.focalLength35mm) : std::nullopt);
        if (!found.choice.isEmpty()) {
            edits.lensProfile = found.choice;
            const auto &p = found.choice;
            lensProfileReport = QJsonObject{{"maker", p.maker}, {"model", p.model}, {"cropFactor", p.cropFactor},
                                            {"cameraCropFactor", p.cameraCropFactor}, {"focalLength", p.focalLength},
                                            {"aperture", p.aperture},
                                            {"match", found.quality == lensprofile::MatchQuality::Exact ? "exact" : "loose"}};
            lensProfileNote = QString("Lens profile: %1 (%2 match, %3 mm%4)")
                                  .arg(p.model, found.quality == lensprofile::MatchQuality::Exact ? "exact" : "loose",
                                       QString::number(p.focalLength, 'g', 4),
                                       p.aperture > 0 ? ", f/" + QString::number(p.aperture, 'g', 3) : QString());
        } else if (!lensprofile::databaseLoaded()) {
            lensProfileNote = "No lens profile was applied: Lensfun's database wasn't found.";
        } else if (found.unusableSetting) {
            lensProfileNote = QString("No lens profile was applied: %1 matches, but the photo's focal length or "
                                      "f-number is out of range.")
                                  .arg(found.name);
        } else if (found.correctsNothing) {
            lensProfileNote = QString("No lens profile was applied: %1 has nothing to correct at the photo's focal "
                                      "length and aperture.")
                                  .arg(found.name);
        } else if (found.quality != lensprofile::MatchQuality::None) {
            lensProfileNote = QString("No lens profile was applied: %1 matches, but the photo doesn't record its focal "
                                      "length.")
                                  .arg(found.name);
        } else {
            lensProfileNote = exif.lens.trimmed().isEmpty()
                                  ? QString("No lens profile was applied: the photo doesn't record its lens.")
                                  : QString("No lens profile was applied: none matches %1.").arg(exif.lens.trimmed());
        }
        if (dngOutput && !edits.lensProfile.isEmpty())
            return fail("A DNG can't keep a lens profile. Leave out --lens-profile auto, or choose JPEG, PNG, TIFF, "
                        "AVIF, or JPEG XL.",
                        json);
    }
    // Read in the export's profile (issue #12), so a wider one keeps the original's colors.
    QImage source = readPhoto(input, true, highBitDepth,
                                    exporting && !dngOutput ? ExportProfile(exportOptions.colorProfile)
                                                            : ExportProfile::SRgb,
                                    cameraProfile ? &*cameraProfile : nullptr);
    if (source.isNull())
        return fail("Could not open the input photo.", json);
    // A look is applied where the develop would apply it, before every adjustment, so auto tone
    // judges the photo through it too.
    if (look && exporting && !dngOutput) {
        source = developInput(source, highBitDepth, &*look, lookAmount.value_or(Adjustments::LookChoice::MaxAmount));
        if (source.isNull())
            return fail("Could not open the input photo.", json);
    }
    const QRect bounds(QPoint(), rotatedSize(source.size(), edits.rotation));
    if (!edits.crop.isEmpty() && !bounds.contains(edits.crop))
        return fail("Crop exceeds the photo bounds.", json);
    if (dngOutput && !dngKeepsGeometry(edits) && warpOf(edits).isIdentity())
        return fail("A DNG can't keep distortion or fringe corrections. Leave out --lens-distortion, "
                    "--fringe-red-cyan, and --fringe-blue-yellow, or choose JPEG, PNG, TIFF, AVIF, or JPEG XL.",
                    json);
    if (!warpOf(edits).isIdentity()) {
        if (dngOutput)
            return fail("A DNG can't keep straighten or perspective. Leave out --straighten and "
                        "--perspective-vertical and -horizontal, or choose JPEG, PNG, TIFF, AVIF, or JPEG XL.",
                        json);
        // The crop is measured on the warped photo and lies inside it; without one, the largest of
        // the photo's aspect, as the editor makes.
        if (!edits.crop.isEmpty() && !cropInsidePhoto(edits.crop, bounds.size(), warpOf(edits)))
            return fail("Crop extends past the straightened or tilted photo.", json);
        edits.crop = constrainCrop(edits.crop, bounds.size(), warpOf(edits));
    }
    // Auto tone (issue #13) judges INPUT as it will be shown, rotated and cropped, in the export's
    // profile, with the other settings; the tone flags given keep their values, and the rest is found
    // around them.
    if (autoToneRequested) {
        // The lens corrected first (issue #18), as the photo is shown; auto tone doesn't correct it again.
        QImage corrected = source;
        lens::apply(corrected, edits);
        const QImage rotated = orientPhoto(corrected, edits);
        std::vector<Adjustments::Control> fixed;
        for (const auto control : autoToneControls)
            if (givenControls.contains(control))
                fixed.push_back(control);
        if (const auto toned = autoTone(cropPhoto(rotated, edits.crop, bounds.size()), edits, fixed))
            edits = *toned;
    }
    // A DNG is written from INPUT's RAW data, so nothing is developed for it.
    const QImage result = exporting && !dngOutput ? developPhoto(source, edits, highBitDepth) : source;
    if (exporting) {
        // Without the flags the output holds no metadata, as export always wrote it.
        std::optional<ExportMetadata> metadata;
        QString warning;
        // What an import of INPUT would record: its sidecar's fields, found and read as import
        // does, and its capture time (a differing sidecar date, else the file's own). Read for
        // the metadata and for naming a file in a folder.
        std::optional<SourceMetadataRecord> record;
        std::optional<SidecarImport> sidecar;
        if (embedMetadata || embedLocation || folderOutput) {
            record = readSourceRecord(input);
            sidecar = SidecarFinder().read(input, record->capturedAt, false);
        }
        // A folder OUTPUT: the file's name from the template, never one that is taken unless
        // --overwrite, and never INPUT or a symlink.
        const QString folder = output;
        ExportNameFields fields;
        const QString suffix = format.value_or("jpg");
        const auto nameInFolder = [&]() -> std::optional<QString> {
            const QString path = overwrite ? QDir(folder).filePath(expandNameTemplate(exportOptions.nameTemplate, fields) +
                                                                   '.' + suffix)
                                           : availableExportPath(folder, exportOptions.nameTemplate, fields, suffix);
            if (path.isEmpty()) {
                fail("No free file name was found for the name template.", json);
                return std::nullopt;
            }
            if (sameFile(input, path)) {
                fail("Choose a different name template to protect the original.", json);
                return std::nullopt;
            }
            if (QFileInfo(path).isSymLink()) {
                fail("The name template names a symlink, which export won't write through. Choose another template.",
                     json);
                return std::nullopt;
            }
            return path;
        };
        if (folderOutput) {
            const PhotoMetadata found = sidecar->state == SidecarImport::Read ? sidecar->metadata : PhotoMetadata{};
            const QString capturedAt = !found.captureOverride.isEmpty() ? found.captureOverride
                                       : record->readOk                 ? record->capturedAt
                                                                        : QString();
            fields = {QFileInfo(input).completeBaseName(), capturedAt, found.title};
            // Only when the sidecar would have shaped the name; the metadata warning below says the rest.
            const bool shaped = QRegularExpression("\\{(title|date|time)\\}").match(exportOptions.nameTemplate).hasMatch();
            if (sidecar->state == SidecarImport::Unreadable && shaped)
                warning = QString("The sidecar %1 could not be read (%2), so the file was named without its title "
                                  "and capture-time override.")
                              .arg(sidecar->name, sidecar->error);
            const auto path = nameInFolder();
            if (!path)
                return 1;
            output = *path;
        }
        if (embedMetadata || embedLocation) {
            if (sidecar->state == SidecarImport::Unreadable) {
                const QString embedded = QString("only the capture time%1 was embedded")
                                             .arg(embedLocation ? " and location" : "");
                warning = warning.isEmpty()
                              ? QString("The sidecar %1 could not be read (%2), so %3.")
                                    .arg(sidecar->name, sidecar->error, embedded)
                              : warning.chopped(1) + ", and " + embedded + ".";
            }
            metadata = exportMetadataFor(sidecar->state == SidecarImport::Read ? sidecar->metadata : PhotoMetadata{},
                                         *record, embedLocation);
        }
        QSize size;
        ExportResult written = dngOutput ? writeRawDngExport(input, output, edits, source.size(), overwrite, metadata,
                                                             nullptr, &size)
                                         : writeExport(result, output, overwrite, metadata, exportOptions, &size);
        if (written == ExportResult::NotBayerRaw)
            return fail("Only a camera RAW photo from a supported Bayer sensor can be exported as DNG. Choose "
                        "JPEG, PNG, TIFF, AVIF, or JPEG XL.",
                        json);
        // A file that took the chosen name during the export isn't replaced; take the next free one.
        for (int retry = 0; folderOutput && !overwrite && written == ExportResult::WriteFailed && retry < 10 &&
                            QFileInfo(output).exists();
             ++retry) {
            const auto path = nameInFolder();
            if (!path)
                return 1;
            output = *path;
            written = writeExport(result, output, overwrite, metadata, exportOptions, &size);
        }
        if (written == ExportResult::MetadataFailed) {
            QStringList given;
            if (includeMetadata)
                given << "--include-metadata";
            if (includeLocation)
                given << "--include-location";
            // A preset that adds the metadata would add it again on a retry without the flags.
            if (given.isEmpty() || embedMetadata != includeMetadata || embedLocation != includeLocation)
                return fail("Export failed: the metadata could not be added. Export again without the "
                            "metadata flags, with a preset that leaves out the metadata.",
                            json);
            return fail("Export failed: the metadata could not be added. Export again without " + given.join(" and ") +
                            ".",
                        json);
        }
        if (written == ExportResult::TooLarge)
            return fail("Export failed: AVIF holds at most 32768 pixels a side and 268 megapixels. Pass --long-edge "
                        "or choose another format.",
                        json);
        if (written != ExportResult::Written) {
            const QFileInfo destination(output);
            if (!overwrite && (destination.exists() || destination.isSymLink()))
                return fail("The destination already exists. Choose a new filename or pass --overwrite.", json);
            return fail(dngOutput ? "Export failed. Choose a writable DNG destination."
                                  : "Export failed. Choose a writable JPEG, PNG, TIFF, AVIF, or JPEG XL destination.",
                        json);
        }
        QJsonObject exported{{"path", output}, {"width", size.width()}, {"height", size.height()}};
        // The profile used, or null when --lens-profile found none; absent without the flag.
        if (lensProfileGiven)
            exported.insert("lensProfile", lensProfileReport);
        if (!lensProfileNote.isEmpty() && edits.lensProfile.isEmpty() && autoLensProfile)
            exported.insert("lensProfileNote", lensProfileNote);
        if (!warning.isEmpty()) {
            exported.insert("warning", warning);
            QTextStream(stderr) << "Warning: " << warning << '\n';
        }
        // A name Photo Lab chose is printed, so the user can find the file.
        const QString dimensions = QString("%1 × %2").arg(size.width()).arg(size.height());
        const QString lines = (folderOutput ? output + '\n' + dimensions : dimensions) +
                              (lensProfileNote.isEmpty() ? QString() : '\n' + lensProfileNote);
        report(exported, lines, json);
        return 0;
    }
    const SourceMetadata metadata = readSourceMetadata(input);
    report({{"path", input},
            {"width", result.width()},
            {"height", result.height()},
            {"metadata", metadataJson(metadata, includeLocation)}},
           QString("%1 × %2").arg(result.width()).arg(result.height()) + metadataText(metadata, includeLocation),
           json);
    return 0;
}
