#include "engine/scenedetect.h"

#include "engine/videodecoder.h"

#include <algorithm>
#include <cmath>
#include <deque>

namespace SceneDetect {

namespace {

Signature signatureOf(const DecodedVideoFrame& frame) {
    Signature sig;
    const int w = frame.width;
    const int h = frame.height;
    if (w <= 0 || h <= 0 || frame.rgbData.size() < static_cast<size_t>(w) * h * 3) return sig;
    // Colour histogram over a grid of about 96x54 samples.
    const int stepX = std::max(1, w / 96);
    const int stepY = std::max(1, h / 54);
    int samples = 0;
    for (int y = 0; y < h; y += stepY) {
        const uint8_t* row = frame.rgbData.data() + static_cast<size_t>(y) * w * 3;
        for (int x = 0; x < w; x += stepX) {
            for (int c = 0; c < 3; ++c) sig.histogram[c][row[x * 3 + c] >> 4] += 1.0f;
            ++samples;
        }
    }
    for (auto& channel : sig.histogram) {
        for (float& bin : channel) bin /= std::max(1, samples);
    }
    // Coarse luma picture: 32x18 block averages.
    for (int by = 0; by < 18; ++by) {
        const int y0 = by * h / 18;
        const int y1 = std::max(y0 + 1, (by + 1) * h / 18);
        for (int bx = 0; bx < 32; ++bx) {
            const int x0 = bx * w / 32;
            const int x1 = std::max(x0 + 1, (bx + 1) * w / 32);
            unsigned sum = 0;
            unsigned count = 0;
            for (int y = y0; y < y1; y += std::max(1, (y1 - y0) / 4)) {
                const uint8_t* row = frame.rgbData.data() + static_cast<size_t>(y) * w * 3;
                for (int x = x0; x < x1; x += std::max(1, (x1 - x0) / 4)) {
                    sum += (row[x * 3] * 54u + row[x * 3 + 1] * 183u + row[x * 3 + 2] * 19u) >> 8;
                    ++count;
                }
            }
            sig.luma[by][bx] = static_cast<unsigned char>(count > 0 ? sum / count : 0);
        }
    }
    return sig;
}

} // namespace

double difference(const Signature& a, const Signature& b) {
    double histogram = 0.0;
    for (int c = 0; c < 3; ++c) {
        for (int i = 0; i < 16; ++i) histogram += std::abs(a.histogram[c][i] - b.histogram[c][i]);
    }
    histogram /= 6.0; // 0..1 (each channel's L1 distance is at most 2)
    double luma = 0.0;
    for (int y = 0; y < 18; ++y) {
        for (int x = 0; x < 32; ++x) luma += std::abs(int(a.luma[y][x]) - int(b.luma[y][x]));
    }
    luma /= 18.0 * 32.0 * 255.0; // 0..1
    return 0.6 * histogram + 0.4 * std::min(1.0, luma * 3.0);
}

Result detect(const std::string& filePath, double start, double end, const Options& options,
              const std::function<bool(double)>& progress) {
    Result result;
    VideoDecoder decoder;
    if (!decoder.openFile(filePath, false, false)) {
        result.error = "The file could not be opened.";
        return result;
    }
    decoder.setPlaybackQuality(4); // a small picture is plenty
    start = std::max(0.0, start);
    end = std::min(end, decoder.getDuration());
    if (!(end > start)) {
        result.error = "The clip has no frames to analyse.";
        return result;
    }
    const double frameDuration = 1.0 / std::max(1.0, decoder.getFps());
    std::deque<double> recent; // frame-to-frame changes since the last cut
    Signature previous;
    bool havePrevious = false;
    double lastCut = -1e9;
    double t = start;
    DecodedVideoFrame frame;
    while (t < end - 1e-6) {
        if (progress && !progress((t - start) / (end - start))) {
            result.cancelled = true;
            return result;
        }
        if (!decoder.decodeFrameAt(t, frame) || frame.rgbData.empty()) break;
        const double pts = frame.timestamp;
        if (pts >= end - 1e-6) break;
        const Signature sig = signatureOf(frame);
        ++result.framesAnalysed;
        if (havePrevious) {
            const double change = difference(previous, sig);
            // Against the typical recent change: a cut stands out from motion.
            double typical = 0.0;
            if (!recent.empty()) {
                std::vector<double> sorted(recent.begin(), recent.end());
                std::nth_element(sorted.begin(), sorted.begin() + sorted.size() / 2, sorted.end());
                typical = sorted[sorted.size() / 2];
            }
            const bool cut = change > options.threshold && change > 3.0 * typical + 0.02 && pts - lastCut >= options.minimumGap &&
                             pts > start + 0.5 * frameDuration;
            if (cut) {
                result.cuts.push_back(pts);
                lastCut = pts;
                recent.clear();
            } else {
                recent.push_back(change);
                if (recent.size() > 12) recent.pop_front();
            }
        }
        previous = sig;
        havePrevious = true;
        // The next frame: the middle of the following frame interval.
        t = std::max(t + frameDuration * 0.5, pts + frameDuration * 1.5);
    }
    if (progress) progress(1.0);
    result.ok = result.framesAnalysed > 1;
    if (!result.ok) result.error = "Too few frames could be decoded.";
    return result;
}

} // namespace SceneDetect
