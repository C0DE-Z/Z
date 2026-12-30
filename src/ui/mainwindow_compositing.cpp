#include "mainwindow.h"
#include "ui/thememanager.h"
#include "ui/dialoglayout.h"
#include "ui/editorcontrols.h"
#include "core/audiotransitions.h"
#include "core/appstate.h"
#include "core/effectmasks.h"
#include "core/timecode.h"
#include "engine/videoengine.h"
#include "engine/stackpreview.h"
#include "engine/builtintransitions.h"
#include "engine/generators.h"
#include "ui/components/generatorpanel.h"
#include "ui/components/scopespanel.h"

#include <QCheckBox>
#include <QColorDialog>
#include <QUuid>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFileInfo>
#include <QFormLayout>
#include <QLocale>
#include <QPushButton>
#include <QSignalBlocker>
#include <QLabel>
#include <QJsonArray>
#include <QSpinBox>
#include <QStatusBar>
#include <QScrollArea>
#include <QSettings>
#include <QDockWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace {

std::string clipKeyOf(const ProjectClip& clip) {
    return clip.mediaId.empty() ? clip.id : clip.mediaId;
}

// the transition playing on `track` at `time`, with its two (enabled) clips
bool activeTransitionAt(const TimelineTrack& track, double time, const ProjectTransition*& transition,
                        const ProjectClip*& left, const ProjectClip*& right) {
    for (const auto& trans : track.transitions) {
        if (time < trans.cutTime - trans.duration * 0.5 || time >= trans.cutTime + trans.duration * 0.5) continue;
        const ProjectClip* a = nullptr;
        const ProjectClip* b = nullptr;
        for (const auto& c : track.clips) {
            if (c.id == trans.leftClipId) a = &c;
            if (c.id == trans.rightClipId) b = &c;
        }
        if (!a || !b || !a->enabled || !b->enabled) continue;
        const double start = trans.cutTime - trans.duration / 2.0;
        const double end = trans.cutTime + trans.duration / 2.0;
        if (time >= start && time < end) {
            transition = &trans;
            left = a;
            right = b;
            return true;
        }
    }
    return false;
}

} // namespace

void MainWindow::refreshAutoSequenceSize() {
    // generated clips, photos and gifs follow the sequence size and cannot define it.
    // a phone photo would otherwise make a 4032x3024 sequence at a made up 25 fps
    const ProjectClip* first = nullptr;
    auto& engine = VideoEngine::instance();
    for (const auto& track : Project::instance().getTracks()) {
        if (track.type == TimelineTrackType::Audio) continue;
        for (const auto& clip : track.clips) {
            if (!clip.generator.empty() || engine.isPicture(clipKeyOf(clip))) continue;
            if (!first || clip.timelineStart < first->timelineStart - 1e-9) first = &clip;
        }
    }
    int width = 0;
    int height = 0;
    const std::string key = first ? clipKeyOf(*first) : std::string();
    if (first && VideoEngine::instance().getVideoSize(key, width, height) && width > 0 && height > 0) {
        autoSequenceSize = QSize(width, height);
        const double fps = VideoEngine::instance().getFps(key);
        autoSequenceFps = fps > 0.0 ? fps : 0.0;
    } else {
        // no footage (or not loaded yet): the defaults, never another
        // project's size
        autoSequenceSize = QSize();
        autoSequenceFps = 0.0;
    }
}

QSize MainWindow::sequenceFrameSize() const {
    const auto& settings = Project::instance().sequence();
    if (settings.hasFrameSize()) return QSize(settings.width, settings.height);
    if (autoSequenceSize.isValid() && !autoSequenceSize.isEmpty()) return autoSequenceSize;
    return QSize(1920, 1080);
}

double MainWindow::sequenceFrameRate() const {
    const auto& settings = Project::instance().sequence();
    if (settings.fps > 0.0) return settings.fps;
    return autoSequenceFps > 0.0 ? autoSequenceFps : 30.0;
}

void MainWindow::updateMonitorSourceSize(const std::string&) {
    // the monitor shows the sequence frame: its aspect ratio, and 100% zoom
    // is its size. clips of another shape are fitted inside it
    refreshAutoSequenceSize();
    const QSize frame = sequenceFrameSize();
    if (timelinePanel) timelinePanel->setSequenceRate(sequenceFrameRate());
    if (programMonitor && frame.isValid()) programMonitor->setSourceSize(frame.width(), frame.height());
}

void MainWindow::openSequenceSettings() {
    refreshAutoSequenceSize();
    auto& settings = Project::instance().sequence();
    QDialog dialog(this);
    dialog.setObjectName("sequenceSettingsDialog");
    dialog.setWindowTitle("Sequence Settings");
    auto* layout = new QVBoxLayout(&dialog);
    auto* automatic = new QCheckBox("Automatic: match the first video clip", &dialog);
    automatic->setObjectName("sequenceAutomatic");
    automatic->setChecked(settings.isAutomatic());
    layout->addWidget(automatic);
    auto* form = new QFormLayout();
    form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    auto* preset = new FocusWheel<QComboBox>(&dialog);
    preset->setObjectName("sequencePreset");
    struct Preset {
        const char* name;
        int width;
        int height;
    };
    const Preset presets[] = {
        {"Custom", 0, 0},
        {"4K UHD 3840 x 2160", 3840, 2160},
        {"1080p HD 1920 x 1080", 1920, 1080},
        {"720p HD 1280 x 720", 1280, 720},
        {"Vertical 1080 x 1920", 1080, 1920},
        {"Square 1080 x 1080", 1080, 1080},
        {"4:5 Portrait 1080 x 1350", 1080, 1350},
        {"DCI 4K 4096 x 2160", 4096, 2160},
    };
    for (const Preset& p : presets) preset->addItem(p.name, QSize(p.width, p.height));
    auto* width = new FocusWheel<QSpinBox>(&dialog);
    width->setObjectName("sequenceWidth");
    width->setRange(16, 16384);
    auto* height = new FocusWheel<QSpinBox>(&dialog);
    height->setObjectName("sequenceHeight");
    height->setRange(16, 16384);
    auto* fps = new FocusWheel<QComboBox>(&dialog);
    fps->setObjectName("sequenceFps");
    fps->setEditable(true);
    fps->setInsertPolicy(QComboBox::NoInsert);
    fps->setToolTip("Choose a frame rate or type an exact value, such as 23.976.");
    for (const char* rate : {"23.976", "24", "25", "29.97", "30", "50", "59.94", "60", "120"}) fps->addItem(rate);
    const QSize current = sequenceFrameSize();
    width->setValue(current.width());
    height->setValue(current.height());
    const double currentRate = sequenceFrameRate();
    const auto rateText = QString::number(currentRate, 'g', QLocale::FloatingPointShortest);
    fps->setCurrentIndex(fps->findText(rateText));
    if (fps->currentIndex() < 0) fps->setEditText(rateText);
    form->addRow("Preset", preset);
    form->addRow("Frame width", width);
    form->addRow("Frame height", height);
    form->addRow("Frame rate (fps)", fps);
    layout->addLayout(form);
    const auto guidance = tr("Clips fit inside the frame by default. Use Motion to fill the frame, move or rotate them.");
    auto* note = new QLabel(guidance, &dialog);
    note->setWordWrap(true);
    note->setProperty("zRole", "hint");
    layout->addWidget(note);
    auto* error = new QLabel(tr("Enter a frame rate above 0 and up to 1000 fps."), &dialog);
    error->setObjectName("sequenceRateError");
    error->setProperty("zRole", "warning");
    error->setWordWrap(true);
    layout->addWidget(error);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    layout->addWidget(buttons);

    const auto rate = [&] {
        QString text = fps->currentText().trimmed();
        const auto decimal = fps->locale().decimalPoint();
        if (decimal != ".") text.replace(decimal, ".");
        bool ok = false;
        const double value = text.toDouble(&ok);
        return ok && std::isfinite(value) && value > 0.0 && value <= 1000.0 ? value : 0.0;
    };
    const auto validate = [&] {
        const bool valid = automatic->isChecked() || rate() > 0.0;
        error->setVisible(!valid);
        note->setVisible(valid);
        fps->setAccessibleDescription(valid ? fps->toolTip() : error->text());
        buttons->button(QDialogButtonBox::Ok)->setEnabled(valid);
    };
    const auto syncEnabled = [&] {
        const bool manual = !automatic->isChecked();
        preset->setEnabled(manual);
        width->setEnabled(manual);
        height->setEnabled(manual);
        fps->setEnabled(manual);
        validate();
    };
    const auto syncPreset = [&] {
        QSignalBlocker block(preset);
        const int index = preset->findData(QSize(width->value(), height->value()));
        preset->setCurrentIndex(std::max(index, 0));
    };
    connect(automatic, &QCheckBox::toggled, &dialog, syncEnabled);
    connect(fps, &QComboBox::currentTextChanged, &dialog, validate);
    connect(width, &QSpinBox::valueChanged, &dialog, syncPreset);
    connect(height, &QSpinBox::valueChanged, &dialog, syncPreset);
    connect(preset, &QComboBox::currentIndexChanged, &dialog, [&](int index) {
        const QSize size = preset->itemData(index).toSize();
        if (size.isEmpty()) return;
        QSignalBlocker blockWidth(width);
        QSignalBlocker blockHeight(height);
        width->setValue(size.width());
        height->setValue(size.height());
    });
    syncEnabled();
    syncPreset();
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    DialogLayout::fit(&dialog, dialog.sizeHint().expandedTo(QSize(380, 0)));
    if (dialog.exec() != QDialog::Accepted) return;

    SequenceSettings next;
    if (!automatic->isChecked()) {
        next.width = width->value();
        next.height = height->value();
        next.fps = rate();
        if (next.fps == 0.0) return;
        if (!settings.isAutomatic() && current == QSize(next.width, next.height) && next.fps == currentRate) return;
    }
    if (next.width == settings.width && next.height == settings.height && std::abs(next.fps - settings.fps) < 1e-9) return;
    AppState::instance().pushUndoState("Sequence settings");
    settings = next;
    onTimelineScrubbed(currentPlayhead);
    const QSize frame = sequenceFrameSize();
    statusBar()->showMessage(QString("Sequence: %1 x %2 at %3 fps%4.").arg(frame.width()).arg(frame.height())
                                 .arg(sequenceFrameRate(), 0, 'g', 6).arg(settings.isAutomatic() ? " (automatic)" : ""), 4000);
}

