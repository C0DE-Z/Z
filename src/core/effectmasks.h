#ifndef EFFECTMASKS_H
#define EFFECTMASKS_H

// Keep inactive mask references so re-enabling a mask restores its assignments.

#include "core/project.h"

#include <algorithm>
#include <map>
#include <string>
#include <vector>

namespace EffectMasks {

// Tracked subjects are a fallback only when no explicit mask applies.
inline const std::string kTrackedSubjects = "@tracked";

inline bool isEffectMask(const ClipMask& mask) {
    return !mask.maskSourceClip;
}

inline const ClipMask* findMask(const std::vector<ClipMask>& masks, const std::string& id) {
    const auto it = std::find_if(masks.begin(), masks.end(), [&id](const ClipMask& mask) { return mask.id == id; });
    return it != masks.end() ? &*it : nullptr;
}

inline const EffectMaskRef* findRef(const AppliedEffect& effect, const std::string& maskId) {
    const auto it = std::find_if(effect.maskRefs.begin(), effect.maskRefs.end(),
        [&maskId](const EffectMaskRef& ref) { return ref.maskId == maskId; });
    return it != effect.maskRefs.end() ? &*it : nullptr;
}

// The references that currently limit the effect (enabled effect masks that
// exist), in mask-list order: the order the masks combine in.
inline std::vector<EffectMaskRef> activeRefs(const AppliedEffect& effect, const std::vector<ClipMask>& masks) {
    std::vector<EffectMaskRef> refs;
    for (const ClipMask& mask : masks) {
        if (!mask.enabled || !isEffectMask(mask)) continue;
        if (const EffectMaskRef* ref = findRef(effect, mask.id)) refs.push_back(*ref);
    }
    return refs;
}

// Adds, updates or removes the effect's reference to a mask.
inline void setRef(AppliedEffect& effect, const std::string& maskId, bool use, bool outside) {
    auto& refs = effect.maskRefs;
    const auto it = std::find_if(refs.begin(), refs.end(), [&maskId](const EffectMaskRef& ref) { return ref.maskId == maskId; });
    if (!use) {
        if (it != refs.end()) refs.erase(it);
        return;
    }
    if (it != refs.end()) {
        it->outside = outside;
    } else {
        refs.push_back({maskId, outside});
    }
}

enum class Usage { None, Inside, Outside, Mixed };

// How the effects use one mask: not at all, all inside, all outside, or mixed.
inline Usage usage(const std::vector<AppliedEffect>& effects, const std::string& maskId, int* users = nullptr) {
    int inside = 0;
    int outside = 0;
    for (const AppliedEffect& effect : effects) {
        if (const EffectMaskRef* ref = findRef(effect, maskId)) ++(ref->outside ? outside : inside);
    }
    if (users) *users = inside + outside;
    if (inside + outside == 0) return Usage::None;
    if (inside > 0 && outside > 0) return Usage::Mixed;
    return inside > 0 ? Usage::Inside : Usage::Outside;
}

// With no effects yet, the first effect inherits the mask.
inline bool usedByAll(const std::vector<AppliedEffect>& effects, const std::string& maskId) {
    return std::all_of(effects.begin(), effects.end(),
        [&maskId](const AppliedEffect& effect) { return findRef(effect, maskId) != nullptr; });
}

// Inherit masks shared by all effects, or all effect masks for the first effect.
inline std::vector<EffectMaskRef> inheritedRefs(const std::vector<AppliedEffect>& effects, const std::vector<ClipMask>& masks) {
    std::vector<EffectMaskRef> refs;
    for (const ClipMask& mask : masks) {
        if (!isEffectMask(mask) || !usedByAll(effects, mask.id)) continue;
        const Usage use = usage(effects, mask.id);
        const bool outside = use == Usage::Outside || ((use == Usage::None || use == Usage::Mixed) && mask.excludeRegion);
        refs.push_back({mask.id, outside});
    }
    return refs;
}

inline bool inherits(const std::vector<const AppliedEffect*>& effects, const std::string& maskId, bool whenNone,
    bool defaultOutside, bool* outside) {
    if (effects.empty()) {
        if (outside) *outside = defaultOutside;
        return whenNone;
    }
    int inside = 0;
    int outsideCount = 0;
    for (const AppliedEffect* effect : effects) {
        const EffectMaskRef* ref = findRef(*effect, maskId);
        if (!ref) return false;
        ++(ref->outside ? outsideCount : inside);
    }
    if (outside) *outside = inside == 0 ? true : (outsideCount == 0 ? false : defaultOutside);
    return true;
}

// A new effect mask starts out limiting every effect (inside, or outside when
// the mask's default is "effects off").
inline void useInAll(std::vector<AppliedEffect>& effects, const ClipMask& mask) {
    if (!isEffectMask(mask)) return;
    for (AppliedEffect& effect : effects) setRef(effect, mask.id, true, mask.excludeRegion);
}

// Every reference to the mask switches to one polarity.
inline void setPolarity(std::vector<AppliedEffect>& effects, const std::string& maskId, bool outside) {
    for (AppliedEffect& effect : effects) {
        for (EffectMaskRef& ref : effect.maskRefs) {
            if (ref.maskId == maskId) ref.outside = outside;
        }
    }
}

inline void removeMask(std::vector<AppliedEffect>& effects, const std::string& maskId) {
    for (AppliedEffect& effect : effects) setRef(effect, maskId, false, false);
}

// A duplicated mask is used by the same effects, the same way.
inline void copyMask(std::vector<AppliedEffect>& effects, const std::string& fromId, const std::string& toId) {
    for (AppliedEffect& effect : effects) {
        if (const EffectMaskRef* ref = findRef(effect, fromId)) {
            const bool outside = ref->outside;
            setRef(effect, toId, true, outside);
        }
    }
}

// Masks were given new ids (a copied clip or track): references follow.
inline void renameMasks(std::vector<AppliedEffect>& effects, const std::map<std::string, std::string>& newIds) {
    for (AppliedEffect& effect : effects) {
        for (EffectMaskRef& ref : effect.maskRefs) {
            const auto found = newIds.find(ref.maskId);
            if (found != newIds.end()) ref.maskId = found->second;
        }
    }
}

// Legacy files store targets on masks. Empty targets meant all effects.
inline void migrateLegacyTargets(std::vector<AppliedEffect>& effects, const ClipMask& mask,
    const std::vector<std::string>& targets) {
    if (!isEffectMask(mask)) return;
    for (AppliedEffect& effect : effects) {
        const bool targeted = targets.empty() ||
            std::find(targets.begin(), targets.end(), effect.instanceId) != targets.end() ||
            std::find(targets.begin(), targets.end(), effect.pluginId) != targets.end();
        if (targeted) setRef(effect, mask.id, true, mask.excludeRegion);
    }
}

} // namespace EffectMasks

#endif // EFFECTMASKS_H
