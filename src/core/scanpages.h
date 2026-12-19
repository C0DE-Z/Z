#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QSet>
#include <QUuid>
#include <algorithm>
#include <cmath>

// Split only edited pages so undo and duplicate clips can share the rest.
namespace ScanPages {
constexpr int capacity = 64;
inline double timeOf(const QJsonValue& row) { return row.toArray().at(0).toDouble(); }
inline QJsonArray boxes(const QJsonValue& row) { return row.toArray().at(3).toArray(); }

class View {
    QJsonArray pages, legacy;
public:
    explicit View(const QJsonObject& scan) : pages(scan.value("pages").toArray()), legacy(scan.value("samples").toArray()) {}
    qsizetype size() const {
        if (pages.isEmpty()) return legacy.size();
        return pages.last().toObject().value("through").toInt();
    }
    bool isEmpty() const { return size() == 0; }
    QJsonValue at(qsizetype i) const {
        if (i < 0 || i >= size()) return {};
        if (pages.isEmpty()) return legacy.at(i);
        const auto it = std::upper_bound(pages.constBegin(), pages.constEnd(), i, [](qsizetype index, const QJsonValue& page) {
            return index < page.toObject().value("through").toInt();
        });
        if (it == pages.constEnd()) return {};
        const auto page = it->toObject();
        const auto rows = page.value("rows").toArray();
        return rows.at(i - page.value("through").toInt() + rows.size());
    }
    qsizetype lower(double t) const {
        qsizetype a = 0, b = size();
        while (a < b) {
            const auto mid = a + (b - a) / 2;
            if (timeOf(at(mid)) < t) a = mid + 1;
            else b = mid;
        }
        return a;
    }
    const QJsonArray& pageList() const { return pages; }
};

class Builder {
    QJsonArray pages, tail;
    int count = 0;
    void publish(const QJsonObject& content) {
        auto page = content;
        count += page.value("rows").toArray().size();
        page["through"] = count;
        pages.append(page);
    }
    void flush() {
        if (tail.isEmpty()) return;
        publish({{"id", QUuid::createUuid().toString(QUuid::WithoutBraces)}, {"rows", tail}});
        tail = {};
    }
public:
    int size() const { return count + tail.size(); }
    void append(const QJsonValue& row) {
        tail.append(row);
        if (tail.size() == capacity) flush();
    }
    void copy(const View& view, qsizetype from, qsizetype until) {
        if (from >= until) return;
        if (view.pageList().isEmpty()) {
            for (auto i = from; i < until; ++i) append(view.at(i));
            return;
        }
        for (const auto& value : view.pageList()) {
            const auto page = value.toObject();
            const auto rows = page.value("rows").toArray();
            const qsizetype end = page.value("through").toInt();
            const auto start = end - rows.size();
            if (start >= until) break;
            if (end <= from) continue;
            if (from <= start && end <= until) {
                flush();
                publish(page);
            } else {
                for (auto i = std::max(start, from); i < std::min(end, until); ++i) append(rows.at(i - start));
            }
        }
    }
    QJsonArray finish() { flush(); return pages; }
};

struct Subject {
    QString label;
    double first = 0, last = 0, sum = 0;
    int count = 0, estimates = 0;
};
inline QMap<int, Subject> subjects(const View& view, double start, double end) {
    QMap<int, Subject> tracks;
    const auto stop = view.lower(end);
    for (auto i = view.lower(start); i < stop; ++i) {
        const auto row = view.at(i);
        for (const auto& value : boxes(row)) {
            const auto b = value.toArray();
            if (b.at(0).toInt() <= 0) continue;
            auto& s = tracks[b.at(0).toInt()];
            if (!s.count && !s.estimates) {
                s.first = timeOf(row);
                s.label = b.at(1).toString();
            }
            s.last = timeOf(row);
            if (b.size() > 10 && b.at(10).toObject().value("interpolated").toBool()) {
                ++s.estimates;
                continue;
            }
            s.sum += b.at(2).toDouble();
            ++s.count;
        }
    }
    return tracks;
}

inline double overlap(const QJsonArray& a, const QJsonArray& b) {
    if (a.at(1) != b.at(1)) return 0;
    const auto span = [&](int k) {
        const double x = a.at(k).toDouble(), y = b.at(k).toDouble();
        return std::max(0., std::min(x + a.at(k+2).toDouble(), y + b.at(k+2).toDouble()) - std::max(x, y));
    };
    const double area = span(3) * span(4);
    return area / std::max(1e-12, a.at(5).toDouble()*a.at(6).toDouble() + b.at(5).toDouble()*b.at(6).toDouble() - area);
}

// Only accept unambiguous, reciprocal matches. No order-dependent assignment
// of two lookalike subjects to the same old identity.
inline int match(const QJsonArray& box, const QJsonArray& candidates) {
    int id = 0;
    double first = 0, second = 0;
    for (const auto& candidate : candidates) {
        const auto other = candidate.toArray();
        const double score = overlap(box, other);
        if (score > first) {
            second = first;
            first = score;
            id = other.at(0).toInt();
        } else second = std::max(second, score);
    }
    return first >= .40 && first - second >= .12 ? id : 0;
}

inline QJsonObject replace(const QJsonObject& base, const View& fresh, double start, double end, int& detached) {
    const View old(base);
    if (old.isEmpty() || fresh.isEmpty() || !(start < end)) return {};
    const auto a = old.lower(start), b = old.lower(end);
    if (timeOf(fresh.at(0)) < start - 1e-7 || timeOf(fresh.at(fresh.size()-1)) >= end) return {};
    QMap<int, QSet<int>> votes;
    QMap<int, QSet<int>> claims;
    const auto reconcile = [&](qsizetype index, qsizetype reference) {
        if (reference < 0 || reference >= old.size()) return;
        auto src = fresh.at(index), dst = old.at(reference);
        if (std::abs(timeOf(src) - timeOf(dst)) > std::max(.15, base.value("interval").toDouble() * 1.1)) return;
        const auto incoming = boxes(src), prior = boxes(dst);
        for (const auto& value : incoming) {
            const auto box = value.toArray();
            const int local = box.at(0).toInt(), remote = match(box, prior);
            if (remote <= 0) continue;
            for (const auto& entry : prior) {
                const auto candidate = entry.toArray();
                if (candidate.at(0).toInt() == remote && match(candidate, incoming) == local) {
                    votes[local].insert(remote);
                    claims[remote].insert(local);
                }
            }
        }
    };
    // Check both seams, preferring the old observation at the very same PTS.
    const auto nearest = [&](double t) {
        const auto r = old.lower(t);
        return r && (r == old.size() || t - timeOf(old.at(r-1)) < timeOf(old.at(r)) - t) ? r-1 : r;
    };
    reconcile(0, nearest(timeOf(fresh.at(0))));
    reconcile(fresh.size()-1, nearest(timeOf(fresh.at(fresh.size()-1))));
    if (a > 0) reconcile(0, a-1);
    if (b < old.size()) reconcile(fresh.size()-1, b);
    int maxId = base.value("maxId").toInt();
    if (!base.contains("maxId")) {
        for (qsizetype i = 0; i < old.size(); ++i)
            for (const auto& box : boxes(old.at(i))) maxId = std::max(maxId, box.toArray().at(0).toInt());
    }
    QMap<int,int> ids;
    Builder output;
    output.copy(old, 0, a);
    detached = 0;
    for (qsizetype i = 0; i < fresh.size(); ++i) {
        auto row = fresh.at(i).toArray();
        auto observations = row.at(3).toArray();
        for (qsizetype j = 0; j < observations.size(); ++j) {
            auto box = observations.at(j).toArray();
            const int local = box.at(0).toInt();
            if (!ids.contains(local)) {
                const auto choices = votes.value(local);
                if (choices.size() == 1 && claims.value(*choices.begin()).size() == 1) ids[local] = *choices.begin();
                else { ids[local] = ++maxId; ++detached; }
            }
            box[0] = ids[local];
            observations[j] = box;
        }
        row[3] = observations;
        output.append(row);
    }
    output.copy(old, b, old.size());
    auto result = base;
    result.remove("samples");
    result["pages"] = output.finish();
    result["maxId"] = maxId;
    result["revision"] = QUuid::createUuid().toString();
    return result;
}
} // namespace ScanPages
