#ifndef LABELS_H
#define LABELS_H

// Label colours for tracks, clips and markers (Premiere Pro's sixteen
// labels) and mask colours (After Effects cycles a colour per new mask).
// Colours are stored in the project as "#RRGGBB", so a custom colour
// survives; the names are what menus show. An empty colour means the
// default (the track type's colour, or the default mask colour).

#include <array>
#include <cctype>
#include <string>

namespace Labels {

struct Label {
    const char* name;
    const char* hex;
};

// Premiere Pro's default label colours, in its order.
inline constexpr std::array<Label, 16> kPalette = {{
    {"Violet", "#A690E0"},
    {"Iris", "#729ACC"},
    {"Caribbean", "#29D698"},
    {"Lavender", "#E384E3"},
    {"Cerulean", "#2FBFDE"},
    {"Forest", "#51B858"},
    {"Rose", "#F76FA4"},
    {"Mango", "#EDA63B"},
    {"Purple", "#970097"},
    {"Blue", "#3C3CFF"},
    {"Teal", "#008080"},
    {"Magenta", "#E732E7"},
    {"Tan", "#CEC195"},
    {"Green", "#1D7021"},
    {"Brown", "#8B4513"},
    {"Yellow", "#E2E264"},
}};

// New masks take the next of these, as with After Effects' "Cycle Mask
// Colors": bright, distinct colours that read on most footage.
inline constexpr std::array<const char*, 8> kMaskCycle = {
    "#E2E264", "#2FBFDE", "#E384E3", "#EDA63B", "#29D698", "#F76FA4", "#A690E0", "#51B858"};

// Defaults when nothing is set.
inline constexpr const char* kDefaultVideo = "#FF4F91";
inline constexpr const char* kDefaultAudio = "#2DBEBF";
inline constexpr const char* kDefaultMask = "#E855F4";
inline constexpr const char* kDefaultMarker = "#51B858"; // Premiere's markers are green

// "#RRGGBB" in upper case, or empty when `text` is not a colour.
inline std::string normalized(const std::string& text) {
    std::string hex = text;
    if (!hex.empty() && hex.front() != '#') hex.insert(hex.begin(), '#');
    if (hex.size() != 7) return {};
    for (size_t i = 1; i < hex.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(hex[i]);
        if (!std::isxdigit(c)) return {};
        hex[i] = static_cast<char>(std::toupper(c));
    }
    return hex;
}

// The label's name ("Violet") for a palette colour, or empty for a custom one.
inline std::string nameFor(const std::string& hex) {
    const std::string wanted = normalized(hex);
    if (wanted.empty()) return {};
    for (const Label& label : kPalette) {
        if (wanted == label.hex) return label.name;
    }
    return {};
}

// The colour for the next new mask among `count` existing ones, preferring
// a cycle colour that `used(hex)` reports as not yet taken.
template <typename Used>
inline std::string nextMaskColor(size_t count, Used used) {
    for (size_t step = 0; step < kMaskCycle.size(); ++step) {
        const char* candidate = kMaskCycle[(count + step) % kMaskCycle.size()];
        if (!used(std::string(candidate))) return candidate;
    }
    return kMaskCycle[count % kMaskCycle.size()];
}

} // namespace Labels

#endif // LABELS_H
