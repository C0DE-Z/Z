#include "spatial/reconstruct.h"

#include "spatial/linear.h"
#include "spatial/planepose.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <random>
#include <thread>
#include <unordered_map>

namespace Spatial::Reconstruct {
namespace {

constexpr double kDegrees = 57.29577951308232;

void spread(int count, const std::function<void(int)>& work) {
    std::atomic<int> next{0};
    std::vector<std::thread> threads;
    const auto run = [&] {
        for (int i; (i = next++) < count;) work(i);
    };
    for (int t = 1; t < std::clamp(int(std::thread::hardware_concurrency()) / 2, 1, 12); ++t) threads.emplace_back(run);
    run();
    for (auto& t : threads) t.join();
}

uint32_t packed(QRgb c) { return uint32_t(qRed(c)) | uint32_t(qGreen(c)) << 8 | uint32_t(qBlue(c)) << 16 | 0xff000000u; }

struct Lens {
    double fx, fy; // of a picture from -0.5 to 0.5 each way
    explicit Lens(const View& v) : fx(0.5 / std::tan(v.fov / 2 / kDegrees) / v.aspect), fy(0.5 / std::tan(v.fov / 2 / kDegrees)) {}
    QVector3D point(double u, double v, double distance) const { return {float((u - 0.5) / fx * distance), float((0.5 - v) / fy * distance), float(-distance)}; }
};

// distances of a whole view on a grid of its own
struct Range {
    int w = 0, h = 0;
    std::vector<float> z; // 0 where nothing can be trusted
    float at(int x, int y) const { return z[size_t(y) * w + x]; }
};

Range rangeOf(const View& view, int width, double cleaning, double reach) {
    Range out;
    const DepthMap& d = *view.depth;
    out.w = std::clamp(width, 16, 2048);
    out.h = std::max(9, int(std::lround(double(out.w) * d.height / d.width)));
    out.z.resize(size_t(out.w) * out.h);
    for (int y = 0; y < out.h; ++y) for (int x = 0; x < out.w; ++x) {
        const double z = view.range.distance(d.sample((x + 0.5) / out.w, (y + 0.5) / out.h));
        out.z[size_t(y) * out.w + x] = z > 1e-3 && z < reach ? float(z) : 0.0f;
    }
    if (cleaning <= 0) return out;
    // pixels half way between near and far belong to neither
    const float limit = float(0.12 - 0.1 * std::clamp(cleaning, 0.0, 1.0));
    std::vector<float> clean = out.z;
    const int r = std::max(1, out.w / 400);
    for (int y = 0; y < out.h; ++y) for (int x = 0; x < out.w; ++x) {
        const float z = out.at(x, y);
        if (z <= 0) continue;
        const int x0 = std::max(0, x - r), x1 = std::min(out.w - 1, x + r), y0 = std::max(0, y - r), y1 = std::min(out.h - 1, y + r);
        // a steep but even slope is fine, a jump isnt
        const float l = out.at(x0, y), g = out.at(x1, y), t = out.at(x, y0), b = out.at(x, y1);
        const float across = std::abs((l > 0 ? l : z) + (g > 0 ? g : z) - 2 * z), down = std::abs((t > 0 ? t : z) + (b > 0 ? b : z) - 2 * z);
        const float jump = std::max(std::abs((l > 0 ? l : z) - (g > 0 ? g : z)), std::abs((t > 0 ? t : z) - (b > 0 ? b : z)));
        if (std::max(across, down) > z * limit * 0.5f || jump > z * limit * 2.5f) clean[size_t(y) * out.w + x] = 0;
    }
    out.z = std::move(clean);
    return out;
}

QRgb colorAt(const QImage& picture, double u, double v) {
    if (picture.isNull()) return 0xffc8c8c8;
    return picture.pixel(std::clamp(int(u * picture.width()), 0, picture.width() - 1), std::clamp(int(v * picture.height()), 0, picture.height() - 1));
}

struct Cell {
    int x, y, z;
    bool operator==(const Cell&) const = default;
};
struct CellHash {
    size_t operator()(const Cell& c) const { return size_t(c.x) * 73856093u ^ size_t(c.y) * 19349663u ^ size_t(c.z) * 83492791u; }
};

double spanOf(const std::vector<View>& views, const Settings& settings) {
    // how large a typical view is where it matters
    std::vector<float> all;
    for (const View& v : views) {
        const Range r = rangeOf(v, 48, 0, settings.reach);
        for (float z : r.z) if (z > 0) all.push_back(z);
    }
    if (all.empty()) return 0;
    std::nth_element(all.begin(), all.begin() + ptrdiff_t(all.size() / 2), all.end());
    return all[all.size() / 2] * 2 * std::tan(views.front().fov / 2 / kDegrees) * std::max(1.0, views.front().aspect);
}

void smooth(Mesh& mesh, double amount) {
    const int rounds = int(std::lround(std::clamp(amount, 0.0, 1.0) * 12));
    if (rounds < 1) return;
    std::vector<QVector3D> sum(mesh.vertices.size());
    std::vector<float> count(mesh.vertices.size());
    for (int round = 0; round < rounds * 2; ++round) {
        std::fill(sum.begin(), sum.end(), QVector3D());
        std::fill(count.begin(), count.end(), 0.0f);
        for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) for (int k = 0; k < 3; ++k) {
            const uint32_t a = mesh.indices[i + size_t(k)], b = mesh.indices[i + size_t((k + 1) % 3)];
            sum[a] += mesh.vertices[b].position;
            sum[b] += mesh.vertices[a].position;
            count[a] += 1;
            count[b] += 1;
        }
        // in and out again, so it doesnt shrink
        const float step = round % 2 ? -0.53f : 0.5f;
        for (size_t i = 0; i < mesh.vertices.size(); ++i) if (count[i] > 0) mesh.vertices[i].position += (sum[i] / count[i] - mesh.vertices[i].position) * step;
    }
}

} // namespace

