#include "trackcontrol.h"
#include "ui/labelui.h"
#include <QGridLayout>
#include <QColor>
#include <QMenu>
#include <cmath>

TrackControl::TrackControl(QWidget* parent) : QWidget(parent) {
    this->setObjectName("tracksContainer");
    this->setAttribute(Qt::WA_StyledBackground, true);
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(6);

    QLabel* title = new QLabel("TRACKS", this);
    title->setStyleSheet("font-weight: bold; color: #FF72AA; letter-spacing: 0.8px; font-size: 10px;");
    layout->addWidget(title);

    trackList = new QListWidget(this);
    trackList->setToolTip("Video tracks lower in this list (higher V number) are in front.\n"
        "Preview shows the front-most visible clip at the playhead. Double-click to rename; right-click for its color.");
    trackList->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(trackList, &QListWidget::customContextMenuRequested, this, &TrackControl::showListMenu);
    layout->addWidget(trackList, 1);

    QWidget* toolbar = new QWidget(this);
    QGridLayout* toolbarLayout = new QGridLayout(toolbar);
    toolbarLayout->setContentsMargins(0, 0, 0, 0);
    toolbarLayout->setSpacing(4);

    QPushButton* newVideoTrackButton = new QPushButton("+ Video", toolbar);
    QPushButton* newAudioTrackButton = new QPushButton("+ Audio", toolbar);
    QPushButton* upTrackButton = new QPushButton("Move Up", toolbar);
    QPushButton* downTrackButton = new QPushButton("Move Down", toolbar);
    QPushButton* deleteTrackButton = new QPushButton("Del Track", toolbar);
    cutClipButton = new QPushButton("Cut Clip", toolbar);
    deleteClipButton = new QPushButton("Del Clip", toolbar);
    QPushButton* hideButton = new QPushButton("Hide", toolbar);
    QPushButton* lockButton = new QPushButton("Lock", toolbar);
    QPushButton* muteButton = new QPushButton("Mute", toolbar);
    QPushButton* volumeButton = new QPushButton("Volume", toolbar);
    QPushButton* renameButton = new QPushButton("Rename", toolbar);
    QPushButton* duplicateButton = new QPushButton("Duplicate", toolbar);

    newVideoTrackButton->setToolTip("Add a video track");
    newAudioTrackButton->setToolTip("Add an audio track");
    upTrackButton->setToolTip("Move selected track up");
    downTrackButton->setToolTip("Move selected track down");
    deleteTrackButton->setToolTip("Delete selected track");
    setShortcutHints(QString(), QString());
    muteButton->setToolTip("Mute/unmute the selected track's audio in playback and export");
    volumeButton->setToolTip("Set the selected track's audio volume (dB)");
    hideButton->setToolTip("Show/hide the selected video track in Preview and export");
    lockButton->setToolTip("Lock/unlock the selected track against edits");
    renameButton->setToolTip("Rename the selected track");
    duplicateButton->setToolTip("Duplicate the selected track with its clips, effects and masks");

    toolbarLayout->addWidget(newVideoTrackButton, 0, 0);
    toolbarLayout->addWidget(newAudioTrackButton, 0, 1);
    toolbarLayout->addWidget(upTrackButton, 0, 2);
    toolbarLayout->addWidget(downTrackButton, 0, 3);
    toolbarLayout->addWidget(deleteTrackButton, 0, 4);
    toolbarLayout->addWidget(cutClipButton, 1, 0, 1, 2);
    toolbarLayout->addWidget(deleteClipButton, 1, 2, 1, 2);
    toolbarLayout->addWidget(muteButton, 1, 4);
    toolbarLayout->addWidget(volumeButton, 3, 0, 1, 5);
    toolbarLayout->addWidget(hideButton, 2, 0);
    toolbarLayout->addWidget(lockButton, 2, 1);
    toolbarLayout->addWidget(renameButton, 2, 2);
    toolbarLayout->addWidget(duplicateButton, 2, 3, 1, 2);

    layout->addWidget(toolbar);

    connect(trackList, &QListWidget::currentRowChanged, this, &TrackControl::trackSelected);
    connect(newVideoTrackButton, &QPushButton::clicked, this, &TrackControl::newVideoTrackRequested);
    connect(newAudioTrackButton, &QPushButton::clicked, this, &TrackControl::newAudioTrackRequested);
    connect(upTrackButton, &QPushButton::clicked, this, &TrackControl::moveUpRequested);
    connect(downTrackButton, &QPushButton::clicked, this, &TrackControl::moveDownRequested);
    connect(deleteTrackButton, &QPushButton::clicked, this, &TrackControl::deleteTrackRequested);
    connect(cutClipButton, &QPushButton::clicked, this, &TrackControl::cutClipRequested);
    connect(deleteClipButton, &QPushButton::clicked, this, &TrackControl::deleteClipRequested);
    connect(hideButton, &QPushButton::clicked, this, &TrackControl::hideToggleRequested);
    connect(lockButton, &QPushButton::clicked, this, &TrackControl::lockToggleRequested);
    connect(muteButton, &QPushButton::clicked, this, &TrackControl::muteToggleRequested);
    connect(volumeButton, &QPushButton::clicked, this, &TrackControl::volumeRequested);
    connect(renameButton, &QPushButton::clicked, this, &TrackControl::renameRequested);
    connect(duplicateButton, &QPushButton::clicked, this, &TrackControl::duplicateRequested);
    connect(trackList, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem*) { emit renameRequested(); });
}

