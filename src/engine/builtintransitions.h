#pragma once

// Transitions implemented by manipulating compressed video rather than with a
// fragment shader. They are listed with the shader transitions (PluginManager
// adds them to its plugin list with codecTransition = true) and rendered by
// media/datamoshtransition.cpp into a cached clip used by preview and export.
//
// Ids are stored in project files: never change an existing id.

#include <string>
#include <vector>

namespace BuiltinTransitions {

struct Param {
    const char* name;
    const char* label;
    double minVal;
    double maxVal;
    double defaultVal;
    bool isBool;
};

struct Info {
    const char* id;
    const char* name;
    const char* category;
    const char* description;
    double defaultDuration;   // seconds
    std::vector<Param> parameters;
};

inline const std::vector<Info>& all() {
    static const std::vector<Info> transitions = {
        {"datamosh_melt", "Datamosh Melt", "Transitions/Datamosh",
         "Genuine codec datamosh: the incoming clip's keyframe is removed from an H.264 stream, so its "
         "motion vectors and residuals are applied to the last picture of the outgoing clip, which melts into "
         "the new shot. A clean keyframe ends the mosh. Rendered in the background and cached.",
         2.0,
         {{"moshLength", "Mosh Length (share of second half)", 0.1, 1.0, 0.85, false},
          {"holdOutgoing", "Hold Outgoing Frames", 0.0, 12.0, 0.0, false}}},
        {"datamosh_bloom_transition", "Datamosh Bloom", "Transitions/Datamosh",
         "Genuine codec datamosh, bloom style: after the incoming keyframe is removed, one P-frame is fed to the "
         "decoder repeatedly, so the same motion keeps pushing the outgoing picture until it blooms and smears, "
         "then normal frames continue. Rendered in the background and cached.",
         2.0,
         {{"bloomLength", "Bloom Length (share of second half)", 0.05, 1.0, 0.45, false},
          {"moshLength", "Mosh Length (share of second half)", 0.1, 1.0, 0.9, false}}},
    };
    return transitions;
}

inline const Info* find(const std::string& id) {
    for (const Info& info : all()) {
        if (id == info.id) return &info;
    }
    return nullptr;
}

inline bool isCodecTransition(const std::string& id) {
    return find(id) != nullptr;
}

// Shader plugins that were replaced. "datamosh_transition" was a pixel
// displacement shader labelled as datamosh; projects using it open with
// Datamosh Melt (see Project::fromJson).
inline bool isRetiredPluginId(const std::string& id) {
    return id == "datamosh_transition";
}

} // namespace BuiltinTransitions
