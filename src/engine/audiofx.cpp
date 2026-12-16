#include "engine/audiofx.h"

#include <algorithm>
#include <cmath>
#include <deque>
#include <limits>

namespace AudioFx {

namespace {

constexpr double kPi = 3.14159265358979323846;

double dbToGain(double db) {
    return std::pow(10.0, db / 20.0);
}

// Second-order section, transposed direct form II, one state per channel.
struct Biquad {
    double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
    double z1[2] = {0.0, 0.0};
    double z2[2] = {0.0, 0.0};

    double run(int channel, double x) {
        const double y = b0 * x + z1[channel];
        z1[channel] = b1 * x - a1 * y + z2[channel];
        z2[channel] = b2 * x - a2 * y;
        return y;
    }
    void reset() {
        z1[0] = z1[1] = z2[0] = z2[1] = 0.0;
    }
    void set(double nb0, double nb1, double nb2, double na0, double na1, double na2) {
        b0 = nb0 / na0;
        b1 = nb1 / na0;
        b2 = nb2 / na0;
        a1 = na1 / na0;
        a2 = na2 / na0;
    }
    void identity() {
        b0 = 1.0;
        b1 = b2 = a1 = a2 = 0.0;
    }
};

// Audio EQ Cookbook (R. Bristow-Johnson) designs.
double clampFrequency(double frequency, int rate) {
    return std::clamp(frequency, 10.0, rate * 0.45);
}

void designPeak(Biquad& f, int rate, double frequency, double gainDb, double q) {
    if (std::abs(gainDb) < 1e-6) {
        f.identity();
        return;
    }
    const double a = std::pow(10.0, gainDb / 40.0);
    const double w0 = 2.0 * kPi * clampFrequency(frequency, rate) / rate;
    const double alpha = std::sin(w0) / (2.0 * std::max(0.05, q));
    const double cosw = std::cos(w0);
    f.set(1.0 + alpha * a, -2.0 * cosw, 1.0 - alpha * a, 1.0 + alpha / a, -2.0 * cosw, 1.0 - alpha / a);
}

void designShelf(Biquad& f, int rate, double frequency, double gainDb, bool high) {
    if (std::abs(gainDb) < 1e-6) {
        f.identity();
        return;
    }
    const double a = std::pow(10.0, gainDb / 40.0);
    const double w0 = 2.0 * kPi * clampFrequency(frequency, rate) / rate;
    const double cosw = std::cos(w0);
    const double alpha = std::sin(w0) / 2.0 * std::sqrt(2.0); // shelf slope S = 1
    const double root = 2.0 * std::sqrt(a) * alpha;
    if (!high) {
        f.set(a * ((a + 1.0) - (a - 1.0) * cosw + root), 2.0 * a * ((a - 1.0) - (a + 1.0) * cosw),
              a * ((a + 1.0) - (a - 1.0) * cosw - root), (a + 1.0) + (a - 1.0) * cosw + root,
              -2.0 * ((a - 1.0) + (a + 1.0) * cosw), (a + 1.0) + (a - 1.0) * cosw - root);
    } else {
        f.set(a * ((a + 1.0) + (a - 1.0) * cosw + root), -2.0 * a * ((a - 1.0) + (a + 1.0) * cosw),
              a * ((a + 1.0) + (a - 1.0) * cosw - root), (a + 1.0) - (a - 1.0) * cosw + root,
              2.0 * ((a - 1.0) - (a + 1.0) * cosw), (a + 1.0) - (a - 1.0) * cosw - root);
    }
}

void designPass(Biquad& f, int rate, double frequency, bool high) {
    const double w0 = 2.0 * kPi * clampFrequency(frequency, rate) / rate;
    const double cosw = std::cos(w0);
    const double alpha = std::sin(w0) / (2.0 * 0.7071067811865476); // Butterworth Q
    if (high) {
        f.set((1.0 + cosw) / 2.0, -(1.0 + cosw), (1.0 + cosw) / 2.0, 1.0 + alpha, -2.0 * cosw, 1.0 - alpha);
    } else {
        f.set((1.0 - cosw) / 2.0, 1.0 - cosw, (1.0 - cosw) / 2.0, 1.0 + alpha, -2.0 * cosw, 1.0 - alpha);
    }
}

class Equalizer : public Processor {
public:
    Equalizer(const AudioEffect& effect, int rate) : rate(rate) { update(effect); }
    bool update(const AudioEffect& effect) override {
        designShelf(bands[0], rate, AudioEffects::value(effect, "lowFreq"), AudioEffects::value(effect, "lowGain"), false);
        designPeak(bands[1], rate, AudioEffects::value(effect, "midFreq"), AudioEffects::value(effect, "midGain"),
                   AudioEffects::value(effect, "midQ"));
        designShelf(bands[2], rate, AudioEffects::value(effect, "highFreq"), AudioEffects::value(effect, "highGain"), true);
        return true;
    }
    void process(float* stereo, int frames) override {
        for (int i = 0; i < frames; ++i) {
            for (int c = 0; c < 2; ++c) {
                double x = stereo[i * 2 + c];
                for (Biquad& band : bands) x = band.run(c, x);
                stereo[i * 2 + c] = static_cast<float>(x);
            }
        }
    }
    void reset() override {
        for (Biquad& band : bands) band.reset();
    }

private:
    int rate;
    Biquad bands[3];
};

class PassFilter : public Processor {
public:
    PassFilter(const AudioEffect& effect, int rate, bool high) : rate(rate), high(high) { update(effect); }
    bool update(const AudioEffect& effect) override {
        designPass(filter, rate, AudioEffects::value(effect, "cutoff"), high);
        return true;
    }
    void process(float* stereo, int frames) override {
        for (int i = 0; i < frames; ++i) {
            stereo[i * 2] = static_cast<float>(filter.run(0, stereo[i * 2]));
            stereo[i * 2 + 1] = static_cast<float>(filter.run(1, stereo[i * 2 + 1]));
        }
    }
    void reset() override { filter.reset(); }

private:
    int rate;
    bool high;
    Biquad filter;
};

// Feed-forward compressor: a stereo-linked peak level follower (attack and
// release in the linear domain), a hard-knee gain computer in dB, make-up.
class Compressor : public Processor {
public:
    Compressor(const AudioEffect& effect, int rate) : rate(rate) { update(effect); }
    bool update(const AudioEffect& effect) override {
        threshold = AudioEffects::value(effect, "threshold");
        ratio = AudioEffects::value(effect, "ratio");
        attack = std::exp(-1.0 / (AudioEffects::value(effect, "attack") * 0.001 * rate));
        release = std::exp(-1.0 / (AudioEffects::value(effect, "release") * 0.001 * rate));
        makeup = AudioEffects::value(effect, "makeup");
        return true;
    }
    void process(float* stereo, int frames) override {
        for (int i = 0; i < frames; ++i) {
            const double peak = std::max(std::abs(stereo[i * 2]), std::abs(stereo[i * 2 + 1]));
            const double coefficient = peak > level ? attack : release;
            level = coefficient * level + (1.0 - coefficient) * peak;
            const double levelDb = level > 1e-9 ? 20.0 * std::log10(level) : -180.0;
            const double over = levelDb - threshold;
            const double reduction = over > 0.0 ? over * (1.0 - 1.0 / ratio) : 0.0;
            const double gain = dbToGain(makeup - reduction);
            stereo[i * 2] = static_cast<float>(stereo[i * 2] * gain);
            stereo[i * 2 + 1] = static_cast<float>(stereo[i * 2 + 1] * gain);
        }
    }
    void reset() override { level = 0.0; }

private:
    int rate;
    double threshold = -18.0;
    double ratio = 4.0;
    double attack = 0.0;
    double release = 0.0;
    double makeup = 0.0;
    double level = 0.0;
};

// Look-ahead peak limiter: the gain needed by every sample still in the
// 2 ms delay line is known before that sample is output, approached with a
// short attack, and released smoothly; a final clamp makes the ceiling exact.
class Limiter : public Processor {
public:
    Limiter(const AudioEffect& effect, int rate)
        : lookahead(std::max(1, static_cast<int>(std::lround(rate * 0.002)))), rate(rate) {
        delay.assign(static_cast<size_t>(lookahead + 1) * 2, 0.0f);
        attackCoefficient = std::exp(-1.0 / std::max(1.0, lookahead / 5.0));
        update(effect);
    }
    bool update(const AudioEffect& effect) override {
        ceiling = dbToGain(AudioEffects::value(effect, "ceiling"));
        boost = dbToGain(AudioEffects::value(effect, "boost"));
        releaseCoefficient = std::exp(-1.0 / (AudioEffects::value(effect, "release") * 0.001 * rate));
        return true;
    }
    void process(float* stereo, int frames) override {
        const int length = lookahead + 1;
        bool sounding = false;
        for (int i = 0; i < frames; ++i) {
            const double left = stereo[i * 2] * boost;
            const double right = stereo[i * 2 + 1] * boost;
            sounding = sounding || left != 0.0 || right != 0.0;
            // The sample leaving the delay line now, then the new one in its place.
            const float outLeft = delay[static_cast<size_t>(position) * 2];
            const float outRight = delay[static_cast<size_t>(position) * 2 + 1];
            delay[static_cast<size_t>(position) * 2] = static_cast<float>(left);
            delay[static_cast<size_t>(position) * 2 + 1] = static_cast<float>(right);
            position = (position + 1) % length;
            const double peak = std::max(std::abs(left), std::abs(right));
            const double needed = peak > ceiling ? ceiling / peak : 1.0;
            // Window minimum of the needed gains (monotonic queue).
            while (!window.empty() && window.back().second >= needed) window.pop_back();
            window.emplace_back(counter, needed);
            // The window spans the sample leaving the delay line now (written
            // `length` steps ago) up to the one just written.
            while (window.front().first < counter - length) window.pop_front();
            ++counter;
            const double target = window.front().second;
            gain = target < gain ? attackCoefficient * gain + (1.0 - attackCoefficient) * target
                                 : releaseCoefficient * gain + (1.0 - releaseCoefficient) * target;
            const double limit = ceiling;
            stereo[i * 2] = static_cast<float>(std::clamp(outLeft * gain, -limit, limit));
            stereo[i * 2 + 1] = static_cast<float>(std::clamp(outRight * gain, -limit, limit));
        }
        // The last samples of a clip are still in the delay line when it ends.
        tail = sounding ? length : std::max(0, tail - frames);
    }
    void reset() override {
        std::fill(delay.begin(), delay.end(), 0.0f);
        window.clear();
        position = 0;
        counter = 0;
        gain = 1.0;
        tail = 0;
    }
    bool hasTail() const override { return tail > 0; }
    // A sample leaves the delay line lookahead + 1 frames after it entered.
    int latency() const override { return lookahead + 1; }

private:
    int lookahead;
    int rate;
    int tail = 0;
    std::vector<float> delay;
    std::deque<std::pair<long long, double>> window;
    int position = 0;
    long long counter = 0;
    double gain = 1.0;
    double ceiling = 1.0;
    double boost = 1.0;
    double attackCoefficient = 0.0;
    double releaseCoefficient = 0.0;
};

// Echo: the dry sound plus repeats every delay time, each lowered by the feedback.
class Delay : public Processor {
public:
    Delay(const AudioEffect& effect, int rate) : rate(rate) {
        buffer.assign(static_cast<size_t>(rate * 2 + 2) * 2, 0.0f);
        update(effect);
    }
    bool update(const AudioEffect& effect) override {
        delayFrames = std::clamp(static_cast<int>(std::lround(AudioEffects::value(effect, "time") * 0.001 * rate)), 1, rate * 2);
        feedback = AudioEffects::value(effect, "feedback") / 100.0;
        mix = AudioEffects::value(effect, "mix") / 100.0;
        return true;
    }
    void process(float* stereo, int frames) override {
        const int length = static_cast<int>(buffer.size() / 2);
        bool sounding = false;
        for (int i = 0; i < frames; ++i) {
            const int read = (write - delayFrames + length) % length;
            for (int c = 0; c < 2; ++c) {
                const double x = stereo[i * 2 + c];
                const double echo = buffer[static_cast<size_t>(read) * 2 + static_cast<size_t>(c)];
                buffer[static_cast<size_t>(write) * 2 + static_cast<size_t>(c)] = static_cast<float>(x + feedback * echo);
                stereo[i * 2 + c] = static_cast<float>(x + mix * echo);
                sounding = sounding || std::abs(echo) > 1e-6 || std::abs(x) > 1e-6;
            }
            write = (write + 1) % length;
        }
        tail = sounding ? rate * 4 : std::max(0, tail - frames);
    }
    void reset() override {
        std::fill(buffer.begin(), buffer.end(), 0.0f);
        write = 0;
        tail = 0;
    }
    bool hasTail() const override { return tail > 0; }

private:
    int rate;
    std::vector<float> buffer;
    int write = 0;
    int delayFrames = 1;
    double feedback = 0.0;
    double mix = 0.0;
    int tail = 0;
};

// Freeverb (Jezar at Dreampoint, public domain): eight parallel lowpass-
// feedback comb filters and four series allpass filters per channel, the
// right channel's delays spread by 23 samples; tunings scaled from 44.1 kHz.
class Reverb : public Processor {
public:
    Reverb(const AudioEffect& effect, int rate) : rate(rate) {
        static const int combTuning[8] = {1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617};
        static const int allpassTuning[4] = {556, 441, 341, 225};
        constexpr int kStereoSpread = 23;
        const double scale = rate / 44100.0;
        for (int c = 0; c < 2; ++c) {
            for (int i = 0; i < 8; ++i) {
                combs[c][i].buffer.assign(static_cast<size_t>(std::max(1.0, std::round((combTuning[i] + c * kStereoSpread) * scale))), 0.0f);
            }
            for (int i = 0; i < 4; ++i) {
                allpasses[c][i].buffer.assign(static_cast<size_t>(std::max(1.0, std::round((allpassTuning[i] + c * kStereoSpread) * scale))), 0.0f);
            }
        }
        update(effect);
    }
    bool update(const AudioEffect& effect) override {
        feedback = AudioEffects::value(effect, "room") / 100.0 * 0.28 + 0.7;
        damp = AudioEffects::value(effect, "damping") / 100.0 * 0.4;
        width = AudioEffects::value(effect, "width") / 100.0;
        mix = AudioEffects::value(effect, "mix") / 100.0;
        return true;
    }
    void process(float* stereo, int frames) override {
        constexpr double kInputGain = 0.015;
        constexpr double kWetScale = 3.0;
        const double wet1 = kWetScale * (width / 2.0 + 0.5);
        const double wet2 = kWetScale * ((1.0 - width) / 2.0);
        bool sounding = false;
        for (int i = 0; i < frames; ++i) {
            const double left = stereo[i * 2];
            const double right = stereo[i * 2 + 1];
            const double input = (left + right) * kInputGain;
            double outLeft = 0.0;
            double outRight = 0.0;
            for (int k = 0; k < 8; ++k) {
                outLeft += combs[0][k].run(input, feedback, damp);
                outRight += combs[1][k].run(input, feedback, damp);
            }
            for (int k = 0; k < 4; ++k) {
                outLeft = allpasses[0][k].run(outLeft);
                outRight = allpasses[1][k].run(outRight);
            }
            const double wetLeft = outLeft * wet1 + outRight * wet2;
            const double wetRight = outRight * wet1 + outLeft * wet2;
            stereo[i * 2] = static_cast<float>(left * (1.0 - mix) + wetLeft * mix);
            stereo[i * 2 + 1] = static_cast<float>(right * (1.0 - mix) + wetRight * mix);
            sounding = sounding || std::abs(input) > 1e-9 || std::abs(wetLeft) > 1e-6 || std::abs(wetRight) > 1e-6;
        }
        tail = sounding ? rate : std::max(0, tail - frames);
    }
    void reset() override {
        for (auto& channel : combs) {
            for (Comb& comb : channel) comb.reset();
        }
        for (auto& channel : allpasses) {
            for (Allpass& allpass : channel) allpass.reset();
        }
        tail = 0;
    }
    bool hasTail() const override { return tail > 0; }

private:
    struct Comb {
        std::vector<float> buffer;
        size_t index = 0;
        double store = 0.0;
        double run(double input, double feedback, double damp) {
            const double out = buffer[index];
            store = out * (1.0 - damp) + store * damp;
            if (std::abs(store) < 1e-18) store = 0.0; // no denormals in the decay
            const double next = input + store * feedback;
            buffer[index] = std::abs(next) < 1e-18 ? 0.0f : static_cast<float>(next);
            if (++index >= buffer.size()) index = 0;
            return out;
        }
        void reset() {
            std::fill(buffer.begin(), buffer.end(), 0.0f);
            index = 0;
            store = 0.0;
        }
    };
    struct Allpass {
        std::vector<float> buffer;
        size_t index = 0;
        double run(double input) {
            const double delayed = buffer[index];
            const double next = input + delayed * 0.5;
            buffer[index] = std::abs(next) < 1e-18 ? 0.0f : static_cast<float>(next);
            if (++index >= buffer.size()) index = 0;
            return delayed - input;
        }
        void reset() {
            std::fill(buffer.begin(), buffer.end(), 0.0f);
            index = 0;
        }
    };
    int rate;
    Comb combs[2][8];
    Allpass allpasses[2][4];
    double feedback = 0.84;
    double damp = 0.2;
    double width = 1.0;
    double mix = 0.25;
    int tail = 0;
};

// In-place radix-2 complex FFT on separate real and imaginary arrays.
// Forward: X[k] = sum x[n] e^(-2 pi i k n / N); the inverse leaves out 1/N.
class Fft {
public:
    explicit Fft(int size)
        : n(size), reversed(static_cast<size_t>(size)), cosines(static_cast<size_t>(size / 2)),
          sines(static_cast<size_t>(size / 2)) {
        int bits = 0;
        while ((1 << bits) < n) ++bits;
        for (int i = 0; i < n; ++i) {
            int r = 0;
            for (int b = 0; b < bits; ++b) {
                if (i & (1 << b)) r |= 1 << (bits - 1 - b);
            }
            reversed[static_cast<size_t>(i)] = r;
        }
        for (int k = 0; k < n / 2; ++k) {
            cosines[static_cast<size_t>(k)] = std::cos(2.0 * kPi * k / n);
            sines[static_cast<size_t>(k)] = std::sin(2.0 * kPi * k / n);
        }
    }
    void run(double* re, double* im, bool inverse) const {
        for (int i = 0; i < n; ++i) {
            const int j = reversed[static_cast<size_t>(i)];
            if (j > i) {
                std::swap(re[i], re[j]);
                std::swap(im[i], im[j]);
            }
        }
        const double sign = inverse ? 1.0 : -1.0;
        for (int length = 2; length <= n; length <<= 1) {
            const int half = length / 2;
            const int stride = n / length;
            for (int start = 0; start < n; start += length) {
                for (int k = 0; k < half; ++k) {
                    const double wr = cosines[static_cast<size_t>(k * stride)];
                    const double wi = sign * sines[static_cast<size_t>(k * stride)];
                    const int a = start + k;
                    const int b = a + half;
                    const double tr = re[b] * wr - im[b] * wi;
                    const double ti = re[b] * wi + im[b] * wr;
                    re[b] = re[a] - tr;
                    im[b] = im[a] - ti;
                    re[a] += tr;
                    im[a] += ti;
                }
            }
        }
    }

private:
    int n;
    std::vector<int> reversed;
    std::vector<double> cosines;
    std::vector<double> sines;
};

// DeNoise: adaptive spectral noise reduction, no noise print.
// Short-time Fourier transform with Hann windows of about 43 ms (2048 frames
// at 48 kHz), 75 % overlap and Hann synthesis (weighted overlap-add, exact
// reconstruction at unity gain). Left and right share one complex FFT (left
// real, right imaginary) and one real gain per bin applied to both mirrored
// bins, so each channel stays real and the stereo image is kept.
// Noise power per bin and channel: the minimum of the smoothed power over the
// adaptation time (eight sub-windows; minimum statistics after R. Martin,
// 2001) times 2.5, because the minimum of a fluctuating estimate sits below
// its mean. Per channel, so a mono recording on both channels and a stereo
// one with independent noise are judged alike. The smoothing starts as a
// running mean and the minimum is tracked once it has settled (a single
// raw periodogram dips far below the noise). Analysis frames that touch
// digital silence (a gap before or after a clip, the empty buffer after a
// reset) leave the estimate unchanged: their partial power would drag the
// minimum far below the noise.
// Gain: the Wiener gain of the decision-directed a-priori SNR (Ephraim and
// Malah, 1984), which keeps the residual noise from warbling ("musical
// noise"), never below the reduction floor. While the estimate forms (the
// first half of the adaptation time with sound) the floor eases in.
// The output lags the input by one window; the mixer compensates that.
class DeNoise : public Processor {
public:
    DeNoise(const AudioEffect& effect, int rate)
        : rate(rate), size(windowFor(rate)), step(size / 4), bins(size / 2 + 1), fft(size) {
        window.resize(static_cast<size_t>(size));
        for (int n = 0; n < size; ++n) window[static_cast<size_t>(n)] = 0.5 - 0.5 * std::cos(2.0 * kPi * n / size);
        for (auto* buffer : {&inLeft, &inRight, &accumLeft, &accumRight, &re, &im}) buffer->assign(static_cast<size_t>(size), 0.0);
        outLeft.assign(static_cast<size_t>(step), 0.0);
        outRight.assign(static_cast<size_t>(step), 0.0);
        for (auto* buffer : {&power, &gain, &previousSnr}) buffer->assign(static_cast<size_t>(bins), 0.0);
        for (auto* buffer : {&channelPower, &smoothed, &currentMin, &ringMin}) buffer->assign(static_cast<size_t>(2 * bins), 0.0);
        ring.assign(static_cast<size_t>(kSubWindows * 2 * bins), 0.0);
        smoothing = std::exp(-step / (kSmoothingSeconds * rate));
        update(effect);
        reset();
    }
    bool update(const AudioEffect& effect) override {
        floorGain = dbToGain(-AudioEffects::value(effect, "reduction"));
        oversubtraction = std::pow(2.0, (AudioEffects::value(effect, "sensitivity") - 50.0) / 50.0);
        subHops = std::max(1, static_cast<int>(std::lround(AudioEffects::value(effect, "adaptation") * rate /
                                                            (static_cast<double>(kSubWindows) * step))));
        return true;
    }
    void process(float* stereo, int frames) override {
        const int fifoStart = size - step;
        bool sounding = false;
        for (int i = 0; i < frames; ++i) {
            const double left = stereo[i * 2];
            const double right = stereo[i * 2 + 1];
            const bool zero = left == 0.0 && right == 0.0;
            sounding = sounding || !zero;
            // Frames since the last sample of a run of digital silence.
            zeroRun = zero ? zeroRun + 1 : 0;
            silentAge = zeroRun >= kSilentRun ? 0 : std::min(silentAge + 1, size);
            inLeft[static_cast<size_t>(rover)] = left;
            inRight[static_cast<size_t>(rover)] = right;
            stereo[i * 2] = static_cast<float>(outLeft[static_cast<size_t>(rover - fifoStart)]);
            stereo[i * 2 + 1] = static_cast<float>(outRight[static_cast<size_t>(rover - fifoStart)]);
            if (++rover >= size) {
                rover = fifoStart;
                processFrame();
            }
        }
        // Sound still inside the analysis buffers comes out up to a window later.
        tail = sounding ? 2 * size : std::max(0, tail - frames);
    }
    void reset() override {
        for (auto* buffer : {&inLeft, &inRight, &accumLeft, &accumRight, &outLeft, &outRight}) {
            std::fill(buffer->begin(), buffer->end(), 0.0);
        }
        rover = size - step;
        const double unknown = std::numeric_limits<double>::infinity();
        std::fill(currentMin.begin(), currentMin.end(), unknown);
        std::fill(ringMin.begin(), ringMin.end(), unknown);
        std::fill(ring.begin(), ring.end(), unknown);
        std::fill(gain.begin(), gain.end(), 1.0);
        std::fill(previousSnr.begin(), previousSnr.end(), 1.0);
        seenHops = 0;
        ringIndex = 0;
        subCount = 0;
        validHops = 0;
        tail = 0;
        zeroRun = 0;
        silentAge = 0; // the zeros the buffers start with count as silence
    }
    bool hasTail() const override { return tail > 0; }
    // Input is analysed a whole window at a time, then overlap-added.
    int latency() const override { return size; }
    // Settling, half the adaptation window (the floor is fully in), a window.
    int warmup() const override { return (kSettleHops + kSubWindows / 2 * subHops) * step + size; }

private:
    static constexpr int kSubWindows = 8;
    static constexpr double kBias = 2.5;            // mean over minimum of a channel's smoothed noise power
    static constexpr double kDecisionDirected = 0.98;
    static constexpr double kSmoothingSeconds = 0.05;
    static constexpr int kSilentRun = 64;           // exact zeros in a row that mean digital silence
    static constexpr int kSettleHops = 6;           // smoothing hops before the minimum is tracked

