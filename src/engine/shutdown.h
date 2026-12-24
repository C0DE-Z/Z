#pragma once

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
    ThumbnailCache::instance().shutdown();
    WaveformCache::instance().shutdown();
    VideoEngine::instance().shutdown();
    Detector::instance().unloadModel();
    SandboxPlugins::shutdown();
}
