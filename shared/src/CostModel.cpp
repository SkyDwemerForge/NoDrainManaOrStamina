#include "rd_shared/CostModel.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <vector>

namespace rd {
    namespace {
        // Vanilla Skyrim.esm reference spells with their stored costs (research.md R3). The
        // fallback set is derived from them with the same formulas as DerivePrices.
        constexpr ReferenceSpell kVanillaFlames{14.0, 8.0f, 0.0f, 0.3f, 2.0f, 0.1f};
        constexpr ReferenceSpell kVanillaSparks{19.0, 8.0f, 1.0f, 0.0f, 0.0f, 0.0f};
        constexpr ReferenceSpell kVanillaFrostbite{16.0, 8.0f, 1.0f, 0.0f, 0.0f, 0.0f};

        struct RawPrices {
            double health;
            double magicka;
            double stamina;
            double slowShare;
        };

        // contracts/cost-model.md DerivePrices; may return non-finite or negative values.
        RawPrices Compute(const ReferenceSpell& flames, const ReferenceSpell& sparks, const ReferenceSpell& frostbite) {
            const double k = BurnPerPoint(flames.taperWeight, flames.taperCurve, flames.taperDuration);
            RawPrices p{};
            p.health = flames.cost / (static_cast<double>(flames.magnitude) * (1.0 + k));
            p.magicka = (sparks.cost - static_cast<double>(sparks.magnitude) * p.health) /
                        (static_cast<double>(sparks.magnitude) * static_cast<double>(sparks.secondaryWeight));
            const double rho = (frostbite.cost - static_cast<double>(frostbite.magnitude) * p.health) / frostbite.cost;
            p.stamina = (rho * frostbite.cost / 2.0) /
                        (static_cast<double>(frostbite.magnitude) * static_cast<double>(frostbite.secondaryWeight));
            p.slowShare = rho / 2.0;
            return p;
        }

        // Empty when the price is usable; otherwise why not, e.g. "Sparks magicka price -0.6445 not positive".
        std::string Check(const char* spell, const char* price, double v, bool belowOne = false) {
            if (!std::isfinite(v)) return std::format("{} {} price not finite", spell, price);
            if (v <= 0.0) return std::format("{} {} price {:.4f} not positive", spell, price, v);
            if (belowOne && v >= 1.0) return std::format("{} {} {:.4f} not below 1", spell, price, v);
            return {};
        }

        Prices FallbackWithReason(std::string reason) {
            auto p = FallbackPrices();
            p.reason = std::move(reason);
            return p;
        }

        double PerEffectShare(double componentPrice, double healthPrice, float secondaryWeight) {
            const double v = componentPrice * std::max(0.0, static_cast<double>(secondaryWeight));
            const double total = healthPrice + v;
            return (v > 0.0 && total > 0.0) ? v / total : 0.0;
        }
    }

    double BurnPerPoint(float taperWeight, float taperCurve, float taperDuration) noexcept {
        if (!(taperWeight > 0.0f) || !(taperDuration > 0.0f) || !(taperCurve >= 0.0f)) return 0.0;
        return static_cast<double>(taperWeight) * static_cast<double>(taperDuration) /
               (static_cast<double>(taperCurve) + 1.0);
    }

    double EffectWeight(float baseCost, float magnitude, std::uint32_t duration) noexcept {
        if (!(baseCost > 0.0f)) return 0.0;
        const double mag = std::max(1.0, static_cast<double>(magnitude));
        double w = static_cast<double>(baseCost) * std::pow(mag, 1.1);
        if (duration > 10) w *= std::pow(static_cast<double>(duration) / 10.0, 1.1);
        return w;
    }

    Prices FallbackPrices() {
        static const RawPrices raw = Compute(kVanillaFlames, kVanillaSparks, kVanillaFrostbite);
        Prices p;
        p.health = raw.health;
        p.magicka = raw.magicka;
        p.stamina = raw.stamina;
        p.slowShare = raw.slowShare;
        p.source = PriceSource::Fallback;
        return p;
    }

    Prices DerivePrices(const std::optional<ReferenceSpell>& flames, const std::optional<ReferenceSpell>& sparks,
                        const std::optional<ReferenceSpell>& frostbite) {
        if (!flames) return FallbackWithReason("Flames missing");
        if (!sparks) return FallbackWithReason("Sparks missing");
        if (!frostbite) return FallbackWithReason("Frostbite missing");

        const RawPrices raw = Compute(*flames, *sparks, *frostbite);
        for (auto reason :
             {Check("Flames", "health", raw.health), Check("Sparks", "magicka", raw.magicka),
              Check("Frostbite", "stamina", raw.stamina), Check("Frostbite", "slow share", raw.slowShare, true)}) {
            if (!reason.empty()) return FallbackWithReason(std::move(reason));
        }

        Prices p;
        p.health = raw.health;
        p.magicka = raw.magicka;
        p.stamina = raw.stamina;
        p.slowShare = raw.slowShare;
        p.source = PriceSource::Derived;
        return p;
    }

