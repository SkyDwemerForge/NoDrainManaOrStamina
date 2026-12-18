#pragma once
#include "PCH.h"

namespace Common {
    // Effects the data rules cannot classify on their own (Principle III exceptions). Shared by the
    // hooks, the description rules and the spell costs.
    // Skyrim.esm
    constexpr RE::FormID kWallFrost = 0x0008F3F7;
    constexpr RE::FormID kWallShock = 0x000BB96F;
    constexpr RE::FormID kCloakFrostMgef = 0x0003AEA0;
    constexpr RE::FormID kCloakShockMgef = 0x0003AEA1;
    constexpr RE::FormID kFireStormMgef = 0x0007A82A;
    constexpr RE::FormID kBlizzardMgef = 0x000B79FE;
    // Dragonborn.esm (load index 04)
    constexpr RE::FormID kFreezeMgef = 0x0402732E;
    // Creation Club (light plugin, FE slot)
    constexpr RE::FormID kUnboundedStormsMgef = 0xFE009807;
    constexpr RE::FormID kUnboundedFreezingMgef = 0xFE009809;

    inline bool IsElementFrost(const RE::EffectSetting* m) noexcept {
        if (!m) return false;
        if (m->data.resistVariable == RE::ActorValue::kResistFrost) return true;
        return const_cast<RE::EffectSetting*>(m)->HasKeyword("MagicDamageFrost");
    }

    inline bool IsElementShock(const RE::EffectSetting* m) noexcept {
        if (!m) return false;
        if (m->data.resistVariable == RE::ActorValue::kResistShock) return true;
        return const_cast<RE::EffectSetting*>(m)->HasKeyword("MagicDamageShock");
    }

    inline bool IsElementFire(const RE::EffectSetting* m) noexcept {
        if (!m) return false;
        if (m->data.resistVariable == RE::ActorValue::kResistFire) return true;
        return const_cast<RE::EffectSetting*>(m)->HasKeyword("MagicDamageFire");
    }

    inline bool IsDV_Health_Stamina(const RE::EffectSetting* m) noexcept {
        if (!m) return false;
        const bool elem = IsElementFrost(m);
        const bool vanilla = m->GetArchetype() == RE::EffectArchetypes::ArchetypeID::kDualValueModifier &&
                             m->data.primaryAV == RE::ActorValue::kHealth &&
                             m->data.secondaryAV == RE::ActorValue::kStamina;
        const bool cloak = m->GetArchetype() == RE::EffectArchetypes::ArchetypeID::kCloak;
        return elem && (vanilla || cloak);
    }
    inline bool IsDV_Health_Magicka(const RE::EffectSetting* m) noexcept {
        if (!m) return false;
        const bool elem = IsElementShock(m);
        const bool vanilla = m->GetArchetype() == RE::EffectArchetypes::ArchetypeID::kDualValueModifier &&
                             m->data.primaryAV == RE::ActorValue::kHealth &&
                             m->data.secondaryAV == RE::ActorValue::kMagicka;
        const bool cloak = m->GetArchetype() == RE::EffectArchetypes::ArchetypeID::kCloak;
        return elem && (vanilla || cloak);
    }

    inline bool HasMagicSlowKW(const RE::EffectSetting* m) noexcept {
        if (!m) return false;

        if (static RE::BGSKeyword const* kMagicSlowPtr =
                []() { return RE::TESForm::LookupByID<RE::BGSKeyword>(0x000B729E); }();
            kMagicSlowPtr && m->HasKeyword(kMagicSlowPtr))
            return true;
        return const_cast<RE::EffectSetting*>(m)->HasKeyword("MagicSlow");
    }

    inline bool IsFrostSlow(const RE::EffectSetting* m) noexcept {
        using Arch = RE::EffectArchetypes::ArchetypeID;
        if (!m) return false;

        const bool isPeak = (m->GetArchetype() == Arch::kPeakValueModifier);

        if (const bool isSpeed = (m->data.primaryAV == RE::ActorValue::kSpeedMult); !isPeak || !isSpeed) return false;

        const bool isDest = (m->data.associatedSkill == RE::ActorValue::kDestruction);
        const bool hasKW = HasMagicSlowKW(m);

        return isDest || hasKW;
    }

    // A slow the "Frost: Slow" scale controls, as a spell carries it: the vanilla slow effect, or a
    // Destruction effect marked with the MagicSlow keyword that applies the slow another way (for
    // example a script that adds a slowing ability, as Mysticism's Frostbite does; the ability's own
    // effect is the one IsFrostSlow and the slow hook see). Used for spell costs only.
    inline bool IsFrostSlowCarrier(const RE::EffectSetting* m) noexcept {
        if (!m) return false;
        return IsFrostSlow(m) || (m->data.associatedSkill == RE::ActorValue::kDestruction && HasMagicSlowKW(m));
    }

    // Effects whose secondary damage the "Shock: Magicka drain" scale controls.
    inline bool IsShockMagickaCarrier(const RE::EffectSetting* m) noexcept {
        if (!m) return false;
        const auto id = m->GetFormID();
        return IsDV_Health_Magicka(m) || id == kUnboundedStormsMgef || id == kCloakShockMgef;
    }

    // Effects whose secondary damage the "Frost: Stamina drain" scale controls.
    inline bool IsFrostStaminaCarrier(const RE::EffectSetting* m) noexcept {
        if (!m) return false;
        const auto id = m->GetFormID();
        return IsDV_Health_Stamina(m) || id == kUnboundedFreezingMgef || id == kCloakFrostMgef || id == kBlizzardMgef;
    }

    // Magicka or Stamina damage per point of Health damage: the effect's own weight, or the
    // defaults of the effects that leave it unset.
    inline float EffectiveSecondaryWeight(const RE::EffectSetting* m) noexcept {
        if (!m) return 0.0f;
        const float w = m->data.secondAVWeight;
        if (w > 0.0f) return w;
        const auto id = m->GetFormID();
        if (id == kUnboundedStormsMgef) return 0.5f;
        if (id == kUnboundedFreezingMgef || id == kCloakFrostMgef || id == kCloakShockMgef || id == kBlizzardMgef) {
            return 1.0f;
        }
        return w;
    }

    // Fire damage that keeps burning after the hit (the "Fire: Burning DoT" scale). The taper
    // weight is passed in because the description rules scale it: callers give the original.
    inline bool IsFireWithBurning(const RE::EffectSetting* m, float originalTaperWeight) noexcept {
        return m && IsElementFire(m) && originalTaperWeight > 0.0f && m->data.taperDuration > 0.0f;
    }

    // The effect that deals a cloak's damage: the first fire, shock or frost effect of the cloak's
    // associated spell. Any other effect is its own carrier.
    inline const RE::EffectSetting* CostCarrierDamageEffect(const RE::EffectSetting* m) noexcept {
        if (!m || m->GetArchetype() != RE::EffectArchetypes::ArchetypeID::kCloak) return m;
        auto* form = m->data.associatedForm;
        auto* spell = form ? form->As<RE::SpellItem>() : nullptr;
        if (!spell) return m;
        for (const auto* effect : spell->effects) {
            const auto* base = effect ? effect->baseEffect : nullptr;
            if (base && base != m && (IsElementFire(base) || IsElementShock(base) || IsElementFrost(base))) {
                return base;
            }
        }
        return m;
    }
}
