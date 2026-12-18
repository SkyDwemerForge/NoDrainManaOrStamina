#include "ScalingConfig.h"

#include <SimpleIni.h>

#include <string>

#include "PCH.h"
using namespace std::string_literals;

namespace {
    double _getD(CSimpleIniA& ini, const char* sec, const char* k, double defVal) {
        const char* v = ini.GetValue(sec, k, nullptr);
        if (!v) return defVal;
        char* end = nullptr;
        const double d = std::strtod(v, &end);
        return (end && *end == '\0') ? d : defVal;
    }

    // Integer value; anything that is not a whole number -> defVal.
    long _getL(CSimpleIniA& ini, const char* sec, const char* k, long defVal) {
        const char* v = ini.GetValue(sec, k, nullptr);
        if (!v || !*v) return defVal;
        char* end = nullptr;
        const long n = std::strtol(v, &end, 10);
        return (end && *end == '\0') ? n : defVal;
    }
}

namespace RDDM {
    const std::filesystem::path& _GetThisDllDir();

    std::filesystem::path ScalingConfig::IniPath() {
        const auto& base = RDDM::_GetThisDllDir();
        return base / "RemoveDrains.ini";
    }

    void ScalingConfig::Load() {
        CSimpleIniA ini;
        ini.SetUnicode();
        const auto path = IniPath();
        if (SI_Error rc = ini.LoadFile(path.string().c_str()); rc < 0) return;

        auto clamp = [](double v) { return (float)std::clamp(v, 0.0, 2.0); };
        frostSlow.store(clamp(_getD(ini, "Scales", "FrostSlow", 1.0)), std::memory_order_relaxed);
        frostStamina.store(clamp(_getD(ini, "Scales", "FrostStamina", 1.0)), std::memory_order_relaxed);
        shockMagicka.store(clamp(_getD(ini, "Scales", "ShockMagicka", 1.0)), std::memory_order_relaxed);
        fireBurning.store(clamp(_getD(ini, "Scales", "FireBurning", 1.0)), std::memory_order_relaxed);

        // Enabled: 0 or 1, anything else -> default (1). Threads: 0..8, out of range -> 0.
        const long enabled = _getL(ini, "AI", "Enabled", 1);
        aiEnabled.store(enabled != 0, std::memory_order_relaxed);
        const long threads = _getL(ini, "AI", "Threads", 0);
        aiThreads.store((threads >= 0 && threads <= kMaxAiThreads) ? static_cast<int>(threads) : 0,
                        std::memory_order_relaxed);

        // Balance: 0 = off; any other value or a missing key = on.
        balanceCosts.store(_getL(ini, "Costs", "Balance", 1) != 0, std::memory_order_relaxed);
    }

    void ScalingConfig::Save() const {
        CSimpleIniA ini;
        ini.SetUnicode();
        const auto path = IniPath();
        ini.LoadFile(path.string().c_str());

        ini.SetDoubleValue("Scales", "FrostSlow", frostSlow.load(std::memory_order_relaxed));
        ini.SetDoubleValue("Scales", "FrostStamina", frostStamina.load(std::memory_order_relaxed));
        ini.SetDoubleValue("Scales", "ShockMagicka", shockMagicka.load(std::memory_order_relaxed));
        ini.SetDoubleValue("Scales", "FireBurning", fireBurning.load(std::memory_order_relaxed));

        ini.SetLongValue("AI", "Enabled", aiEnabled.load(std::memory_order_relaxed) ? 1 : 0,
                         "; 1 = use AI-rewritten descriptions when the AI pack is installed; 0 = rule-based text only");
        ini.SetLongValue("AI", "Threads", std::clamp(aiThreads.load(std::memory_order_relaxed), 0, kMaxAiThreads),
                         "; Worker CPU threads; 0 = automatic (half the logical cores, clamped to 1..4)");

        ini.SetLongValue(
            "Costs", "Balance", balanceCosts.load(std::memory_order_relaxed) ? 1 : 0,
            "; 1 = adjust the Magicka cost of fire, frost and shock spells to the effect scales; 0 = vanilla "
            "costs");

        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        ini.SaveFile(path.string().c_str());
    }

    ScalingConfig& GetScaling() {
        static ScalingConfig g{};  // NOSONAR: Global config state
        return g;
    }
}