QSize MainWindow::clipSourceSize(const ProjectClip& clip, bool* mayHaveAlpha) const {
    if (!clip.generator.empty()) {
        if (mayHaveAlpha) {
            *mayHaveAlpha = clip.generator != Generators::kBars;
            if (clip.generator == Generators::kColor || clip.generator == Generators::kCountdown) {
                const auto key = clip.generator == Generators::kColor ? "color" : "backgroundColor";
                const QColor fill(clip.generatorSettings.value(key).toString());
                *mayHaveAlpha = fill.isValid() && fill.alpha() < 255;
            }
        }
        return sequenceFrameSize();
    }
    int width = 0;
    int height = 0;
    if (VideoEngine::instance().getVideoSize(clipKeyOf(clip), width, height, mayHaveAlpha) && width > 0 && height > 0) {
        return QSize(width, height);
    }
    return QSize();
}

GLWidget::LayerComposite MainWindow::layerCompositeFor(const TimelineTrack& track, const ProjectClip& clip, double time) const {
    GLWidget::LayerComposite composite;
    const double content = std::clamp(clip.contentAtTimeline(time), 0.0, std::max(0.0, clip.sourceSpan()));
    composite.transform = clip.transform.sample(content);
    composite.premultiplied = clip.premultipliedAlpha;
    composite.transform.opacity *= track.opacity;
    if (track.blend != BlendMode::Normal) composite.transform.blend = track.blend;
    const QSize source = clipSourceSize(clip, &composite.sourceMayHaveAlpha);
    if (source.isValid()) {
        composite.sourceWidth = source.width();
        composite.sourceHeight = source.height();
    }
    return composite;
}

bool MainWindow::layerCoversFrame(const TimelineTrack& track, const ProjectClip& clip,
                                  const GLWidget::LayerComposite& composite) const {
    if (composite.sourceMayHaveAlpha) return false;
    const auto canvas = preparingExportFrame ? exportCanvas : glWidget->previewRenderSize();
    if (!composite.fillsCanvas(canvas)) return false;
    const auto cutsOut = [](const std::vector<ClipMask>& masks) {
        return std::any_of(masks.begin(), masks.end(), [](const ClipMask& m) { return m.enabled && m.maskSourceClip; });
    };
    if (cutsOut(clip.masks) || cutsOut(track.layerMasks)) return false;
    const auto changesAlpha = [](const AppliedEffect& effect) {
        if (!effect.enabled) return false;
        const auto& id = effect.pluginId;
        return id == "crop" || id == "transform_effect" || id == "ultra_key" || id == "non_red_key" ||
               id == "luma_key" || id == "crt" || id == "corner_pin" || id == "barrel_roll" ||
               id == "lens_distortion" || id == "fisheye" || id == "pulse_zoom";
    };
    return std::none_of(clip.effects.begin(), clip.effects.end(), changesAlpha) &&
           std::none_of(track.layerEffects.begin(), track.layerEffects.end(), changesAlpha);
}

// only for moves and removals: no parameter or media edits, and no retained model pointers
MainWindow::EditView MainWindow::visibleEditView() const {
    EditView view;
    view.frame = sequenceFrameSize();
    view.fps = sequenceFrameRate();
    const auto& tracks = Project::instance().getTracks();
    for (auto row = tracks.rbegin(); row != tracks.rend(); ++row) {
        if (row->hidden || row->type == TimelineTrackType::Audio) continue;
        for (const auto& tr : row->transitions) {
            if (currentPlayhead >= tr.cutTime - tr.duration * 0.5 && currentPlayhead < tr.cutTime + tr.duration * 0.5) {
                view.transition = true;
                return view;
            }
        }
        for (const auto& clip : row->clips) {
            if (!clip.enabled || currentPlayhead < clip.timelineStart ||
                currentPlayhead >= clip.timelineStart + clip.sourceDuration) continue;
            view.layers.push_back({row->id, clip.id, clip.timelineStart});
            if (clip.generator == Generators::kAdjustment) continue;
            if (layerCoversFrame(*row, clip, layerCompositeFor(*row, clip, currentPlayhead))) return view;
            break;
        }
    }
    return view;
}

std::shared_ptr<const DecodedVideoFrame> MainWindow::stagedFrame(const std::string& key, double time) const {
    const auto found = previewFrames.find({key, time});
    return found == previewFrames.end() ? nullptr : found->second;
}

void MainWindow::clearProgramPicture() {
    if (!latestDetectionFrameClipId.isEmpty()) {
        ++detectionGeneration;
        latestDetectionFrame.reset();
        latestDetectionFrameClipId.clear();
        latestDetectionFrameSourceTime = -1;
        applyDetectionResults({}, {}, -1, 0, 0);
    }
    activeClipId.clear();
    activeFilePath.clear();
    glWidget->clearFrame();
    glWidget->setDecoderEffects({});
    glWidget->setActiveEffects({});
    glWidget->setClipMasks({}, 0.0);
    glWidget->setLayerMasks({}, 0.0);
    glWidget->setUnderlays({});
    glWidget->setOverlays({});
    glWidget->setTopComposite({});
}

void MainWindow::clearPreviewNotice() {
    if (previewNotice.isEmpty()) return;
    if (statusBar()->currentMessage() == previewNotice) statusBar()->clearMessage();
    previewNotice.clear();
    failedPreviewSource.clear();
}

void MainWindow::showPreviewFailure(const std::string& source, double time) {
    clearProgramPicture();
    if (!previewNotice.isEmpty() && failedPreviewSource == source) {
        if (!isPlaying && statusBar()->currentMessage().isEmpty()) statusBar()->showMessage(previewNotice, 6000);
        return;
    }
    failedPreviewSource = source;
    const auto* item = Project::instance().findMedia(source);
    const QString path = item ? QString::fromStdString(item->filePath) : QString();
    const auto file = QFileInfo(path).fileName();
    const auto name = file.isEmpty() ? QStringLiteral("This clip") :
        statusBar()->fontMetrics().elidedText(file, Qt::ElideMiddle, std::clamp(width() / 4, 120, 300));
    previewNotice = item && offlineMedia.contains(item->filePath)
        ? QString("%1 is offline. Restore the file, then double-click it in Project.").arg(name)
        : QString("Cannot read %1 at %2 s. Check the source file in Project.").arg(name, QString::number(time, 'f', 3));
    qWarning() << "[Preview] Cannot decode" << QString::fromStdString(source) << path << "at" << time;
    statusBar()->showMessage(previewNotice, 6000);
}

