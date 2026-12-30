#pragma once

// the little linear algebra the trackers need, so they run the same on every
// platform and dont care how opencv split its modules this year

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <utility>
#include <vector>

namespace Linear {

// a x = b for a symmetric positive matrix (row major, destroyed). false when singular
inline bool cholesky(std::vector<double>& a, std::vector<double>& b, int n) {
    for (int j = 0; j < n; ++j) {
        double* rowJ = a.data() + size_t(j) * n;
        double d = rowJ[j];
        for (int k = 0; k < j; ++k) d -= rowJ[k] * rowJ[k];
        if (!(d > 1e-300) || !std::isfinite(d)) return false;
        d = std::sqrt(d);
        rowJ[j] = d;
        for (int i = j + 1; i < n; ++i) {
            double* rowI = a.data() + size_t(i) * n;
            double s = rowI[j];
            for (int k = 0; k < j; ++k) s -= rowI[k] * rowJ[k];
            rowI[j] = s / d;
        }
    }
    for (int i = 0; i < n; ++i) {
        double s = b[i];
        for (int k = 0; k < i; ++k) s -= a[size_t(i) * n + k] * b[k];
        b[i] = s / a[size_t(i) * n + i];
    }
    for (int i = n - 1; i >= 0; --i) {
        double s = b[i];
        for (int k = i + 1; k < n; ++k) s -= a[size_t(k) * n + i] * b[k];
        b[i] = s / a[size_t(i) * n + i];
    }
    return true;
}

// jacobi. columns of `vectors` go with `values`, smallest first
inline void eigenSymmetric(std::vector<double> a, int n, std::vector<double>& values, std::vector<double>& vectors) {
    vectors.assign(size_t(n) * n, 0.0);
    for (int i = 0; i < n; ++i) vectors[size_t(i) * n + i] = 1.0;
    for (int sweep = 0; sweep < 60; ++sweep) {
        double off = 0.0, scale = 0.0;
        for (int i = 0; i < n; ++i) {
            for (int j = 0; j < n; ++j) (i == j ? scale : off) += a[size_t(i) * n + j] * a[size_t(i) * n + j];
        }
        if (off <= 1e-28 * scale || off == 0.0) break;
        for (int p = 0; p < n; ++p) {
            for (int q = p + 1; q < n; ++q) {
                const double apq = a[size_t(p) * n + q];
                if (apq == 0.0) continue;
                const double theta = (a[size_t(q) * n + q] - a[size_t(p) * n + p]) / (2.0 * apq);
                const double t = (theta >= 0 ? 1.0 : -1.0) / (std::abs(theta) + std::sqrt(theta * theta + 1.0));
                const double c = 1.0 / std::sqrt(t * t + 1.0), s = t * c;
                for (int k = 0; k < n; ++k) {
                    double& x = a[size_t(k) * n + p];
                    double& y = a[size_t(k) * n + q];
                    const double u = c * x - s * y;
                    y = s * x + c * y;
                    x = u;
                }
                for (int k = 0; k < n; ++k) {
                    double& x = a[size_t(p) * n + k];
                    double& y = a[size_t(q) * n + k];
                    const double u = c * x - s * y;
                    y = s * x + c * y;
                    x = u;
                }
                for (int k = 0; k < n; ++k) {
                    double& x = vectors[size_t(k) * n + p];
                    double& y = vectors[size_t(k) * n + q];
                    const double u = c * x - s * y;
                    y = s * x + c * y;
                    x = u;
                }
            }
        }
    }
    values.resize(n);
    for (int i = 0; i < n; ++i) values[i] = a[size_t(i) * n + i];
    for (int i = 0; i < n; ++i) {
        const int least = int(std::min_element(values.begin() + i, values.end()) - values.begin());
        if (least == i) continue;
        std::swap(values[i], values[least]);
        for (int k = 0; k < n; ++k) std::swap(vectors[size_t(k) * n + i], vectors[size_t(k) * n + least]);
    }
}

// m = u diag(s) v^t for a 3x3, largest first, u and v proper rotations when possible
struct Svd3 {
    double u[9], s[3], v[9];
};

inline Svd3 svd3(const double* m) {
    std::vector<double> ata(9, 0.0), values, vectors;
    for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) for (int k = 0; k < 3; ++k) ata[i * 3 + j] += m[k * 3 + i] * m[k * 3 + j];
    eigenSymmetric(ata, 3, values, vectors);
    Svd3 out;
    for (int c = 0; c < 3; ++c) {
        out.s[c] = std::sqrt(std::max(0.0, values[2 - c]));
        for (int r = 0; r < 3; ++r) out.v[r * 3 + c] = vectors[r * 3 + (2 - c)];
    }
    double cols[3][3];
    for (int c = 0; c < 3; ++c) {
        for (int r = 0; r < 3; ++r) cols[c][r] = m[r * 3] * out.v[c] + m[r * 3 + 1] * out.v[3 + c] + m[r * 3 + 2] * out.v[6 + c];
    }
    const auto unit = [](double* c) {
        const double l = std::sqrt(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]);
        if (l > 0) for (int i = 0; i < 3; ++i) c[i] /= l;
    };
    unit(cols[0]);
    const double d = cols[0][0] * cols[1][0] + cols[0][1] * cols[1][1] + cols[0][2] * cols[1][2];
    for (int i = 0; i < 3; ++i) cols[1][i] -= d * cols[0][i];
    unit(cols[1]);
    // the last one can be all noise when the matrix has rank two
    cols[2][0] = cols[0][1] * cols[1][2] - cols[0][2] * cols[1][1];
    cols[2][1] = cols[0][2] * cols[1][0] - cols[0][0] * cols[1][2];
    cols[2][2] = cols[0][0] * cols[1][1] - cols[0][1] * cols[1][0];
    for (int c = 0; c < 3; ++c) for (int r = 0; r < 3; ++r) out.u[r * 3 + c] = cols[c][r];
    return out;
}

