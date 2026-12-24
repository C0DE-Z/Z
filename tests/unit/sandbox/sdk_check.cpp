// built by test_sandboxplugins with the sdk. writes its results as floats into
// the frame so the host can compare them with the real libm
#include "z_plugin.h"

Z_PLUGIN("@name SDK Check\n")

namespace {
struct Counter {
    int value;
    Counter() : value(7) {}
};
Counter counter;
} // namespace

void render(z::Frame& frame, const z::Params&, double) {
    float* out = reinterpret_cast<float*>(frame.pixels);
    int n = 0;
    const float angles[8] = {-10.0f, -3.0f, -1.0f, -0.25f, 0.0f, 0.5f, 2.0f, 7.5f};
    for (const float x : angles) {
        out[n++] = z::sin(x);
        out[n++] = z::cos(x);
        out[n++] = z::exp(x);
    }
    const float positives[6] = {1e-30f, 0.001f, 0.5f, 1.0f, 2.7f, 12345.0f};
    for (const float x : positives) out[n++] = z::log(x);
    out[n++] = z::pow(2.0f, 10.0f);
    out[n++] = z::pow(9.0f, 0.5f);
    out[n++] = z::pow(-2.0f, 3.0f);

    bool ok = true;
    char* a = static_cast<char*>(z::alloc(100));
    char* b = static_cast<char*>(z::alloc(5000));
    ok = ok && a && b && uintptr_t(a) % 16 == 0 && uintptr_t(b) % 16 == 0 && (a + 100 <= b || b + 5000 <= a);
    for (int i = 0; ok && i < 100; ++i) a[i] = 1;
    for (int i = 0; ok && i < 5000; ++i) b[i] = 2;
    z::release(a);
    char* c = static_cast<char*>(z::alloc(64));
    ok = ok && c == a;
    for (int i = 0; ok && i < 64; ++i) c[i] = 3;
    for (int i = 0; ok && i < 5000; ++i) ok = b[i] == 2;
    int* big = new int[1 << 20];
    big[(1 << 20) - 1] = 5;
    ok = ok && big[(1 << 20) - 1] == 5;
    delete[] big;
    z::release(b);
    z::release(c);
    void* again = z::alloc(4u << 20);
    ok = ok && again;
    z::release(again);
    // past the host's memory limit alloc says no instead of trapping
    ok = ok && z::alloc(size_t(1) << 30) == nullptr;
    out[n++] = ok ? 1.0f : 0.0f;
    out[n++] = float(counter.value);
    z::Random random(5);
    const float r = random.next01();
    out[n++] = r >= 0.0f && r < 1.0f ? 1.0f : 0.0f;
}