double MainWindow::pictureSourceTime(const ProjectClip& clip, double time, bool handles) {
    double local = time - clip.timelineStart;
    if (!handles) local = std::clamp(local, 0.0, clip.sourceDuration);
    const double source = std::max(0.0, clip.timeMap().sourceAt(local));
    if (!clip.speed.reverse || !clip.generator.empty()) return source;
    return VideoEngine::instance().frameBefore(clipKeyOf(clip), source);
}

// only predict the next simple overlay on a currently single-layer run.
// never evaluate future effects here: that would mutate the live decoder
VideoEngine::FrameKey MainWindow::upcomingShadow(double time, const TimelineTrack& base,
                                                const ProjectClip& clip) const {
    if (shuttleRate != 1.0 || clip.mediaId.empty()) return {};
    constexpr double leadSeconds = 0.35;
    const double end = std::min(time + leadSeconds, clip.timelineStart + clip.sourceDuration);
    const auto& tracks = Project::instance().getTracks();
    const ProjectClip* next = nullptr;
    const TimelineTrack* overlay = nullptr;
    for (auto row = &base + 1; row != tracks.data() + tracks.size(); ++row) {
        if (row->hidden || row->type == TimelineTrackType::Audio) continue;
        for (const auto& item : row->clips) {
            if (!item.enabled || item.timelineStart <= time || item.timelineStart >= end ||
                item.generator == Generators::kAdjustment) continue;
            if (!next || item.timelineStart < next->timelineStart) {
                next = &item;
                overlay = row;
            }
        }
    }
    if (!next || next->mediaId != clip.mediaId || !next->generator.empty() ||
        !overlay->transitions.empty() || !base.transitions.empty() || offlineMedia.contains(next->filePath)) return {};
    const auto grid = Timecode::FrameGrid::fromRate(sequenceFrameRate());
    auto slot = grid.containing(next->timelineStart);
    if (grid.seconds(slot) < next->timelineStart) ++slot;
    const double cut = grid.seconds(slot);
    if (cut >= clip.timelineStart + clip.sourceDuration || cut >= next->timelineStart + next->sourceDuration ||
        (markIn >= 0.0 && markOut > markIn && cut >= markOut) || (stackPreview && stackPreview->contains(slot))) return {};
    const auto composite = layerCompositeFor(*overlay, *next, cut);
    if (composite.transform.opacity <= 0.0 || layerCoversFrame(*overlay, *next, composite)) return {};
    const auto source = pictureSourceTime(*next, cut);
    if (std::abs(pictureSourceTime(clip, cut) - source) < 1e-9) return {};
    return {clip.mediaId, source};
}

bool MainWindow::stagePreview(double time, const TimelineTrack* top, const ProjectClip* clip,
                              const ProjectTransition* transition, const ProjectClip* left, const ProjectClip* right) {
    auto& engine = VideoEngine::instance();
    const auto direct = [&] {
        engine.cancelPreview();
        setPreviewPending(false);
        return true;
    };
    if (!top || preparingExportFrame || engine.isExportPrefetchEnabled() || !engine.isAsyncDecodeEnabled() ||
        (transition && BuiltinTransitions::isCodecTransition(transition->pluginId))) return direct();

    std::vector<VideoEngine::FrameKey> sources;
    std::string failed;
    bool hasLowerSource = false;
    const auto include = [&](const TimelineTrack& track, const ProjectClip& item, bool handles) {
        if (!item.generator.empty() || !failed.empty()) return;
        const auto id = clipKeyOf(item);
        if (offlineMedia.contains(item.filePath)) {
            failed = id;
            return;
        }
        if (&track != top) hasLowerSource = true;
        // decoder settings invalidate the cache. resolve them before holding any source frames
        computeLayerEffects(time, track, item, handles);
        if (!engine.isClipCacheable(id)) return;
        const VideoEngine::FrameKey key{id, pictureSourceTime(item, time, handles)};
        if (std::find(sources.begin(), sources.end(), key) == sources.end()) sources.push_back(key);
    };
    if (transition) {
        include(*top, *left, true);
        include(*top, *right, true);
    } else if (clip) {
        include(*top, *clip, false);
    }
    if (!clip || !layerCoversFrame(*top, *clip, layerCompositeFor(*top, *clip, time))) {
        const auto& tracks = Project::instance().getTracks();
        for (auto row = top; row != tracks.data();) {
            const auto& track = *--row;
            if (track.hidden || track.type == TimelineTrackType::Audio) continue;
            const ProjectClip* a = nullptr;
            const ProjectClip* b = nullptr;
            const ProjectTransition* trans = nullptr;
            if (activeTransitionAt(track, time, trans, a, b)) {
                if (BuiltinTransitions::isCodecTransition(trans->pluginId)) {
                    include(track, time < trans->cutTime ? *a : *b, false);
                } else {
                    include(track, *a, true);
                    include(track, *b, true);
                }
                continue;
            }
            const auto found = std::find_if(track.clips.begin(), track.clips.end(), [time](const ProjectClip& c) {
                return c.enabled && time >= c.timelineStart && time < c.timelineStart + c.sourceDuration;
            });
            if (found == track.clips.end() || found->generator == Generators::kAdjustment) continue;
            include(track, *found, false);
            if (layerCoversFrame(track, *found, layerCompositeFor(track, *found, time))) break;
        }
    }
    if (!failed.empty()) {
        direct();
        ++previewFrameStats.missing;
        showPreviewFailure(failed, time);
        return false;
    }
    if (sources.empty()) return direct();
    const bool single = !hasLowerSource && !transition && sources.size() == 1 && clip && clip->generator.empty();
    // do not attach a new foreground stack to a previous clip's picture on a cold cut
    if (single && isPlaying && latestDetectionFrame && latestDetectionFrameClipId == QString::fromStdString(clip->id)) {
        engine.primePreviewShadow(upcomingShadow(time, *top, *clip));
        setPreviewPending(false);
        return true;
    }
    if (single) {
        const auto& [id, sourceTime] = sources.front();
        if (auto frame = engine.tryGetCachedFramePtr(id, sourceTime)) {
            previewFrames.emplace(sources.front(), std::move(frame));
            engine.requestFrameAsync(id, sourceTime);
            return direct();
        }
    }

    const auto state = engine.requestPreview(sources, previewFrames, failed);
    if (state == VideoEngine::PreviewState::Pending) {
        ++previewFrameStats.deferred;
        setPreviewPending(true, time);
        return false;
    }
    setPreviewPending(false);
    if (state == VideoEngine::PreviewState::Failed) {
        ++previewFrameStats.missing;
        showPreviewFailure(failed, time);
        return false;
    }
    if (single) engine.requestFrameAsync(sources[0].first, sources[0].second);
    return true;
}

std::shared_ptr<const DecodedVideoFrame> MainWindow::underlayFrame(const std::string& clipKey, double sourceTime) {
    if (auto frame = stagedFrame(clipKey, sourceTime)) return frame;
    auto& engine = VideoEngine::instance();
    const bool prefetch = underlayPrefetchFree && engine.isAsyncDecodeEnabled() && engine.isClipCacheable(clipKey);
    if (prefetch) underlayPrefetchFree = false;
    std::shared_ptr<const DecodedVideoFrame> frame = engine.tryGetCachedFramePtr(clipKey, sourceTime);
    if (!frame && prefetch && isPlaying) {
        const double fps = std::max(1.0, engine.getFps(clipKey));
        frame = engine.tryGetCachedFrameAtOrBefore(clipKey, sourceTime, 3.0 / fps);
        if (frame) ++previewFrameStats.nearest;
    }
    if (!frame && prefetch && preparingExportFrame && engine.isExportPrefetchEnabled()) {
        frame = engine.waitForFrame(clipKey, sourceTime, kExportFrameWaitMs);
    }
    if (!frame) {
        auto decoded = engine.getFramePtr(clipKey, sourceTime);
        if (decoded && !decoded->rgbData.empty() && decoded->width > 0) frame = std::move(decoded);
    }
    if (prefetch) engine.requestFrameAsync(clipKey, sourceTime);
    if (!frame && preparingExportFrame) {
        exportLayerError = QString("Missing video layer %1 at source %2 s.")
            .arg(QString::fromStdString(clipKey)).arg(sourceTime, 0, 'f', 3);
    }
    return frame;
}

