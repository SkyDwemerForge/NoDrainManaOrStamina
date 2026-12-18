#pragma once

// Replaces game value markers (<mag>, <dur>, <15>, ...) and literal numbers with placeholders
// {A}, {B}, ... so the model never sees or produces values (research.md R4).

#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace rd {

    struct Masked {
        std::string text;
        std::vector<std::string> values;  // values[i] is what placeholder i stands for
    };

    // Placeholder name for index i: A..Z, then AA, AB, ...
    std::string PlaceholderName(std::size_t i);

    Masked Mask(std::string_view text);

    // Masks `text` with the placeholders of an already masked original: each marker or number
    // equal to one of `values` (first unused occurrence) gets that value's placeholder. Unknown
    // markers get placeholders past the end of `values`; unknown numbers stay as digits, so the
    // validator reports them (placeholder_added / number_added).
    std::string MaskLike(std::string_view text, const std::vector<std::string>& values);

    // Restores placeholders. nullopt if the text contains a placeholder with no value.
    std::optional<std::string> Unmask(std::string_view masked, const std::vector<std::string>& values);

    // Every placeholder token in the text, e.g. {"{A}", "{B}"}.
    std::multiset<std::string> Placeholders(std::string_view masked);
}