    static int windowFor(int rate) {
        const int bits = static_cast<int>(std::lround(std::log2(rate * 0.0427)));
        return 1 << std::clamp(bits, 8, 13);
    }

    void processFrame() {
        double energy = 0.0;
        for (int n = 0; n < size; ++n) {
            const size_t i = static_cast<size_t>(n);
            re[i] = window[i] * inLeft[i];
            im[i] = window[i] * inRight[i];
            energy += re[i] * re[i] + im[i] * im[i];
        }
        if (energy > 0.0) {
            fft.run(re.data(), im.data(), false);
            const size_t half = static_cast<size_t>(bins);
            for (int k = 0; k < bins; ++k) {
                const size_t a = static_cast<size_t>(k);
                const size_t b = static_cast<size_t>(k == 0 ? 0 : size - k);
                // Left = (X[k] + conj X[N-k]) / 2, right = (X[k] - conj X[N-k]) / 2i.
                const double sumRe = re[a] + re[b];
                const double sumIm = im[a] - im[b];
                const double differenceRe = re[a] - re[b];
                const double differenceIm = im[a] + im[b];
                channelPower[a] = 0.25 * (sumRe * sumRe + sumIm * sumIm);
                channelPower[half + a] = 0.25 * (differenceRe * differenceRe + differenceIm * differenceIm);
                power[a] = channelPower[a] + channelPower[half + a];
            }
            // Learn only from frames of real sound: no digital silence in the
            // window, above about -140 dBFS.
            if (silentAge >= size && energy > 1e-14 * size) estimate();
            for (int k = 0; k < bins; ++k) {
                const size_t a = static_cast<size_t>(k);
                const double g = gain[a];
                re[a] *= g;
                im[a] *= g;
                if (k != 0 && k != size / 2) {
                    const size_t b = static_cast<size_t>(size - k);
                    re[b] *= g;
                    im[b] *= g;
                }
            }
            fft.run(re.data(), im.data(), true);
            // Hann analysis times Hann synthesis sums to 1.5 at 75 % overlap.
            const double scale = 2.0 / 3.0 / size;
            for (int n = 0; n < size; ++n) {
                const size_t i = static_cast<size_t>(n);
                accumLeft[i] += re[i] * window[i] * scale;
                accumRight[i] += im[i] * window[i] * scale;
            }
        }
        // The first hop is complete: hand it out, slide everything by a hop.
        std::copy(accumLeft.begin(), accumLeft.begin() + step, outLeft.begin());
        std::copy(accumRight.begin(), accumRight.begin() + step, outRight.begin());
        for (auto* accum : {&accumLeft, &accumRight}) {
            std::copy(accum->begin() + step, accum->end(), accum->begin());
            std::fill(accum->end() - step, accum->end(), 0.0);
        }
        for (auto* input : {&inLeft, &inRight}) std::copy(input->begin() + step, input->end(), input->begin());
    }