bool MainWindow::clipFrameAt(const ProjectClip& clip, double timelineTime, double sourceTime, DecodedVideoFrame& out) {
    if (!clip.generator.empty()) {
        const auto frame = layerFrame(clip, timelineTime);
        if (!frame || frame->rgbData.empty()) return false;
        out = *frame;
        return true;
    }
    if (auto frame = stagedFrame(clipKeyOf(clip), sourceTime)) {
        out = *frame;
        return true;
    }
    return VideoEngine::instance().getFrame(clipKeyOf(clip), sourceTime, out);
}

std::shared_ptr<const DecodedVideoFrame> MainWindow::layerFrame(const ProjectClip& clip, double time) {
    if (clip.generator == Generators::kSpatial) return spatialLayer(clip, time);
    if (!clip.generator.empty()) {
        const auto clock = clip.generatorTimeAt(time);
        return Generators::renderFrame(clip.generator, clip.generatorSettings, clock.position, clock.duration, sequenceFrameSize());
    }
    return underlayFrame(clipKeyOf(clip), pictureSourceTime(clip, time));
}

bool MainWindow::buildUnderlay(const TimelineTrack& track, double time, GLWidget::UnderlayLayer& layer, bool& covers) {
    covers = false;
    layer.key = "track_" + std::to_string(track.id);
    const ProjectTransition* transition = nullptr;
    const ProjectClip* left = nullptr;
    const ProjectClip* right = nullptr;
    const ProjectClip* clip = nullptr;
    LayerEffectSetup setup;
    if (activeTransitionAt(track, time, transition, left, right)) {
        const double start = transition->cutTime - transition->duration / 2.0;
        const double progress = std::clamp((time - start) / std::max(1e-6, transition->duration), 0.0, 1.0);
        clip = progress < 0.5 ? left : right;
        setup = computeLayerEffects(time, track, *clip, true);
        if (BuiltinTransitions::isCodecTransition(transition->pluginId)) {
            DatamoshTransition::Request request;
            double windowStart = start;
            const auto* state = codecTransitionRequest(*transition, *left, *right, request, windowStart) ? ensureCodecTransition(request) : nullptr;
            if (state && state->stage == CodecTransitionState::Stage::Ready) {
                auto moshed = VideoEngine::instance().getFramePtr(state->mediaId, std::max(0.0, time - windowStart));
                if (moshed && !moshed->rgbData.empty()) layer.frame = std::move(moshed);
            }
        } else {
            const auto frameA = left->generator.empty() ? underlayFrame(clipKeyOf(*left), pictureSourceTime(*left, time, true))
                                                        : layerFrame(*left, time);
            const auto frameB = right->generator.empty() ? underlayFrame(clipKeyOf(*right), pictureSourceTime(*right, time, true))
                                                         : layerFrame(*right, time);
            if (frameA && frameB) {
                layer.transition = true;
                layer.transitionA = *frameA;
                layer.transitionB = *frameB;
                layer.transitionProgress = progress;
                layer.transitionPlugin = transition->pluginId;
                layer.transitionUniforms = transitionUniformValues(*transition);
            }
        }
        // a datamosh that isnt rendered yet is a plain cut
        if (!layer.transition) clip = time < transition->cutTime ? left : right;
    } else {
        for (const auto& c : track.clips) {
            if (c.enabled && time >= c.timelineStart && time < c.timelineStart + c.sourceDuration) {
                clip = &c;
                break;
            }
        }
    }
    if (!clip) return false;
    if (!transition) setup = computeLayerEffects(time, track, *clip);
    layer.adjustment = clip->generator == Generators::kAdjustment;
    if (!layer.transition && !layer.adjustment && !layer.frame) {
        layer.frame = layerFrame(*clip, time);
        if (!layer.frame) return false;
    }
    layer.sourceId = clip->id;
    layer.effects = std::move(setup.shaderEffects);
    layer.layerEffectStart = setup.layerEffectStart;
    layer.decoderEffects = std::move(setup.decoderEffects);
    layer.decoderLayerEffectStart = setup.decoderLayerEffectStart;
    layer.clipMasks = clip->masks;
    layer.clipMaskTime = setup.contentTime;
    layer.layerMasks = track.layerMasks;
    layer.layerMaskTime = time;
    layer.effectTime = setup.clipTime;
    const auto& scan = clip->detectionScan;
    const auto mask = scan.value("effectMask").toObject();
    if (mask.value("enabled").toBool() && std::any_of(layer.effects.begin(),
            layer.effects.begin() + std::min(layer.layerEffectStart, layer.effects.size()), [](const AppliedEffect& effect) {
                return EffectMasks::findRef(effect, EffectMasks::kTrackedSubjects) != nullptr;
            })) {
        auto& subjects = layer.subjects;
        subjects.enabled = true;
        subjects.inverted = mask.value("invert").toBool();
        auto sample = sampleScan(*clip, clip->sourceStart + setup.contentTime);
        const auto& picture = layer.frame ? *layer.frame :
            (layer.transitionProgress < 0.5 ? layer.transitionA : layer.transitionB);
        subjects.width = picture.width;
        subjects.height = picture.height;
        const float scale = sample.height > 0 ? float(subjects.height) / sample.height : 1;
        subjects.shape = static_cast<DetectionShape>(mask.value("shape").toInt(int(DetectionShape::Segmentation)));
        subjects.feather = mask.value("feather").toInt(6) * scale;
        subjects.stroke = mask.value("width").toInt(6) * scale;
        subjects.padding = mask.value("padding").toInt() * scale;
        const auto classes = scan.value("classFilter");
        const auto selected = classes.toArray();
        const auto hidden = scan.value("hidden").toArray();
        for (auto& box : sample.detections) {
            if (hidden.contains(box.trackId) ||
                (classes.isArray() && !selected.contains(QString::fromStdString(box.label)))) continue;
            subjects.boxes.push_back(std::move(box));
        }
    }
    layer.composite = layerCompositeFor(track, *clip, time);
    if (layer.transition && left && right) {
        layer.composite.premultiplied = left->premultipliedAlpha;
        layer.composite.secondPremultiplied = right->premultipliedAlpha;
    }
    if (layer.adjustment) {
        // an adjustment layer covers the frame: only its opacity and blend
        // mode apply (motion would move a picture it does not have)
        GLWidget::LayerComposite adjusted;
        adjusted.transform.opacity = layer.composite.transform.opacity;
        adjusted.transform.blend = layer.composite.transform.blend;
        layer.composite = adjusted;
    }
    covers = !layer.transition && !layer.adjustment && layerCoversFrame(track, *clip, layer.composite);
    return true;
}

