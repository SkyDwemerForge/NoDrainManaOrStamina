// Unit tests for the spell cost model (specs/003-balance-spell-costs/contracts/cost-model.md).
// Fixtures are the vanilla Skyrim.esm numbers of research.md R3 to R5.

#include <array>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <cmath>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

#include "rd_shared/CostModel.h"

using Catch::Matchers::WithinAbs;
using rd::CostEffectInput;
using K = rd::CostEffectKind;

namespace {
    CostEffectInput Fire(float baseCost, float mag, float tw, float tc, float td, std::uint32_t dur = 1) {
        return {K::FireBurning, baseCost, mag, dur, 0.0f, tw, tc, td};
    }
    CostEffectInput Shock(float baseCost, float mag, float w, std::uint32_t dur = 1) {
        return {K::ShockMagicka, baseCost, mag, dur, w, 0.0f, 0.0f, 0.0f};
    }
    CostEffectInput Frost(float baseCost, float mag, float w, std::uint32_t dur = 1) {
        return {K::FrostStamina, baseCost, mag, dur, w, 0.0f, 0.0f, 0.0f};
    }
    CostEffectInput Slow(float baseCost = 0.0f, float mag = 50.0f, std::uint32_t dur = 4) {
        return {K::FrostSlow, baseCost, mag, dur, 0.0f, 0.0f, 0.0f, 0.0f};
    }
    CostEffectInput Other(float baseCost, float mag, std::uint32_t dur = 1) {
        return {K::Other, baseCost, mag, dur, 0.0f, 0.0f, 0.0f, 0.0f};
    }
    // Frost Health damage with no Stamina drain (mod spells).
    CostEffectInput FrostHealth(float baseCost, float mag, std::uint32_t dur = 1) {
        return {K::FrostDamage, baseCost, mag, dur, 0.0f, 0.0f, 0.0f, 0.0f};
    }

    // Vanilla spells (Skyrim.esm), research.md R3 to R5.
    const std::vector<CostEffectInput> kFlames{Fire(2.5f, 8.0f, 0.3f, 2.0f, 0.1f)};
    const std::vector<CostEffectInput> kSparks{Shock(1.95f, 8.0f, 1.0f)};
    const std::vector<CostEffectInput> kFrostbite{Frost(1.7f, 8.0f, 1.0f), Slow()};
    const std::vector<CostEffectInput> kFirebolt{Fire(1.2f, 25.0f, 0.3f, 2.0f, 1.0f)};
    const std::vector<CostEffectInput> kFireball{Fire(2.3f, 40.0f, 0.3f, 2.0f, 2.0f)};
    const std::vector<CostEffectInput> kLightningBolt{Shock(1.5f, 25.0f, 0.5f)};
    const std::vector<CostEffectInput> kIceStorm{Frost(2.5f, 40.0f, 1.3f), Slow()};
    const std::vector<CostEffectInput> kFireStorm{Fire(9.0f, 100.0f, 0.3f, 2.0f, 4.0f), Other(0.0f, 100.0f),
                                                  Other(0.0f, 50.0f)};
    const std::vector<CostEffectInput> kFrostCloakLike{Frost(3.0f, 8.0f, 1.0f, 60)};
    const std::vector<CostEffectInput> kOtherOnly{Other(3.0f, 10.0f), Other(0.5f, 1.0f, 30)};

    rd::ReferenceSpell RefFlames(double cost) { return {cost, 8.0f, 0.0f, 0.3f, 2.0f, 0.1f}; }
    rd::ReferenceSpell RefSparks(double cost) { return {cost, 8.0f, 1.0f, 0.0f, 0.0f, 0.0f}; }
    rd::ReferenceSpell RefFrostbite(double cost) { return {cost, 8.0f, 1.0f, 0.0f, 0.0f, 0.0f}; }

    rd::Shares SharesOf(const std::vector<CostEffectInput>& effects) {
        return rd::SpellShares(std::span<const CostEffectInput>(effects), rd::FallbackPrices());
    }

    rd::CostScales AllScales(float s) { return {s, s, s, s}; }

