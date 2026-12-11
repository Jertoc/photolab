#include "exportname.h"

#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QStringList>

namespace {
constexpr qsizetype maximumNameBytes = 200;

const QStringList &tokens() {
    static const QStringList list{"name", "date", "time", "title", "counter"};
    return list;
}

// Splits a template into literal text and tokens; false when a brace isn't around a known token.
bool parse(const QString &nameTemplate, QList<std::pair<bool, QString>> *parts) {
    qsizetype at = 0;
    while (at < nameTemplate.size()) {
        const qsizetype open = nameTemplate.indexOf('{', at);
        const qsizetype stray = nameTemplate.indexOf('}', at);
        if (stray >= 0 && (open < 0 || stray < open))
            return false;
        if (open < 0) {
            if (parts)
                parts->append({false, nameTemplate.mid(at)});
            break;
        }
        const qsizetype close = nameTemplate.indexOf('}', open);
        if (close < 0)
            return false;
        const QString token = nameTemplate.mid(open + 1, close - open - 1);
        if (!tokens().contains(token))
            return false;
        if (parts) {
            parts->append({false, nameTemplate.mid(at, open - at)});
            parts->append({true, token});
        }
        at = close + 1;
    }
    return true;
}

// "2024-06-15T14:30:45..." gives "2024-06-15" and "14-30-45".
QString datePart(const QString &capturedAt) {
    static const QRegularExpression pattern("^(\\d{4}-\\d{2}-\\d{2})T(\\d{2}):(\\d{2}):(\\d{2})");
    const auto match = pattern.match(capturedAt);
    return match.hasMatch() ? match.captured(1) : QString();
}

QString timePart(const QString &capturedAt) {
    static const QRegularExpression pattern("^\\d{4}-\\d{2}-\\d{2}T(\\d{2}):(\\d{2}):(\\d{2})");
    const auto match = pattern.match(capturedAt);
    return match.hasMatch() ? match.captured(1) + '-' + match.captured(2) + '-' + match.captured(3) : QString();
}

QString safeName(const QString &text) {
    QString name;
    for (qsizetype i = 0; i < text.size(); ++i) {
        const QChar c = text[i];
        if (c.isHighSurrogate() && i + 1 < text.size() && text[i + 1].isLowSurrogate()) {
            name += c;
            name += text[++i];
            continue;
        }
        const auto category = c.category();
        const bool unsafe = c == '/' || c == '\\' || c == QChar(0) || category == QChar::Other_Control ||
                            category == QChar::Other_Surrogate || category == QChar::Separator_Line ||
                            category == QChar::Separator_Paragraph || (c >= QChar(0x202a) && c <= QChar(0x202e)) ||
                            (c >= QChar(0x2066) && c <= QChar(0x2069));
        name += unsafe ? QChar('-') : c;
    }
    static const QString edges = QStringLiteral(" .-_");
    qsizetype start = 0, end = name.size();
    while (start < end && edges.contains(name[start]))
        ++start;
    while (end > start && edges.contains(name[end - 1]))
        --end;
    name = name.mid(start, end - start);
    // At most 200 bytes, leaving room for a collision number and suffix within the usual 255-byte limit.
    if (name.toUtf8().size() > maximumNameBytes) {
        while (name.toUtf8().size() > maximumNameBytes)
            name.chop(name.size() > 1 && name.back().isLowSurrogate() ? 2 : 1);
        while (!name.isEmpty() && edges.contains(name.back()))
            name.chop(1);
    }
    return name.isEmpty() ? QStringLiteral("photo") : name;
}
} // namespace

bool isValidNameTemplate(const QString &nameTemplate) {
    return !nameTemplate.isEmpty() && nameTemplate.size() <= maximumNameTemplateLength &&
           !nameTemplate.contains('/') && parse(nameTemplate, nullptr);
}

QString expandNameTemplate(const QString &nameTemplate, const ExportNameFields &fields, int counter) {
    QList<std::pair<bool, QString>> parts;
    if (!isValidNameTemplate(nameTemplate) || !parse(nameTemplate, &parts))
        return {};
    QString text;
    for (const auto &[isToken, value] : parts) {
        if (!isToken)
            text += value;
        else if (value == "name")
            text += fields.name;
        else if (value == "date")
            text += datePart(fields.capturedAt);
        else if (value == "time")
            text += timePart(fields.capturedAt);
        else if (value == "title")
            text += fields.title.simplified();
        else
            text += QString("%1").arg(counter, 3, 10, QChar('0'));
    }
    return safeName(text);
}

QString availableExportPath(const QString &folder, const QString &nameTemplate, const ExportNameFields &fields,
                            const QString &suffix) {
    if (!isValidNameTemplate(nameTemplate))
        return {};
    const QDir dir(folder);
    const auto taken = [](const QString &path) {
        const QFileInfo info(path);
        return info.exists() || info.isSymLink();
    };
    const bool counted = nameTemplate.contains("{counter}");
    const QString base = expandNameTemplate(nameTemplate, fields, 1);
    for (int attempt = 1; attempt <= 9999; ++attempt) {
        const QString name = counted ? expandNameTemplate(nameTemplate, fields, attempt)
                                     : attempt == 1 ? base : QString("%1-%2").arg(base).arg(attempt);
        const QString path = dir.filePath(name + '.' + suffix);
        if (!taken(path))
            return path;
    }
    return {};
}