Mesh cloud(const std::vector<View>& views, const Settings& settings, const Progress& progress) {
    Mesh out;
    const double span = views.empty() ? 0 : spanOf(views, settings);
    if (span <= 0) return out;
    const int detail = std::clamp(settings.detail, 0, 3);
    const double voxel = span / std::array{140.0, 260.0, 480.0, 860.0}[size_t(detail)];
    const int across = std::array{160, 288, 512, 896}[size_t(detail)];
    struct Heap {
        QVector3D position;
        float r = 0, g = 0, b = 0, weight = 0;
        int views = 0, last = -1;
    };
    std::unordered_map<Cell, Heap, CellHash> cells;
    for (size_t i = 0; i < views.size(); ++i) {
        if (progress && !progress(double(i) / double(views.size()))) return {};
        const View& view = views[i];
        const Lens lens(view);
        const Range range = rangeOf(view, across, settings.cleaning, settings.reach);
        for (int y = 0; y < range.h; ++y) for (int x = 0; x < range.w; ++x) {
            const float z = range.at(x, y);
            if (z <= 0) continue;
            const double u = (x + 0.5) / range.w, v = (y + 0.5) / range.h;
            const QVector3D p = view.pose.map(lens.point(u, v, z));
            Heap& h = cells[{int(std::floor(p.x() / voxel)), int(std::floor(p.y() / voxel)), int(std::floor(p.z() / voxel))}];
            // up close is worth more
            const float w = 1.0f / (0.05f + z);
            const QRgb c = colorAt(view.picture, u, v);
            h.position += p * w;
            h.r += float(qRed(c)) * w;
            h.g += float(qGreen(c)) * w;
            h.b += float(qBlue(c)) * w;
            h.weight += w;
            if (h.last != int(i)) {
                h.last = int(i);
                ++h.views;
            }
        }
    }
    // a point only one of many views saw, with nobody next to it, is a mistake
    const int needed = views.size() < 4 ? 1 : 1 + int(std::lround(settings.cleaning * std::min<double>(4, double(views.size()) / 4)));
    const int company = int(std::lround(settings.cleaning * 5));
    for (const auto& [cell, h] : cells) {
        if (h.views < needed) continue;
        int near = 0;
        for (int dz = -1; dz <= 1 && near < company; ++dz) for (int dy = -1; dy <= 1 && near < company; ++dy) for (int dx = -1; dx <= 1 && near < company; ++dx) {
            near += (dx || dy || dz) && cells.count({cell.x + dx, cell.y + dy, cell.z + dz});
        }
        if (near < company) continue;
        Vertex v;
        v.position = h.position / h.weight;
        v.color = packed(qRgb(int(std::lround(h.r / h.weight)), int(std::lround(h.g / h.weight)), int(std::lround(h.b / h.weight))));
        out.vertices.push_back(v);
    }
    out.finish();
    if (progress) progress(1);
    return out;
}

