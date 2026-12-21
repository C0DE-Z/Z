#pragma once

#include <filesystem>
#include <string>

// paths travel through z as utf-8 std::string. windows reads a plain std::string path
// in the ansi code page, which breaks any folder with characters outside it
inline std::filesystem::path utf8Path(const std::string& text) {
    return std::filesystem::path(std::u8string(text.begin(), text.end()));
}

inline std::string utf8String(const std::filesystem::path& path) {
    const std::u8string text = path.u8string();
    return std::string(text.begin(), text.end());
}
