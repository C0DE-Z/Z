#ifndef EDL_H
#define EDL_H

// CMX 3600: export ramps at average speed and transitions as cuts with notes.

#include <QString>
#include <QStringList>

#include <string>
#include <vector>

struct TimelineTrack;

namespace Edl {

struct Options {
    QString title = "Sequence";
    double fps = 30.0;
    int videoTrack = -1;              // track index; -1: the first video track
    std::vector<int> audioTracks;     // up to 4 track indices; empty: the first audio tracks
};

struct Result {
    QString text;
    int events = 0;
    QStringList notes;                // what could not be represented exactly
};

Result exportCmx3600(const std::vector<TimelineTrack>& tracks, const Options& options);

// "HH:MM:SS:FF" (non-drop) for `seconds` at `fps` frames per second.
QString timecode(double seconds, int fps);

} // namespace Edl

#endif // EDL_H