namespace {

Mesh relief(const View& view, const Settings& settings) {
    Mesh out;
    const int across = std::array{120, 220, 400, 720}[size_t(std::clamp(settings.detail, 0, 3))];
    const Range range = rangeOf(view, across, settings.cleaning * 0.5, settings.reach);
    const Lens lens(view);
    std::vector<int> index(range.z.size(), -1);
    for (int y = 0; y < range.h; ++y) for (int x = 0; x < range.w; ++x) {
        const float z = range.at(x, y);
        if (z <= 0) continue;
        const double u = (x + 0.5) / range.w, v = (y + 0.5) / range.h;
        Vertex p;
        p.position = view.pose.map(lens.point(u, v, z));
        p.uv = {float(u), float(1 - v)};
        p.color = packed(colorAt(view.picture, u, v));
        index[size_t(y) * range.w + x] = int(out.vertices.size());
        out.vertices.push_back(p);
    }
    const float limit = float(0.16 - 0.12 * std::clamp(settings.cleaning, 0.0, 1.0));
    for (int y = 0; y + 1 < range.h; ++y) for (int x = 0; x + 1 < range.w; ++x) {
        const int corner[4] = {y * range.w + x, y * range.w + x + 1, (y + 1) * range.w + x + 1, (y + 1) * range.w + x};
        const auto face = [&](int a, int b, int c) {
            const float za = range.z[size_t(corner[a])], zb = range.z[size_t(corner[b])], zc = range.z[size_t(corner[c])];
            if (za <= 0 || zb <= 0 || zc <= 0) return;
            const float low = std::min({za, zb, zc}), high = std::max({za, zb, zc});
            // no curtains between near and far things
            if (high - low > low * limit) return;
            for (int k : {a, c, b}) out.indices.push_back(uint32_t(index[size_t(corner[k])]));
        };
        face(0, 1, 2);
        face(0, 2, 3);
    }
    return out;
}

} // namespace

