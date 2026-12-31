#include "spatial/tracking.h"

#include "spatial/linear.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <numeric>
#include <random>
#include <thread>

namespace Tracking {
namespace {

void spread(int count, int least, const std::function<void(int, int)>& work) {
    const int workers = std::clamp(std::min(int(std::thread::hardware_concurrency()) / 2, count / std::max(1, least)), 1, 12);
    std::vector<std::thread> threads;
    for (int t = 1; t < workers; ++t) threads.emplace_back(work, count * t / workers, count * (t + 1) / workers);
    work(0, count / workers);
    for (auto& t : threads) t.join();
}

bool inside(const std::vector<Point>& area, const Point& p) {
    bool in = false;
    for (size_t i = 0, j = area.size() - 1; i < area.size(); j = i++) {
        const Point &a = area[i], &b = area[j];
        if ((a.y > p.y) != (b.y > p.y) && p.x < (b.x - a.x) * (p.y - a.y) / (b.y - a.y) + a.x) in = !in;
    }
    return in;
}

} // namespace

float Grey::at(double x, double y) const {
    x = std::clamp(x, 0.0, double(width - 1));
    y = std::clamp(y, 0.0, double(height - 1));
    const int x0 = std::min(int(x), std::max(0, width - 2)), y0 = std::min(int(y), std::max(0, height - 2));
    const float u = float(x - x0), v = float(y - y0);
    const float* a = values.data() + size_t(y0) * width + x0;
    const float* b = height > 1 ? a + width : a;
    const int next = width > 1;
    return (a[0] * (1 - u) + a[next] * u) * (1 - v) + (b[0] * (1 - u) + b[next] * u) * v;
}

Pyramid Pyramid::of(Grey picture, int count) {
    Pyramid out;
    out.levels.push_back(std::move(picture));
    while (int(out.levels.size()) < count && out.levels.back().width >= 32 && out.levels.back().height >= 32) {
        const Grey& big = out.levels.back();
        Grey small;
        small.width = big.width / 2;
        small.height = big.height / 2;
        small.values.resize(size_t(small.width) * small.height);
        // 1 3 3 1 both ways
        for (int y = 0; y < small.height; ++y) {
            const float* row[4];
            for (int k = 0; k < 4; ++k) row[k] = big.values.data() + size_t(std::clamp(y * 2 - 1 + k, 0, big.height - 1)) * big.width;
            for (int x = 0; x < small.width; ++x) {
                const int c[4] = {std::max(0, x * 2 - 1), x * 2, x * 2 + 1, std::min(big.width - 1, x * 2 + 2)};
                const auto line = [&](const float* r) { return r[c[0]] + 3 * (r[c[1]] + r[c[2]]) + r[c[3]]; };
                small.values[size_t(y) * small.width + x] = (line(row[0]) + 3 * (line(row[1]) + line(row[2])) + line(row[3])) / 64.0f;
            }
        }
        out.levels.push_back(std::move(small));
    }
    return out;
}

std::vector<Point> corners(const Grey& g, int count, double spacing, const std::vector<Point>& area, const std::vector<Point>& taken) {
    int left = 6, top = 6, right = g.width - 7, bottom = g.height - 7;
    if (!area.empty()) {
        double x0 = 1e9, y0 = 1e9, x1 = -1e9, y1 = -1e9;
        for (const Point& p : area) {
            x0 = std::min(x0, p.x);
            y0 = std::min(y0, p.y);
            x1 = std::max(x1, p.x);
            y1 = std::max(y1, p.y);
        }
        left = std::max(left, int(x0));
        top = std::max(top, int(y0));
        right = std::min(right, int(x1) + 1);
        bottom = std::min(bottom, int(y1) + 1);
    }
    const int w = right - left + 1, h = bottom - top + 1;
    if (w < 3 || h < 3 || count < 1) return {};
    // smaller eigenvalue of the gradients around each pixel
    std::vector<float> score(size_t(w) * h);
    spread(h, 24, [&](int from, int to) {
        const int r = 3;
        std::vector<float> xx(size_t(w + 2 * r)), xy(xx.size()), yy(xx.size());
        for (int y = from; y < to; ++y) {
            std::fill(xx.begin(), xx.end(), 0.0f);
            std::fill(xy.begin(), xy.end(), 0.0f);
            std::fill(yy.begin(), yy.end(), 0.0f);
            for (int dy = -r; dy <= r; ++dy) {
                const int cy = std::clamp(top + y + dy, 1, g.height - 2);
                const float* row = g.values.data() + size_t(cy) * g.width;
                for (int x = 0; x < w + 2 * r; ++x) {
                    const int cx = std::clamp(left + x - r, 1, g.width - 2);
                    const float gx = (row[cx + 1] - row[cx - 1]) * 0.5f, gy = (row[cx + g.width] - row[cx - g.width]) * 0.5f;
                    xx[size_t(x)] += gx * gx;
                    xy[size_t(x)] += gx * gy;
                    yy[size_t(x)] += gy * gy;
                }
            }
            float a = 0, b = 0, c = 0;
            for (int x = 0; x < 2 * r; ++x) {
                a += xx[size_t(x)];
                b += xy[size_t(x)];
                c += yy[size_t(x)];
            }
            for (int x = 0; x < w; ++x) {
                a += xx[size_t(x + 2 * r)];
                b += xy[size_t(x + 2 * r)];
                c += yy[size_t(x + 2 * r)];
                score[size_t(y) * w + x] = (a + c - std::sqrt((a - c) * (a - c) + 4 * b * b)) * 0.5f;
                a -= xx[size_t(x)];
                b -= xy[size_t(x)];
                c -= yy[size_t(x)];
            }
        }
    });
    const float best = *std::max_element(score.begin(), score.end());
    const float least = std::max(best * 0.003f, 60.0f);
    std::vector<std::pair<float, int>> peaks;
    for (int y = 1; y < h - 1; ++y) for (int x = 1; x < w - 1; ++x) {
        const int i = y * w + x;
        const float s = score[size_t(i)];
        if (s < least || s < score[size_t(i - 1)] || s <= score[size_t(i + 1)] || s < score[size_t(i - w)] || s <= score[size_t(i + w)]) continue;
        if (!area.empty() && !inside(area, {double(left + x), double(top + y)})) continue;
        peaks.push_back({s, i});
    }
    std::sort(peaks.begin(), peaks.end(), [](const auto& a, const auto& b) { return a.first != b.first ? a.first > b.first : a.second < b.second; });
    const int cell = std::max(1, int(std::ceil(spacing))), columns = g.width / cell + 1, rows = g.height / cell + 1;
    std::vector<std::vector<Point>> cells(size_t(columns) * rows);
    const auto cellOf = [&](const Point& p) { return size_t(std::clamp(int(p.y) / cell, 0, rows - 1)) * columns + std::clamp(int(p.x) / cell, 0, columns - 1); };
    for (const Point& p : taken) cells[cellOf(p)].push_back(p);
    std::vector<Point> out;
    for (const auto& [s, i] : peaks) {
        const Point p{double(left + i % w), double(top + i / w)};
        const int cx = int(p.x) / cell, cy = int(p.y) / cell;
        bool room = true;
        for (int y = std::max(0, cy - 1); y <= std::min(rows - 1, cy + 1) && room; ++y) for (int x = std::max(0, cx - 1); x <= std::min(columns - 1, cx + 1) && room; ++x) {
            for (const Point& q : cells[size_t(y) * columns + x]) room = room && std::hypot(q.x - p.x, q.y - p.y) >= spacing;
        }
        if (!room) continue;
        cells[cellOf(p)].push_back(p);
        out.push_back(p);
        if (int(out.size()) >= count) break;
    }
    return out;
}

namespace {

// lucas kanade from coarse to fine, blind to changes in brightness
bool followOne(const Pyramid& from, const Pyramid& to, const Point& start, Point& at, int radius) {
    const int side = 2 * radius + 1, n = side * side;
    std::vector<float> patch(size_t(n) * 3);
    float *value = patch.data(), *gx = value + n, *gy = gx + n;
    const int top = int(std::min(from.levels.size(), to.levels.size())) - 1;
    double dx = (at.x - start.x) / (1 << top), dy = (at.y - start.y) / (1 << top);
    for (int level = top; level >= 0; --level) {
        const Grey &a = from.levels[size_t(level)], &b = to.levels[size_t(level)];
        const double shrink = 1.0 / (1 << level);
        // the middle of a pixel moves when the picture is halved
        const double px = (start.x + 0.5) * shrink - 0.5, py = (start.y + 0.5) * shrink - 0.5;
        double xx = 0, xy = 0, yy = 0, mean = 0, mx = 0, my = 0, power = 0;
        for (int j = -radius, i = 0; j <= radius; ++j) for (int k = -radius; k <= radius; ++k, ++i) {
            value[i] = a.at(px + k, py + j);
            gx[i] = (a.at(px + k + 1, py + j) - a.at(px + k - 1, py + j)) * 0.5f;
            gy[i] = (a.at(px + k, py + j + 1) - a.at(px + k, py + j - 1)) * 0.5f;
            mean += value[i];
            mx += gx[i];
            my += gy[i];
        }
        mean /= n;
        mx /= n;
        my /= n;
        for (int i = 0; i < n; ++i) {
            value[i] -= float(mean);
            power += value[i] * value[i];
            gx[i] -= float(mx);
            gy[i] -= float(my);
            xx += gx[i] * gx[i];
            xy += gx[i] * gy[i];
            yy += gy[i] * gy[i];
        }
        double ax = 0, ay = 0;
        for (int i = 0; i < n; ++i) {
            ax += value[i] * gx[i];
            ay += value[i] * gy[i];
        }
        const double det = xx * yy - xy * xy;
        if (det > 1e-3 * n) {
            for (int round = 0; round < 14; ++round) {
                double sum = 0, square = 0, ex = 0, ey = 0;
                // the gradients have no mean, so brightness drops out by itself. contrast doesnt
                for (int j = -radius, i = 0; j <= radius; ++j) for (int k = -radius; k <= radius; ++k, ++i) {
                    const double v = b.at(px + dx + k, py + dy + j);
                    sum += v;
                    square += v * v;
                    ex += v * gx[i];
                    ey += v * gy[i];
                }
                const double gain = std::clamp(std::sqrt(power / std::max(1e-6, square - sum * sum / n)), 0.4, 2.5);
                ex = ex * gain - ax;
                ey = ey * gain - ay;
                const double sx = (yy * ex - xy * ey) / det, sy = (xx * ey - xy * ex) / det;
                dx -= sx;
                dy -= sy;
                if (sx * sx + sy * sy < 1e-4) break;
            }
        } else if (level == 0) {
            return false;
        }
        if (level) {
            dx *= 2;
            dy *= 2;
        }
    }
    at = {start.x + dx, start.y + dy};
    return std::isfinite(at.x) && std::isfinite(at.y) && at.x > 1 && at.y > 1 && at.x < to.base().width - 2 && at.y < to.base().height - 2;
}

} // namespace

std::vector<Followed> follow(const Pyramid& from, const Pyramid& to, const std::vector<Point>& points, int radius) {
    std::vector<Followed> out(points.size());
    if (from.empty() || to.empty()) return out;
    spread(int(points.size()), 24, [&](int a, int b) {
        for (int i = a; i < b; ++i) {
            Followed& f = out[size_t(i)];
            f.at = points[size_t(i)];
            if (!followOne(from, to, points[size_t(i)], f.at, radius)) continue;
            Point back = points[size_t(i)];
            f.ok = followOne(to, from, f.at, back, radius) && std::hypot(back.x - points[size_t(i)].x, back.y - points[size_t(i)].y) < 0.7;
        }
    });
    return out;
}

Point carry(const Matrix& m, const Point& p) {
    const double w = m[6] * p.x + m[7] * p.y + m[8];
    const double k = std::abs(w) < 1e-12 ? 1e12 : 1.0 / w;
    return {(m[0] * p.x + m[1] * p.y + m[2]) * k, (m[3] * p.x + m[4] * p.y + m[5]) * k};
}

Matrix multiply(const Matrix& a, const Matrix& b) {
    Matrix out;
    Linear::multiply3(a.data(), b.data(), out.data());
    return out;
}

std::optional<Matrix> inverse(const Matrix& m) {
    const double d = Linear::det3(m.data());
    if (!std::isfinite(d) || std::abs(d) < 1e-15) return std::nullopt;
    Matrix out{m[4] * m[8] - m[5] * m[7], m[2] * m[7] - m[1] * m[8], m[1] * m[5] - m[2] * m[4], m[5] * m[6] - m[3] * m[8], m[0] * m[8] - m[2] * m[6],
               m[2] * m[3] - m[0] * m[5], m[3] * m[7] - m[4] * m[6], m[1] * m[6] - m[0] * m[7], m[0] * m[4] - m[1] * m[3]};
    for (double& v : out) v /= d;
    return out;
}

namespace {

std::optional<Matrix> squareTo(const std::array<Point, 4>& q) {
    PlanePose::Corners c;
    for (size_t i = 0; i < 4; ++i) c[i] = {q[i].x, q[i].y};
    return PlanePose::homography(c);
}

} // namespace

std::optional<Matrix> fitHomography(const std::vector<Point>& from, const std::vector<Point>& to, double tolerance, std::vector<int>* inliers) {
    const int n = int(std::min(from.size(), to.size()));
    if (n < 4) return std::nullopt;
    std::mt19937 rng(7);
    const auto fits = [&](const Matrix& m, int i) {
        const Point p = carry(m, from[size_t(i)]);
        return std::hypot(p.x - to[size_t(i)].x, p.y - to[size_t(i)].y) < tolerance;
    };
    Matrix best{};
    int most = 0, rounds = 600;
    for (int round = 0; round < rounds; ++round) {
        int pick[4];
        for (int k = 0; k < 4; ++k) {
            bool fresh = false;
            while (!fresh) {
                pick[k] = int(rng() % unsigned(n));
                fresh = std::find(pick, pick + k, pick[k]) == pick + k;
            }
        }
        std::array<Point, 4> a, b;
        for (size_t k = 0; k < 4; ++k) {
            a[k] = from[size_t(pick[k])];
            b[k] = to[size_t(pick[k])];
        }
        const auto ha = squareTo(a), hb = squareTo(b);
        const auto back = ha ? inverse(*ha) : std::nullopt;
        if (!back || !hb) continue;
        const Matrix m = multiply(*hb, *back);
        int count = 0;
        for (int i = 0; i < n; ++i) count += fits(m, i);
        if (count <= most) continue;
        most = count;
        best = m;
        const double good = std::pow(double(count) / n, 4);
        if (good > 0.999) break;
        rounds = std::min(rounds, 20 + int(std::log(1e-4) / std::log(1.0 - good + 1e-12)));
    }
    if (most < 4) return std::nullopt;
    // least squares on everything that agrees, in coordinates around one
    double scale = 1e-6;
    for (int i = 0; i < n; ++i) scale = std::max({scale, std::abs(from[size_t(i)].x), std::abs(from[size_t(i)].y), std::abs(to[size_t(i)].x), std::abs(to[size_t(i)].y)});
    std::vector<int> used;
    for (int pass = 0; pass < 2; ++pass) {
        used.clear();
        for (int i = 0; i < n; ++i) if (fits(best, i)) used.push_back(i);
        if (used.size() < 4 || std::abs(best[8]) < 1e-12) break;
        std::vector<int> some = used;
        while (some.size() > 160) {
            std::vector<int> half;
            for (size_t i = 0; i < some.size(); i += 2) half.push_back(some[i]);
            some = half;
        }
        double x[8];
        const double unit[9] = {1, 1, 1 / scale, 1, 1, 1 / scale, scale, scale, 1};
        for (int k = 0; k < 8; ++k) x[k] = best[size_t(k)] / best[8] * unit[k];
        const auto matrixOf = [&](const double* v) {
            Matrix m;
            for (int k = 0; k < 8; ++k) m[size_t(k)] = v[k] / unit[k];
            m[8] = 1;
            return m;
        };
        Linear::minimize(8, int(some.size()) * 2, x, [&](const double* v, double* r) {
            const Matrix m = matrixOf(v);
            for (size_t i = 0; i < some.size(); ++i) {
                const Point p = carry(m, from[size_t(some[i])]);
                r[i * 2] = p.x - to[size_t(some[i])].x;
                r[i * 2 + 1] = p.y - to[size_t(some[i])].y;
            }
        }, 10);
        best = matrixOf(x);
    }
    if (inliers) *inliers = used;
    return best;
}

namespace {

constexpr int kPatch = 50;

Matrix fitAffine(const std::vector<Point>& from, const std::vector<Point>& to, const std::vector<int>& some) {
    Point a, b;
    for (int i : some) {
        a.x += from[size_t(i)].x / some.size();
        a.y += from[size_t(i)].y / some.size();
        b.x += to[size_t(i)].x / some.size();
        b.y += to[size_t(i)].y / some.size();
    }
    double xx = 0, xy = 0, yy = 0, ux = 0, uy = 0, vx = 0, vy = 0;
    for (int i : some) {
        const double x = from[size_t(i)].x - a.x, y = from[size_t(i)].y - a.y, u = to[size_t(i)].x - b.x, v = to[size_t(i)].y - b.y;
        xx += x * x;
        xy += x * y;
        yy += y * y;
        ux += u * x;
        uy += u * y;
        vx += v * x;
        vy += v * y;
    }
    const double d = xx * yy - xy * xy;
    Matrix m{1, 0, b.x - a.x, 0, 1, b.y - a.y, 0, 0, 1};
    if (std::abs(d) < 1e-9) return m;
    m[0] = (ux * yy - uy * xy) / d;
    m[1] = (uy * xx - ux * xy) / d;
    m[3] = (vx * yy - vy * xy) / d;
    m[4] = (vy * xx - vx * xy) / d;
    m[2] = b.x - m[0] * a.x - m[1] * a.y;
    m[5] = b.y - m[3] * a.x - m[4] * a.y;
    return m;
}

// hardly any perspective changes from one frame to the next. making it up from noise bends the shape
Matrix steady(const Matrix& bent, const std::vector<Point>& from, const std::vector<Point>& to, const std::vector<int>& agree) {
    const Matrix even = fitAffine(from, to, agree);
    double missBent = 0, missEven = 0;
    for (int i : agree) {
        const Point &t = to[size_t(i)], a = carry(bent, from[size_t(i)]), b = carry(even, from[size_t(i)]);
        missBent += (a.x - t.x) * (a.x - t.x) + (a.y - t.y) * (a.y - t.y);
        missEven += (b.x - t.x) * (b.x - t.x) + (b.y - t.y) * (b.y - t.y);
    }
    return missEven < missBent * 1.3 ? even : bent;
}

} // namespace

SurfaceTracker::Look SurfaceTracker::sample(const Pyramid& picture, const std::array<Point, 4>& quad) {
    Look out;
    const auto h = squareTo(quad);
    if (!h || picture.empty()) return out;
    // from the size that has a pixel or two per sample. coarser ones mix the edges with what is next to them
    double side = 0;
    for (size_t i = 0; i < 4; ++i) side = std::max(side, std::hypot(quad[i].x - quad[(i + 1) % 4].x, quad[i].y - quad[(i + 1) % 4].y));
    const int level = std::clamp(int(std::floor(std::log2(std::max(1.0, side / kPatch / 1.8)))), 0, int(picture.levels.size()) - 1);
    const Grey& g = picture.levels[size_t(level)];
    const double shrink = 1.0 / (1 << level);
    out.patch.resize(size_t(kPatch) * kPatch);
    out.seen.resize(out.patch.size());
    for (int y = 0; y < kPatch; ++y) for (int x = 0; x < kPatch; ++x) {
        const Point p = carry(*h, {(x + 0.5) / kPatch, (y + 0.5) / kPatch});
        const size_t i = size_t(y) * kPatch + x;
        out.seen[i] = p.x >= 0 && p.y >= 0 && p.x <= picture.base().width - 1 && p.y <= picture.base().height - 1;
        out.patch[i] = out.seen[i] ? g.at((p.x + 0.5) * shrink - 0.5, (p.y + 0.5) * shrink - 0.5) : 0.0f;
    }
    return out;
}

namespace {

// level and contrast of one patch laid over the other. whatever passes in front gets
// left out, it would shift both
struct Match {
    std::vector<float> weight;
    double meanA = 0, meanB = 0, spreadA = 1, spreadB = 1;
    double score = 0;
};

Match matchOf(const std::vector<float>& a, const std::vector<uint8_t>& seenA, const std::vector<float>& b, const std::vector<uint8_t>& seenB) {
    Match m;
    m.weight.assign(a.size(), 0.0f);
    if (a.empty() || a.size() != b.size()) return m;
    double all = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        if (seenA[i] && seenB[i]) m.weight[i] = 1.0f;
        all += m.weight[i];
    }
    if (all < double(a.size()) * 0.15) return m;
    double covariance = 0;
    for (int round = 0; round < 6; ++round) {
        double n = 0, sa = 0, sb = 0, aa = 0, bb = 0, ab = 0;
        for (size_t i = 0; i < a.size(); ++i) {
            const double w = m.weight[i], p = a[i], q = b[i];
            n += w;
            sa += w * p;
            sb += w * q;
            aa += w * p * p;
            bb += w * q * q;
            ab += w * p * q;
        }
        if (n < 1) return m;
        m.meanA = sa / n;
        m.meanB = sb / n;
        const double va = aa / n - m.meanA * m.meanA, vb = bb / n - m.meanB * m.meanB;
        if (va < 0.5 || vb < 0.5) return m;
        m.spreadA = std::sqrt(va);
        m.spreadB = std::sqrt(vb);
        covariance = ab / n - m.meanA * m.meanB;
        // how much of it still agrees counts too, or a single matching corner would do
        m.score = covariance / (m.spreadA * m.spreadB) * std::min(1.0, 1.6 * n / all);
        if (round == 5) break;
        // by blocks, single pixels are too noisy to judge
        constexpr int block = 5;
        for (int y = 0; y < kPatch; y += block) for (int x = 0; x < kPatch; x += block) {
            double miss = 0;
            int count = 0;
            for (int j = y; j < y + block; ++j) for (int k = x; k < x + block; ++k) {
                const size_t i = size_t(j) * kPatch + k;
                if (!seenA[i] || !seenB[i]) continue;
                miss += std::abs((a[i] - m.meanA) / m.spreadA - (b[i] - m.meanB) / m.spreadB);
                ++count;
            }
            const double off = count ? miss / count / 0.45 : 0;
            const float w = float(1.0 / (1.0 + off * off * off * off));
            for (int j = y; j < y + block; ++j) for (int k = x; k < x + block; ++k) {
                const size_t i = size_t(j) * kPatch + k;
                m.weight[i] = seenA[i] && seenB[i] ? w : 0.0f;
            }
        }
    }
    return m;
}

} // namespace

