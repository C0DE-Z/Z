#pragma once

#include <cstdint>
#include <string>
#include <vector>

// effects written in c++ (or anything else that compiles to webassembly). they
// run inside wasmtime with no files, network or pointers into z, under a memory
// and time limit. the abi is in plugins/README.md and plugins/sdk/z_plugin.h
namespace SandboxPlugins {

constexpr int kAbiVersion = 1;

// false when this build has no webassembly runtime
bool available();

// compiles the module and asks it for its header (the same @name/@desc/@param
// tags shaders use). error says why a plugin can't be used
bool describe(const std::string& path, std::string& header, std::string& error);

struct Frame {
    uint8_t* rgba = nullptr; // tightly packed rows
    int width = 0;
    int height = 0;
    // gl readbacks are bottom-up. plugins always get row 0 at the top
    bool bottomUp = false;
};

// runs one frame in place. each instanceKey gets its own copy of the plugin so
// state in one clip doesn't leak into another. a plugin that crashes, runs out
// of memory or takes longer than budgetMs is switched off until unloadAll and
// error says why (only on the call that switched it off). false leaves the
// frame untouched
bool process(const std::string& path, const std::string& instanceKey, const Frame& frame,
             const std::vector<float>& params, double time, int budgetMs, std::string* error = nullptr);

// why a plugin was switched off, empty while it works
std::string failure(const std::string& path);

// drop compiled modules and running instances, e.g. when the library reloads
void unloadAll();

// stop the watchdog thread while main is still running, see engine/shutdown.h
void shutdown();

} // namespace SandboxPlugins
