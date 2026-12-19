#include "mainwindow.h"
#include "ui/editorcontrols.h"
#include "ui/thememanager.h"
#include "core/appstate.h"
#include "ui/components/generatorpanel.h"
#include "ui/components/sourcemonitor.h"
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QSignalBlocker>
#include <QStatusBar>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

namespace {
enum class Field { Gain, Pan, FadeIn, FadeOut };

double insideFade(double length, double outside) {
    return std::max(0.0, length - outside);
}
}

void MainWindow::selectAtPlayhead() {
    const auto& tracks = Project::instance().getTracks();
    const int videos = TrackLayout::videoCount(tracks);
    const bool targeted = TimelineEdit::hasTargets(tracks);
    // Match the order on screen, including which clip is on top within a row.
    for (int row = 0; row < static_cast<int>(tracks.size()); ++row) {
        const int index = TrackLayout::flipVideoBand(row, videos);
        const auto& track = tracks[index];
        if (track.hidden || (targeted && !track.targeted)) continue;
        for (int i = static_cast<int>(track.clips.size()) - 1; i >= 0; --i) {
            const auto& clip = track.clips[i];
            if (!clip.enabled || currentPlayhead < clip.timelineStart ||
                currentPlayhead >= clip.timelineStart + clip.sourceDuration) continue;
            timelinePanel->clearSelection();
            timelinePanel->setSelectedMarker({});
            selectClip(index, i);
            timelinePanel->revealTrack(index);
            return;
        }
    }
    statusBar()->showMessage(targeted ? "No clip at the playhead on targeted tracks."
                                     : "No clip at the playhead.", 3000);
}

