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
    ZoomTool,
    MoveTool,
    RotateTool,
    ScaleTool,
    World,
    Cube,
    Light,
    Axes,
    Sparkles,
    Points,
    Folder,
    Eye,
    EyeOff,
    Lock,
    Unlock
};

// rows keep their ink when selected, faint is for a mark that is mostly off
enum class Tone { Normal, OnAccent, Row, Faint };
QIcon create(Type type, Tone tone = Tone::Normal);
QCursor razorCursor(qreal scale);

} // namespace VectorIcon

#endif // Z_UI_VECTOR_ICONS_H
