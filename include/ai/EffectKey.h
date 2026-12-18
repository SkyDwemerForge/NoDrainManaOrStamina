#pragma once

#include <optional>
#include <string>

namespace RE {
    class EffectSetting;
}

namespace RDDM_AI {

    // "<plugin lower-case>|<local id, 6 hex digits>", stable across load-order changes
    // (data-model.md EffectKey). nullopt for null, file-less or dynamic forms.
    std::optional<std::string> MakeEffectKey(const RE::EffectSetting* m);

    // sLanguage:General, upper-case; "ENGLISH" if absent.
    std::string GameLanguage();
}
