#include "engine/lut.h"

#include <QFile>
#include <QList>

#include <algorithm>
#include <cmath>

namespace Lut {

bool parseCube(const QByteArray& text, Cube& out, QString* error) {
    out = Cube{};
    const auto fail = [error](const QString& message) {
        if (error) *error = message;
        return false;
    };
    size_t expected = 0;
    int lineNumber = 0;
    for (QByteArray line : text.split('\n')) {
        ++lineNumber;
        const int hash = line.indexOf('#');
        if (hash >= 0) line.truncate(hash);
        line = line.trimmed();
        if (line.isEmpty()) continue;
        const QList<QByteArray> parts = line.simplified().split(' ');
        const QByteArray& keyword = parts.front();
        if (keyword == "TITLE") {
            out.title = line.mid(5).trimmed().replace("\"", "").toStdString();
        } else if (keyword == "LUT_3D_SIZE") {
            const int size = parts.size() > 1 ? parts[1].toInt() : 0;
            if (size < 2 || size > 256) return fail(QString("Unsupported LUT_3D_SIZE %1.").arg(size));
            out.size = size;
            expected = static_cast<size_t>(size) * size * size;
            out.rgb.reserve(expected * 3);
        } else if (keyword == "LUT_1D_SIZE") {
            return fail("1D LUTs are not supported; use a 3D .cube LUT.");
        } else if (keyword == "DOMAIN_MIN" || keyword == "DOMAIN_MAX") {
            if (parts.size() < 4) return fail(QString("Line %1: %2 needs three values.").arg(lineNumber).arg(QString(keyword)));
            float* target = keyword == "DOMAIN_MIN" ? out.domainMin : out.domainMax;
            for (int c = 0; c < 3; ++c) target[c] = parts[c + 1].toFloat();
        } else if (keyword == "LUT_3D_INPUT_RANGE") {
            if (parts.size() >= 3) {
                for (int c = 0; c < 3; ++c) {
                    out.domainMin[c] = parts[1].toFloat();
                    out.domainMax[c] = parts[2].toFloat();
                }
            }
        } else if ((keyword[0] >= '0' && keyword[0] <= '9') || keyword[0] == '-' || keyword[0] == '.' || keyword[0] == '+') {
            if (out.size == 0) return fail(QString("Line %1: values before LUT_3D_SIZE.").arg(lineNumber));
            if (parts.size() < 3) return fail(QString("Line %1: expected three values.").arg(lineNumber));
            for (int c = 0; c < 3; ++c) {
                bool ok = false;
                const float value = parts[c].toFloat(&ok);
                if (!ok || !std::isfinite(value)) return fail(QString("Line %1: \"%2\" is not a number.").arg(lineNumber).arg(QString(parts[c])));
                out.rgb.push_back(value);
            }
            if (out.rgb.size() > expected * 3) return fail("More values than LUT_3D_SIZE allows.");
        }
        // Other keywords (LUT_IN_VIDEO_RANGE, comments...) are ignored.
    }
    if (out.size == 0) return fail("Not a 3D .cube LUT (no LUT_3D_SIZE).");
    if (out.rgb.size() != expected * 3) {
        return fail(QString("The LUT has %1 of its %2 entries.").arg(out.rgb.size() / 3).arg(expected));
    }
    for (int c = 0; c < 3; ++c) {
        if (!(out.domainMax[c] > out.domainMin[c])) return fail("DOMAIN_MAX must be above DOMAIN_MIN.");
    }
    if (error) error->clear();
    return true;
}

bool loadCube(const QString& path, Cube& out, QString* error) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = file.errorString();
        return false;
    }
    if (file.size() > 64 * 1024 * 1024) {
        if (error) *error = "The file is too large for a LUT.";
        return false;
    }
    return parseCube(file.readAll(), out, error);
}

void apply(const Cube& cube, const float in[3], float out[3]) {
    if (!cube.valid()) {
        std::copy(in, in + 3, out);
        return;
    }
    const int n = cube.size;
    float position[3];
    int i0[3];
    int i1[3];
    float f[3];
    for (int c = 0; c < 3; ++c) {
        const float x = std::clamp((in[c] - cube.domainMin[c]) / (cube.domainMax[c] - cube.domainMin[c]), 0.0f, 1.0f);
        position[c] = x * (n - 1);
        i0[c] = std::min(n - 2, static_cast<int>(position[c]));
        i1[c] = i0[c] + 1;
        f[c] = position[c] - i0[c];
    }
    const auto at = [&](int r, int g, int b, int c) {
        return cube.rgb[(static_cast<size_t>(b) * n * n + static_cast<size_t>(g) * n + r) * 3 + c];
    };
    for (int c = 0; c < 3; ++c) {
        const float c00 = at(i0[0], i0[1], i0[2], c) * (1 - f[0]) + at(i1[0], i0[1], i0[2], c) * f[0];
        const float c10 = at(i0[0], i1[1], i0[2], c) * (1 - f[0]) + at(i1[0], i1[1], i0[2], c) * f[0];
        const float c01 = at(i0[0], i0[1], i1[2], c) * (1 - f[0]) + at(i1[0], i0[1], i1[2], c) * f[0];
        const float c11 = at(i0[0], i1[1], i1[2], c) * (1 - f[0]) + at(i1[0], i1[1], i1[2], c) * f[0];
        const float c0 = c00 * (1 - f[1]) + c10 * f[1];
        const float c1 = c01 * (1 - f[1]) + c11 * f[1];
        out[c] = c0 * (1 - f[2]) + c1 * f[2];
    }
}

} // namespace Lut
