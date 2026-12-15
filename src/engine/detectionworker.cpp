#include "detectionworker.h"

#include "engine/videodecoder.h"

#include <algorithm>
#include <cmath>
#include <utility>

DetectionWorker::DetectionWorker()
    : m_thread(&DetectionWorker::workerLoop, this) {
}

DetectionWorker::~DetectionWorker() {
    stop();
}

void DetectionWorker::requestModelLoad(
    std::string modelPath,
    DetectionWorkerSettings settings,
    uint64_t generation,
    ResultCallback callback) {
    Job job;
    job.type = JobType::ModelLoad;
    job.cancelled = std::make_shared<std::atomic_bool>(false);
    job.settings = std::move(settings);
    job.generation = generation;
    job.callback = std::move(callback);
    job.sourcePath = std::move(modelPath);

    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_stopping) return;
    if (m_activeModelCancellation) m_activeModelCancellation->store(true);
    if (m_pendingModel && m_pendingModel->cancelled) m_pendingModel->cancelled->store(true);
    m_activeModelCancellation = job.cancelled;
    m_pendingModel = std::move(job);
    m_cv.notify_one();
}

void DetectionWorker::requestFrameDetection(
    std::shared_ptr<const DecodedVideoFrame> frame,
    std::string sourceClipId,
    double sourceTime,
    DetectionWorkerSettings settings,
    bool resetTracking,
    uint64_t generation,
    ResultCallback callback) {
    if (!frame) return;

    Job job;
    job.type = JobType::FrameDetection;
    job.cancelled = std::make_shared<std::atomic_bool>(false);
    job.settings = std::move(settings);
    job.generation = generation;
    job.callback = std::move(callback);
    job.frame = std::move(frame);
    job.sourceClipId = std::move(sourceClipId);
    job.sourceTime = sourceTime;
    job.resetTracking = resetTracking;

    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_stopping) return;
    if (m_activeFrameCancellation) m_activeFrameCancellation->store(true);
    if (m_pendingFrame && m_pendingFrame->cancelled) m_pendingFrame->cancelled->store(true);
    m_activeFrameCancellation = job.cancelled;
    m_pendingFrame = std::move(job);
    m_cv.notify_one();
}

void DetectionWorker::requestSourceFrameDetection(
    std::string sourcePath,
    std::string sourceClipId,
    double sourceTime,
    DetectionWorkerSettings settings,
    bool resetTracking,
    uint64_t generation,
    ResultCallback callback) {
    Job job;
    job.type = JobType::SourceFrameDetection;
    job.cancelled = std::make_shared<std::atomic_bool>(false);
    job.settings = std::move(settings);
    job.generation = generation;
    job.callback = std::move(callback);
    job.sourcePath = std::move(sourcePath);
    job.sourceClipId = std::move(sourceClipId);
    job.sourceTime = sourceTime;
    job.resetTracking = resetTracking;

    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_stopping) return;
    if (m_activeFrameCancellation) m_activeFrameCancellation->store(true);
    if (m_pendingFrame && m_pendingFrame->cancelled) m_pendingFrame->cancelled->store(true);
    m_activeFrameCancellation = job.cancelled;
    m_pendingFrame = std::move(job);
    m_cv.notify_one();
}

void DetectionWorker::requestClipScan(
    std::string sourcePath,
    std::string sourceClipId,
    double sourceStart,
    double sourceDuration,
    double sampleInterval,
    DetectionWorkerSettings settings,
    uint64_t generation,
    ResultCallback callback) {
    Job job;
    job.type = JobType::ClipScan;
    job.cancelled = std::make_shared<std::atomic_bool>(false);
    job.settings = std::move(settings);
    job.generation = generation;
    job.callback = std::move(callback);
    job.sourcePath = std::move(sourcePath);
    job.sourceClipId = std::move(sourceClipId);
    job.sourceTime = std::max(0.0, sourceStart);
    job.sourceDuration = std::max(0.0, sourceDuration);
    job.sampleInterval = std::max(0.01, sampleInterval);

    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_stopping) return;
    if (m_activeScanCancellation) m_activeScanCancellation->store(true);
    if (m_pendingScan && m_pendingScan->cancelled) m_pendingScan->cancelled->store(true);
    m_activeScanCancellation = job.cancelled;
    m_pendingScan = std::move(job);
    m_cv.notify_one();
}

