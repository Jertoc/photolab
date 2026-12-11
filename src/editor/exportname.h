#pragma once

#include <QSet>
#include <QString>

// Export filename templates: text with the tokens {name}, {date}, {time}, {title}, and {counter}.
// The same rules name a desktop export's suggestion and a command-line export into a folder.

// The template every export used before templates: the suggestion "<name>-edited".
inline const QString defaultNameTemplate = QStringLiteral("{name}-edited");
constexpr int maximumNameTemplateLength = 200;

// What the tokens stand for. capturedAt is ISO 8601 local time ("2024-06-15T14:30:45", optionally
// with a fraction and offset, as the catalog stores it), or empty when unknown.
struct ExportNameFields {
    QString name;
    QString capturedAt;
    QString title;
};

// 1 to 200 characters, braces only around a known token, and no '/'.
bool isValidNameTemplate(const QString &nameTemplate);

// The file name, without a suffix, that nameTemplate gives for fields and counter (shown as at least
// three digits). A token whose value is unknown is empty. The result is safe as one file name: '/',
// control characters, and other characters that can't be in a name become '-', leading and trailing
// spaces, dots, dashes, and underscores are trimmed, it is cut to 200 UTF-8 bytes, and an empty result
// is "photo". Empty when the template isn't valid.
QString expandNameTemplate(const QString &nameTemplate, const ExportNameFields &fields, int counter = 1);

// A path in folder named by nameTemplate with suffix (such as "jpg") that no file or symlink holds
// yet. With {counter}, the first free counter from 1; without it, the name itself, else "-2", "-3",
// and so on. Empty when the template isn't valid or nothing is free within 9999 tries. The file may
// still appear before it is written, so writers keep refusing to replace one. A path whose
// importPathKey is in reservedPathKeys (such as a missing original's) is taken too.
QString availableExportPath(const QString &folder, const QString &nameTemplate, const ExportNameFields &fields,
                            const QString &suffix, const QSet<QString> &reservedPathKeys = {});
