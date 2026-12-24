// z_plugin.h - effects for Z written in C++, run sandboxed as WebAssembly
//
// a plugin includes this header, describes itself with Z_PLUGIN and defines
// render(). build it with plugins/sdk/build.sh (or the clang++ line in
// plugins/README.md) and drop the .wasm into the plugins folder.
//
// there is no standard library in here on purpose: the plugin can only touch
// its own memory, so it gets an allocator and some math instead of files,
// threads and sockets
#pragma once

#include <stddef.h>
#include <stdint.h>

#if !defined(__wasm32__)
#error "Z plugins are built for wasm32: clang++ --target=wasm32 ... (see plugins/README.md)"
#endif

namespace z {

struct Pixel {
    uint8_t r, g, b, a;
};

// straight rgba, row 0 at the top. alpha is passed in but Z keeps the clip's
// own alpha after the effect
struct Frame {
    Pixel* pixels;
    int width;
    int height;

    Pixel* row(int y) { return pixels + size_t(y) * size_t(width); }
    Pixel& at(int x, int y) { return pixels[size_t(y) * size_t(width) + size_t(x)]; }
};

constexpr int kMaxParams = 64;

// slider and checkbox values, in the order of the @param lines
struct Params {
    inline float operator[](int index) const;
    bool on(int index) const { return (*this)[index] >= 0.5f; }
};

// like malloc and free. alloc returns null once the plugin hits z's memory limit
inline void* alloc(size_t bytes);
inline void release(void* memory);

constexpr float pi = 3.14159265358979f;

// these compile to single instructions
inline float sqrt(float x) { return __builtin_sqrtf(x); }
inline float floor(float x) { return __builtin_floorf(x); }
inline float ceil(float x) { return __builtin_ceilf(x); }
inline float trunc(float x) { return __builtin_truncf(x); }
inline float abs(float x) { return __builtin_fabsf(x); }
inline float min(float a, float b) { return a < b ? a : b; }
inline float max(float a, float b) { return a > b ? a : b; }
inline int min(int a, int b) { return a < b ? a : b; }
inline int max(int a, int b) { return a > b ? a : b; }
inline float clamp(float x, float lo, float hi) { return x < lo ? lo : (x > hi ? hi : x); }
inline int clamp(int x, int lo, int hi) { return x < lo ? lo : (x > hi ? hi : x); }
inline float mix(float a, float b, float t) { return a + (b - a) * t; }
inline float fract(float x) { return x - floor(x); }
inline float smoothstep(float edge0, float edge1, float x) {
    const float t = clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
inline uint8_t toByte(float value) { return uint8_t(clamp(value, 0.0f, 255.0f) + 0.5f); }

// rec. 709 brightness, 0 to 255
inline int luma(const Pixel& p) { return (54 * p.r + 183 * p.g + 19 * p.b) >> 8; }

// good to about 1e-6 for the angles effects use
inline float sin(float x);
inline float cos(float x);
inline float exp(float x);
inline float log(float x);
inline float pow(float x, float y);

// cheap repeatable noise
inline uint32_t hash(uint32_t x) {
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

struct Random {
    uint32_t state;
    explicit Random(uint32_t seed = 1) : state(seed ? seed : 1) {}
    uint32_t next() {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return state;
    }
    // 0 up to but not including 1
    float next01() { return float(next() >> 8) * (1.0f / 16777216.0f); }
};

} // namespace z

// the plugin's effect. called once per frame with the picture so far
void render(z::Frame& frame, const z::Params& params, double time);

// everything below is plumbing

namespace z::detail {

extern "C" unsigned char __heap_base;

struct Block {
    uint32_t size; // payload bytes, a multiple of 16
    uint32_t used;
    uint32_t pad[2];
};
static_assert(sizeof(Block) == 16, "blocks keep payloads 16 byte aligned");

inline uintptr_t heapStart() { return (uintptr_t(&__heap_base) + 15) & ~uintptr_t(15); }

inline uintptr_t& heapEnd() {
    static uintptr_t end = 0;
    return end;
}

inline bool reserve(uintptr_t end) {
    const uintptr_t have = uintptr_t(__builtin_wasm_memory_size(0)) * 65536u;
    if (end <= have) return true;
    return __builtin_wasm_memory_grow(0, (end - have + 65535) / 65536) != size_t(-1);
}

inline float* paramValues() {
    static float values[kMaxParams];
    return values;
}

struct FrameState {
    Pixel* pixels;
    size_t capacity;
    int width;
    int height;
};

inline FrameState& frameState() {
    static FrameState state{nullptr, 0, 0, 0};
    return state;
}

inline void* frame(int width, int height) {
    if (width <= 0 || height <= 0) return nullptr;
    const size_t count = size_t(width) * size_t(height);
    if (count > 0x7fff0000u / sizeof(Pixel)) return nullptr;
    FrameState& state = frameState();
    if (count > state.capacity) {
        release(state.pixels);
        state.pixels = static_cast<Pixel*>(alloc(count * sizeof(Pixel)));
        state.capacity = state.pixels ? count : 0;
    }
    state.width = width;
    state.height = height;
    return state.pixels;
}

inline void setParam(int index, float value) {
    if (index >= 0 && index < kMaxParams) paramValues()[index] = value;
}

inline int run(int width, int height, double time) {
    FrameState& state = frameState();
    if (!state.pixels || width != state.width || height != state.height) return 1;
    Frame picture{state.pixels, width, height};
    render(picture, Params{}, time);
    return 0;
}

} // namespace z::detail

inline float z::Params::operator[](int index) const {
    return index >= 0 && index < kMaxParams ? detail::paramValues()[index] : 0.0f;
}

// first fit over the blocks, merging free neighbours on the way. plugins
// allocate a handful of buffers, so walking the list is fine
inline void* z::alloc(size_t bytes) {
    using detail::Block;
    if (bytes > 0x7fff0000u) return nullptr;
    const uint32_t need = uint32_t((bytes + 15) & ~size_t(15)) + (bytes == 0 ? 16 : 0);
    uintptr_t& end = detail::heapEnd();
    if (end == 0) end = detail::heapStart();
    for (uintptr_t at = detail::heapStart(); at < end;) {
        Block* block = reinterpret_cast<Block*>(at);
        if (!block->used) {
            uintptr_t next = at + sizeof(Block) + block->size;
            while (next < end && !reinterpret_cast<Block*>(next)->used) {
                block->size += uint32_t(sizeof(Block)) + reinterpret_cast<Block*>(next)->size;
                next = at + sizeof(Block) + block->size;
            }
            if (next >= end) {
                // free space at the top: give it back and append below
                end = at;
                break;
            }
            if (block->size >= need) {
                if (block->size >= need + sizeof(Block) + 16) {
                    Block* rest = reinterpret_cast<Block*>(at + sizeof(Block) + need);
                    rest->size = block->size - need - uint32_t(sizeof(Block));
                    rest->used = 0;
                    block->size = need;
                }
                block->used = 1;
                return block + 1;
            }
        }
        at += sizeof(Block) + block->size;
    }
    const uintptr_t at = end;
    if (uint64_t(at) + sizeof(Block) + need > 0xffff0000u || !detail::reserve(at + sizeof(Block) + need)) {
        return nullptr;
    }
    Block* block = reinterpret_cast<Block*>(at);
    block->size = need;
    block->used = 1;
    end = at + sizeof(Block) + need;
    return block + 1;
}

inline void z::release(void* memory) {
    if (memory) (static_cast<detail::Block*>(memory) - 1)->used = 0;
}

inline float z::sin(float x) {
    x -= 2.0f * pi * floor(x / (2.0f * pi) + 0.5f);
    if (x > 0.5f * pi) x = pi - x;
    else if (x < -0.5f * pi) x = -pi - x;
    const float x2 = x * x;
    return x * (1.0f - x2 / 6.0f * (1.0f - x2 / 20.0f * (1.0f - x2 / 42.0f * (1.0f - x2 / 72.0f * (1.0f - x2 / 110.0f)))));
}

inline float z::cos(float x) { return sin(x + 0.5f * pi); }

inline float z::exp(float x) {
    if (x != x) return x;
    if (x > 88.7f) return __builtin_inff();
    if (x < -87.3f) return 0.0f;
    const float k = floor(x * 1.44269504f + 0.5f);
    const float r = x - k * 0.693145752f - k * 1.42860677e-6f;
    const float p = 1.0f + r * (1.0f + r * (0.5f + r * (1.0f / 6.0f + r * (1.0f / 24.0f +
                    r * (1.0f / 120.0f + r * (1.0f / 720.0f + r * (1.0f / 5040.0f)))))));
    return p * __builtin_bit_cast(float, uint32_t(int32_t(k) + 127) << 23);
}

inline float z::log(float x) {
    if (x != x || x < 0.0f) return __builtin_nanf("");
    if (x == 0.0f) return -__builtin_inff();
    if (x == __builtin_inff()) return x;
    int extra = 0;
    if (x < 1.17549435e-38f) {
        x *= 8388608.0f;
        extra = -23;
    }
    uint32_t bits = __builtin_bit_cast(uint32_t, x);
    int e = int((bits >> 23) & 0xff) - 127 + extra;
    float m = __builtin_bit_cast(float, (bits & 0x007fffffu) | 0x3f800000u);
    if (m > 1.41421356f) {
        m *= 0.5f;
        ++e;
    }
    const float s = (m - 1.0f) / (m + 1.0f);
    const float s2 = s * s;
    const float lm = 2.0f * s * (1.0f + s2 * (1.0f / 3.0f + s2 * (1.0f / 5.0f + s2 * (1.0f / 7.0f + s2 * (1.0f / 9.0f)))));
    return lm + float(e) * 0.693147182f;
}

inline float z::pow(float x, float y) {
    if (y == 0.0f) return 1.0f;
    if (x == 0.0f) return y > 0.0f ? 0.0f : __builtin_inff();
    if (x > 0.0f) return exp(y * log(x));
    if (floor(y) != y) return __builtin_nanf("");
    const float magnitude = exp(y * log(-x));
    return floor(y * 0.5f) * 2.0f == y ? magnitude : -magnitude;
}

// new, delete and the few runtime hooks clang may call, weak so a plugin made
// of several files still links
__attribute__((weak)) void* operator new(size_t bytes) {
    void* memory = z::alloc(bytes);
    if (!memory) __builtin_trap();
    return memory;
}
__attribute__((weak)) void* operator new[](size_t bytes) { return operator new(bytes); }
__attribute__((weak)) void operator delete(void* memory) noexcept { z::release(memory); }
__attribute__((weak)) void operator delete[](void* memory) noexcept { z::release(memory); }
__attribute__((weak)) void operator delete(void* memory, size_t) noexcept { z::release(memory); }
__attribute__((weak)) void operator delete[](void* memory, size_t) noexcept { z::release(memory); }
inline void* operator new(size_t, void* place) noexcept { return place; }

extern "C" {
__attribute__((weak)) int __cxa_atexit(void (*)(void*), void*, void*) { return 0; }
__attribute__((weak)) void __cxa_pure_virtual() { __builtin_trap(); }
__attribute__((weak, no_builtin("memcpy"))) void* memcpy(void* to, const void* from, size_t count) {
    auto* out = static_cast<unsigned char*>(to);
    const auto* in = static_cast<const unsigned char*>(from);
    while (count--) *out++ = *in++;
    return to;
}
__attribute__((weak, no_builtin("memmove"))) void* memmove(void* to, const void* from, size_t count) {
    auto* out = static_cast<unsigned char*>(to);
    const auto* in = static_cast<const unsigned char*>(from);
    if (out < in) {
        while (count--) *out++ = *in++;
    } else {
        while (count--) out[count] = in[count];
    }
    return to;
}
__attribute__((weak, no_builtin("memset"))) void* memset(void* to, int value, size_t count) {
    auto* out = static_cast<unsigned char*>(to);
    while (count--) *out++ = static_cast<unsigned char>(value);
    return to;
}
void __wasm_call_ctors();
}

#define Z_PLUGIN_EXPORT(name) extern "C" __attribute__((export_name(#name)))

// the exports Z looks for, see plugins/README.md for the raw abi
#define Z_PLUGIN(header)                                                                         \
    Z_PLUGIN_EXPORT(_initialize) void z_plugin_initialize() { __wasm_call_ctors(); }              \
    Z_PLUGIN_EXPORT(z_abi_version) int z_abi_version() { return 1; }                               \
    Z_PLUGIN_EXPORT(z_describe) const char* z_describe() { return header; }                        \
    Z_PLUGIN_EXPORT(z_frame) void* z_frame(int width, int height) {                                \
        return ::z::detail::frame(width, height);                                                  \
    }                                                                                              \
    Z_PLUGIN_EXPORT(z_set_param) void z_set_param(int index, float value) {                        \
        ::z::detail::setParam(index, value);                                                       \
    }                                                                                              \
    Z_PLUGIN_EXPORT(z_process) int z_process(int width, int height, double time) {                 \
        return ::z::detail::run(width, height, time);                                              \
    }