    void estimate() {
        const size_t values = static_cast<size_t>(2 * bins); // left bins, then right bins
        if (seenHops < (1 << 30)) ++seenHops;
        // A running mean at first (the first frame alone, then 1/2, 1/3...).
        const double keep = std::min(smoothing, 1.0 - 1.0 / seenHops);
        for (size_t i = 0; i < values; ++i) smoothed[i] = keep * smoothed[i] + (1.0 - keep) * channelPower[i];
        if (seenHops < kSettleHops) return; // gains stay as they are (unity after a reset)
        for (size_t i = 0; i < values; ++i) currentMin[i] = std::min(currentMin[i], smoothed[i]);
        if (++subCount >= subHops) {
            // A sub-window is complete: it replaces the oldest of the eight.
            std::copy(currentMin.begin(), currentMin.end(), ring.begin() + static_cast<std::ptrdiff_t>(ringIndex * values));
            ringIndex = (ringIndex + 1) % kSubWindows;
            subCount = 0;
            std::fill(currentMin.begin(), currentMin.end(), std::numeric_limits<double>::infinity());
            std::copy(ring.begin(), ring.begin() + static_cast<std::ptrdiff_t>(values), ringMin.begin());
            for (int w = 1; w < kSubWindows; ++w) {
                const double* row = ring.data() + static_cast<size_t>(w) * values;
                for (size_t i = 0; i < values; ++i) ringMin[i] = std::min(ringMin[i], row[i]);
            }
        }
        if (validHops < (1 << 30)) ++validHops;
        const double confidence = std::min(1.0, validHops / (0.5 * kSubWindows * subHops));
        const double floorNow = std::pow(floorGain, confidence);
        const size_t half = static_cast<size_t>(bins);
        for (int k = 0; k < bins; ++k) {
            const size_t a = static_cast<size_t>(k);
            const double noise = kBias * oversubtraction *
                                 (std::min(ringMin[a], currentMin[a]) + std::min(ringMin[half + a], currentMin[half + a]));
            const double snr = power[a] / std::max(noise, 1e-30); // a-posteriori
            const double prior = kDecisionDirected * gain[a] * gain[a] * previousSnr[a] +
                                 (1.0 - kDecisionDirected) * std::max(snr - 1.0, 0.0);
            gain[a] = std::max(prior / (1.0 + prior), floorNow);
            previousSnr[a] = snr;
        }
    }

