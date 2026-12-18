#include "TextTemplates.h"

#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

#include "PCH.h"
#include "ScalingConfig.h"
#include "ai/AiDescriptions.h"
#include "ai/EffectKey.h"
#include "ai/TextEncoding.h"
#include "common.h"
#include "rd_shared/Hash.h"

using AV = RE::ActorValue;
using Arch = RE::EffectArchetypes::ArchetypeID;

namespace {
    struct FireTaperOrig {
        float weight;
        bool initialized;
    };

    static std::unordered_map<RE::FormID, FireTaperOrig> g_fireTaperOrig;  // NOSONAR: Global cache

    // Original descriptions (raw game bytes) of every effect the text code touches, captured
    // before the first modification so every apply starts from them (Principle IV).
    static std::unordered_map<const RE::EffectSetting*, std::string> g_originalRaw;    // NOSONAR: Global cache
    static std::vector<TextDes::AffectedEffect> g_affected;                            // NOSONAR: Global cache
    static std::unordered_map<const RE::EffectSetting*, std::size_t> g_affectedIndex;  // NOSONAR: Global cache
    static bool g_captured = false;                                                    // NOSONAR: main thread only

    using Common::kBlizzardMgef;
    using Common::kCloakFrostMgef;
    using Common::kCloakShockMgef;
    using Common::kFireStormMgef;
    using Common::kFreezeMgef;
    using Common::kUnboundedFreezingMgef;
    using Common::kUnboundedStormsMgef;
    using Common::kWallFrost;
    using Common::kWallShock;
    constexpr const char* kExtraNeedle = "extra damage";
    constexpr const char* kExtraSentence = " Targets on fire take extra damage over time.";

    void ApplyFireTaper(RE::EffectSetting* m, float fireMult) {
        if (!m) return;

        auto fid = m->GetFormID();
        auto& entry = g_fireTaperOrig[fid];

        if (!entry.initialized) {
            entry.weight = m->data.taperWeight;
            entry.initialized = true;
        }

        if (fireMult <= 1e-6f) {
            m->data.taperWeight = 0.0f;
            return;
        }

        if (std::fabs(fireMult - 1.0f) < 1e-3f) {
            m->data.taperWeight = entry.weight;
            return;
        }

        m->data.taperWeight = entry.weight * fireMult;
    }

    inline bool WantsPerSecond(const RE::EffectSetting* m, std::string_view desc) {
        if (!m) return false;
        if (m->data.castingType == RE::MagicSystem::CastingType::kConcentration) return true;
        return !desc.empty() && desc.contains("per second");
    }

    inline void SetDesc(RE::EffectSetting* m, std::string_view s) {
        const std::string copy(s);  // BSFixedString needs a null-terminated string
        m->magicItemDescription = RE::BSFixedString{copy.c_str()};
    }

    inline bool SameDesc(const RE::EffectSetting* m, std::string_view s) {
        const char* cur = m ? m->magicItemDescription.c_str() : nullptr;
        return cur && s == cur;
    }

    inline std::string CurrentDesc(const RE::EffectSetting* m) {
        const char* c = m ? m->magicItemDescription.c_str() : nullptr;
        return c ? std::string{c} : std::string{};
    }

    enum class AreaClass { None, Small, Large, Massive };

    inline AreaClass ClassFromValue(float v) {
        using enum AreaClass;
        if (v >= 500.0f) return Massive;
        if (v >= 100.0f) return Large;
        if (v >= 50.0f) return Small;
        return AreaClass::None;
    }

    inline const char* AreaSuffix(AreaClass c) {
        using enum AreaClass;
        switch (c) {
            case Small:
                return " in an area";
            case Large:
                return " in a large area";
            case Massive:
                return " in a massive area";
            default:
                return "";
        }
    }

    inline AreaClass AreaFromMGEF_Expl_Proj_Spellmaking(const RE::EffectSetting* m) {
        if (!m) return AreaClass::None;

        if (auto const* expl = m->data.explosion) {
            const float r = expl->data.radius;
            return ClassFromValue(r);
        }

        if (auto const* proj = m->data.projectileBase) {
            const float w = proj->data.collisionRadius;
            return ClassFromValue(w);
        }

        return AreaClass::None;
    }

    inline bool ShouldPrintDurationClause(std::string_view desc) noexcept { return desc.contains("<dur>"); }