inline double det3(const double* m) {
    return m[0] * (m[4] * m[8] - m[5] * m[7]) - m[1] * (m[3] * m[8] - m[5] * m[6]) + m[2] * (m[3] * m[7] - m[4] * m[6]);
}

inline void multiply3(const double* a, const double* b, double* out) {
    double r[9];
    for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) r[i * 3 + j] = a[i * 3] * b[j] + a[i * 3 + 1] * b[3 + j] + a[i * 3 + 2] * b[6 + j];
    std::copy(r, r + 9, out);
}

// rodrigues with a rotation vector of length `angle`
inline void rotate(const double* axis, double angle, double* p) {
    if (angle < 1e-14) {
        const double c[3] = {axis[1] * p[2] - axis[2] * p[1], axis[2] * p[0] - axis[0] * p[2], axis[0] * p[1] - axis[1] * p[0]};
        for (int i = 0; i < 3; ++i) p[i] += c[i];
        return;
    }
    const double k[3] = {axis[0] / angle, axis[1] / angle, axis[2] / angle};
    const double c = std::cos(angle), s = std::sin(angle), d = (k[0] * p[0] + k[1] * p[1] + k[2] * p[2]) * (1.0 - c);
    const double cross[3] = {k[1] * p[2] - k[2] * p[1], k[2] * p[0] - k[0] * p[2], k[0] * p[1] - k[1] * p[0]};
    for (int i = 0; i < 3; ++i) p[i] = p[i] * c + cross[i] * s + k[i] * d;
}

// small dense levenberg-marquardt with numeric derivatives. returns the squared error
template <typename Residual>
double minimize(int n, int m, double* x, const Residual& residual, int iterations) {
    std::vector<double> r(m), moved(m), jacobian(size_t(m) * n), trial(n), a, b(n);
    const auto cost = [](const std::vector<double>& v) {
        double sum = 0.0;
        for (double e : v) sum += e * e;
        return sum;
    };
    residual(x, r.data());
    double best = cost(r), lambda = 1e-3;
    for (int iteration = 0; iteration < iterations && best > 1e-24; ++iteration) {
        for (int j = 0; j < n; ++j) {
            const double keep = x[j], step = 1e-6 * std::max(1.0, std::abs(keep));
            x[j] = keep + step;
            residual(x, moved.data());
            x[j] = keep;
            for (int i = 0; i < m; ++i) jacobian[size_t(i) * n + j] = (moved[i] - r[i]) / step;
        }
        bool improved = false;
        for (int attempt = 0; attempt < 8 && !improved; ++attempt) {
            a.assign(size_t(n) * n, 0.0);
            std::fill(b.begin(), b.end(), 0.0);
            for (int i = 0; i < m; ++i) {
                const double* row = jacobian.data() + size_t(i) * n;
                for (int p = 0; p < n; ++p) {
                    b[p] -= row[p] * r[i];
                    for (int q = 0; q <= p; ++q) a[size_t(p) * n + q] += row[p] * row[q];
                }
            }
            for (int p = 0; p < n; ++p) {
                a[size_t(p) * n + p] = a[size_t(p) * n + p] * (1.0 + lambda) + 1e-15;
                for (int q = 0; q < p; ++q) a[size_t(q) * n + p] = a[size_t(p) * n + q];
            }
            if (cholesky(a, b, n)) {
                for (int p = 0; p < n; ++p) trial[p] = x[p] + b[p];
                residual(trial.data(), moved.data());
                const double next = cost(moved);
                if (std::isfinite(next) && next < best) {
                    const bool done = best - next < 1e-12 * best;
                    std::copy(trial.begin(), trial.end(), x);
                    r = moved;
                    best = next;
                    lambda = std::max(1e-12, lambda * 0.2);
                    if (done) return best;
                    improved = true;
                    break;
                }
            }
            lambda *= 6.0;
        }
        if (!improved) break;
    }
    return best;
}

} // namespace Linear
