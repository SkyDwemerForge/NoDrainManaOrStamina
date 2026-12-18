#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "rd_shared/ZeroSet.h"

namespace RE {
    class EffectSetting;
}

namespace TextDes {

    // Scales read once per apply, so one pass never mixes two settings.
    struct ScaleSnapshot {
        float frostStamina{1.0f};
        float frostSlow{1.0f};
        float shockMagicka{1.0f};
        float fireBurning{1.0f};

        static ScaleSnapshot Current();
        [[nodiscard]] float Of(rd::ScaledEffect e) const noexcept;
    };

    // A frost, shock or fire magic effect whose description may need rewriting
    // (data-model.md AffectedEffect). Built once at kDataLoaded, before any description changes.
    struct AffectedEffect {
        std::string key;                   // EffectKey, "plugin|localid"
        RE::EffectSetting* mgef{nullptr};  // main thread only
        rd::Element element{rd::Element::Frost};
        rd::ZeroSet removable{0};
        std::string originalText;    // UTF-8
        std::uint64_t textHash{0};   // FNV-1a 64 of originalText
        bool legacyEncoding{false};  // game text was not UTF-8
    };

    // Records the original description of every effect the text code touches. Must run once
    // before the first ApplyDVME_TextTemplates(); later calls do nothing.
    void CaptureOriginals();

    const std::vector<AffectedEffect>& Affected();

    // The text the rule-based path sets for this effect with these scales, in UTF-8; the
    // original text when the rules leave it unchanged. Pure: changes nothing.
    std::string RuleText(const AffectedEffect& e, const ScaleSnapshot& s);

    // Applies descriptions for the current scales: the AI rewrite when one is accepted for the
    // current combination, otherwise the rule-based text. Main thread only.
    void ApplyDVME_TextTemplates();

    // True once ApplyDVME_TextTemplates() has scaled any fire taper weight.
    [[nodiscard]] bool TaperModified();

    // The taper weight the effect had before ApplyDVME_TextTemplates() scaled it (its current
    // weight when it was never scaled). Main thread only.
    [[nodiscard]] float OriginalTaperWeight(const RE::EffectSetting* m);
}