class MainWindow::SelectionControls final : public QWidget {
public:
    explicit SelectionControls(MainWindow& editor, QWidget* parent) : QWidget(parent), editor(editor) {
        setObjectName("selectionProperties");
        layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(6);
        title = new ElidedLabel({}, this);
        title->setObjectName("selectionSummary");
        QFont font = title->font();
        font.setBold(true);
        title->setFont(font);
        layout->addWidget(title);
        detail = new QLabel(this);
        detail->setWordWrap(true);
        detail->setTextFormat(Qt::PlainText);
        layout->addWidget(detail);

        audio = new QWidget(this);
        audio->setObjectName("clipAudioControls");
        auto* form = new QFormLayout(audio);
        form->setContentsMargins(0, 4, 0, 2);
        form->setRowWrapPolicy(QFormLayout::WrapLongRows);
        form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        gain = addField(form, Field::Gain, "Volume", "clipGainDb", " dB", 1, 0.5);
        gain->setRange(-60, 12);
        gain->setSpecialValueText("Silent");
        pan = addField(form, Field::Pan, "Pan", "clipPan", " %", 1, 1);
        pan->setRange(-100, 100);
        pan->setToolTip("Negative values move left, positive values move right. Zero is center.");
        fadeIn = addField(form, Field::FadeIn, "Fade in", "clipFadeIn", " s", 3, 0.1);
        fadeOut = addField(form, Field::FadeOut, "Fade out", "clipFadeOut", " s", 3, 0.1);
        layout->addWidget(audio);

        auto* buttons = new QWidget(this);
        buttons->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Minimum);
        effectActions = new QHBoxLayout(buttons);
        effectActions->setContentsMargins(0, 0, 0, 0);
        effectActions->setSpacing(UiMetrics::tight);
        browse = new QPushButton("Add effect", buttons);
        stack = new QPushButton("Active effects", buttons);
        effectActions->addWidget(browse);
        effectActions->addWidget(stack);
        layout->addWidget(buttons);
        videoButtons = buttons;
        connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, &SelectionControls::arrangeActions);
        connect(browse, &QPushButton::clicked, &editor, &MainWindow::showEffectsLibrary);
        connect(stack, &QPushButton::clicked, &editor, [&editor] { editor.revealPanel("panelActiveEffects"); });
        editor.bindShortcutTooltip(browse, "Find an effect or transition", "view.effects");
        editor.bindShortcutTooltip(stack, "Edit or remove an effect", "view.active_effects");

        moreAudio = button("Volume, fades and keyframes…", "editAudioDetails", editor.clipAudioAct);
        mixer = button("Audio mixer", "openMixer");
        connect(mixer, &QPushButton::clicked, &editor, [&editor] { editor.revealPanel("panelAudioMixer"); });
        move = button("Move to time…", "positionClips");
        connect(move, &QPushButton::clicked, &editor, &MainWindow::positionSelection);
        duplicate = button("Duplicate", "duplicateClips", editor.duplicateAct);
        group = button("Group", "groupClips", editor.groupAct);
        ungroup = button("Ungroup", "ungroupClips", editor.ungroupAct);
        toggle = button("Enable / disable clips", "enableClips", editor.enableClipAct);
    }

    void refresh(const std::vector<TimelineTrack>& tracks, const TimelineEdit::ClipLocation& at,
                 const TimelineEdit::ClipIdSet& selection) {
        const bool many = editor.multipleClips;
        const auto* track = at ? &tracks[at.track] : nullptr;
        const auto* clip = track ? &track->clips[at.clip] : nullptr;
        const bool isAudio = track && !many && track->type == TimelineTrackType::Audio;
        const bool video = track && !many && !isAudio;
        const bool locked = many ? TimelineEdit::anyOnLockedTrack(tracks, selection) : (track && track->locked);
        target = isAudio ? clip->id : std::string();
        editor.motionPanel->setVisible(video);
        editor.motionPanel->setEnabled(!locked);
        editor.generatorPanel->setEnabled(!locked);
        audio->setVisible(isAudio);
        audio->setEnabled(!locked);
        videoButtons->setVisible(video);
        browse->setEnabled(!locked);
        mixer->setVisible(isAudio);
        const bool multipleAudio = many && !TimelineEdit::audibleClipsIn(tracks, selection).empty();
        moreAudio->setVisible(isAudio || multipleAudio);
        moreAudio->setEnabled(!locked);
        for (auto* control : {move, duplicate, toggle, group, ungroup}) {
            control->setVisible(many);
            control->setEnabled(!locked);
        }
        if (many) {
            group->setVisible(TimelineEdit::canGroup(tracks, selection));
            ungroup->setVisible(TimelineEdit::canUngroup(tracks, selection));
        }
        QString heading, hint;
        if (many) {
            heading = QString("%1 clips selected").arg(selection.size());
            hint = "These changes apply to the selection. Select one clip for its own controls.";
        } else if (isAudio) {
            heading = "Audio  ·  " + QString::fromStdString(clip->name);
            const auto left = insideFade(clip->fadeIn, clip->fadeInOutside);
            const auto right = insideFade(clip->fadeOut, clip->fadeOutOutside);
            const bool animated = !clip->gainKeys.empty();
            gain->setEnabled(!animated);
            gain->setSpecialValueText(animated ? "Animated" : "Silent");
            setNumber(gain, animated ? -60.0 : ClipGain::linearToDb(clip->volume));
            setNumber(pan, clip->pan * 100.0);
            setNumber(fadeIn, left, std::max(0.0, clip->sourceDuration - right));
            setNumber(fadeOut, right, std::max(0.0, clip->sourceDuration - left));
            if (animated) hint = "Volume is animated. Use the timeline or shift the keyframes together.";
        } else if (!video) {
            heading = "Clip properties";
            hint = "Select a clip in the timeline to adjust its picture or sound.";
        }
        if (locked) hint = many ? "Unlock the selected tracks before editing." : "Track locked. Unlock it on the timeline to edit.";
        title->setText(heading);
        title->setToolTip(heading);
        title->setVisible(!heading.isEmpty());
        detail->setText(hint);
        detail->setVisible(!hint.isEmpty());
    }

