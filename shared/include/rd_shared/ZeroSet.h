#pragma once

// Scaled secondary effects and sets of them ("zero-sets"), shared by the plugin, the worker
// and the tests. See specs/001-ai-spell-descriptions/data-model.md.

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rd {

    enum class ScaledEffect : std::uint8_t {
        StaminaDrain = 0x1,
        FrostSlow = 0x2,
        MagickaDrain = 0x4,
        FireBurning = 0x8,
    };

    using ZeroSet = std::uint8_t;

    enum class Element : std::uint8_t { Frost, Shock, Fire };

    inline constexpr std::array<ScaledEffect, 4> kAllEffects{ScaledEffect::StaminaDrain, ScaledEffect::FrostSlow,
                                                             ScaledEffect::MagickaDrain, ScaledEffect::FireBurning};

    constexpr ZeroSet Bit(ScaledEffect e) noexcept { return static_cast<ZeroSet>(e); }

    constexpr bool Has(ZeroSet z, ScaledEffect e) noexcept { return (z & Bit(e)) != 0; }

    constexpr std::string_view Name(ScaledEffect e) noexcept {
        switch (e) {
            case ScaledEffect::StaminaDrain:
                return "StaminaDrain";
            case ScaledEffect::FrostSlow:
                return "FrostSlow";
            case ScaledEffect::MagickaDrain:
                return "MagickaDrain";
            case ScaledEffect::FireBurning:
                return "FireBurning";
        }
        return {};
    }

    constexpr ZeroSet RemovableFor(Element el) noexcept {
        switch (el) {
            case Element::Frost:
                return Bit(ScaledEffect::StaminaDrain) | Bit(ScaledEffect::FrostSlow);
            case Element::Shock:
                return Bit(ScaledEffect::MagickaDrain);
            case Element::Fire:
                return Bit(ScaledEffect::FireBurning);
        }
        return 0;
    }

    // Every non-empty subset of `s`: singletons first, then larger sets; equal sizes by value.
    inline std::vector<ZeroSet> NonEmptySubsets(ZeroSet s) {
        std::vector<ZeroSet> out;
        for (ZeroSet sub = s; sub != 0; sub = static_cast<ZeroSet>((sub - 1) & s)) {
            out.push_back(sub);
        }
        std::ranges::sort(out, [](ZeroSet a, ZeroSet b) {
            const int pa = std::popcount(static_cast<unsigned>(a));
            const int pb = std::popcount(static_cast<unsigned>(b));
            return pa != pb ? pa < pb : a < b;
        });
        return out;
    }

    // Names in bit order joined by '+', e.g. "StaminaDrain+FrostSlow". Empty set -> "".
    inline std::string Serialize(ZeroSet z) {
        std::string out;
        for (const auto e : kAllEffects) {
            if (!Has(z, e)) continue;
            if (!out.empty()) out += '+';
            out += Name(e);
        }
        return out;
    }

    // Inverse of Serialize. Unknown names or an empty string -> nullopt.
    inline std::optional<ZeroSet> Parse(std::string_view s) {
        if (s.empty()) return std::nullopt;
        ZeroSet z = 0;
        while (!s.empty()) {
            const auto plus = s.find('+');
            const auto part = s.substr(0, plus);
            bool found = false;
            for (const auto e : kAllEffects) {
                if (part == Name(e)) {
                    z |= Bit(e);
                    found = true;
                    break;
                }
            }
            if (!found) return std::nullopt;
            if (plus == std::string_view::npos) break;
            s.remove_prefix(plus + 1);
            if (s.empty()) return std::nullopt;  // trailing '+'
        }
        return z;
    }

    // Removable effects of `z` that are not in it.
    constexpr ZeroSet Minus(ZeroSet a, ZeroSet b) noexcept { return static_cast<ZeroSet>(a & ~b); }
}