    void CheckValidShares(const rd::Shares& s) {
        for (const double v : {s.burn, s.magicka, s.stamina, s.slow}) {
            CHECK(v >= 0.0);
            CHECK(v <= 1.0);
        }
        CHECK(s.burn + s.magicka + s.stamina + s.slow <= 1.0 + 1e-12);
    }
}

// ---- T008: BurnPerPoint and EffectWeight ----

TEST_CASE("BurnPerPoint is taper weight times duration over curve plus one", "[cost]") {
    CHECK_THAT(rd::BurnPerPoint(0.3f, 2.0f, 0.1f), WithinAbs(0.01, 1e-6));
    CHECK_THAT(rd::BurnPerPoint(0.3f, 2.0f, 1.0f), WithinAbs(0.1, 1e-6));
    CHECK_THAT(rd::BurnPerPoint(0.5f, 2.0f, 2.0f), WithinAbs(0.3333, 1e-4));
    CHECK(rd::BurnPerPoint(0.0f, 2.0f, 1.0f) == 0.0);
    CHECK(rd::BurnPerPoint(-0.3f, 2.0f, 1.0f) == 0.0);
    CHECK(rd::BurnPerPoint(0.3f, 2.0f, 0.0f) == 0.0);
    CHECK(rd::BurnPerPoint(0.3f, -1.0f, 1.0f) == 0.0);
}

TEST_CASE("EffectWeight follows the auto-calc cost formula", "[cost]") {
    CHECK_THAT(rd::EffectWeight(1.95f, 8.0f, 1), WithinAbs(19.206, 0.01));  // Sparks
    CHECK_THAT(rd::EffectWeight(2.5f, 8.0f, 1), WithinAbs(24.623, 0.01));   // Flames
    CHECK_THAT(rd::EffectWeight(4.1f, 10.0f, 60), WithinAbs(370.42, 0.2));  // (60 / 10)^1.1 duration factor
    CHECK(rd::EffectWeight(0.0f, 50.0f, 4) == 0.0);                         // vanilla slow
    CHECK(rd::EffectWeight(-1.0f, 50.0f, 4) == 0.0);
    CHECK_THAT(rd::EffectWeight(2.5f, 0.5f, 0), WithinAbs(2.5, 1e-9));      // magnitude floored at 1
    CHECK_THAT(rd::EffectWeight(2.5f, 8.0f, 10), WithinAbs(24.623, 0.01));  // duration 10: factor 1
}

// ---- T006: invariants 1, 3, 4 and 7 ----

TEST_CASE("Invariant 1: all scales at 1 leave every cost original", "[cost]") {
    for (const auto* spell : {&kFlames, &kSparks, &kFrostbite, &kFireball, &kIceStorm, &kFireStorm}) {
        const auto m = rd::Multiplier(SharesOf(*spell), AllScales(1.0f));
        CHECK(m == 1.0);
        CHECK_FALSE(rd::AdjustedCost(100.0, m).has_value());
    }
    CHECK_FALSE(rd::AdjustedCost(19.0, 1.0).has_value());
    CHECK_FALSE(rd::AdjustedCost(19.0, 1.0 + 1e-9).has_value());
}

TEST_CASE("Invariant 3: the stored vanilla costs derive the fallback values", "[cost]") {
    const auto p = rd::DerivePrices(RefFlames(14), RefSparks(19), RefFrostbite(16));
    const auto f = rd::FallbackPrices();
    CHECK(p.source == rd::PriceSource::Derived);
    CHECK(p.reason.empty());
    CHECK_THAT(p.health, WithinAbs(1.7327, 1e-4));
    CHECK_THAT(p.magicka, WithinAbs(0.6423, 1e-4));
    CHECK_THAT(p.stamina, WithinAbs(0.1337, 1e-4));
    CHECK_THAT(p.slowShare, WithinAbs(0.0668, 1e-4));
    CHECK_THAT(p.health, WithinAbs(f.health, 1e-6));
    CHECK_THAT(p.magicka, WithinAbs(f.magicka, 1e-6));
    CHECK_THAT(p.stamina, WithinAbs(f.stamina, 1e-6));
    CHECK_THAT(p.slowShare, WithinAbs(f.slowShare, 1e-6));
    CHECK(f.source == rd::PriceSource::Fallback);
}

