#include "rd_shared/Masking.h"

namespace rd {
    namespace {
        constexpr std::size_t kMaxMarkerLen = 48;

        bool IsDigit(char c) { return c >= '0' && c <= '9'; }
        bool IsUpper(char c) { return c >= 'A' && c <= 'Z'; }

        // Length of a <...> marker starting at s[0] == '<', or 0 if it is not one.
        std::size_t MarkerLength(std::string_view s) {
            const auto close = s.find('>', 1);
            if (close == std::string_view::npos || close == 1 || close > kMaxMarkerLen) return 0;
            if (s.substr(1, close - 1).find('<') != std::string_view::npos) return 0;
            return close + 1;
        }

        // Length of a number \d+([.,]\d+)? starting at s[0], or 0.
        std::size_t NumberLength(std::string_view s) {
            std::size_t i = 0;
            while (i < s.size() && IsDigit(s[i])) ++i;
            if (i == 0) return 0;
            if (i + 1 < s.size() && (s[i] == '.' || s[i] == ',') && IsDigit(s[i + 1])) {
                ++i;
                while (i < s.size() && IsDigit(s[i])) ++i;
            }
            return i;
        }

        // Index of a placeholder name ("A" -> 0, "AA" -> 26), or nullopt.
        std::optional<std::size_t> PlaceholderIndex(std::string_view name) {
            if (name.size() == 1 && IsUpper(name[0])) return static_cast<std::size_t>(name[0] - 'A');
            if (name.size() == 2 && IsUpper(name[0]) && IsUpper(name[1])) {
                return static_cast<std::size_t>((name[0] - 'A' + 1) * 26 + (name[1] - 'A'));
            }
            return std::nullopt;
        }

        // Length of a {X} / {XY} token starting at s[0] == '{', or 0.
        std::size_t TokenLength(std::string_view s) {
            const auto close = s.find('}');
            if (close == std::string_view::npos || close < 2 || close > 3) return 0;
            return PlaceholderIndex(s.substr(1, close - 1)) ? close + 1 : 0;
        }
    }

    std::string PlaceholderName(std::size_t i) {
        if (i < 26) return std::string(1, static_cast<char>('A' + i));
        const std::size_t hi = i / 26 - 1;
        const std::size_t lo = i % 26;
        return std::string{static_cast<char>('A' + hi), static_cast<char>('A' + lo)};
    }

    Masked Mask(std::string_view text) {
        Masked out;
        out.text.reserve(text.size());
        std::size_t i = 0;
        while (i < text.size()) {
            std::size_t len = 0;
            if (text[i] == '<') {
                len = MarkerLength(text.substr(i));
            } else if (IsDigit(text[i])) {
                len = NumberLength(text.substr(i));
            }
            if (len == 0) {
                out.text += text[i++];
                continue;
            }
            out.text += '{';
            out.text += PlaceholderName(out.values.size());
            out.text += '}';
            out.values.emplace_back(text.substr(i, len));
            i += len;
        }
        return out;
    }

    std::string MaskLike(std::string_view text, const std::vector<std::string>& values) {
        std::vector<bool> used(values.size(), false);
        std::size_t extra = values.size();
        std::string out;
        out.reserve(text.size());
        std::size_t i = 0;
        while (i < text.size()) {
            std::size_t len = 0;
            const bool marker = text[i] == '<';
            if (marker) {
                len = MarkerLength(text.substr(i));
            } else if (IsDigit(text[i])) {
                len = NumberLength(text.substr(i));
            }
            if (len == 0) {
                out += text[i++];
                continue;
            }
            const auto value = text.substr(i, len);
            std::optional<std::size_t> idx;
            for (std::size_t k = 0; k < values.size(); ++k) {
                if (!used[k] && values[k] == value) {
                    idx = k;
                    break;
                }
            }
            if (idx) {
                used[*idx] = true;
                out += '{' + PlaceholderName(*idx) + '}';
            } else if (marker) {
                out += '{' + PlaceholderName(extra++) + '}';
            } else {
                out += value;
            }
            i += len;
        }
        return out;
    }

    std::optional<std::string> Unmask(std::string_view masked, const std::vector<std::string>& values) {
        std::string out;
        out.reserve(masked.size() + 16);
        std::size_t i = 0;
        while (i < masked.size()) {
            if (masked[i] == '{') {
                if (const auto len = TokenLength(masked.substr(i)); len != 0) {
                    const auto idx = PlaceholderIndex(masked.substr(i + 1, len - 2));
                    if (!idx || *idx >= values.size()) return std::nullopt;
                    out += values[*idx];
                    i += len;
                    continue;
                }
            }
            out += masked[i++];
        }
        return out;
    }

    std::multiset<std::string> Placeholders(std::string_view masked) {
        std::multiset<std::string> out;
        for (std::size_t i = 0; i < masked.size(); ++i) {
            if (masked[i] != '{') continue;
            if (const auto len = TokenLength(masked.substr(i)); len != 0) {
                out.emplace(masked.substr(i, len));
                i += len - 1;
            }
        }
        return out;
    }
}
