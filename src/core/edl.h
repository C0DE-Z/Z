#ifndef EDL_H
#define EDL_H

// CMX 3600 edit decision list export (Premiere's File > Export > EDL), the
// interchange format most finishing, grading and audio tools read.
//
//  * One video track ("V") and up to four audio tracks ("A", "A2", "A3",
//    "A4"), each clip one cut event; reel "AX" with "* FROM CLIP NAME" and
//    "* SOURCE FILE" comments naming the media.
//  * Source timecode is media time from 00:00:00:00; record timecode is the
//    sequence time. Non-drop-frame timecode at the rounded frame rate.
//  * Constant speed (and reverse) is written as an M2 motion line. Speed
//    ramps and frame holds are written as their average speed or a still,
//    with a note. Transitions are listed as comments (events stay cuts).
//  * Generated clips (titles, mattes, shapes) have no media: black video is
//    written as reel "BL", the others are left out with a note.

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