TEST_CASE("Invariant 3b: recalculated Sparks and Frostbite still derive prices", "[cost]") {
    const auto p = rd::DerivePrices(RefFlames(14), RefSparks(19.21), RefFrostbite(16.74));
    CHECK(p.source == rd::PriceSource::Derived);
    const auto sparks = rd::SpellShares(std::span<const CostEffectInput>(kSparks), p);
    CHECK_THAT(sparks.magicka, WithinAbs(0.279, 2e-3));  // research.md R3 outcome table, row 2
}

TEST_CASE("SC-005: a rebalanced load order (Mysticism) prices the three reference spells alike", "[cost]") {
    // Flames 18 (taper 0.25 / 2 / 3), Sparks 20, Frostbite 16, as measured in game with Mysticism.
    const rd::ReferenceSpell flames{18, 8.0f, 0.0f, 0.25f, 2.0f, 3.0f};
    const auto p = rd::DerivePrices(flames, RefSparks(20), RefFrostbite(16));
    REQUIRE(p.source == rd::PriceSource::Derived);
    CHECK_THAT(p.health, WithinAbs(1.8, 1e-6));
    CHECK_THAT(p.magicka, WithinAbs(0.7, 1e-6));
    CHECK_THAT(p.stamina, WithinAbs(0.1, 1e-6));
    CHECK_THAT(p.slowShare, WithinAbs(0.05, 1e-6));

    const std::vector<CostEffectInput> fl{Fire(1.9f, 8.0f, 0.25f, 2.0f, 3.0f)};
    const std::vector<CostEffectInput> sp{Shock(1.9f, 8.0f, 1.0f)};
    // Mysticism's slow is a script effect (base cost 0, magnitude 0) classified as a slow.
    const std::vector<CostEffectInput> fb{Frost(1.9f, 8.0f, 1.0f), Slow(0.0f, 0.0f, 3), Other(0.0f, 0.0f, 3)};
    const auto zero = AllScales(0.0f);
    const auto cost = [&](const std::vector<CostEffectInput>& e, double original) {
        return rd::AdjustedCost(original,
                                rd::Multiplier(rd::SpellShares(std::span<const CostEffectInput>(e), p), zero));
    };
    // 8 points of Health damage each: 8 x 1.8 = 14.4 Magicka.
    CHECK(cost(fl, 18) == 14);
    CHECK(cost(sp, 20) == 14);
    CHECK(cost(fb, 16) == 14);
}

TEST_CASE("Invariant 4: the engine's recalculated costs fall back with a reason", "[cost]") {
    const auto p = rd::DerivePrices(RefFlames(24.62), RefSparks(19.22), RefFrostbite(16.74));
    CHECK(p.source == rd::PriceSource::Fallback);
    CHECK_FALSE(p.reason.empty());
    CHECK(p.reason.find("magicka") != std::string::npos);
    CHECK_THAT(p.health, WithinAbs(1.7327, 1e-4));
    CHECK_THAT(p.magicka, WithinAbs(0.6423, 1e-4));
}

TEST_CASE("Invariant 4b: a missing reference spell falls back", "[cost]") {
    for (int missing = 0; missing < 3; ++missing) {
        std::optional<rd::ReferenceSpell> fl = RefFlames(14), sp = RefSparks(19), fb = RefFrostbite(16);
        if (missing == 0) fl.reset();
        if (missing == 1) sp.reset();
        if (missing == 2) fb.reset();
        const auto p = rd::DerivePrices(fl, sp, fb);
        CHECK(p.source == rd::PriceSource::Fallback);
        CHECK_FALSE(p.reason.empty());
    }
}