void DetectionWorker::requestMaskBuild(
    int width,
    int height,
    std::vector<DetectionBox> boxes,
    float featherPx,
    DetectionShape shape,
    float outlineWidthPx,
    float paddingPx,
    uint64_t generation,
    ResultCallback callback) {
    Job job;
    job.type = JobType::MaskBuild;
    job.cancelled = std::make_shared<std::atomic_bool>(false);
    job.generation = generation;
    job.callback = std::move(callback);
    job.maskWidth = width;
    job.maskHeight = height;
    job.boxes = std::move(boxes);
    job.featherPx = featherPx;
    job.maskShape = shape;
    job.outlineWidthPx = outlineWidthPx;
    job.paddingPx = paddingPx;

    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_stopping) return;
    if (m_activeMaskCancellation) m_activeMaskCancellation->store(true);
    if (m_pendingMask && m_pendingMask->cancelled) m_pendingMask->cancelled->store(true);
    m_activeMaskCancellation = job.cancelled;
    m_pendingMask = std::move(job);
    m_cv.notify_one();
}

void DetectionWorker::cancelScan() {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_activeScanCancellation) m_activeScanCancellation->store(true);
    if (m_pendingScan && m_pendingScan->cancelled) m_pendingScan->cancelled->store(true);
    m_pendingScan.reset();
}

void DetectionWorker::stop() {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_stopping) return;
        m_stopping = true;
        for (const auto& cancellation : {
                 m_activeModelCancellation,
                 m_activeFrameCancellation,
                 m_activeMaskCancellation,
                 m_activeScanCancellation }) {
            if (cancellation) cancellation->store(true);
        }
        m_pendingModel.reset();
        m_pendingFrame.reset();
        m_pendingMask.reset();
        m_pendingScan.reset();
    }
    m_cv.notify_all();
    if (m_thread.joinable()) m_thread.join();
}

std::optional<DetectionWorker::Job> DetectionWorker::takeNextJobLocked() {
    if (m_pendingModel) {
        auto job = std::move(m_pendingModel);
        m_pendingModel.reset();
        return job;
    }
    if (m_pendingFrame) {
        auto job = std::move(m_pendingFrame);
        m_pendingFrame.reset();
        return job;
    }
    if (m_pendingMask) {
        auto job = std::move(m_pendingMask);
        m_pendingMask.reset();
        return job;
    }
    if (m_pendingScan) {
        auto job = std::move(m_pendingScan);
        m_pendingScan.reset();
        return job;
    }
    return std::nullopt;
}

bool DetectionWorker::isStoppingOrCancelled(const Job& job) const {
    if (job.cancelled && job.cancelled->load()) return true;
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_stopping;
}

void DetectionWorker::servicePendingMask() {
    std::optional<Job> mask;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        mask.swap(m_pendingMask);
    }
    if (mask) processMaskBuild(*mask);
}

void DetectionWorker::applySettings(const DetectionWorkerSettings& settings) {
    m_detector.setSensitivity(settings.sensitivity);
    m_detector.setMinArea(settings.minArea);
    m_detector.setYoloConfidence(settings.yoloConfidence);
    m_detector.setYoloNmsThreshold(settings.yoloNmsThreshold);
    m_detector.setPreferOpenCL(settings.preferOpenCL);
    // Zero is meaningful: restore the current model's automatic compatibility
    // input size. Omitting it here retained an earlier manual resolution.
    m_detector.setYoloInputSize(settings.yoloInputSize);
    m_detector.setIncludeMotionRegions(settings.includeMotionRegions);
    m_detector.setAllowedClasses(settings.allowedClasses, settings.classFilterEnabled);
}

