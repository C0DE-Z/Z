#ifndef Z_UI_VECTOR_ICONS_H
#define Z_UI_VECTOR_ICONS_H

#include <QCursor>
#include <QIcon>

namespace VectorIcon {

enum class Type {
    Play,
    Pause,
    StepForward,
    StepBackward,
    JumpStart,
    JumpEnd,
    Loop,
    MarkIn,
    MarkOut,
    Clear,
    ZoomIn,
    ZoomOut,
    ZoomFit,
    Keyframe,
    KeyframePrev,
    KeyframeNext,
    Stopwatch,
    Transform,
    Reset,
    MoveUp,
    MoveDown,
    Settings,
    Import,
    Plus,
    Minus,
    Cut,
    Trash,
    SelectTool,
    RazorTool,
    Snap,
    LinkedSelection,
    Camera,
    RippleTool,
    RollingTool,
    SlipTool,
    SlideTool,
    RateStretchTool,
    TrackSelectForwardTool,
    TrackSelectBackwardTool,
    HandTool,
    ZoomTool
};

enum class Tone { Normal, OnAccent };
QIcon create(Type type, Tone tone = Tone::Normal);
QCursor razorCursor(qreal scale);

} // namespace VectorIcon

#endif // Z_UI_VECTOR_ICONS_H
