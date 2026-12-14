#include "videoengine.h"
#include <cmath>
#include <future>
#include "media/mediaimporter.h"
#include <map>
#include <algorithm>
#include <QDebug>

VideoEngine::~VideoEngine() {
    {
        std::lock_guard<std::mutex> lock(workerMutex);
        workerStop = true;
        workerHasRequest = false;
    }
    workerCv.notify_all();
    if (workerThread.joinable()) {
        workerThread.join();
    }
}

void VideoEngine::setAsyncDecodeEnabled(bool enabled) {
    std::lock_guard<std::mutex> lock(workerMutex);
    asyncDecodeEnabled = enabled;
    ++workerGeneration;
    workerHasRequest = false;
    workerPlayheadTimestamp = 0.0;
    workerNextDecodeTime = 0.0;
    workerCv.notify_all();
    qDebug() << "[AsyncDecode] Async video decoding" << (enabled ? "ENABLED" : "DISABLED");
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
    }

    std::lock_guard<std::mutex> lock(workerMutex);
    if (!asyncDecodeEnabled) {
        return;
    }

    if (!workerThread.joinable()) {
        workerThread = std::thread(&VideoEngine::workerLoop, this);
    }

    // Detect seek, jump, or clip change
    const bool clipChanged = (workerClipId != clipId);
    const bool timeJumped = (timestamp < workerPlayheadTimestamp - 0.08) || (timestamp > workerPlayheadTimestamp + 0.6);

    if (clipChanged || timeJumped) {
        workerClipId = clipId;
        workerPlayheadTimestamp = timestamp;
        workerNextDecodeTime = timestamp;
        ++workerGeneration;
        workerHasRequest = true;
        qDebug() << "[AsyncDecode] Seek/Jump to" << timestamp << "s on clip" << QString::fromStdString(clipId)
                 << "(gen" << workerGeneration << ")";
        workerCv.notify_one();
    } else {
        workerPlayheadTimestamp = timestamp;
        // If worker has fallen behind or is close to playhead, wake it to continue buffering
        if (workerNextDecodeTime < timestamp + 0.8) {
            workerHasRequest = true;
            workerCv.notify_one();
        }
    }
}

bool VideoEngine::cacheEntryCovers(const CacheEntry& entry, const std::string& clipId,
                                   double timestamp, double frameDuration) {
    if (entry.clipId != clipId || !entry.frame) return false;
    // Same half-millisecond slack the decoder uses for its own frame choice.
    constexpr double kSlack = 0.0005;
    const double pts = entry.frame->timestamp;
    return timestamp >= pts - kSlack && timestamp < pts + frameDuration - kSlack;
}

std::shared_ptr<VideoDecoder> VideoEngine::cacheableDecoder(const std::string& clipId, double& frameDuration) const {
    std::lock_guard<std::mutex> lock(engineMutex);
    auto decoder = decoderForClipLocked(clipId, false);
    frameDuration = 1.0 / 30.0;
    if (!decoder) return nullptr;
    if (decoder->getFps() > 0.0) frameDuration = 1.0 / decoder->getFps();
    if (!decoder->canUseAsyncFrameCache()) return nullptr;
    return decoder;
}

