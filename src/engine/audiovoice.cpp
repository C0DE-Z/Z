#include "audiovoice.h"
#include "audiosource.h"

#include <QDebug>
#include <QString>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace {

constexpr double kPi = 3.14159265358979323846;

// Windowed sinc for the varispeed resampler: Kaiser (beta 8) over 16 zero
// crossings per side, tabulated 512 times per crossing and linearly
// interpolated. Below unit speed the kernel is full band; above it the cutoff
// drops to 1/speed (wider kernel) so speeding up does not alias.
constexpr int kSincHalfWidth = 16;
constexpr int kSincOversample = 512;
constexpr double kMinCutoff = 1.0 / 8.0; // beyond 8x the low-pass stops narrowing

double besselI0(double x) {
    double sum = 1.0;
    double term = 1.0;
    const double half = x / 2.0;
    for (int k = 1; k < 50; ++k) {
        term *= (half / k) * (half / k);
        sum += term;
        if (term < 1e-12 * sum) break;
    }
    return sum;
}

const std::vector<float>& sincTable() {
    static const std::vector<float> table = [] {
        std::vector<float> values(static_cast<size_t>(kSincHalfWidth) * kSincOversample + 2, 0.0f);
        constexpr double beta = 8.0;
        const double norm = besselI0(beta);
        for (size_t i = 0; i < values.size(); ++i) {
            const double x = static_cast<double>(i) / kSincOversample;
            const double r = x / kSincHalfWidth;
            if (r >= 1.0) continue;
            const double sinc = x == 0.0 ? 1.0 : std::sin(kPi * x) / (kPi * x);
            values[i] = static_cast<float>(sinc * besselI0(beta * std::sqrt(1.0 - r * r)) / norm);
        }
        return values;
    }();
    return table;
}

// Floor division (grid cells for negative offsets too).
inline int64_t floorDiv(int64_t value, int64_t step) {
    const int64_t q = value / step;
    return (value % step != 0 && (value < 0) != (step < 0)) ? q - 1 : q;
}

inline float sincAt(const std::vector<float>& table, double crossings) {
    const double index = std::abs(crossings) * kSincOversample;
    const int i = static_cast<int>(index);
    if (i >= kSincHalfWidth * kSincOversample) return 0.0f;
    const float f = static_cast<float>(index - i);
    return table[static_cast<size_t>(i)] + (table[static_cast<size_t>(i) + 1] - table[static_cast<size_t>(i)]) * f;
}

} // namespace

// ------------------------------------------------------------ SourceWindow

void SourceWindow::attach(AudioSourceReader* reader, int rate) {
    reader_ = reader;
    rate_ = std::max(1, rate);
    clear();
}

void SourceWindow::clear() {
    data_.clear();
    base_ = 0;
    count_ = 0;
}

const float* SourceWindow::frame(int64_t index) const {
    if (index < base_ || index >= base_ + count_) return zero_.data();
    return data_.data() + static_cast<size_t>(index - base_) * 2;
}

bool SourceWindow::ensure(int64_t first, int64_t last, bool backwards) {
    if (!reader_ || !reader_->isOpen()) return false;
    if (last < first) std::swap(first, last);
    if (last < 0) return true; // entirely before the media: silence
    first = std::max<int64_t>(0, first);
    const int64_t end = base_ + count_;
    if (count_ > 0 && first >= base_ && last < end) return true;

    const int64_t chunk = rate_ / 4;   // 250 ms per refill
    const int64_t margin = rate_ / 16; // kept behind/ahead for kernels and searches
    const auto readFrames = [&](int64_t frames) {
        if (frames <= 0) return;
        const size_t old = data_.size();
        data_.resize(old + static_cast<size_t>(frames) * 2);
        reader_->read(data_.data() + old, static_cast<int>(frames));
        count_ += frames;
    };
    if (count_ > 0 && !backwards && first >= base_ && first <= end && reader_->positionFrames() == end) {
        // Stream forwards, then drop what lies well behind the request.
        readFrames(last + 1 - end + chunk);
        const int64_t keepFrom = std::max(base_, first - margin);
        if (keepFrom > base_) {
            const size_t drop = static_cast<size_t>(keepFrom - base_) * 2;
            data_.erase(data_.begin(), data_.begin() + static_cast<std::ptrdiff_t>(drop));
            count_ -= keepFrom - base_;
            base_ = keepFrom;
        }
        return true;
    }
    // A jump: refill around the request. Backwards playback refills a chunk
    // that ends just after the request, so the following requests (earlier
    // and earlier) stay inside it.
    const int64_t span = last - first;
    const int64_t newBase = std::max<int64_t>(0, backwards ? last - span - chunk : first - margin);
    const int64_t newLast = backwards ? last + margin : last + chunk;
    data_.clear();
    count_ = 0;
    reader_->seek(static_cast<double>(newBase) / rate_);
    base_ = reader_->positionFrames();
    readFrames(newLast + 1 - base_);
    return true;
}