void DetectionWorker::deliver(const Job& job, DetectionWorkerResult&& result) const {
    if (job.callback) job.callback(std::move(result));
}

void DetectionWorker::processModelLoad(const Job& job) {
    if (isStoppingOrCancelled(job)) return;

    std::string error;
    const bool loaded = m_detector.setYoloModel(job.sourcePath, &error);
    if (loaded) applySettings(job.settings);
    if (isStoppingOrCancelled(job)) return;

    DetectionWorkerResult result;
    result.type = DetectionWorkerResultType::ModelLoaded;
    result.generation = job.generation;
    result.success = loaded;
    result.modelReady = loaded;
    result.status = loaded ? m_detector.status() : error;
    result.modelPath = job.sourcePath;
    if (loaded) {
        result.classNames = m_detector.classNames();
        result.classSource = m_detector.classSource();
    }
    deliver(job, std::move(result));
}

void DetectionWorker::processFrameDetection(const Job& job, bool decodeSourceFrame) {
    if (isStoppingOrCancelled(job)) return;

    std::shared_ptr<const DecodedVideoFrame> frame = job.frame;
    std::shared_ptr<DecodedVideoFrame> decodedFrame;
    if (decodeSourceFrame) {
        VideoDecoder decoder;
        decodedFrame = std::make_shared<DecodedVideoFrame>();
        if (!decoder.openFile(job.sourcePath, false, false) ||
            !decoder.decodeFrameAt(job.sourceTime, *decodedFrame)) {
            if (isStoppingOrCancelled(job)) return;
            DetectionWorkerResult result;
            result.type = DetectionWorkerResultType::FrameDetected;
            result.generation = job.generation;
            result.sourceClipId = job.sourceClipId;
            result.sourceTime = job.sourceTime;
            result.success = false;
            result.status = "Could not decode a frame for object detection.";
            deliver(job, std::move(result));
            return;
        }
        frame = decodedFrame;
    }

    if (!frame || frame->rgbData.empty() || frame->width <= 0 || frame->height <= 0) {
        DetectionWorkerResult result;
        result.type = DetectionWorkerResultType::FrameDetected;
        result.generation = job.generation;
        result.sourceClipId = job.sourceClipId;
        result.sourceTime = job.sourceTime;
        result.success = false;
        result.status = "No usable RGB frame is available for object detection.";
        deliver(job, std::move(result));
        return;
    }

    if (job.resetTracking || m_resetAfterScan) {
        m_detector.reset();
        m_resetAfterScan = false;
    }
    applySettings(job.settings);
    auto detections = m_detector.detectFrame(*frame);
    if (isStoppingOrCancelled(job)) return;

    DetectionWorkerResult result;
    result.type = DetectionWorkerResultType::FrameDetected;
    result.generation = job.generation;
    result.sourceClipId = job.sourceClipId;
    result.sourceTime = job.sourceTime;
    result.width = frame->width;
    result.height = frame->height;
    result.status = m_detector.status();
    result.detections = std::move(detections);
    deliver(job, std::move(result));
}

void DetectionWorker::processMaskBuild(const Job& job) {
    if (isStoppingOrCancelled(job)) return;
    auto mask = Detector::buildMaskFromBoxes(
        job.maskWidth, job.maskHeight, job.boxes, job.featherPx,
        job.maskShape, job.outlineWidthPx, job.paddingPx);
    if (isStoppingOrCancelled(job)) return;

    DetectionWorkerResult result;
    result.type = DetectionWorkerResultType::MaskBuilt;
    result.generation = job.generation;
    result.width = job.maskWidth;
    result.height = job.maskHeight;
    result.mask = std::move(mask);
    deliver(job, std::move(result));
}

