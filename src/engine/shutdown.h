#pragma once

#include "core/logging.h"
#include "engine/detector.h"
#include "engine/sandboxplugins.h"
#include "engine/thumbnailcache.h"
#include "engine/videoengine.h"
#include "engine/waveformcache.h"

// join every engine thread while main is still running. left to the static
// destructors the joins happen under the crt exit lock, and on windows a thread
// that is exiting needs the loader lock, so a dll loading on some other thread
// at that moment leaves the process hung after the window is gone
inline void shutdownEngines() {
    AppLogging::markStep("stopping thumbnail workers");
    ThumbnailCache::instance().shutdown();
    AppLogging::markStep("stopping waveform workers");
    WaveformCache::instance().shutdown();
    AppLogging::markStep("stopping video workers");
    VideoEngine::instance().shutdown();
    AppLogging::markStep("unloading the detector");
    Detector::instance().unloadModel();
    AppLogging::markStep("stopping sandboxed plugins");
    SandboxPlugins::shutdown();
}
