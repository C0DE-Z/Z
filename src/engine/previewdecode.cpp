#include "videoengine.h"

#include <algorithm>
#include <chrono>
#include <QDebug>

struct VideoEngine::PreviewBatch {
    // One cursor per additional visible position of a source. Consecutive
    // batches share only the lanes still needed for this overlap, never an
    // entire previous batch or its pictures. Limit extra FFmpeg buffers.
    static constexpr size_t maxShadows = 3;
    using LaneKey = std::pair<std::string, size_t>;
    struct Shadow {
        std::mutex mutex;
        std::unique_ptr<VideoDecoder> reader;
        std::unique_ptr<DecodedVideoFrame> primed;
        double primedTime = 0.0;
        bool failed = false;

        bool decode(VideoEngine& engine, const VideoDecoder& original, double time,
                    DecodedVideoFrame& frame, const std::function<bool()>& cancelled, bool warmup = false) {
            // A superseded scrub can still be opening this same reader. Only
            // workers take this lock; the GUI never waits for FFmpeg to open.
            std::lock_guard lock(mutex);
            // The live worker may have reached this lane before the warmup.
            if (cancelled() || failed || (warmup && reader)) return false;
            if (primed) {
                auto picture = std::move(primed);
                if (time == primedTime) {
                    frame = std::move(*picture);
                    ++engine.shadowWarmHits;
                    return true;
                }
            }
            if (!reader) {
                reader = original.openPreviewShadow();
                if (reader) ++engine.shadowOpens;
            }
            if (cancelled()) return false;
            if (reader && reader->decodeFrameAt(time, frame, cancelled) &&
                frame.width > 0 && frame.height > 0 && !frame.rgbData.empty()) {
                if (warmup) {
                    primedTime = time;
                    primed = std::make_unique<DecodedVideoFrame>(std::move(frame));
                }
                return true;
            }
            if (!cancelled()) {
                // Retry through the original reader, not a new open per frame.
                failed = true;
                reader.reset();
            }
            return false;
        }
    };
    struct Miss {
        size_t index;
        std::shared_ptr<Shadow> shadow;
    };
    std::map<LaneKey, std::shared_ptr<Shadow>> shadows;
    uint64_t serial = 0;
    uint64_t epoch = 0;
    std::vector<FrameKey> sources;
    std::vector<std::shared_ptr<const DecodedVideoFrame>> results;
    std::vector<Miss> misses;
    std::atomic<size_t> next{0};
    std::atomic<size_t> remaining{0};
};

// Only one of the forward cursor's warmup and a live preview batch owns
// the lane. A matching batch takes it over without cancelling its first seek.
struct VideoEngine::ShadowWarmup {
    FrameKey target;
    uint64_t epoch;
    std::shared_ptr<PreviewBatch::Shadow> lane = std::make_shared<PreviewBatch::Shadow>();
};

bool VideoEngine::allowsShadowLocked(const std::string& id, const VideoDecoder& decoder) const {
    // A plain reader cannot reproduce packet effects or decoder history.
    return decoder.canUseAsyncFrameCache() &&
           !(datamoshActive.contains(id) && datamoshActive.at(id)) &&
           !(captureBaseClips.contains(id) && captureBaseClips.at(id));
}

void VideoEngine::primePreviewShadow(const FrameKey& target) {
    std::lock_guard lock(previewMutex);
    const auto epoch = currentCacheEpoch();
    if (shadowWarmup && shadowWarmup->epoch == epoch && shadowWarmup->target == target) return;
    cancelPreviewLocked();
    const auto& [id, time] = target;
    if (id.empty() || tryGetCachedFramePtr(id, time)) return;
    std::shared_ptr<VideoDecoder> decoder;
    {
        std::lock_guard engineLock(engineMutex);
        decoder = decoderForClipLocked(id, true);
        if (!decoder) decoder = decoderForClipLocked(id, false);
        if (!decoder || !allowsShadowLocked(id, *decoder)) return;
    }
    shadowWarmup = std::make_shared<ShadowWarmup>(target, epoch);
    const auto serial = ++previewSerial;
    previewWorkers.start([this, job = shadowWarmup, decoder, serial] {
        const auto cancelled = [&] {
            return previewSerial.load(std::memory_order_relaxed) != serial || currentCacheEpoch() != job->epoch;
        };
        DecodedVideoFrame frame;
        job->lane->decode(*this, *decoder, job->target.second, frame, cancelled, true);
    });
}

void VideoEngine::cancelShadowWarmup() {
    std::lock_guard lock(previewMutex);
    if (shadowWarmup) cancelPreviewLocked();
}

VideoEngine::VideoEngine() {
    previewWorkers.setMaxThreadCount(3);
}

void VideoEngine::cancelPreview() {
    std::lock_guard lock(previewMutex);
    cancelPreviewLocked();
}

void VideoEngine::cancelPreviewLocked() {
    if (!previewBatch && !shadowWarmup) return;
    ++previewSerial;
    if (previewBatch && previewBatch->remaining) ++previewCancelled;
    previewWorkers.clear();
    previewBatch.reset();
    shadowWarmup.reset();
}

void VideoEngine::suspendPreviewWork() {
    if (isExportPrefetchEnabled()) return;
    cancelPreview();
    stopPreviewCursor();
}

void VideoEngine::stopPreviewCursor() {
    std::lock_guard lock(workerMutex);
    ++workerGeneration;
    workerHasRequest = false;
    workerClipId.clear();
    workerCv.notify_one();
}

