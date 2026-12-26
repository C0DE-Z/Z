#include "videoengine.h"
#include <cmath>
#include "engine/framepool.h"
#include <QString>
#include <map>
#include <algorithm>
#include <QDebug>

namespace {
constexpr size_t kWarmSources = 4;

// hand the pixels back once the cache held the last reference
void recycle(std::shared_ptr<DecodedVideoFrame>& frame) {
    if (frame && frame.use_count() == 1) FramePool::release(std::move(frame->rgbData));
}
}

VideoEngine::~VideoEngine() {
    stopWorkers();
}

void VideoEngine::stopWorkers() {
    cancelPreview();
    previewWorkers.waitForDone();
    {
        std::lock_guard<std::mutex> lock(workerMutex);
        workerStop = true;
        workerHasRequest = false;
    }
    workerCv.notify_all();
    if (workerThread.joinable()) {
        workerThread.join();
    }
    std::deque<std::shared_ptr<VideoDecoder>> unwarmed;
    {
        std::lock_guard<std::mutex> lock(warmMutex);
        warmStop = true;
        unwarmed.swap(warmQueue);
    }
    warmCv.notify_all();
    if (warmThread.joinable()) warmThread.join();
}

void VideoEngine::shutdown() {
    clear();
    stopWorkers();
    // the worker can hold the last reference to a decoder until it stops
    clear();
}

void VideoEngine::setAsyncDecodeEnabled(bool enabled) {
    cancelPreview();
    std::lock_guard<std::mutex> lock(workerMutex);
    asyncDecodeEnabled = enabled;
    ++workerGeneration;
    workerHasRequest = false;
    workerPlayheadTimestamp = 0.0;
    workerNextDecodeTime = 0.0;
    workerCv.notify_all();
}

bool VideoEngine::isAsyncDecodeEnabled() const {
    std::lock_guard<std::mutex> lock(workerMutex);
    return asyncDecodeEnabled;
}

bool VideoEngine::isClipCacheable(const std::string& clipId) const {
    std::lock_guard<std::mutex> lock(engineMutex);
    const auto decoder = decoderForClipLocked(clipId, false);
    if (!decoder) return true; // unknown clip: assume cacheable, avoid silent freeze
    return decoder->canUseAsyncFrameCache();
}

void VideoEngine::requestFrameAsync(const std::string& clipId, double timestamp) {
    {
        std::lock_guard<std::mutex> engineLock(engineMutex);
        const auto decoder = decoderForClipLocked(clipId, true);
        if (!decoder || !decoder->canUseAsyncFrameCache()) {
            return;
        }
        if (decoder->isStill()) timestamp = 0.0;
    }

    std::lock_guard<std::mutex> lock(workerMutex);
    if (!asyncDecodeEnabled) {
        return;
    }

    if (!workerThread.joinable()) {
        workerThread = std::thread(&VideoEngine::workerLoop, this);
    }

    const bool clipChanged = (workerClipId != clipId);
    const bool timeJumped = (timestamp < workerPlayheadTimestamp - 0.08) || (timestamp > workerPlayheadTimestamp + 0.6);

    if (clipChanged || timeJumped) {
        workerClipId = clipId;
        workerPlayheadTimestamp = timestamp;
        workerNextDecodeTime = timestamp;
        ++workerGeneration;
        workerHasRequest = true;
        workerCv.notify_one();
    } else {
        workerPlayheadTimestamp = timestamp;
        // if worker has fallen behind or is close to playhead, wake it to continue buffering
        if (workerNextDecodeTime < timestamp + 0.8) {
            workerHasRequest = true;
            workerCv.notify_one();
        }
    }
}

bool VideoEngine::cacheEntryCovers(const CacheEntry& entry, const std::string& clipId,
                                   double timestamp, double frameDuration) {
    if (entry.clipId != clipId || !entry.frame) return false;
    // same half-millisecond slack the decoder uses for its own frame choice
    constexpr double kSlack = 0.0005;
    const double pts = entry.frame->timestamp;
    if (entry.frame->presentationEnd > pts) {
        return timestamp >= pts - 1e-9 && timestamp < entry.frame->presentationEnd - 1e-9;
    }
    return timestamp >= pts - kSlack && timestamp < pts + frameDuration - kSlack;
}

void VideoEngine::restartWorkerLocked() {
    ++workerGeneration;
    workerNextDecodeTime = workerPlayheadTimestamp;
    workerHasRequest = !workerClipId.empty();
    workerCv.notify_one();
}

