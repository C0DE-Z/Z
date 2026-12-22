// The optimised CPU effects (lookup tables, threading, vectorised loops) must
// stay byte-identical to the original straightforward implementations, which
// are kept here as the reference.
#include "engine/cpueffects.h"
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <iostream>
#include <random>
#include <vector>

namespace {

uint8_t clampByte(int value) {
    return static_cast<uint8_t>(std::clamp(value, 0, 255));
}

void referenceSmear(std::vector<uint8_t>& current, const std::vector<uint8_t>& previous,
                    double strength, double smearStrength, double bleedStrength, double lumaStrength) {
    if (current.size() != previous.size() || current.empty() || strength <= 0.0) return;
    const double blend = std::clamp(strength, 0.0, 1.0);
    const double smear = std::clamp(smearStrength, 0.0, 1.0);
    const double bleed = std::clamp(bleedStrength, 0.0, 1.0);
    const double lumaBias = std::clamp(lumaStrength, 0.0, 1.0);
    const size_t totalPixels = current.size() / 3;
    const double bleedMix = bleed * 0.55;
    const double oneMinusBleedMix = 1.0 - bleedMix;
    const double smearFactor = 1.0 - smear * 0.35;
    const double lumaScale = lumaBias * 0.65;
    for (size_t p = 0; p < totalPixels; ++p) {
        const size_t i = p * 3;
        const double prevR = previous[i + 0];
        const double prevG = previous[i + 1];
        const double prevB = previous[i + 2];
        const double prevLuma = (prevR + prevG + prevB) * (1.0 / (3.0 * 255.0));
        double alpha = blend * smearFactor;
        alpha *= (1.0 + prevLuma * lumaScale);
        if (alpha > 1.0) alpha = 1.0;
        const double targetR = prevR * oneMinusBleedMix + prevG * bleedMix;
        const double targetG = prevG * oneMinusBleedMix + prevB * bleedMix;
        const double targetB = prevB * oneMinusBleedMix + prevR * bleedMix;
        const double oneMinusAlpha = 1.0 - alpha;
        current[i + 0] = clampByte(static_cast<int>(current[i + 0] * oneMinusAlpha + targetR * alpha));
        current[i + 1] = clampByte(static_cast<int>(current[i + 1] * oneMinusAlpha + targetG * alpha));
        current[i + 2] = clampByte(static_cast<int>(current[i + 2] * oneMinusAlpha + targetB * alpha));
    }
}

enum class Op { Xor, Or, And, Xnor, Nand };

void referenceBitwise(Op op, std::vector<uint8_t>& current, const std::vector<uint8_t>& previous,
                      double value, double intensity) {
    if (current.size() != previous.size() || current.empty() || intensity <= 0.0) return;
    const uint8_t mask = static_cast<uint8_t>(std::clamp(value * 255.0, 0.0, 255.0));
    const double mix = std::clamp(intensity, 0.0, 1.0);
    const double oneMinusMix = 1.0 - mix;
    for (size_t i = 0; i < current.size(); ++i) {
        const uint8_t c = current[i];
        const uint8_t p = previous[i];
        uint8_t v = 0;
        switch (op) {
        case Op::Xor: v = c ^ (p & mask); break;
        case Op::Or: v = c | (p & mask); break;
        case Op::And: v = c & (p | ~mask); break;
        case Op::Xnor: v = ~(c ^ (p & mask)); break;
        case Op::Nand: v = ~(c & (p | ~mask)); break;
        }
        current[i] = clampByte(static_cast<int>(c * oneMinusMix + v * mix));
    }
}

void optimisedBitwise(Op op, std::vector<uint8_t>& current, const std::vector<uint8_t>& previous,
                      double value, double intensity) {
    switch (op) {
    case Op::Xor: CpuEffects::cpuXorWithPreviousFrame(current, previous, value, intensity); break;
    case Op::Or: CpuEffects::cpuOrWithPreviousFrame(current, previous, value, intensity); break;
    case Op::And: CpuEffects::cpuAndWithPreviousFrame(current, previous, value, intensity); break;
    case Op::Xnor: CpuEffects::cpuXnorWithPreviousFrame(current, previous, value, intensity); break;
    case Op::Nand: CpuEffects::cpuNandWithPreviousFrame(current, previous, value, intensity); break;
    }
}

} // namespace

int main() {
    {
        std::vector<uint8_t> current(3, 127);
        const std::vector<uint8_t> previous(3, 112);
        CpuEffects::cpuXorWithPreviousFrame(current, previous, 0.0, 0.33);
        assert(current == std::vector<uint8_t>(3, 127));
    }

    std::mt19937 rng(1234);
    std::uniform_int_distribution<int> byte(0, 255);
    // Sizes: tiny (single-threaded path), odd pixel counts, and a 720p frame
    // (threaded path with a partial last block).
    for (const size_t pixels : {size_t{1}, size_t{7}, size_t{4099}, size_t{1280 * 720}}) {
        std::vector<uint8_t> current(pixels * 3), previous(pixels * 3);
        for (auto& v : current) v = static_cast<uint8_t>(byte(rng));
        for (auto& v : previous) v = static_cast<uint8_t>(byte(rng));

        for (const double strength : {0.0, 0.25, 0.7, 1.0}) {
            for (const double luma : {0.0, 0.2, 1.0}) {
                auto expected = current;
                auto actual = current;
                referenceSmear(expected, previous, strength, 0.1, 0.25, luma);
                CpuEffects::blendWithPreviousFrame(actual, previous, strength, 0.1, 0.25, luma);
                assert(expected == actual);
            }
        }
        for (const Op op : {Op::Xor, Op::Or, Op::And, Op::Xnor, Op::Nand}) {
            for (const double value : {0.0, 0.3, 0.5, 1.0}) {
                for (const double intensity : {0.0, 0.33, 0.5, 1.0}) {
                    auto expected = current;
                    auto actual = current;
                    referenceBitwise(op, expected, previous, value, intensity);
                    optimisedBitwise(op, actual, previous, value, intensity);
                    assert(expected == actual);
                }
            }
        }
    }
    std::cout << "[PASS] CPU effects match the reference implementation byte for byte\n";
    return 0;
}