    int rate;
    int size;
    int step;
    int bins;
    Fft fft;
    std::vector<double> window;
    std::vector<double> inLeft, inRight;     // the last `size` input frames once full
    std::vector<double> outLeft, outRight;   // the finished hop being played out
    std::vector<double> accumLeft, accumRight;
    std::vector<double> re, im;
    std::vector<double> power, gain, previousSnr;                // per bin
    std::vector<double> channelPower, smoothed, currentMin, ringMin; // per bin, left then right
    std::vector<double> ring;                // kSubWindows rows of 2 * bins minima
    int rover = 0;
    int ringIndex = 0;
    int subCount = 0;
    int subHops = 1;
    int validHops = 0;
    int seenHops = 0;
    double smoothing = 0.0;
    double floorGain = 1.0;
    double oversubtraction = 1.0;
    int tail = 0;
    int zeroRun = 0;
    int silentAge = 0;
};

} // namespace

std::unique_ptr<Processor> create(const AudioEffect& effect, int rate) {
    rate = std::max(8000, rate);
    if (effect.type == "eq") return std::make_unique<Equalizer>(effect, rate);
    if (effect.type == "highpass") return std::make_unique<PassFilter>(effect, rate, true);
    if (effect.type == "lowpass") return std::make_unique<PassFilter>(effect, rate, false);
    if (effect.type == "compressor") return std::make_unique<Compressor>(effect, rate);
    if (effect.type == "limiter") return std::make_unique<Limiter>(effect, rate);
    if (effect.type == "delay") return std::make_unique<Delay>(effect, rate);
    if (effect.type == "reverb") return std::make_unique<Reverb>(effect, rate);
    if (effect.type == "denoise") return std::make_unique<DeNoise>(effect, rate);
    return nullptr;
}

void Chain::configure(const std::vector<AudioEffect>& effects, int rate) {
    std::vector<AudioEffect> wanted;
    for (const AudioEffect& effect : effects) {
        if (effect.enabled && AudioEffects::find(effect.type)) wanted.push_back(effect);
    }
    if (wanted == active && rate == currentRate) return;
    // Same effect types in the same order at the same rate: new parameters
    // only, the running state stays (moving a knob doesn't click).
    const bool sameShape = rate == currentRate && wanted.size() == active.size() &&
        std::equal(wanted.begin(), wanted.end(), active.begin(), [](const AudioEffect& a, const AudioEffect& b) {
            return a.type == b.type;
        });
    if (sameShape) {
        bool updated = true;
        for (size_t i = 0; i < wanted.size() && updated; ++i) updated = processors[i]->update(wanted[i]);
        if (updated) {
            active = std::move(wanted);
            totalLatency = 0;
            for (const auto& processor : processors) totalLatency += processor->latency();
            return;
        }
    }
    processors.clear();
    for (const AudioEffect& effect : wanted) {
        if (auto processor = create(effect, rate)) processors.push_back(std::move(processor));
    }
    active = std::move(wanted);
    currentRate = rate;
    totalLatency = 0;
    for (const auto& processor : processors) totalLatency += processor->latency();
}

void Chain::process(float* stereo, int frames) {
    for (auto& processor : processors) processor->process(stereo, frames);
}

void Chain::reset() {
    for (auto& processor : processors) processor->reset();
}

bool Chain::hasTail() const {
    return std::any_of(processors.begin(), processors.end(), [](const auto& processor) { return processor->hasTail(); });
}

int Chain::warmup() const {
    int history = 0;
    for (const auto& processor : processors) history = std::max(history, processor->warmup());
    return history + totalLatency;
}

} // namespace AudioFx
