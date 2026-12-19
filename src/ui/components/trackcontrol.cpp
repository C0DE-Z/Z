#include "trackcontrol.h"
#include "ui/labelui.h"
#include "ui/thememanager.h"
#include "ui/vector_icons.h"
#include <QSignalBlocker>
#include <QToolButton>
#include <QSettings>
#include <QMenu>
#include <cmath>

TrackControl::TrackControl(QWidget* parent) : QWidget(parent) {
    setObjectName("tracksContainer");
    setAttribute(Qt::WA_StyledBackground, true);
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(UiMetrics::gap, UiMetrics::gap, UiMetrics::gap, UiMetrics::gap);
    layout->setSpacing(UiMetrics::gap);

    auto* header = new QHBoxLayout();
    header->setSpacing(UiMetrics::tight);
    expandButton = new QToolButton(this);
    expandButton->setObjectName("trackDisclosure");
    expandButton->setText("Tracks");
    expandButton->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    expandButton->setCheckable(true);
    expandButton->setChecked(QSettings().value("Interface/TrackList", true).toBool());
    header->addWidget(expandButton, 1, Qt::AlignLeft);
    newVideo = new QPushButton("+ Video", this);
    newAudio = new QPushButton("+ Audio", this);
    newVideo->setAccessibleName("Add video track");
    newAudio->setAccessibleName("Add audio track");
    header->addWidget(newVideo);
    header->addWidget(newAudio);
    layout->addLayout(header);

    trackList = new QListWidget(this);
    trackList->setAccessibleName("Sequence tracks, front to back");
    trackList->setMinimumHeight(36);
    trackList->setTextElideMode(Qt::ElideMiddle);
    trackList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    trackList->setToolTip("Higher video tracks appear in front. Double-click to rename. Right-click for more actions.");
    trackList->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(trackList, &QListWidget::customContextMenuRequested, this, &TrackControl::showListMenu);
    layout->addWidget(trackList, 1);

    tools = new QWidget(this);
    auto* row = new QHBoxLayout(tools);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(UiMetrics::tight);
    const auto moveButton = [this](VectorIcon::Type icon, const QString& id, const QString& label) {
        auto* button = new QPushButton(VectorIcon::create(icon), {}, tools);
        button->setObjectName(id);
        button->setAccessibleName(label);
        button->setToolTip(label + " within video or audio tracks");
        button->setProperty("zRole", "key");
        button->setFixedWidth(UiMetrics::control);
        return button;
    };
    upTrackButton = moveButton(VectorIcon::Type::MoveUp, "moveTrackUp", "Move track up");
    downTrackButton = moveButton(VectorIcon::Type::MoveDown, "moveTrackDown", "Move track down");
    lockButton = new QPushButton("Lock", tools);
    moreButton = new QPushButton("More…", tools);
    moreButton->setObjectName("trackActions");
    moreButton->setAccessibleName("More track actions");
    for (auto* button : {upTrackButton, downTrackButton, lockButton, moreButton}) row->addWidget(button);
    layout->addWidget(tools);
    moreButton->setToolTip("Track settings, color, rename, duplicate or delete");
    setShortcutHints({}, {});
    connect(expandButton, &QToolButton::toggled, this, [this](bool show) {
        QSettings().setValue("Interface/TrackList", show);
        updateDisclosure();
    });
    connect(trackList, &QListWidget::currentRowChanged, this, [this] {
        updateMoveButtons();
        emit trackSelected(getSelectedTrack());
    });
    connect(newVideo, &QPushButton::clicked, this, &TrackControl::newVideoTrackRequested);
    connect(newAudio, &QPushButton::clicked, this, &TrackControl::newAudioTrackRequested);
    connect(upTrackButton, &QPushButton::clicked, this, &TrackControl::moveUpRequested);
    connect(downTrackButton, &QPushButton::clicked, this, &TrackControl::moveDownRequested);
    connect(lockButton, &QPushButton::clicked, this, &TrackControl::lockToggleRequested);
    connect(moreButton, &QPushButton::clicked, this, [this] {
        if (!trackList->currentItem()) return;
        trackList->scrollToItem(trackList->currentItem());
        showListMenu(trackList->visualItemRect(trackList->currentItem()).center());
    });
    connect(trackList, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem*) { emit renameRequested(); });
    updateDisclosure();
}

void TrackControl::updateDisclosure() {
    const bool visible = expandButton->isChecked() && trackList->count() > 0;
    const QString action = visible ? "Collapse track list" : "Show track list";
    expandButton->setAccessibleName(action);
    expandButton->setEnabled(trackList->count() > 0);
    expandButton->setArrowType(visible ? Qt::DownArrow : Qt::RightArrow);
    expandButton->setToolTip(trackList->count() ? QString("%1 (%2)").arg(action).arg(trackList->count())
                                                : QStringLiteral("Add a video or audio track to start."));
    trackList->setVisible(visible);
    tools->setVisible(visible);
    setMaximumHeight(visible ? QWIDGETSIZE_MAX : sizeHint().height());
}