void TrackControl::populateTracks(const std::vector<TimelineTrack>& tracks) {
    bool oldState = trackList->signalsBlocked();
    trackList->blockSignals(true);
    trackList->clear();
    trackColors.clear();
    trackTypes.clear();
    int videoNumber = 0;
    int audioNumber = 0;
    for (const auto& track : tracks) {
        trackColors.push_back(track.color);
        trackTypes.push_back(track.type);
        const bool isAudio = track.type == TimelineTrackType::Audio;
        const int number = isAudio ? ++audioNumber : ++videoNumber;
        const QString prefix = isAudio ? "A" : "V";
        const QString fallback = isAudio ? "Audio" : "Video";
        const QString name = track.name.empty() ? fallback : QString::fromStdString(track.name);
        QString text = QString("%1%2  %3").arg(prefix).arg(number).arg(name);
        if (track.hidden) text += "  · hidden";
        if (track.locked) text += "  · locked";
        if (!track.syncLocked) text += "  · sync off";
        if (track.muted) text += "  · muted";
        if (std::abs(track.volume - 1.0) > 1e-6) {
            text += QString("  · %1 dB").arg(track.volume > 0.0 ? 20.0 * std::log10(track.volume) : -60.0, 0, 'f', 1);
        }
        auto* item = new QListWidgetItem(text, trackList);
        item->setIcon(LabelUi::swatch(LabelUi::color(track.color, isAudio ? Labels::kDefaultAudio : Labels::kDefaultVideo),
                                      track.hidden));
        if (track.hidden) item->setForeground(QColor("#6E6870"));
    }
    trackList->blockSignals(oldState);
}

void TrackControl::selectTrack(int index) {
    if (index >= 0 && index < trackList->count()) {
        bool oldState = trackList->signalsBlocked();
        trackList->blockSignals(true);
        trackList->setCurrentRow(index);
        trackList->blockSignals(oldState);
    }
}

int TrackControl::getSelectedTrack() const {
    return trackList->currentRow();
}

void TrackControl::setShortcutHints(const QString& cutClipKey, const QString& deleteClipKey) {
    const auto hint = [](const QString& text, const QString& key) {
        return key.isEmpty() ? text : QString("%1 (%2)").arg(text, key);
    };
    if (cutClipButton) cutClipButton->setToolTip(hint("Cut the selected clip (and its linked clips) at the playhead", cutClipKey));
    if (deleteClipButton) deleteClipButton->setToolTip(hint("Delete the selected clips", deleteClipKey));
}

void TrackControl::showListMenu(const QPoint& pos) {
    QListWidgetItem* item = trackList->itemAt(pos);
    if (!item) return;
    const int row = trackList->row(item);
    trackList->setCurrentRow(row); // selects the track (trackSelected)
    if (row < 0 || row >= static_cast<int>(trackColors.size())) return;
    const std::string current = trackColors[static_cast<size_t>(row)];
    const bool audio = trackTypes[static_cast<size_t>(row)] == TimelineTrackType::Audio;
    QMenu menu(this);
    QAction* rename = menu.addAction("Rename…");
    QMenu* colorMenu = menu.addMenu(LabelUi::swatch(LabelUi::color(current, audio ? Labels::kDefaultAudio : Labels::kDefaultVideo)),
                                    "Track Color");
    const auto colors = LabelUi::addColorActions(colorMenu, current, audio ? "Default (Teal)" : "Default (Pink)",
        LabelUi::color(std::string(), audio ? Labels::kDefaultAudio : Labels::kDefaultVideo));
    menu.addSeparator();
    QAction* duplicate = menu.addAction("Duplicate");
    QAction* remove = menu.addAction("Delete Track");
    QAction* chosen = menu.exec(trackList->viewport()->mapToGlobal(pos));
    if (!chosen) return;
    if (chosen == rename) {
        emit renameRequested();
    } else if (chosen == duplicate) {
        emit duplicateRequested();
    } else if (chosen == remove) {
        emit deleteTrackRequested();
    } else if (const auto hex = LabelUi::resolve(this, chosen, colors, current, "Track Color")) {
        emit colorRequested(QString::fromStdString(*hex));
    }
}