protected:
    void resizeEvent(QResizeEvent* event) override {
        QWidget::resizeEvent(event);
        arrangeActions();
    }

private:
    void arrangeActions() {
        const int both = browse->sizeHint().width() + stack->sizeHint().width() + effectActions->spacing();
        effectActions->setDirection(width() < both ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);
    }

    MainWindow& editor;
    QBoxLayout* effectActions;
    QVBoxLayout* layout;
    QLabel *title, *detail;
    QWidget *audio, *videoButtons;
    QDoubleSpinBox *gain, *pan, *fadeIn, *fadeOut;
    QPushButton *browse, *stack, *moreAudio, *mixer, *move, *duplicate, *group, *ungroup, *toggle;
    std::string target;

    QPushButton* button(const QString& text, const char* name, QAction* action = nullptr) {
        auto* result = new QPushButton(text, this);
        result->setObjectName(name);
        layout->addWidget(result);
        if (action) connect(result, &QPushButton::clicked, action, &QAction::trigger);
        return result;
    }

    static void setNumber(QDoubleSpinBox* spin, double value, double maximum = -1.0) {
        const QSignalBlocker blocker(spin);
        if (maximum >= 0.0) spin->setMaximum(maximum);
        spin->setValue(value);
    }

    QDoubleSpinBox* addField(QFormLayout* form, Field field, const QString& label, const char* name,
                             const QString& suffix, int decimals, double step) {
        auto* spin = new FocusWheel<QDoubleSpinBox>(audio);
        spin->setObjectName(name);
        spin->setAccessibleName("Clip " + label);
        spin->setDecimals(decimals);
        spin->setSingleStep(step);
        spin->setSuffix(suffix);
        spin->setKeyboardTracking(false);
        form->addRow(label, spin);
        connect(spin, &QDoubleSpinBox::valueChanged, this, [this, field](double value) { editAudio(field, value); });
        return spin;
    }

    void editAudio(Field field, double value) {
        if (target.empty() || editor.selectedClipId.toStdString() != target || editor.multipleClips) return;
        auto& tracks = Project::instance().getTracks();
        const auto at = TimelineEdit::findClip(tracks, target);
        if (!at || tracks[at.track].type != TimelineTrackType::Audio || editor.rejectIfTrackLocked(at.track)) return;
        auto& clip = tracks[at.track].clips[at.clip];
        if (field == Field::Gain && !clip.gainKeys.empty()) return;
        const bool incoming = field == Field::FadeIn;
        if (field == Field::Gain) {
            value = value <= -60.0 ? 0 : ClipGain::dbToLinear(value);
            if (std::abs(value - clip.volume) < 1e-9) return;
            AppState::instance().pushUndoState("Clip volume");
            clip.volume = value;
        } else if (field == Field::Pan) {
            value /= 100.0;
            if (std::abs(value - clip.pan) < 1e-9) return;
            AppState::instance().pushUndoState("Clip pan");
            clip.pan = value;
        } else {
            const double other = incoming ? insideFade(clip.fadeOut, clip.fadeOutOutside) : insideFade(clip.fadeIn, clip.fadeInOutside);
            auto& length = incoming ? clip.fadeIn : clip.fadeOut;
            auto& outside = incoming ? clip.fadeInOutside : clip.fadeOutOutside;
            value = std::clamp(value, 0.0, std::max(0.0, clip.sourceDuration - other));
            if (std::abs(value - insideFade(length, outside)) < 1e-9) return;
            AppState::instance().pushUndoState(incoming ? "Fade in" : "Fade out");
            length = value;
            outside = 0;
        }
        editor.refreshClipAudio();
    }
};

QWidget* MainWindow::createSelectionControls(QWidget* parent) {
    selectionControls = new SelectionControls(*this, parent);
    return selectionControls;
}

