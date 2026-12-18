#include "ai/EffectKey.h"

#include "PCH.h"

namespace RDDM_AI {

    std::optional<std::string> MakeEffectKey(const RE::EffectSetting* m) {
        if (!m) return std::nullopt;
        const auto fid = m->GetFormID();
        if ((fid >> 24) == 0xFF) return std::nullopt;  // dynamic form

        const auto* file = m->GetFile(0);
        if (!file) return std::nullopt;

        std::string name{file->GetFilename()};
        if (name.empty()) return std::nullopt;
        for (auto& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

        const std::uint32_t local = file->IsLight() ? (fid & 0x00000FFF) : (fid & 0x00FFFFFF);
        return fmt::format("{}|{:06x}", name, local);
    }

    std::string GameLanguage() {
        std::string lang = "ENGLISH";
        if (auto* ini = RE::INISettingCollection::GetSingleton()) {
            if (auto* setting = ini->GetSetting("sLanguage:General")) {
                if (const char* v = setting->GetString(); v && *v) lang = v;
            }
        }
        for (auto& c : lang) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        return lang;
    }
}