double SurfaceTracker::compare(const Look& a, const Look& b) { return matchOf(a.patch, a.seen, b.patch, b.seen).score; }

std::array<Point, 4> SurfaceTracker::settle(const Pyramid& picture, const Look& look, const std::array<Point, 4>& start, double& score) const {
    score = compare(look, sample(picture, start));
    if (look.patch.empty()) return start;
    // so big a unit that the solver's tiny steps are still a twentieth of a pixel
    constexpr double unit = 5e4;
    const int m = kPatch * kPatch;
    std::array<Point, 4> moved = start;
    for (int pass = 0; pass < 2; ++pass) {
        const Look now = sample(picture, moved);
        const Match match = matchOf(look.patch, look.seen, now.patch, now.seen);
        if (match.score <= 0) break;
        const std::array<Point, 4> from = moved;
        const auto quadOf = [&](const double* v) {
            std::array<Point, 4> q;
            for (size_t i = 0; i < 4; ++i) q[i] = {from[i].x + v[i * 2] * unit, from[i].y + v[i * 2 + 1] * unit};
            return q;
        };
        double x[8] = {};
        Linear::minimize(8, m, x, [&](const double* v, double* r) {
            const Look here = sample(picture, quadOf(v));
            if (here.patch.empty()) {
                std::fill(r, r + m, 1e3);
                return;
            }
            for (int i = 0; i < m; ++i) {
                const size_t k = size_t(i);
                r[i] = here.seen[k] ? match.weight[k] * ((here.patch[k] - match.meanB) / match.spreadB - (look.patch[k] - match.meanA) / match.spreadA) : 0.0;
            }
        }, 5);
        moved = quadOf(x);
    }
    const double after = compare(look, sample(picture, moved));
    double far = 0;
    for (size_t i = 0; i < 4; ++i) far = std::max(far, std::hypot(moved[i].x - start[i].x, moved[i].y - start[i].y));
    if (after < score || far > picture.base().width * 0.02) return start;
    score = after;
    return moved;
}

