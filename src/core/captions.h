#ifndef CAPTIONS_H
#define CAPTIONS_H

// SubRip (.srt) captions: reading and writing the cues Premiere imports and
// exports as a caption track. Header-only so the unit tests use it directly.
//
//   1
//   00:00:01,000 --> 00:00:03,500
//   First line
//   Second line
//
// Reading is forgiving: a byte-order mark, CRLF line ends, missing cue
// numbers, "." instead of "," and position settings after the times are
// accepted; formatting tags (<i>, <b>, <font ...>, {\an8}) are removed from
// the text.

#include <QRegularExpression>
#include <QString>
#include <QStringList>

#include <algorithm>
#include <cmath>
#include <vector>

namespace Captions {

struct Cue {
    double start = 0.0; // seconds
    double end = 0.0;
    QString text;       // lines separated by '\n'
};

// "HH:MM:SS,mmm" (milliseconds rounded).
inline QString formatTime(double seconds) {
    const long long ms = std::llround(std::max(0.0, seconds) * 1000.0);
    return QString("%1:%2:%3,%4")
        .arg(ms / 3600000, 2, 10, QChar('0'))
        .arg((ms / 60000) % 60, 2, 10, QChar('0'))
        .arg((ms / 1000) % 60, 2, 10, QChar('0'))
        .arg(ms % 1000, 3, 10, QChar('0'));
}

inline bool parseTime(const QString& text, double& seconds) {
    static const QRegularExpression pattern(R"(^\s*(?:(\d+):)?(\d{1,2}):(\d{1,2})(?:[,.](\d{1,3}))?\s*$)");
    const QRegularExpressionMatch m = pattern.match(text);
    if (!m.hasMatch()) return false;
    const double hours = m.captured(1).isEmpty() ? 0.0 : m.captured(1).toDouble();
    QString fraction = m.captured(4);
    while (!fraction.isEmpty() && fraction.size() < 3) fraction += '0';
    seconds = hours * 3600.0 + m.captured(2).toDouble() * 60.0 + m.captured(3).toDouble() + (fraction.isEmpty() ? 0.0 : fraction.toDouble() / 1000.0);
    return true;
}

inline QString stripTags(QString text) {
    static const QRegularExpression html("<[^>]*>");
    static const QRegularExpression ass(R"(\{\\[^}]*\})");
    text.remove(html);
    text.remove(ass);
    return text;
}

inline std::vector<Cue> parseSrt(QString content, QString* error = nullptr) {
    std::vector<Cue> cues;
    if (content.startsWith(QChar(0xFEFF))) content.remove(0, 1);
    content.replace("\r\n", "\n");
    content.replace('\r', '\n');
    const QStringList lines = content.split('\n');
    static const QRegularExpression timing(R"(^\s*([0-9:.,]+)\s*-->\s*([0-9:.,]+))");
    int i = 0;
    int skipped = 0;
    while (i < lines.size()) {
        // Find the next timing line (a cue number before it is optional).
        const QRegularExpressionMatch m = timing.match(lines[i]);
        if (!m.hasMatch()) {
            ++i;
            continue;
        }
        Cue cue;
        const bool times = parseTime(m.captured(1), cue.start) && parseTime(m.captured(2), cue.end);
        ++i;
        QStringList text;
        while (i < lines.size() && !lines[i].trimmed().isEmpty()) {
            // A following cue without a blank line before it.
            if (timing.match(lines[i]).hasMatch()) break;
            text << stripTags(lines[i]).trimmed();
            ++i;
        }
        // A trailing cue number belongs to the next cue.
        if (!text.isEmpty() && i < lines.size() && timing.match(lines[i]).hasMatch()) {
            bool number = false;
            text.last().toInt(&number);
            if (number) text.removeLast();
        }
        if (!times || cue.end <= cue.start) {
            ++skipped;
            continue;
        }
        cue.text = text.join('\n');
        cues.push_back(std::move(cue));
    }
    std::stable_sort(cues.begin(), cues.end(), [](const Cue& a, const Cue& b) { return a.start < b.start; });
    if (error) {
        *error = cues.empty() ? QString("No captions found (expected SubRip cues like \"00:00:01,000 --> 00:00:02,000\").")
               : skipped > 0 ? QString("%1 cue(s) with invalid times were skipped.").arg(skipped)
                             : QString();
    }
    return cues;
}

inline QString formatSrt(const std::vector<Cue>& cues) {
    QString out;
    int number = 0;
    for (const Cue& cue : cues) {
        out += QString::number(++number) + "\n";
        out += formatTime(cue.start) + " --> " + formatTime(cue.end) + "\n";
        out += cue.text + "\n\n";
    }
    return out;
}

} // namespace Captions

#endif // CAPTIONS_H