void MainWindow::updateCompositeLayers(double time, const TimelineTrack* topTrack, const ProjectClip* topClip,
                                       bool topIsTransition) {
    if (!glWidget) return;
    GLWidget::LayerComposite topComposite;
    if (topTrack && topClip) topComposite = layerCompositeFor(*topTrack, *topClip, time);
    if (topIsTransition && topTrack) {
        const ProjectTransition* transition = nullptr;
        const ProjectClip* a = nullptr;
        const ProjectClip* b = nullptr;
        if (activeTransitionAt(*topTrack, time, transition, a, b) && !BuiltinTransitions::isCodecTransition(transition->pluginId)) {
            topComposite.premultiplied = a->premultipliedAlpha;
            topComposite.secondPremultiplied = b->premultipliedAlpha;
        }
    }
    glWidget->setTopComposite(topComposite);

    std::vector<GLWidget::UnderlayLayer> stack; // top-down
    const auto& tracks = Project::instance().getTracks();
    // a generated front layer leaves the background decoder to the layers below
    underlayPrefetchFree = topClip && !topClip->generator.empty() && !topIsTransition;
    const bool topCovers = topTrack && topClip && !topIsTransition && layerCoversFrame(*topTrack, *topClip, topComposite);
    if (topTrack && !topCovers) {
        int topIndex = -1;
        for (int i = 0; i < static_cast<int>(tracks.size()); ++i) {
            if (&tracks[static_cast<size_t>(i)] == topTrack) topIndex = i;
        }
        // down the stack until a layer hides everything below it
        for (int i = topIndex - 1; i >= 0; --i) {
            const TimelineTrack& track = tracks[static_cast<size_t>(i)];
            if (track.type == TimelineTrackType::Audio || track.hidden) continue;
            GLWidget::UnderlayLayer layer;
            bool covers = false;
            if (!buildUnderlay(track, time, layer, covers)) continue;
            stack.push_back(std::move(layer));
            if (covers) break;
        }
    }
    underlayPrefetchFree = false;
    std::reverse(stack.begin(), stack.end());
    glWidget->setUnderlays(std::move(stack));

    // adjustment layers above the front clip apply to everything under them
    std::vector<GLWidget::UnderlayLayer> overlays;
    if (topTrack) {
        bool above = false;
        for (const TimelineTrack& track : tracks) {
            if (&track == topTrack) {
                above = true;
                continue;
            }
            if (!above || track.type == TimelineTrackType::Audio || track.hidden) continue;
            GLWidget::UnderlayLayer layer;
            bool covers = false;
            if (buildUnderlay(track, time, layer, covers) && layer.adjustment) overlays.push_back(std::move(layer));
        }
    }
    glWidget->setOverlays(std::move(overlays));
}

void MainWindow::createEffectControlsPanel(QDockWidget* tabWith) {
    auto* dock = new QDockWidget("Effect Controls", this);
    dock->setObjectName("panelEffectControls");
    dock->setAllowedAreas(Qt::AllDockWidgetAreas);
    panelDocks.append(dock);
    auto* scroll = new QScrollArea(dock);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto* holder = new QWidget(scroll);
    auto* layout = new QVBoxLayout(holder);
    layout->setContentsMargins(UiMetrics::tight, UiMetrics::inset, UiMetrics::tight, UiMetrics::inset);
    layout->setSizeConstraint(QLayout::SetMinAndMaxSize);
    layout->addWidget(createSelectionControls(holder));
    generatorPanel = new GeneratorPanel(holder);
    layout->addWidget(generatorPanel);
    motionPanel = new MotionPanel(holder);
    layout->addWidget(motionPanel);
    layout->addStretch();
    scroll->setWidget(holder);
    dock->setWidget(scroll);
    addDockWidget(Qt::RightDockWidgetArea, dock);
    if (tabWith) {
        tabifyDockWidget(tabWith, dock);
        tabWith->raise();
    }
    connect(motionPanel, &MotionPanel::propertyChanged, this, &MainWindow::onMotionPropertyChanged);
    connect(motionPanel, &MotionPanel::animationToggled, this, &MainWindow::onMotionAnimationToggled);
    connect(motionPanel, &MotionPanel::keyframeToggled, this, &MainWindow::onMotionKeyframeToggled);
    connect(motionPanel, &MotionPanel::keyframeNavigate, this, &MainWindow::onMotionKeyframeNavigate);
    connect(motionPanel, &MotionPanel::uniformScaleChanged, this, &MainWindow::onMotionUniformScale);
    connect(motionPanel, &MotionPanel::blendModeChanged, this, &MainWindow::onMotionBlendMode);
    connect(motionPanel, &MotionPanel::resetRequested, this, &MainWindow::onMotionReset);
    connect(motionPanel, &MotionPanel::keyframesInterpolationRequested, this, &MainWindow::onMotionKeysInterpolation);
    connect(motionPanel, &MotionPanel::keyframesMoveRequested, this, &MainWindow::onMotionKeysMoved);
    connect(motionPanel, &MotionPanel::keyframesDeleteRequested, this, &MainWindow::onMotionKeysDeleted);
    connect(motionPanel, &MotionPanel::scrubRequested, this, [this](double content) {
        if (const ProjectClip* clip = motionTargetClip()) onTimelineScrubbed(std::max(0.0, clip->timelineAtContent(content)));
    });
    connect(generatorPanel, &GeneratorPanel::settingsChanged, this, &MainWindow::onGeneratorSettingsChanged);
    effectControlsDock = dock;
    // the clip's box in the program monitor (on while effect controls shows)
    transformOverlay = new TransformOverlay(glWidget);
    connect(glWidget, &GLWidget::pictureDoubleClicked, this, &MainWindow::selectClipInProgramMonitor);
    connect(glWidget, &GLWidget::sandboxPluginStopped, this, [this](const QString& message) {
        statusBar()->showMessage(message, 10000);
    });
    connect(transformOverlay, &TransformOverlay::editStarted, this, &MainWindow::onDirectEditStarted);
    connect(transformOverlay, &TransformOverlay::edited, this, &MainWindow::onDirectEdited);
    connect(transformOverlay, &TransformOverlay::editFinished, this, [this] {
        if (timelinePanel) timelinePanel->update();
        refreshMotionPanel();
    });
    motionPanel->setDirectManipulation(QSettings().value("EffectControls/DirectManipulation", true).toBool());
    connect(motionPanel, &MotionPanel::directManipulationToggled, this, [this](bool on) {
        QSettings().setValue("EffectControls/DirectManipulation", on);
        updateTransformOverlay();
    });
    connect(dock, &QDockWidget::visibilityChanged, this, [this](bool visible) {
        if (visible) {
            refreshMotionPanel();
        } else {
            updateTransformOverlay();
        }
    });
    refreshSelectionControls();
    refreshMotionPanel();
}

void MainWindow::createScopesPanel(QDockWidget* tabWith) {
    auto* dock = new QDockWidget("Lumetri Scopes", this);
    dock->setObjectName("panelScopes");
    dock->setAllowedAreas(Qt::AllDockWidgetAreas);
    panelDocks.append(dock);
    scopesPanel = new ScopesPanel(dock);
    scopesPanel->setMode(static_cast<ScopesPanel::Mode>(
        std::clamp(QSettings().value("Scopes/Mode", 0).toInt(), 0, static_cast<int>(ScopesPanel::ModeCount) - 1)));
    dock->setWidget(DialogLayout::scrollPage(scopesPanel, "scopesScroll"));
    addDockWidget(Qt::RightDockWidgetArea, dock);
    if (tabWith) {
        tabifyDockWidget(tabWith, dock);
        tabWith->raise();
    }
    scopesDock = dock;
    connect(scopesPanel, &ScopesPanel::modeChanged, this, [this](int mode) {
        QSettings().setValue("Scopes/Mode", mode);
        refreshScopes(true);
    });
    // measured a few times a second while the panel is in view, only when
    // the preview shows a new picture
    scopesTimer = new QTimer(this);
    scopesTimer->setInterval(150);
    connect(scopesTimer, &QTimer::timeout, this, [this] { refreshScopes(false); });
    connect(dock, &QDockWidget::visibilityChanged, this, [this](bool visible) {
        if (visible) {
            scopesTimer->start();
            refreshScopes(true);
        } else {
            scopesTimer->stop();
        }
    });
}

void MainWindow::refreshScopes(bool force) {
    if (timelinePanel && timelinePanel->clipDragActive()) return;
    if (!scopesPanel || !glWidget || !scopesDock || !scopesDock->isVisible()) return;
    const quint64 frame = glWidget->presentedFrames();
    if (!force && frame == scopesFrame) return;
    scopesFrame = frame;
    scopesPanel->setFrame(glWidget->grabScopeFrame(384));
}

ProjectClip* MainWindow::motionTargetClip(const TimelineTrack** trackOut) {
    if (multipleClips || selectedClipId.isEmpty()) return nullptr;
    auto& tracks = Project::instance().getTracks();
    const auto at = TimelineEdit::findClip(tracks, selectedClipId.toStdString());
    if (!at || tracks[at.track].type != TimelineTrackType::Video) return nullptr;
    if (trackOut) *trackOut = &tracks[at.track];
    return &tracks[at.track].clips[at.clip];
}