std::shared_ptr<const DecodedVideoFrame> VideoEngine::tryGetCachedFramePtr(const std::string& clipId, double timestamp) {
    double frameDuration = 0.0;
    {
        std::lock_guard<std::mutex> lock(engineMutex);
        const auto decoder = decoderForClipLocked(clipId, false);
        if (decoder && !decoder->canUseAsyncFrameCache()) return nullptr;
        frameDuration = decoder && decoder->getFps() > 0.0 ? 1.0 / decoder->getFps() : 1.0 / 30.0;
        if (decoder && decoder->isStill()) timestamp = 0.0;
    }
    std::lock_guard<std::mutex> lock(cacheMutex);
    for (const auto& entry : frameCache) {
        if (cacheEntryCovers(entry, clipId, timestamp, frameDuration)) {
            return entry.frame;
        }
    }
    return nullptr;
}

std::shared_ptr<const DecodedVideoFrame> VideoEngine::tryGetCachedFrameAtOrBefore(const std::string& clipId, double timestamp, double maxAgeSeconds) {
    {
        std::lock_guard<std::mutex> lock(engineMutex);
        const auto decoder = decoderForClipLocked(clipId, false);
        if (decoder && !decoder->canUseAsyncFrameCache()) return nullptr;
        if (decoder && decoder->isStill()) timestamp = 0.0;
    }
    std::lock_guard<std::mutex> lock(cacheMutex);
    std::shared_ptr<const DecodedVideoFrame> best;
    double bestPts = -std::numeric_limits<double>::infinity();
    for (const auto& entry : frameCache) {
        if (entry.clipId != clipId || !entry.frame) continue;
        const double pts = entry.frame->timestamp;
        if (pts <= timestamp + 0.0005 && timestamp - pts <= maxAgeSeconds && pts > bestPts) {
            bestPts = pts;
            best = entry.frame;
        }
    }
    return best;
}

bool VideoEngine::loadVideo(const std::string& clipId, const std::string& filePath, const std::string& datamoshProxyPath) {
    auto prepared = prepareVideo(filePath, datamoshProxyPath);
    if (!prepared.main) return false;
    const auto main = prepared.main;
    const auto async = prepared.async;
    // whoever opens a project draws its first picture as soon as this returns,
    // so the sources that warm up are ready by then instead of some time after
    if (installVideo(clipId, std::move(prepared))) {
        main->warm();
        if (async) async->warm();
    }
    return true;
}

VideoEngine::PreparedVideo VideoEngine::prepareVideo(const std::string& filePath, const std::string& datamoshProxyPath) {
    // every cursor starts asleep: a probe reads the file once, and nothing holds a codec
    // or its threads until that cursor decodes its first frame
    const auto probe = [](const std::string& path, bool hardware) {
        auto decoder = std::make_shared<VideoDecoder>();
        return decoder->probeFile(path, hardware) ? decoder : nullptr;
    };
    PreparedVideo result;
    result.main = probe(filePath, true);
    if (!result.main) return result;
    result.async = result.main->cloneAsleep(true);
    // the probe already looked at the stream. asking the importer would open the file a second time
    const bool direct = result.main->allowsPacketEdits() &&
        QString::fromStdString(filePath).endsWith(QLatin1String(".mp4"), Qt::CaseInsensitive);
    const auto& packetSource = direct ? filePath : datamoshProxyPath;
    if (!packetSource.empty()) {
        result.packets = direct ? result.main->cloneAsleep(false) : probe(packetSource, false);
        if (result.packets) result.asyncPackets = result.packets->cloneAsleep(false);
        else qWarning() << "Datamosh packet source could not be opened for" << QString::fromStdString(filePath);
    }
    return result;
}

bool VideoEngine::installVideo(const std::string& clipId, PreparedVideo video) {
    if (!video.main) return false;
    std::shared_ptr<VideoDecoder> warmMain, warmAsync;
    {
        std::lock_guard<std::mutex> lock(engineMutex);
        for (const auto& decoder : {video.main, video.async, video.packets, video.asyncPackets}) {
            if (decoder) decoder->setPlaybackQuality(playbackQualityFactor);
        }
        // a small project gets its sources open before the first frame is asked for.
        // past that everything stays asleep until touched, or 100 sources means 1600 threads
        if (decoders.size() < kWarmSources || decoders.contains(clipId)) {
            warmMain = video.main;
            warmAsync = video.async;
        }
        decoders[clipId] = std::move(video.main);
        if (video.async) asyncDecoders[clipId] = std::move(video.async);
        else asyncDecoders.erase(clipId);
        datamoshDecoders.erase(clipId);
        asyncDatamoshDecoders.erase(clipId);
        datamoshActive[clipId] = false;
        // new decoders start with default effect state: forget what was
        // applied to the previous ones, or the setters would skip them
        datamoshSettings.erase(clipId);
        smearSettings.erase(clipId);
        captureBaseClips.erase(clipId);
        if (video.packets) {
            datamoshDecoders[clipId] = std::move(video.packets);
            if (video.asyncPackets) asyncDatamoshDecoders[clipId] = std::move(video.asyncPackets);
        }
    }
    invalidateCacheForClip(clipId);
    if (!warmMain) return false;
    // not a qt pool: this runs on whatever thread loads the project
    std::lock_guard<std::mutex> lock(warmMutex);
    if (warmStop) return false;
    warmQueue.push_back(std::move(warmMain));
    if (warmAsync) warmQueue.push_back(std::move(warmAsync));
    if (!warmThread.joinable()) warmThread = std::thread([this] { warmLoop(); });
    warmCv.notify_one();
    return true;
}