// ------------------------------------------------------------ WSOLA

std::array<float, WsolaStretcher::kGrain> WsolaStretcher::makeWindow() {
    // Periodic Hann: copies spaced half a grain apart sum to exactly 1.
    std::array<float, kGrain> window{};
    for (int k = 0; k < kGrain; ++k) {
        window[static_cast<size_t>(k)] = static_cast<float>(0.5 - 0.5 * std::cos(2.0 * kPi * k / kGrain));
    }
    return window;
}

void WsolaStretcher::addGrain(int64_t grainOut, double idealCenter, bool reverse, SourceWindow& source) {
    // Grains are read in playback direction: forwards from `start`, or
    // backwards from `start` for reversed clips.
    const int64_t ideal = static_cast<int64_t>(std::llround(reverse ? idealCenter + kGrain / 2.0 : idealCenter - kGrain / 2.0));
    const int direction = reverse ? -1 : 1;
    int64_t start = ideal;
    if (havePrev_) {
        // Pick the offset whose waveform best continues the previous grain over
        // the overlap: normalized cross-correlation on a mono mix, coarse
        // (every 4th offset, every 2nd sample) then refined around the best.
        const int64_t natural = prevSource_ + direction * kHop;
        const int64_t lo = std::min(ideal - kSearch, natural) - kGrain;
        const int64_t hi = std::max(ideal + kSearch, natural) + kGrain;
        source.ensure(lo, hi, reverse);
        const auto mono = [&](int64_t index) {
            const float* f = source.frame(index);
            return 0.5f * (f[0] + f[1]);
        };
        const auto score = [&](int64_t candidate) {
            double dot = 0.0;
            double energy = 1e-9;
            for (int k = 0; k < kHop; k += 2) {
                const float c = mono(candidate + direction * k);
                dot += static_cast<double>(c) * mono(natural + direction * k);
                energy += static_cast<double>(c) * c;
            }
            return dot / std::sqrt(energy);
        };
        double best = -1e300;
        int64_t bestStart = ideal;
        for (int delta = -kSearch; delta <= kSearch; delta += 4) {
            const double value = score(ideal + delta);
            if (value > best) {
                best = value;
                bestStart = ideal + delta;
            }
        }
        const int64_t coarse = bestStart;
        for (int delta = -3; delta <= 3; ++delta) {
            if (delta == 0 || std::abs(coarse + delta - ideal) > kSearch) continue;
            const double value = score(coarse + delta);
            if (value > best) {
                best = value;
                bestStart = coarse + delta;
            }
        }
        start = bestStart;
    }
    source.ensure(reverse ? start - kGrain : start, reverse ? start : start + kGrain, reverse);
    const int64_t offset = grainOut - accumStart_;
    const size_t needed = static_cast<size_t>(offset + kGrain) * 2;
    if (accum_.size() < needed) accum_.resize(needed, 0.0f);
    float* dst = accum_.data() + static_cast<size_t>(offset) * 2;
    for (int k = 0; k < kGrain; ++k) {
        const float* f = source.frame(start + direction * k);
        const float w = window_[static_cast<size_t>(k)];
        dst[k * 2] += w * f[0];
        dst[k * 2 + 1] += w * f[1];
    }
    prevSource_ = start;
    havePrev_ = true;
}