    inline std::string BuildDVME_Desc_Wall(const char* elem, float mult, const bool perSec, const char* secAV) {
        std::string s;
        s += "Creates a wall that deals <mag> ";
        s += elem;
        s += " damage";
        if (perSec) s += " per second";
        if (mult <= 1e-6f) {
            s += " to Health";
        } else if (std::fabs(mult - 1.0f) < 1e-3f) {
            s += " to Health and ";
            s += secAV;
        } else {
            s += " to Health and <sec> to ";
            s += secAV;
        }
        s += ".";
        return s;
    }

    inline std::string BuildDVME_Desc_Cloak(const char* elem, const char* secAV, bool frost,
                                            const TextDes::ScaleSnapshot& sc) {
        std::string s;
        const float mult = frost ? sc.frostStamina : sc.shockMagicka;
        s += "For <dur> seconds, nearby enemies take <mag> ";
        s += elem;
        s += " damage per second";
        if (mult <= 1e-6f) {
            s += " to Health";
        } else if (std::fabs(mult - 1.0f) < 1e-3f) {
            s += " to Health and ";
            s += secAV;
        } else {
            s += " to Health and <sec> to ";
            s += secAV;
        }
        s += ".";
        return s;
    }

    inline std::string BuildDVME_Desc(const RE::EffectSetting* m, std::string_view origDesc, float mult, bool frost,
                                      const TextDes::ScaleSnapshot& sc) {
        const auto fid = m->GetFormID();
        const bool isWall = (fid == kWallFrost) || (fid == kWallShock);
        const bool isCloak = (fid == kCloakFrostMgef) || (fid == kCloakShockMgef);

        const bool perSec = WantsPerSecond(m, origDesc);
        const char* elem = frost ? "Frost" : "Shock";
        const char* secAV = frost ? "Stamina" : "Magicka";

        if (isWall) return BuildDVME_Desc_Wall(elem, mult, perSec, secAV);

        if (isCloak) return BuildDVME_Desc_Cloak(elem, secAV, frost, sc);

        std::string s;
        s += "Deals <mag> ";
        s += elem;
        s += " damage";
        if (perSec) s += " per second";

        if (m->GetFormID() == kBlizzardMgef) {
            mult = frost ? sc.frostStamina : sc.shockMagicka;
        }

        if (mult <= 1e-6f) {
            s += " to Health";
        } else if (std::fabs(mult - 1.0f) < 1e-3f) {
            s += " to Health and ";
            s += secAV;
        } else {
            s += " to Health and <sec> to ";
            s += secAV;
        }
        const AreaClass ac = AreaFromMGEF_Expl_Proj_Spellmaking(m);
        s += AreaSuffix(ac);

        if (ShouldPrintDurationClause(origDesc)) s += " for <dur> seconds";

        if (fid == kFreezeMgef) {
            s += " and slows the target for <15> seconds";
        }

        s += ".";
        return s;
    }

    inline std::string BuildUnboundedStormsDesc(float shockMult) {
        std::string s = "Targets in melee range take <40> points of shock damage per second to Health";

        if (shockMult <= 1e-6f) {
            s += ". Random lightning strikes deal an additional <30> damage.";
        } else if (std::fabs(shockMult - 1.0f) < 1e-3f) {
            s += ", and half that to Magicka. Random lightning strikes deal an additional <30> damage.";
        } else {
            s += " and <sec> to Magicka. Random lightning strikes deal an additional <30> damage.";
        }
        return s;
    }

    inline std::string BuildUnboundedFreezingDesc(float frostMult) {
        std::string s =
            "A freezing wind envelops the caster, knocking down nearby enemies and freezing them for <50> points of "
            "damage per second to Health";

        if (frostMult <= 1e-6f) {
            s += ".";
        } else if (std::fabs(frostMult - 1.0f) < 1e-3f) {
            s += " and Stamina.";
        } else {
            s += " and <sec> to Stamina.";
        }
        return s;
    }

    inline bool ci_contains(std::string_view hay, std::string_view needle) {
        if (needle.empty() || needle.size() > hay.size()) return false;
        for (size_t i = 0; i + needle.size() <= hay.size(); ++i) {
            bool ok = true;
            for (size_t j = 0; j < needle.size(); ++j) {
                auto a = static_cast<unsigned char>(hay[i + j]);
                auto b = static_cast<unsigned char>(needle[j]);
                if (std::tolower(a) != std::tolower(b)) {
                    ok = false;
                    break;
                }
            }
            if (ok) return true;
        }
        return false;
    }

    inline void TrimTrailingSpaces(std::string& s) {
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    }

    inline bool EndsWithDot(std::string_view s) {
        if (s.empty()) return false;
        char c = s.back();
        return c == '.' || c == '!' || c == '?';
    }

