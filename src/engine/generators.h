#ifndef GENERATORS_H
#define GENERATORS_H

// Adjustment layers affect the stack below them and have no image of their own.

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
inline constexpr const char* kShape = "shape";

bool isGenerator(const std::string& id);
QString displayName(const std::string& id);
// A clip name for a new generator clip ("Text: Hello", "Color Matte").
QString clipName(const std::string& id, const QJsonObject& settings);
QJsonObject defaultSettings(const std::string& id);
// Whether the picture changes over time (countdown, rolling/crawling text).
bool isAnimated(const std::string& id, const QJsonObject& settings);

// Top-down straight RGBA. Measure contentTime from the in-point.
QImage renderImage(const std::string& id, const QJsonObject& settings, double contentTime, double clipDuration, QSize size);
// The same as a decoder-layout frame, cached (a few recent frames).
std::shared_ptr<const DecodedVideoFrame> renderFrame(const std::string& id, const QJsonObject& settings,
                                                     double contentTime, double clipDuration, QSize size);
DecodedVideoFrame toFrame(const QImage& image, double timestamp);

} // namespace Generators

#endif // GENERATORS_H