template <typename IdealSource>
void WsolaStretcher::render(int64_t outStart, int count, const IdealSource& idealSource, bool reverse,
                            SourceWindow& source, float* out, int64_t origin) {
    if (!started_ || outStart != nextOut_) {
        // (Re)start on the clip's grain grid, at least half a grain early, so
        // the first delivered frame already has two overlapping grains.
        started_ = true;
        havePrev_ = false;
        nextGrain_ = origin + floorDiv(outStart - origin, kHop) * kHop - kHop;
        accumStart_ = nextGrain_;
        accum_.assign(static_cast<size_t>(kGrain) * 4, 0.0f);
        nextOut_ = outStart;
    }
    const int64_t end = outStart + count;
    // After adding the grain that starts at g, every frame before g + hop is
    // final; keep adding until that covers the request.
    while (nextGrain_ < end) {
        addGrain(nextGrain_, idealSource(nextGrain_ + kGrain / 2), reverse, source);
        nextGrain_ += kHop;
    }
    const int64_t offset = outStart - accumStart_;
    std::memcpy(out, accum_.data() + static_cast<size_t>(offset) * 2, static_cast<size_t>(count) * 2 * sizeof(float));
    // Slide: drop delivered frames, keep the partial sums after them.
    const size_t drop = static_cast<size_t>(end - accumStart_) * 2;
    const size_t keep = accum_.size() > drop ? accum_.size() - drop : 0;
    if (keep > 0) std::memmove(accum_.data(), accum_.data() + drop, keep * sizeof(float));
    std::fill(accum_.begin() + static_cast<std::ptrdiff_t>(keep), accum_.end(), 0.0f);
    accumStart_ = end;
    nextOut_ = end;
}

// ------------------------------------------------------------ ClipVoice

ClipVoice::ClipVoice() : reader_(std::make_unique<AudioSourceReader>()) {
    scratch_.reserve(4096);
}

ClipVoice::~ClipVoice() = default;

bool ClipVoice::open(const std::string& path, int rate) {
    path_ = path;
    rate_ = rate;
    failed_ = !reader_->open(path, rate);
    window_.attach(reader_.get(), rate);
    stretcher_.reset();
    return !failed_;
}

const std::string& ClipVoice::error() const {
    return reader_->error();
}

void ClipVoice::prepare(const AudioTimelineSegment& segment) {
    if (failed_) return;
    if (segment.normalSpeed()) {
        reader_->seek(static_cast<double>(std::llround(segment.sourceStart() * rate_)) / rate_);
    } else {
        const double first = segment.sourceAt(0.0) * rate_;
        window_.ensure(static_cast<int64_t>(first) - rate_ / 8, static_cast<int64_t>(first) + rate_ / 8,
                       segment.envelope.map.reversed());
    }
    stretcher_.reset();
}

void ClipVoice::renderNormal(const AudioTimelineSegment& segment, int64_t segmentFrame0, int64_t from, int count, float* dst) {
    // Continue reading when the reader is already there; otherwise seek.
    const int64_t sourceFrame = static_cast<int64_t>(std::llround(segment.sourceStart() * rate_)) + (from - segmentFrame0);
    if (std::llabs(reader_->positionFrames() - sourceFrame) > 1) {
        reader_->seek(static_cast<double>(sourceFrame) / rate_);
    }
    reader_->read(dst, count);
}

