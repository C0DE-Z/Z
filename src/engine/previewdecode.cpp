#include "videoengine.h"

#include <algorithm>
#include <chrono>
#include <QDebug>

struct VideoEngine::PreviewBatch {
    uint64_t serial = 0;
    uint64_t epoch = 0;
    std::vector<FrameKey> sources;
    std::vector<std::shared_ptr<const DecodedVideoFrame>> results;
    std::vector<size_t> misses;
    std::atomic<size_t> next{0};
    std::atomic<size_t> remaining{0};
};

VideoEngine::VideoEngine() {
    previewWorkers.setMaxThreadCount(3);
}

void VideoEngine::cancelPreview() {
    std::lock_guard lock(previewMutex);
    if (!previewBatch) return;
    ++previewSerial;
    if (previewBatch->remaining) ++previewCancelled;
    previewWorkers.clear();
    previewBatch.reset();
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
            previewBatch ? previewBatch->remaining.load() : 0};
}

VideoEngine::PreviewState VideoEngine::requestPreview(const std::vector<FrameKey>& sources,
                                                       PreviewFrames& frames, std::string& failedSource) {
    std::lock_guard lock(previewMutex);
    frames.clear();
    failedSource.clear();
    const auto epoch = currentCacheEpoch();
    if (!previewBatch || previewBatch->epoch != epoch || previewBatch->sources != sources) {
        const auto serial = ++previewSerial;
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
        for (size_t i = 0; i < sources.size(); ++i) {
            const auto& [id, time] = sources[i];
            batch->results[i] = tryGetCachedFramePtr(id, time);
            if (!batch->results[i]) batch->misses.push_back(i);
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
        const size_t i = batch->misses[next];
        const auto& [id, time] = batch->sources[i];
        std::shared_ptr<VideoDecoder> decoder;
        {
            std::lock_guard lock(engineMutex);
            decoder = decoderForClipLocked(id, true);
            if (!decoder) decoder = decoderForClipLocked(id, false);
        }
        if (decoder && !cancelled()) {
            const auto started = std::chrono::steady_clock::now();
            auto frame = std::make_shared<DecodedVideoFrame>();
            if (decoder->decodeFrameAt(time, *frame, cancelled) && !cancelled() &&
                frame->width > 0 && frame->height > 0 && !frame->rgbData.empty()) {
                attachDatamoshBase(id, time, *frame, true);
                addToCache(id, time, frame, batch->epoch, time, true);
                batch->results[i] = std::move(frame);
                ++previewDecoded;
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