    Shares SpellShares(std::span<const CostEffectInput> effects, const Prices& prices) {
        Shares out;
        const std::size_t n = effects.size();
        if (n == 0) return out;

        bool hasStamina = false;
        bool hasSlow = false;
        bool hasFrostDamage = false;
        for (const auto& e : effects) {
            hasStamina |= e.kind == CostEffectKind::FrostStamina;
            hasSlow |= e.kind == CostEffectKind::FrostSlow;
            hasFrostDamage |= e.kind == CostEffectKind::FrostDamage;
        }
        // The frost effect that carries the slow's share in a slowing spell: its Stamina damage, or
        // its plain frost damage when it has no Stamina drain (FR-004).
        const bool frostDamageCarriesSlow = hasSlow && !hasStamina && hasFrostDamage;
        const auto valued = [frostDamageCarriesSlow](CostEffectKind k) {
            if (k == CostEffectKind::Other) return false;
            return k != CostEffectKind::FrostDamage || frostDamageCarriesSlow;
        };

        // Normalized auto-calc weights; equal split over the scaled effects when every weight is 0.
        std::vector<double> w(n, 0.0);
        double total = 0.0;
        for (std::size_t i = 0; i < n; ++i) {
            w[i] = EffectWeight(effects[i].baseCost, effects[i].magnitude, effects[i].duration);
            total += w[i];
        }
        if (total > 0.0) {
            for (auto& x : w) x /= total;
        } else {
            const auto scaled = static_cast<std::size_t>(
                std::ranges::count_if(effects, [&valued](const CostEffectInput& e) { return valued(e.kind); }));
            if (scaled == 0) return out;
            for (std::size_t i = 0; i < n; ++i) {
                w[i] = valued(effects[i].kind) ? 1.0 / static_cast<double>(scaled) : 0.0;
            }
        }

        // A slow next to frost damage is valued through the frost effect (its slowShare), so its own
        // weight is folded into the frost effects that carry it.
        if (hasSlow && (hasStamina || frostDamageCarriesSlow)) {
            const auto carrier = hasStamina ? CostEffectKind::FrostStamina : CostEffectKind::FrostDamage;
            double slowW = 0.0;
            double carrierW = 0.0;
            std::size_t carrierCount = 0;
            for (std::size_t i = 0; i < n; ++i) {
                if (effects[i].kind == CostEffectKind::FrostSlow) {
                    slowW += w[i];
                    w[i] = 0.0;
                } else if (effects[i].kind == carrier) {
                    carrierW += w[i];
                    ++carrierCount;
                }
            }
            for (std::size_t i = 0; i < n; ++i) {
                if (effects[i].kind != carrier) continue;
                w[i] =
                    carrierW > 0.0 ? w[i] * (carrierW + slowW) / carrierW : slowW / static_cast<double>(carrierCount);
            }
        }

        const double slowShare = std::clamp(prices.slowShare, 0.0, 1.0);
        for (std::size_t i = 0; i < n; ++i) {
            const auto& e = effects[i];
            switch (e.kind) {
                case CostEffectKind::FireBurning: {
                    const double k = BurnPerPoint(e.taperWeight, e.taperCurve, e.taperDuration);
                    out.burn += w[i] * k / (1.0 + k);
                    break;
                }
                case CostEffectKind::ShockMagicka:
                    out.magicka += w[i] * PerEffectShare(prices.magicka, prices.health, e.secondaryWeight);
                    break;
                case CostEffectKind::FrostStamina: {
                    const double s = PerEffectShare(prices.stamina, prices.health, e.secondaryWeight);
                    if (hasSlow) {
                        out.stamina += w[i] * s * (1.0 - slowShare);
                        out.slow += w[i] * slowShare;
                    } else {
                        out.stamina += w[i] * s;
                    }
                    break;
                }
                case CostEffectKind::FrostDamage:
                    if (frostDamageCarriesSlow) out.slow += w[i] * slowShare;
                    break;
                case CostEffectKind::FrostSlow:
                    out.slow += w[i];  // weight already folded away when the spell has frost damage
                    break;
                case CostEffectKind::Other:
                    break;
            }
        }

        out.burn = std::clamp(out.burn, 0.0, 1.0);
        out.magicka = std::clamp(out.magicka, 0.0, 1.0);
        out.stamina = std::clamp(out.stamina, 0.0, 1.0);
        out.slow = std::clamp(out.slow, 0.0, 1.0);
        return out;
    }

    double Multiplier(const Shares& shares, const CostScales& scales) noexcept {
        auto term = [](double share, float scale) {
            return share == 0.0 ? 0.0 : share * (static_cast<double>(scale) - 1.0);
        };
        return 1.0 + term(shares.burn, scales.fireBurning) + term(shares.magicka, scales.shockMagicka) +
               term(shares.stamina, scales.frostStamina) + term(shares.slow, scales.frostSlow);
    }

    std::optional<std::int32_t> AdjustedCost(double originalCost, double multiplier) noexcept {
        if (!std::isfinite(originalCost) || !std::isfinite(multiplier)) return std::nullopt;
        if (std::abs(multiplier - 1.0) < 1e-6) return std::nullopt;

        constexpr auto kMax = static_cast<double>(std::numeric_limits<std::int32_t>::max());
        const double floor = originalCost >= 1.0 ? 1.0 : 0.0;
        // llround: long is 32 bits on MSVC, so lround would overflow before the clamp.
        const double rounded = static_cast<double>(std::llround(std::clamp(originalCost * multiplier, 0.0, kMax)));
        return static_cast<std::int32_t>(std::clamp(rounded, floor, kMax));
    }
}
