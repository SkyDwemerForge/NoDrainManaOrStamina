#include "SpellCosts.h"

#include <cstdint>
#include <optional>
#include <vector>

#include "PCH.h"
#include "ScalingConfig.h"
#include "TextTemplates.h"
#include "common.h"
#include "rd_shared/CostModel.h"

// Spell costs follow the effect scales (specs/003-balance-spell-costs, research.md R1 to R7).
// Costs are written as spell data (cost override), never through a hook.

namespace {
    // Reference spells that price the components (research.md R3). Skyrim.esm
    constexpr RE::FormID kFlamesSpell = 0x00012FCD;
    constexpr RE::FormID kSparksSpell = 0x0002DD2A;
    constexpr RE::FormID kFrostbiteSpell = 0x0002B96B;

    using SpellFlag = RE::SpellItem::SpellFlag;
    using SpellFlags = decltype(RE::SpellItem::Data::flags);

    // data-model.md SpellCostRecord: one per managed spell, built once at kDataLoaded.
    struct SpellCostRecord {
        RE::SpellItem* spell{nullptr};
        RE::FormID formId{0};
        float originalCost{0.0f};  // engine base cost before any change (R2)
        SpellFlags originalFlags{};
        std::int32_t originalCostOverride{0};
        rd::Shares shares{};
        std::optional<std::int32_t> appliedCost;  // none: original state in place
    };

    std::vector<SpellCostRecord> g_records;  // NOSONAR: main thread only
    rd::Prices g_prices;                     // NOSONAR: main thread only
    bool g_captured = false;                 // NOSONAR: main thread only
    bool g_taperWarned = false;              // NOSONAR: main thread only

    // The fire taper weight before the description rules scaled it. The capture runs before
    // ApplyDVME_TextTemplates(); if it did not, the text code's cached original is used.
    float OriginalTaper(const RE::EffectSetting* m) {
        if (TextDes::TaperModified() && !g_taperWarned) {
            g_taperWarned = true;
#ifdef RDME_DEBUG_LOGGING
            spdlog::error(
                "[RD][Costs] Fire taper was scaled before the cost capture (call order); using cached originals.");
#else
            spdlog::warn("[RD][Costs] Fire taper was scaled before the cost capture; using cached originals.");
#endif
        }
        return TextDes::OriginalTaperWeight(m);
    }

    // Secondary weight of the effect that deals the damage, else of the effect itself.
    float SecondaryWeight(const RE::EffectSetting* base, const RE::EffectSetting* carrier) {
        if (carrier && carrier != base) {
            if (const float w = Common::EffectiveSecondaryWeight(carrier); w > 0.0f) return w;
        }
        return Common::EffectiveSecondaryWeight(base);
    }

    // research.md R6: what a spell effect carries that one of the scales controls.
    rd::CostEffectInput ToInput(const RE::Effect& effect) {
        const auto* base = effect.baseEffect;
        const auto* carrier = Common::CostCarrierDamageEffect(base);

        rd::CostEffectInput in;
        in.baseCost = base->data.baseCost;
        in.magnitude = effect.effectItem.magnitude;
        in.duration = effect.effectItem.duration;

        if (carrier && Common::IsElementFire(carrier)) {
            if (const float taper = OriginalTaper(carrier); Common::IsFireWithBurning(carrier, taper)) {
                in.kind = rd::CostEffectKind::FireBurning;
                in.taperWeight = taper;
                in.taperCurve = carrier->data.taperCurve;
                in.taperDuration = carrier->data.taperDuration;
                return in;
            }
        }
        if (Common::IsShockMagickaCarrier(base) || Common::IsShockMagickaCarrier(carrier)) {
            in.kind = rd::CostEffectKind::ShockMagicka;
            in.secondaryWeight = SecondaryWeight(base, carrier);
        } else if (Common::IsFrostStaminaCarrier(base) || Common::IsFrostStaminaCarrier(carrier)) {
            in.kind = rd::CostEffectKind::FrostStamina;
            in.secondaryWeight = SecondaryWeight(base, carrier);
        } else if (Common::IsFrostSlowCarrier(base)) {
            in.kind = rd::CostEffectKind::FrostSlow;
        } else if (Common::IsElementFrost(carrier)) {
            // Frost Health damage with no Stamina drain: carries the slow's share when the spell slows.
            // Checked after the slow, so a slow effect with a frost resist stays a slow.
            in.kind = rd::CostEffectKind::FrostDamage;
        }
        return in;
    }