void MainWindow::refreshMotionPanel() {
    if (!motionPanel) return;
    const ProjectClip* clip = motionTargetClip();
    if (!clip) {
        motionPanel->setClip(nullptr, 0.0, 0.0, sequenceFrameSize(), QSize(), QString());
        refreshGeneratorPanel();
        updateTransformOverlay();
        return;
    }
    const auto map = clip->timeMap();
    const double span = std::max(0.0, map.sourceSpan());
    const double content = std::clamp(map.sourceAt(currentPlayhead - clip->timelineStart) - clip->sourceStart, 0.0, span);
    motionPanel->setClip(&clip->transform, content, span, sequenceFrameSize(), clipSourceSize(*clip),
                         QString::fromStdString(clip->name), map.reversed());
    refreshGeneratorPanel();
    updateTransformOverlay();
}

void MainWindow::updateTransformOverlay() {
    if (!transformOverlay) return;
    const TimelineTrack* track = nullptr;
    const ProjectClip* clip = motionTargetClip(&track);
    const bool show = motionPanel && motionPanel->directManipulationOn() && effectControlsDock && effectControlsDock->isVisible() &&
                      clip && track && !track->locked && !track->hidden && clip->enabled && !isPlaying &&
                      clip->generator != Generators::kAdjustment && currentPlayhead >= clip->timelineStart - 1e-9 &&
                      currentPlayhead < clip->timelineStart + clip->sourceDuration - 1e-9 && glWidget &&
                      !glWidget->activeEditMask() && !glWidget->isDrawingMask();
    if (show) transformOverlay->setState(overlayStateOf(*clip));
    transformOverlay->setActive(show);
}

TransformOverlay::State MainWindow::overlayStateOf(const ProjectClip& clip) const {
    const double content = std::clamp(clip.contentAtTimeline(currentPlayhead), 0.0, std::max(0.0, clip.sourceSpan()));
    const ClipTransform::Sample sample = clip.transform.sample(content);
    TransformOverlay::State state;
    state.positionX = sample.positionX;
    state.positionY = sample.positionY;
    state.scaleX = sample.scaleX;
    state.scaleY = sample.scaleY;
    state.rotation = sample.rotation;
    state.anchorX = sample.anchorX;
    state.anchorY = sample.anchorY;
    const QSize source = clipSourceSize(clip);
    state.sourceAspect = source.isValid() && source.height() > 0 ? static_cast<double>(source.width()) / source.height() : 0.0;
    state.uniformScale = clip.transform.uniformScale;
    return state;
}

void MainWindow::selectClipInProgramMonitor(const QPointF& position) {
    if (!glWidget || glWidget->width() <= 0 || glWidget->height() <= 0) return;
    if (isPlaying) togglePlayback();
    const auto& tracks = Project::instance().getTracks();
    const QSizeF view(glWidget->width(), glWidget->height());
    // the front track first: v2 covers v1
    int foundTrack = -1;
    int foundClip = -1;
    for (int t = TrackLayout::videoCount(tracks) - 1; t >= 0 && foundTrack < 0; --t) {
        const TimelineTrack& track = tracks[static_cast<size_t>(t)];
        if (track.type != TimelineTrackType::Video || track.hidden) continue;
        for (int c = 0; c < static_cast<int>(track.clips.size()); ++c) {
            const ProjectClip& clip = track.clips[static_cast<size_t>(c)];
            if (!clip.enabled || clip.generator == Generators::kAdjustment ||
                currentPlayhead < clip.timelineStart - 1e-9 || currentPlayhead >= clip.timelineStart + clip.sourceDuration - 1e-9) continue;
            const double content = std::clamp(clip.contentAtTimeline(currentPlayhead), 0.0, std::max(0.0, clip.sourceSpan()));
            if (clip.transform.sample(content).opacity <= 0.0) continue;
            const QPointF uv = TransformOverlay::pictureAt(overlayStateOf(clip), view, position);
            if (uv.x() >= 0.0 && uv.x() <= 1.0 && uv.y() >= 0.0 && uv.y() <= 1.0) {
                foundTrack = t;
                foundClip = c;
                break;
            }
        }
    }
    if (foundTrack < 0) {
        statusBar()->showMessage("No clip there at the playhead.", 2500);
        return;
    }
    const TimelineTrack& track = tracks[static_cast<size_t>(foundTrack)];
    const QString name = QString::fromStdString(track.clips[static_cast<size_t>(foundClip)].name);
    selectClip(foundTrack, foundClip);
    // the box lives with effect controls, so bring that up with it
    if (effectControlsDock) {
        effectControlsDock->show();
        effectControlsDock->raise();
    }
    if (motionPanel && !motionPanel->directManipulationOn()) motionPanel->setDirectManipulation(true);
    refreshMotionPanel();
    if (track.locked) {
        statusBar()->showMessage(QString("%1 is on a locked track. Unlock %2 to move it.").arg(name, QString::fromStdString(track.name)), 4000);
    } else {
        statusBar()->showMessage(QString("%1 selected. Drag it to move, drag a handle to resize or rotate.").arg(name), 4000);
    }
}

void MainWindow::onDirectEditStarted(const QString& what) {
    const TimelineTrack* track = nullptr;
    ProjectClip* clip = motionTargetClip(&track);
    if (!clip || (track && track->locked)) return;
    // one undo step per drag; a following typed value is a new step
    AppState::instance().pushUndoState(what);
    transformEditClock.invalidate();
}

void MainWindow::onDirectEdited(const TransformOverlay::State& state) {
    const TimelineTrack* track = nullptr;
    ProjectClip* clip = motionTargetClip(&track);
    if (!clip || (track && track->locked)) return;
    const double content = std::clamp(clip->contentAtTimeline(currentPlayhead), 0.0, std::max(0.0, clip->sourceSpan()));
    const ClipTransform::Sample before = clip->transform.sample(content);
    // only what the drag changed: an animated property that did not change
    // gets no new keyframe
    const auto setIfChanged = [&](ClipTransform::Property property, double value, double old) {
        if (std::abs(value - old) > 1e-7) clip->transform.set(property, value, content);
    };
    setIfChanged(ClipTransform::PositionX, state.positionX, before.positionX);
    setIfChanged(ClipTransform::PositionY, state.positionY, before.positionY);
    setIfChanged(ClipTransform::Scale, state.scaleY * 100.0, before.scaleY * 100.0);
    if (!clip->transform.uniformScale) setIfChanged(ClipTransform::ScaleWidth, state.scaleX * 100.0, before.scaleX * 100.0);
    setIfChanged(ClipTransform::Rotation, state.rotation, before.rotation);
    setIfChanged(ClipTransform::AnchorX, state.anchorX, before.anchorX);
    setIfChanged(ClipTransform::AnchorY, state.anchorY, before.anchorY);
    onTimelineScrubbed(currentPlayhead);
}

void MainWindow::refreshGeneratorPanel() {
    refreshSpatialEditor();
    if (!generatorPanel) return;
    const ProjectClip* clip = motionTargetClip();
    if (!clip || clip->generator.empty()) {
        generatorPanel->setClip(std::string(), QJsonObject(), QString());
        return;
    }
    generatorPanel->setClip(clip->generator, clip->generatorSettings, QString::fromStdString(clip->name));
}

void MainWindow::onGeneratorSettingsChanged(const QJsonObject& settings, const QString& what) {
    const TimelineTrack* track = nullptr;
    ProjectClip* clip = motionTargetClip(&track);
    if (!clip || clip->generator.empty()) return;
    if (track && track->locked) {
        statusBar()->showMessage("The clip's track is locked. Unlock it to change the clip.", 3000);
        refreshGeneratorPanel();
        return;
    }
    // typing or spinning one setting is one undo step
    const bool sameGesture = generatorEditClock.isValid() && generatorEditClock.elapsed() < 1500 &&
                             what == lastGeneratorEditWhat && clip->id == lastGeneratorEditClip &&
                             editCounter == generatorEditCounter;
    if (!sameGesture) AppState::instance().pushUndoState(what);
    generatorEditCounter = editCounter;
    generatorEditClock.restart();
    lastGeneratorEditWhat = what;
    clip = motionTargetClip();
    if (!clip) return;
    lastGeneratorEditClip = clip->id;
    // a name that was derived from the settings follows them ("Text: Hello")
    const bool automaticName = QString::fromStdString(clip->name) == Generators::clipName(clip->generator, clip->generatorSettings);
    clip->generatorSettings = settings;
    if (automaticName) clip->name = Generators::clipName(clip->generator, settings).toStdString();
    if (timelinePanel) timelinePanel->update();
    onTimelineScrubbed(currentPlayhead);
}

