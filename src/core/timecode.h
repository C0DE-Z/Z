#ifndef TIMECODE_H
#define TIMECODE_H

// Bare digits are packed HHMMSSFF. Signed digits are relative frame counts.

#include <QString>
#include <QStringList>

#include <algorithm>
#include <cmath>
#include <numeric>
#include <vector>

namespace Timecode {

// Use integer sequence frames for navigation, not a sum of frame durations.
// The conversion boundary remains seconds for old projects, audio and source PTS.
struct FrameGrid {
    qint64 numerator = 30;
    qint64 denominator = 1;

    static FrameGrid fromRate(double fps) {
        if (!std::isfinite(fps) || fps < 1.0 || fps > 1000.0) return {};
        for (int nominal : {24, 30, 48, 60, 120}) {
            if (std::abs(fps - nominal * 1000.0 / 1001.0) < 0.00015) return {nominal * 1000, 1001};
        }
        const qint64 units = std::llround(fps * 1000000.0);
        const qint64 divisor = std::gcd(units, qint64(1000000));
        return {units / divisor, 1000000 / divisor};
    }
    double fps() const { return double(numerator) / denominator; }
    int nominal() const { return int(std::lround(fps())); }
    double seconds(qint64 frame) const { return double(frame) * denominator / numerator; }
    qint64 nearest(double time) const { return std::llround(time * numerator / denominator); }
    qint64 containing(double time) const { return qint64(std::floor(time * numerator / denominator + 1e-7)); }
    double shifted(double time, int frames) const {
        const qint64 anchor = nearest(time);
        return seconds(anchor + frames) + (time - seconds(anchor));
    }
};

inline bool parse(QString text, double fps, double current, double& result) {
    text = text.trimmed();
    if (text.isEmpty() || !std::isfinite(fps) || !(fps > 0.0)) return false;
    const FrameGrid grid = FrameGrid::fromRate(fps);
    const bool drop = text.contains(';');
    const auto readTimecode = [&](qint64 hours, qint64 minutes, qint64 seconds, qint64 frames, double& out) {
        if (hours > 99999 || minutes >= 60 || seconds >= 60 || frames >= grid.nominal()) return false;
        const auto totalMinutes = hours * 60 + minutes;
        auto count = (totalMinutes * 60 + seconds) * grid.nominal() + frames;
        if (drop) {
            if (grid.denominator != 1001 || (grid.nominal() != 30 && grid.nominal() != 60)) return false;
            const int skipped = grid.nominal() / 15;
            if (seconds == 0 && minutes % 10 && frames < skipped) return false;
            count -= skipped * (totalMinutes - totalMinutes / 10);
        }
        out = grid.seconds(count);
        return true;
    };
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
        if (!readTimecode(fields[0], fields[1], fields[2], fields[3], seconds)) return false;
    } else {
        for (const QChar c : text) {
            if (!c.isDigit()) return false;
        }
        if (sign != 0) {
            bool ok = false;
            const auto offset = text.toLongLong(&ok);
            if (!ok) return false;
            seconds = grid.seconds(offset);
        } else {
            if (text.size() > 8) return false;
            const QString digits = text.rightJustified(8, '0');
            if (!readTimecode(digits.mid(0, 2).toInt(), digits.mid(2, 2).toInt(), digits.mid(4, 2).toInt(),
                              digits.mid(6, 2).toInt(), seconds)) return false;
        }
    }
    result = sign == 0 ? seconds : current + sign * seconds;
    if (!std::isfinite(result) || result > 359999999.0) return false;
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
    const auto grid = FrameGrid::fromRate(fps);
    const auto ordinal = grid.containing(seconds);
    const auto whole = ordinal / grid.nominal();
    return QString("%1:%2:%3:%4")
        .arg(whole / 3600, 2, 10, QChar('0'))
        .arg(whole / 60 % 60, 2, 10, QChar('0'))
        .arg(whole % 60, 2, 10, QChar('0'))
        .arg(ordinal % grid.nominal(), 2, 10, QChar('0'));
}

} // namespace Timecode

#endif // TIMECODE_H
