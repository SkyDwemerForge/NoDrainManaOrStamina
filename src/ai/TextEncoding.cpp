#include "ai/TextEncoding.h"

#include <windows.h>

#include "PCH.h"
#include "rd_shared/Utf8.h"

namespace RDDM_AI {
    namespace {
        std::wstring ToWide(std::string_view s, UINT cp) {
            if (s.empty()) return {};
            const int n = ::MultiByteToWideChar(cp, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
            if (n <= 0) return {};
            std::wstring w(static_cast<std::size_t>(n), L'\0');
            ::MultiByteToWideChar(cp, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
            return w;
        }

        std::string FromWide(std::wstring_view w, UINT cp) {
            if (w.empty()) return {};
            const int n =
                ::WideCharToMultiByte(cp, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
            if (n <= 0) return {};
            std::string s(static_cast<std::size_t>(n), '\0');
            ::WideCharToMultiByte(cp, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
            return s;
        }
    }

    std::string GameToUtf8(std::string_view raw, bool& legacy) {
        legacy = !rd::IsValidUtf8(raw);
        if (!legacy) return std::string(raw);
        return FromWide(ToWide(raw, CP_ACP), CP_UTF8);
    }

    std::string Utf8ToGame(std::string_view utf8, bool legacy) {
        if (!legacy) return std::string(utf8);
        return FromWide(ToWide(utf8, CP_UTF8), CP_ACP);
    }
}
