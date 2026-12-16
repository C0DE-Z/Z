// Compositing for the main window: the sequence frame, the stack of video
// layers under the front-most one (with their own effects, masks, Motion and
// Opacity), and Sequence Settings. The renderer side is GLWidget's
// compositor (setUnderlays / setTopComposite).

#include "mainwindow.h"
#include "core/audiotransitions.h"
#include "core/appstate.h"
#include "core/timecode.h"
#include "engine/videoengine.h"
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
#include <QLabel>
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

// The transition playing on `track` at `time`, with its two (enabled) clips.
bool activeTransitionAt(const TimelineTrack& track, double time, const ProjectTransition*& transition,
                        const ProjectClip*& left, const ProjectClip*& right) {
    for (const auto& trans : track.transitions) {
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

// ------------------------------------------------------------ sequence frame

void MainWindow::refreshAutoSequenceSize() {
    // Automatic sequence settings follow the first video clip on the timeline
    // (as when the first clip is dropped into an empty Premiere sequence).
    // Generated clips are drawn at the sequence size, so they do not set it.
    const ProjectClip* first = nullptr;
    for (const auto& track : Project::instance().getTracks()) {
        if (track.type == TimelineTrackType::Audio) continue;
        for (const auto& clip : track.clips) {
            if (!clip.generator.empty()) continue;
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
        // No footage (or not loaded yet): the defaults, never another
        // project's size.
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
    // The monitor shows the sequence frame: its aspect ratio, and 100% zoom
    // is its size. Clips of another shape are fitted inside it.
    refreshAutoSequenceSize();
    const QSize frame = sequenceFrameSize();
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
    auto* preset = new QComboBox(&dialog);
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
    auto* width = new QSpinBox(&dialog);
    width->setObjectName("sequenceWidth");
    width->setRange(16, 16384);
    auto* height = new QSpinBox(&dialog);
    height->setObjectName("sequenceHeight");
    height->setRange(16, 16384);
    auto* fps = new QComboBox(&dialog);
    fps->setObjectName("sequenceFps");
    fps->setEditable(true);
    for (const char* rate : {"23.976", "24", "25", "29.97", "30", "50", "59.94", "60", "120"}) fps->addItem(rate);
    const QSize current = sequenceFrameSize();
    width->setValue(current.width());
    height->setValue(current.height());
    fps->setCurrentText(QString::number(sequenceFrameRate(), 'g', 6));
    form->addRow("Preset", preset);
    form->addRow("Frame width", width);
    form->addRow("Frame height", height);
    form->addRow("Frame rate (fps)", fps);
    layout->addLayout(form);
    auto* note = new QLabel("Clips of another shape are fitted inside the frame (Scale 100%). Use Motion to fill, "
                            "move or rotate them.", &dialog);
    note->setWordWrap(true);
    note->setStyleSheet("color: #918B92;");
    layout->addWidget(note);
    const auto syncEnabled = [&] {
        const bool manual = !automatic->isChecked();
        preset->setEnabled(manual);
        width->setEnabled(manual);
        height->setEnabled(manual);
        fps->setEnabled(manual);
    };
    QObject::connect(automatic, &QCheckBox::toggled, &dialog, syncEnabled);
    QObject::connect(preset, QOverload<int>::of(&QComboBox::currentIndexChanged), &dialog, [&](int index) {
        const QSize size = preset->itemData(index).toSize();
        if (size.width() > 0) {
            width->setValue(size.width());
            height->setValue(size.height());
        }
    });
    syncEnabled();
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    if (dialog.exec() != QDialog::Accepted) return;

    SequenceSettings next;
    if (!automatic->isChecked()) {
        next.width = width->value();
        next.height = height->value();
        bool ok = false;
        const double rate = fps->currentText().toDouble(&ok);
        next.fps = ok && rate > 0.0 && rate <= 1000.0 ? rate : sequenceFrameRate();
    }
    if (next.width == settings.width && next.height == settings.height && std::abs(next.fps - settings.fps) < 1e-9) return;
    AppState::instance().pushUndoState("Sequence settings");
    settings = next;
    onTimelineScrubbed(currentPlayhead);
    const QSize frame = sequenceFrameSize();
    statusBar()->showMessage(QString("Sequence: %1 x %2 at %3 fps%4.").arg(frame.width()).arg(frame.height())
                                 .arg(sequenceFrameRate(), 0, 'g', 6).arg(settings.isAutomatic() ? " (automatic)" : ""), 4000);
}

// ------------------------------------------------------------------- layers

QSize MainWindow::clipSourceSize(const ProjectClip& clip) const {
    if (!clip.generator.empty()) return sequenceFrameSize();
    int width = 0;
    int height = 0;
    if (VideoEngine::instance().getVideoSize(clipKeyOf(clip), width, height) && width > 0 && height > 0) {
        return QSize(width, height);
    }
    return QSize();
}

GLWidget::LayerComposite MainWindow::layerCompositeFor(const ProjectClip& clip, double time) const {
    GLWidget::LayerComposite composite;
    const double content = std::clamp(clip.contentAtTimeline(time), 0.0, std::max(0.0, clip.sourceSpan()));
    composite.transform = clip.transform.sample(content);
    const QSize source = clipSourceSize(clip);
    if (source.isValid()) {
        composite.sourceWidth = source.width();
        composite.sourceHeight = source.height();
    }
    return composite;
}

bool MainWindow::clipMayHaveAlpha(const ProjectClip& clip) const {
    // Mattes, bars and the leader fill the frame; titles and shapes are
    // transparent around what they draw.
    if (!clip.generator.empty()) {
        return clip.generator == Generators::kText || clip.generator == Generators::kAdjustment ||
               clip.generator == Generators::kShape;
    }
    const auto known = knownAlpha.find(clipKeyOf(clip));
    if (known != knownAlpha.end()) return known->second;
    // Not shown yet: image formats that commonly carry alpha may.
    const QString suffix = QFileInfo(QString::fromStdString(clip.filePath)).suffix().toLower();
    return suffix == "png" || suffix == "webp" || suffix == "tif" || suffix == "tiff" || suffix == "gif" ||
           suffix == "tga" || suffix == "exr";
}

// Whether a layer hides everything below it: opaque, untransformed, normal
// blend, filling the frame, and without cut-out masks.
bool MainWindow::layerCoversFrame(const TimelineTrack& track, const ProjectClip& clip,
                                  const GLWidget::LayerComposite& composite) const {
    if (!composite.transform.isIdentity()) return false;
    if (composite.sourceWidth <= 0 || composite.sourceHeight <= 0) return false;
    const QSize frame = sequenceFrameSize();
    const double sourceAspect = static_cast<double>(composite.sourceWidth) / composite.sourceHeight;
    const double frameAspect = static_cast<double>(frame.width()) / std::max(1, frame.height());
    if (std::abs(sourceAspect - frameAspect) > 0.01 * frameAspect) return false;
    const auto cutsOut = [](const std::vector<ClipMask>& masks) {
        return std::any_of(masks.begin(), masks.end(), [](const ClipMask& m) { return m.enabled && m.maskSourceClip; });
    };
    if (cutsOut(clip.masks) || cutsOut(track.layerMasks)) return false;
    return !clipMayHaveAlpha(clip);
}

std::shared_ptr<const DecodedVideoFrame> MainWindow::underlayFrame(const std::string& clipKey, double sourceTime) {
    // The background decoder follows the front layer; lower layers decode
    // here (forward playback decodes sequentially without seeking). When the
    // front layer is generated (a title over footage), the background
    // decoder is free: the first footage layer below uses it, as the front
    // layer would (decode-ahead, and while playing the latest earlier frame
    // up to three frames old rather than stalling the UI thread).
    auto& engine = VideoEngine::instance();
    const bool prefetch = underlayPrefetchFree && engine.isAsyncDecodeEnabled() && engine.isClipCacheable(clipKey);
    if (prefetch) underlayPrefetchFree = false;
    std::shared_ptr<const DecodedVideoFrame> frame = engine.tryGetCachedFramePtr(clipKey, sourceTime);
    if (!frame && prefetch && isPlaying) {
        const double fps = std::max(1.0, engine.getFps(clipKey));
        frame = engine.tryGetCachedFrameAtOrBefore(clipKey, sourceTime, 3.0 / fps);
        if (frame) ++previewFrameStats.nearest;
    }
    if (!frame) {
        DecodedVideoFrame decoded;
        if (engine.getFrame(clipKey, sourceTime, decoded) && !decoded.rgbData.empty() && decoded.width > 0) {
            frame = std::make_shared<DecodedVideoFrame>(std::move(decoded));
        }
    }
    if (prefetch) engine.requestFrameAsync(clipKey, sourceTime);
    if (frame) knownAlpha[clipKey] = frame->hasAlpha;
    return frame;
}

bool MainWindow::clipFrameAt(const ProjectClip& clip, double timelineTime, double sourceTime, DecodedVideoFrame& out) {
    if (!clip.generator.empty()) {
        const double content = std::clamp(clip.contentAtTimeline(timelineTime), 0.0, std::max(0.0, clip.sourceSpan()));
        const auto frame = Generators::renderFrame(clip.generator, clip.generatorSettings, content, clip.sourceSpan(),
                                                   sequenceFrameSize());
        if (!frame || frame->rgbData.empty()) return false;
        out = *frame;
        return true;
    }
    return VideoEngine::instance().getFrame(clipKeyOf(clip), sourceTime, out);
}

std::shared_ptr<const DecodedVideoFrame> MainWindow::layerFrame(const ProjectClip& clip, double time) {
    if (!clip.generator.empty()) {
        const double content = std::clamp(clip.contentAtTimeline(time), 0.0, std::max(0.0, clip.sourceSpan()));
        return Generators::renderFrame(clip.generator, clip.generatorSettings, content, clip.sourceSpan(), sequenceFrameSize());
    }
    const double sourceTime = std::max(0.0, clip.timeMap().sourceAt(std::clamp(time - clip.timelineStart, 0.0, clip.sourceDuration)));
    return underlayFrame(clipKeyOf(clip), sourceTime);
}

bool MainWindow::buildUnderlay(const TimelineTrack& track, double time, GLWidget::UnderlayLayer& layer, bool& covers) {
    covers = false;
    layer.key = "track_" + std::to_string(track.id);
    const ProjectTransition* transition = nullptr;
    const ProjectClip* left = nullptr;
    const ProjectClip* right = nullptr;
    const ProjectClip* clip = nullptr;
    if (activeTransitionAt(track, time, transition, left, right)) {
        const double start = transition->cutTime - transition->duration / 2.0;
        const double progress = std::clamp((time - start) / std::max(1e-6, transition->duration), 0.0, 1.0);
        clip = progress < 0.5 ? left : right;
        if (!BuiltinTransitions::isCodecTransition(transition->pluginId)) {
            const auto frameA = left->generator.empty() ? underlayFrame(clipKeyOf(*left), std::max(0.0, left->sourceAtTimeline(time)))
                                                        : layerFrame(*left, time);
            const auto frameB = right->generator.empty() ? underlayFrame(clipKeyOf(*right), std::max(0.0, right->sourceAtTimeline(time)))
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
        // A codec (datamosh) transition below the top layer shows a cut.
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
    layer.adjustment = clip->generator == Generators::kAdjustment;
    if (!layer.transition && !layer.adjustment) {
        layer.frame = layerFrame(*clip, time);
        if (!layer.frame) return false;
    }
    const LayerEffectSetup setup = computeLayerEffects(time, track, *clip);
    layer.effects = setup.shaderEffects;
    layer.layerEffectStart = setup.layerEffectStart;
    layer.decoderEffects = setup.decoderEffects;
    layer.decoderLayerEffectStart = setup.decoderLayerEffectStart;
    layer.clipMasks = clip->masks;
    layer.clipMaskTime = setup.contentTime;
    layer.layerMasks = track.layerMasks;
    layer.layerMaskTime = time;
    layer.effectTime = setup.clipTime;
    layer.composite = layerCompositeFor(*clip, time);
    if (layer.adjustment) {
        // An adjustment layer covers the frame: only its Opacity and blend
        // mode apply (Motion would move a picture it does not have).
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
    if (topClip) topComposite = layerCompositeFor(*topClip, time);
    glWidget->setTopComposite(topComposite);

    std::vector<GLWidget::UnderlayLayer> stack; // top-down
    const auto& tracks = Project::instance().getTracks();
    // A generated front layer leaves the background decoder to the layers below.
    underlayPrefetchFree = topClip && !topClip->generator.empty() && !topIsTransition;
    const bool topCovers = topTrack && topClip && !topIsTransition && layerCoversFrame(*topTrack, *topClip, topComposite);
    if (topTrack && !topCovers) {
        int topIndex = -1;
        for (int i = 0; i < static_cast<int>(tracks.size()); ++i) {
            if (&tracks[static_cast<size_t>(i)] == topTrack) topIndex = i;
        }
        // Down the stack until a layer hides everything below it.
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
    std::vector<GLWidget::UnderlayLayer> bottomFirst;
    bottomFirst.reserve(stack.size());
    for (auto it = stack.rbegin(); it != stack.rend(); ++it) bottomFirst.push_back(std::move(*it));
    glWidget->setUnderlays(std::move(bottomFirst));

    // Adjustment layers above the front clip apply to everything under them.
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

// ------------------------------------------------------------ Effect Controls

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
    layout->setContentsMargins(8, 8, 8, 8);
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
    // The clip's box in the Program Monitor (on while Effect Controls shows).
    transformOverlay = new TransformOverlay(glWidget);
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
    refreshMotionPanel();
}

// ------------------------------------------------------------ Lumetri Scopes

void MainWindow::createScopesPanel(QDockWidget* tabWith) {
    auto* dock = new QDockWidget("Lumetri Scopes", this);
    dock->setObjectName("panelScopes");
    dock->setAllowedAreas(Qt::AllDockWidgetAreas);
    panelDocks.append(dock);
    scopesPanel = new ScopesPanel(dock);
    scopesPanel->setMode(static_cast<ScopesPanel::Mode>(
        std::clamp(QSettings().value("Scopes/Mode", 0).toInt(), 0, static_cast<int>(ScopesPanel::ModeCount) - 1)));
    dock->setWidget(scopesPanel);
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
    // Measured a few times a second while the panel is in view, only when
    // the preview shows a new picture.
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
    if (!scopesPanel || !glWidget || !scopesDock || !scopesDock->isVisible()) return;
    const quint64 frame = glWidget->presentedFrames();
    if (!force && frame == scopesFrame) return;
    scopesFrame = frame;
    scopesPanel->setFrame(glWidget->grabScopeFrame(384));
}

ProjectClip* MainWindow::motionTargetClip(const TimelineTrack** trackOut) {
    ProjectClip* clip = currentClip();
    if (!clip) return nullptr;
    for (const auto& track : Project::instance().getTracks()) {
        for (const auto& c : track.clips) {
            if (&c != clip) continue;
            const bool video = track.type == TimelineTrackType::Video;
            if (trackOut) *trackOut = &track;
            return video ? clip : nullptr;
        }
    }
    return nullptr;
}

void MainWindow::refreshMotionPanel() {
    if (!motionPanel) return;
    const ProjectClip* clip = motionTargetClip();
    if (!clip) {
        motionPanel->setClip(nullptr, 0.0, 0.0, sequenceFrameSize(), QSize(), QString());
        refreshGeneratorPanel();
        return;
    }
    const double content = std::clamp(clip->contentAtTimeline(currentPlayhead), 0.0, std::max(0.0, clip->sourceSpan()));
    motionPanel->setClip(&clip->transform, content, std::max(0.0, clip->sourceSpan()), sequenceFrameSize(), clipSourceSize(*clip),
                         QString::fromStdString(clip->name));
    refreshGeneratorPanel();
    updateTransformOverlay();
}

void MainWindow::updateTransformOverlay() {
    if (!transformOverlay) return;
    const TimelineTrack* track = nullptr;
    const ProjectClip* clip = motionTargetClip(&track);
    // Shown while Effect Controls is in view, for a selected clip that is on
    // screen at the playhead (not while playing, editing a mask, or for an
    // adjustment layer, which has no picture to move).
    const bool show = motionPanel && motionPanel->directManipulationOn() && effectControlsDock && effectControlsDock->isVisible() &&
                      clip && track && !track->locked && !track->hidden && clip->enabled && !isPlaying &&
                      clip->generator != Generators::kAdjustment && currentPlayhead >= clip->timelineStart - 1e-9 &&
                      currentPlayhead < clip->timelineStart + clip->sourceDuration - 1e-9 && glWidget &&
                      !glWidget->activeEditMask() && !glWidget->isDrawingMask();
    if (show) {
        const double content = std::clamp(clip->contentAtTimeline(currentPlayhead), 0.0, std::max(0.0, clip->sourceSpan()));
        const ClipTransform::Sample sample = clip->transform.sample(content);
        TransformOverlay::State state;
        state.positionX = sample.positionX;
        state.positionY = sample.positionY;
        state.scaleX = sample.scaleX;
        state.scaleY = sample.scaleY;
        state.rotation = sample.rotation;
        state.anchorX = sample.anchorX;
        state.anchorY = sample.anchorY;
        const QSize source = clipSourceSize(*clip);
        state.sourceAspect = source.isValid() && source.height() > 0 ? static_cast<double>(source.width()) / source.height() : 0.0;
        state.uniformScale = clip->transform.uniformScale;
        transformOverlay->setState(state);
    }
    transformOverlay->setActive(show);
}

void MainWindow::onDirectEditStarted(const QString& what) {
    const TimelineTrack* track = nullptr;
    ProjectClip* clip = motionTargetClip(&track);
    if (!clip || (track && track->locked)) return;
    // One undo step per drag; a following typed value is a new step.
    AppState::instance().pushUndoState(what);
    transformEditClock.invalidate();
}

void MainWindow::onDirectEdited(const TransformOverlay::State& state) {
    const TimelineTrack* track = nullptr;
    ProjectClip* clip = motionTargetClip(&track);
    if (!clip || (track && track->locked)) return;
    const double content = std::clamp(clip->contentAtTimeline(currentPlayhead), 0.0, std::max(0.0, clip->sourceSpan()));
    const ClipTransform::Sample before = clip->transform.sample(content);
    // Only what the drag changed: an animated property that did not change
    // gets no new keyframe.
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
    // Typing or spinning one setting is one undo step.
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
    // A name that was derived from the settings follows them ("Text: Hello").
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
    // Rapid changes of one value (spin arrows, typing) are one undo step.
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
        // The last key gone: the property holds its value, unanimated.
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
    const double content = clip->contentAtTimeline(currentPlayhead);
    const auto& keys = clip->transform.curves[property].getKeyframes();
    const Keyframe* best = nullptr;
    for (const Keyframe& key : keys) {
        if (direction > 0 && key.time > content + 1e-4 && (!best || key.time < best->time)) best = &key;
        if (direction < 0 && key.time < content - 1e-4 && (!best || key.time > best->time)) best = &key;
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
        // Starts from the current uniform scale.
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
    // Each command is its own undo step.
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
        // Take the moved keyframes out, then put them back at their new
        // times; one landing on another keyframe replaces it.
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
        // The last keyframe gone: the property holds its value, unanimated.
        if (!transform.animated(prop)) transform.values[static_cast<size_t>(property)] = keep;
    }
    finishTransformEdit();
    refreshMotionPanel();
}

// ------------------------------------------------------------- new items

QString MainWindow::addGeneratorClip(const std::string& generator, QJsonObject settings) {
    if (!Generators::isGenerator(generator)) return {};
    const QJsonObject defaults = Generators::defaultSettings(generator);
    for (auto it = defaults.begin(); it != defaults.end(); ++it) {
        if (!settings.contains(it.key())) settings.insert(it.key(), it.value());
    }
    // Premiere's default still duration; a counting leader runs its numbers.
    const double duration = generator == Generators::kCountdown
        ? std::max(1.0, settings.value("start").toDouble(8.0) - 1.0) : 5.0;
    auto& tracks = Project::instance().getTracks();
    const double start = std::max(0.0, currentPlayhead);
    const double end = start + duration;
    const auto freeAt = [&](const TimelineTrack& track) {
        if (track.type != TimelineTrackType::Video || track.locked) return false;
        return std::none_of(track.clips.begin(), track.clips.end(), [&](const ProjectClip& c) {
            return c.timelineStart < end - 1e-6 && c.timelineStart + c.sourceDuration > start + 1e-6;
        });
    };
    // From the selected video track upward, the first free one (as New Layer
    // in Premiere); a new track on top when none is free.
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
    if (target < 0) {
        TimelineTrack track;
        int id = 1;
        for (const auto& t : tracks) id = std::max(id, t.id + 1);
        track.id = id;
        track.type = TimelineTrackType::Video;
        track.name = "Video " + std::to_string(id);
        tracks.push_back(std::move(track));
        target = static_cast<int>(tracks.size()) - 1;
    }
    ProjectClip clip;
    clip.id = "gen_" + QUuid::createUuid().toString(QUuid::Id128).left(12).toStdString();
    clip.mediaId = clip.id;
    clip.generator = generator;
    clip.generatorSettings = settings;
    clip.name = Generators::clipName(generator, settings).toStdString();
    // Label colours set generated items apart from footage, as Premiere's
    // label defaults do (graphics, adjustment layers, synthetic media).
    clip.label = generator == Generators::kText || generator == Generators::kShape ? "#A690E0" // Violet (graphics)
               : generator == Generators::kAdjustment ? "#E384E3"    // Lavender
                                                      : "#CEC195";   // Tan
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
    // The target: the selected audio track, or else every audio track; the
    // edit point (two touching clips) nearest the playhead.
    const AudioTransitions::Info* info = AudioTransitions::find(transitionId);
    if (!info) return false;
    auto& tracks = Project::instance().getTracks();
    const int selected = trackControl ? trackControl->getSelectedTrack() : -1;
    const bool selectedAudio = selected >= 0 && selected < static_cast<int>(tracks.size()) &&
        tracks[static_cast<size_t>(selected)].type == TimelineTrackType::Audio;
    int bestTrack = -1;
    double best = 0.0;
    for (int t = 0; t < static_cast<int>(tracks.size()); ++t) {
        const auto& track = tracks[static_cast<size_t>(t)];
        if (track.type != TimelineTrackType::Audio || (selectedAudio && t != selected) || track.locked) continue;
        for (const auto& left : track.clips) {
            const double cut = left.timelineStart + left.sourceDuration;
            for (const auto& right : track.clips) {
                if (&left == &right || std::abs(right.timelineStart - cut) > 1e-3) continue;
                if (bestTrack < 0 || std::abs(cut - currentPlayhead) < std::abs(best - currentPlayhead)) {
                    bestTrack = t;
                    best = cut;
                }
            }
        }
    }
    if (bestTrack < 0) {
        statusBar()->showMessage("No audio edit point: put two audio clips next to each other (or cut one).", 3500);
        return false;
    }
    if (!addTransitionAtCut(bestTrack, best, QString::fromUtf8(info->id))) return false;
    AppState::instance().nameLastStep(QString("Apply %1").arg(info->name));
    statusBar()->showMessage(QString("%1 crossfade applied at %2 on %3.").arg(info->name,
        Timecode::format(best, sequenceFrameRate(), timecodeFormat),
        QString::fromStdString(tracks[static_cast<size_t>(bestTrack)].name)), 3000);
    return true;
}

void MainWindow::applyDefaultTransition() {
    // Premiere's Apply Default Transition: a Cross Dissolve at the edit point
    // nearest the playhead on the target track.
    auto& tracks = Project::instance().getTracks();
    const int trackIndex = trackControl ? trackControl->getSelectedTrack() : 0;
    if (trackIndex < 0 || trackIndex >= static_cast<int>(tracks.size()) ||
        tracks[static_cast<size_t>(trackIndex)].type != TimelineTrackType::Video) {
        statusBar()->showMessage("Select a video track with an edit point.", 3000);
        return;
    }
    const auto& track = tracks[static_cast<size_t>(trackIndex)];
    double best = -1.0;
    for (const auto& left : track.clips) {
        const double cut = left.timelineStart + left.sourceDuration;
        for (const auto& right : track.clips) {
            if (&left == &right || std::abs(right.timelineStart - cut) > 0.35) continue;
            if (best < 0.0 || std::abs(cut - currentPlayhead) < std::abs(best - currentPlayhead)) best = cut;
        }
    }
    if (best < 0.0) {
        statusBar()->showMessage("No edit point on this track: put two clips next to each other.", 3000);
        return;
    }
    if (addTransitionAtCut(trackIndex, best, "cross_dissolve")) {
        AppState::instance().nameLastStep("Apply Cross Dissolve");
        refreshActiveEffectsList();
        syncEffectStackToRenderer();
        statusBar()->showMessage(QString("Cross Dissolve applied at %1.").arg(Timecode::format(best, sequenceFrameRate(), timecodeFormat)), 3000);
    }
}
