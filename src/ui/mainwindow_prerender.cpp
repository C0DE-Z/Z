#include "mainwindow.h"

#include "engine/stackpreview.h"
#include "ui/components/sourcemonitor.h"

#include <QApplication>
#include <QProgressDialog>
#include <QScopeGuard>
#include <QScopedValueRollback>
#include <QStatusBar>
#include <algorithm>
#include <cmath>

void MainWindow::clearStackPreviews() {
    // A modal render pumps events for Cancel. Invalidate even the first batch,
    // which is not published to stackPreview yet, if a source changes there.
    ++stackRevision;
    if (!stackPreview) return;
    stackPreview.reset();
    timelinePanel->setStackPreviews({});
    clearStackAct->setEnabled(false);
    lastPlaybackSlot = -1;
    if (!stackRendering && glWidget->showingStackPreview()) scheduleEditPreview();
}

bool MainWindow::tryStackPreview(double time, const ProjectClip& top) {
    const auto grid = Timecode::FrameGrid::fromRate(sequenceFrameRate());
    const auto slot = grid.containing(time);
    if (!stackPreview->contains(slot) || std::abs(grid.seconds(slot) - time) > 1e-6) return false;
    auto& engine = VideoEngine::instance();
    if (!stackPreview->matches(StackPreview::previewSize(sequenceFrameSize(), engine.playbackQuality()), grid)) {
        clearStackPreviews();
        return false;
    }
    auto picture = stackPreview->read(slot);
    if (picture.rgba.isEmpty()) {
        clearStackPreviews();
        statusBar()->showMessage("Could not read stacked previews. Playing the original clips.", 5000);
        return false;
    }
    if (!glWidget->showingStackPreview() || previewPending) engine.suspendPreviewWork();
    setPreviewPending(false);
    retryPlaybackSlot = false;
    activeClipId = QString::fromStdString(top.id);
    activeFilePath = QString::fromStdString(top.filePath);
    const double clipTime = std::clamp(time - top.timelineStart, 0.0, top.sourceDuration);
    glWidget->showStackPreview(std::move(picture.rgba), stackPreview->size(), picture.sourcePts, clipTime);
    ++previewFrameStats.preRendered;
    return true;
}

