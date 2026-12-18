#pragma once

#include <string_view>
#include <utility>

namespace rd {

    // True if `s` is well-formed UTF-8 (no overlong forms, no surrogates, max U+10FFFF).
    constexpr bool IsValidUtf8(std::string_view s) noexcept {
        std::size_t i = 0;
        while (i < s.size()) {
            const auto c = static_cast<unsigned char>(s[i]);
            std::size_t n = 0;
            unsigned cp = 0;
            if (c < 0x80) {
                ++i;
                continue;
            }
            if ((c & 0xE0) == 0xC0) {
                n = 1;
                cp = c & 0x1Fu;
            } else if ((c & 0xF0) == 0xE0) {
                n = 2;
                cp = c & 0x0Fu;
            } else if ((c & 0xF8) == 0xF0) {
                n = 3;
                cp = c & 0x07u;
            } else {
                return false;
            }
            if (i + n >= s.size()) return false;  // truncated sequence
            for (std::size_t k = 1; k <= n; ++k) {
                const auto cc = static_cast<unsigned char>(s[i + k]);
                if ((cc & 0xC0) != 0x80) return false;
                cp = (cp << 6) | (cc & 0x3Fu);
            }
            if ((n == 1 && cp < 0x80) || (n == 2 && cp < 0x800) || (n == 3 && cp < 0x10000)) return false;
            if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
            i += n + 1;
        }
        return true;
    }

    // Code point at s[i] and its length in bytes. A byte that does not start a well-formed
    // sequence is returned as a unit of its own.
    constexpr std::pair<char32_t, std::size_t> DecodeUtf8At(std::string_view s, std::size_t i) noexcept {
        const auto c = static_cast<unsigned char>(s[i]);
        std::size_t n = 0;
        char32_t cp = 0;
        if (c < 0x80) return {c, 1};
        if ((c & 0xE0) == 0xC0) {
            n = 1;
            cp = c & 0x1Fu;
        } else if ((c & 0xF0) == 0xE0) {
            n = 2;
            cp = c & 0x0Fu;
        } else if ((c & 0xF8) == 0xF0) {
            n = 3;
            cp = c & 0x07u;
        } else {
            return {c, 1};
        }
        if (i + n >= s.size()) return {c, 1};  // truncated sequence
        for (std::size_t k = 1; k <= n; ++k) {
            const auto cc = static_cast<unsigned char>(s[i + k]);
            if ((cc & 0xC0) != 0x80) return {c, 1};
            cp = (cp << 6) | (cc & 0x3Fu);
        }
        return {cp, n + 1};
    }

    // Punctuation and symbols outside ASCII (Latin-1 signs, general punctuation, CJK and
    // full-width punctuation): separators in "characters" tokenization and language detection.
    constexpr bool IsUnicodePunct(char32_t c) noexcept {
        return (c >= 0xA0 && c <= 0xBF) || c == 0xD7 || c == 0xF7 || (c >= 0x2000 && c <= 0x206F) ||
               (c >= 0x3000 && c <= 0x303F) || (c >= 0xFF01 && c <= 0xFF0F) || (c >= 0xFF1A && c <= 0xFF20) ||
               (c >= 0xFF3B && c <= 0xFF40) || (c >= 0xFF5B && c <= 0xFF65);
    }
}