void VideoEngine::requestFrameDecode(const std::string& clipId, double timestamp) {
    {
        std::lock_guard<std::mutex> engineLock(engineMutex);
        const auto decoder = decoderForClipLocked(clipId, true);
        if (!decoder || !decoder->canUseAsyncFrameCache()) return;
    }
    std::lock_guard<std::mutex> lock(workerMutex);
    if (!asyncDecodeEnabled) return;
    if (!workerThread.joinable()) workerThread = std::thread(&VideoEngine::workerLoop, this);
    workerClipId = clipId;
    workerPlayheadTimestamp = timestamp;
    workerNextDecodeTime = timestamp;
    ++workerGeneration;
    workerHasRequest = true;
    workerCv.notify_one();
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

std::shared_ptr<const DecodedVideoFrame> VideoEngine::tryGetNearestCachedFramePtr(const std::string& clipId, double timestamp, double maxAgeSeconds) {
    {
        std::lock_guard<std::mutex> lock(engineMutex);
        const auto decoder = decoderForClipLocked(clipId, false);
        if (decoder && !decoder->canUseAsyncFrameCache()) return nullptr;
    }
    std::lock_guard<std::mutex> lock(cacheMutex);
    const CacheEntry* best = nullptr;
    double bestDistance = maxAgeSeconds;
    for (const auto& entry : frameCache) {
        if (entry.clipId != clipId) continue;
        const double distance = std::abs(timestamp - entry.timestamp);
        if (distance <= bestDistance && (!best || distance < bestDistance)) {
            bestDistance = distance;
            best = &entry;
        }
    }
    return best ? best->frame : nullptr;
}

bool VideoEngine::tryGetCachedFrame(const std::string& clipId, double timestamp, DecodedVideoFrame& outFrame) {
    double frameDuration = 0.0;
    {
        std::lock_guard<std::mutex> lock(engineMutex);
        const auto decoder = decoderForClipLocked(clipId, false);
        if (decoder && !decoder->canUseAsyncFrameCache()) return false;
        frameDuration = decoder && decoder->getFps() > 0.0 ? 1.0 / decoder->getFps() : 1.0 / 30.0;
    }
    std::lock_guard<std::mutex> lock(cacheMutex);
    for (const auto& entry : frameCache) {
        if (cacheEntryCovers(entry, clipId, timestamp, frameDuration)) {
            outFrame = *entry.frame;
            return true;
        }
    }
    return false;
}

bool VideoEngine::tryGetNearestCachedFrame(const std::string& clipId, double timestamp, DecodedVideoFrame& outFrame, double maxAgeSeconds) {
    {
        std::lock_guard<std::mutex> lock(engineMutex);
        const auto decoder = decoderForClipLocked(clipId, false);
        if (decoder && !decoder->canUseAsyncFrameCache()) return false;
    }
    std::lock_guard<std::mutex> lock(cacheMutex);

    const CacheEntry* bestEntry = nullptr;
    double bestDistance = maxAgeSeconds;

    for (const auto& entry : frameCache) {
        if (entry.clipId != clipId) {
            continue;
        }

        const double distance = std::abs(timestamp - entry.timestamp);
        if (distance > bestDistance) {
            continue;
        }

        if (!bestEntry || distance < bestDistance) {
            bestDistance = distance;
            bestEntry = &entry;
        }
    }

    if (bestEntry) {
        outFrame = *bestEntry->frame;
        return true;
    }

    return false;
}



// Decode or retrieve the requested cursor frame through the normal cache path.
void VideoEngine::requestCursorFrame(const std::string& clipId, double timestamp, DecodedVideoFrame& outFrame) {
    getFrame(clipId, timestamp, outFrame);
}

bool VideoEngine::isCursorFrameAvailable(const std::string& clipId, double timestamp) {
    DecodedVideoFrame dummyFrame;
    return tryGetCachedFrame(clipId, timestamp, dummyFrame);
}


bool VideoEngine::loadVideo(const std::string& clipId, const std::string& filePath, const std::string& datamoshProxyPath) {
    // Open (and pre-decode audio) without holding the engine lock: opening a
    // long file can take seconds, and every preview tick needs that lock.
    // The decoders are independent, so they are opened concurrently: project
    // open time was the sum of four to six container probes per file.
    const auto openDecoder = [](const std::string& path, bool preloadAudio, bool allowHardware) {
        auto decoder = std::make_shared<VideoDecoder>();
        return decoder->openFile(path, preloadAudio, allowHardware) ? decoder : std::shared_ptr<VideoDecoder>();
    };
    // Audio is streamed by the AudioEngine mixer; nothing is preloaded here.
    auto mainOpen = std::async(std::launch::async, openDecoder, filePath, false, true);
    auto asyncOpen = std::async(std::launch::async, openDecoder, filePath, false, true);
    struct DatamoshOpen {
        bool direct = false;
        std::shared_ptr<VideoDecoder> decoder;
        std::shared_ptr<VideoDecoder> asyncDecoder;
    };
    auto datamoshOpen = std::async(std::launch::async, [&openDecoder, filePath, datamoshProxyPath, clipId] {
        DatamoshOpen result;
        result.direct = MediaImporter::isDatamoshDirectSourceEligible(QString::fromStdString(filePath));
        const std::string packetSourcePath = result.direct ? filePath : datamoshProxyPath;
        if (packetSourcePath.empty()) return result;
        auto second = std::async(std::launch::async, openDecoder, packetSourcePath, false, false);
        result.decoder = openDecoder(packetSourcePath, false, false);
        result.asyncDecoder = second.get();
        if (!result.decoder) {
            qWarning() << "Datamosh packet source could not be opened for" << QString::fromStdString(clipId);
            result.asyncDecoder.reset();
        }
        return result;
    });
    auto decoder = mainOpen.get();
    auto asyncDecoder = asyncOpen.get();
    DatamoshOpen mosh = datamoshOpen.get();
    if (!decoder) {
        return false;
    }
    const bool useDirectSource = mosh.direct;
    std::shared_ptr<VideoDecoder> datamoshDecoder = std::move(mosh.decoder);
    std::shared_ptr<VideoDecoder> asyncDatamoshDecoder = std::move(mosh.asyncDecoder);

    {
        std::lock_guard<std::mutex> lock(engineMutex);
        decoders[clipId] = decoder;
        if (asyncDecoder) asyncDecoders[clipId] = std::move(asyncDecoder);
        else asyncDecoders.erase(clipId);
        datamoshDecoders.erase(clipId);
        asyncDatamoshDecoders.erase(clipId);
        datamoshActive[clipId] = false;
        directDatamoshSources.erase(clipId);
        // New decoders start with default effect state: forget what was
        // applied to the previous ones, or the setters would skip them.
        datamoshSettings.erase(clipId);
        xorSettings.erase(clipId);
        orSettings.erase(clipId);
        andSettings.erase(clipId);
        xnorSettings.erase(clipId);
        nandSettings.erase(clipId);
        smearSettings.erase(clipId);
        captureBaseClips.erase(clipId);
        if (datamoshDecoder) {
            datamoshDecoders[clipId] = std::move(datamoshDecoder);
            if (asyncDatamoshDecoder) asyncDatamoshDecoders[clipId] = std::move(asyncDatamoshDecoder);
            directDatamoshSources[clipId] = useDirectSource;
        }
    }
    // Frames cached under this id may come from a previous file.
    invalidateCacheForClip(clipId);
    return true;
}

// Has packet
bool VideoEngine::hasDatamoshPacketSource(const std::string& clipId) const {
    std::lock_guard<std::mutex> lock(engineMutex);
    return datamoshDecoders.contains(clipId);
}

// Direct datamosh check 
bool VideoEngine::usesDirectDatamoshSource(const std::string& clipId) const {
    std::lock_guard<std::mutex> lock(engineMutex);
    const auto it = directDatamoshSources.find(clipId);
    return it != directDatamoshSources.end() && it->second;
}

// Grab frame at timestamp
bool VideoEngine::getFrame(const std::string& clipId, double timestamp, DecodedVideoFrame& outFrame) {
    std::shared_ptr<VideoDecoder> decoder;
    {
        std::lock_guard<std::mutex> lock(engineMutex);
        decoder = decoderForClipLocked(clipId, false);
        if (!decoder) {
            return false;
        }
    }

    if (decoder->canUseAsyncFrameCache() && getFromCache(clipId, timestamp, outFrame)) {
        return true;
    }

    const uint64_t epoch = currentCacheEpoch();
    auto framePtr = std::make_shared<DecodedVideoFrame>();
    if (decoder->decodeFrameAt(timestamp, *framePtr)) {
        attachDatamoshBase(clipId, timestamp, *framePtr, false);
        outFrame = *framePtr;
        addToCache(clipId, timestamp, std::move(framePtr), epoch);
        return true;
    }

    return false;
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

bool VideoEngine::getVideoSize(const std::string& clipId, int& width, int& height) {
    std::lock_guard<std::mutex> lock(engineMutex);
    auto it = decoders.find(clipId);
    if (it == decoders.end() || it->second->getWidth() <= 0) return false;
    width = it->second->getWidth();
    height = it->second->getHeight();
    return true;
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
    if (!settingsChanged) {

        return;
    }
    datamoshSettings[clipId] = newSettings;
    datamoshActive[clipId] = isActive;
    if (effectIsEffective && !proxyAvailable && settingsChanged) {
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
    // Called on every preview tick. Only touch the decoders when something
    // changed: each setter takes the decoder's mutex, which the async worker
    // holds for a whole (possibly seeking) decode, and the UI thread used to
    // wait 200-300 ms here while holding the engine lock.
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

void VideoEngine::setCpuXor(const std::string& clipId, bool xorEnabled, double xorValue, double intensity) {
    std::lock_guard<std::mutex> lock(engineMutex);
    const CpuEffectParams newParams{xorEnabled, xorValue, intensity};
    const auto itSetting = xorSettings.find(clipId);
    if (itSetting != xorSettings.end() && itSetting->second == newParams) {
        return;
    }
    xorSettings[clipId] = newParams;

    auto it = decoders.find(clipId);
    if (it != decoders.end()) {
        it->second->setCpuXor(xorEnabled, xorValue, intensity);
    }
    const auto asyncIt = asyncDecoders.find(clipId);
    if (asyncIt != asyncDecoders.end()) asyncIt->second->setCpuXor(xorEnabled, xorValue, intensity);
    const auto datamoshIt = datamoshDecoders.find(clipId);
    if (datamoshIt != datamoshDecoders.end()) datamoshIt->second->setCpuXor(xorEnabled, xorValue, intensity);
    const auto asyncDatamoshIt = asyncDatamoshDecoders.find(clipId);
    if (asyncDatamoshIt != asyncDatamoshDecoders.end()) asyncDatamoshIt->second->setCpuXor(xorEnabled, xorValue, intensity);

    invalidateCacheForClip(clipId);
    std::lock_guard<std::mutex> workerLock(workerMutex);
    ++workerGeneration;
    workerHasRequest = false;
    qDebug() << "[AsyncDecode] CPU XOR effect" << (xorEnabled ? "ENABLED" : "DISABLED") << "for clip" << QString::fromStdString(clipId);
}

void VideoEngine::setCpuOr(const std::string& clipId, bool orEnabled, double orValue, double intensity) {
    std::lock_guard<std::mutex> lock(engineMutex);
    const CpuEffectParams newParams{orEnabled, orValue, intensity};
    const auto itSetting = orSettings.find(clipId);
    if (itSetting != orSettings.end() && itSetting->second == newParams) {
        return;
    }
    orSettings[clipId] = newParams;

    auto it = decoders.find(clipId);
    if (it != decoders.end()) {
        it->second->setCpuOr(orEnabled, orValue, intensity);
    }
    const auto asyncIt = asyncDecoders.find(clipId);
    if (asyncIt != asyncDecoders.end()) asyncIt->second->setCpuOr(orEnabled, orValue, intensity);
    const auto datamoshIt = datamoshDecoders.find(clipId);
    if (datamoshIt != datamoshDecoders.end()) datamoshIt->second->setCpuOr(orEnabled, orValue, intensity);
    const auto asyncDatamoshIt = asyncDatamoshDecoders.find(clipId);
    if (asyncDatamoshIt != asyncDatamoshDecoders.end()) asyncDatamoshIt->second->setCpuOr(orEnabled, orValue, intensity);

    invalidateCacheForClip(clipId);
    std::lock_guard<std::mutex> workerLock(workerMutex);
    ++workerGeneration;
    workerHasRequest = false;
    qDebug() << "[AsyncDecode] CPU OR effect" << (orEnabled ? "ENABLED" : "DISABLED") << "for clip" << QString::fromStdString(clipId);
}

void VideoEngine::setCpuAnd(const std::string& clipId, bool andEnabled, double andValue, double intensity) {
    std::lock_guard<std::mutex> lock(engineMutex);
    const CpuEffectParams newParams{andEnabled, andValue, intensity};
    const auto itSetting = andSettings.find(clipId);
    if (itSetting != andSettings.end() && itSetting->second == newParams) {
        return;
    }
    andSettings[clipId] = newParams;

    auto it = decoders.find(clipId);
    if (it != decoders.end()) {
        it->second->setCpuAnd(andEnabled, andValue, intensity);
    }
    const auto asyncIt = asyncDecoders.find(clipId);
    if (asyncIt != asyncDecoders.end()) asyncIt->second->setCpuAnd(andEnabled, andValue, intensity);
    const auto datamoshIt = datamoshDecoders.find(clipId);
    if (datamoshIt != datamoshDecoders.end()) datamoshIt->second->setCpuAnd(andEnabled, andValue, intensity);
    const auto asyncDatamoshIt = asyncDatamoshDecoders.find(clipId);
    if (asyncDatamoshIt != asyncDatamoshDecoders.end()) asyncDatamoshIt->second->setCpuAnd(andEnabled, andValue, intensity);

    invalidateCacheForClip(clipId);
    std::lock_guard<std::mutex> workerLock(workerMutex);
    ++workerGeneration;
    workerHasRequest = false;
    qDebug() << "[AsyncDecode] CPU AND effect" << (andEnabled ? "ENABLED" : "DISABLED") << "for clip" << QString::fromStdString(clipId);
}

void VideoEngine::setCpuXnor(const std::string& clipId, bool xnorEnabled, double xnorValue, double intensity) {
    std::lock_guard<std::mutex> lock(engineMutex);
    const CpuEffectParams newParams{xnorEnabled, xnorValue, intensity};
    const auto itSetting = xnorSettings.find(clipId);
    if (itSetting != xnorSettings.end() && itSetting->second == newParams) {
        return;
    }
    xnorSettings[clipId] = newParams;

    auto it = decoders.find(clipId);
    if (it != decoders.end()) {
        it->second->setCpuXnor(xnorEnabled, xnorValue, intensity);
    }
    const auto asyncIt = asyncDecoders.find(clipId);
    if (asyncIt != asyncDecoders.end()) asyncIt->second->setCpuXnor(xnorEnabled, xnorValue, intensity);
    const auto datamoshIt = datamoshDecoders.find(clipId);
    if (datamoshIt != datamoshDecoders.end()) datamoshIt->second->setCpuXnor(xnorEnabled, xnorValue, intensity);
    const auto asyncDatamoshIt = asyncDatamoshDecoders.find(clipId);
    if (asyncDatamoshIt != asyncDatamoshDecoders.end()) asyncDatamoshIt->second->setCpuXnor(xnorEnabled, xnorValue, intensity);

    invalidateCacheForClip(clipId);
    std::lock_guard<std::mutex> workerLock(workerMutex);
    ++workerGeneration;
    workerHasRequest = false;
    qDebug() << "[AsyncDecode] CPU XNOR effect" << (xnorEnabled ? "ENABLED" : "DISABLED") << "for clip" << QString::fromStdString(clipId);
}

void VideoEngine::setCpuNand(const std::string& clipId, bool nandEnabled, double nandValue, double intensity) {
    std::lock_guard<std::mutex> lock(engineMutex);
    const CpuEffectParams newParams{nandEnabled, nandValue, intensity};
    const auto itSetting = nandSettings.find(clipId);
    if (itSetting != nandSettings.end() && itSetting->second == newParams) {
        return;
    }
    nandSettings[clipId] = newParams;

    auto it = decoders.find(clipId);
    if (it != decoders.end()) {
        it->second->setCpuNand(nandEnabled, nandValue, intensity);
    }
    const auto asyncIt = asyncDecoders.find(clipId);
    if (asyncIt != asyncDecoders.end()) asyncIt->second->setCpuNand(nandEnabled, nandValue, intensity);
    const auto datamoshIt = datamoshDecoders.find(clipId);
    if (datamoshIt != datamoshDecoders.end()) datamoshIt->second->setCpuNand(nandEnabled, nandValue, intensity);
    const auto asyncDatamoshIt = asyncDatamoshDecoders.find(clipId);
    if (asyncDatamoshIt != asyncDatamoshDecoders.end()) asyncDatamoshIt->second->setCpuNand(nandEnabled, nandValue, intensity);

    invalidateCacheForClip(clipId);
    std::lock_guard<std::mutex> workerLock(workerMutex);
    ++workerGeneration;
    workerHasRequest = false;
    qDebug() << "[AsyncDecode] CPU NAND effect" << (nandEnabled ? "ENABLED" : "DISABLED") << "for clip" << QString::fromStdString(clipId);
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
    exportPrefetch = enabled;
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
    }
    // Cached frames were decoded at the previous scale; serving them after a
    // quality change would show (or export) the wrong resolution. Frames
    // still being decoded at the old scale are rejected via the epoch.
    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        frameCache.clear();
        ++cacheEpoch;
    }
    {
        std::lock_guard<std::mutex> lock(workerMutex);
        restartWorkerLocked();
    }
    std::lock_guard<std::mutex> lock(engineMutex);
    for (auto& pair : decoders) {
        pair.second->setPlaybackQuality(downscaleFactor);
    }
    for (auto& pair : asyncDecoders) {
        pair.second->setPlaybackQuality(downscaleFactor);
    }
    for (auto& pair : datamoshDecoders) {
        pair.second->setPlaybackQuality(downscaleFactor);
    }
    for (auto& pair : asyncDatamoshDecoders) {
        pair.second->setPlaybackQuality(downscaleFactor);
    }
}

std::shared_ptr<const std::vector<float>> VideoEngine::sharedAudioSamples(const std::string& clipId) {
    std::shared_ptr<VideoDecoder> decoder;
    {
        std::lock_guard<std::mutex> lock(engineMutex);
        const auto it = decoders.find(clipId);
        if (it == decoders.end()) return nullptr;
        decoder = it->second;
    }
    auto samples = decoder->sharedAudioSamples();
    return samples && !samples->empty() ? samples : nullptr;
}

bool VideoEngine::getAudioSamples(const std::string& clipId, std::vector<float>& outSamples) {
    std::lock_guard<std::mutex> lock(engineMutex);
    auto it = decoders.find(clipId);
    if (it != decoders.end()) {
        outSamples = it->second->getAudioSamples();
        return true;
    }
    return false;
}

bool VideoEngine::hasAudioStream(const std::string& clipId) {
    std::lock_guard<std::mutex> lock(engineMutex);
    auto it = decoders.find(clipId);
    return it != decoders.end() && it->second->hasAudioStream();
}

bool VideoEngine::wasAudioPreloadSkipped(const std::string& clipId) {
    std::lock_guard<std::mutex> lock(engineMutex);
    const auto it = decoders.find(clipId);
    return it != decoders.end() && it->second->wasAudioPreloadSkipped();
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
    {
        std::lock_guard<std::mutex> lock(workerMutex);
        workerHasRequest = false;
        ++workerGeneration;
        workerPlayheadTimestamp = 0.0;
        workerNextDecodeTime = 0.0;
        workerClipId.clear();
    }
    std::lock_guard<std::mutex> lock(engineMutex);
    decoders.clear();
    asyncDecoders.clear();
    datamoshDecoders.clear();
    asyncDatamoshDecoders.clear();
    datamoshActive.clear();
    directDatamoshSources.clear();
    datamoshSettings.clear();
    xorSettings.clear();
    orSettings.clear();
    andSettings.clear();
    xnorSettings.clear();
    nandSettings.clear();
    smearSettings.clear();
    captureBaseClips.clear();
    {
        std::lock_guard<std::mutex> cacheLock(cacheMutex);
        frameCache.clear();
        ++cacheEpoch;
    }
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
                             uint64_t epoch, double playhead) {
    // Eviction is judged against the playhead (where frames are consumed),
    // not the incoming frame. Using the incoming decode-ahead frame as the
    // reference treated the frames *just ahead of the playhead* as "past"
    // whenever the cache was full of frames from an earlier pass (replay,
    // seek back), evicting exactly the frames about to be shown: playback
    // then ran at ~14 fps on 30 fps media with stale frames.
    if (std::isnan(playhead)) playhead = timestamp;
    std::lock_guard<std::mutex> lock(cacheMutex);
    if (epoch != cacheEpoch) return false;
    const size_t incomingBytes = frameByteSize(*frame);
    size_t cachedBytes = 0;
    for (const auto& entry : frameCache) {
        cachedBytes += frameByteSize(*entry.frame);
    }
    while (!frameCache.empty() && (frameCache.size() >= MAX_CACHE_SIZE || cachedBytes + incomingBytes > MAX_CACHE_BYTES)) {
        // 1. Frames of other clips.
        auto victim = std::find_if(frameCache.begin(), frameCache.end(), [&](const CacheEntry& e) {
            return e.clipId != clipId;
        });
        // 2. Frames already behind the playhead (oldest first).
        if (victim == frameCache.end()) {
            victim = std::find_if(frameCache.begin(), frameCache.end(), [&](const CacheEntry& e) {
                return e.timestamp < playhead - 0.15;
            });
        }
        // 3. The frame furthest from the playhead (e.g. left over from an
        //    earlier pass), keeping the frames that are needed next.
        if (victim == frameCache.end()) {
            victim = std::max_element(frameCache.begin(), frameCache.end(), [&](const CacheEntry& a, const CacheEntry& b) {
                return std::abs(a.timestamp - playhead) < std::abs(b.timestamp - playhead);
            });
        }
        if (victim != frameCache.end()) {
            cachedBytes -= frameByteSize(*victim->frame);
            frameCache.erase(victim);
        } else {
            cachedBytes -= frameByteSize(*frameCache.front().frame);
            frameCache.erase(frameCache.begin());
        }
    }
    frameCache.push_back({ clipId, timestamp, std::move(frame) });
    return true;
}

void VideoEngine::invalidateCacheForClip(const std::string& clipId) {
    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        std::erase_if(frameCache, [&clipId](const CacheEntry& entry) {
            return entry.clipId == clipId;
        });
        // Also rejects decodes of other clips in flight; they are simply
        // decoded again, which is cheaper than tracking epochs per clip.
        ++cacheEpoch;
    }
    // The worker may believe these frames are decoded; start it again.
    std::lock_guard<std::mutex> lock(workerMutex);
    if (workerClipId == clipId) restartWorkerLocked();
}

size_t VideoEngine::frameByteSize(const DecodedVideoFrame& frame) {
    return frame.rgbData.size() + frame.alphaData.size() + frame.baseRgb.size();
}

bool VideoEngine::getFromCache(const std::string& clipId, double timestamp, DecodedVideoFrame& outFrame) {
    double frameDuration = 0.0;
    cacheableDecoder(clipId, frameDuration);
    std::lock_guard<std::mutex> lock(cacheMutex);
    for (const auto& entry : frameCache) {
        if (cacheEntryCovers(entry, clipId, timestamp, frameDuration)) {
            outFrame = *entry.frame;
            return true;
        }
    }
    return false;
}

void VideoEngine::workerLoop() {
    while (true) {
        std::string clipId;
        double playhead = 0.0;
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
            playhead = workerPlayheadTimestamp;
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

        // Once per seek/clip change, not on every playhead wake-up (those
        // came at the preview tick rate and flooded the log file).
        static thread_local uint64_t loggedGeneration = UINT64_MAX;
        if (loggedGeneration != currentGen) {
            loggedGeneration = currentGen;
            qDebug() << "[AsyncWorker] Prefetch started for clip" << QString::fromStdString(clipId)
                     << "at decode time" << nextDecodeTime << "s (playhead:" << playhead << "s, fps:" << fps << "dur:" << duration << "s)";
        }

        while (true) {
            double currentPlayhead = 0.0;
            {
                std::lock_guard<std::mutex> lock(workerMutex);
                if (workerStop || !asyncDecodeEnabled || workerGeneration != currentGen || workerHasRequest) {
                    break;
                }
                currentPlayhead = workerPlayheadTimestamp;
            }

            // Decode ahead at most 1.2 s, and never more frames than half the
            // cache can hold (large frames would otherwise evict each other).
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
                // Buffer is sufficiently filled ahead of playhead or reached EOF.
                // Wait briefly for playback to advance or a seek/interrupt.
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

            // Check if already in cache
            bool alreadyCached = false;
            {
                std::lock_guard<std::mutex> lock(cacheMutex);
                for (const auto& entry : frameCache) {
                    if (cacheEntryCovers(entry, clipId, nextDecodeTime, frameDuration)) {
                        alreadyCached = true;
                        break;
                    }
                }
            }

            if (!alreadyCached) {
                const uint64_t epoch = currentCacheEpoch();
                // An invalidation (quality, effect settings, source) makes the
                // frame being decoded useless: stop it rather than finish a
                // decode that can take most of a second at 4K. Seeks don't
                // cancel; a completed frame of an earlier position is still
                // correct and gives feedback while scrubbing.
                const auto invalidated = [this, epoch] {
                    return cacheEpoch.load(std::memory_order_relaxed) != epoch;
                };
                DecodedVideoFrame decoded;
                if (decoder->decodeFrameAt(nextDecodeTime, decoded, invalidated)) {
                    attachDatamoshBase(clipId, nextDecodeTime, decoded, true);
                    bool obsolete = false;
                    {
                        // A newer request (seek, clip change, stop) ends this
                        // pass. The frame just decoded is still a correct
                        // frame of this clip, so it is cached rather than
                        // thrown away: the decoder cannot produce it again
                        // without seeking back.
                        std::lock_guard<std::mutex> lock(workerMutex);
                        obsolete = workerStop || !asyncDecodeEnabled || workerGeneration != currentGen;
                    }
                    auto framePtr = std::make_shared<DecodedVideoFrame>(std::move(decoded));
                    lastFrameBytes = frameByteSize(*framePtr);
                    const double readyPts = framePtr->timestamp;
                    const bool cached = addToCache(clipId, nextDecodeTime, std::move(framePtr), epoch, currentPlayhead);
                    if (cached) {
                        std::lock_guard<std::mutex> lock(listenerMutex);
                        if (frameReadyListener) frameReadyListener(clipId, readyPts);
                    }
                    if (obsolete) break;
                    // Rejected: the cache was invalidated while this frame was
                    // decoded with the old settings. Decode the same time again.
                    if (!cached) continue;
                } else if (invalidated()) {
                    // Cancelled by an invalidation: decode this time again
                    // with the new settings (or follow the restart request).
                    continue;
                } else if (decoder->lastDecodeReachedEndOfStream()) {
                    // Past the last displayable frame (the container's
                    // duration can extend a frame or two beyond it): nothing
                    // left to prefetch. Not an error; wait for a new request.
                    std::unique_lock<std::mutex> lock(workerMutex);
                    workerNextDecodeTime = nextDecodeTime;
                    workerCv.wait_for(lock, std::chrono::milliseconds(50), [&] {
                        return workerStop || !asyncDecodeEnabled || workerGeneration != currentGen || workerHasRequest;
                    });
                    break;
                } else {
                    qWarning() << "[AsyncWorker] Decode failed at" << nextDecodeTime << "s on clip"
                               << QString::fromStdString(clipId);
                    // Frame decode failed at nextDecodeTime - pause briefly to prevent spinning
                    std::unique_lock<std::mutex> lock(workerMutex);
                    workerCv.wait_for(lock, std::chrono::milliseconds(50), [&] {
                        return workerStop || !asyncDecodeEnabled || workerGeneration != currentGen || workerHasRequest;
                    });
                    break;
                }
            }

            nextDecodeTime += frameDuration;
            {
                std::lock_guard<std::mutex> lock(workerMutex);
                workerNextDecodeTime = nextDecodeTime;
            }
        }
    }
}