void VideoEngine::warmLoop() {
    for (;;) {
        std::shared_ptr<VideoDecoder> decoder;
        {
            std::unique_lock<std::mutex> lock(warmMutex);
            warmCv.wait(lock, [this] { return warmStop || !warmQueue.empty(); });
            if (warmStop) return;
            decoder = std::move(warmQueue.front());
            warmQueue.pop_front();
        }
        decoder->warm();
    }
}

size_t VideoEngine::sleepIdleDecoders(int idleMs) {
    const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    std::vector<std::shared_ptr<VideoDecoder>> idle;
    {
        std::lock_guard<std::mutex> lock(engineMutex);
        for (const auto* group : {&decoders, &asyncDecoders, &datamoshDecoders, &asyncDatamoshDecoders}) {
            for (const auto& entry : *group) {
                if (entry.second->isAwake() && now - entry.second->lastUsedMs() >= idleMs) idle.push_back(entry.second);
            }
        }
    }
    // freeing a codec joins its threads, so that happens with the engine unlocked
    for (const auto& decoder : idle) decoder->sleep(idleMs);
    return idle.size();
}

void VideoEngine::keepAwake(const std::vector<std::string>& ids) {
    std::lock_guard<std::mutex> lock(engineMutex);
    for (const auto* group : {&decoders, &asyncDecoders, &datamoshDecoders, &asyncDatamoshDecoders}) {
        for (const auto& id : ids) {
            if (const auto found = group->find(id); found != group->end()) found->second->markUsed();
        }
    }
}

size_t VideoEngine::awakeDecoderCount() const {
    std::lock_guard<std::mutex> lock(engineMutex);
    size_t awake = 0;
    for (const auto* group : {&decoders, &asyncDecoders, &datamoshDecoders, &asyncDatamoshDecoders}) {
        for (const auto& entry : *group) awake += entry.second->isAwake() ? 1 : 0;
    }
    return awake;
}

bool VideoEngine::hasDatamoshPacketSource(const std::string& clipId) const {
    std::lock_guard<std::mutex> lock(engineMutex);
    return datamoshDecoders.contains(clipId);
}

bool VideoEngine::getFrame(const std::string& clipId, double timestamp, DecodedVideoFrame& outFrame) {
    const auto frame = getFramePtr(clipId, timestamp);
    if (!frame) return false;
    outFrame = *frame;
    return true;
}

std::shared_ptr<const DecodedVideoFrame> VideoEngine::getFramePtr(const std::string& clipId, double timestamp) {
    const uint64_t epoch = currentCacheEpoch();
    std::shared_ptr<VideoDecoder> decoder;
    {
        std::lock_guard<std::mutex> lock(engineMutex);
        decoder = decoderForClipLocked(clipId, false);
        if (!decoder) {
            return nullptr;
        }
    }
    if (decoder->isStill()) timestamp = 0.0;

    if (auto cached = tryGetCachedFramePtr(clipId, timestamp)) return cached;
    auto frame = std::make_shared<DecodedVideoFrame>();
    if (!decoder->decodeFrameAt(timestamp, *frame)) return nullptr;
    attachDatamoshBase(clipId, timestamp, *frame, false);
    if (decoder->canUseAsyncFrameCache()) {
        addToCache(clipId, timestamp, frame, epoch);
    }
    return frame;
}