void MainWindow::refreshSelectionControls() {
    if (!selectionControls || !timelinePanel || !motionPanel) return;
    const auto& tracks = Project::instance().getTracks();
    const auto& ids = timelinePanel->selectedClips();
    multipleClips = ids.size() > 1 && !TimelineEdit::isLinkedPair(tracks, ids);
    const auto at = selectedClipId.isEmpty() ? TimelineEdit::ClipLocation{} : TimelineEdit::findClip(tracks, selectedClipId.toStdString());
    selectionControls->refresh(tracks, at, ids);
}

void MainWindow::showSelectionProperties() {
    auto* inspector = panelByName("panelInspector");
    if (!inspector || !effectControlsDock || effectControlsDock->isHidden() || inspector->visibleRegion().isEmpty()) return;
    if (tabifiedDockWidgets(inspector).contains(effectControlsDock) && !inspectorPanel->hasEffect()) effectControlsDock->raise();
}

namespace {
using AudioTargets = std::vector<ProjectClip*>;

template<class Read>
bool differs(const AudioTargets& clips, Read read) {
    const auto value = read(*clips.front());
    return std::any_of(clips.begin() + 1, clips.end(), [&](const auto* clip) { return read(*clip) != value; });
}

void mixedNumber(QDoubleSpinBox* field) {
    field->setMinimum(field->minimum() - std::pow(10.0, -field->decimals()));
    field->setSpecialValueText("Mixed — keep");
    field->setValue(field->minimum());
}

void mixedChoice(QComboBox* field) {
    field->insertItem(0, "Mixed — keep");
    field->setCurrentIndex(0);
}

void addAudioButtons(QDialog& dialog, QFormLayout* form) {
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    form->addRow(buttons);
}
} // namespace

std::vector<ProjectClip*> MainWindow::audioTargets() {
    auto& tracks = Project::instance().getTracks();
    const auto ids = TimelineEdit::audibleClipsIn(tracks, currentSelection());
    if (ids.empty()) {
        statusBar()->showMessage("Select an audio clip to edit its sound.", 3000);
        return {};
    }
    const TimelineEdit::ClipIdSet selected(ids.begin(), ids.end());
    if (TimelineEdit::anyOnLockedTrack(tracks, selected)) {
        statusBar()->showMessage("Unlock the selected audio tracks to edit their clips.", 3500);
        return {};
    }
    std::vector<ProjectClip*> targets;
    for (auto& track : tracks) {
        for (auto& clip : track.clips) if (selected.count(clip.id)) targets.push_back(&clip);
    }
    return targets;
}

void MainWindow::refreshClipAudio() {
    if (!sourceMonitor || !sourceMonitor->isPlaying()) syncAudioTimeline();
    timelinePanel->pruneSelection();
    refreshSelectionControls();
}