void ClipVoice::renderVarispeed(const AudioTimelineSegment& segment, int64_t segmentFrame0, int64_t from, int count, float* dst) {
    // Exact mapped positions on a 16-frame grid that starts at the clip's
    // first frame (so the result never depends on block boundaries or on
    // where playback started), linear in between. Each grid cell filters
    // with a cutoff of 1/speed when faster than normal (anti-aliasing).
    constexpr int kStep = 16;
    const auto positionAt = [&](int64_t frame) {
        return segment.sourceAt(static_cast<double>(frame - segmentFrame0) / rate_) * rate_;
    };
    const int64_t gridFirst = segmentFrame0 + floorDiv(from - segmentFrame0, kStep) * kStep;
    const int64_t end = from + count;
    const int cells = static_cast<int>((end - gridFirst + kStep - 1) / kStep);
    gridPositions_.resize(static_cast<size_t>(cells) + 1);
    double lowest = std::numeric_limits<double>::infinity();
    double highest = -std::numeric_limits<double>::infinity();
    double fastest = 0.0;
    for (int c = 0; c <= cells; ++c) {
        const double position = positionAt(gridFirst + static_cast<int64_t>(c) * kStep);
        gridPositions_[static_cast<size_t>(c)] = position;
        lowest = std::min(lowest, position);
        highest = std::max(highest, position);
        if (c > 0) fastest = std::max(fastest, std::abs(position - gridPositions_[static_cast<size_t>(c) - 1]) / kStep);
    }
    const auto cutoffFor = [](double speed) { return std::clamp(1.0 / std::max(1.0, speed), kMinCutoff, 1.0); };
    const int widest = static_cast<int>(std::ceil(kSincHalfWidth / cutoffFor(fastest)));
    window_.ensure(static_cast<int64_t>(std::floor(lowest)) - widest - 2,
                   static_cast<int64_t>(std::ceil(highest)) + widest + 2,
                   gridPositions_.back() < gridPositions_.front());
    const std::vector<float>& table = sincTable();
    for (int i = 0; i < count; ++i) {
        const int64_t frame = from + i;
        const int64_t cell = (frame - gridFirst) / kStep;
        const double a = gridPositions_[static_cast<size_t>(cell)];
        const double b = gridPositions_[static_cast<size_t>(cell) + 1];
        const double position = a + (b - a) * (static_cast<double>((frame - gridFirst) % kStep) / kStep);
        const double cutoff = cutoffFor(std::abs(b - a) / kStep);
        const int taps = static_cast<int>(std::ceil(kSincHalfWidth / cutoff));
        const int64_t centre = static_cast<int64_t>(std::floor(position));
        const double fraction = position - static_cast<double>(centre);
        double left = 0.0;
        double right = 0.0;
        for (int k = -taps + 1; k <= taps; ++k) {
            const float h = sincAt(table, (static_cast<double>(k) - fraction) * cutoff);
            if (h == 0.0f) continue;
            const float* f = window_.frame(centre + k);
            left += static_cast<double>(f[0]) * h;
            right += static_cast<double>(f[1]) * h;
        }
        dst[i * 2] = static_cast<float>(left * cutoff);
        dst[i * 2 + 1] = static_cast<float>(right * cutoff);
    }
}

