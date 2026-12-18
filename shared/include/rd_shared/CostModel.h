#pragma once

// Cost model for spell balancing (specs/003-balance-spell-costs/contracts/cost-model.md).
// Pure math: plain numbers in, plain numbers out. No game types, so the plugin and the unit
// tests share it.

#include <cstdint>
#include <optional>
#include <span>
#include <string>

namespace rd {

    // What a spell effect carries that one of the four scales controls (research.md R6).
    // FrostDamage is frost Health damage with no Stamina drain: it carries the slow's share when
    // the spell slows and nothing otherwise.
    enum class CostEffectKind { FireBurning, ShockMagicka, FrostStamina, FrostDamage, FrostSlow, Other };

    // One effect of a spell, as the cost model sees it (data-model.md EffectInput).
    struct CostEffectInput {
        CostEffectKind kind{CostEffectKind::Other};
        float baseCost{0.0f};         // original base cost of the magic effect
        float magnitude{0.0f};        // magnitude of this effect in the spell
        std::uint32_t duration{0};    // duration of this effect in the spell, seconds
        float secondaryWeight{0.0f};  // Magicka or Stamina damage per point of Health damage
        float taperWeight{0.0f};      // original fire taper data (burning)
        float taperCurve{0.0f};
        float taperDuration{0.0f};
    };

    // A reference spell (Flames, Sparks or Frostbite) and its damage effect.
    struct ReferenceSpell {
        double cost{0.0};  // the engine's original base cost of the spell
        float magnitude{0.0f};
        float secondaryWeight{0.0f};
        float taperWeight{0.0f};
        float taperCurve{0.0f};
        float taperDuration{0.0f};
    };

    enum class PriceSource { Derived, Fallback };

    // Magicka value of each scaled component (data-model.md ComponentPrices).
    struct Prices {
        double health{0.0};     // Magicka per point of Health damage
        double magicka{0.0};    // Magicka per point of Magicka damage
        double stamina{0.0};    // Magicka per point of Stamina damage
        double slowShare{0.0};  // share of a slowing frost spell's value held by the slow
        PriceSource source{PriceSource::Fallback};
        std::string reason;  // why the fallback is used; empty when derived
    };

    // Share of a spell's original value held by each scaled component, each in [0, 1].
    struct Shares {
        double burn{};
        double magicka{};
        double stamina{};
        double slow{};
    };

    struct CostScales {
        float fireBurning{1.0f};
        float shockMagicka{1.0f};
        float frostStamina{1.0f};
        float frostSlow{1.0f};
    };

    // Burning damage per point of direct damage: w * d / (c + 1); 0 when w <= 0, d <= 0 or c < 0.
    [[nodiscard]] double BurnPerPoint(float taperWeight, float taperCurve, float taperDuration) noexcept;

    // Auto-calc weight of one effect: baseCost * max(mag, 1)^1.1 * (dur > 10 ? (dur / 10)^1.1 : 1);
    // 0 when baseCost <= 0.
    [[nodiscard]] double EffectWeight(float baseCost, float magnitude, std::uint32_t duration) noexcept;

    // The set derived from the stored vanilla costs (Flames 14, Sparks 19, Frostbite 16).
    [[nodiscard]] Prices FallbackPrices();

    // Prices from the three reference spells; the whole fallback set when any input is missing or
    // any price is not finite and positive (slowShare must also be < 1). Never mixes the two.
    [[nodiscard]] Prices DerivePrices(const std::optional<ReferenceSpell>& flames,
                                      const std::optional<ReferenceSpell>& sparks,
                                      const std::optional<ReferenceSpell>& frostbite);

    // Shares of a spell's value held by each component (research.md R5).
    [[nodiscard]] Shares SpellShares(std::span<const CostEffectInput> effects, const Prices& prices);

    // 1 + sum of share * (scale - 1).
    [[nodiscard]] double Multiplier(const Shares& shares, const CostScales& scales) noexcept;

    // none when the multiplier is 1 (the original state must be restored); otherwise the rounded
    // cost, clamped to [1, INT32_MAX] when originalCost >= 1 and to [0, INT32_MAX] otherwise.
    [[nodiscard]] std::optional<std::int32_t> AdjustedCost(double originalCost, double multiplier) noexcept;
}