void MainWindow::audioChannelsDialog() {
    const auto targets = audioTargets();
    if (targets.empty()) return;
    const auto revision = editCounter;
    const auto* first = targets.front();
    QDialog dialog(this);
    dialog.setObjectName("audioChannelsDialog");
    dialog.setWindowTitle(targets.size() == 1 ? QString("Audio Channels & Pan") : QString("Audio Channels & Pan (%1 clips)").arg(targets.size()));
    auto* form = new QFormLayout(&dialog);
    auto* mode = new FocusWheel<QComboBox>(&dialog);
    mode->setObjectName("audioChannelsMode");
    mode->addItem("Stereo (as recorded)", static_cast<int>(AudioChannelMode::Stereo));
    mode->addItem("Fill Right with Left (left channel on both)", static_cast<int>(AudioChannelMode::LeftToBoth));
    mode->addItem("Fill Left with Right (right channel on both)", static_cast<int>(AudioChannelMode::RightToBoth));
    mode->addItem("Swap Channels", static_cast<int>(AudioChannelMode::Swap));
    mode->addItem("Mono (sum of both)", static_cast<int>(AudioChannelMode::Mono));
    mode->setToolTip("For a microphone recorded on only one channel, fill the other side with that channel.");
    mode->setCurrentIndex(mode->findData(static_cast<int>(first->audioChannels)));
    if (differs(targets, [](const auto& clip) { return clip.audioChannels; })) mixedChoice(mode);
    form->addRow("Channels", mode);
    auto* pan = new FocusWheel<QDoubleSpinBox>(&dialog);
    pan->setObjectName("audioChannelsPan");
    pan->setRange(-100.0, 100.0);
    pan->setDecimals(1);
    pan->setSingleStep(1.0);
    pan->setSuffix(" %");
    pan->setValue(first->pan * 100.0);
    pan->setToolTip("Negative values move left, positive values move right. Zero is center.");
    if (differs(targets, [](const auto& clip) { return clip.pan; })) mixedNumber(pan);
    form->addRow("Pan", pan);
    addAudioButtons(dialog, form);
    const auto originalMode = mode->currentIndex();
    const auto originalPan = pan->value();
    if (dialog.exec() != QDialog::Accepted || revision != editCounter) return;
    const bool setMode = originalMode != mode->currentIndex() && mode->currentData().isValid();
    const bool setPan = originalPan != pan->value();
    if (!setMode && !setPan) return;
    AppState::instance().pushUndoState("Audio channels");
    for (auto* clip : targets) {
        if (setMode) clip->audioChannels = static_cast<AudioChannelMode>(mode->currentData().toInt());
        if (setPan) clip->pan = pan->value() / 100.0;
    }
    refreshClipAudio();
    statusBar()->showMessage(setMode ? "Updated audio channels." : "Updated clip pan.", 2500);
}