Mesh surface(const std::vector<View>& views, const Settings& settings, const Progress& progress) {
    Mesh out;
    if (views.empty()) return out;
    if (views.size() == 1) {
        out = relief(views.front(), settings);
        smooth(out, settings.smoothing);
    } else {
        // signed distances in a box of voxels, averaged over all views
        const int most = std::array{72, 112, 168, 240}[size_t(std::clamp(settings.detail, 0, 3))];
        std::vector<Range> ranges;
        std::vector<QVector3D> sample;
        for (const View& v : views) {
            ranges.push_back(rangeOf(v, 512, settings.cleaning, settings.reach));
            const Lens lens(v);
            const Range& r = ranges.back();
            for (int y = 0; y < r.h; y += 6) for (int x = 0; x < r.w; x += 6) if (r.at(x, y) > 0) sample.push_back(v.pose.map(lens.point((x + 0.5) / r.w, (y + 0.5) / r.h, r.at(x, y))));
        }
        if (sample.size() < 100) return out;
        QVector3D low, high;
        for (int k = 0; k < 3; ++k) {
            std::vector<float> line;
            for (const QVector3D& p : sample) line.push_back(p[k]);
            std::sort(line.begin(), line.end());
            low[k] = line[line.size() / 100];
            high[k] = line[line.size() - 1 - line.size() / 100];
        }
        const QVector3D size = high - low;
        const float voxel = std::max({size.x(), size.y(), size.z()}) / float(most - 6);
        low -= QVector3D(voxel, voxel, voxel) * 3;
        int n[3];
        for (int k = 0; k < 3; ++k) n[k] = std::clamp(int(std::ceil(size[k] / voxel)) + 6, 4, most);
        const size_t count = size_t(n[0]) * size_t(n[1]) * size_t(n[2]);
        std::vector<float> field(count, 1.0f), weight(count, 0.0f);
        std::vector<std::array<float, 3>> color(count, {0, 0, 0});
        const float band = voxel * 4;
        for (size_t i = 0; i < views.size(); ++i) {
            if (progress && !progress(0.85 * double(i) / double(views.size()))) return {};
            const View& view = views[i];
            const Range& range = ranges[i];
            const Lens lens(view);
            const QMatrix4x4 back = view.pose.inverted();
            spread(n[2], [&](int z) {
                for (int y = 0; y < n[1]; ++y) for (int x = 0; x < n[0]; ++x) {
                    const QVector3D p = back.map(low + QVector3D(float(x), float(y), float(z)) * voxel);
                    const float ahead = -p.z();
                    if (ahead < 0.05f) continue;
                    const double u = p.x() / ahead * lens.fx + 0.5, v = 0.5 - p.y() / ahead * lens.fy;
                    if (u < 0 || v < 0 || u >= 1 || v >= 1) continue;
                    const float seen = range.at(int(u * range.w), int(v * range.h));
                    if (seen <= 0) continue;
                    const float d = seen - ahead;
                    if (d < -band) continue; // hidden from here
                    const size_t c = (size_t(z) * n[1] + y) * n[0] + x;
                    const float w = 1.0f / (0.2f + seen), value = std::min(1.0f, d / band);
                    field[c] = (field[c] * weight[c] + value * w) / (weight[c] + w);
                    if (d < band) {
                        const QRgb q = colorAt(view.picture, u, v);
                        for (int k = 0; k < 3; ++k) {
                            const float shade = float(k == 0 ? qRed(q) : k == 1 ? qGreen(q) : qBlue(q));
                            color[c][size_t(k)] = (color[c][size_t(k)] * weight[c] + shade * w) / (weight[c] + w);
                        }
                    }
                    weight[c] += w;
                }
            });
        }
        // surface nets: one vertex in every cell the surface goes through
        const auto at = [&](int x, int y, int z) { return (size_t(z) * n[1] + y) * n[0] + x; };
        std::vector<int> vertex(count, -1);
        for (int z = 0; z + 1 < n[2]; ++z) for (int y = 0; y + 1 < n[1]; ++y) for (int x = 0; x + 1 < n[0]; ++x) {
            float v[8];
            int inside = 0;
            bool known = true;
            for (int c = 0; c < 8; ++c) {
                const size_t k = at(x + (c & 1), y + (c >> 1 & 1), z + (c >> 2));
                v[c] = field[k];
                known = known && weight[k] > 0;
                inside += v[c] < 0;
            }
            if (!known || inside == 0 || inside == 8) continue;
            QVector3D sum;
            int crossings = 0;
            for (int a = 0; a < 8; ++a) for (int bit = 0; bit < 3; ++bit) {
                const int b = a | 1 << bit;
                if (a == b || (v[a] < 0) == (v[b] < 0)) continue;
                const float t = v[a] / (v[a] - v[b]);
                QVector3D p(float(a & 1), float(a >> 1 & 1), float(a >> 2));
                p[bit] += t;
                sum += p;
                ++crossings;
            }
            Vertex made;
            made.position = low + (QVector3D(float(x), float(y), float(z)) + sum / float(crossings)) * voxel;
            const auto& shade = color[at(x, y, z)];
            made.color = packed(qRgb(std::clamp(int(std::lround(shade[0])), 0, 255), std::clamp(int(std::lround(shade[1])), 0, 255), std::clamp(int(std::lround(shade[2])), 0, 255)));
            vertex[at(x, y, z)] = int(out.vertices.size());
            out.vertices.push_back(made);
        }
        for (int z = 1; z + 1 < n[2]; ++z) for (int y = 1; y + 1 < n[1]; ++y) for (int x = 1; x + 1 < n[0]; ++x) {
            const bool here = field[at(x, y, z)] < 0;
            for (int axis = 0; axis < 3; ++axis) {
                const size_t next = at(x + (axis == 0), y + (axis == 1), z + (axis == 2));
                if ((field[next] < 0) == here || weight[next] <= 0 || weight[at(x, y, z)] <= 0) continue;
                const int u = (axis + 1) % 3, w = (axis + 2) % 3;
                int quad[4];
                bool whole = true;
                for (int k = 0; k < 4; ++k) {
                    int cell[3] = {x, y, z};
                    cell[u] -= k == 1 || k == 2;
                    cell[w] -= k >= 2;
                    quad[k] = vertex[at(cell[0], cell[1], cell[2])];
                    whole = whole && quad[k] >= 0;
                }
                if (!whole) continue;
                if (!here) std::swap(quad[1], quad[3]);
                for (int k : {0, 1, 2, 0, 2, 3}) out.indices.push_back(uint32_t(quad[k]));
            }
        }
        smooth(out, settings.smoothing);
    }
    if (progress && !progress(0.95)) return {};
    // loose bits
    if (settings.cleaning > 0 && !out.indices.empty()) {
        std::vector<uint32_t> root(out.vertices.size());
        for (size_t i = 0; i < root.size(); ++i) root[i] = uint32_t(i);
        const auto find = [&](uint32_t a) {
            while (root[a] != a) a = root[a] = root[root[a]];
            return a;
        };
        for (size_t i = 0; i < out.indices.size(); i += 3) {
            const uint32_t a = find(out.indices[i]);
            root[find(out.indices[i + 1])] = a;
            root[find(out.indices[i + 2])] = a;
        }
        std::vector<int> size(root.size(), 0);
        for (size_t i = 0; i < out.indices.size(); i += 3) ++size[find(out.indices[i])];
        const int largest = *std::max_element(size.begin(), size.end());
        const int least = int(largest * 0.03 * settings.cleaning) + int(settings.cleaning * 20);
        std::vector<uint32_t> kept;
        for (size_t i = 0; i < out.indices.size(); i += 3) if (size[find(out.indices[i])] >= least) kept.insert(kept.end(), {out.indices[i], out.indices[i + 1], out.indices[i + 2]});
        out.indices = std::move(kept);
    }
    // and the points nobody uses
    std::vector<int> moved(out.vertices.size(), -1);
    std::vector<Vertex> used;
    for (uint32_t& i : out.indices) {
        if (moved[i] < 0) {
            moved[i] = int(used.size());
            used.push_back(out.vertices[i]);
        }
        i = uint32_t(moved[i]);
    }
    out.vertices = std::move(used);
    if (out.indices.empty()) return {};
    out.computeNormals();
    out.finish();
    if (progress) progress(1);
    return out;
}