std::shared_ptr<const DecodedVideoFrame> VideoEngine::waitForFrame(const std::string& clipId, double timestamp,
                                                                   int timeoutMs) {
    double frameDuration = 1.0 / 30.0;
    {
        std::lock_guard<std::mutex> lock(engineMutex);
        const auto decoder = decoderForClipLocked(clipId, true);
        if (!decoder || !decoder->canUseAsyncFrameCache()) return nullptr;
        if (decoder->isStill()) timestamp = 0.0;
        if (decoder->getFps() > 0.0) frameDuration = 1.0 / decoder->getFps();
        // the worker stops at the duration in the header, which can be short of the last frames
        const double duration = decoder->getDuration();
        if (duration > 0.0 && timestamp >= duration - frameDuration) return nullptr;
    }
    if (!isAsyncDecodeEnabled()) return nullptr;
    requestFrameAsync(clipId, timestamp);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    std::unique_lock<std::mutex> lock(cacheMutex);
    // after a timeout the worker gets a rest, so a source it cant keep up with costs one wait, not one per frame
    if (waitBackoff > 0) {
        --waitBackoff;
        return nullptr;
    }
    const uint64_t stalls = workerStalls;
    for (;;) {
        for (const auto& entry : frameCache) {
            if (cacheEntryCovers(entry, clipId, timestamp, frameDuration)) return entry.frame;
        }
        // end of stream or a decode error: the caller's own decoder gets to try
        if (workerStalls != stalls) return nullptr;
        if (cacheCv.wait_until(lock, deadline) == std::cv_status::timeout) {
            waitBackoff = 48;
            return nullptr;
        }
    }
}

bool VideoEngine::canDecodeWithoutSeek(const std::string& clipId, double timestamp) {
    std::shared_ptr<VideoDecoder> decoder;
    {
        std::lock_guard<std::mutex> lock(engineMutex);
        decoder = decoderForClipLocked(clipId, false);
    }
    return decoder && decoder->canDecodeWithoutSeek(timestamp);
}

void VideoEngine::setFrameReadyListener(FrameReadyListener listener) {
    std::lock_guard<std::mutex> lock(listenerMutex);
    frameReadyListener = std::move(listener);
}

double VideoEngine::getDuration(const std::string& clipId) {
    std::lock_guard<std::mutex> lock(engineMutex);
    auto it = decoders.find(clipId);
    if (it != decoders.end()) {
        return it->second->getDuration();
    }
    return 0.0;
}

bool VideoEngine::getVideoSize(const std::string& clipId, int& width, int& height, bool* mayHaveAlpha) {
    std::lock_guard<std::mutex> lock(engineMutex);
    auto it = decoders.find(clipId);
    if (it == decoders.end() || it->second->getWidth() <= 0) return false;
    width = it->second->getWidth();
    height = it->second->getHeight();
    if (mayHaveAlpha) *mayHaveAlpha = it->second->mayHaveAlpha();
    return true;
}

double VideoEngine::frameBefore(const std::string& clipId, double exclusiveEnd) const {
    std::lock_guard lock(engineMutex);
    const auto decoder = decoderForClipLocked(clipId, false);
    return decoder ? decoder->frameBefore(exclusiveEnd) : std::max(0.0, exclusiveEnd);
}

bool VideoEngine::isLoaded(const std::string& clipId) const {
    std::lock_guard<std::mutex> lock(engineMutex);
    return decoders.contains(clipId);
}

bool VideoEngine::hasVideoStream(const std::string& clipId) const {
    std::lock_guard<std::mutex> lock(engineMutex);
    const auto it = decoders.find(clipId);
    return it != decoders.end() && it->second->hasVideoStream();
}

bool VideoEngine::isStill(const std::string& clipId) const {
    std::lock_guard<std::mutex> lock(engineMutex);
    const auto it = decoders.find(clipId);
    return it != decoders.end() && it->second->isStill();
}

bool VideoEngine::isPicture(const std::string& clipId) const {
    std::lock_guard<std::mutex> lock(engineMutex);
    const auto it = decoders.find(clipId);
    return it != decoders.end() && (it->second->isStill() || it->second->isAnimatedPicture());
}

double VideoEngine::getFps(const std::string& clipId) {
    std::lock_guard<std::mutex> lock(engineMutex);
    auto it = decoders.find(clipId);
    if (it != decoders.end()) {
        return it->second->getFps();
    }
    return 0.0;
}

