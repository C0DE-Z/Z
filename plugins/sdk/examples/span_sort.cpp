// span sort: a real pixel sort. every run of pixels whose brightness sits
// between the thresholds gets sorted by brightness. the glsl pixel sorters can
// only fake this because a shader can't see the rest of its row
#include "z_plugin.h"

Z_PLUGIN(R"(
@name Span Sort
@desc Sorts runs of pixels by brightness, row by row or column by column. Runs on the CPU in a sandbox.
@param lower Lower Threshold 0.0 1.0 0.25
@param upper Upper Threshold 0.0 1.0 0.8
@param maxLength Longest Run 0.0 1.0 1.0
@param vertical Sort Columns 0.0 1.0 0.0 bool
@param reverse Bright First 0.0 1.0 0.0 bool
)")

namespace {

// columns are copied out a tile at a time so the reads stay in cache
constexpr int kTile = 16;

z::Pixel* columns = nullptr;
uint8_t* brightness = nullptr;
z::Pixel* scratch = nullptr;
int capacity = 0;

bool reserve(int length) {
    if (length <= capacity) return true;
    z::release(columns);
    z::release(brightness);
    z::release(scratch);
    columns = static_cast<z::Pixel*>(z::alloc(sizeof(z::Pixel) * size_t(length) * kTile));
    brightness = static_cast<uint8_t*>(z::alloc(size_t(length) * kTile));
    scratch = static_cast<z::Pixel*>(z::alloc(sizeof(z::Pixel) * size_t(length)));
    capacity = columns && brightness && scratch ? length : 0;
    return capacity > 0;
}

struct Settings {
    int low;
    int high;
    int longest;
    bool brightFirst;
};

// both sorts are stable so flat areas don't shimmer. pixels are bytes and
// bytes may alias anything, so everything hot goes through local pointers
// instead of the globals or the compiler reloads them after every store
void insertionSort(z::Pixel* line, uint8_t* luma, int count, bool brightFirst) {
    for (int i = 1; i < count; ++i) {
        const z::Pixel pixel = line[i];
        const uint8_t key = luma[i];
        int j = i - 1;
        while (j >= 0 && (brightFirst ? luma[j] < key : luma[j] > key)) {
            line[j + 1] = line[j];
            luma[j + 1] = luma[j];
            --j;
        }
        line[j + 1] = pixel;
        luma[j + 1] = key;
    }
}

void countingSort(z::Pixel* line, const uint8_t* luma, int count, bool brightFirst, z::Pixel* out) {
    int buckets[256] = {};
    for (int i = 0; i < count; ++i) ++buckets[luma[i]];
    int next[256];
    int at = 0;
    for (int k = 0; k < 256; ++k) {
        const int bucket = brightFirst ? 255 - k : k;
        next[bucket] = at;
        at += buckets[bucket];
    }
    for (int i = 0; i < count; ++i) out[next[luma[i]]++] = line[i];
    for (int i = 0; i < count; ++i) line[i] = out[i];
}

void sortLine(z::Pixel* line, uint8_t* luma, int length, const Settings& settings, z::Pixel* spare) {
    const int low = settings.low;
    const int high = settings.high;
    int i = 0;
    while (i < length) {
        if (luma[i] < low || luma[i] > high) {
            ++i;
            continue;
        }
        int end = i + 1;
        while (end < length && end - i < settings.longest && luma[end] >= low && luma[end] <= high) ++end;
        const int count = end - i;
        // short runs (most of them in noisy footage) would spend their time clearing buckets
        if (count > 64) countingSort(line + i, luma + i, count, settings.brightFirst, spare);
        else if (count > 1) insertionSort(line + i, luma + i, count, settings.brightFirst);
        i = end;
    }
}

} // namespace

void render(z::Frame& frame, const z::Params& params, double) {
    float lower = z::clamp(params[0], 0.0f, 1.0f);
    float upper = z::clamp(params[1], 0.0f, 1.0f);
    if (lower > upper) {
        const float swap = lower;
        lower = upper;
        upper = swap;
    }
    const bool vertical = params.on(3);
    const int width = frame.width;
    const int height = frame.height;
    const int length = vertical ? height : width;
    if (!reserve(length)) return;
    Settings settings;
    settings.low = int(lower * 255.0f + 0.5f);
    settings.high = int(upper * 255.0f + 0.5f);
    settings.longest = z::max(2, int(z::clamp(params[2], 0.0f, 1.0f) * float(length)));
    settings.brightFirst = params.on(4);

    z::Pixel* const pixels = frame.pixels;
    uint8_t* const luma = brightness;
    z::Pixel* const spare = scratch;
    if (!vertical) {
        // rows sort in place
        for (int y = 0; y < height; ++y) {
            z::Pixel* row = pixels + size_t(y) * size_t(width);
            for (int x = 0; x < width; ++x) luma[x] = uint8_t(z::luma(row[x]));
            sortLine(row, luma, width, settings, spare);
        }
        return;
    }
    z::Pixel* const tile = columns;
    for (int x0 = 0; x0 < width; x0 += kTile) {
        const int count = z::min(kTile, width - x0);
        for (int y = 0; y < height; ++y) {
            const z::Pixel* row = pixels + size_t(y) * size_t(width) + x0;
            for (int c = 0; c < count; ++c) {
                tile[c * height + y] = row[c];
                luma[c * height + y] = uint8_t(z::luma(row[c]));
            }
        }
        for (int c = 0; c < count; ++c) sortLine(tile + c * height, luma + c * height, height, settings, spare);
        for (int y = 0; y < height; ++y) {
            z::Pixel* row = pixels + size_t(y) * size_t(width) + x0;
            for (int c = 0; c < count; ++c) row[c] = tile[c * height + y];
        }
    }
}