    template <class IsDamage>
    std::optional<rd::ReferenceSpell> Reference(RE::FormID id, const char* name, IsDamage isDamage) {
        auto* spell = RE::TESForm::LookupByID<RE::SpellItem>(id);
        const RE::Effect* damage = nullptr;
        if (spell) {
            for (const auto* e : spell->effects) {
                if (e && e->baseEffect && isDamage(e->baseEffect)) {
                    damage = e;
                    break;
                }
            }
        }
        if (!spell || !damage) {
            spdlog::warn("[RD][Costs] Reference spell {} (0x{:08X}) not found; using the fallback prices.", name, id);
            return std::nullopt;
        }

        const auto* m = damage->baseEffect;
        rd::ReferenceSpell r;
        r.cost = spell->CalculateMagickaCost(nullptr);
        r.magnitude = damage->effectItem.magnitude;
        r.secondaryWeight = Common::EffectiveSecondaryWeight(m);
        if (Common::IsElementFire(m)) {
            r.taperWeight = OriginalTaper(m);
            r.taperCurve = m->data.taperCurve;
            r.taperDuration = m->data.taperDuration;
        }
#ifdef RDME_DEBUG_LOGGING
        spdlog::info("[RD][Costs] Reference {}: engine cost={:.2f} stored={} autocalc={} magnitude={} k={:.4f}", name,
                     r.cost, spell->data.costOverride, spell->IsAutoCalc() ? "yes" : "no", r.magnitude,
                     rd::BurnPerPoint(r.taperWeight, r.taperCurve, r.taperDuration));
#endif
        return r;
    }

    void Restore(SpellCostRecord& r) {
        r.spell->data.flags = r.originalFlags;
        r.spell->data.costOverride = r.originalCostOverride;
        r.appliedCost.reset();
    }
}

void SpellCosts::CaptureOriginals() {
    if (g_captured) return;
    auto* dh = RE::TESDataHandler::GetSingleton();
    if (!dh) return;
    g_captured = true;

    std::vector<std::vector<rd::CostEffectInput>> effectsOf;
    for (auto* spell : dh->GetFormArray<RE::SpellItem>()) {
        if (!spell || spell->GetSpellType() != RE::MagicSystem::SpellType::kSpell) continue;

        std::vector<rd::CostEffectInput> effects;
        bool scaled = false;
        for (const auto* e : spell->effects) {
            if (!e || !e->baseEffect) continue;
            effects.push_back(ToInput(*e));
            const auto kind = effects.back().kind;
            scaled |= kind != rd::CostEffectKind::Other && kind != rd::CostEffectKind::FrostDamage;
        }
        if (!scaled) continue;

        SpellCostRecord r;
        r.spell = spell;
        r.formId = spell->GetFormID();
        r.originalCost = spell->CalculateMagickaCost(nullptr);
        r.originalFlags = spell->data.flags;
        r.originalCostOverride = spell->data.costOverride;
        g_records.push_back(r);
        effectsOf.push_back(std::move(effects));
    }

    g_prices = rd::DerivePrices(Reference(kFlamesSpell, "Flames", Common::IsElementFire),
                                Reference(kSparksSpell, "Sparks", Common::IsShockMagickaCarrier),
                                Reference(kFrostbiteSpell, "Frostbite", Common::IsFrostStaminaCarrier));

    for (std::size_t i = 0; i < g_records.size(); ++i) {
        g_records[i].shares = rd::SpellShares(effectsOf[i], g_prices);
    }

    const std::string source =
        g_prices.source == rd::PriceSource::Derived ? std::string{"derived"} : "fallback: " + g_prices.reason;
    spdlog::info(
        "[RD][Costs] Prices ({}): health={:.4f} magicka={:.4f} stamina={:.4f} slowShare={:.4f}; {} spells managed.",
        source, g_prices.health, g_prices.magicka, g_prices.stamina, g_prices.slowShare, g_records.size());
}

void SpellCosts::Apply() {
    CaptureOriginals();  // normally done at kDataLoaded; keeps the apply safe in any order

    const auto& cfg = RDDM::GetScaling();
    const bool balance = cfg.balanceCosts.load(std::memory_order_relaxed);
    rd::CostScales scales;
    scales.fireBurning = cfg.fireBurning.load(std::memory_order_relaxed);
    scales.shockMagicka = cfg.shockMagicka.load(std::memory_order_relaxed);
    scales.frostStamina = cfg.frostStamina.load(std::memory_order_relaxed);
    scales.frostSlow = cfg.frostSlow.load(std::memory_order_relaxed);

    std::size_t adjusted = 0;
    for (auto& r : g_records) {
        if (!r.spell) continue;
        const double m = rd::Multiplier(r.shares, scales);
        const auto cost = balance ? rd::AdjustedCost(r.originalCost, m) : std::nullopt;

        // Always from the cached originals (FR-009); the original state bit for bit when unchanged (FR-006).
        if (cost) {
            r.spell->data.flags.set(SpellFlag::kCostOverride);
            r.spell->data.costOverride = *cost;
            r.appliedCost = cost;
            ++adjusted;
        } else {
            Restore(r);
        }

#ifdef RDME_DEBUG_LOGGING
        const char* name = r.spell->GetName();
        spdlog::info(
            "[RD][Costs] 0x{:08X} {}: original={:.2f} burn={:.3f} magicka={:.3f} stamina={:.3f} slow={:.3f} x{:.3f} -> "
            "{}",
            r.formId, name ? name : "", r.originalCost, r.shares.burn, r.shares.magicka, r.shares.stamina,
            r.shares.slow, m, cost ? std::to_string(*cost) : std::string{"original"});
#endif
    }

    if (balance) {
        spdlog::info("[RD][Costs] Applied: balance=on, {} spells adjusted, {} at original cost.", adjusted,
                     g_records.size() - adjusted);
    } else {
        spdlog::info("[RD][Costs] Applied: balance=off, all {} spells at original cost.", g_records.size());
    }
}