float ClipVoice::render(const AudioTimelineSegment& segment, int64_t frame0, int frames, float* out) {
    if (failed_ || frames <= 0) return 0.0f;
    const int64_t segmentFrame0 = static_cast<int64_t>(std::llround(segment.timelineStart * rate_));
    const int64_t segmentEnd = static_cast<int64_t>(std::llround((segment.timelineStart + segment.duration) * rate_));
    const int64_t from = std::max(frame0, segmentFrame0);
    const int64_t to = std::min(frame0 + frames, segmentEnd);
    if (to <= from) return 0.0f;
    const int count = static_cast<int>(to - from);
    scratch_.resize(static_cast<size_t>(count) * 2);
    float* samples = scratch_.data();
    if (segment.normalSpeed()) {
        renderNormal(segment, segmentFrame0, from, count, samples);
    } else if (segment.preservePitch) {
        stretcher_.render(from, count, [&](int64_t frame) {
            return segment.sourceAt(static_cast<double>(frame - segmentFrame0) / rate_) * rate_;
        }, segment.envelope.map.reversed(), window_, samples, segmentFrame0);
    } else {
        renderVarispeed(segment, segmentFrame0, from, count, samples);
    }

    // Gain: exact on a 16-frame grid from the clip's first frame, linear in
    // between (the envelope is smooth; this avoids zipper noise without a
    // per-sample pow/sin, and is identical however the clip is blocked).
    constexpr int kGainStep = 16;
    float peak = 0.0f;
    float* dst = out + static_cast<size_t>(from - frame0) * 2;
    const auto gainAt = [&](int64_t frame) {
        return segment.gainAt(static_cast<double>(frame - segmentFrame0) / rate_);
    };
    int64_t cellStart = segmentFrame0 + floorDiv(from - segmentFrame0, kGainStep) * kGainStep;
    double previous = gainAt(cellStart);
    double next = gainAt(cellStart + kGainStep);
    // Balance (Premiere's stereo pan), the clip's and then the track's: the
    // far side is turned down, the near side stays at unity, so centre is
    // unchanged.
    const auto balance = [](float pan, float& left, float& right) {
        pan = std::clamp(pan, -1.0f, 1.0f);
        left *= pan > 0.0f ? 1.0f - pan : 1.0f;
        right *= pan < 0.0f ? 1.0f + pan : 1.0f;
    };
    float panLeft = 1.0f;
    float panRight = 1.0f;
    balance(segment.clipPan, panLeft, panRight);
    balance(segment.trackPan, panLeft, panRight);
    const AudioChannelMode channels = segment.channels;
    for (int i = 0; i < count; ++i) {
        const int64_t frame = from + i;
        while (frame >= cellStart + kGainStep) {
            cellStart += kGainStep;
            previous = next;
            next = gainAt(cellStart + kGainStep);
        }
        const float g = static_cast<float>(previous + (next - previous) * (static_cast<double>(frame - cellStart) / kGainStep));
        float sourceLeft = samples[i * 2];
        float sourceRight = samples[i * 2 + 1];
        switch (channels) {
        case AudioChannelMode::LeftToBoth: sourceRight = sourceLeft; break;
        case AudioChannelMode::RightToBoth: sourceLeft = sourceRight; break;
        case AudioChannelMode::Swap: std::swap(sourceLeft, sourceRight); break;
        case AudioChannelMode::Mono: sourceLeft = sourceRight = 0.5f * (sourceLeft + sourceRight); break;
        case AudioChannelMode::Stereo: break;
        }
        const float left = sourceLeft * g * panLeft;
        const float right = sourceRight * g * panRight;
        dst[i * 2] += left;
        dst[i * 2 + 1] += right;
        peak = std::max(peak, std::max(std::abs(left), std::abs(right)));
    }
    return peak;
}

// ------------------------------------------------------------ AudioMixer

AudioMixer::AudioMixer(int rate) : rate_(std::max(8000, rate)) {}

AudioMixer::~AudioMixer() = default;

void AudioMixer::setRate(int rate) {
    rate = std::max(8000, rate);
    if (rate == rate_) return;
    rate_ = rate;
    voices_.clear();
    setBuses(buses_); // filters are designed for the rate
}

ClipVoice* AudioMixer::voiceFor(const AudioTimelineSegment& segment) {
    auto& voice = voices_[segment.clipId];
    if (voice && voice->path() != segment.filePath) voice.reset(); // relinked media
    if (!voice) {
        voice = std::make_unique<ClipVoice>();
        if (!voice->open(segment.filePath, rate_)) {
            // Video-only media is normal; anything else is worth a log line.
            if (voice->error() != "no audio stream") {
                qWarning() << "[Audio] Cannot play audio of" << QString::fromStdString(segment.filePath)
                           << ":" << QString::fromStdString(voice->error());
                ++failedCount_;
            }
        }
    }
    voice->lastUsed = std::chrono::steady_clock::now();
    return voice->failed() ? nullptr : voice.get();
}

void AudioMixer::setBuses(const AudioBusConfig& config) {
    buses_ = config;
    static const std::vector<AudioEffect> none;
    for (size_t t = 0; t < trackChains_.size(); ++t) {
        trackChains_[t].configure(t < config.trackEffects.size() ? config.trackEffects[t] : none, rate_);
    }
    masterChain_.configure(config.masterEffects, rate_);
}

void AudioMixer::render(const std::vector<AudioTimelineSegment>& segments, int64_t startFrame, int frames,
                        float masterGain, float* out, MixMeters* meters) {
    if (meters) *meters = MixMeters{};
    // Effect state belongs to the audio just before this block: after a
    // jump (seek, re-render), or when a chain's delay changed (an effect
    // added or removed), it starts fresh, primed with the audio before it.
    const auto latency = latencies();
    if (startFrame != expectedFrame_ || latency != primedLatency_) {
        for (auto& chain : trackChains_) chain.reset();
        masterChain_.reset();
        primedLatency_ = latency;
        preroll(segments, startFrame);
    }
    expectedFrame_ = startFrame + frames;
    mix(segments, startFrame, frames, out, meters, nullptr, true);
    float peakLeft = 0.0f;
    float peakRight = 0.0f;
    for (int i = 0; i < frames; ++i) {
        float& left = out[i * 2];
        float& right = out[i * 2 + 1];
        left *= masterGain;
        right *= masterGain;
        peakLeft = std::max(peakLeft, std::abs(left));
        peakRight = std::max(peakRight, std::abs(right));
    }
    if (meters) {
        meters->master[0] = peakLeft;
        meters->master[1] = peakRight;
        meters->clipped = peakLeft >= 1.0f || peakRight >= 1.0f;
    }
}

