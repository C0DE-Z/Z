#include "yolomodel.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <map>

namespace {

// Minimal protobuf wire-format reader over an istream.
class WireReader {
public:
    explicit WireReader(std::istream& in, int64_t limit) : stream(in), end(limit) {}

    int64_t position() { return static_cast<int64_t>(stream.tellg()); }
    bool atEnd() { return !stream || position() >= end; }

    bool varint(uint64_t& value) {
        value = 0;
        for (int shift = 0; shift < 64; shift += 7) {
            const int c = stream.get();
            if (c == EOF) return false;
            value |= static_cast<uint64_t>(c & 0x7F) << shift;
            if (!(c & 0x80)) return true;
        }
        return false;
    }

    bool skip(int wireType) {
        uint64_t value = 0;
        switch (wireType) {
        case 0: return varint(value);
        case 1: stream.seekg(8, std::ios::cur); return static_cast<bool>(stream);
        case 5: stream.seekg(4, std::ios::cur); return static_cast<bool>(stream);
        case 2:
            if (!varint(value) || static_cast<int64_t>(value) > end - position()) return false;
            stream.seekg(static_cast<std::streamoff>(value), std::ios::cur);
            return static_cast<bool>(stream);
        default: return false;
        }
    }

    bool bytes(std::string& out, uint64_t maxSize) {
        uint64_t size = 0;
        if (!varint(size) || size > maxSize || static_cast<int64_t>(size) > end - position()) return false;
        out.resize(static_cast<size_t>(size));
        if (size > 0) stream.read(out.data(), static_cast<std::streamsize>(size));
        return static_cast<bool>(stream);
    }

private:
    std::istream& stream;
    int64_t end;
};

// StringStringEntryProto { string key = 1; string value = 2; } from a buffer.
bool parseEntry(const std::string& buffer, std::string& key, std::string& value) {
    size_t pos = 0;
    auto readVarint = [&](uint64_t& v) {
        v = 0;
        for (int shift = 0; shift < 64 && pos < buffer.size(); shift += 7) {
            const unsigned char c = static_cast<unsigned char>(buffer[pos++]);
            v |= static_cast<uint64_t>(c & 0x7F) << shift;
            if (!(c & 0x80)) return true;
        }
        return false;
    };
    while (pos < buffer.size()) {
        uint64_t tag = 0;
        if (!readVarint(tag)) return false;
        const int field = static_cast<int>(tag >> 3);
        const int type = static_cast<int>(tag & 7);
        if (type != 2) return false;
        uint64_t length = 0;
        if (!readVarint(length) || length > buffer.size() - pos) return false;
        const std::string text = buffer.substr(pos, static_cast<size_t>(length));
        pos += static_cast<size_t>(length);
        if (field == 1) key = text;
        else if (field == 2) value = text;
    }
    return true;
}

std::string trim(const std::string& text) {
    size_t a = 0;
    size_t b = text.size();
    while (a < b && std::isspace(static_cast<unsigned char>(text[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(text[b - 1]))) --b;
    return text.substr(a, b - a);
}

// Reads a quoted Python string literal starting at text[pos] (' or ").
bool readQuoted(const std::string& text, size_t& pos, std::string& out) {
    if (pos >= text.size() || (text[pos] != '\'' && text[pos] != '"')) return false;
    const char quote = text[pos++];
    out.clear();
    while (pos < text.size()) {
        const char c = text[pos++];
        if (c == '\\' && pos < text.size()) {
            const char next = text[pos++];
            out += next == 'n' ? '\n' : next;
        } else if (c == quote) {
            return true;
        } else {
            out += c;
        }
    }
    return false;
}

void skipSpace(const std::string& text, size_t& pos) {
    while (pos < text.size() && std::isspace(static_cast<unsigned char>(text[pos]))) ++pos;
}

} // namespace

namespace YoloModel {

std::vector<std::string> numberedClassNames(int count) {
    std::vector<std::string> names;
    for (int i = 0; i < count; ++i) names.push_back("class " + std::to_string(i));
    return names;
}

std::vector<std::string> parseNames(const std::string& raw) {
    const std::string text = trim(raw);
    if (text.size() < 2) return {};
    size_t pos = 1;
    if (text.front() == '[') {
        std::vector<std::string> names;
        for (;;) {
            skipSpace(text, pos);
            if (pos < text.size() && text[pos] == ']') return names;
            std::string name;
            if (!readQuoted(text, pos, name)) return {};
            names.push_back(name);
            skipSpace(text, pos);
            if (pos < text.size() && text[pos] == ',') ++pos;
        }
    }
    if (text.front() != '{') return {};
    std::map<int, std::string> byId;
    for (;;) {
        skipSpace(text, pos);
        if (pos >= text.size()) return {};
        if (text[pos] == '}') break;
        size_t digits = pos;
        while (digits < text.size() && std::isdigit(static_cast<unsigned char>(text[digits]))) ++digits;
        if (digits == pos || digits - pos > 6) return {};
        const int id = std::stoi(text.substr(pos, digits - pos));
        pos = digits;
        skipSpace(text, pos);
        if (pos >= text.size() || text[pos] != ':') return {};
        ++pos;
        skipSpace(text, pos);
        std::string name;
        if (!readQuoted(text, pos, name)) return {};
        byId[id] = name;
        skipSpace(text, pos);
        if (pos < text.size() && text[pos] == ',') ++pos;
    }
    if (byId.empty() || byId.rbegin()->first > 100000) return {};
    std::vector<std::string> names(static_cast<size_t>(byId.rbegin()->first + 1));
    for (size_t i = 0; i < names.size(); ++i) {
        const auto found = byId.find(static_cast<int>(i));
        names[i] = found != byId.end() ? found->second : "class " + std::to_string(i);
    }
    return names;
}

YoloModelInfo inspect(const std::string& path) {
    YoloModelInfo info;
    info.path = path;
    std::error_code ec;
    const std::filesystem::path file(path);
    if (!std::filesystem::is_regular_file(file, ec)) {
        info.error = std::filesystem::exists(file, ec) ? "not a regular file" : "file not found";
        return info;
    }
    info.fileSize = static_cast<int64_t>(std::filesystem::file_size(file, ec));
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        info.error = "cannot open file";
        return info;
    }
    info.readable = true;

    WireReader reader(in, info.fileSize);
    std::map<std::string, std::string> metadata;
    bool sawGraph = false;
    bool sawIrVersion = false;
    while (!reader.atEnd()) {
        uint64_t tag = 0;
        if (!reader.varint(tag)) break;
        const int field = static_cast<int>(tag >> 3);
        const int type = static_cast<int>(tag & 7);
        if (field == 1 && type == 0) {               // ir_version
            uint64_t value = 0;
            if (!reader.varint(value)) break;
            sawIrVersion = true;
        } else if (field == 2 && type == 2) {        // producer_name
            if (!reader.bytes(info.producer, 4096)) break;
        } else if (field == 14 && type == 2) {       // metadata_props
            std::string entry;
            if (!reader.bytes(entry, 16 * 1024 * 1024)) break;
            std::string key, value;
            if (parseEntry(entry, key, value)) metadata[key] = value;
        } else {
            if (field == 7 && type == 2) sawGraph = true;
            if (!reader.skip(type)) break;
        }
    }
    info.validOnnx = sawIrVersion && sawGraph;
    if (!info.validOnnx) info.error = "not a readable ONNX model";

    if (const auto it = metadata.find("names"); it != metadata.end()) {
        info.classNames = parseNames(it->second);
        if (!info.classNames.empty()) info.classSource = "ONNX metadata (names)";
    }
    if (const auto it = metadata.find("task"); it != metadata.end()) info.task = it->second;
    if (const auto it = metadata.find("end2end"); it != metadata.end()) {
        const auto value = trim(it->second);
        info.endToEnd = value == "True" || value == "true" || value == "1";
    }
    if (const auto it = metadata.find("description"); it != metadata.end()) info.description = it->second;
    if (const auto it = metadata.find("imgsz"); it != metadata.end()) {
        const std::string& v = it->second;
        const size_t digit = v.find_first_of("0123456789");
        if (digit != std::string::npos) info.imageSize = std::atoi(v.c_str() + digit);
    }

    // Darknet-style sidecar: <model>.names, one class per line.
    if (info.classNames.empty()) {
        std::filesystem::path sidecar = file;
        sidecar.replace_extension(".names");
        std::ifstream names(sidecar);
        if (names) {
            std::string line;
            std::vector<std::string> list;
            while (std::getline(names, line)) {
                line = trim(line);
                if (!line.empty()) list.push_back(line);
            }
            if (!list.empty()) {
                info.classNames = std::move(list);
                info.classSource = sidecar.filename().string();
            }
        }
    }
    return info;
}

} // namespace YoloModel