    inline bool IsFireDisabled(float fireMult) noexcept { return fireMult <= 1e-6f; }

    // Fire: remove the "extra damage" sentence when burning is off, add it when on.
    inline std::string BuildFireDesc(const RE::EffectSetting* m, const std::string& orig, float fireMult) {
        if (m->GetFormID() == kFireStormMgef) {
            return orig;
        }
        std::string cur = orig;
        TrimTrailingSpaces(cur);

        const bool hasExtra = ci_contains(cur, kExtraNeedle);

        if (IsFireDisabled(fireMult)) {
            if (!hasExtra) return orig;
            if (const size_t dot = cur.find('.'); dot != std::string::npos) {
                return cur.substr(0, dot + 1);
            }
            const size_t pos = cur.find(kExtraSentence);
            if (pos == std::string::npos) return orig;
            cur.erase(pos, std::strlen(kExtraSentence));
            TrimTrailingSpaces(cur);
            if (!EndsWithDot(cur)) cur += ".";
            return cur;
        }

        if (hasExtra) return orig;
        if (!EndsWithDot(cur) && !cur.empty()) cur += ".";
        cur += kExtraSentence;
        return cur;
    }

    inline bool IsCC_ElementalExplosion(RE::FormID id) noexcept {
        switch (id) {
            case 0xFE009846:
            case 0xFE009845:
            case 0xFE009844:
            case 0xFE009840:
                return true;
            default:
                return false;
        }
    }

    inline std::string BuildCC_ElementalExplosionDesc(float staminaMult, bool useHalfText) {
        std::string s = "An elemental explosion for <mag> points of magic damage";

        if (staminaMult <= 1e-6f) {
            s += ". Deals shock damage on impact. Benefits from perks affecting fire, shock and frost spell damage.";
            return s;
        }

        if (useHalfText) {
            s += " and half as much damage to stamina. ";
        } else {
            s += " and <sec> damage to stamina. ";
        }

        s += "Deals shock damage on impact. Benefits from perks affecting fire, shock and frost spell damage.";
        return s;
    }

    // True for every effect whose description the rule-based path rewrites.
    inline bool TouchedByRules(const RE::EffectSetting* m) {
        const auto fid = m->GetFormID();
        return IsCC_ElementalExplosion(fid) || fid == kUnboundedStormsMgef || fid == kUnboundedFreezingMgef ||
               Common::IsElementFrost(m) || Common::IsElementShock(m) || Common::IsElementFire(m);
    }

    // Element used for AI rewriting (data-model.md): frost first, then shock, then fire, matching
    // the rule-based order. A frost-slow effect counts as frost even without a frost resist.
    inline std::optional<rd::Element> ClassifyElement(const RE::EffectSetting* m) {
        if (Common::IsElementFrost(m) || Common::IsFrostSlow(m)) return rd::Element::Frost;
        if (Common::IsElementShock(m)) return rd::Element::Shock;
        if (Common::IsElementFire(m)) return rd::Element::Fire;
        return std::nullopt;
    }

    struct RuleResult {
        std::string text;  // raw game encoding
        bool fireTaper{false};
    };

    // The rule-based result for one effect, computed from its original text. nullopt when the
    // rules do not touch this effect.
    std::optional<RuleResult> RuleTextRaw(const RE::EffectSetting* m, const std::string& orig,
                                          const TextDes::ScaleSnapshot& sc) {
        const auto fid = m->GetFormID();

        if (IsCC_ElementalExplosion(fid)) {
            const bool keepHalf = std::fabs(sc.frostStamina - 1.0f) < 1e-3f;
            return RuleResult{BuildCC_ElementalExplosionDesc(sc.frostStamina, keepHalf), true};
        }
        if (fid == kUnboundedStormsMgef) return RuleResult{BuildUnboundedStormsDesc(sc.shockMagicka), false};
        if (fid == kUnboundedFreezingMgef) return RuleResult{BuildUnboundedFreezingDesc(sc.frostStamina), false};
        if (Common::IsElementFrost(m)) {
            const float mult = m->data.secondAVWeight * sc.frostStamina;
            return RuleResult{BuildDVME_Desc(m, orig, mult, true, sc), false};
        }
        if (Common::IsElementShock(m)) {
            const float mult = m->data.secondAVWeight * sc.shockMagicka;
            return RuleResult{BuildDVME_Desc(m, orig, mult, false, sc), false};
        }
        if (Common::IsElementFire(m)) return RuleResult{BuildFireDesc(m, orig, sc.fireBurning), true};
        return std::nullopt;
    }
}

