#include "cpueffects.h"
#include "core/parallel.h"
#include <algorithm>
#include <array>
#include <cmath>

namespace CpuEffects {

// Performance notes (see reports/PROJECT_Z_PERFORMANCE_OPTIMIZATION_REPORT.md).
//
// Every function here must produce byte-identical output to the original
// single-threaded double-precision loops; the benchmark records output hashes
// so any drift is caught.
//
// * The bitwise effects compute out = trunc(c * (1 - mix) + v * mix) with c the
//   current byte and v = op(c, previous byte). For a given mix that is a pure
//   function of two bytes, so a 256x256 table built with the *same* double
//   expression reproduces it exactly and turns the hot loop into two table
//   reads per byte. Full intensity is the bare bitwise op, and mixes whose
//   table an 8-bit fixed-point blend matches entry for entry use that
//   vectorisable form instead.
// * Optical smear depends on three previous-frame channels, so it keeps its
//   double arithmetic; only the per-pixel alpha (a function of the integer sum
//   of the previous pixel, 0..765) is tabulated, again with the original
//   expression.
// * Rows are independent, so both run on the shared Qt thread pool.

namespace {

inline uint8_t clampByte(int value) {
    return static_cast<uint8_t>(std::clamp(value, 0, 255));
}

// Bytes per parallel work item. Large enough to amortise pool dispatch, small
// enough to split a 720p frame (2.7 MB) across all workers.
constexpr size_t kBlockBytes = 3 * 4096;
// The table loops are memory bound; more than 8 threads stopped helping.
constexpr int kMaxThreads = 8;
// The vectorised full-intensity loop runs at several GB/s on one core; below
// this size waking pool threads costs more than it saves.
constexpr size_t kBitwiseMinParallelBytes = 4u * 1024u * 1024u;

using MixTable = std::array<uint8_t, 256 * 256>;

// How to evaluate trunc(c * (1 - mix) + v * mix) for one mix value.
struct MixPlan {
    double mix = -1.0;
    // Table of the exact double result, indexed [c * 256 + v].
    MixTable table{};
    // When an 8-bit fixed-point blend (c * (256 - w) + v * w) >> 8 reproduces
    // every one of the 65536 table entries, the loop can use it instead: it
    // vectorises (16-bit lanes) where the table needs a scattered load per
    // byte. This holds for mixes such as 0.5 or 0.25; most others fall back
    // to the table. Equality is verified, never assumed.
    bool useFixedPoint = false;
    uint16_t weight = 0;
};

// The most recently used plan is cached per thread; effect parameters rarely
// change between frames, and building a plan costs about 0.1 ms.
const MixPlan& mixPlan(double mix) {
    thread_local MixPlan plan;
    if (plan.mix != mix) {
        const double oneMinusMix = 1.0 - mix;
        for (int c = 0; c < 256; ++c) {
            for (int v = 0; v < 256; ++v) {
                plan.table[static_cast<size_t>(c) * 256 + static_cast<size_t>(v)] =
                    clampByte(static_cast<int>(c * oneMinusMix + v * mix));
            }
        }
        const int weight = static_cast<int>(std::lround(mix * 256.0));
        bool exact = weight >= 0 && weight <= 256;
        for (int c = 0; exact && c < 256; ++c) {
            for (int v = 0; v < 256; ++v) {
                const int fixed = (c * (256 - weight) + v * weight) >> 8;
                if (fixed != plan.table[static_cast<size_t>(c) * 256 + static_cast<size_t>(v)]) {
                    exact = false;
                    break;
                }
            }
        }
        plan.useFixedPoint = exact;
        plan.weight = static_cast<uint16_t>(exact ? weight : 0);
        plan.mix = mix;
    }
    return plan;
}

// Applies current[i] = mix(current[i], op(current[i], previous[i])) for all
// bytes, in parallel blocks.
template <typename Op>
void applyBitwise(std::vector<uint8_t>& current, const std::vector<uint8_t>& previous, double mix, Op op) {
    uint8_t* cur = current.data();
    const uint8_t* prev = previous.data();
    const size_t total = current.size();
    const size_t blocks = (total + kBlockBytes - 1) / kBlockBytes;
    if (mix == 1.0) {
        // c * 0.0 + v * 1.0 == v exactly, so full intensity is the bare
        // operation: a straight byte loop the compiler vectorises.
        Parallel::forRanges(blocks, kBlockBytes, [&](size_t firstBlock, size_t lastBlock) {
            // Local copies: stores through uint8_t* may alias anything, so
            // captured-by-reference pointers (and the op's captured mask)
            // would be reloaded every byte and block vectorisation.
            uint8_t* const out = cur;
            const uint8_t* const before = prev;
            const Op localOp = op;
            const size_t begin = firstBlock * kBlockBytes;
            const size_t end = std::min(total, lastBlock * kBlockBytes);
            for (size_t i = begin; i < end; ++i) {
                out[i] = localOp(out[i], before[i]);
            }
        }, kMaxThreads, kBitwiseMinParallelBytes);
        return;
    }
    const MixPlan& plan = mixPlan(mix);
    if (plan.useFixedPoint) {
        Parallel::forRanges(blocks, kBlockBytes, [&](size_t firstBlock, size_t lastBlock) {
            uint8_t* const out = cur;
            const uint8_t* const before = prev;
            const Op localOp = op;
            const uint16_t keepWeight = static_cast<uint16_t>(256 - plan.weight);
            const uint16_t mixWeight = plan.weight;
            const size_t begin = firstBlock * kBlockBytes;
            const size_t end = std::min(total, lastBlock * kBlockBytes);
            for (size_t i = begin; i < end; ++i) {
                const uint16_t c = out[i];
                const uint16_t v = localOp(out[i], before[i]);
                out[i] = static_cast<uint8_t>(static_cast<uint16_t>(c * keepWeight + v * mixWeight) >> 8);
            }
        }, kMaxThreads, kBitwiseMinParallelBytes);
        return;
    }
    Parallel::forRanges(blocks, kBlockBytes, [&](size_t firstBlock, size_t lastBlock) {
        uint8_t* const out = cur;
        const uint8_t* const before = prev;
        const uint8_t* const lookup = plan.table.data();
        const Op localOp = op;
        const size_t begin = firstBlock * kBlockBytes;
        const size_t end = std::min(total, lastBlock * kBlockBytes);
        for (size_t i = begin; i < end; ++i) {
            const uint8_t c = out[i];
            const uint8_t v = localOp(c, before[i]);
            out[i] = lookup[static_cast<size_t>(c) * 256 + v];
        }
    }, kMaxThreads);
}

bool validInputs(const std::vector<uint8_t>& current, const std::vector<uint8_t>& previous, double amount) {
    return current.size() == previous.size() && !current.empty() && amount > 0.0 && current.size() % 3 == 0;
}

uint8_t maskByte(double value) {
    return static_cast<uint8_t>(std::clamp(value * 255.0, 0.0, 255.0));
}

} // namespace

void blendWithPreviousFrame(std::vector<uint8_t>& current, const std::vector<uint8_t>& previous, double strength, double smearStrength, double bleedStrength, double lumaStrength) {
    if (!validInputs(current, previous, strength)) {
        return;
    }

    const double blend = std::clamp(strength, 0.0, 1.0);
    const double smear = std::clamp(smearStrength, 0.0, 1.0);
    const double bleed = std::clamp(bleedStrength, 0.0, 1.0);
    const double lumaBias = std::clamp(lumaStrength, 0.0, 1.0);

    const size_t totalPixels = current.size() / 3;
    const double bleedMix = bleed * 0.55;
    const double oneMinusBleedMix = 1.0 - bleedMix;
    const double smearFactor = 1.0 - smear * 0.35;
    const double lumaScale = lumaBias * 0.65;

    // alpha depends only on the integer channel sum of the previous pixel.
    // The sum of three small integers is exact in double, so this table is
    // bit-identical to evaluating the expression per pixel.
    std::array<double, 766> alphaForSum{};
    for (int sum = 0; sum <= 765; ++sum) {
        const double prevLuma = static_cast<double>(sum) * (1.0 / (3.0 * 255.0));
        double alpha = blend * smearFactor;
        alpha *= (1.0 + prevLuma * lumaScale);
        if (alpha > 1.0) alpha = 1.0;
        alphaForSum[static_cast<size_t>(sum)] = alpha;
    }

    uint8_t* const frame = current.data();
    const uint8_t* const before = previous.data();
    constexpr size_t kBlockPixels = kBlockBytes / 3;
    const size_t blocks = (totalPixels + kBlockPixels - 1) / kBlockPixels;
    Parallel::forRanges(blocks, kBlockPixels * 8, [&](size_t firstBlock, size_t lastBlock) {
        uint8_t* const cur = frame;
        const uint8_t* const prev = before;
        const double* const alphaTable = alphaForSum.data();
        // Copied out of the closure: byte stores could otherwise alias the
        // captured references and force reloads on every pixel.
        const double keep = oneMinusBleedMix;
        const double bleedIn = bleedMix;
        const size_t begin = firstBlock * kBlockPixels;
        const size_t end = std::min(totalPixels, lastBlock * kBlockPixels);
        for (size_t p = begin; p < end; ++p) {
            const size_t i = p * 3;
            const int prevRi = prev[i + 0];
            const int prevGi = prev[i + 1];
            const int prevBi = prev[i + 2];
            const double prevR = prevRi;
            const double prevG = prevGi;
            const double prevB = prevBi;
            const double alpha = alphaTable[prevRi + prevGi + prevBi];

            const double targetR = prevR * keep + prevG * bleedIn;
            const double targetG = prevG * keep + prevB * bleedIn;
            const double targetB = prevB * keep + prevR * bleedIn;
            const double oneMinusAlpha = 1.0 - alpha;

            cur[i + 0] = clampByte(static_cast<int>(cur[i + 0] * oneMinusAlpha + targetR * alpha));
            cur[i + 1] = clampByte(static_cast<int>(cur[i + 1] * oneMinusAlpha + targetG * alpha));
            cur[i + 2] = clampByte(static_cast<int>(cur[i + 2] * oneMinusAlpha + targetB * alpha));
        }
    }, 16);
}

void cpuXorWithPreviousFrame(std::vector<uint8_t>& current, const std::vector<uint8_t>& previous, double xorValue, double intensity) {
    if (!validInputs(current, previous, intensity)) {
        return;
    }
    const uint8_t mask = maskByte(xorValue);
    applyBitwise(current, previous, std::clamp(intensity, 0.0, 1.0), [mask](uint8_t c, uint8_t p) {
        return static_cast<uint8_t>(c ^ (p & mask));
    });
}

void cpuOrWithPreviousFrame(std::vector<uint8_t>& current, const std::vector<uint8_t>& previous, double orValue, double intensity) {
    if (!validInputs(current, previous, intensity)) {
        return;
    }
    const uint8_t mask = maskByte(orValue);
    applyBitwise(current, previous, std::clamp(intensity, 0.0, 1.0), [mask](uint8_t c, uint8_t p) {
        return static_cast<uint8_t>(c | (p & mask));
    });
}

void cpuAndWithPreviousFrame(std::vector<uint8_t>& current, const std::vector<uint8_t>& previous, double andValue, double intensity) {
    if (!validInputs(current, previous, intensity)) {
        return;
    }
    const uint8_t mask = maskByte(andValue);
    applyBitwise(current, previous, std::clamp(intensity, 0.0, 1.0), [mask](uint8_t c, uint8_t p) {
        return static_cast<uint8_t>(c & (p | ~mask));
    });
}

void cpuXnorWithPreviousFrame(std::vector<uint8_t>& current, const std::vector<uint8_t>& previous, double xnorValue, double intensity) {
    if (!validInputs(current, previous, intensity)) {
        return;
    }
    const uint8_t mask = maskByte(xnorValue);
    applyBitwise(current, previous, std::clamp(intensity, 0.0, 1.0), [mask](uint8_t c, uint8_t p) {
        return static_cast<uint8_t>(~(c ^ (p & mask)));
    });
}

void cpuNandWithPreviousFrame(std::vector<uint8_t>& current, const std::vector<uint8_t>& previous, double nandValue, double intensity) {
    if (!validInputs(current, previous, intensity)) {
        return;
    }
    const uint8_t mask = maskByte(nandValue);
    applyBitwise(current, previous, std::clamp(intensity, 0.0, 1.0), [mask](uint8_t c, uint8_t p) {
        return static_cast<uint8_t>(~(c & (p | ~mask)));
    });
}

} // namespace CpuEffects