bool MainWindow::beginTransformEdit(const QString& stepName, int property) {
    ProjectClip* clip = motionTargetClip();
    if (!clip) return false;
    const TimelineTrack* track = nullptr;
    motionTargetClip(&track);
    if (track && track->locked) {
        statusBar()->showMessage("The clip's track is locked. Unlock it to change Motion or Opacity.", 3000);
        refreshMotionPanel();
        return false;
    }
    // rapid changes of one value (spin arrows, typing) are one undo step
    const bool sameGesture = transformEditClock.isValid() && transformEditClock.elapsed() < 900 &&
                             property == lastTransformEditProperty && clip->id == lastTransformEditClip &&
                             editCounter == transformEditCounter;
    if (!sameGesture) AppState::instance().pushUndoState(stepName);
    transformEditCounter = editCounter;
    transformEditClock.restart();
    lastTransformEditProperty = property;
    lastTransformEditClip = clip->id;
    return true;
}

void MainWindow::finishTransformEdit() {
    if (timelinePanel) timelinePanel->update();
    onTimelineScrubbed(currentPlayhead);
}

void MainWindow::onMotionPropertyChanged(int property, double value) {
    if (property < 0 || property >= ClipTransform::PropertyCount) return;
    const auto prop = static_cast<ClipTransform::Property>(property);
    if (!beginTransformEdit(QString("Change %1").arg(ClipTransform::label(prop)), property)) return;
    ProjectClip* clip = motionTargetClip();
    const double content = std::clamp(clip->contentAtTimeline(currentPlayhead), 0.0, std::max(0.0, clip->sourceSpan()));
    clip->transform.set(prop, value, content);
    finishTransformEdit();
}

void MainWindow::onMotionAnimationToggled(int property, bool on) {
    if (property < 0 || property >= ClipTransform::PropertyCount) return;
    const auto prop = static_cast<ClipTransform::Property>(property);
    if (!beginTransformEdit(QString(on ? "Animate %1" : "Stop animating %1").arg(ClipTransform::label(prop)), -100 - property)) return;
    ProjectClip* clip = motionTargetClip();
    const double content = std::clamp(clip->contentAtTimeline(currentPlayhead), 0.0, std::max(0.0, clip->sourceSpan()));
    clip->transform.setAnimated(prop, on, content);
    finishTransformEdit();
}

void MainWindow::onMotionKeyframeToggled(int property) {
    if (property < 0 || property >= ClipTransform::PropertyCount) return;
    const auto prop = static_cast<ClipTransform::Property>(property);
    ProjectClip* target = motionTargetClip();
    if (!target) return;
    const double content = std::clamp(target->contentAtTimeline(currentPlayhead), 0.0, std::max(0.0, target->sourceSpan()));
    const bool present = target->transform.curves[property].hasKeyframeAt(content, 0.0005);
    if (!beginTransformEdit(QString(present ? "Remove %1 keyframe" : "Add %1 keyframe").arg(ClipTransform::label(prop)), -200 - property)) return;
    ProjectClip* clip = motionTargetClip();
    ClipTransform& transform = clip->transform;
    if (present) {
        const double keep = transform.at(prop, content);
        transform.curves[property].removeKeyframeAt(content, 0.0005);
        // the last key gone: the property holds its value, unanimated
        if (!transform.animated(prop)) transform.values[property] = keep;
    } else {
        const double value = transform.at(prop, content);
        transform.curves[property].insertKeyframe(content, value);
    }
    finishTransformEdit();
}

void MainWindow::onMotionKeyframeNavigate(int property, int direction) {
    if (property < 0 || property >= ClipTransform::PropertyCount) return;
    const ProjectClip* clip = motionTargetClip();
    if (!clip) return;
    const auto map = clip->timeMap();
    const double span = std::max(0.0, map.sourceSpan());
    const double content = std::clamp(map.sourceAt(currentPlayhead - clip->timelineStart) - clip->sourceStart, 0.0, span);
    const bool increasing = (direction > 0) != map.reversed();
    const auto& keys = clip->transform.curves[property].getKeyframes();
    const Keyframe* best = nullptr;
    for (const Keyframe& key : keys) {
        if (!ClipTime::visibleKey(key.time, span, map.reversed())) continue;
        if (increasing && key.time > content + 1e-4) {
            best = &key;
            break;
        }
        if (!increasing && key.time < content - 1e-4) best = &key;
    }
    if (!best) {
        statusBar()->showMessage(direction > 0 ? "No keyframe after the playhead." : "No keyframe before the playhead.", 2000);
        return;
    }
    onTimelineScrubbed(std::max(0.0, clip->timelineAtContent(best->time)));
}

void MainWindow::onMotionUniformScale(bool uniform) {
    if (!beginTransformEdit(uniform ? "Uniform scale" : "Non-uniform scale", -300)) return;
    ProjectClip* clip = motionTargetClip();
    ClipTransform& transform = clip->transform;
    if (!uniform && !transform.animated(ClipTransform::ScaleWidth)) {
        // starts from the current uniform scale
        transform.values[ClipTransform::ScaleWidth] = transform.values[ClipTransform::Scale];
        transform.curves[ClipTransform::ScaleWidth] = transform.curves[ClipTransform::Scale];
    }
    transform.uniformScale = uniform;
    finishTransformEdit();
}

void MainWindow::onMotionBlendMode(int mode) {
    if (mode < 0 || mode >= static_cast<int>(BlendMode::Count)) return;
    if (!beginTransformEdit("Blend mode", -400)) return;
    ProjectClip* clip = motionTargetClip();
    clip->transform.blend = static_cast<BlendMode>(mode);
    finishTransformEdit();
    statusBar()->showMessage(QString("Blend mode: %1.").arg(Blend::name(clip->transform.blend)), 2000);
}

void MainWindow::onMotionReset(bool motion) {
    if (!beginTransformEdit(motion ? "Reset Motion" : "Reset Opacity", -500)) return;
    ProjectClip* clip = motionTargetClip();
    const ClipTransform reset;
    for (int p = 0; p < ClipTransform::PropertyCount; ++p) {
        const bool isOpacity = p == ClipTransform::Opacity;
        if (isOpacity == motion) continue;
        clip->transform.values[p] = reset.values[p];
        clip->transform.curves[p].clear();
    }
    if (motion) {
        clip->transform.uniformScale = true;
    } else {
        clip->transform.blend = BlendMode::Normal;
    }
    finishTransformEdit();
}

void MainWindow::onMotionKeysInterpolation(const QVector<QPair<int, double>>& keys, int command) {
    if (keys.isEmpty() || command < 0 || command >= static_cast<int>(KeyframeInterpolation::Count)) return;
    const auto interpolation = static_cast<KeyframeInterpolation>(command);
    const QString name = QString::fromLatin1(AnimationCurve::commandName(interpolation));
    // each command is its own undo step
    transformEditClock.invalidate();
    if (!beginTransformEdit(QString("Keyframes: %1").arg(name), -600 - command)) return;
    ProjectClip* clip = motionTargetClip();
    int changed = 0;
    for (const auto& [property, time] : keys) {
        if (property < 0 || property >= ClipTransform::PropertyCount) continue;
        if (clip->transform.curves[static_cast<size_t>(property)].applyInterpolationAt(time, interpolation, 0.0005)) ++changed;
    }
    finishTransformEdit();
    refreshMotionPanel();
    statusBar()->showMessage(QString("%1 on %2 keyframe%3.").arg(name).arg(changed).arg(changed == 1 ? "" : "s"), 2500);
}