TEST_CASE("Invariant 4c: a reference spell with no damage left falls back", "[cost]") {
    CHECK(rd::DerivePrices(rd::ReferenceSpell{14, 0, 0, 0, 0, 0}, RefSparks(19), RefFrostbite(16)).source ==
          rd::PriceSource::Fallback);
    CHECK(rd::DerivePrices(RefFlames(14), rd::ReferenceSpell{19, 8, 0, 0, 0, 0}, RefFrostbite(16)).source ==
          rd::PriceSource::Fallback);
    CHECK(rd::DerivePrices(RefFlames(14), RefSparks(19), RefFrostbite(10)).source == rd::PriceSource::Fallback);
}

TEST_CASE("Invariant 7: a spell with only other effects has no share", "[cost]") {
    const auto s = SharesOf(kOtherOnly);
    CHECK(s.burn == 0.0);
    CHECK(s.magicka == 0.0);
    CHECK(s.stamina == 0.0);
    CHECK(s.slow == 0.0);
    CHECK(rd::Multiplier(s, AllScales(0.0f)) == 1.0);
    CHECK(rd::SpellShares({}, rd::FallbackPrices()).burn == 0.0);
}

// ---- T007: invariants 2 and 5 ----

TEST_CASE("Invariant 2: vanilla shares with the fallback prices", "[cost]") {
    CHECK_THAT(SharesOf(kSparks).magicka, WithinAbs(0.2704, 1e-3));
    const auto frostbite = SharesOf(kFrostbite);
    CHECK_THAT(frostbite.stamina, WithinAbs(0.0668, 1e-3));
    CHECK_THAT(frostbite.slow, WithinAbs(0.0668, 1e-3));
    CHECK_THAT(SharesOf(kFlames).burn, WithinAbs(0.0099, 1e-3));
    CHECK_THAT(SharesOf(kFirebolt).burn, WithinAbs(0.0909, 1e-3));
    CHECK_THAT(SharesOf(kFireball).burn, WithinAbs(0.1667, 1e-3));
    CHECK_THAT(SharesOf(kLightningBolt).magicka, WithinAbs(0.1564, 1e-3));
    const auto iceStorm = SharesOf(kIceStorm);
    CHECK_THAT(iceStorm.stamina, WithinAbs(0.0851, 1e-3));
    CHECK_THAT(iceStorm.slow, WithinAbs(0.0668, 1e-3));
    CHECK_THAT(SharesOf(kFireStorm).burn, WithinAbs(0.2857, 1e-3));
    const auto frostCloak = SharesOf(kFrostCloakLike);
    CHECK_THAT(frostCloak.stamina, WithinAbs(0.0716, 1e-3));
    CHECK(frostCloak.slow == 0.0);
}

TEST_CASE("Invariant 5: every share is in [0, 1] and they sum to at most 1", "[cost]") {
    for (const auto* spell : {&kFlames, &kSparks, &kFrostbite, &kFirebolt, &kFireball, &kLightningBolt, &kIceStorm,
                              &kFireStorm, &kFrostCloakLike, &kOtherOnly}) {
        CheckValidShares(SharesOf(*spell));
    }
}

TEST_CASE("Shares: a slowing frost spell without a Stamina drain gets the Frostbite slow share (T037)", "[cost]") {
    const std::vector<CostEffectInput> slowing{FrostHealth(1.7f, 8.0f), Slow()};
    const auto s = SharesOf(slowing);
    CHECK_THAT(s.slow, WithinAbs(0.0668, 1e-3));
    CHECK(s.stamina == 0.0);
    CHECK(s.burn == 0.0);
    CHECK(s.magicka == 0.0);
    CheckValidShares(s);

    // A paid slow is folded into the frost damage, so the spell still has the Frostbite share.
    const std::vector<CostEffectInput> paidSlow{FrostHealth(1.7f, 8.0f), Slow(1.7f, 8.0f, 1)};
    CHECK_THAT(SharesOf(paidSlow).slow, WithinAbs(0.0668, 1e-3));

    // Every weight 0: the frost damage and the slow split the spell; the slow is still the Frostbite share.
    const std::vector<CostEffectInput> weightless{FrostHealth(0.0f, 8.0f), Slow()};
    CHECK_THAT(SharesOf(weightless).slow, WithinAbs(0.0668, 1e-3));

    // Frost damage with no slow carries nothing a scale controls.
    const std::vector<CostEffectInput> noSlow{FrostHealth(1.7f, 8.0f)};
    const auto n = SharesOf(noSlow);
    CHECK(n.burn + n.magicka + n.stamina + n.slow == 0.0);

    // With a Stamina drain in the spell, the existing rule applies and the frost Health damage adds nothing.
    const std::vector<CostEffectInput> mixed{Frost(1.7f, 8.0f, 1.0f), FrostHealth(0.0f, 8.0f), Slow()};
    const auto m = SharesOf(mixed);
    CHECK_THAT(m.stamina, WithinAbs(0.0668, 1e-3));
    CHECK_THAT(m.slow, WithinAbs(0.0668, 1e-3));
}

