#pragma once

// FNV-1a 64 over UTF-8 bytes; cache key of a description (contracts/description-cache.md).

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace rd {

    constexpr std::uint64_t Fnv1a64(std::string_view s) noexcept {
        std::uint64_t h = 0xcbf29ce484222325ULL;
        for (const char c : s) {
            h ^= static_cast<std::uint8_t>(c);
            h *= 0x100000001b3ULL;
        }
        return h;
    }

    inline std::string ToHex16(std::uint64_t v) {
        constexpr char kDigits[] = "0123456789abcdef";
        std::string out(16, '0');
        for (int i = 15; i >= 0; --i) {
            out[static_cast<std::size_t>(i)] = kDigits[v & 0xF];
            v >>= 4;
        }
        return out;
    }

    inline std::optional<std::uint64_t> FromHex16(std::string_view s) {
        if (s.size() != 16) return std::nullopt;
        std::uint64_t v = 0;
        for (const char c : s) {
            v <<= 4;
            if (c >= '0' && c <= '9') {
                v |= static_cast<std::uint64_t>(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                v |= static_cast<std::uint64_t>(c - 'a' + 10);
            } else {
                return std::nullopt;
            }
        }
        return v;
    }
}