std::vector<Flat> flats(const View& view, int most) {
    std::vector<Flat> out;
    const Range range = rangeOf(view, 160, 0.3, 1e9);
    const Lens lens(view);
    struct Spot {
        QVector3D p, n;
        int x, y;
        bool taken = false;
    };
    std::vector<Spot> spots;
    // the network gives sky the lowest value there is, all of it the same. that is no wall
    const double sky = view.depth->values.empty() ? 0.0 : *std::min_element(view.depth->values.begin(), view.depth->values.end()) / 65535.0 + 0.002;
    for (int y = 2; y + 2 < range.h; ++y) for (int x = 2; x + 2 < range.w; ++x) {
        if (view.depth->sample((x + 0.5) / range.w, (y + 0.5) / range.h) < sky) continue;
        const auto at = [&](int cx, int cy) { return lens.point((cx + 0.5) / range.w, (cy + 0.5) / range.h, range.at(cx, cy)); };
        if (range.at(x, y) <= 0 || range.at(x - 2, y) <= 0 || range.at(x + 2, y) <= 0 || range.at(x, y - 2) <= 0 || range.at(x, y + 2) <= 0) continue;
        const QVector3D n = QVector3D::crossProduct(at(x + 2, y) - at(x - 2, y), at(x, y - 2) - at(x, y + 2)).normalized();
        spots.push_back({at(x, y), n, x, y});
    }
    const size_t whole = size_t(range.w) * range.h;
    std::mt19937 rng(3);
    while (int(out.size()) < most && spots.size() > whole / 25) {
        std::vector<size_t> open;
        for (size_t i = 0; i < spots.size(); ++i) if (!spots[i].taken) open.push_back(i);
        if (open.size() < whole / 25) break;
        QVector3D normal, base;
        int best = 0;
        const auto fits = [&](const Spot& s, const QVector3D& n, const QVector3D& on, float loose) {
            // depth maps are less sure about far things
            return std::abs(QVector3D::dotProduct(s.p - on, n)) < -s.p.z() * 0.022f * loose && QVector3D::dotProduct(s.n, n) > 0.82f;
        };
        for (int round = 0; round < 300; ++round) {
            const Spot& s = spots[open[rng() % open.size()]];
            int count = 0;
            for (size_t k = 0; k < open.size(); k += 5) count += fits(spots[open[k]], s.n, s.p, 1);
            if (count > best) {
                best = count;
                normal = s.n;
                base = s.p;
            }
        }
        std::vector<size_t> on;
        for (int round = 0; round < 4; ++round) {
            on.clear();
            QVector3D mean;
            for (size_t k : open) if (fits(spots[k], normal, base, round < 2 ? 1.5f : 1.0f)) {
                on.push_back(k);
                mean += spots[k].p;
            }
            if (on.size() < 50) break;
            mean /= float(on.size());
            std::vector<double> cov(9, 0.0), values, vectors;
            for (size_t k : on) {
                const QVector3D d = (spots[k].p - mean) / std::max(0.05f, -spots[k].p.z());
                for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) cov[size_t(i * 3 + j)] += double(d[i]) * d[j];
            }
            Linear::eigenSymmetric(cov, 3, values, vectors);
            QVector3D n{float(vectors[0]), float(vectors[3]), float(vectors[6])};
            if (QVector3D::dotProduct(n, normal) < 0) n = -n;
            normal = n;
            base = mean;
        }
        if (on.size() < whole / 25) break;
        for (size_t k : on) spots[k].taken = true;
        Flat f;
        f.share = double(on.size()) / double(whole);
        const QVector3D up = view.pose.inverted().mapVector(QVector3D(0, 1, 0)).normalized();
        const float lean = QVector3D::dotProduct(normal, up);
        const bool lying = std::abs(lean) > 0.7f;
        f.name = lean > 0.7f ? "Floor" : lean < -0.7f ? "Ceiling" : "Wall";
        // level with the picture: x to the right, y up the wall or away over the floor
        QVector3D x = QVector3D::crossProduct(lying ? QVector3D(0, 0, lean > 0 ? 1.0f : -1.0f) : up, normal);
        if (lying) x = QVector3D(1, 0, 0) - normal * normal.x();
        x.normalize();
        const QVector3D y = QVector3D::crossProduct(normal, x).normalized();
        std::vector<float> xs, ys;
        for (size_t k : on) {
            xs.push_back(QVector3D::dotProduct(spots[k].p - base, x));
            ys.push_back(QVector3D::dotProduct(spots[k].p - base, y));
        }
        std::sort(xs.begin(), xs.end());
        std::sort(ys.begin(), ys.end());
        const size_t trim = on.size() / 12;
        const float x0 = xs[trim], x1 = xs[xs.size() - 1 - trim], y0 = ys[trim], y1 = ys[ys.size() - 1 - trim];
        f.width = x1 - x0;
        f.height = y1 - y0;
        const QVector3D middle = base + x * (x0 + x1) / 2 + y * (y0 + y1) / 2;
        QMatrix4x4 local;
        local.setColumn(0, QVector4D(x, 0));
        local.setColumn(1, QVector4D(y, 0));
        local.setColumn(2, QVector4D(normal, 0));
        local.setColumn(3, QVector4D(middle, 1));
        f.pose = view.pose * local;
        f.corners = PlanePose::project(local, view.fov, view.aspect, f.width, f.height);
        bool shown = f.width > 1e-4 && f.height > 1e-4;
        for (const QPointF& c : f.corners) shown = shown && std::isfinite(c.x()) && std::isfinite(c.y()) && std::abs(c.x()) < 6 && std::abs(c.y()) < 6;
        if (shown) out.push_back(f);
    }
    return out;
}