VideoEngine::PreviewMetrics VideoEngine::previewMetrics() const {
    std::lock_guard lock(previewMutex);
    return {previewHits, previewMisses, previewCancelled, previewDecoded, previewDecodeUs,
            previewBatch ? previewBatch->remaining.load() : 0,
            shadowOpens, shadowDecoded, shadowFallbacks, previewBatch ? previewBatch->shadows.size() : 0,
            shadowWarmHits, bool(shadowWarmup)};
}

VideoEngine::PreviewState VideoEngine::requestPreview(const std::vector<FrameKey>& sources,
                                                       PreviewFrames& frames, std::string& failedSource) {
    std::lock_guard lock(previewMutex);
    frames.clear();
    failedSource.clear();
    const auto epoch = currentCacheEpoch();
    if (!previewBatch || previewBatch->epoch != epoch || previewBatch->sources != sources) {
        auto warm = std::move(shadowWarmup);
        const bool promote = warm && warm->epoch == epoch && sources.size() == 2 &&
            sources.front() == warm->target && sources.back().first == warm->target.first;
        const auto serial = promote ? previewSerial.load() : ++previewSerial;
        if (previewBatch && previewBatch->remaining) {
            ++previewCancelled;
            previewWorkers.clear();
        }
        if (!previewBatch) {
            // Retire the forward-only cursor while several source clocks share the cache.
            stopPreviewCursor();
        }
        auto batch = std::make_shared<PreviewBatch>();
        batch->serial = serial;
        batch->epoch = epoch;
        batch->sources = sources;
        batch->results.resize(sources.size());
        // The compositor lists distinct (media, time) requests front to
        // back. Keep the back layer on its original cursor. Assign the
        // other positions BEFORE cache lookup: a hit on one layer must not
        // move a different layer onto that cursor for a single frame.
        std::map<std::string, size_t> remaining;
        if (sources.size() > 1) {
            for (const auto& key : sources) ++remaining[key.first];
        }
        for (size_t i = 0; i < sources.size(); ++i) {
            const auto& [id, time] = sources[i];
            const size_t ordinal = sources.size() > 1 ? --remaining.at(id) : 0;
            std::shared_ptr<PreviewBatch::Shadow> shadow;
            if (ordinal && batch->shadows.size() < PreviewBatch::maxShadows) {
                const PreviewBatch::LaneKey key{id, ordinal};
                if (promote) shadow = warm->lane;
                if (previewBatch && previewBatch->epoch == epoch) {
                    const auto it = previewBatch->shadows.find(key);
                    if (it != previewBatch->shadows.end()) shadow = it->second;
                }
                if (!shadow) shadow = std::make_shared<PreviewBatch::Shadow>();
                batch->shadows.emplace(key, shadow);
            }
            batch->results[i] = tryGetCachedFramePtr(id, time);
            if (!batch->results[i]) batch->misses.push_back({i, std::move(shadow)});
        }
        previewHits += sources.size() - batch->misses.size();
        previewMisses += batch->misses.size();
        previewBatch = batch;
        batch->remaining = batch->misses.size();
        const size_t workers = std::min<size_t>(previewWorkers.maxThreadCount(), batch->misses.size());
        for (size_t i = 0; i < workers; ++i) {
            previewWorkers.start([this, batch] { decodePreview(batch); });
        }
    }
    const auto& batch = *previewBatch;
    if (batch.remaining.load(std::memory_order_acquire)) return PreviewState::Pending;
    for (size_t i = 0; i < sources.size(); ++i) {
        if (!batch.results[i]) {
            failedSource = sources[i].first;
            frames.clear();
            return PreviewState::Failed;
        }
        frames.emplace(sources[i], batch.results[i]);
    }
    return PreviewState::Ready;
}

void VideoEngine::decodePreview(const std::shared_ptr<PreviewBatch>& batch) {
    const auto cancelled = [&] {
        return previewSerial.load(std::memory_order_relaxed) != batch->serial || currentCacheEpoch() != batch->epoch;
    };
    while (previewSerial == batch->serial) {
        const size_t next = batch->next.fetch_add(1);
        if (next >= batch->misses.size()) return;
        const auto& miss = batch->misses[next];
        const auto i = miss.index;
        const auto& [id, time] = batch->sources[i];
        std::shared_ptr<VideoDecoder> decoder;
        auto shadow = miss.shadow;
        {
            std::lock_guard lock(engineMutex);
            decoder = decoderForClipLocked(id, true);
            if (!decoder) decoder = decoderForClipLocked(id, false);
            if (shadow && (!decoder || !allowsShadowLocked(id, *decoder))) shadow.reset();
        }
        if (decoder && !cancelled()) {
            const auto started = std::chrono::steady_clock::now();
            auto frame = std::make_shared<DecodedVideoFrame>();
            const bool fromShadow = shadow && shadow->decode(*this, *decoder, time, *frame, cancelled);
            if (shadow && !fromShadow && !cancelled()) {
                ++shadowFallbacks;
                *frame = {};
            }
            bool decoded = fromShadow;
            if (!decoded && !cancelled()) decoded = decoder->decodeFrameAt(time, *frame, cancelled);
            if (decoded && !cancelled() && frame->width > 0 && frame->height > 0 && !frame->rgbData.empty()) {
                attachDatamoshBase(id, time, *frame, true);
                addToCache(id, time, frame, batch->epoch, time, true);
                batch->results[i] = std::move(frame);
                ++previewDecoded;
                if (fromShadow) ++shadowDecoded;
            }
            previewDecodeUs += std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - started).count();
        }
        // Each worker owns its slot. Only publish after all results are visible.
        if (batch->remaining.fetch_sub(1, std::memory_order_acq_rel) == 1 && previewSerial == batch->serial) {
            std::lock_guard lock(listenerMutex);
            if (frameReadyListener) frameReadyListener({}, 0.0);
        }
    }
}
