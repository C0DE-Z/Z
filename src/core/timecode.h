#ifndef TIMECODE_H
#define TIMECODE_H

// Reading a time the user typed into the timecode field (as Premiere's
// playhead position field). Header-only so the tests can use it directly.
//
//   "00:01:02:12", "1:02:12", "1;02;12"  hours:minutes:seconds:frames, fields
//                                        counted from the right
//   "1:02.5", "62.5", "62.5s"            seconds with a decimal point
//                                        (optionally after minutes/hours)
//   "10212"                              digits only: frames, seconds, minutes
//                                        and hours, two digits each from the
//                                        right ("512" = 5 s 12 frames)
//   "+12", "-1:00", "+2.5s"              relative to the current time (plain
//                                        digits count frames)

#include <QString>
#include <QStringList>

#include <algorithm>
#include <cmath>
#include <vector>

namespace Timecode {

inline bool parse(QString text, double fps, double current, double& result) {
    text = text.trimmed();
    if (text.isEmpty() || !(fps > 0.0)) return false;
    int sign = 0;
    if (text.startsWith('+')) {
        sign = 1;
        text.remove(0, 1);
    } else if (text.startsWith('-')) {
        sign = -1;
        text.remove(0, 1);
    }
    text = text.trimmed();
    const bool secondsSuffix = text.endsWith('s', Qt::CaseInsensitive);
    if (secondsSuffix) text.chop(1);
    text.replace(';', ':');
    if (text.isEmpty()) return false;

    double seconds = 0.0;
    if (secondsSuffix || text.contains('.')) {
        const QStringList parts = text.split(':');
        if (parts.size() > 3) return false;
        for (const QString& part : parts) {
            bool ok = false;
            const double value = part.toDouble(&ok);
            if (!ok || value < 0.0) return false;
            seconds = seconds * 60.0 + value;
        }
    } else if (text.contains(':')) {
        const QStringList parts = text.split(':');
        if (parts.size() > 4) return false;
        std::vector<long long> fields;
        for (const QString& part : parts) {
            bool ok = false;
            const long long value = part.isEmpty() ? 0 : part.toLongLong(&ok);
            if ((!part.isEmpty() && !ok) || value < 0) return false;
            fields.push_back(value);
        }
        while (fields.size() < 4) fields.insert(fields.begin(), 0);
        seconds = fields[0] * 3600.0 + fields[1] * 60.0 + fields[2] + fields[3] / fps;
    } else {
        for (const QChar c : text) {
            if (!c.isDigit()) return false;
        }
        if (sign != 0) {
            seconds = text.toLongLong() / fps; // relative: frames
        } else {
            if (text.size() > 8) return false;
            const QString digits = text.rightJustified(8, '0');
            seconds = digits.mid(0, 2).toInt() * 3600.0 + digits.mid(2, 2).toInt() * 60.0 + digits.mid(4, 2).toInt() +
                      digits.mid(6, 2).toInt() / fps;
        }
    }
    result = sign == 0 ? seconds : current + sign * seconds;
    if (!std::isfinite(result)) return false;
    if (result < 0.0) result = 0.0;
    return true;
}

// A time as the timecode field shows it: style 0 "HH:MM:SS:FF" (frames at
// fps), 1 "MM:SS.mmm", 2 "12.345 s".
inline QString format(double seconds, double fps, int style = 0) {
    seconds = std::isfinite(seconds) ? std::max(0.0, seconds) : 0.0;
    const long long totalMs = static_cast<long long>(seconds * 1000.0);
    const long long secs = (totalMs % 60000) / 1000;
    if (style == 1) {
        return QString("%1:%2.%3")
            .arg(totalMs / 60000, 2, 10, QChar('0'))
            .arg(secs, 2, 10, QChar('0'))
            .arg(totalMs % 1000, 3, 10, QChar('0'));
    }
    if (style == 2) return QString("%1 s").arg(seconds, 0, 'f', 3);
    if (!(fps > 0.0)) fps = 30.0;
    const long long hours = totalMs / 3600000;
    const long long mins = (totalMs % 3600000) / 60000;
    const int frames = std::min(static_cast<int>(std::ceil(fps)) - 1,
                                static_cast<int>((seconds - std::floor(seconds)) * fps + 1e-6));
    return QString("%1:%2:%3:%4")
        .arg(hours, 2, 10, QChar('0'))
        .arg(mins, 2, 10, QChar('0'))
        .arg(secs, 2, 10, QChar('0'))
        .arg(std::max(0, frames), 2, 10, QChar('0'));
}

} // namespace Timecode

#endif // TIMECODE_H