bool matchRange(const std::vector<Sample>& samples, DepthSettings& range) {
    if (samples.size() < 12) return false;
    // one over the distance is a straight line over the value
    std::mt19937 rng(8);
    double slope = 0, base = 0;
    int most = 0;
    const auto miss = [&](const Sample& s, double a, double b) {
        const double inverse = a * s.value + b;
        return inverse > 1e-9 ? std::abs(1.0 / inverse - s.distance) / s.distance : 1e9;
    };
    for (int round = 0; round < 1500; ++round) {
        const Sample &p = samples[rng() % samples.size()], &q = samples[rng() % samples.size()];
        if (std::abs(p.value - q.value) < 0.01) continue;
        const double a = (1 / p.distance - 1 / q.distance) / (p.value - q.value), b = 1 / p.distance - a * p.value;
        if (a <= 0) continue;
        int count = 0;
        for (const Sample& s : samples) count += miss(s, a, b) < 0.2;
        if (count > most) {
            most = count;
            slope = a;
            base = b;
        }
    }
    if (most * 5 < int(samples.size()) * 2) return false;
    double n = 0, sx = 0, sy = 0, sxx = 0, sxy = 0;
    for (const Sample& s : samples) {
        if (miss(s, slope, base) > 0.25) continue;
        const double w = s.distance, y = 1 / s.distance;
        n += w;
        sx += w * s.value;
        sy += w * y;
        sxx += w * s.value * s.value;
        sxy += w * s.value * y;
    }
    const double det = n * sxx - sx * sx;
    if (det > 1e-12) {
        const double a = (n * sxy - sx * sy) / det, b = (sy * sxx - sx * sxy) / det;
        if (a > 0) {
            slope = a;
            base = b;
        }
    }
    // the sky isnt always at zero in the map
    range.low = base < 0 ? std::clamp(-base / slope, 0.0, 0.9) : 0.0;
    range.high = 1;
    range.gamma = 1;
    range.bias = 0;
    range.nearest = std::clamp(1 / std::max(1e-6, slope + base), 0.02, 1e5);
    range.farthest = std::clamp(base > 1e-5 ? 1 / base : 1e5, range.nearest + 0.01, 1e5);
    return true;
}

} // namespace Spatial::Reconstruct