void VideoEngine::setDatamoshing(const std::string& clipId, bool datamoshEnabled, double iDropProb, double pDupProb, int pDupCount, double pDropProb) {
    std::lock_guard<std::mutex> lock(engineMutex);
    const bool proxyAvailable = datamoshDecoders.contains(clipId);
    const int duplicateCount = std::max(1, pDupCount);
    const bool effectIsEffective = VideoDecoder::hasEffectiveDatamoshSettings(
        datamoshEnabled, iDropProb, pDupProb, duplicateCount, pDropProb);
    const bool isActive = effectIsEffective && proxyAvailable;
    const DatamoshSettings newSettings {
        isActive,
        isActive && iDropProb >= 0.5 ? 1.0 : 0.0,
        isActive && pDupProb > 0.0 && duplicateCount > 1 ? pDupProb : 0.0,
        duplicateCount,
        isActive && pDropProb > 0.0 ? pDropProb : 0.0
    };
    const auto oldSettings = datamoshSettings.find(clipId);
    const bool settingsChanged = oldSettings == datamoshSettings.end() || oldSettings->second != newSettings;
    if (!settingsChanged) return;
    datamoshSettings[clipId] = newSettings;
    datamoshActive[clipId] = isActive;
    if (effectIsEffective && !proxyAvailable) {
        qWarning() << "Datamosh packet source is unavailable for" << QString::fromStdString(clipId);
    }
    if (auto it = decoders.find(clipId); it != decoders.end()) {
        it->second->setDatamoshing(false, 0.0, 0.0, 1, 0.0);
    }
    if (auto it = asyncDecoders.find(clipId); it != asyncDecoders.end()) {
        it->second->setDatamoshing(false, 0.0, 0.0, 1, 0.0);
    }
    if (auto it = datamoshDecoders.find(clipId); it != datamoshDecoders.end()) {
        it->second->setDatamoshing(isActive, iDropProb, pDupProb, duplicateCount, pDropProb);
    }
    if (auto it = asyncDatamoshDecoders.find(clipId); it != asyncDatamoshDecoders.end()) {
        it->second->setDatamoshing(isActive, iDropProb, pDupProb, duplicateCount, pDropProb);
    }
    invalidateCacheForClip(clipId);
    std::lock_guard<std::mutex> workerLock(workerMutex);
    ++workerGeneration;
    workerHasRequest = false;
    workerPlayheadTimestamp = 0.0;
    workerNextDecodeTime = 0.0;
}

void VideoEngine::setOpticalSmear(const std::string& clipId, bool smearEnabled, double frameMerge, double frameSmear, double colorBleed, double lumaBias) {
    std::lock_guard<std::mutex> lock(engineMutex);
    // skip unchanged setters: the decoder mutex may be held for a full seek
    const SmearParams params{smearEnabled, frameMerge, frameSmear, colorBleed, lumaBias};
    if (const auto known = smearSettings.find(clipId); known != smearSettings.end() && known->second == params) {
        return;
    }
    smearSettings[clipId] = params;
    auto it = decoders.find(clipId);
    if (it != decoders.end()) {
        it->second->setOpticalSmear(smearEnabled, frameMerge, frameSmear, colorBleed, lumaBias);
    }
    const auto asyncIt = asyncDecoders.find(clipId);
    if (asyncIt != asyncDecoders.end()) asyncIt->second->setOpticalSmear(smearEnabled, frameMerge, frameSmear, colorBleed, lumaBias);
    const auto datamoshIt = datamoshDecoders.find(clipId);
    if (datamoshIt != datamoshDecoders.end()) datamoshIt->second->setOpticalSmear(smearEnabled, frameMerge, frameSmear, colorBleed, lumaBias);
    const auto asyncDatamoshIt = asyncDatamoshDecoders.find(clipId);
    if (asyncDatamoshIt != asyncDatamoshDecoders.end()) asyncDatamoshIt->second->setOpticalSmear(smearEnabled, frameMerge, frameSmear, colorBleed, lumaBias);
}

void VideoEngine::setCaptureBase(const std::string& clipId, bool capture) {
    std::lock_guard<std::mutex> lock(engineMutex);
    const auto existing = captureBaseClips.find(clipId);
    const bool previous = existing != captureBaseClips.end() && existing->second;
    if (previous == capture) return;
    captureBaseClips[clipId] = capture;
    for (auto* map : { &decoders, &asyncDecoders, &datamoshDecoders, &asyncDatamoshDecoders }) {
        if (auto it = map->find(clipId); it != map->end()) it->second->setCaptureBase(capture);
    }
    invalidateCacheForClip(clipId);
    std::lock_guard<std::mutex> workerLock(workerMutex);
    ++workerGeneration;
    workerHasRequest = false;
}

