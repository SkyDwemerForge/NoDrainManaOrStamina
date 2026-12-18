#include "ai/DescriptionCache.h"

#include <windows.h>

#include <fstream>

#include "PCH.h"
#include "rd_shared/Hash.h"
#include "rd_shared/Masking.h"
#include "rd_shared/Validator.h"

namespace AiDescriptions {
    using nlohmann::json;

    namespace {
        constexpr int kSchemaVersion = 1;

        std::string_view ToString(Source s) noexcept { return s == Source::rules ? "rules" : "game"; }

        Source SourceFromString(std::string_view s) noexcept { return s == "rules" ? Source::rules : Source::game; }

        std::optional<TextEntry> ParseEntry(const json& j, const rd::LanguagePacks& packs) {
            TextEntry e;
            e.language = j.at("language").get<std::string>();
            const auto hash = rd::FromHex16(j.at("textHash").get<std::string>());
            if (!hash) return std::nullopt;
            e.textHash = *hash;
            e.original = j.at("original").get<std::string>();
            if (rd::Fnv1a64(e.original) != e.textHash) return std::nullopt;  // text edited or corrupted
            e.source = SourceFromString(j.value("source", std::string{"game"}));
            const auto removable = rd::Parse(j.at("removable").get<std::string>());
            if (!removable) return std::nullopt;
            e.removable = *removable;
            if (const auto it = j.find("english"); it != j.end() && it->is_string()) e.english = it->get<std::string>();

            if (const auto it = j.find("variants"); it != j.end() && it->is_object()) {
                for (const auto& [key, val] : it->items()) {
                    const auto zero = rd::Parse(key);
                    if (!zero || (*zero & ~e.removable) != 0) continue;
                    auto v = rd::proto::VariantFromJson(val);
                    if (!v) continue;
                    if (v->status == rd::proto::Status::accepted &&
                        Revalidate(
                            e, *zero, *v->text,
                            v->englishRewrite ? std::optional<std::string_view>{*v->englishRewrite} : std::nullopt,
                            packs)) {
                        continue;  // treated as missing: regenerated
                    }
                    e.variants.emplace(*zero, std::move(*v));
                }
            }
            return e;
        }

        bool WriteAtomically(const std::filesystem::path& path, const std::string& data) {
            std::error_code ec;
            std::filesystem::create_directories(path.parent_path(), ec);
            auto tmp = path;
            tmp += L".tmp";
            {
                std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
                if (!out) return false;
                out.write(data.data(), static_cast<std::streamsize>(data.size()));
                if (!out) return false;
            }
            if (std::filesystem::exists(path, ec)) {
                if (::ReplaceFileW(path.c_str(), tmp.c_str(), nullptr, REPLACEFILE_IGNORE_MERGE_ERRORS, nullptr,
                                   nullptr)) {
                    return true;
                }
            }
            return ::MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
        }
    }

    std::vector<rd::ZeroSet> TextEntry::MissingVariants() const {
        std::vector<rd::ZeroSet> out;
        for (const auto z : rd::NonEmptySubsets(removable)) {
            if (!variants.contains(z)) out.push_back(z);
        }
        return out;
    }

    std::optional<rd::RejectReason> Revalidate(const TextEntry& entry, rd::ZeroSet zero, std::string_view text,
                                               std::optional<std::string_view> englishRewrite,
                                               const rd::LanguagePacks& packs) {
        const auto masked = rd::Mask(entry.original);
        const auto candidate = rd::MaskLike(text, masked.values);
        const auto* own = packs.Find(entry.language);
        if (!englishRewrite && own) {
            // Direct path: checked with the rules of the text's own language pack.
            return rd::Validate(masked.text, candidate, std::nullopt, zero, *own);
        }
        const auto* english = packs.English();
        if (!english) return rd::RejectReason::worker_error;
        if (!englishRewrite) return rd::RejectReason::mirror_mismatch;  // round trip without its English pair
        // Round trip: keywords on the English rewrite, the direct check of the text's own pack
        // when it has one (a text that fell back from the direct path), then the
        // original-language edit must mirror the English one.
        if (!entry.english) return rd::RejectReason::mirror_mismatch;
        if (const auto r = rd::CheckRoundTrip(masked.text, candidate, rd::MaskLike(*entry.english, masked.values),
                                              rd::MaskLike(*englishRewrite, masked.values), zero, *english, own)) {
            return r->reason;
        }
        return std::nullopt;
    }

