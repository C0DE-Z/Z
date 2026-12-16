#ifndef TRACKCONTROL_H
#define TRACKCONTROL_H

#include <QWidget>
#include <QListWidget>
#include <QPushButton>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QLabel>
#include "core/project.h"

class TrackControl : public QWidget {
    Q_OBJECT
public:
    explicit TrackControl(QWidget* parent = nullptr);

    void populateTracks(const std::vector<TimelineTrack>& tracks);
    void selectTrack(int index);
    int getSelectedTrack() const;
    // Tooltip hints for the clip buttons, from the active shortcut bindings
    // (empty = unassigned, no key shown).
    void setShortcutHints(const QString& cutClipKey, const QString& deleteClipKey);

signals:
    void trackSelected(int index);
    
    void newVideoTrackRequested();
    void newAudioTrackRequested();
    void moveUpRequested();
    void moveDownRequested();
    void deleteTrackRequested();
    void cutClipRequested();
    void deleteClipRequested();
    void hideToggleRequested();
    void lockToggleRequested();
    void muteToggleRequested();
    void volumeRequested();
    void renameRequested();
    void duplicateRequested();
    // Track colour picked from the list's menu ("" = the default colour).
    void colorRequested(const QString& hex);

private:
    QListWidget* trackList;
    std::vector<std::string> trackColors; // per row, for the colour menu
    std::vector<TimelineTrackType> trackTypes;
    void showListMenu(const QPoint& pos);
    QPushButton* cutClipButton = nullptr;
    QPushButton* deleteClipButton = nullptr;
};

#endif