TextDes::ScaleSnapshot TextDes::ScaleSnapshot::Current() {
    const auto& cfg = RDDM::GetScaling();
    ScaleSnapshot s;
    s.frostStamina = cfg.frostStamina.load(std::memory_order_relaxed);
    s.frostSlow = cfg.frostSlow.load(std::memory_order_relaxed);
    s.shockMagicka = cfg.shockMagicka.load(std::memory_order_relaxed);
    s.fireBurning = cfg.fireBurning.load(std::memory_order_relaxed);
    return s;
}

float TextDes::ScaleSnapshot::Of(rd::ScaledEffect e) const noexcept {
    switch (e) {
        case rd::ScaledEffect::StaminaDrain:
            return frostStamina;
        case rd::ScaledEffect::FrostSlow:
            return frostSlow;
        case rd::ScaledEffect::MagickaDrain:
            return shockMagicka;
        case rd::ScaledEffect::FireBurning:
            return fireBurning;
    }
    return 1.0f;
}

void TextDes::CaptureOriginals() {
    if (g_captured) return;
    auto* dh = RE::TESDataHandler::GetSingleton();
    if (!dh) return;
    g_captured = true;

    std::size_t skipped = 0;
    for (auto* m : dh->GetFormArray<RE::EffectSetting>()) {
        if (!m) continue;
        const auto element = ClassifyElement(m);
        if (!element && !TouchedByRules(m)) continue;

        std::string raw = CurrentDesc(m);
        g_originalRaw.emplace(m, raw);

        // CC Elemental Explosion mixes elements (its text drains Stamina whatever its resist is),
        // so the AI cannot know which clause belongs to which scale: it keeps its dedicated rules.
        if (!element || raw.empty() || IsCC_ElementalExplosion(m->GetFormID())) continue;
        auto key = RDDM_AI::MakeEffectKey(m);
        if (!key) {
            ++skipped;
            continue;
        }

        AffectedEffect e;
        e.key = std::move(*key);
        e.mgef = m;
        e.element = *element;
        e.removable = rd::RemovableFor(*element);
        e.originalText = RDDM_AI::GameToUtf8(raw, e.legacyEncoding);
        e.textHash = rd::Fnv1a64(e.originalText);
        g_affectedIndex.emplace(m, g_affected.size());
        g_affected.push_back(std::move(e));
    }
    spdlog::info("[RD] Captured {} original descriptions ({} affected, {} without a stable key).", g_originalRaw.size(),
                 g_affected.size(), skipped);
}

const std::vector<TextDes::AffectedEffect>& TextDes::Affected() { return g_affected; }

std::string TextDes::RuleText(const AffectedEffect& e, const ScaleSnapshot& s) {
    if (!e.mgef) return e.originalText;
    const auto it = g_originalRaw.find(e.mgef);
    if (it == g_originalRaw.end()) return e.originalText;
    const auto rule = RuleTextRaw(e.mgef, it->second, s);
    if (!rule) return e.originalText;
    bool legacy = false;
    return RDDM_AI::GameToUtf8(rule->text, legacy);
}

void TextDes::ApplyDVME_TextTemplates() {
    auto* dh = RE::TESDataHandler::GetSingleton();
    if (!dh) return;

    // Normally done at kDataLoaded; doing it here keeps the apply idempotent in any case.
    CaptureOriginals();

    const auto sc = ScaleSnapshot::Current();

    for (auto* m : dh->GetFormArray<RE::EffectSetting>()) {
        if (!m) continue;

        const auto orig = g_originalRaw.find(m);
        if (orig == g_originalRaw.end()) continue;

        const auto rule = RuleTextRaw(m, orig->second, sc);
        std::string text = rule ? rule->text : orig->second;

        if (const auto idx = g_affectedIndex.find(m); idx != g_affectedIndex.end()) {
            if (auto ai = AiDescriptions::SelectAiText(g_affected[idx->second], sc)) {
                text = std::move(*ai);
            }
        }

        if (!SameDesc(m, text)) {
            SetDesc(m, text);
        }
        if (rule && rule->fireTaper) {
            ApplyFireTaper(m, sc.fireBurning);
        }
    }
}

bool TextDes::TaperModified() { return !g_fireTaperOrig.empty(); }

float TextDes::OriginalTaperWeight(const RE::EffectSetting* m) {
    if (!m) return 0.0f;
    if (const auto it = g_fireTaperOrig.find(m->GetFormID()); it != g_fireTaperOrig.end() && it->second.initialized) {
        return it->second.weight;
    }
    return m->data.taperWeight;
}
