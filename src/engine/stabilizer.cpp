#include "engine/stabilizer.h"

#include "engine/videodecoder.h"

#include <algorithm>
#include <cmath>
#include <random>

#ifdef Z_HAS_OPENCV_DNN
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>
#if __has_include(<opencv2/features.hpp>)
// OpenCV 5 moved goodFeaturesToTrack out of imgproc into the features module.
#include <opencv2/features.hpp>
#endif
#endif

namespace Stabilizer {

bool available() {
#ifdef Z_HAS_OPENCV_DNN
    return true;
#else
    return false;
#endif
}

#ifdef Z_HAS_OPENCV_DNN

namespace {

constexpr double kPi = 3.14159265358979323846;

// p' = [a -b; b a] p + t (rotation, uniform scale and translation).
struct Similarity {
    double a = 1.0;
    double b = 0.0;
    double tx = 0.0;
    double ty = 0.0;
};

// Least squares similarity for point pairs (closed form).
bool fitSimilarity(const std::vector<cv::Point2f>& from, const std::vector<cv::Point2f>& to, const std::vector<int>& use,
                   Similarity& out, bool rotationAndScale) {
    if (use.empty()) return false;
    double mx = 0, my = 0, nx = 0, ny = 0;
    for (int i : use) {
        mx += from[i].x;
        my += from[i].y;
        nx += to[i].x;
        ny += to[i].y;
    }
    const double n = static_cast<double>(use.size());
    mx /= n;
    my /= n;
    nx /= n;
    ny /= n;
    if (!rotationAndScale) {
        out = {1.0, 0.0, nx - mx, ny - my};
        return true;
    }
    if (use.size() < 2) return false;
    double sxx = 0, sxy = 0, norm = 0;
    for (int i : use) {
        const double px = from[i].x - mx;
        const double py = from[i].y - my;
        const double qx = to[i].x - nx;
        const double qy = to[i].y - ny;
        sxx += px * qx + py * qy;
        sxy += px * qy - py * qx;
        norm += px * px + py * py;
    }
    if (norm < 1e-9) return false;
    out.a = sxx / norm;
    out.b = sxy / norm;
    out.tx = nx - (out.a * mx - out.b * my);
    out.ty = ny - (out.b * mx + out.a * my);
    return true;
}

// RANSAC around fitSimilarity: robust to features on moving subjects.
// `inliersOut` receives the agreeing feature pairs.
bool robustSimilarity(const std::vector<cv::Point2f>& from, const std::vector<cv::Point2f>& to, Similarity& out,
                      bool rotationAndScale, std::mt19937& rng, std::vector<int>& inliersOut) {
    const int count = static_cast<int>(from.size());
    const int minimal = rotationAndScale ? 2 : 1;
    if (count < minimal + 2) return false;
    std::vector<int> best;
    std::uniform_int_distribution<int> pick(0, count - 1);
    for (int iteration = 0; iteration < 150; ++iteration) {
        std::vector<int> sample{pick(rng)};
        if (minimal == 2) {
            int second = pick(rng);
            if (second == sample[0]) continue;
            sample.push_back(second);
        }
        Similarity model;
        if (!fitSimilarity(from, to, sample, model, rotationAndScale)) continue;
        const double scale = std::hypot(model.a, model.b);
        if (scale < 0.8 || scale > 1.25) continue;
        std::vector<int> inliers;
        for (int i = 0; i < count; ++i) {
            const double x = model.a * from[i].x - model.b * from[i].y + model.tx;
            const double y = model.b * from[i].x + model.a * from[i].y + model.ty;
            if (std::hypot(x - to[i].x, y - to[i].y) < 1.0) inliers.push_back(i);
        }
        if (inliers.size() > best.size()) best = std::move(inliers);
    }
    if (static_cast<int>(best.size()) < std::max(minimal + 2, count / 4)) return false;
    inliersOut = best;
    return fitSimilarity(from, to, best, out, rotationAndScale);
}

double median(std::vector<double> values) {
    if (values.empty()) return 0.0;
    const size_t middle = values.size() / 2;
    std::nth_element(values.begin(), values.begin() + middle, values.end());
    return values[middle];
}

// Finds each feature of `previous` again in `current` (normalised cross-
// correlation in a window around it, refined to a sub-pixel peak).
void trackFeatures(const cv::Mat& previous, const cv::Mat& current, const std::vector<cv::Point2f>& features,
                   std::vector<cv::Point2f>& from, std::vector<cv::Point2f>& to) {
    constexpr int kPatch = 7;   // half size: 15x15 patches
    constexpr int kSearch = 20; // pixels each way
    from.clear();
    to.clear();
    for (const cv::Point2f& f : features) {
        const int cx = static_cast<int>(std::lround(f.x));
        const int cy = static_cast<int>(std::lround(f.y));
        const cv::Rect patch(cx - kPatch, cy - kPatch, 2 * kPatch + 1, 2 * kPatch + 1);
        const cv::Rect window(cx - kPatch - kSearch, cy - kPatch - kSearch, 2 * (kPatch + kSearch) + 1, 2 * (kPatch + kSearch) + 1);
        const cv::Rect bounds(0, 0, previous.cols, previous.rows);
        if ((patch & bounds) != patch || (window & bounds) != window) continue;
        cv::Mat score;
        cv::matchTemplate(current(window), previous(patch), score, cv::TM_CCOEFF_NORMED);
        double best = 0.0;
        cv::Point at;
        cv::minMaxLoc(score, nullptr, &best, nullptr, &at);
        if (best < 0.8) continue;
        // Parabolic sub-pixel refinement of the peak.
        double sx = at.x;
        double sy = at.y;
        if (at.x > 0 && at.x < score.cols - 1) {
            const float l = score.at<float>(at.y, at.x - 1), c = score.at<float>(at.y, at.x), r = score.at<float>(at.y, at.x + 1);
            const float d = l - 2.0f * c + r;
            if (std::abs(d) > 1e-6f) sx += 0.5 * (l - r) / d;
        }
        if (at.y > 0 && at.y < score.rows - 1) {
            const float u = score.at<float>(at.y - 1, at.x), c = score.at<float>(at.y, at.x), b = score.at<float>(at.y + 1, at.x);
            const float d = u - 2.0f * c + b;
            if (std::abs(d) > 1e-6f) sy += 0.5 * (u - b) / d;
        }
        // The patch is centred on the rounded feature position.
        from.emplace_back(static_cast<float>(cx), static_cast<float>(cy));
        to.emplace_back(static_cast<float>(window.x + sx + kPatch), static_cast<float>(window.y + sy + kPatch));
    }
}

std::vector<double> gaussianSmooth(const std::vector<double>& values, double sigma) {
    const int n = static_cast<int>(values.size());
    if (n == 0 || sigma <= 0.0) return values;
    const int radius = std::max(1, static_cast<int>(std::ceil(sigma * 3.0)));
    std::vector<double> kernel(static_cast<size_t>(2 * radius + 1));
    for (int i = -radius; i <= radius; ++i) kernel[static_cast<size_t>(i + radius)] = std::exp(-0.5 * i * i / (sigma * sigma));
    std::vector<double> out(values.size());
    for (int i = 0; i < n; ++i) {
        double sum = 0.0;
        double weight = 0.0;
        for (int k = -radius; k <= radius; ++k) {
            // Mirrored at the ends, so the path does not bend towards them.
            int j = i + k;
            if (j < 0) j = -j;
            if (j >= n) j = 2 * (n - 1) - j;
            j = std::clamp(j, 0, n - 1);
            const double w = kernel[static_cast<size_t>(k + radius)];
            sum += w * values[static_cast<size_t>(j)];
            weight += w;
        }
        out[static_cast<size_t>(i)] = sum / weight;
    }
    return out;
}

} // namespace

Result analyze(const std::string& filePath, double start, double end, const Options& options,
               const std::function<bool(double)>& progress) {
    Result result;
    VideoDecoder decoder;
    if (!decoder.openFile(filePath, false, false)) {
        result.error = "The file could not be opened.";
        return result;
    }
    // About 480 px wide: enough detail for tracking, fast to decode.
    decoder.setPlaybackQuality(std::clamp(decoder.getWidth() / 480, 1, 8));
    start = std::max(0.0, start);
    end = std::min(end, decoder.getDuration());
    if (!(end > start)) {
        result.error = "The clip has no frames to analyse.";
        return result;
    }
    const double fps = std::max(1.0, decoder.getFps());
    const double frameDuration = 1.0 / fps;
    std::mt19937 rng(1234);
    std::vector<double> times;
    std::vector<double> stepX, stepY, stepAngle, stepLogScale;
    cv::Mat previous;
    std::vector<cv::Point2f> features;
    DecodedVideoFrame frame;
    double t = start;
    int lost = 0;
    while (t < end - 1e-6) {
        if (progress && !progress((t - start) / (end - start) * 0.95)) {
            result.cancelled = true;
            return result;
        }
        if (!decoder.decodeFrameAt(t, frame) || frame.rgbData.empty()) break;
        const double pts = frame.timestamp;
        if (pts >= end - 1e-6) break;
        // Decoded frames are bottom-up RGB; flip to top-down grey.
        cv::Mat rgb(frame.height, frame.width, CV_8UC3, frame.rgbData.data());
        cv::Mat grey;
        cv::cvtColor(rgb, grey, cv::COLOR_RGB2GRAY);
        cv::flip(grey, grey, 0);
        if (result.analysisWidth == 0) {
            result.analysisWidth = grey.cols;
            result.analysisHeight = grey.rows;
        }
        double dx = 0.0, dy = 0.0, angle = 0.0, logScale = 0.0;
        if (!previous.empty()) {
            std::vector<cv::Point2f> from, to;
            trackFeatures(previous, grey, features, from, to);
            Similarity motion;
            std::vector<int> inliers;
            if (robustSimilarity(from, to, motion, options.rotationAndScale, rng, inliers)) {
                // Movement: the median displacement of the agreeing features
                // (rotation about the centre averages out over them); rotation
                // and zoom from the similarity fit.
                std::vector<double> moveX;
                std::vector<double> moveY;
                for (int i : inliers) {
                    moveX.push_back(to[static_cast<size_t>(i)].x - from[static_cast<size_t>(i)].x);
                    moveY.push_back(to[static_cast<size_t>(i)].y - from[static_cast<size_t>(i)].y);
                }
                dx = median(moveX);
                dy = median(moveY);
                angle = std::atan2(motion.b, motion.a) * 180.0 / kPi;
                logScale = std::log(std::max(1e-6, std::hypot(motion.a, motion.b)));
            } else {
                ++lost; // no reliable motion: assume none for this frame
            }
        }
        times.push_back(pts);
        stepX.push_back(dx);
        stepY.push_back(dy);
        stepAngle.push_back(angle);
        stepLogScale.push_back(logScale);
        cv::goodFeaturesToTrack(grey, features, 80, 0.01, std::max(8.0, grey.cols / 40.0), cv::noArray(), 5);
        previous = grey;
        t = std::max(t + frameDuration * 0.5, pts + frameDuration * 1.5);
    }
    const int n = static_cast<int>(times.size());
    if (n < 2) {
        result.error = "Too few frames could be decoded.";
        return result;
    }
    if (lost > n / 2) {
        result.error = "The footage has too little detail to track (or moves too fast).";
        return result;
    }
    // Accumulated path and its smoothed version.
    std::vector<double> logScalePath(static_cast<size_t>(n));
    result.pathX.resize(static_cast<size_t>(n));
    result.pathY.resize(static_cast<size_t>(n));
    result.pathAngle.resize(static_cast<size_t>(n));
    double x = 0, y = 0, a = 0, s = 0;
    for (int i = 0; i < n; ++i) {
        x += stepX[static_cast<size_t>(i)];
        y += stepY[static_cast<size_t>(i)];
        a += stepAngle[static_cast<size_t>(i)];
        s += stepLogScale[static_cast<size_t>(i)];
        result.pathX[static_cast<size_t>(i)] = x;
        result.pathY[static_cast<size_t>(i)] = y;
        result.pathAngle[static_cast<size_t>(i)] = a;
        logScalePath[static_cast<size_t>(i)] = s;
    }
    const double sigma = std::max(1.0, std::clamp(options.smoothness, 0.0, 1.0) * fps * 0.7);
    result.smoothX = gaussianSmooth(result.pathX, sigma);
    result.smoothY = gaussianSmooth(result.pathY, sigma);
    result.smoothAngle = gaussianSmooth(result.pathAngle, sigma);
    const std::vector<double> smoothScale = gaussianSmooth(logScalePath, sigma);

    // Corrections, and the zoom that keeps the frame covered.
    const double w = result.analysisWidth;
    const double h = result.analysisHeight;
    double needed = 1.0;
    result.frames.resize(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        FrameCorrection& c = result.frames[static_cast<size_t>(i)];
        const size_t k = static_cast<size_t>(i);
        c.time = times[k];
        const double cx = result.smoothX[k] - result.pathX[k];
        const double cy = result.smoothY[k] - result.pathY[k];
        c.dx = cx / w;
        c.dy = cy / h;
        c.angle = options.rotationAndScale ? result.smoothAngle[k] - result.pathAngle[k] : 0.0;
        c.scale = options.rotationAndScale ? std::exp(smoothScale[k] - logScalePath[k]) : 1.0;
        // Each frame corner, in the corrected picture's own axes, must lie
        // inside the (zoomed) picture.
        const double theta = c.angle * kPi / 180.0;
        const double cosT = std::cos(theta);
        const double sinT = std::sin(theta);
        for (int corner = 0; corner < 4; ++corner) {
            const double qx = (corner % 2 ? 0.5 : -0.5) * w - cx;
            const double qy = (corner / 2 ? 0.5 : -0.5) * h - cy;
            const double lx = cosT * qx + sinT * qy;
            const double ly = -sinT * qx + cosT * qy;
            needed = std::max({needed, 2.0 * std::abs(lx) / (w * c.scale), 2.0 * std::abs(ly) / (h * c.scale)});
        }
    }
    result.autoScale = options.autoScale ? std::min(needed, std::max(1.0, options.maximumScale)) : 1.0;
    if (progress) progress(1.0);
    result.ok = true;
    return result;
}

#else

Result analyze(const std::string&, double, double, const Options&, const std::function<bool(double)>&) {
    Result result;
    result.error = "This build of Z has no OpenCV, which the stabilizer needs.";
    return result;
}

#endif

} // namespace Stabilizer
