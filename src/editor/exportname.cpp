#include "exportname.h"

#include "importcopy.h"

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

// Stands in for {counter} while the name is made safe and capped, so the cap never cuts the counter.
// A private-use character no field keeps (unsafe() turns it into '-').
constexpr char16_t counterMark = 0xe000;
// The most a counter takes: availableExportPath counts to 9999.
constexpr qsizetype counterBytes = 4;

// Characters that would break a name, disguise it, or not be allowed on common removable drives
// (FAT, exFAT, NTFS reserve : ? * < > | " and \).
bool unsafe(char32_t c) {
    const auto category = QChar::category(c);
    return c == '/' || c == '\\' || c == ':' || c == '?' || c == '*' || c == '<' || c == '>' || c == '|' ||
           c == '"' || c == counterMark || category == QChar::Other_Control ||
           // Format characters are invisible or reorder text; the joiner inside emoji sequences isn't.
           (category == QChar::Other_Format && c != 0x200d) ||
           category == QChar::Other_Surrogate || category == QChar::Other_PrivateUse ||
           category == QChar::Other_NotAssigned || category == QChar::Separator_Line ||
           category == QChar::Separator_Paragraph;
}

// What a name doesn't start or end with. The joiner only belongs between the parts of an emoji.
bool edge(char32_t c) {
    return c == '.' || c == '-' || c == '_' || c == 0x200d || QChar::isSpace(c);
}

// Segments of text, each from a field or not, with counter marks, made one safe name: unsafe
// characters become '-', edges are trimmed, and it is cut to 200 UTF-8 bytes, counting each mark as a
// full counter. The cut takes field text from the end first, then the template's own text, and never a
// mark.
QString safeName(const QList<std::pair<QString, bool>> &segments) {
    struct Point {
        char32_t c;
        bool field;
    };
    QList<Point> points;
    for (const auto &[text, field] : segments) {
        // By code point, so a surrogate pair stays whole and a lone surrogate is unsafe.
        for (qsizetype i = 0; i < text.size(); ++i) {
            char32_t c = text[i].unicode();
            if (QChar::isHighSurrogate(c) && i + 1 < text.size() && text[i + 1].isLowSurrogate()) {
                c = QChar::surrogateToUcs4(text[i], text[i + 1]);
                ++i;
            } else if (c == counterMark) {
                points.append({c, false});
                continue;
            }
            points.append({unsafe(c) ? char32_t('-') : c, field});
        }
    }
    const auto bytes = [](char32_t c) -> qsizetype {
        return c == counterMark ? counterBytes : c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
    };
    const auto trim = [&] {
        qsizetype start = 0, end = points.size();
        while (start < end && edge(points[start].c))
            ++start;
        while (end > start && edge(points[end - 1].c))
            --end;
        points = points.mid(start, end - start);
    };
    trim();
    qsizetype total = 0;
    for (const auto &point : points)
        total += bytes(point.c);
    for (const bool fieldsOnly : {true, false}) {
        QList<Point> kept;
        kept.reserve(points.size());
        for (qsizetype i = points.size() - 1; i >= 0; --i) {
            const auto &point = points[i];
            if (total > maximumNameBytes && point.c != counterMark && (point.field || !fieldsOnly))
                total -= bytes(point.c);
            else
                kept.prepend(point);
        }
        points = kept;
    }
    trim();
    QString name;
    for (const auto &point : points)
        name += point.c == counterMark ? QString(QChar(counterMark)) : QString::fromUcs4(&point.c, 1);
    return name;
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
    // Fields count toward the cap only as far as it reaches; a much longer one is cut first.
    // Only {counter} may become the mark; the character typed anywhere else is unsafe.
    const auto plain = [](QString value) { return value.replace(QChar(counterMark), QChar('-')); };
    const auto field = [&](const QString &value) { return plain(value.left(4 * maximumNameBytes)); };
    QList<std::pair<QString, bool>> segments;
    for (const auto &[isToken, value] : parts) {
        if (!isToken)
            segments.append({plain(value), false});
        else if (value == "name")
            segments.append({field(fields.name), true});
        else if (value == "date")
            segments.append({datePart(fields.capturedAt), false});
        else if (value == "time")
            segments.append({timePart(fields.capturedAt), false});
        else if (value == "title")
            segments.append({field(fields.title.simplified()), true});
        else
            segments.append({QString(QChar(counterMark)), false});
    }
    QString name = safeName(segments);
    if (name.isEmpty())
        return QStringLiteral("photo");
    return name.replace(QChar(counterMark), QString("%1").arg(counter, 3, 10, QChar('0')));
}

QString availableExportPath(const QString &folder, const QString &nameTemplate, const ExportNameFields &fields,
                            const QString &suffix, const QSet<QString> &reservedPathKeys) {
    if (!isValidNameTemplate(nameTemplate))
        return {};
    const QDir dir(folder);
    const auto taken = [&](const QString &path) {
        const QFileInfo info(path);
        return info.exists() || info.isSymLink() || reservedPathKeys.contains(importPathKey(QDir::cleanPath(path)));
    };
    const bool counted = nameTemplate.contains("{counter}");
    const QString base = expandNameTemplate(nameTemplate, fields, 1);
    for (int attempt = 1; attempt <= 9999; ++attempt) {
        const QString name = counted ? expandNameTemplate(nameTemplate, fields, attempt)
                                     : attempt == 1 ? base : QString("%1-%2").arg(base).arg(attempt);
        // A copy import keeps an original's name without a suffix as it is (issue #240).
        const QString path = dir.filePath(suffix.isEmpty() ? name : name + '.' + suffix);
        if (!taken(path))
            return path;
    }
    return {};
}