TEST_CASE("Shares: a slow-only spell is all slow; weightless effects split equally", "[cost]") {
    const std::vector<CostEffectInput> slowOnly{Slow(1.0f)};
    CHECK_THAT(SharesOf(slowOnly).slow, WithinAbs(1.0, 1e-9));

    // Every weight 0: the scaled effects split the spell equally, Other gets nothing.
    const std::vector<CostEffectInput> weightless{Slow(), Shock(0.0f, 8.0f, 1.0f), Other(0.0f, 8.0f)};
    const auto s = SharesOf(weightless);
    CHECK_THAT(s.slow, WithinAbs(0.5, 1e-9));
    CHECK_THAT(s.magicka, WithinAbs(0.5 * 0.2704, 1e-3));
    CheckValidShares(s);

    // A paid slow next to frost damage is folded into the frost share.
    const std::vector<CostEffectInput> paidSlow{Frost(1.7f, 8.0f, 1.0f), Slow(1.7f, 8.0f, 1)};
    const auto f = SharesOf(paidSlow);
    CHECK_THAT(f.stamina, WithinAbs(0.0668, 1e-3));
    CHECK_THAT(f.slow, WithinAbs(0.0668, 1e-3));
}

// ---- T022 (US2): invariant 6 and raising a scale above 1 ----

TEST_CASE("Invariant 6: adjusted costs of the reference spells", "[cost]") {
    const auto sparks = SharesOf(kSparks);
    CHECK(rd::AdjustedCost(19, rd::Multiplier(sparks, {1.0f, 0.0f, 1.0f, 1.0f})) == 14);
    CHECK(rd::AdjustedCost(19, rd::Multiplier(sparks, {1.0f, 2.0f, 1.0f, 1.0f})) == 24);

    const auto frostbite = SharesOf(kFrostbite);
    CHECK(rd::AdjustedCost(16, rd::Multiplier(frostbite, {1.0f, 1.0f, 2.0f, 2.0f})) == 18);
    CHECK(rd::AdjustedCost(16, rd::Multiplier(frostbite, AllScales(0.0f))) == 14);

    CHECK(rd::AdjustedCost(1, 0.5) == 1);
    CHECK(rd::AdjustedCost(0.4, 0.5) == 0);
}

TEST_CASE("Raising a scale makes the spell more expensive", "[cost]") {
    const auto fireStorm = SharesOf(kFireStorm);
    CHECK(rd::AdjustedCost(1426, rd::Multiplier(fireStorm, {2.0f, 1.0f, 1.0f, 1.0f})) == 1833);
    CHECK(rd::AdjustedCost(1426, rd::Multiplier(fireStorm, {0.0f, 1.0f, 1.0f, 1.0f})) == 1019);

    // A scale on a component the spell does not carry leaves it at exactly 1.
    CHECK(rd::Multiplier(SharesOf(kFrostCloakLike), {1.0f, 1.0f, 1.0f, 2.0f}) == 1.0);
    CHECK(rd::Multiplier(SharesOf(kSparks), {2.0f, 1.0f, 2.0f, 2.0f}) == 1.0);
    CHECK(rd::Multiplier(SharesOf(kFireball), {2.0f, 1.0f, 1.0f, 1.0f}) > 1.0);

    CHECK(rd::AdjustedCost(2.0e9, 2.0) == std::numeric_limits<std::int32_t>::max());
}