void VideoEngine::attachDatamoshBase(const std::string& clipId, double timestamp, DecodedVideoFrame& frame, bool asynchronous) {
    std::shared_ptr<VideoDecoder> plain;
    {
        std::lock_guard<std::mutex> lock(engineMutex);
        const auto capture = captureBaseClips.find(clipId);
        const auto active = datamoshActive.find(clipId);
        if (capture == captureBaseClips.end() || !capture->second ||
            active == datamoshActive.end() || !active->second) {
            return;
        }
        const auto& map = asynchronous ? asyncDecoders : decoders;
        if (const auto it = map.find(clipId); it != map.end()) plain = it->second;
    }
    if (!plain) return;
    DecodedVideoFrame original;
    if (!plain->decodeFrameAt(timestamp, original) || original.width != frame.width || original.height != frame.height) return;
    frame.baseRgb = original.baseRgb.empty() ? std::move(original.rgbData) : std::move(original.baseRgb);
}

int VideoEngine::playbackQuality() const {
    std::lock_guard<std::mutex> lock(engineMutex);
    return playbackQualityFactor;
}

void VideoEngine::setExportPrefetch(bool enabled) {
    if (enabled) cancelPreview();
    exportPrefetch = enabled;
    std::lock_guard<std::mutex> lock(cacheMutex);
    waitBackoff = 0;
}

bool VideoEngine::isExportPrefetchEnabled() const {
    return exportPrefetch;
}

void VideoEngine::setPlaybackQuality(int downscaleFactor) {
    downscaleFactor = std::max(1, downscaleFactor);
    {
        std::lock_guard<std::mutex> lock(engineMutex);
        if (downscaleFactor == playbackQualityFactor) return;
        playbackQualityFactor = downscaleFactor;
        // publish the scale before a worker can read the new cache epoch
        for (auto* group : {&decoders, &asyncDecoders, &datamoshDecoders, &asyncDatamoshDecoders}) {
            for (const auto& entry : *group) entry.second->setPlaybackQuality(downscaleFactor);
        }
    }
    cancelPreview();
    // frames cached at the old scale are invalid after a quality change
    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        frameCache.clear();
        ++cacheEpoch;
    }
    // spares at the old scale would never be asked for again
    FramePool::clear();
    {
        std::lock_guard<std::mutex> lock(workerMutex);
        restartWorkerLocked();
    }
}


bool VideoEngine::hasAudioStream(const std::string& clipId) {
    std::lock_guard<std::mutex> lock(engineMutex);
    auto it = decoders.find(clipId);
    return it != decoders.end() && it->second->hasAudioStream();
}


size_t VideoEngine::getCacheFrameCount() const {
    std::lock_guard<std::mutex> lock(cacheMutex);
    return frameCache.size();
}

size_t VideoEngine::getCacheByteSize() const {
    std::lock_guard<std::mutex> lock(cacheMutex);
    size_t bytes = 0;
    for (const auto& entry : frameCache) {
        bytes += frameByteSize(*entry.frame);
    }
    return bytes;
}

void VideoEngine::clear() {
    cancelPreview();
    {
        std::lock_guard<std::mutex> lock(warmMutex);
        warmQueue.clear();
    }
    {
        std::lock_guard<std::mutex> lock(workerMutex);
        workerHasRequest = false;
        ++workerGeneration;
        workerPlayheadTimestamp = 0.0;
        workerNextDecodeTime = 0.0;
        workerClipId.clear();
    }
    workerCv.notify_all();
    std::lock_guard<std::mutex> lock(engineMutex);
    decoders.clear();
    asyncDecoders.clear();
    datamoshDecoders.clear();
    asyncDatamoshDecoders.clear();
    datamoshActive.clear();
    datamoshSettings.clear();
    smearSettings.clear();
    captureBaseClips.clear();
    {
        std::lock_guard<std::mutex> cacheLock(cacheMutex);
        frameCache.clear();
        ++cacheEpoch;
    }
    FramePool::clear();
}

std::shared_ptr<VideoDecoder> VideoEngine::decoderForClipLocked(const std::string& clipId, bool asynchronous) const {
    const bool useDatamosh = datamoshActive.contains(clipId) && datamoshActive.at(clipId);
    const auto& preferred = asynchronous ? asyncDatamoshDecoders : datamoshDecoders;
    const auto& fallback = asynchronous ? asyncDecoders : decoders;
    if (useDatamosh) {
        if (const auto it = preferred.find(clipId); it != preferred.end()) {
            return it->second;
        }
    }
    if (const auto it = fallback.find(clipId); it != fallback.end()) {
        return it->second;
    }
    return {};
}