std::array<int, kMeterTracks + 1> AudioMixer::latencies() const {
    std::array<int, kMeterTracks + 1> result{};
    for (size_t t = 0; t < trackChains_.size(); ++t) result[t] = trackChains_[t].latency();
    result[kMeterTracks] = masterChain_.latency();
    return result;
}

// Latency compensation. The master chain's output at internal frame p is
// timeline frame p; its input, the sum of the tracks, must then be timeline
// p + Lm (Lm: the master chain's delay). A track's chain output must be that
// frame too, so its clips are rendered at p + Lm + Lt (Lt: the track
// chain's delay). Without delaying effects both are 0 and p is the timeline.
void AudioMixer::mix(const std::vector<AudioTimelineSegment>& segments, int64_t position, int frames, float* out,
                     MixMeters* meters, const int64_t* activeFrom, bool runMaster) {
    std::fill(out, out + static_cast<size_t>(frames) * 2, 0.0f);
    const int masterLatency = masterChain_.latency();
    std::array<int64_t, kMeterTracks + 1> offset{};
    int64_t furthest = masterLatency;
    for (size_t slot = 0; slot < offset.size(); ++slot) {
        offset[slot] = masterLatency + (slot < trackChains_.size() ? trackChains_[slot].latency() : 0);
        furthest = std::max(furthest, offset[slot]);
    }
    const auto active = [&](size_t slot) { return !activeFrom || position >= activeFrom[slot]; };
    const double lastStart = static_cast<double>(position + frames + furthest) / rate_;
    // Voices add into their track's buffer first so track meters measure the
    // track's sum (overlaps included), then tracks are added together.
    trackUsed_.fill(false);
    for (const AudioTimelineSegment& segment : segments) {
        if (segment.timelineStart >= lastStart) break; // sorted by start
        const size_t slot = segment.trackIndex >= 0 && segment.trackIndex < kMeterTracks
            ? static_cast<size_t>(segment.trackIndex) : static_cast<size_t>(kMeterTracks);
        if (!active(slot)) continue;
        const int64_t from = position + offset[slot];
        const double blockStart = static_cast<double>(from) / rate_;
        const double blockEnd = static_cast<double>(from + frames) / rate_;
        if (segment.timelineStart >= blockEnd || segment.timelineStart + segment.duration <= blockStart) continue;
        ClipVoice* voice = voiceFor(segment);
        if (!voice) continue;
        if (!trackUsed_[slot]) {
            trackMix_[slot].assign(static_cast<size_t>(frames) * 2, 0.0f);
            trackUsed_[slot] = true;
        }
        voice->render(segment, from, frames, trackMix_[slot].data());
    }
    // Track effects on each track's sum (a delay keeps echoing after its
    // clips end, so tracks with a tail are processed while silent too).
    for (size_t t = 0; t < trackChains_.size(); ++t) {
        AudioFx::Chain& chain = trackChains_[t];
        if (chain.empty() || !active(t)) continue;
        if (!trackUsed_[t]) {
            if (!chain.hasTail()) continue;
            trackMix_[t].assign(static_cast<size_t>(frames) * 2, 0.0f);
            trackUsed_[t] = true;
        }
        chain.process(trackMix_[t].data(), frames);
    }
    for (size_t t = 0; t < trackMix_.size(); ++t) {
        if (!trackUsed_[t]) continue;
        const std::vector<float>& mixed = trackMix_[t];
        float peak = 0.0f;
        for (size_t i = 0; i < static_cast<size_t>(frames) * 2; ++i) {
            out[i] += mixed[i];
            peak = std::max(peak, std::abs(mixed[i]));
        }
        if (meters && t < static_cast<size_t>(kMeterTracks)) meters->track[t] = peak;
    }
    if (runMaster && !masterChain_.empty()) masterChain_.process(out, frames);
}

