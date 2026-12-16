#ifndef AUDIOMIXERPANEL_H
#define AUDIOMIXERPANEL_H

#include <QWidget>

#include <array>
#include <vector>

class QDial;
class QDoubleSpinBox;
class QHBoxLayout;
class QLabel;
class QScrollArea;
class QSlider;
class QSpinBox;
class QTimer;
class QToolButton;
class MixerMeter;

// Premiere's Audio Track Mixer: one channel strip per audio track (pan,
// mute and solo, a volume fader with a numeric dB field, a live peak meter)
// and a master strip. The strips edit the project's tracks directly (the
// same values as the timeline's track headers). Every gesture is one undo
// step: editStarted comes before its first change, editChanged after each
// change (the receiver refreshes playback, so edits are heard at once) and
// editFinished at the end: on release for a drag, shortly after the last
// wheel or key step otherwise. Mute and solo are requested from the
// receiver, which owns those commands.
class AudioMixerPanel : public QWidget {
    Q_OBJECT
public:
    explicit AudioMixerPanel(QWidget* parent = nullptr);

    // Shows the project's tracks: rebuilds the strips when tracks were added,
    // removed or reordered, otherwise updates names, colours and values.
    void refresh();
    // Live peaks from the audio engine (linear): per track index, master L/R.
    void setMeterLevels(const std::array<float, 32>& trackPeaks, float masterLeft, float masterRight, bool clipped);
    // Ends a pending wheel / keyboard gesture now (before an undo, in tests).
    void finishGesture();
    bool gestureInProgress() const { return gestureActive; }
    // The last loudness measurement of the sequence (shown under the master).
    void setLoudnessReadout(const QString& text, const QString& details);
    QString loudnessReadout() const;

    // The controls of a track's strip (nullptr when the track has no strip).
    QSlider* volumeFader(int trackIndex) const;
    QDial* panKnob(int trackIndex) const;
    QToolButton* muteButton(int trackIndex) const;
    QToolButton* soloButton(int trackIndex) const;
    QToolButton* effectsButton(int trackIndex) const; // -1: the master's
    QSlider* masterFader() const { return masterFaderSlider; }
    int stripCount() const { return static_cast<int>(strips.size()); }

    // Fader positions are tenths of a dB; the bottom is silence (−∞).
    static constexpr int kMinDbTenths = -600;
    static constexpr int kMaxDbTenths = 120;
    static double gainFromTenths(int tenths);
    static int tenthsFromGain(double gain);

signals:
    void editStarted(const QString& description);
    void editChanged();
    void editFinished();
    void trackToggleRequested(int trackIndex, const QString& what); // "mute", "solo"
    void trackSelected(int trackIndex);
    // "LUFS" under the master: measure the sequence (or In to Out).
    void loudnessRequested();
    // "FX" on a strip: edit that track's audio effects (-1: the master's).
    void effectsRequested(int trackIndex);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    struct Strip {
        int trackIndex = -1;
        QWidget* widget = nullptr;
        QLabel* colorBar = nullptr;
        QToolButton* name = nullptr;
        QDial* pan = nullptr;
        QSpinBox* panValue = nullptr;
        QToolButton* mute = nullptr;
        QToolButton* solo = nullptr;
        QToolButton* effects = nullptr;
        QSlider* fader = nullptr;
        QDoubleSpinBox* dbValue = nullptr;
        MixerMeter* meter = nullptr;
    };
    std::vector<Strip> strips;
    std::vector<int> shownTrackIds; // ids of the tracks shown, in order (rebuild on change)

    QScrollArea* scroll = nullptr;
    QWidget* stripHost = nullptr;
    QHBoxLayout* stripLayout = nullptr;
    QLabel* emptyNote = nullptr;
    QSlider* masterFaderSlider = nullptr;
    QDoubleSpinBox* masterDbValue = nullptr;
    MixerMeter* masterMeter = nullptr;
    QLabel* loudnessLabel = nullptr;
    QToolButton* masterEffects = nullptr;

    // Pan knobs are dragged relatively (up / right turns right; Shift for
    // fine steps), so a click never makes the pan jump to the pointer.
    QDial* dialDragging = nullptr;
    QPoint dialDragOrigin;
    int dialDragStartValue = 0;

    QTimer* gestureTimer = nullptr;
    bool gestureActive = false;
    const QObject* gestureControl = nullptr;
    bool updating = false;

    void rebuild(const std::vector<int>& trackIndices);
    Strip makeStrip(int trackIndex);
    QWidget* makeMasterStrip();
    void updateStrip(Strip& strip);
    const Strip* stripFor(int trackIndex) const;
    void beginGesture(const QObject* control, const QString& description);
    void finishGestureWhenIdle();
    void applyTrackVolume(int trackIndex, int tenths);
    void applyTrackPan(int trackIndex, int value);
    void applyMasterVolume(int tenths);
};

#endif // AUDIOMIXERPANEL_H