bool VideoEngine::addToCache(const std::string& clipId, double timestamp, std::shared_ptr<DecodedVideoFrame> frame,
                             uint64_t epoch, double playhead, bool layered) {
    // evict relative to the playhead. using the decode-ahead timestamp evicts frames about to be displayed
    if (std::isnan(playhead)) playhead = timestamp;
    std::lock_guard<std::mutex> lock(cacheMutex);
    if (epoch != cacheEpoch) return false;
    const size_t incomingBytes = frameByteSize(*frame);
    if (incomingBytes > MAX_CACHE_BYTES) return false;
    size_t cachedBytes = 0;
    for (const auto& entry : frameCache) {
        if (entry.clipId == clipId && entry.frame->timestamp == frame->timestamp) return true;
        cachedBytes += frameByteSize(*entry.frame);
    }
    while (!frameCache.empty() && (frameCache.size() >= MAX_CACHE_SIZE || cachedBytes + incomingBytes > MAX_CACHE_BYTES)) {
        // layers have independent source clocks. the oldest insertion is a safer victim
        // than another layer's most recent frame
        auto victim = layered ? frameCache.begin() : std::find_if(frameCache.begin(), frameCache.end(), [&](const CacheEntry& e) {
            return e.clipId != clipId;
        });
        // evict past frames oldest first
        if (victim == frameCache.end()) {
            victim = std::find_if(frameCache.begin(), frameCache.end(), [&](const CacheEntry& e) {
                return e.timestamp < playhead - 0.15;
            });
        }
        // otherwise drop the frame farthest from the playhead
        if (victim == frameCache.end()) {
            victim = std::max_element(frameCache.begin(), frameCache.end(), [&](const CacheEntry& a, const CacheEntry& b) {
                return std::abs(a.timestamp - playhead) < std::abs(b.timestamp - playhead);
            });
        }
        if (victim != frameCache.end()) {
            cachedBytes -= frameByteSize(*victim->frame);
            recycle(victim->frame);
            frameCache.erase(victim);
        } else {
            cachedBytes -= frameByteSize(*frameCache.front().frame);
            recycle(frameCache.front().frame);
            frameCache.erase(frameCache.begin());
        }
    }
    frameCache.push_back({ clipId, timestamp, std::move(frame) });
    cacheCv.notify_all();
    return true;
}

void VideoEngine::invalidateCacheForClip(const std::string& clipId) {
    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        for (auto& entry : frameCache) {
            if (entry.clipId == clipId) recycle(entry.frame);
        }
        std::erase_if(frameCache, [&clipId](const CacheEntry& entry) {
            return entry.clipId == clipId;
        });
        // also rejects decodes of other clips in flight; they are simply
        // decoded again, which is cheaper than tracking epochs per clip
        ++cacheEpoch;
    }
    // the worker may believe these frames are decoded; start it again
    std::lock_guard<std::mutex> lock(workerMutex);
    if (workerClipId == clipId) restartWorkerLocked();
}

size_t VideoEngine::frameByteSize(const DecodedVideoFrame& frame) {
    return frame.rgbData.size() + frame.alphaData.size() + frame.baseRgb.size();
}

