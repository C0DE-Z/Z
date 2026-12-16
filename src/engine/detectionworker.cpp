#include "detectionworker.h"

#include "engine/videodecoder.h"

#include <algorithm>
#include <cmath>
#include <utility>
#ifdef Z_HAS_OPENCV_DNN
#include <opencv2/imgproc.hpp>
#endif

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
    m_scanPaused = false;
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

void DetectionWorker::pauseScan(bool paused) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_scanPaused = paused;
    m_cv.notify_all();
}

void DetectionWorker::cancelScan() {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_activeScanCancellation) m_activeScanCancellation->store(true);
    if (m_pendingScan && m_pendingScan->cancelled) m_pendingScan->cancelled->store(true);
    m_pendingScan.reset();
    m_scanPaused = false;
    m_cv.notify_all();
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
    m_detector.setPreferOpenCL(job.settings.preferOpenCL);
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
        result.inputSize = m_detector.yoloDefaultInputSize();
        result.inputFixed = m_detector.yoloInputFixed();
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
    auto detections = m_detector.detectFrame(*frame, true);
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

#ifdef Z_HAS_OPENCV_DNN
namespace {
// Translation-only feature tracking. A short-term patch follows appearance
// changes, while the seed patch and reverse check guard against drift.
struct PatchTracker {
    cv::Mat seed, previous;
    cv::Point center, velocity;
    int radius = 0;
    float quality = 1;

    bool update(const cv::Mat& rgb, double x, double y) {
        const cv::Rect bounds(0, 0, rgb.cols, rgb.rows);
        const auto square = [](cv::Point p, int r) {
            return cv::Rect(p.x-r, p.y-r, r*2+1, r*2+1);
        };
        cv::Mat gray;
        cv::cvtColor(rgb, gray, cv::COLOR_RGB2GRAY);
        if (seed.empty()) {
            center = {cvRound(x * rgb.cols), cvRound(y * rgb.rows)};
            radius = std::clamp(rgb.rows / 36, 16, 40);
            const auto roi = square(center, radius);
            if ((roi & bounds) != roi) return false;
            seed = gray(roi).clone();
            cv::Scalar mean, deviation;
            cv::meanStdDev(seed, mean, deviation);
            if (deviation[0] < 7) return false;
        } else {
            const auto search = square(center, radius * 5) & bounds;
            const auto match = [&](const cv::Mat& image, const cv::Mat& patch, cv::Point predicted, double& score) {
                cv::Mat scores;
                cv::matchTemplate(image(search), patch, scores, cv::TM_CCOEFF_NORMED);
                // Disambiguate repeated textures in favour of small motion,
                // but evaluate confidence using the original correlation.
                cv::Point location;
                double best = -2.0;
                score = -1.0;
                for (int row = 0; row < scores.rows; ++row) {
                    const float* values = scores.ptr<float>(row);
                    for (int col = 0; col < scores.cols; ++col) {
                        const double dx = col + search.x + radius - predicted.x;
                        const double dy = row + search.y + radius - predicted.y;
                        const double rank = values[col] - 0.02 * (dx*dx + dy*dy) / (radius*radius);
                        if (rank > best) {
                            best = rank;
                            score = values[col];
                            location = cv::Point(col, row);
                        }
                    }
                }
                return location + search.tl() + cv::Point(radius, radius);
            };
            double score, reverseScore;
            const auto next = match(gray, previous(square(center, radius)), center + velocity, score);
            const auto candidate = gray(square(next, radius));
            const auto back = match(previous, candidate, center, reverseScore);
            cv::Mat similarity;
            cv::matchTemplate(candidate, seed, similarity, cv::TM_CCOEFF_NORMED);
            quality = float(std::min(score, reverseScore));
            if (quality < 0.72f || cv::norm(back-center) > 2.5 || similarity.at<float>(0,0) < 0.48f) return false;
            velocity = next - center;
            center = next;
        }
        previous = std::move(gray);
        return true;
    }
};
} // namespace
#endif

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
    const bool point = job.settings.followPoint;
    const double interval = point ? 1.0 / std::max(1.0, decoder.getFps()) : job.sampleInterval;
#ifdef Z_HAS_OPENCV_DNN
    PatchTracker tracker;
    cv::Mat lastThumb;
#else
    if (point) {
        finish(false, "Feature tracking requires OpenCV.");
        return;
    }
