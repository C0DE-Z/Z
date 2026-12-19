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
    void setShortcutHints(const QString& videoKey, const QString& audioKey);

signals:
    void trackSelected(int index);
    
    void newVideoTrackRequested();
    void newAudioTrackRequested();
    void moveUpRequested();
    void moveDownRequested();
    void deleteTrackRequested();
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
    class QToolButton* expandButton = nullptr;
    QWidget* tools = nullptr;
    QPushButton* newVideo = nullptr;
    QPushButton* newAudio = nullptr;
    QPushButton* lockButton = nullptr;
    QPushButton* moreButton = nullptr;
    std::vector<std::string> trackColors; // per row, for the colour menu
    int videoRows = 0;
    std::vector<TimelineTrackType> trackTypes;
    void showListMenu(const QPoint& pos);
    void updateDisclosure();
    void updateMoveButtons();
    QPushButton* upTrackButton = nullptr;
    QPushButton* downTrackButton = nullptr;
};

#endif