void TrackControl::populateTracks(const std::vector<TimelineTrack>& tracks) {
    // Refreshing labels after an edit must not silently switch subsequent
    // track commands back to the first track.
    const QVariant currentId = trackList->currentItem() ? trackList->currentItem()->data(Qt::UserRole) : QVariant();
    const QSignalBlocker blocker(trackList);
    trackList->clear();
    trackColors.clear();
    trackTypes.clear();
    videoRows = TrackLayout::videoCount(tracks);
    for (int row = 0; row < static_cast<int>(tracks.size()); ++row) {
        const int index = TrackLayout::flipVideoBand(row, videoRows);
        const auto& track = tracks[index];
        trackColors.push_back(track.color);
        trackTypes.push_back(track.type);
        const bool isAudio = track.type == TimelineTrackType::Audio;
        const int number = isAudio ? index - videoRows + 1 : index + 1;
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
        item->setData(Qt::UserRole, track.id);
        item->setData(Qt::UserRole + 1, track.locked);
        item->setData(Qt::UserRole + 2, track.hidden);
        item->setData(Qt::UserRole + 3, track.muted);
        item->setToolTip(text);
        if (currentId.isValid() && currentId.toInt() == track.id) trackList->setCurrentItem(item);
        item->setIcon(LabelUi::swatch(LabelUi::color(track.color, isAudio ? Labels::kDefaultAudio : Labels::kDefaultVideo),
                                      track.hidden));
        if (track.hidden) {
            auto font = item->font();
            font.setItalic(true);
            item->setFont(font);
        }
    }
    updateMoveButtons();
    updateDisclosure();
}

void TrackControl::updateMoveButtons() {
    const int row = trackList->currentRow();
    const bool locked = row >= 0 && trackList->item(row)->data(Qt::UserRole + 1).toBool();
    moreButton->setEnabled(row >= 0);
    lockButton->setEnabled(row >= 0);
    lockButton->setText(locked ? "Unlock" : "Lock");
    lockButton->setToolTip(locked ? "Allow edits on this track" : "Prevent edits on this track");
    const auto canMove = [&](int to) {
        return row >= 0 && to >= 0 && to < trackList->count() && trackTypes[row] == trackTypes[to] &&
               !trackList->item(row)->data(Qt::UserRole + 1).toBool() && !trackList->item(to)->data(Qt::UserRole + 1).toBool();
    };
    upTrackButton->setEnabled(canMove(row - 1));
    downTrackButton->setEnabled(canMove(row + 1));
}

void TrackControl::selectTrack(int index) {
    if (index >= 0 && index < trackList->count()) {
        const QSignalBlocker blocker(trackList);
        trackList->setCurrentRow(TrackLayout::flipVideoBand(index, videoRows));
        updateMoveButtons();
    }
}

int TrackControl::getSelectedTrack() const {
    return TrackLayout::flipVideoBand(trackList->currentRow(), videoRows);
}

void TrackControl::setShortcutHints(const QString& videoKey, const QString& audioKey) {
    const auto hint = [](const QString& text, const QString& key) {
        return key.isEmpty() ? text : QString("%1 (%2)").arg(text, key);
    };
    newVideo->setToolTip(hint("Add video track", videoKey));
    newAudio->setToolTip(hint("Add audio track", audioKey));
}

void TrackControl::showListMenu(const QPoint& pos) {
    QListWidgetItem* item = trackList->itemAt(pos);
    if (!item) return;
    const int row = trackList->row(item);
    trackList->setCurrentRow(row);
    item = trackList->currentItem();
    if (!item) return;
    if (row < 0 || row >= static_cast<int>(trackColors.size())) return;
    const std::string current = trackColors[static_cast<size_t>(row)];
    const bool audio = trackTypes[static_cast<size_t>(row)] == TimelineTrackType::Audio;
    const bool locked = item->data(Qt::UserRole + 1).toBool();
    QMenu menu(this);
    menu.setObjectName("trackMenu");
    auto* visibility = audio ? nullptr : menu.addAction(item->data(Qt::UserRole + 2).toBool() ? "Show Video" : "Hide Video");
    auto* mute = menu.addAction(item->data(Qt::UserRole + 3).toBool() ? "Unmute Audio" : "Mute Audio");
    auto* volume = menu.addAction("Track Volume…");
    volume->setEnabled(!locked);
    menu.addSeparator();
    QAction* rename = menu.addAction("Rename…");
    rename->setEnabled(!locked);
    QMenu* colorMenu = menu.addMenu(LabelUi::swatch(LabelUi::color(current, audio ? Labels::kDefaultAudio : Labels::kDefaultVideo)),
                                    "Track Color");
    const auto colors = LabelUi::addColorActions(colorMenu, current, audio ? "Default (Teal)" : "Default (Pink)",
        LabelUi::color(std::string(), audio ? Labels::kDefaultAudio : Labels::kDefaultVideo));
    menu.addSeparator();
    QAction* duplicate = menu.addAction("Duplicate");
    QAction* remove = menu.addAction("Delete Track");
    remove->setEnabled(!locked);
    colorMenu->setEnabled(!locked);
    QAction* chosen = menu.exec(trackList->viewport()->mapToGlobal(pos));
    if (!chosen) return;
    if (chosen == visibility) {
        emit hideToggleRequested();
    } else if (chosen == mute) {
        emit muteToggleRequested();
    } else if (chosen == volume) {
        emit volumeRequested();
    } else if (chosen == rename) {
        emit renameRequested();
    } else if (chosen == duplicate) {
        emit duplicateRequested();
    } else if (chosen == remove) {
        emit deleteTrackRequested();
    } else if (const auto hex = LabelUi::resolve(this, chosen, colors, current, "Track Color")) {
        emit colorRequested(QString::fromStdString(*hex));
    }
}
