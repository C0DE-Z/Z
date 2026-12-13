#pragma once

// Effects implemented in the decoder (on the CPU, baked into decoded frames)
// rather than as GLSL shader plugins. The effects browser lists them in the
// same categories as the shader plugins, and the renderer routes these ids to
// the decoder instead of the GPU effect stack.
//
// Ids are stored in project files: never change an existing id.

#include <string>
#include <vector>

namespace BuiltinEffects {

struct Info {
    const char* id;
    const char* name;
    const char* category;
    const char* description;
};

inline const std::vector<Info>& all() {
    static const std::vector<Info> effects = {
        {"datamosh", "Datamoshing", "Datamosh",
         "Real H.264 packet datamosh. Remove I-frames so shots melt into each other, and repeat or drop "
         "P-frame packets. Set a non-zero packet action to activate."},
        {"datamosh_bloom", "Datamosh Bloom", "Datamosh",
         "Bloom-style datamosh: P-frames are repeated so their motion keeps pushing the picture, which "
         "flows and smears instead of refreshing. Uses the same packet engine as Datamoshing."},
        {"optical_smear", "Optical Smear", "Motion & Audio",
         "Temporal chromatic smearing based on optical velocity vectors"},
        {"cpu_and", "AND (Legacy CPU)", "Bitwise Logic",
         "Legacy CPU logic: ANDs each frame with the previous frame (frame-to-frame, temporal)"},
        {"cpu_nand", "NAND (Legacy CPU)", "Bitwise Logic",
         "Legacy CPU logic: NAND of each frame with the previous frame (frame-to-frame, temporal)"},
        {"cpu_or", "OR (Legacy CPU)", "Bitwise Logic",
         "Legacy CPU logic: ORs each frame with the previous frame (frame-to-frame, temporal)"},
        {"cpu_xnor", "XNOR (Legacy CPU)", "Bitwise Logic",
         "Legacy CPU logic: XNOR of each frame with the previous frame (frame-to-frame, temporal)"},
        {"cpu_xor", "XOR (Legacy CPU)", "Bitwise Logic",
         "Legacy CPU logic: XORs each frame with the previous frame (frame-to-frame, temporal)"},
    };
    return effects;
}

inline const Info* find(const std::string& id) {
    for (const Info& info : all()) {
        if (id == info.id) return &info;
    }
    return nullptr;
}

// True for ids handled by the decoder rather than the GPU effect stack.
inline bool isDecoderEffect(const std::string& id) {
    return find(id) != nullptr;
}

} // namespace BuiltinEffects