void MainWindow::setSelectionVolume() {
    const auto targets = audioTargets();
    if (targets.empty()) return;
    const auto revision = editCounter;
    const auto& first = *targets.front();
    const bool keyed = std::any_of(targets.begin(), targets.end(), [](const auto* clip) { return !clip->gainKeys.empty(); });
    QDialog dialog(this);
    dialog.setObjectName("clipVolumeDialog");
    dialog.setWindowTitle(targets.size() == 1 ? QString("Clip Volume & Fades") : QString("Clip Volume & Fades (%1 clips)").arg(targets.size()));
    auto* form = new QFormLayout(&dialog);
    auto* hint = new QLabel(targets.size() == 1 ? "Double-click the clip’s volume line to add a keyframe."
                                               : "Only the fields you change will be applied to the selected audio.", &dialog);
    hint->setWordWrap(true);
    form->addRow(hint);
    auto* gain = new FocusWheel<QDoubleSpinBox>(&dialog);
    gain->setObjectName("audioLevel");
    gain->setRange(-60.0, 12.0);
    gain->setDecimals(1);
    gain->setSuffix(" dB");
    gain->setSingleStep(0.5);
    gain->setSpecialValueText("Silent");
    gain->setValue(ClipGain::linearToDb(first.volume));
    gain->setToolTip("Before track and master volume. Set to −60 dB to silence the clip.");
    if (differs(targets, [](const auto& clip) { return clip.volume; })) mixedNumber(gain);
    form->addRow("Clip volume", gain);
    QDoubleSpinBox* offset = nullptr;
    QCheckBox* clear = nullptr;
    if (keyed) {
        gain->setEnabled(false);
        offset = new FocusWheel<QDoubleSpinBox>(&dialog);
        offset->setObjectName("audioKeyOffset");
        offset->setRange(-48.0, 24.0);
        offset->setDecimals(1);
        offset->setSuffix(" dB");
        form->addRow("Shift volume keyframes by", offset);
        clear = new QCheckBox("Remove keyframes and use clip volume", &dialog);
        form->addRow(clear);
        connect(clear, &QCheckBox::toggled, gain, &QWidget::setEnabled);
        connect(clear, &QCheckBox::toggled, offset, &QWidget::setDisabled);
    }
    struct FadeFields {
        QDoubleSpinBox* duration;
        QComboBox* shape;
        double originalDuration;
        int originalShape;
        bool setTime() const { return duration->value() != originalDuration; }
        bool setShape() const { return shape->currentIndex() != originalShape && shape->currentData().isValid(); }
    };
    const auto fadeFields = [&](const QString& label, const QString& id, auto length, auto shape) {
        auto* spin = new FocusWheel<QDoubleSpinBox>(&dialog);
        spin->setObjectName(id);
        spin->setAccessibleName(label + " duration");
        spin->setRange(0.0, 600.0);
        spin->setDecimals(3);
        spin->setSingleStep(0.1);
        spin->setSuffix(" s");
        spin->setValue(length(first));
        if (differs(targets, length)) mixedNumber(spin);
        auto* combo = new FocusWheel<QComboBox>(&dialog);
        combo->setObjectName(id + "Shape");
        combo->setAccessibleName(label + " shape");
        combo->addItem("Linear", static_cast<int>(FadeShape::Linear));
        combo->addItem("Equal power", static_cast<int>(FadeShape::EqualPower));
        combo->setCurrentIndex(combo->findData(static_cast<int>(shape(first))));
        if (differs(targets, shape)) mixedChoice(combo);
        auto* row = new QHBoxLayout();
        row->addWidget(spin);
        row->addWidget(combo);
        form->addRow(label, row);
        return FadeFields{spin, combo, spin->value(), combo->currentIndex()};
    };
    const auto left = [](const auto& clip) { return insideFade(clip.fadeIn, clip.fadeInOutside); };
    const auto right = [](const auto& clip) { return insideFade(clip.fadeOut, clip.fadeOutOutside); };
    const auto in = fadeFields("Fade in", "audioFadeIn", left, [](const auto& clip) { return clip.fadeInShape; });
    const auto out = fadeFields("Fade out", "audioFadeOut", right, [](const auto& clip) { return clip.fadeOutShape; });
    const auto initialGain = gain->value();
    addAudioButtons(dialog, form);
    if (dialog.exec() != QDialog::Accepted || revision != editCounter) return;
    const bool removeKeys = clear && clear->isChecked();
    const double delta = offset && !removeKeys ? offset->value() : 0.0;
    const bool setGain = gain->isEnabled() && initialGain != gain->value();
    if (!removeKeys && delta == 0.0 && !setGain && !in.setTime() && !out.setTime() && !in.setShape() && !out.setShape()) return;
    AppState::instance().pushUndoState("Clip volume and fades");
    bool limited = false;
    for (auto* clip : targets) {
        if (removeKeys) clip->gainKeys.clear();
        if (setGain) clip->volume = gain->value() <= -60.0 ? 0.0 : ClipGain::dbToLinear(gain->value());
        if (delta != 0.0) {
            for (auto& key : clip->gainKeys) key.gainDb = ClipGain::clampDb(key.gainDb + delta);
        }
        if (in.setShape()) clip->fadeInShape = static_cast<FadeShape>(in.shape->currentData().toInt());
        if (out.setShape()) clip->fadeOutShape = static_cast<FadeShape>(out.shape->currentData().toInt());
        if (in.setTime()) {
            const double available = clip->sourceDuration - (out.setTime() ? 0.0 : right(*clip));
            clip->fadeIn = std::min(in.duration->value(), std::max(0.0, available));
            clip->fadeInOutside = 0;
            limited |= clip->fadeIn < in.duration->value();
        }
        if (out.setTime()) {
            clip->fadeOut = std::min(out.duration->value(), std::max(0.0, clip->sourceDuration - left(*clip)));
            clip->fadeOutOutside = 0;
            limited |= clip->fadeOut < out.duration->value();
        }
    }
    refreshClipAudio();
    statusBar()->showMessage(limited ? "Fades shortened to fit without overlap." : "Clip audio updated.", 3000);
}
