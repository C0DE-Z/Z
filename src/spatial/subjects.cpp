#include "spatial/subjects.h"

#include <QPainter>

#include <algorithm>
#include <array>
#include <cmath>

namespace Spatial {
namespace {

float ramp(float low, float high, float x) {
    const float t = std::clamp((x - low) / (high - low), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// what has no weight gets what is around it
void fill(std::vector<float>& value, const std::vector<float>& weight, int width, int height) {
    struct Level {
        int w, h;
        std::vector<float> value, weight;
    };
    std::vector<Level> levels{{width, height, value, weight}};
    while (levels.back().w > 1 || levels.back().h > 1) {
        const Level& from = levels.back();
        Level to{(from.w + 1) / 2, (from.h + 1) / 2, {}, {}};
        to.value.assign(size_t(to.w) * to.h, 0.0f);
        to.weight.assign(to.value.size(), 0.0f);
        for (int y = 0; y < from.h; ++y) for (int x = 0; x < from.w; ++x) {
            const size_t i = size_t(y) * from.w + x, k = size_t(y / 2) * to.w + x / 2;
            to.value[k] += from.value[i] * from.weight[i];
            to.weight[k] += from.weight[i];
        }
        for (size_t i = 0; i < to.value.size(); ++i) {
            if (to.weight[i] > 0) to.value[i] /= to.weight[i];
            to.weight[i] = std::min(1.0f, to.weight[i]);
        }
        levels.push_back(std::move(to));
    }
    for (size_t n = levels.size() - 1; n-- > 0;) {
        const Level& small = levels[n + 1];
        Level& big = levels[n];
        for (int y = 0; y < big.h; ++y) {
            const float fy = std::clamp((y + 0.5f) / 2 - 0.5f, 0.0f, float(small.h - 1));
            const int y0 = int(fy), y1 = std::min(small.h - 1, y0 + 1);
            for (int x = 0; x < big.w; ++x) {
                const size_t i = size_t(y) * big.w + x;
                if (big.weight[i] >= 1.0f) continue;
                const float fx = std::clamp((x + 0.5f) / 2 - 0.5f, 0.0f, float(small.w - 1));
                const int x0 = int(fx), x1 = std::min(small.w - 1, x0 + 1);
                const auto at = [&](int px, int py) { return small.value[size_t(py) * small.w + px]; };
                const float u = fx - x0, v = fy - y0;
                const float around = (at(x0, y0) * (1 - u) + at(x1, y0) * u) * (1 - v) + (at(x0, y1) * (1 - u) + at(x1, y1) * u) * v;
                big.value[i] = around + (big.value[i] - around) * big.weight[i];
            }
        }
    }
    value = std::move(levels.front().value);
}

struct Cut {
    QRect box;
    std::vector<float> soft; // 1 well inside the outline, 0 well outside, half on it
    float value = -1.0f;
};

Cut cutOut(const Subject& subject, int width, int height, int reach) {
    Cut cut;
    std::array<QPolygonF, 3> shapes;
    QRectF all;
    const std::array<const QPolygonF*, 3> outlines{&subject.now, &subject.before, &subject.after};
    const bool both = subject.before.size() > 2 && subject.after.size() > 2;
    for (size_t k = 0; k < (both ? 3u : 1u); ++k) {
        for (const QPointF& p : *outlines[k]) shapes[k] << QPointF(p.x() * width, p.y() * height);
        if (shapes[k].size() > 2) all = all.united(shapes[k].boundingRect());
    }
    cut.box = all.toAlignedRect().adjusted(-2 * reach, -2 * reach, 2 * reach, 2 * reach).intersected(QRect(0, 0, width, height));
    if (all.isEmpty() || cut.box.width() < 3 || cut.box.height() < 3) return {};
    const QRect wide = cut.box.adjusted(-reach, -reach, reach, reach);
    const int w = wide.width(), h = wide.height();
    std::vector<float> drawn(size_t(w) * h), across(drawn.size());
    std::array<QImage, 3> pages;
    for (size_t k = 0; k < shapes.size(); ++k) {
        QPolygonF& shape = shapes[k];
        QImage& page = pages[k];
        page = QImage(wide.size(), QImage::Format_Grayscale8);
        page.fill(0);
        if (shape.size() < 3) continue;
        // past the edge of the picture a person just goes on
        for (QPointF& p : shape) {
            if (p.x() < 1.5) p.setX(-3 * reach);
            if (p.x() > width - 1.5) p.setX(width + 3 * reach);
            if (p.y() < 1.5) p.setY(-3 * reach);
            if (p.y() > height - 1.5) p.setY(height + 3 * reach);
        }
        QPainter painter(&page);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.translate(-wide.topLeft());
        painter.setPen(Qt::NoPen);
        painter.setBrush(Qt::white);
        painter.drawPolygon(shape, Qt::WindingFill);
    }
    for (int y = 0; y < h; ++y) {
        const uchar *now = pages[0].constScanLine(y), *before = pages[1].constScanLine(y), *after = pages[2].constScanLine(y);
        for (int x = 0; x < w; ++x) drawn[size_t(y) * w + x] = std::max(now[x], std::min(before[x], after[x])) / 255.0f;
    }
    for (int y = 0; y < h; ++y) {
        const float* row = &drawn[size_t(y) * w];
        float sum = 0;
        for (int x = 0; x < std::min(reach, w); ++x) sum += row[x];
        for (int x = 0; x < w; ++x) {
            if (x + reach < w) sum += row[x + reach];
            if (x - reach - 1 >= 0) sum -= row[x - reach - 1];
            across[size_t(y) * w + x] = sum / (2 * reach + 1);
        }
    }
    cut.soft.resize(size_t(cut.box.width()) * cut.box.height());
    for (int x = 0; x < cut.box.width(); ++x) {
        const int from = x + cut.box.x() - wide.x();
        float sum = 0;
        for (int y = 0; y < std::min(2 * reach, h); ++y) sum += across[size_t(y) * w + from];
        for (int y = 0; y < cut.box.height(); ++y) {
            const int at = y + cut.box.y() - wide.y();
            if (at + reach < h) sum += across[size_t(at + reach) * w + from];
            if (at - reach - 1 >= 0) sum -= across[size_t(at - reach - 1) * w + from];
            cut.soft[size_t(y) * cut.box.width() + x] = std::clamp(sum / (2 * reach + 1), 0.0f, 1.0f);
        }
    }
    return cut;
}

} // namespace

std::shared_ptr<const DepthMap> withSubjects(const DepthMap& map, const std::vector<Subject>& found) {
    auto out = std::make_shared<DepthMap>(map);
    const int width = map.width, height = map.height, reach = std::max(2, width / 80);
    const size_t count = map.values.size();
    std::vector<float> depth(count), open(count, 1.0f);
    for (size_t i = 0; i < count; ++i) depth[i] = float(map.values[i]) / 65535.0f;

    std::vector<Cut> cuts;
    std::vector<float> body;
    for (const Subject& subject : found) {
        Cut cut = cutOut(subject, width, height, reach);
        if (cut.soft.empty()) continue;
        for (const float inside : {0.9f, 0.6f, 0.4f}) {
            body.clear();
            for (int y = 0; y < cut.box.height(); ++y) for (int x = 0; x < cut.box.width(); ++x) {
                if (cut.soft[size_t(y) * cut.box.width() + x] >= inside) body.push_back(depth[size_t(y + cut.box.y()) * width + x + cut.box.x()]);
            }
            if (body.size() >= 24) break;
        }
        if (body.size() < 8) continue;
        // a bit nearer than the middle, half of a bicycle is whatever is behind it
        const size_t middle = body.size() * 8 / 10;
        std::nth_element(body.begin(), body.begin() + ptrdiff_t(middle), body.end());
        cut.value = body[middle];
        for (int y = 0; y < cut.box.height(); ++y) for (int x = 0; x < cut.box.width(); ++x) {
            if (cut.soft[size_t(y) * cut.box.width() + x] > 0.01f) open[size_t(y + cut.box.y()) * width + x + cut.box.x()] = 0.0f;
        }
        cuts.push_back(std::move(cut));
    }
    // the depth map glows a little around everybody, that has to go too
    const auto widen = [&](int lines, int length, size_t across, size_t along) {
        const int by = std::max(2, reach / 2);
        for (int l = 0; l < lines; ++l) for (const bool back : {false, true}) {
            int left = 0;
            for (int k = 0; k < length; ++k) {
                float& here = open[size_t(l) * across + size_t(back ? length - 1 - k : k) * along];
                if (here == 0.0f) left = by;
                else if (left > 0) {
                    here = 0.5f;
                    --left;
                }
            }
        }
        for (float& here : open) if (here == 0.5f) here = 0.0f;
    };
    std::vector<float> behind = depth;
    if (!cuts.empty()) {
        widen(height, width, size_t(width), 1);
        widen(width, height, 1, size_t(width));
        fill(behind, open, width, height);
    }
    out->subjects.assign(count * 3, 0.0f);
    for (size_t i = 0; i < count; ++i) out->subjects[i * 3 + 2] = behind[i];

    std::sort(cuts.begin(), cuts.end(), [](const Cut& a, const Cut& b) { return a.value > b.value; });
    std::vector<float> matte;
    for (const Cut& cut : cuts) {
        const int w = cut.box.width(), h = cut.box.height();
        matte.assign(cut.soft.size(), 0.0f);
        for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
            const float soft = cut.soft[size_t(y) * w + x];
            if (soft <= 0.02f) continue;
            const size_t i = size_t(y + cut.box.y()) * width + x + cut.box.x();
            // the outline is rough but knows who is who. the depth map is sharp where theres
            // a gap behind, like between an arm and the body, and useless where feet meet the ground
            const float gap = cut.value - behind[i];
            // well inside only the real background is a hole, not an arm that reaches back
            const float inside = ramp(0.6f, 0.95f, soft);
            const float near = ramp(0.3f - 0.22f * inside, 0.65f - 0.35f * inside, (depth[i] - behind[i]) / std::max(1e-4f, gap)) * ramp(0.1f, 0.4f, soft);
            const float drawn = ramp(0.35f, 0.65f, soft), trust = ramp(0.015f, 0.05f, gap);
            matte[size_t(y) * w + x] = drawn + (near - drawn) * trust;
        }
        for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
            // takes the whiskers off
            float sum = 0, total = 0;
            for (int dy = -2; dy <= 2; ++dy) for (int dx = -2; dx <= 2; ++dx) {
                const int px = std::clamp(x + dx, 0, w - 1), py = std::clamp(y + dy, 0, h - 1);
                const float weight = float((3 - std::abs(dx)) * (3 - std::abs(dy)));
                sum += matte[size_t(py) * w + px] * weight;
                total += weight;
            }
            const float here = ramp(0.2f, 0.8f, sum / total);
            float* to = &out->subjects[(size_t(y + cut.box.y()) * width + x + cut.box.x()) * 3];
            // the nearest comes first and only gives way to one that covers more
            if (here <= to[0] + 0.02f) continue;
            to[0] = here;
            to[1] = here * cut.value;
        }
    }
    return out;
}

} // namespace Spatial