void MainWindow::renderStackedClips(bool selectionOnly) {
    auto& engine = VideoEngine::instance();
    if (stackRendering || preparingExportFrame || engine.isExportPrefetchEnabled()) return;
    if (liveDetectEnabled || detectionScanInProgress) {
        statusBar()->showMessage("Finish scanning and turn off Live Detection before pre-rendering. Saved scans are supported.", 6000);
        return;
    }
    if (importInProgress || proxyJob || timelinePanel->clipDragActive() || glWidget->isDrawingMask()) {
        statusBar()->showMessage("Finish the current operation before pre-rendering stacked clips.", 5000);
        return;
    }
    const auto selection = selectionOnly ? currentSelection() : std::set<std::string>{};
    if (selectionOnly && selection.empty()) {
        statusBar()->showMessage("Select a video clip to pre-render its overlapping layers.", 4000);
        return;
    }
    refreshAutoSequenceSize();
    const auto grid = Timecode::FrameGrid::fromRate(sequenceFrameRate());
    const auto size = StackPreview::previewSize(sequenceFrameSize(), engine.playbackQuality());
    const auto& project = Project::instance();
    const bool marked = !selectionOnly && markIn >= 0.0 && markOut > markIn;
    const auto ranges = StackPreview::overlaps(project.getTracks(), grid, marked ? markIn : 0.0,
                                               marked ? markOut : project.getDuration(), selection);
    if (ranges.empty()) {
        statusBar()->showMessage("No stacked clips here. Overlap clips on two visible video tracks to pre-render.", 5000);
        return;
    }
    if (stackPreview && !stackPreview->matches(size, grid)) clearStackPreviews();
    const auto cache = stackPreview ? stackPreview : std::make_shared<StackPreview>(size, grid);
    const auto batch = cache->missing(ranges);
    const auto total = StackPreview::count(batch);
    if (!total) {
        statusBar()->showMessage("These stacked clips are already pre-rendered.", 3500);
        return;
    }
    if (total > 1000000 - cache->frameCount()) {
        statusBar()->showMessage("Choose a shorter In/Out range for stacked previews.", 5000);
        return;
    }

    if (isPlaying) togglePlayback();
    if (sourceMonitor && sourceMonitor->isPlaying()) sourceMonitor->togglePlayback();
    const auto revision = stackRevision;
    QString error;
    bool complete = false;
    {
        QScopedValueRollback<bool> busy(stackRendering, true);
        if (!prepareCodecTransitionsForExport() || stackRevision != revision) return;
        QProgressDialog progress("Pre-rendering stacked clips…", "Cancel", 0, int(total), this);
        progress.setWindowTitle("Pre-render Stacked Clips");
        progress.setObjectName("stackRenderProgress");
        progress.setWindowModality(Qt::ApplicationModal);
        progress.setMinimumDuration(0);
        progress.setAutoClose(false);
        progress.setAutoReset(false);
        progress.show();

        // Read exact frames into the off-screen target set. Keep the existing
        // picture on screen, not a slideshow of the frames being written.
        const bool async = engine.isAsyncDecodeEnabled();
        engine.setAsyncDecodeEnabled(false);
        setPreviewPending(false);
        editPreviewQueued = false;
        glWidget->setTimelineDragActive(true);
        const auto restore = qScopeGuard([&] {
            progress.hide();
            glWidget->releaseExportTargets();
            stackRendering = false;
            presentTimeline(currentPlayhead);
            glWidget->setTimelineDragActive(false);
            engine.setAsyncDecodeEnabled(async);
        });
        QElapsedTimer uiClock;
        uiClock.start();
        const auto cancelled = [&] { return progress.wasCanceled() || revision != stackRevision; };
        const auto stop = [&](int done) {
            if (!cancelled() && (done == 0 || done == total || uiClock.elapsed() >= 40)) {
                progress.setLabelText(QString("Pre-rendering stacked clips  ·  %1 × %2\n%3 of %4 frames")
                                          .arg(size.width()).arg(size.height()).arg(done).arg(total));
                progress.setValue(done);
                QApplication::processEvents(QEventLoop::AllEvents, 8);
                uiClock.restart();
            }
            return cancelled();
        };
        qint64 previous = -2;
        const auto render = [&](qint64 slot, StackPreview::Picture& frame) -> QString {
            // Never feed an effect history across a gap in the rendered set.
            if (slot != previous + 1) glWidget->releaseExportTargets();
            previous = slot;
            const auto failure = prepareExportFrame(grid.seconds(slot), cancelled, size);
            if (!failure.isEmpty()) return failure;
            if (!latestDetectionFrame || !glWidget->renderStackPreview(size, frame.rgba)) {
                return QString("Could not render the stacked picture at %1 s.").arg(grid.seconds(slot), 0, 'f', 3);
            }
            frame.sourcePts = glWidget->displayedSourceTimestamp();
            return {};
        };
        complete = cache->append(batch, render, stop, error);
    }
    if (revision != stackRevision) {
        statusBar()->showMessage("Pre-render stopped because the project or its media changed.", 5000);
        return;
    }
    if (!complete) {
        statusBar()->showMessage(error.isEmpty() ? "Stacked preview canceled." : error, 6500);
        return;
    }
    stackPreview = cache;
    // The first edit after rendering must start a fresh undo group even if a
    // very short render completed within the previous slider gesture window.
    transformEditClock.invalidate();
    generatorEditClock.invalidate();
    lastParameterUndoClock.invalidate();
    std::vector<std::pair<double, double>> lines;
    for (const auto& run : cache->ready()) lines.emplace_back(grid.seconds(run.first), grid.seconds(run.end));
    timelinePanel->setStackPreviews(std::move(lines));
    clearStackAct->setEnabled(true);
    statusBar()->showMessage(QString("Pre-rendered %1 frames. Green sections play from cache (%2 MB).")
                                .arg(total).arg(cache->bytes() / 1048576.0, 0, 'f', 1), 5500);
}