void VideoEngine::workerLoop() {
    while (true) {
        std::string clipId;
        double nextDecodeTime = 0.0;
        uint64_t currentGen = 0;

        {
            std::unique_lock<std::mutex> lock(workerMutex);
            workerCv.wait(lock, [&] {
                return workerStop || (workerHasRequest && asyncDecodeEnabled);
            });

            if (workerStop) {
                return;
            }

            if (!workerHasRequest || !asyncDecodeEnabled) {
                continue;
            }

            clipId = workerClipId;
            nextDecodeTime = workerNextDecodeTime;
            currentGen = workerGeneration;
            workerHasRequest = false;
        }

        std::shared_ptr<VideoDecoder> decoder;
        {
            std::lock_guard<std::mutex> lock(engineMutex);
            decoder = decoderForClipLocked(clipId, true);
        }

        if (!decoder || !decoder->canUseAsyncFrameCache()) {
            continue;
        }

        double fps = std::max(1.0, decoder->getFps());
        double frameDuration = 1.0 / fps;
        size_t lastFrameBytes = 0;
        double duration = decoder->getDuration();

        while (true) {
            // a project switch may reuse an id. never publish the old decoder under a new epoch
            const uint64_t epoch = currentCacheEpoch();
            double currentPlayhead = 0.0;
            {
                std::lock_guard<std::mutex> lock(workerMutex);
                if (workerStop || !asyncDecodeEnabled || workerGeneration != currentGen || workerHasRequest) {
                    break;
                }
                currentPlayhead = workerPlayheadTimestamp;
            }

            // decode ahead at most 1.2 s, and never more frames than half the
            // cache can hold (large frames would otherwise evict each other)
            double horizon = currentPlayhead + 1.2;
            if (lastFrameBytes > 0) {
                const double cacheFrames = std::min<double>(MAX_CACHE_SIZE,
                    static_cast<double>(MAX_CACHE_BYTES) / static_cast<double>(lastFrameBytes));
                horizon = std::min(horizon, currentPlayhead + std::max(2.0, cacheFrames * 0.5) * frameDuration);
            }
            if (nextDecodeTime < currentPlayhead - 0.05) {
                nextDecodeTime = currentPlayhead;
            }

            if (nextDecodeTime > horizon || (duration > 0.0 && nextDecodeTime >= duration)) {
                // buffer is sufficiently filled ahead of playhead or reached eof.
                // wait briefly for playback to advance or a seek/interrupt
                std::unique_lock<std::mutex> lock(workerMutex);
                workerNextDecodeTime = nextDecodeTime;
                workerCv.wait_for(lock, std::chrono::milliseconds(25), [&] {
                    return workerStop || !asyncDecodeEnabled || workerGeneration != currentGen || workerHasRequest;
                });
                if (workerStop || !asyncDecodeEnabled || workerGeneration != currentGen || workerHasRequest) {
                    break;
                }
                continue;
            }

            double followingPts = -1.0;
            bool alreadyCached = false;
            {
                std::lock_guard<std::mutex> lock(cacheMutex);
                for (const auto& entry : frameCache) {
                    if (cacheEntryCovers(entry, clipId, nextDecodeTime, frameDuration)) {
                        alreadyCached = true;
                        followingPts = entry.frame->presentationEnd;
                        break;
                    }
                }
            }

            if (!alreadyCached) {
                // abort on invalidation, not on seek: a scrub can still use the decoded frame
                const auto invalidated = [this, epoch] {
                    return cacheEpoch.load(std::memory_order_relaxed) != epoch;
                };
                DecodedVideoFrame decoded;
                if (decoder->decodeFrameAt(nextDecodeTime, decoded, invalidated)) {
                    attachDatamoshBase(clipId, nextDecodeTime, decoded, true);
                    bool obsolete = false;
                    {
                        // cache superseded frames to avoid seeking back to decode them again
                        std::lock_guard<std::mutex> lock(workerMutex);
                        obsolete = workerStop || !asyncDecodeEnabled || workerGeneration != currentGen;
                    }
                    auto framePtr = std::make_shared<DecodedVideoFrame>(std::move(decoded));
                    lastFrameBytes = frameByteSize(*framePtr);
                    const double readyPts = framePtr->timestamp;
                    followingPts = framePtr->presentationEnd;
                    const bool cached = addToCache(clipId, nextDecodeTime, std::move(framePtr), epoch, currentPlayhead);
                    if (cached) {
                        std::lock_guard<std::mutex> lock(listenerMutex);
                        if (frameReadyListener) frameReadyListener(clipId, readyPts);
                    }
                    if (obsolete) break;
                    // rejected: the cache was invalidated while this frame was
                    // decoded with the old settings. decode the same time again
                    if (!cached) continue;
                } else if (invalidated()) {
                    // cancelled by an invalidation: decode this time again
                    // with the new settings (or follow the restart request)
                    continue;
                } else if (decoder->lastDecodeReachedEndOfStream()) {
                    {
                        std::lock_guard<std::mutex> cacheLock(cacheMutex);
                        ++workerStalls;
                    }
                    cacheCv.notify_all();
                    // the container can outlast the final frame
                    std::unique_lock<std::mutex> lock(workerMutex);
                    workerNextDecodeTime = nextDecodeTime;
                    workerCv.wait_for(lock, std::chrono::milliseconds(50), [&] {
                        return workerStop || !asyncDecodeEnabled || workerGeneration != currentGen || workerHasRequest;
                    });
                    break;
                } else {
                    qWarning() << "[AsyncWorker] Decode failed at" << nextDecodeTime << "s on clip"
                               << QString::fromStdString(clipId);
                    {
                        std::lock_guard<std::mutex> cacheLock(cacheMutex);
                        ++workerStalls;
                    }
                    cacheCv.notify_all();
                    // frame decode failed at nextDecodeTime - pause briefly to prevent spinning
                    std::unique_lock<std::mutex> lock(workerMutex);
                    workerCv.wait_for(lock, std::chrono::milliseconds(50), [&] {
                        return workerStop || !asyncDecodeEnabled || workerGeneration != currentGen || workerHasRequest;
                    });
                    break;
                }
            }

            nextDecodeTime = followingPts > nextDecodeTime ? followingPts : nextDecodeTime + frameDuration;
            {
                std::lock_guard<std::mutex> lock(workerMutex);
                workerNextDecodeTime = nextDecodeTime;
            }
        }
    }
}