// Each chain starts early enough to have its latency filled and its warm-up
// heard by the start frame: the master Lm + Wm before it, a track's chain
// another Lt + Wt before that (W: warm-up). Tracks join (and their voices
// start) at their own frame, so a track without effects is not rendered
// longer than the master needs.
void AudioMixer::preroll(const std::vector<AudioTimelineSegment>& segments, int64_t startFrame) {
    const int64_t masterFrom = startFrame - (masterChain_.empty() ? 0 : masterChain_.warmup());
    std::array<int64_t, kMeterTracks + 1> from;
    from.fill(masterFrom);
    int64_t earliest = masterFrom;
    for (size_t t = 0; t < trackChains_.size(); ++t) {
        if (trackChains_[t].empty()) continue;
        from[t] = masterFrom - trackChains_[t].warmup();
        earliest = std::min(earliest, from[t]);
    }
    if (earliest >= startFrame) return;
    constexpr int kChunk = 4096;
    prerollMix_.resize(static_cast<size_t>(kChunk) * 2);
    for (int64_t position = earliest; position < startFrame;) {
        // Chunks end where a track or the master joins, so each starts exactly.
        int64_t next = std::min<int64_t>(startFrame, position + kChunk);
        for (const int64_t joins : from) {
            if (joins > position && joins < next) next = joins;
        }
        mix(segments, position, static_cast<int>(next - position), prerollMix_.data(), nullptr, from.data(),
            position >= masterFrom);
        position = next;
    }
}

void AudioMixer::prefetch(const std::vector<AudioTimelineSegment>& segments, int64_t startFrame, double seconds) {
    const double now = static_cast<double>(startFrame) / rate_;
    for (const AudioTimelineSegment& segment : segments) {
        if (segment.timelineStart > now + seconds) break;
        if (segment.timelineStart <= now) continue;
        if (voices_.count(segment.clipId)) continue;
        if (ClipVoice* voice = voiceFor(segment)) voice->prepare(segment);
        return; // one per call keeps each block's work small
    }
}

void AudioMixer::prune(const std::vector<AudioTimelineSegment>& segments) {
    const auto now = std::chrono::steady_clock::now();
    for (auto it = voices_.begin(); it != voices_.end();) {
        const bool inTimeline = std::any_of(segments.begin(), segments.end(), [&](const AudioTimelineSegment& s) {
            return s.clipId == it->first;
        });
        if (!inTimeline || now - it->second->lastUsed > std::chrono::seconds(30)) {
            it = voices_.erase(it);
        } else {
            ++it;
        }
    }
    // Forget failures of removed clips; a relinked file is retried on next use.
    failedCount_ = static_cast<int>(std::count_if(voices_.begin(), voices_.end(), [](const auto& entry) {
        return entry.second->failed() && entry.second->error() != "no audio stream";
    }));
}

// ------------------------------------------------------------ Export

bool renderSoundtrack(const std::vector<AudioTimelineSegment>& segments, int rate, int64_t frames, float masterGain,
                      const std::function<bool(const float*, int)>& sink, const AudioBusConfig* buses) {
    std::vector<AudioTimelineSegment> sorted = segments;
    std::stable_sort(sorted.begin(), sorted.end(), [](const AudioTimelineSegment& a, const AudioTimelineSegment& b) {
        return a.timelineStart < b.timelineStart;
    });
    AudioMixer mixer(rate);
    if (buses) mixer.setBuses(*buses);
    constexpr int kExportBlock = 4096; // results do not depend on the block size (clip-relative grids)
    std::vector<float> block(static_cast<size_t>(kExportBlock) * 2);
    for (int64_t done = 0; done < frames; done += kExportBlock) {
        const int count = static_cast<int>(std::min<int64_t>(kExportBlock, frames - done));
        mixer.render(sorted, done, count, masterGain, block.data());
        if (!sink(block.data(), count)) return false;
    }
    return true;
}