    void DescriptionCache::Load(const std::filesystem::path& path, std::string_view expectedModelId,
                                std::string_view expectedPromptVersion, const rd::LanguagePacks& packs) {
        entries_.clear();
        modelId_.clear();
        promptVersion_.clear();
        try {
            std::error_code ec;
            if (!std::filesystem::exists(path, ec)) return;
            std::ifstream in(path, std::ios::binary);
            if (!in) return;
            const json j = json::parse(in, nullptr, false);
            if (j.is_discarded() || !j.is_object()) {
                spdlog::warn("[RD][AI] descriptions.json is not valid JSON; ignored and rebuilt.");
                return;
            }
            if (j.value("schemaVersion", 0) != kSchemaVersion) {
                spdlog::warn("[RD][AI] descriptions.json has an unknown schemaVersion; ignored and rebuilt.");
                return;
            }
            modelId_ = j.value("modelId", std::string{});
            promptVersion_ = j.value("promptVersion", std::string{});

            std::size_t dropped = 0;
            if (const auto it = j.find("entries"); it != j.end() && it->is_array()) {
                for (const auto& ej : *it) {
                    try {
                        auto e = ParseEntry(ej, packs);
                        if (!e) {
                            ++dropped;
                            continue;
                        }
                        Key key{e->language, e->textHash};
                        entries_.insert_or_assign(std::move(key), std::move(*e));
                    } catch (...) {
                        ++dropped;
                    }
                }
            }
            if (dropped) spdlog::warn("[RD][AI] descriptions.json: {} malformed entries ignored.", dropped);

            const bool modelChanged = !expectedModelId.empty() && modelId_ != expectedModelId;
            const bool promptChanged = !expectedPromptVersion.empty() && promptVersion_ != expectedPromptVersion;
            if (modelChanged || promptChanged) {
                if (!modelId_.empty()) {
                    spdlog::info("[RD][AI] Model or prompt version changed; cached rewrites discarded.");
                }
                DropAllVariants();
                modelId_ = std::string(expectedModelId);
                promptVersion_ = std::string(expectedPromptVersion);
            }
        } catch (...) {
            entries_.clear();
            spdlog::warn("[RD][AI] descriptions.json could not be read; ignored and rebuilt.");
        }
    }

    bool DescriptionCache::Save(const std::filesystem::path& path,
                                const std::map<std::string, std::uint64_t>& effects) const {
        try {
            json entries = json::array();
            for (const auto& [key, e] : entries_) {
                json variants = json::object();
                for (const auto& [zero, v] : e.variants) {
                    variants[rd::Serialize(zero)] = rd::proto::ToJson(v);
                }
                json ej{{"language", e.language},
                        {"textHash", rd::ToHex16(e.textHash)},
                        {"original", e.original},
                        {"source", ToString(e.source)},
                        {"removable", rd::Serialize(e.removable)}};
                if (e.english) ej["english"] = *e.english;
                ej["variants"] = std::move(variants);
                entries.push_back(std::move(ej));
            }
            json eff = json::object();
            for (const auto& [k, h] : effects) eff[k] = rd::ToHex16(h);

            const json root{{"schemaVersion", kSchemaVersion},
                            {"modelId", modelId_},
                            {"promptVersion", promptVersion_},
                            {"entries", std::move(entries)},
                            {"effects", std::move(eff)}};
            const auto text = root.dump(2, ' ', false, json::error_handler_t::replace) + "\n";
            if (!WriteAtomically(path, text)) {
                spdlog::error("[RD][AI] Could not write {}.", path.string());
                return false;
            }
            return true;
        } catch (const std::exception& ex) {
            spdlog::error("[RD][AI] Could not save descriptions.json: {}", ex.what());
            return false;
        } catch (...) {
            return false;
        }
    }

    TextEntry* DescriptionCache::Find(const std::string& language, std::uint64_t hash) {
        const auto it = entries_.find(Key{language, hash});
        return it == entries_.end() ? nullptr : &it->second;
    }

    const TextEntry* DescriptionCache::Find(const std::string& language, std::uint64_t hash) const {
        const auto it = entries_.find(Key{language, hash});
        return it == entries_.end() ? nullptr : &it->second;
    }

    TextEntry& DescriptionCache::Upsert(const std::string& language, std::uint64_t hash) {
        auto& e = entries_[Key{language, hash}];
        e.language = language;
        e.textHash = hash;
        return e;
    }

    void DescriptionCache::DropAllVariants() {
        for (auto& [k, e] : entries_) {
            e.variants.clear();
            e.english.reset();
        }
    }

    void DescriptionCache::SetHeader(std::string modelId, std::string promptVersion) {
        modelId_ = std::move(modelId);
        promptVersion_ = std::move(promptVersion);
    }
}
