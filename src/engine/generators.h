#ifndef GENERATORS_H
#define GENERATORS_H

// Synthetic clips (Premiere's File > New: Text, Color Matte, Black Video,
// Bars and Tone, Universal Counting Leader, Adjustment Layer). A generator
// clip has no media file: its picture is drawn here, at the sequence frame
// size, into a frame with the same layout as a decoded one (RGB rows bottom
// up, separate alpha), so effects, masks, Motion, Opacity and transitions
// treat it like footage. Adjustment layers draw nothing: the compositor
// applies their effects to the tracks below.

#include <QImage>
#include <QJsonObject>
#include <QSize>
#include <QString>

#include <memory>
#include <string>

#include "engine/videoframe.h"

namespace Generators {

inline constexpr const char* kText = "text";
inline constexpr const char* kColor = "color";
inline constexpr const char* kBars = "bars";
inline constexpr const char* kCountdown = "countdown";
inline constexpr const char* kAdjustment = "adjustment";
// Essential Graphics shape: rectangle, rounded rectangle or ellipse with fill
// and stroke, sized and placed in frame fractions (Motion still applies).
inline constexpr const char* kShape = "shape";

bool isGenerator(const std::string& id);
QString displayName(const std::string& id);
// A clip name for a new generator clip ("Text: Hello", "Color Matte").
QString clipName(const std::string& id, const QJsonObject& settings);
QJsonObject defaultSettings(const std::string& id);
// Whether the picture changes over time (countdown, rolling/crawling text).
bool isAnimated(const std::string& id, const QJsonObject& settings);

// Top-down picture (QImage::Format_RGBA8888, straight alpha). contentTime is
// seconds from the clip's in-point; clipDuration its length (for rolls).
QImage renderImage(const std::string& id, const QJsonObject& settings, double contentTime, double clipDuration, QSize size);
// The same as a decoder-layout frame, cached (a few recent frames).
std::shared_ptr<const DecodedVideoFrame> renderFrame(const std::string& id, const QJsonObject& settings,
                                                     double contentTime, double clipDuration, QSize size);
DecodedVideoFrame toFrame(const QImage& image, double timestamp);

} // namespace Generators

#endif // GENERATORS_H
