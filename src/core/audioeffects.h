#ifndef AUDIOEFFECTS_H
#define AUDIOEFFECTS_H

// Audio effects on tracks and on the master (Premiere's track effects in the
// Audio Track Mixer): the saved description. The DSP lives in
// engine/audiofx.* and runs in the shared mixer, so playback, export and
// loudness measurement hear the same thing. A track's chain runs on the sum
// of its clips, after the track's volume and pan (both applied per clip);
// the master chain runs on the sum of all tracks, before the master fader.
// Effects that delay their output (the limiter's look-ahead, DeNoise's
// analysis window) are compensated by the mixer: their track is rendered
// that much earlier, so it stays in sync with the other tracks and the picture.
//
// Ids and parameter keys are stored in project files: never change them.

#include <QJsonArray>
#include <QJsonObject>

#include <algorithm>
#include <cmath>
#include <map>
#include <string>
#include <vector>

struct AudioEffect {
    std::string type;
    bool enabled = true;
    std::map<std::string, double> params;
    bool operator==(const AudioEffect&) const = default;
};

namespace AudioEffects {

struct Param {
    const char* key;
    const char* label;
    double minimum;
    double maximum;
    double fallback;
    const char* unit;
};

struct Descriptor {
    const char* id;
    const char* name;
    const char* description;
    std::vector<Param> params;
};

inline const std::vector<Descriptor>& all() {
    static const std::vector<Descriptor> effects = {
        {"eq", "Parametric Equalizer",
         "Three bands: a low shelf, a peaking middle band and a high shelf (RBJ biquads).",
         {{"lowFreq", "Low shelf frequency", 20.0, 1000.0, 120.0, "Hz"},
          {"lowGain", "Low shelf gain", -24.0, 24.0, 0.0, "dB"},
          {"midFreq", "Mid frequency", 100.0, 10000.0, 1000.0, "Hz"},
          {"midGain", "Mid gain", -24.0, 24.0, 0.0, "dB"},
          {"midQ", "Mid Q", 0.1, 10.0, 1.0, ""},
          {"highFreq", "High shelf frequency", 1000.0, 20000.0, 8000.0, "Hz"},
          {"highGain", "High shelf gain", -24.0, 24.0, 0.0, "dB"}}},
        {"highpass", "Highpass",
         "Removes rumble below the cutoff (second order, 12 dB per octave).",
         {{"cutoff", "Cutoff", 20.0, 5000.0, 80.0, "Hz"}}},
        {"lowpass", "Lowpass",
         "Removes hiss and highs above the cutoff (second order, 12 dB per octave).",
         {{"cutoff", "Cutoff", 200.0, 20000.0, 8000.0, "Hz"}}},
        {"compressor", "Dynamics (Compressor)",
         "Reduces the level above the threshold by the ratio, with attack and release; make-up gain afterwards. "
         "Stereo linked, peak detection.",
         {{"threshold", "Threshold", -60.0, 0.0, -18.0, "dB"},
          {"ratio", "Ratio", 1.0, 20.0, 4.0, ":1"},
          {"attack", "Attack", 0.1, 200.0, 10.0, "ms"},
          {"release", "Release", 10.0, 2000.0, 150.0, "ms"},
          {"makeup", "Make-up gain", 0.0, 24.0, 0.0, "dB"}}},
        {"limiter", "Hard Limiter",
         "Keeps every sample at or below the ceiling: a 2 ms look-ahead lowers the gain before a peak arrives "
         "(the mixer compensates the look-ahead, so the track stays in sync). Optional input boost.",
         {{"ceiling", "Maximum amplitude", -24.0, 0.0, -1.0, "dBFS"},
          {"boost", "Input boost", 0.0, 24.0, 0.0, "dB"},
          {"release", "Release", 10.0, 1000.0, 80.0, "ms"}}},
        {"delay", "Delay",
         "An echo: the sound repeats after the delay time, each repeat lowered by the feedback.",
         {{"time", "Delay time", 10.0, 2000.0, 350.0, "ms"},
          {"feedback", "Feedback", 0.0, 95.0, 35.0, "%"},
          {"mix", "Mix", 0.0, 100.0, 30.0, "%"}}},
        {"reverb", "Studio Reverb",
         "A room: eight damped comb filters and four allpass diffusers per channel (Freeverb design). Room size "
         "sets the decay time, damping how fast the highs die away, width the stereo spread, mix the wet level.",
         {{"room", "Room size", 0.0, 100.0, 60.0, "%"},
          {"damping", "Damping", 0.0, 100.0, 50.0, "%"},
          {"width", "Width", 0.0, 100.0, 100.0, "%"},
          {"mix", "Mix", 0.0, 100.0, 25.0, "%"}}},
        {"denoise", "DeNoise",
         "Adaptive noise reduction for steady background noise: hiss, hum, fans, room tone. It learns the noise "
         "continuously from the quietest moments (no noise print needed) and lowers it by up to the set amount, "
         "leaving louder sound such as speech alone. Sensitivity: how close to the noise a sound may be and still "
         "count as noise. Adaptation time: how long the quietest moments are remembered (shorter follows changing "
         "noise sooner). Reaches full strength half the adaptation time after the track's sound starts.",
         {{"reduction", "Reduce noise by", 0.0, 40.0, 12.0, "dB"},
          {"sensitivity", "Sensitivity", 0.0, 100.0, 50.0, "%"},
          {"adaptation", "Adaptation time", 0.5, 4.0, 1.5, "s"}}},
    };
    return effects;
}

inline const Descriptor* find(const std::string& id) {
    for (const Descriptor& descriptor : all()) {
        if (id == descriptor.id) return &descriptor;
    }
    return nullptr;
}

// A new effect with its default parameters.
inline AudioEffect make(const std::string& id) {
    AudioEffect effect;
    effect.type = id;
    if (const Descriptor* descriptor = find(id)) {
        for (const Param& param : descriptor->params) effect.params[param.key] = param.fallback;
    }
    return effect;
}

// A parameter's value, clamped to its range (the default when missing).
inline double value(const AudioEffect& effect, const char* key) {
    const Descriptor* descriptor = find(effect.type);
    if (!descriptor) return 0.0;
    for (const Param& param : descriptor->params) {
        if (std::string(param.key) != key) continue;
        const auto it = effect.params.find(key);
        const double v = it != effect.params.end() && std::isfinite(it->second) ? it->second : param.fallback;
        return std::clamp(v, param.minimum, param.maximum);
    }
    return 0.0;
}

inline QJsonArray toJson(const std::vector<AudioEffect>& effects) {
    QJsonArray array;
    for (const AudioEffect& effect : effects) {
        QJsonObject object;
        object["type"] = QString::fromStdString(effect.type);
        if (!effect.enabled) object["enabled"] = false;
        QJsonObject params;
        for (const auto& [key, v] : effect.params) params[QString::fromStdString(key)] = v;
        object["params"] = params;
        array.append(object);
    }
    return array;
}

// Unknown effect types are kept (a newer Z may know them) but not processed.
inline std::vector<AudioEffect> fromJson(const QJsonArray& array) {
    std::vector<AudioEffect> effects;
    for (const auto& item : array) {
        const QJsonObject object = item.toObject();
        AudioEffect effect;
        effect.type = object.value("type").toString().toStdString();
        if (effect.type.empty()) continue;
        effect.enabled = object.value("enabled").toBool(true);
        const QJsonObject params = object.value("params").toObject();
        for (auto it = params.begin(); it != params.end(); ++it) {
            const double v = it.value().toDouble();
            if (std::isfinite(v)) effect.params[it.key().toStdString()] = v;
        }
        effects.push_back(std::move(effect));
    }
    return effects;
}

} // namespace AudioEffects

#endif // AUDIOEFFECTS_H