void MainWindow::onMotionKeysMoved(const QVector<QPair<int, double>>& keys, double delta) {
    if (keys.isEmpty() || std::abs(delta) < 1e-9) return;
    transformEditClock.invalidate();
    if (!beginTransformEdit(keys.size() == 1 ? QString("Move keyframe") : QString("Move keyframes"), -700)) return;
    ProjectClip* clip = motionTargetClip();
    const double span = std::max(0.0, clip->sourceSpan());
    for (int property = 0; property < ClipTransform::PropertyCount; ++property) {
        auto& curveKeys = clip->transform.curves[static_cast<size_t>(property)].getKeyframes();
        // take the moved keyframes out, then put them back at their new
        // times; one landing on another keyframe replaces it
        std::vector<Keyframe> moving;
        for (auto it = curveKeys.begin(); it != curveKeys.end();) {
            const bool chosen = std::any_of(keys.begin(), keys.end(), [&](const QPair<int, double>& key) {
                return key.first == property && std::abs(key.second - it->time) < 0.0005;
            });
            if (chosen) {
                moving.push_back(*it);
                it = curveKeys.erase(it);
            } else {
                ++it;
            }
        }
        for (Keyframe key : moving) {
            key.time = std::clamp(key.time + delta, 0.0, span);
            curveKeys.erase(std::remove_if(curveKeys.begin(), curveKeys.end(), [&](const Keyframe& other) {
                return std::abs(other.time - key.time) < 0.001;
            }), curveKeys.end());
            curveKeys.push_back(key);
        }
        std::sort(curveKeys.begin(), curveKeys.end());
    }
    finishTransformEdit();
    refreshMotionPanel();
}

void MainWindow::onMotionKeysDeleted(const QVector<QPair<int, double>>& keys) {
    if (keys.isEmpty()) return;
    transformEditClock.invalidate();
    if (!beginTransformEdit(keys.size() == 1 ? QString("Delete keyframe") : QString("Delete keyframes"), -800)) return;
    ProjectClip* clip = motionTargetClip();
    ClipTransform& transform = clip->transform;
    const double content = std::clamp(clip->contentAtTimeline(currentPlayhead), 0.0, std::max(0.0, clip->sourceSpan()));
    for (int property = 0; property < ClipTransform::PropertyCount; ++property) {
        const auto prop = static_cast<ClipTransform::Property>(property);
        if (!transform.animated(prop)) continue;
        const double keep = transform.at(prop, content);
        for (const auto& [keyProperty, time] : keys) {
            if (keyProperty == property) transform.curves[static_cast<size_t>(property)].removeKeyframeAt(time, 0.0005);
        }
        // the last keyframe gone: the property holds its value, unanimated
        if (!transform.animated(prop)) transform.values[static_cast<size_t>(property)] = keep;
    }
    finishTransformEdit();
    refreshMotionPanel();
}

QString MainWindow::addGeneratorClip(const std::string& generator, QJsonObject settings, std::optional<std::pair<double, double>> range) {
    if (!Generators::isGenerator(generator)) return {};
    const QJsonObject defaults = Generators::defaultSettings(generator);
    for (auto it = defaults.begin(); it != defaults.end(); ++it) {
        if (!settings.contains(it.key())) settings.insert(it.key(), it.value());
    }
    // the counting leader runs for its full duration
    const double duration = range ? range->second : generator == Generators::kCountdown
        ? std::max(1.0, settings.value("start").toDouble(8.0) - 1.0) : 5.0;
    auto& tracks = Project::instance().getTracks();
    const double start = range ? range->first : std::max(0.0, currentPlayhead);
    const double end = start + duration;
    const auto freeAt = [&](const TimelineTrack& track) {
        if (track.type != TimelineTrackType::Video || track.locked) return false;
        return std::none_of(track.clips.begin(), track.clips.end(), [&](const ProjectClip& c) {
            return c.timelineStart < end - 1e-6 && c.timelineStart + c.sourceDuration > start + 1e-6;
        });
    };
    // use the first free track above the selection, adding one if necessary
    int first = 0;
    const int selected = trackControl ? trackControl->getSelectedTrack() : -1;
    if (selected >= 0 && selected < static_cast<int>(tracks.size()) && tracks[static_cast<size_t>(selected)].type == TimelineTrackType::Video) {
        first = selected;
    }
    int target = -1;
    for (int i = first; i < static_cast<int>(tracks.size()); ++i) {
        if (freeAt(tracks[static_cast<size_t>(i)])) {
            target = i;
            break;
        }
    }
    const QString displayName = Generators::displayName(generator);
    AppState::instance().pushUndoState(QString("Add %1").arg(displayName));
    if (target < 0) target = TrackLayout::add(tracks, TimelineTrackType::Video);
    ProjectClip clip;
    clip.id = "gen_" + QUuid::createUuid().toString(QUuid::Id128).left(12).toStdString();
    clip.mediaId = clip.id;
    clip.generator = generator;
    clip.generatorSettings = settings;
    clip.name = Generators::clipName(generator, settings).toStdString();
    clip.label = generator == Generators::kText || generator == Generators::kShape ? "#A690E0" // violet (graphics)
               : generator == Generators::kSpatial ? "#5FB8B0"       // teal
               : generator == Generators::kAdjustment ? "#E384E3"    // lavender
                                                      : "#CEC195";   // tan
    clip.sourceStart = 0.0;
    clip.sourceDuration = duration;
    clip.timelineStart = start;
    clip.useClipEffects = true;
    auto& clips = tracks[static_cast<size_t>(target)].clips;
    clips.insert(std::upper_bound(clips.begin(), clips.end(), start,
                     [](double t, const ProjectClip& c) { return t < c.timelineStart; }), clip);
    selectedClipId = QString::fromStdString(clip.id);
    afterTimelineEdit();
    if (timelinePanel) timelinePanel->setSelection({clip.id}, clip.id);
    refreshMotionPanel();
    refreshGeneratorPanel();
    statusBar()->showMessage(QString("%1 added on %2. Change it in Effect Controls.")
                                 .arg(displayName, QString::fromStdString(tracks[static_cast<size_t>(target)].name)), 4000);
    return QString::fromStdString(clip.id);
}

void MainWindow::addColorMatte() {
    const QColor color = QColorDialog::getColor(QColor("#E04A8A"), this, "Color Matte");
    if (!color.isValid()) return;
    QJsonObject settings;
    settings["color"] = color.name();
    addGeneratorClip(Generators::kColor, settings);
}

void MainWindow::applyDefaultAudioTransition() {
    applyAudioTransitionNearPlayhead(AudioTransitions::kDefaultId);
}

bool MainWindow::applyAudioTransitionNearPlayhead(const std::string& transitionId) {
    if (!AudioTransitions::isAudio(transitionId)) return false;
    const auto& tracks = Project::instance().getTracks();
    const int selected = trackControl ? trackControl->getSelectedTrack() : -1;
    if (selected >= 0 && selected < static_cast<int>(tracks.size()) && tracks[selected].type == TimelineTrackType::Audio) {
        return addTransitionAtCut(selected, currentPlayhead, QString::fromStdString(transitionId));
    }
    int bestTrack = -1;
    double bestDistance = 0;
    for (int t = 0; t < static_cast<int>(tracks.size()); ++t) {
        if (tracks[t].type != TimelineTrackType::Audio || tracks[t].locked) continue;
        const auto cut = TimelineEdit::nearestTransitionCut(tracks[t], currentPlayhead);
        if (cut && (bestTrack < 0 || std::abs(cut.time() - currentPlayhead) < bestDistance)) {
            bestTrack = t;
            bestDistance = std::abs(cut.time() - currentPlayhead);
        }
    }
    if (bestTrack < 0) {
        statusBar()->showMessage("Place two audio clips together on an unlocked audio track.", 3500);
        return false;
    }
    return addTransitionAtCut(bestTrack, currentPlayhead, QString::fromStdString(transitionId));
}

void MainWindow::applyDefaultTransition() {
    const auto& tracks = Project::instance().getTracks();
    const int trackIndex = trackControl ? trackControl->getSelectedTrack() : 0;
    if (trackIndex < 0 || trackIndex >= static_cast<int>(tracks.size()) || tracks[trackIndex].type != TimelineTrackType::Video) {
        statusBar()->showMessage("Select a video track with an edit point.", 3000);
        return;
    }
    if (addTransitionAtCut(trackIndex, currentPlayhead, "cross_dissolve")) refreshActiveEffectsList();
}