void SurfaceTracker::begin(const Pyramid& picture, const PlanePose::Corners& c) {
    before = picture;
    for (size_t i = 0; i < 4; ++i) quad[i] = {c[i].x() * picture.base().width - 0.5, c[i].y() * picture.base().height - 0.5};
    first = recent = sample(picture, quad);
    unsure = 0;
}

SurfaceTracker::Result SurfaceTracker::next(const Pyramid& picture) {
    Result out;
    const int w = picture.base().width, h = picture.base().height;
    const auto answer = [&](const std::array<Point, 4>& q) {
        for (size_t i = 0; i < 4; ++i) out.corners[i] = {(q[i].x + 0.5) / w, (q[i].y + 0.5) / h};
    };
    answer(quad);
    out.lost = true;
    if (before.empty()) return out;
    const std::vector<Point> area(quad.begin(), quad.end());
    double size = 0;
    for (size_t i = 0, j = 3; i < 4; j = i++) size += quad[j].x * quad[i].y - quad[i].x * quad[j].y;
    size = std::abs(size) / 2;
    if (size < 80) return out;
    const auto points = corners(before.base(), 220, std::clamp(std::sqrt(size / 220), 3.0, 14.0), area);
    std::array<Point, 4> moved = quad;
    bool followed = false;
    double support = 0;
    if (points.size() >= 6) {
        const auto found = follow(before, picture, points);
        std::vector<Point> from, to;
        for (size_t i = 0; i < points.size(); ++i) {
            if (!found[i].ok) continue;
            from.push_back(points[i]);
            to.push_back(found[i].at);
        }
        std::vector<int> agree;
        auto m = fitHomography(from, to, std::max(0.5, w / 2000.0), &agree);
        if (m && agree.size() >= std::max<size_t>(6, from.size() / 4)) {
            m = steady(*m, from, to, agree);
            for (size_t i = 0; i < 4; ++i) moved[i] = carry(*m, quad[i]);
            followed = true;
            // agreeing all over the surface counts, not along some branch in front of it
            const auto h = squareTo(quad);
            const auto back = h ? inverse(*h) : std::nullopt;
            const auto cell = [&](const Point& p) {
                const Point at = back ? carry(*back, p) : Point{};
                return size_t(std::clamp(int(at.y * 4), 0, 3) * 4 + std::clamp(int(at.x * 4), 0, 3));
            };
            std::array<int, 16> any{}, good{};
            for (const Point& p : points) ++any[cell(p)];
            for (int i : agree) ++good[cell(from[size_t(i)])];
            for (size_t i = 0; i < 16; ++i) support += good[i] > 0 && good[i] * 2 >= any[i] ? 1.0 / 16 : 0.0;
        }
    }
    double score = 0;
    auto settled = settle(picture, first, moved, score);
    if (score < 0.75) {
        // it changed since the start, the last good look is a better guide
        double again = 0;
        const auto other = settle(picture, recent, moved, again);
        if (again > score) {
            settled = other;
            score = again;
        }
    }
    // faint texture never looks much like itself. points can carry it for a while, not for
    // long, their errors add up
    if (score < 0.6 && support > 0.4 && unsure < 20) {
        ++unsure;
        settled = moved;
        score = std::max(score, 0.4 + support * 0.2);
    } else if (score >= 0.6) {
        unsure = 0;
    }
    // still a proper four sided shape
    double sign = 0;
    bool convex = true;
    for (size_t i = 0; i < 4; ++i) {
        const Point &a = settled[i], &b = settled[(i + 1) % 4], &c = settled[(i + 2) % 4];
        const double turn = (b.x - a.x) * (c.y - b.y) - (b.y - a.y) * (c.x - b.x);
        if (sign == 0) sign = turn;
        convex = convex && turn * sign > 0 && std::isfinite(turn);
    }
    if (!convex || (!followed && score < 0.6) || score < 0.35) {
        out.confidence = std::max(0.0, score);
        return out;
    }
    quad = settled;
    before = picture;
    // only while it is known to be right, or something passing by becomes part of it
    if (compare(first, sample(picture, quad)) > 0.8) recent = sample(picture, quad);
    answer(quad);
    out.confidence = std::clamp(score, 0.0, 1.0);
    out.lost = false;
    return out;
}

} // namespace Tracking