void DetectionWorker::processClipScan(const Job& job) {
    // The scan owns tracking until completion. Reset before the next live frame.
    m_resetAfterScan = true;
    DetectionWorkerResult result;
    result.generation = job.generation;
    result.sourceClipId = job.sourceClipId;
    const auto finish = [&](bool success, std::string message) {
        result.type = DetectionWorkerResultType::ScanFinished;
        result.success = success;
        result.status = std::move(message);
        deliver(job, std::move(result));
    };
    const auto cancelled = [&] { return isStoppingOrCancelled(job); };
    VideoDecoder decoder;
    if (!decoder.openFile(job.sourcePath, false, false)) {
        finish(false, "Could not open the video for scanning.");
        return;
    }
    decoder.setSequentialScan(true);
    if (cancelled()) return;
    m_detector.reset();
    applySettings(job.settings);
    const double first = job.sourceTime;
    const double end = first + job.sourceDuration;
    const double interval = job.sampleInterval;
    const double count = std::ceil(job.sourceDuration / interval - 1e-8);
    if (!std::isfinite(count) || count < 1 || count > 2147483647 || first >= decoder.getDuration()) {
        finish(false, "Invalid scan range. Check the clip trim and sampling interval.");
        return;
    }
    result.type = DetectionWorkerResultType::ScanStarted;
    result.sampleCount = static_cast<int>(count);
    result.status = "Scanning video…";
    deliver(job, DetectionWorkerResult(result));
    DecodedVideoFrame frame;
    double previousPts = -1.0;
    std::vector<DetectionBox> boxes;
    for (int i = 0; i < result.sampleCount; ++i) {
        if (cancelled()) return;
        servicePendingMask();
        const double time = first + i * interval; // exclusive clip out-point
        if (time >= end) break;
        if (!decoder.decodeFrameAt(time, frame, cancelled) || frame.rgbData.empty()) {
            if (cancelled()) return;
            finish(false, "Could not decode sample " + std::to_string(i + 1) + " at " + std::to_string(time) + " s.");
            return;
        }
        // At short intervals several requests may hit the exact same PTS.
        // Reuse that result without advancing the tracker on a duplicate frame.
        if (i == 0 || frame.timestamp != previousPts) {
            boxes = m_detector.detectFrame(frame);
            previousPts = frame.timestamp;
            const std::string status = m_detector.status();
            if (m_detector.yoloReady() && !status.starts_with("YOLO CPU") && !status.starts_with("YOLO OpenCL")) {
                finish(false, status);
                return;
            }
        }
        if (cancelled()) return;
        result.sampleIndex = i + 1;
        result.progress = static_cast<float>(i + 1) / result.sampleCount;
        result.sourceTime = time;
        result.width = frame.width;
        result.height = frame.height;
        result.type = DetectionWorkerResultType::ScanSample;
        DetectionWorkerResult sample = result;
        sample.detections = boxes;
        sample.status = m_detector.status();
        deliver(job, std::move(sample));
    }
    if (!cancelled()) finish(true, "Scan complete.");
}

void DetectionWorker::workerLoop() {
    while (true) {
        std::optional<Job> job;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_cv.wait(lock, [this] {
                return m_stopping || m_pendingModel || m_pendingFrame || m_pendingMask || m_pendingScan;
            });
            if (m_stopping) return;
            job = takeNextJobLocked();
        }
        if (!job || isStoppingOrCancelled(*job)) continue;

        switch (job->type) {
        case JobType::ModelLoad:
            processModelLoad(*job);
            break;
        case JobType::FrameDetection:
            processFrameDetection(*job, false);
            break;
        case JobType::SourceFrameDetection:
            processFrameDetection(*job, true);
            break;
        case JobType::MaskBuild:
            processMaskBuild(*job);
            break;
        case JobType::ClipScan:
            processClipScan(*job);
            break;
        }
    }
}
