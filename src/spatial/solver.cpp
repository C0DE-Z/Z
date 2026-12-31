#include "spatial/solver.h"

#include "spatial/linear.h"

#include <QPolygonF>

#include <algorithm>
#include <cmath>
#include <map>
#include <numeric>
#include <random>
#include <set>

namespace Spatial::Solver {
namespace {

using Tracking::Point;

constexpr double kDegrees = 57.29577951308232;

struct V3 {
    double x = 0, y = 0, z = 0;
};
V3 operator+(const V3& a, const V3& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
V3 operator-(const V3& a, const V3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
V3 operator*(const V3& a, double s) { return {a.x * s, a.y * s, a.z * s}; }
double dot(const V3& a, const V3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
V3 cross(const V3& a, const V3& b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
double length(const V3& a) { return std::sqrt(dot(a, a)); }
V3 unit(const V3& a) {
    const double l = length(a);
    return l > 0 ? a * (1 / l) : a;
}

// world to camera, x right y down z ahead
struct Eye {
    std::array<double, 9> r{1, 0, 0, 0, 1, 0, 0, 0, 1};
    V3 t;
    V3 turn(const V3& p) const { return {r[0] * p.x + r[1] * p.y + r[2] * p.z, r[3] * p.x + r[4] * p.y + r[5] * p.z, r[6] * p.x + r[7] * p.y + r[8] * p.z}; }
    V3 back(const V3& p) const { return {r[0] * p.x + r[3] * p.y + r[6] * p.z, r[1] * p.x + r[4] * p.y + r[7] * p.z, r[2] * p.x + r[5] * p.y + r[8] * p.z}; }
    V3 map(const V3& p) const { return turn(p) + t; }
    V3 centre() const { return back(t) * -1; }
    // a small turn on the camera's side, then a small shift
    void nudge(const double* d) {
        const double angle = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        for (int c = 0; c < 3; ++c) {
            double column[3] = {r[size_t(c)], r[size_t(3 + c)], r[size_t(6 + c)]};
            Linear::rotate(d, angle, column);
            for (int k = 0; k < 3; ++k) r[size_t(k * 3 + c)] = column[k];
        }
        double shift[3] = {t.x, t.y, t.z};
        Linear::rotate(d, angle, shift);
        t = {shift[0] + d[3], shift[1] + d[4], shift[2] + d[5]};
    }
};

double median(std::vector<double> v) {
    if (v.empty()) return 0;
    std::nth_element(v.begin(), v.begin() + ptrdiff_t(v.size() / 2), v.end());
    return v[v.size() / 2];
}

struct Shared {
    std::vector<int> track;
    std::vector<Point> a, b; // around the middle of the picture
};

struct Problem {
    const Tracks& tracks;
    double cx, cy;
    std::vector<int> keys; // frames
    explicit Problem(const Tracks& t) : tracks(t), cx((t.width - 1) / 2.0), cy((t.height - 1) / 2.0) {}
    bool seen(int track, int frame) const {
        const Track& t = tracks.all[size_t(track)];
        return frame >= t.first && frame <= t.last();
    }
    Point at(int track, int frame) const {
        const Track& t = tracks.all[size_t(track)];
        const Point& p = t.at[size_t(frame - t.first)];
        return {p.x - cx, p.y - cy};
    }
    Shared shared(int a, int b) const {
        Shared out;
        for (int i = 0; i < int(tracks.all.size()); ++i) {
            if (!seen(i, a) || !seen(i, b)) continue;
            out.track.push_back(i);
            out.a.push_back(at(i, a));
            out.b.push_back(at(i, b));
        }
        return out;
    }
};

V3 rayOf(const Point& p, double f) { return unit({p.x / f, p.y / f, 1}); }

// the turn that takes the rays of one picture onto the other, ignoring what doesnt fit.
// returns the median miss in pixels
double turnBetween(const Shared& s, double f, Eye& eye, std::vector<double>* misses = nullptr) {
    std::vector<double> weight(s.a.size(), 1.0), miss(s.a.size());
    double middle = 1e9;
    for (int round = 0; round < 6; ++round) {
        double m[9] = {};
        for (size_t i = 0; i < s.a.size(); ++i) {
            if (weight[i] <= 0) continue;
            const V3 p = rayOf(s.a[i], f), q = rayOf(s.b[i], f);
            const double from[3] = {p.x, p.y, p.z}, to[3] = {q.x, q.y, q.z};
            for (int r = 0; r < 3; ++r) for (int c = 0; c < 3; ++c) m[r * 3 + c] += to[r] * from[c] * weight[i];
        }
        const Linear::Svd3 d = Linear::svd3(m);
        double vt[9], u[9];
        for (int r = 0; r < 3; ++r) for (int c = 0; c < 3; ++c) vt[r * 3 + c] = d.v[c * 3 + r];
        std::copy(d.u, d.u + 9, u);
        double r[9];
        Linear::multiply3(u, vt, r);
        if (Linear::det3(r) < 0) {
            for (int k = 0; k < 3; ++k) u[k * 3 + 2] = -u[k * 3 + 2];
            Linear::multiply3(u, vt, r);
        }
        std::copy(r, r + 9, eye.r.begin());
        for (size_t i = 0; i < s.a.size(); ++i) {
            const V3 q = eye.turn(rayOf(s.a[i], f));
            miss[i] = q.z > 1e-6 ? std::hypot(q.x / q.z * f - s.b[i].x, q.y / q.z * f - s.b[i].y) : 1e9;
        }
        middle = median(miss);
        const double limit = std::max(0.5, middle * 2);
        for (size_t i = 0; i < s.a.size(); ++i) weight[i] = miss[i] < limit ? 1.0 / (1.0 + miss[i] / std::max(0.3, middle)) : 0.0;
    }
    if (misses) *misses = miss;
    eye.t = {};
    return middle;
}

// distance from the epipolar line, in pixels
double lineMiss(const Eye& e, const Point& a, const Point& b, double f) {
    const V3 p{a.x / f, a.y / f, 1}, q{b.x / f, b.y / f, 1};
    const V3 line = cross(e.t, e.turn(p)), other = e.back(cross(q, e.t));
    const double c = dot(q, line), d = line.x * line.x + line.y * line.y + other.x * other.x + other.y * other.y;
    return d > 1e-18 ? c / std::sqrt(d) * f : 0.0;
}

bool triangulate(const Eye& a, const Eye& b, const V3& ra, const V3& rb, V3& out) {
    const V3 ca = a.centre(), cb = b.centre(), da = a.back(ra), db = b.back(rb), w = ca - cb;
    const double aa = dot(da, da), bb = dot(db, db), ab = dot(da, db), aw = dot(da, w), bw = dot(db, w), det = aa * bb - ab * ab;
    if (det < 1e-10) return false;
    const double s = (ab * bw - bb * aw) / det, t = (aa * bw - ab * aw) / det;
    if (s <= 0 || t <= 0) return false;
    out = (ca + da * s + cb + db * t) * 0.5;
    return true;
}

// two pictures, known focal length: how the second one sits to the first
bool pairPose(const Shared& s, double f, double tolerance, Eye& best, int& fits, unsigned seed) {
    fits = 0;
    if (s.a.size() < 12) return false;
    Eye start;
    turnBetween(s, f, start);
    std::mt19937 rng(seed);
    const int n = int(s.a.size());
    const auto count = [&](const Eye& e) {
        int k = 0;
        for (int i = 0; i < n; ++i) k += std::abs(lineMiss(e, s.a[size_t(i)], s.b[size_t(i)], f)) < tolerance;
        return k;
    };
    const auto refine = [&](Eye& e, double within) {
        for (int pass = 0; pass < 3; ++pass) {
            std::vector<int> use;
            for (int i = 0; i < n; ++i) if (std::abs(lineMiss(e, s.a[size_t(i)], s.b[size_t(i)], f)) < within) use.push_back(i);
            if (use.size() < 8) return;
            double x[6] = {};
            const Eye from = e;
            const auto moved = [&](const double* v) {
                Eye m = from;
                double turn[6] = {v[0], v[1], v[2], 0, 0, 0};
                const V3 t = from.t;
                m.t = {};
                m.nudge(turn);
                m.t = unit(t + V3{v[3], v[4], v[5]});
                return m;
            };
            Linear::minimize(6, int(use.size()) + 1, x, [&](const double* v, double* r) {
                const Eye m = moved(v);
                for (size_t i = 0; i < use.size(); ++i) {
                    const double d = lineMiss(m, s.a[size_t(use[i])], s.b[size_t(use[i])], f);
                    r[i] = d / std::sqrt(1.0 + d * d / (tolerance * tolerance));
                }
                // the length of the shift means nothing
                r[use.size()] = (length(from.t + V3{v[3], v[4], v[5]}) - 1) * 0.1;
            }, 12);
            e = moved(x);
            within = std::max(tolerance, within * 0.5);
        }
    };
    for (int attempt = 0; attempt < 60; ++attempt) {
        // with the turn as a start two points give the direction of the shift
        Eye e = start;
        if (attempt >= 20) {
            // wrong when the shift looks like a turn, so shake it
            std::normal_distribution<double> shake(0, attempt >= 40 ? 0.12 : 0.05);
            double d[6] = {shake(rng), shake(rng), shake(rng) * 0.3, 0, 0, 0};
            e.nudge(d);
        }
        Eye leader;
        int most = -1;
        for (int k = 0; k < 40; ++k) {
            const int i = int(rng() % unsigned(n)), j = int(rng() % unsigned(n));
            const auto normal = [&](int at) { return cross(e.turn(rayOf(s.a[size_t(at)], f)), rayOf(s.b[size_t(at)], f)); };
            const V3 t = cross(normal(i), normal(j));
            if (i == j || length(t) < 1e-12) continue;
            Eye candidate = e;
            candidate.t = unit(t);
            const int c = [&] {
                int hits = 0;
                for (int q = 0; q < n; ++q) hits += std::abs(lineMiss(candidate, s.a[size_t(q)], s.b[size_t(q)], f)) < tolerance * 4;
                return hits;
            }();
            if (c > most) {
                most = c;
                leader = candidate;
            }
        }
        if (most < 8) continue;
        refine(leader, tolerance * 6);
        const int agree = count(leader);
        // in front of both cameras, whichever way the shift points
        int ahead[2] = {};
        for (int side = 0; side < 2; ++side) {
            Eye e2 = leader;
            if (side) e2.t = e2.t * -1;
            V3 p;
            for (int i = 0; i < n; ++i) {
                if (std::abs(lineMiss(e2, s.a[size_t(i)], s.b[size_t(i)], f)) < tolerance) ahead[side] += triangulate(Eye(), e2, rayOf(s.a[size_t(i)], f), rayOf(s.b[size_t(i)], f), p);
            }
        }
        if (ahead[1] > ahead[0]) leader.t = leader.t * -1;
        const int worth = std::max(ahead[0], ahead[1]);
        if (worth < agree * 0.6 || worth <= fits) continue;
        fits = worth;
        best = leader;
        if (fits > n * 0.9) break;
    }
    return fits >= 10;
}

struct Spot {
    V3 at;
    bool known = false;
};

struct Model {
    double f = 1000;
    std::map<int, Eye> eyes; // by key frame
    std::vector<Spot> spots; // by track
};

double huber(double r, double limit) { return r <= limit ? 1.0 : limit / r; }

// one camera against known points
bool resect(const Problem& p, const Model& m, int frame, Eye& eye, double tolerance, double* rms = nullptr) {
    std::vector<int> use;
    for (int i = 0; i < int(m.spots.size()); ++i) if (m.spots[size_t(i)].known && p.seen(i, frame)) use.push_back(i);
    if (use.size() < 6) return false;
    double limit = tolerance * 8, lambda = 1e-4, best = 1e300;
    const auto cost = [&](const Eye& e, double within) {
        double sum = 0;
        for (int i : use) {
            const V3 q = e.map(m.spots[size_t(i)].at);
            const Point o = p.at(i, frame);
            const double r = q.z > 1e-6 ? std::hypot(q.x / q.z * m.f - o.x, q.y / q.z * m.f - o.y) : 1e4;
            sum += r <= within ? r * r : 2 * within * r - within * within;
        }
        return sum;
    };
    for (int round = 0; round < 40; ++round) {
        if (round == 12) limit = tolerance * 2;
        if (round == 20) limit = tolerance;
        best = cost(eye, limit);
        std::vector<double> a(36, 0.0), b(6, 0.0);
        for (int i : use) {
            const V3 q = eye.map(m.spots[size_t(i)].at);
            if (q.z < 1e-6) continue;
            const Point o = p.at(i, frame);
            const double iz = 1 / q.z, rx = q.x * iz * m.f - o.x, ry = q.y * iz * m.f - o.y, w = huber(std::hypot(rx, ry), limit);
            const double du[3] = {m.f * iz, 0, -m.f * q.x * iz * iz}, dv[3] = {0, m.f * iz, -m.f * q.y * iz * iz};
            double jx[6], jy[6];
            const auto fill = [&](const double* d, double* j) {
                j[0] = d[2] * q.y - d[1] * q.z;
                j[1] = d[0] * q.z - d[2] * q.x;
                j[2] = d[1] * q.x - d[0] * q.y;
                std::copy(d, d + 3, j + 3);
            };
            fill(du, jx);
            fill(dv, jy);
            for (int r = 0; r < 6; ++r) {
                b[size_t(r)] -= w * (jx[r] * rx + jy[r] * ry);
                for (int c = 0; c < 6; ++c) a[size_t(r * 6 + c)] += w * (jx[r] * jx[c] + jy[r] * jy[c]);
            }
        }
        bool better = false;
        for (int attempt = 0; attempt < 6 && !better; ++attempt) {
            auto damped = a;
            auto step = b;
            for (int k = 0; k < 6; ++k) damped[size_t(k * 7)] = damped[size_t(k * 7)] * (1 + lambda) + 1e-12;
            if (Linear::cholesky(damped, step, 6)) {
                Eye next = eye;
                next.nudge(step.data());
                const double c = cost(next, limit);
                if (c < best) {
                    better = true;
                    const bool done = best - c < 1e-9 * best;
                    eye = next;
                    best = c;
                    lambda = std::max(1e-10, lambda * 0.2);
                    if (done && round > 20) round = 100;
                    break;
                }
            }
            lambda *= 8;
        }
        if (!better && round > 20) break;
    }
    int good = 0;
    double sum = 0;
    for (int i : use) {
        const V3 q = eye.map(m.spots[size_t(i)].at);
        const Point o = p.at(i, frame);
        const double r = q.z > 1e-6 ? std::hypot(q.x / q.z * m.f - o.x, q.y / q.z * m.f - o.y) : 1e4;
        if (r > tolerance * 2) continue;
        ++good;
        sum += r * r;
    }
    if (rms) *rms = good ? std::sqrt(sum / good) : 1e9;
    return good >= 6 && good * 3 >= int(use.size());
}

// points that are not known yet but were seen from far enough apart
void grow(const Problem& p, Model& m, double tolerance) {
    for (int i = 0; i < int(m.spots.size()); ++i) {
        Spot& spot = m.spots[size_t(i)];
        if (spot.known) continue;
        std::vector<int> frames;
        for (const auto& [frame, eye] : m.eyes) if (p.seen(i, frame)) frames.push_back(frame);
        if (frames.size() < 2) continue;
        double widest = 0;
        int a = -1, b = -1;
        for (size_t x = 0; x < frames.size(); ++x) for (size_t y = x + 1; y < frames.size(); ++y) {
            const Eye &ea = m.eyes[frames[x]], &eb = m.eyes[frames[y]];
            const double angle = std::acos(std::clamp(dot(unit(ea.back(rayOf(p.at(i, frames[x]), m.f))), unit(eb.back(rayOf(p.at(i, frames[y]), m.f)))), -1.0, 1.0));
            if (angle > widest) {
                widest = angle;
                a = frames[x];
                b = frames[y];
            }
        }
        if (widest * kDegrees < 0.6) continue;
        V3 at;
        if (!triangulate(m.eyes[a], m.eyes[b], rayOf(p.at(i, a), m.f), rayOf(p.at(i, b), m.f), at)) continue;
        int good = 0;
        for (int frame : frames) {
            const V3 q = m.eyes[frame].map(at);
            const Point o = p.at(i, frame);
            good += q.z > 1e-6 && std::hypot(q.x / q.z * m.f - o.x, q.y / q.z * m.f - o.y) < tolerance * 2;
        }
        if (good < 2 || good * 3 < int(frames.size()) * 2) continue;
        spot.at = at;
        spot.known = true;
    }
}

// everything at once: key cameras, points and the focal length. returns the rms miss in pixels
double adjust(const Problem& p, Model& m, double tolerance, bool focal, int rounds) {
    struct Seen {
        int eye, spot;
        Point at;
    };
    std::vector<int> frames;
    std::map<int, int> slot;
    for (const auto& [frame, eye] : m.eyes) {
        slot[frame] = int(frames.size());
        frames.push_back(frame);
    }
    std::vector<int> spots;
    std::vector<std::vector<Seen>> seen;
    for (int i = 0; i < int(m.spots.size()); ++i) {
        if (!m.spots[size_t(i)].known) continue;
        std::vector<Seen> list;
        for (size_t k = 0; k < frames.size(); ++k) if (p.seen(i, frames[k])) list.push_back({int(k), int(spots.size()), p.at(i, frames[k])});
        if (list.size() < 2) continue;
        spots.push_back(i);
        seen.push_back(std::move(list));
    }
    const int cameras = int(frames.size()), n = cameras * 6 + 1;
    if (cameras < 2 || spots.size() < 6) return 1e9;
    std::vector<Eye> eyes;
    for (int frame : frames) eyes.push_back(m.eyes[frame]);
    std::vector<V3> at;
    for (int i : spots) at.push_back(m.spots[size_t(i)].at);
    double f = m.f, lambda = 1e-4;
    const auto cost = [&](const std::vector<Eye>& e, const std::vector<V3>& x, double focalNow) {
        double sum = 0;
        for (size_t s = 0; s < seen.size(); ++s) for (const Seen& o : seen[s]) {
            const V3 q = e[size_t(o.eye)].map(x[s]);
            const double r = q.z > 1e-6 ? std::hypot(q.x / q.z * focalNow - o.at.x, q.y / q.z * focalNow - o.at.y) : 1e4;
            sum += r <= tolerance ? r * r : 2 * tolerance * r - tolerance * tolerance;
        }
        return sum;
    };
    double best = cost(eyes, at, f);
    for (int round = 0; round < rounds; ++round) {
        std::vector<double> a(size_t(n) * n, 0.0), b(size_t(n), 0.0);
        struct Block {
            double inverse[9], gradient[3];
            std::vector<std::pair<int, std::array<double, 18>>> eye; // camera slot, 6x3
            double focal[3] = {};
        };
        std::vector<Block> blocks(seen.size());
        for (size_t s = 0; s < seen.size(); ++s) {
            Block& block = blocks[s];
            double v[9] = {}, g[3] = {};
            for (const Seen& o : seen[s]) {
                const Eye& e = eyes[size_t(o.eye)];
                const V3 q = e.map(at[s]);
                if (q.z < 1e-6) continue;
                const double iz = 1 / q.z, nx = q.x * iz, ny = q.y * iz, r[2] = {nx * f - o.at.x, ny * f - o.at.y}, w = huber(std::hypot(r[0], r[1]), tolerance);
                const double d[2][3] = {{f * iz, 0, -f * nx * iz}, {0, f * iz, -f * ny * iz}}, df[2] = {nx, ny};
                double jc[2][6], jp[2][3];
                for (int k = 0; k < 2; ++k) {
                    jc[k][0] = d[k][2] * q.y - d[k][1] * q.z;
                    jc[k][1] = d[k][0] * q.z - d[k][2] * q.x;
                    jc[k][2] = d[k][1] * q.x - d[k][0] * q.y;
                    for (int c = 0; c < 3; ++c) {
                        jc[k][3 + c] = d[k][c];
                        jp[k][c] = d[k][0] * e.r[size_t(c)] + d[k][1] * e.r[size_t(3 + c)] + d[k][2] * e.r[size_t(6 + c)];
                    }
                }
                std::array<double, 18> cross{};
                const int base = o.eye * 6;
                for (int k = 0; k < 2; ++k) {
                    for (int i = 0; i < 6; ++i) {
                        b[size_t(base + i)] -= w * jc[k][i] * r[k];
                        for (int j = 0; j < 6; ++j) a[size_t(base + i) * n + base + j] += w * jc[k][i] * jc[k][j];
                        for (int j = 0; j < 3; ++j) cross[size_t(i * 3 + j)] += w * jc[k][i] * jp[k][j];
                        a[size_t(base + i) * n + n - 1] += w * jc[k][i] * df[k];
                        a[size_t(n - 1) * n + base + i] += w * jc[k][i] * df[k];
                    }
                    a[size_t(n) * n - 1] += w * df[k] * df[k];
                    b[size_t(n - 1)] -= w * df[k] * r[k];
                    for (int i = 0; i < 3; ++i) {
                        g[i] -= w * jp[k][i] * r[k];
                        block.focal[i] += w * jp[k][i] * df[k];
                        for (int j = 0; j < 3; ++j) v[i * 3 + j] += w * jp[k][i] * jp[k][j];
                    }
                }
                block.eye.push_back({o.eye, cross});
            }
            std::copy(v, v + 9, block.inverse); // inverted below, once the damping is known
            std::copy(g, g + 3, block.gradient);
        }
        bool better = false;
        for (int attempt = 0; attempt < 7 && !better; ++attempt) {
            std::vector<double> s = a, x = b;
            for (int k = 0; k < n; ++k) s[size_t(k) * n + k] = s[size_t(k) * n + k] * (1 + lambda) + 1e-9;
            if (!focal) s[size_t(n) * n - 1] += 1e15;
            // the first camera is where the world starts, and one length has to be fixed
            for (int k = 0; k < 6; ++k) s[size_t(k) * n + k] += 1e15;
            std::vector<std::array<double, 9>> inverses(blocks.size());
            for (size_t p3 = 0; p3 < blocks.size(); ++p3) {
                const Block& block = blocks[p3];
                Tracking::Matrix v;
                std::copy(block.inverse, block.inverse + 9, v.begin());
                for (int k = 0; k < 3; ++k) v[size_t(k * 4)] = v[size_t(k * 4)] * (1 + lambda) + 1e-9;
                const auto inv = Tracking::inverse(v);
                inverses[p3] = inv.value_or(Tracking::Matrix{});
                if (!inv) continue;
                // take the point out of the system
                std::vector<std::pair<int, std::array<double, 18>>> carried;
                for (const auto& [eye, w] : block.eye) {
                    std::array<double, 18> y{};
                    for (int i = 0; i < 6; ++i) for (int j = 0; j < 3; ++j) for (int k = 0; k < 3; ++k) y[size_t(i * 3 + j)] += w[size_t(i * 3 + k)] * (*inv)[size_t(k * 3 + j)];
                    carried.push_back({eye, y});
                }
                double fy[3] = {};
                for (int j = 0; j < 3; ++j) for (int k = 0; k < 3; ++k) fy[j] += block.focal[k] * (*inv)[size_t(k * 3 + j)];
                for (const auto& [e1, y] : carried) {
                    for (const auto& [e2, w] : block.eye) {
                        for (int i = 0; i < 6; ++i) for (int j = 0; j < 6; ++j) {
                            double sum = 0;
                            for (int k = 0; k < 3; ++k) sum += y[size_t(i * 3 + k)] * w[size_t(j * 3 + k)];
                            s[size_t(e1 * 6 + i) * n + e2 * 6 + j] -= sum;
                        }
                    }
                    for (int i = 0; i < 6; ++i) {
                        double sum = 0, grad = 0;
                        for (int k = 0; k < 3; ++k) {
                            sum += y[size_t(i * 3 + k)] * block.focal[k];
                            grad += y[size_t(i * 3 + k)] * block.gradient[k];
                        }
                        s[size_t(e1 * 6 + i) * n + n - 1] -= sum;
                        s[size_t(n - 1) * n + e1 * 6 + i] -= sum;
                        x[size_t(e1 * 6 + i)] -= grad;
                    }
                }
                for (int k = 0; k < 3; ++k) {
                    s[size_t(n) * n - 1] -= fy[k] * block.focal[k];
                    x[size_t(n - 1)] -= fy[k] * block.gradient[k];
                }
            }
            if (Linear::cholesky(s, x, n)) {
                std::vector<Eye> nextEyes = eyes;
                for (int c = 0; c < cameras; ++c) nextEyes[size_t(c)].nudge(x.data() + c * 6);
                const double nextF = focal ? f + x[size_t(n - 1)] : f;
                std::vector<V3> nextAt = at;
                for (size_t p3 = 0; p3 < blocks.size(); ++p3) {
                    double g[3];
                    std::copy(blocks[p3].gradient, blocks[p3].gradient + 3, g);
                    for (int k = 0; k < 3; ++k) g[k] -= blocks[p3].focal[k] * (focal ? x[size_t(n - 1)] : 0.0);
                    for (const auto& [eye, w] : blocks[p3].eye) for (int k = 0; k < 3; ++k) for (int i = 0; i < 6; ++i) g[k] -= w[size_t(i * 3 + k)] * x[size_t(eye * 6 + i)];
                    double d[3] = {};
                    for (int i = 0; i < 3; ++i) for (int k = 0; k < 3; ++k) d[i] += inverses[p3][size_t(i * 3 + k)] * g[k];
                    nextAt[p3] = at[p3] + V3{d[0], d[1], d[2]};
                }
                const double c = nextF > p.tracks.height * 0.2 && nextF < p.tracks.height * 12 ? cost(nextEyes, nextAt, nextF) : 1e300;
                if (std::isfinite(c) && c < best) {
                    better = true;
                    const bool done = best - c < 1e-7 * best;
                    best = c;
                    eyes = std::move(nextEyes);
                    at = std::move(nextAt);
                    f = nextF;
                    lambda = std::max(1e-9, lambda * 0.2);
                    if (done) round = rounds;
                    break;
                }
            }
            lambda *= 8;
        }
        if (!better) break;
    }
    m.f = f;
    for (int c = 0; c < cameras; ++c) m.eyes[frames[size_t(c)]] = eyes[size_t(c)];
    for (size_t s = 0; s < spots.size(); ++s) m.spots[size_t(spots[s])].at = at[s];
    double sum = 0;
    int count = 0;
    for (size_t s = 0; s < seen.size(); ++s) for (const Seen& o : seen[s]) {
        const V3 q = eyes[size_t(o.eye)].map(at[s]);
        const double r = q.z > 1e-6 ? std::hypot(q.x / q.z * f - o.at.x, q.y / q.z * f - o.at.y) : 1e4;
        if (r > tolerance * 4) continue;
        sum += r * r;
        ++count;
    }
    return count ? std::sqrt(sum / count) : 1e9;
}

// forgets points that dont fit
int prune(const Problem& p, Model& m, double limit) {
    int left = 0;
    for (int i = 0; i < int(m.spots.size()); ++i) {
        Spot& s = m.spots[size_t(i)];
        if (!s.known) continue;
        double sum = 0;
        int n = 0;
        bool behind = false;
        for (const auto& [frame, eye] : m.eyes) {
            if (!p.seen(i, frame)) continue;
            const V3 q = eye.map(s.at);
            const Point o = p.at(i, frame);
            behind = behind || q.z < 1e-6;
            sum += std::pow(q.x / q.z * m.f - o.x, 2) + std::pow(q.y / q.z * m.f - o.y, 2);
            ++n;
        }
        if (behind || n < 2 || std::sqrt(sum / n) > limit) s.known = false;
        else ++left;
    }
    return left;
}

// puts every key frame in one model for a given focal length
bool build(const Problem& p, double f, double tolerance, int upTo, Model& m, double& rms, const std::function<bool(double)>& tick, bool focal) {
    m = {};
    m.f = f;
    m.spots.assign(p.tracks.all.size(), {});
    // the pair that shares the most and still sees depth
    int a = -1, b = -1;
    double worth = 0;
    const int count = std::min(upTo, int(p.keys.size()));
    for (int i = 0; i < count; ++i) for (int j = i + 1; j < count; ++j) {
        const Shared s = p.shared(p.keys[size_t(i)], p.keys[size_t(j)]);
        if (s.a.size() < 24) continue;
        Eye e;
        const double miss = turnBetween(s, f, e);
        const double value = std::min(miss, p.tracks.width * 0.03) * std::sqrt(double(s.a.size()));
        if (value > worth) {
            worth = value;
            a = i;
            b = j;
        }
    }
    if (a < 0) return false;
    const Shared s = p.shared(p.keys[size_t(a)], p.keys[size_t(b)]);
    Eye second;
    int fits = 0;
    if (!pairPose(s, f, tolerance, second, fits, 11)) return false;
    m.eyes[p.keys[size_t(a)]] = Eye();
    m.eyes[p.keys[size_t(b)]] = second;
    grow(p, m, tolerance);
    rms = adjust(p, m, tolerance, false, 12);
    prune(p, m, tolerance * 3);
    // then the others, nearest first
    std::set<int> waiting;
    for (int k = 0; k < count; ++k) if (k != a && k != b) waiting.insert(k);
    while (!waiting.empty()) {
        if (tick && !tick(1.0 - double(waiting.size()) / count)) return false;
        int pick = -1, most = 0;
        for (int k : waiting) {
            int known = 0;
            for (int i = 0; i < int(m.spots.size()); ++i) known += m.spots[size_t(i)].known && p.seen(i, p.keys[size_t(k)]);
            // the more neighbours the better the guess
            if (known > most) {
                most = known;
                pick = k;
            }
        }
        if (pick < 0 || most < 8) return false;
        waiting.erase(pick);
        const int frame = p.keys[size_t(pick)];
        // starts where the closest camera is
        const Eye* near = nullptr;
        int gap = 1 << 30;
        for (const auto& [other, eye] : m.eyes) if (std::abs(other - frame) < gap) {
            gap = std::abs(other - frame);
            near = &eye;
        }
        Eye eye = *near;
        if (!resect(p, m, frame, eye, tolerance)) return false;
        m.eyes[frame] = eye;
        grow(p, m, tolerance);
        if (m.eyes.size() % 3 == 0) {
            rms = adjust(p, m, tolerance, focal, 6);
            prune(p, m, tolerance * 3);
        }
    }
    rms = adjust(p, m, tolerance, focal, 25);
    return prune(p, m, tolerance * 3) >= 12;
}

Pose poseOf(const Eye& e, double time) {
    // to y up and looking down -z, both for the world and the camera
    const auto& r = e.r;
    const float m[9] = {float(r[0]), float(-r[3]), float(-r[6]), float(-r[1]), float(r[4]), float(r[7]), float(-r[2]), float(r[5]), float(r[8])};
    const V3 c = e.centre();
    return {time, QVector3D(float(c.x), float(-c.y), float(-c.z)), QQuaternion::fromRotationMatrix(QMatrix3x3(m)).normalized()};
}

} // namespace

void Tracks::add(const Tracking::Pyramid& picture, double time, const std::function<QRgb(double, double)>& color) {
    const int frame = frames();
    times.push_back(time);
    width = picture.base().width;
    height = picture.base().height;
    std::vector<Point> here;
    if (frame > 0) {
        std::vector<Point> from;
        for (int i : live) from.push_back(all[size_t(i)].at.back());
        const auto found = Tracking::follow(before, picture, from);
        std::vector<int> kept;
        for (size_t k = 0; k < found.size(); ++k) {
            if (!found[k].ok) continue;
            all[size_t(live[k])].at.push_back(found[k].at);
            here.push_back(found[k].at);
            kept.push_back(live[k]);
        }
        live = std::move(kept);
    }
    if (int(live.size()) < wanted * 4 / 5) {
        const double spacing = std::max(6.0, std::sqrt(double(width) * height / wanted) * 0.55);
        for (const Point& p : Tracking::corners(picture.base(), wanted - int(live.size()), spacing, {}, here)) {
            Track t;
            t.first = frame;
            t.at = {p};
            if (color) t.color = color(p.x, p.y);
            live.push_back(int(all.size()));
            all.push_back(std::move(t));
        }
    }
    before = picture;
}

Result solve(const Tracks& tracks, const Options& options, const std::function<bool(double)>& progress) {
    Result out;
    const auto tell = [&](double at) {
        if (progress && !progress(at)) out.cancelled = true;
        return !out.cancelled;
    };
    if (tracks.frames() < 2 || tracks.width < 32) {
        out.error = "There are too few frames to work out a camera move.";
        return out;
    }
    Problem p(tracks);
    const double tolerance = std::max(0.6, options.tolerance * tracks.height / 1080.0);
    const auto focalOf = [&](double fov) { return tracks.height / 2.0 / std::tan(fov / 2 / kDegrees); };
    const auto fovOf = [&](double f) { return 2 * std::atan(tracks.height / 2.0 / f) * kDegrees; };

    // key frames where the picture has moved on
    double step = tracks.width * 0.025;
    for (int attempt = 0; attempt < 12; ++attempt) {
        p.keys = {0};
        for (int f = 1; f < tracks.frames(); ++f) {
            const Shared s = p.shared(p.keys.back(), f);
            if (s.a.size() < 16) {
                if (p.keys.back() == f - 1) {
                    out.error = QString("The points get lost at %1 s. Try a shorter piece, or one without fast blur.").arg(tracks.times[size_t(f)], 0, 'f', 2);
                    return out;
                }
                p.keys.push_back(f - 1);
                --f;
                continue;
            }
            std::vector<double> moved;
            for (size_t i = 0; i < s.a.size(); ++i) moved.push_back(std::hypot(s.a[i].x - s.b[i].x, s.a[i].y - s.b[i].y));
            size_t seenBefore = 0;
            for (int i = 0; i < int(tracks.all.size()); ++i) seenBefore += p.seen(i, p.keys.back());
            if (median(moved) > step || s.a.size() * 2 < seenBefore) p.keys.push_back(f);
        }
        if (p.keys.back() != tracks.frames() - 1) p.keys.push_back(tracks.frames() - 1);
        if (p.keys.size() <= 36) break;
        step *= 1.4;
    }
    if (!tell(0.05)) return out;

    // does anything move against anything else, or did the camera only turn
    const double guess = options.fov > 0 ? options.fov : 40.0;
    const std::vector<double> tries = options.fov > 0 ? std::vector<double>{options.fov} : std::vector<double>{18, 25, 32, 40, 50, 62, 76};
    double bestTurn = 1e9, turnFov = guess, farthest = 0;
    std::vector<Shared> links;
    for (size_t k = 0; k + 1 < p.keys.size(); ++k) {
        // as far apart as they still share enough
        size_t j = k + 1;
        while (j + 1 < p.keys.size() && p.shared(p.keys[k], p.keys[j + 1]).a.size() >= 40) ++j;
        links.push_back(p.shared(p.keys[k], p.keys[j]));
        std::vector<double> moved;
        for (size_t i = 0; i < links.back().a.size(); ++i) moved.push_back(std::hypot(links.back().a[i].x - links.back().b[i].x, links.back().a[i].y - links.back().b[i].y));
        farthest = std::max(farthest, median(moved));
    }
    const auto turnMiss = [&](double fov) {
        std::vector<double> all;
        for (const Shared& s : links) {
            Eye e;
            all.push_back(turnBetween(s, focalOf(fov), e));
        }
        return *std::max_element(all.begin(), all.end());
    };
    for (double fov : tries) {
        const double miss = turnMiss(fov);
        if (miss < bestTurn) {
            bestTurn = miss;
            turnFov = fov;
        }
    }
    if (options.fov <= 0) {
        // the list above is coarse, look closer before judging
        double low = turnFov * 0.72, high = turnFov * 1.38;
        for (int k = 0; k < 16; ++k) {
            const double a = low + (high - low) * 0.382, b = low + (high - low) * 0.618;
            if (turnMiss(a) < turnMiss(b)) high = b;
            else low = a;
        }
        const double closer = (low + high) / 2, miss = turnMiss(closer);
        if (miss < bestTurn) {
            bestTurn = miss;
            turnFov = closer;
        }
    }
    const double per1080 = 1080.0 / tracks.height;
    CameraSolve& solve = out.solve;
    solve.aspect = double(tracks.width) / tracks.height;
    const bool still = farthest * per1080 < 6;
    if (still || bestTurn < tolerance * 0.75) {
        if (farthest * per1080 < 60 && options.fov <= 0) turnFov = guess; // too little to tell
        const double f = focalOf(turnFov);
        solve.rotationOnly = true;
        solve.fov = turnFov;
        Eye eye;
        double sum = 0;
        int n = 0;
        size_t key = 0;
        Eye base;
        for (int frame = 0; frame < tracks.frames(); ++frame) {
            if (frame % 16 == 0 && !tell(0.1 + 0.85 * frame / tracks.frames())) return out;
            while (key + 1 < p.keys.size() && p.keys[key + 1] <= frame - 1) {
                // measured from key to key, so the error doesnt grow with every frame
                Eye turn;
                turnBetween(p.shared(p.keys[key], p.keys[key + 1]), f, turn);
                Linear::multiply3(turn.r.data(), base.r.data(), base.r.data());
                ++key;
            }
            eye = base;
            if (frame > p.keys[key]) {
                const Shared s = p.shared(p.keys[key], frame);
                if (s.a.size() >= 6) {
                    Eye turn;
                    sum += turnBetween(s, f, turn);
                    ++n;
                    Linear::multiply3(turn.r.data(), base.r.data(), eye.r.data());
                }
            }
            solve.poses.push_back(poseOf(eye, tracks.times[size_t(frame)]));
        }
        solve.error = n ? sum / n * per1080 : 0;
        solve.offset = {0, 1.2f, 6};
        out.ok = true;
        out.note = still ? "The camera stands still, so there is no depth in the solve."
                         : "The camera only turns. Objects will stay put, but there are no points to place them on.";
        return out;
    }

    Model best;
    double bestScore = 1e18, bestRms = 0;
    for (size_t k = 0; k < tries.size(); ++k) {
        if (!tell(0.1 + 0.4 * double(k) / double(tries.size()))) return out;
        Model m;
        double rms = 0;
        if (!build(p, focalOf(tries[k]), tolerance, 9, m, rms, {}, options.fov <= 0)) continue;
        int known = 0;
        for (const Spot& s : m.spots) known += s.known;
        const double fov = fovOf(m.f);
        // lenses outside of this are hardly ever real
        const double odd = fov < 12 || fov > 100 ? 3.0 : 1.0;
        const double score = rms / std::sqrt(double(known)) * odd;
        if (score < bestScore) {
            bestScore = score;
            best = m;
            bestRms = rms;
        }
    }
    if (bestScore > 1e17) {
        out.error = "The camera move could not be worked out. It needs a shot that moves sideways or forwards past things at different distances. Track a flat surface instead.";
        return out;
    }
    Model full;
    double rms = bestRms;
    const bool whole = build(p, best.f, tolerance, int(p.keys.size()), full, rms, [&](double at) { return tell(0.5 + 0.3 * at); }, options.fov <= 0);
    if (out.cancelled) return out;
    if (!whole) {
        out.error = "The camera move could only be followed for a part of the shot. Try a shorter piece, or track a flat surface instead.";
        return out;
    }
    grow(p, full, tolerance);
    rms = adjust(p, full, tolerance, options.fov <= 0, 30);
    prune(p, full, tolerance * 2);
    rms = adjust(p, full, tolerance, options.fov <= 0, 20);

    // the frames in between
    Eye eye = full.eyes.begin()->second;
    std::vector<Eye> eyes;
    std::vector<double> misses;
    int lost = 0;
    for (int frame = 0; frame < tracks.frames(); ++frame) {
        if (frame % 8 == 0 && !tell(0.8 + 0.19 * frame / tracks.frames())) return out;
        const auto known = full.eyes.find(frame);
        if (known != full.eyes.end()) eye = known->second;
        double miss = 0;
        Eye next = eye;
        if (resect(p, full, frame, next, tolerance, &miss)) {
            eye = next;
            misses.push_back(miss);
        } else {
            ++lost;
        }
        eyes.push_back(eye);
    }
    if (lost * 4 > tracks.frames()) {
        out.error = "Too many frames could not be placed. Try a shorter piece, or track a flat surface instead.";
        return out;
    }
    double sum = 0;
    for (double miss : misses) sum += miss;
    solve.error = misses.empty() ? 0 : sum / double(misses.size()) * per1080;
    solve.fov = options.fov > 0 ? options.fov : fovOf(full.f);
    for (int frame = 0; frame < tracks.frames(); ++frame) solve.poses.push_back(poseOf(eyes[size_t(frame)], tracks.times[size_t(frame)]));
    std::vector<double> depths;
    for (int i = 0; i < int(full.spots.size()); ++i) {
        const Spot& s = full.spots[size_t(i)];
        if (!s.known) continue;
        solve.points.push_back({QVector3D(float(s.at.x), float(-s.at.y), float(-s.at.z)), tracks.all[size_t(i)].color});
        depths.push_back(eyes.front().map(s.at).z);
    }
    out.pointsUsed = int(solve.points.size());
    // nobody can tell how big things are from pictures. six units to the middle of the shot is
    // where the camera of a new scene stands
    const double middle = median(depths);
    solve.scale = middle > 1e-9 ? 6.0 / middle : 1.0;
    // the first frame stands level and looks straight ahead
    const Pose first = solve.poses.front();
    const QQuaternion upright = first.rotation.inverted();
    for (Pose& pose : solve.poses) {
        pose.position = upright.rotatedVector(pose.position - first.position);
        pose.rotation = (upright * pose.rotation).normalized();
    }
    for (CloudPoint& point : solve.points) point.position = upright.rotatedVector(point.position - first.position);
    solve.offset = {0, 1.2f, 6};
    out.ok = true;
    if (solve.error > 3) out.note = QString("The solve is off by %1 pixels on average. A shorter piece or more detail may do better.").arg(solve.error, 0, 'f', 1);
    tell(1);
    return out;
}

bool level(CameraSolve& solve) {
    if (solve.points.size() < 30) return false;
    // as the first camera sees it, without the alignment so far
    std::vector<QVector3D> points;
    for (const CloudPoint& p : solve.points) points.push_back(p.position);
    std::vector<double> sizes;
    for (const QVector3D& p : points) sizes.push_back(double(p.length()));
    const float tolerance = float(median(sizes) * 0.02);
    std::mt19937 rng(5);
    int most = 0;
    QVector3D normal;
    float height = 0;
    for (int round = 0; round < 3000; ++round) {
        const QVector3D &a = points[rng() % points.size()], &b = points[rng() % points.size()], &c = points[rng() % points.size()];
        QVector3D n = QVector3D::crossProduct(b - a, c - a);
        if (n.length() < 1e-9f) continue;
        n.normalize();
        if (n.y() < 0) n = -n;
        if (n.y() < 0.75f) continue; // cameras are rarely held at an angle
        const float d = QVector3D::dotProduct(n, a);
        if (d >= 0) continue; // the floor is below the lens
        int count = 0, below = 0;
        for (const QVector3D& p : points) {
            const float off = QVector3D::dotProduct(n, p) - d;
            count += std::abs(off) < tolerance;
            below += off < -tolerance * 3;
        }
        count -= below;
        if (count > most) {
            most = count;
            normal = n;
            height = d;
        }
    }
    if (most < std::max<int>(12, int(points.size()) / 10)) return false;
    // again with all the points on it, until it settles
    QVector3D mean;
    for (int round = 0; round < 8; ++round) {
        std::vector<double> cov(9, 0.0), values, vectors;
        QVector3D middle;
        int n = 0;
        for (const QVector3D& p : points) if (std::abs(QVector3D::dotProduct(normal, p) - height) < tolerance) middle += p, ++n;
        if (n < 3) break;
        mean = middle / float(n);
        for (const QVector3D& p : points) {
            if (std::abs(QVector3D::dotProduct(normal, p) - height) >= tolerance) continue;
            const QVector3D d = p - mean;
            for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) cov[size_t(i * 3 + j)] += double(d[i]) * d[j];
        }
        Linear::eigenSymmetric(cov, 3, values, vectors);
        QVector3D better{float(vectors[0]), float(vectors[3]), float(vectors[6])};
        if (better.y() < 0) better = -better;
        if (QVector3D::dotProduct(better, normal) < 0.9f) break;
        const bool settled = QVector3D::dotProduct(better, normal) > 0.9999999f;
        normal = better;
        height = QVector3D::dotProduct(normal, mean);
        if (settled) break;
    }
    const QQuaternion turn = QQuaternion::rotationTo(normal, QVector3D(0, 1, 0));
    solve.turn = eulerOf(turn);
    // as high as the first camera of a new scene
    const float lift = -QVector3D::dotProduct(normal, mean);
    solve.scale = 1.2 / std::max(1e-6f, lift);
    solve.offset = {0, 1.2f, 6};
    return true;
}

bool carry(const CameraSolve& solve, SurfaceTrack& track, double start, double end) {
    if (solve.poses.size() < 2 || solve.rotationOnly || track.frames.empty()) return false;
    constexpr double sure = 0.65;
    std::vector<const SurfaceFrame*> good;
    const SurfaceFrame* anchor = nullptr;
    for (const SurfaceFrame& f : track.frames) {
        if (!f.manual && f.confidence < sure) continue;
        good.push_back(&f);
        if (f.manual && !anchor) anchor = &f;
    }
    if (!anchor) return false;
    while (good.size() > 40) {
        std::vector<const SurfaceFrame*> half;
        for (size_t i = 0; i < good.size(); i += 2) half.push_back(good[i]);
        good = half;
    }
    const double tall = std::tan(solve.fov * 3.14159265358979 / 360.0), wide = tall * track.footageAspect;
    const auto sight = [&](const QPointF& c) { return QVector3D(float((c.x() * 2 - 1) * wide), float((1 - c.y() * 2) * tall), -1.0f); };
    const Pose from = solve.at(anchor->time);
    const auto pose = PlanePose::fromCorners(anchor->corners, solve.fov, track.footageAspect, track.width, track.width / std::max(1e-6, track.aspect));
    if (!pose) return false;
    // over the picture one over the distance is a flat slope, so three numbers place it
    const float w = float(track.width / 2), h = float(track.width / std::max(1e-6, track.aspect) / 2);
    const std::array<QVector3D, 4> shape{QVector3D(-w, h, 0), {w, h, 0}, {w, -h, 0}, {-w, -h, 0}};
    std::array<double, 4> near{};
    for (size_t i = 0; i < 4; ++i) near[i] = solve.scale / std::max(1e-6, -double(pose->map(shape[i]).z()));
    const std::array<QVector3D, 4> rays{sight(anchor->corners[0]), sight(anchor->corners[1]), sight(anchor->corners[2]), sight(anchor->corners[3])};
    const double unit = (near[0] + near[1] + near[2] + near[3]) / 4;
    std::vector<double> guess(3, 0.0), rows(9, 0.0), side(3, 0.0);
    for (size_t i = 0; i < 4; ++i) {
        const double v[3] = {1, rays[i].x(), rays[i].y()};
        for (int a = 0; a < 3; ++a) {
            side[size_t(a)] += v[a] * near[i] / unit;
            for (int b = 0; b < 3; ++b) rows[size_t(a * 3 + b)] += v[a] * v[b];
        }
    }
    for (int a = 0; a < 3; ++a) rows[size_t(a * 4)] += 1e-9;
    if (!Linear::cholesky(rows, side, 3)) return false;
    guess = side;
    const auto placed = [&](const double* p) {
        std::array<QVector3D, 4> out;
        for (size_t i = 0; i < 4; ++i) {
            const double inverse = std::max(1e-3, p[0] + p[1] * rays[i].x() + p[2] * rays[i].y()) * unit;
            out[i] = from.position + from.rotation.rotatedVector(rays[i] / float(inverse));
        }
        return out;
    };
    const auto seen = [&](const Pose& eye, const QVector3D& at) -> std::optional<QPointF> {
        const QVector3D p = eye.rotation.inverted().rotatedVector(at - eye.position);
        if (p.z() > -1e-6f) return std::nullopt;
        return QPointF((p.x() / -p.z() / wide + 1) / 2, (1 - p.y() / -p.z() / tall) / 2);
    };
    constexpr double pixels = 1000;
    // points the camera solve has on it. they were followed for longer than the surface was
    struct Known {
        double x, y, depth, weight;
    };
    std::vector<Known> known;
    int m = int(good.size()) * 8 + 3;
    const auto residual = [&](const double* p, double* r) {
        const auto corners = placed(p);
        for (size_t k = 0; k < good.size(); ++k) {
            const Pose eye = solve.at(good[k]->time);
            for (size_t i = 0; i < 4; ++i) {
                const QPointF off = seen(eye, corners[i]).value_or(QPointF(5, 5)) - good[k]->corners[i];
                r[k * 8 + i * 2] = off.x() * pixels;
                r[k * 8 + i * 2 + 1] = off.y() * pixels / track.footageAspect;
            }
        }
        // without much movement there is only the guess to go by
        const size_t rest = good.size() * 8;
        for (int i = 0; i < 3; ++i) r[rest + size_t(i)] = p[i] - guess[size_t(i)];
        for (size_t i = 0; i < known.size(); ++i) {
            const Known& k = known[i];
            r[rest + 3 + i] = ((p[0] + p[1] * k.x + p[2] * k.y) * unit * k.depth - 1) * k.weight;
        }
    };
    // the guess can be a long way out, start from the best of a few distances
    double best[3] = {guess[0], guess[1], guess[2]}, least = 1e300;
    std::vector<double> r(static_cast<size_t>(m));
    for (double power = -3; power <= 3.01; power += 0.5) {
        const double size = std::pow(2.0, power), p[3] = {guess[0] * size, guess[1] * size, guess[2] * size};
        residual(p, r.data());
        const double cost = std::inner_product(r.begin(), r.end(), r.begin(), 0.0);
        if (cost < least) least = cost, std::copy(p, p + 3, best);
    }
    Linear::minimize(3, m, best, residual, 40);
    {
        QPolygonF outline;
        QPointF middle;
        for (const QVector3D& ray : rays) middle += QPointF(ray.x(), ray.y()) / 4;
        for (const QVector3D& ray : rays) outline << middle + (QPointF(ray.x(), ray.y()) - middle) * 1.15;
        std::vector<Known> inside;
        for (const CloudPoint& c : solve.points) {
            const QVector3D p = from.rotation.inverted().rotatedVector(c.position - from.position);
            if (p.z() > -1e-6f || !outline.containsPoint(QPointF(p.x() / -p.z(), p.y() / -p.z()), Qt::OddEvenFill)) continue;
            inside.push_back({p.x() / -p.z(), p.y() / -p.z(), -double(p.z()), 1});
        }
        for (int round = 0; round < 4 && inside.size() >= 3; ++round) {
            known = inside;
            const double loose = round ? 0.03 : 0.12;
            for (Known& k : known) {
                // some are on things in front of it or behind
                const double off = ((best[0] + best[1] * k.x + best[2] * k.y) * unit * k.depth - 1) / loose;
                k.weight = 60 / (1 + off * off);
            }
            m = int(good.size() * 8 + 3 + known.size());
            Linear::minimize(3, m, best, residual, 20);
        }
    }
    const auto corners = placed(best);
    const auto at = [&](double time) -> std::optional<std::array<QPointF, 4>> {
        std::array<QPointF, 4> out;
        const Pose eye = solve.at(time);
        for (size_t i = 0; i < 4; ++i) {
            const auto p = seen(eye, corners[i]);
            if (!p) return std::nullopt;
            out[i] = *p;
        }
        return out;
    };
    double miss = 0;
    for (const SurfaceFrame* f : good) {
        const auto here = at(f->time);
        if (!here) return false;
        for (size_t i = 0; i < 4; ++i) miss += std::hypot((*here)[i].x() - f->corners[i].x(), ((*here)[i].y() - f->corners[i].y()) / track.footageAspect) * pixels / 4 / good.size();
    }
    if (miss > 6) return false;

    std::vector<SurfaceFrame> kept;
    for (const SurfaceFrame& f : track.frames) if (f.manual || f.confidence >= sure) kept.push_back(f);
    std::vector<SurfaceFrame> all = kept;
    for (const Pose& p : solve.poses) {
        if (p.time < start - 0.004 || p.time > end + 0.004) continue;
        const auto next = std::lower_bound(kept.begin(), kept.end(), p.time, [](const SurfaceFrame& f, double t) { return f.time < t; });
        if ((next != kept.end() && next->time - p.time < 0.004) || (next != kept.begin() && p.time - (next - 1)->time < 0.004)) continue;
        auto here = at(p.time);
        if (!here) continue;
        // meets the frames that were tracked without a jump
        double sum = 0;
        std::array<QPointF, 4> shift{};
        for (const SurfaceFrame* f : {next != kept.begin() ? &*(next - 1) : nullptr, next != kept.end() ? &*next : nullptr}) {
            const auto there = f ? at(f->time) : std::nullopt;
            if (!there) continue;
            const double weight = std::max(0.0, 1 - std::abs(f->time - p.time) / 0.4);
            sum += weight;
            for (size_t i = 0; i < 4; ++i) shift[i] += (f->corners[i] - (*there)[i]) * weight;
        }
        for (size_t i = 0; i < 4; ++i) (*here)[i] += shift[i] / std::max(1.0, sum);
        SurfaceFrame f;
        f.time = p.time;
        f.corners = *here;
        f.confidence = 0.6f;
        all.push_back(f);
    }
    std::sort(all.begin(), all.end(), [](const SurfaceFrame& a, const SurfaceFrame& b) { return a.time < b.time; });
    track.frames = std::move(all);
    track.width = double((corners[1] - corners[0]).length()) * solve.scale;
    return true;
}

} // namespace Spatial::Solver