#endif
    const bool indexed = point || job.settings.everySourceFrame;
    const bool reverse = point && job.settings.backwards;
    std::vector<double> sourcePts;
    if (indexed) {
        result.type = DetectionWorkerResultType::ScanStarted;
        result.status = "Indexing decoded frame timestamps…";
        deliver(job, DetectionWorkerResult(result));
        const double start = reverse ? first - job.sourceDuration : first;
        const double end = reverse ? first + 1e-7 : first + job.sourceDuration;
        if (!decoder.indexFrames(start, end, sourcePts, cancelled)) {
            if (!cancelled()) finish(false, "No usable frames or missing/non-monotonic source timestamps. Previous results kept.");
            return;
        }
        if (reverse) std::reverse(sourcePts.begin(), sourcePts.end());
    }
    const double count = indexed ? double(sourcePts.size()) : std::ceil(job.sourceDuration / interval - 1e-8);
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
    std::vector<DecodedVideoFrame> backwards;
    const auto readAt = [&](double t, DecodedVideoFrame& output) {
        return decoder.decodeFrameAt(t, output, cancelled) && !output.rgbData.empty() &&
            (!indexed || std::abs(output.timestamp - t) <= 1e-7);
    };
    std::vector<DetectionBox> boxes;
    for (int i = 0; i < result.sampleCount; ++i) {
        if (cancelled()) return;
        servicePendingMask();
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_cv.wait(lock, [this, &job] { return !m_scanPaused || m_stopping || job.cancelled->load(); });
        }
        if (cancelled()) return;
        const double time = indexed ? sourcePts[i] : first + i * interval;
        bool ok = true;
        if (reverse) {
            if (backwards.empty()) {
                // Batch reverse reads under a 96 MiB pixel budget. One keyframe
                // seek per chunk rather than one for every point observation.
                const auto bytes = size_t(decoder.getWidth()) * decoder.getHeight() * 4;
                const auto limit = std::clamp<size_t>((96u << 20) / std::max<size_t>(1, bytes), 1, 96);
                const int stop = std::min(result.sampleCount, i + int(limit));
                for (int k = stop - 1; k >= i; --k) {
                    if (!readAt(sourcePts[k], backwards.emplace_back())) { ok = false; break; }
                }
            }
            if (ok) {
                frame = std::move(backwards.back());
                backwards.pop_back();
            }
        } else ok = readAt(time, frame);
        if (!ok) {
            if (cancelled()) return;
            finish(false, "Could not decode sample " + std::to_string(i + 1) + " at " + std::to_string(time) + " s.");
            return;
        }
        // At short intervals several requests may hit the exact same PTS.
        // Reuse that result without advancing the tracker on a duplicate frame.
#ifdef Z_HAS_OPENCV_DNN
        try {
            cv::Mat rgb(frame.height, frame.width, CV_8UC3, frame.rgbData.data());
            cv::Mat thumb;
            cv::resize(rgb, thumb, {32, 18}, 0, 0, cv::INTER_AREA);
            const bool cut = !lastThumb.empty() && cv::norm(thumb, lastThumb, cv::NORM_L1) / (32 * 18 * 3) > 75;
            lastThumb = std::move(thumb);
            if (point) {
                if (cut || !tracker.update(rgb, job.settings.seedX, job.settings.seedY)) {
                    finish(i > 1, cut ? "Stopped at a possible cut." : "Feature lost. Reposition the center on a textured detail.");
                    return;
                }
                DetectionBox feature;
                feature.x = float(tracker.center.x) / frame.width;
                feature.y = float(tracker.center.y) / frame.height;
                feature.confidence = tracker.quality;
                boxes = {feature};
            } else if (cut) {
                m_detector.reset(true); // never recycle IDs across detected shot boundaries
            }
        } catch (const cv::Exception& error) {
            finish(false, std::string("Feature analysis failed: ") + error.what());
            return;
        }
#endif
        if (!point && (i == 0 || frame.timestamp != previousPts)) {
            boxes = m_detector.detectFrame(frame, true);
            previousPts = frame.timestamp;
            const std::string status = m_detector.status();
            if (m_detector.yoloReady() && !status.starts_with("YOLO CPU") &&
                !status.starts_with("YOLO OpenCL") && !status.starts_with("YOLO DirectML")) {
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
        sample.status = point ? "Point match " + std::to_string(int(boxes.front().confidence * 100)) + "%" : m_detector.status();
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
