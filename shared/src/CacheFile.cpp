#include "rd_shared/CacheFile.h"

#include <nlohmann/json.hpp>

#include "rd_shared/Hash.h"
#include "rd_shared/Masking.h"
#include "rd_shared/Validator.h"

namespace rd {
    using nlohmann::json;

    namespace {
        constexpr int kSchemaVersion = 1;

        std::string_view ToString(Source s) noexcept { return s == Source::rules ? "rules" : "game"; }

        Source SourceFromString(std::string_view s) noexcept { return s == "rules" ? Source::rules : Source::game; }

        // nullopt: the entry is dropped. Bad variants are skipped and counted.
        std::optional<TextEntry> ParseEntry(const json& j, CacheKind kind, const LanguagePacks& packs,
                                            ParseReport& report) {
            TextEntry e;
            e.language = j.at("language").get<std::string>();
            const auto hash = FromHex16(j.at("textHash").get<std::string>());
            if (!hash) return std::nullopt;
            e.textHash = *hash;
            e.original = j.at("original").get<std::string>();
            if (Fnv1a64(e.original) != e.textHash) return std::nullopt;  // text edited or corrupted
            e.source = SourceFromString(j.value("source", std::string{"game"}));
            const auto removable = Parse(j.at("removable").get<std::string>());
            if (!removable) return std::nullopt;
            e.removable = *removable;
            if (const auto it = j.find("english"); it != j.end() && it->is_string()) e.english = it->get<std::string>();

            if (const auto it = j.find("variants"); it != j.end() && it->is_object()) {
                for (const auto& [key, val] : it->items()) {
                    const auto zero = Parse(key);
                    if (!zero || (*zero & ~e.removable) != 0) {
                        ++report.droppedVariants;
                        continue;
                    }
                    auto v = proto::VariantFromJson(val);
                    if (!v) {
                        ++report.droppedVariants;
                        continue;
                    }
                    if (kind == CacheKind::base && IsTransient(*v)) {
                        ++report.droppedVariants;  // a failed run, not an answer about the text
                        continue;
                    }
                    if (v->status == proto::Status::accepted &&
                        (!v->text || Revalidate(e, *zero, *v->text,
                                                v->englishRewrite ? std::optional<std::string_view>{*v->englishRewrite}
                                                                  : std::nullopt,
                                                packs))) {
                        ++report.droppedVariants;  // treated as missing: regenerated or rule-based
                        continue;
                    }
                    e.variants.emplace(*zero, std::move(*v));
                }
            }
            return e;
        }
    }

    bool IsTransient(const proto::VariantResult& v) noexcept {
        return v.status == proto::Status::rejected && v.reason &&
               (*v.reason == RejectReason::timeout || *v.reason == RejectReason::worker_error);
    }

    const TextEntry* BaseEntryFor(const CacheFile& base, std::string_view language, std::uint64_t hash,
                                  std::string_view original) {
        const auto it = base.entries.find(CacheFile::Key{std::string(language), hash});
        if (it == base.entries.end() || it->second.original != original) return nullptr;
        return &it->second;
    }

    const proto::VariantResult* Resolve(const TextEntry* local, const TextEntry* base, ZeroSet z) {
        if (local) {
            if (const auto it = local->variants.find(z); it != local->variants.end() && !IsTransient(it->second)) {
                return &it->second;
            }
        }
        if (base) {
            if (const auto it = base->variants.find(z); it != base->variants.end()) return &it->second;
        }
        return nullptr;
    }

    bool Settled(const TextEntry* local, const TextEntry* base, const CacheFile& baseFile, ZeroSet z,
                 std::string_view runningModel, std::string_view runningPrompt) {
        if (local) {
            if (const auto it = local->variants.find(z); it != local->variants.end() && !IsTransient(it->second)) {
                return true;
            }
        }
        if (!base) return false;
        const auto it = base->variants.find(z);
        if (it == base->variants.end()) return false;
        const auto& v = it->second;
        if (v.status == proto::Status::accepted || v.status == proto::Status::unchanged) return true;
        return !IsTransient(v) && baseFile.modelId == runningModel && baseFile.promptVersion == runningPrompt;
    }

    std::vector<ZeroSet> Unsettled(const TextEntry& session, const TextEntry* base, const CacheFile& baseFile,
                                   std::string_view runningModel, std::string_view runningPrompt) {
        std::vector<ZeroSet> out;
        for (const auto z : NonEmptySubsets(session.removable)) {
            if (!Settled(&session, base, baseFile, z, runningModel, runningPrompt)) out.push_back(z);
        }
        return out;
    }

    CacheFile BuildBase(const CacheFile& local, std::string_view currentModel, std::string_view currentPrompt,
                        const LanguagePacks& packs, BuildReport& report) {
        report = BuildReport{};
        CacheFile out;
        out.kind = CacheKind::base;
        out.modelId = std::string(currentModel);
        out.promptVersion = std::string(currentPrompt);

        const bool sameVersion = local.modelId == currentModel && local.promptVersion == currentPrompt;
        for (const auto& [key, e] : local.entries) {
            ++report.readTexts;
            report.readResults += e.variants.size();
            if (!sameVersion) {
                report.leftOutVersion += e.variants.size();
                continue;
            }
            TextEntry kept = e;
            kept.variants.clear();
            for (const auto& [zero, v] : e.variants) {
                if (IsTransient(v)) {
                    ++report.leftOutTransient;
                    continue;
                }
                if (v.status == proto::Status::accepted &&
                    (!v.text ||
                     Revalidate(e, zero, *v.text,
                                v.englishRewrite ? std::optional<std::string_view>{*v.englishRewrite} : std::nullopt,
                                packs))) {
                    ++report.leftOutInvalid;
                    continue;
                }
                kept.variants.emplace(zero, v);
            }
            if (kept.variants.empty()) continue;
            ++report.keptTexts;
            report.keptResults += kept.variants.size();
            ++report.keptTextsPerLanguage[kept.language];
            out.entries.emplace(key, std::move(kept));
        }
        return out;
    }

    std::vector<ZeroSet> TextEntry::MissingVariants() const {
        std::vector<ZeroSet> out;
        for (const auto z : NonEmptySubsets(removable)) {
            if (!variants.contains(z)) out.push_back(z);
        }
        return out;
    }

    TextEntry* CacheFile::Find(const std::string& language, std::uint64_t hash) {
        const auto it = entries.find(Key{language, hash});
        return it == entries.end() ? nullptr : &it->second;
    }

    const TextEntry* CacheFile::Find(const std::string& language, std::uint64_t hash) const {
        const auto it = entries.find(Key{language, hash});
        return it == entries.end() ? nullptr : &it->second;
    }

    TextEntry& CacheFile::Upsert(const std::string& language, std::uint64_t hash) {
        auto& e = entries[Key{language, hash}];
        e.language = language;
        e.textHash = hash;
        return e;
    }

    void CacheFile::DropAllVariants() {
        for (auto& [k, e] : entries) {
            e.variants.clear();
            e.english.reset();
        }
    }

    std::size_t CacheFile::VariantCount() const noexcept {
        std::size_t n = 0;
        for (const auto& [k, e] : entries) n += e.variants.size();
        return n;
    }

    std::optional<CacheFile> ParseCacheFile(std::string_view text, CacheKind expected, const LanguagePacks& packs,
                                            ParseReport& report) {
        report = ParseReport{};
        try {
            const json j = json::parse(text.begin(), text.end(), nullptr, false);
            if (j.is_discarded() || !j.is_object()) {
                report.outcome = ParseReport::Outcome::not_json;
                return std::nullopt;
            }
            if (!j.contains("schemaVersion") || !j["schemaVersion"].is_number_integer() ||
                j["schemaVersion"].get<int>() != kSchemaVersion) {
                report.outcome = ParseReport::Outcome::unknown_schema;
                return std::nullopt;
            }
            CacheKind kind = CacheKind::local;
            if (const auto it = j.find("kind"); it != j.end()) {
                if (it->is_string() && it->get<std::string>() == "base") {
                    kind = CacheKind::base;
                } else if (!(it->is_string() && it->get<std::string>() == "local")) {
                    report.outcome = ParseReport::Outcome::wrong_kind;
                    return std::nullopt;
                }
            }
            if (kind != expected) {
                report.outcome = ParseReport::Outcome::wrong_kind;
                return std::nullopt;
            }

            CacheFile file;
            file.kind = kind;
            file.modelId = j.value("modelId", std::string{});
            file.promptVersion = j.value("promptVersion", std::string{});

            if (const auto it = j.find("entries"); it != j.end() && it->is_array()) {
                for (const auto& ej : *it) {
                    try {
                        auto e = ParseEntry(ej, kind, packs, report);
                        if (!e) {
                            ++report.droppedEntries;
                            continue;
                        }
                        CacheFile::Key key{e->language, e->textHash};
                        file.entries.insert_or_assign(std::move(key), std::move(*e));
                    } catch (...) {
                        ++report.droppedEntries;
                    }
                }
            }
            if (kind == CacheKind::local) {
                if (const auto it = j.find("effects"); it != j.end() && it->is_object()) {
                    for (const auto& [k, v] : it->items()) {
                        if (!v.is_string()) continue;
                        if (const auto h = FromHex16(v.get<std::string>())) file.effects[k] = *h;
                    }
                }
            }
            return file;
        } catch (...) {
            report.outcome = ParseReport::Outcome::not_json;
            return std::nullopt;
        }
    }

    std::string ToJson(const CacheFile& file) {
        json entries = json::array();
        for (const auto& [key, e] : file.entries) {
            json variants = json::object();
            for (const auto& [zero, v] : e.variants) {
                variants[Serialize(zero)] = proto::ToJson(v);
            }
            json ej{{"language", e.language},
                    {"textHash", ToHex16(e.textHash)},
                    {"original", e.original},
                    {"source", ToString(e.source)},
                    {"removable", Serialize(e.removable)}};
            if (e.english) ej["english"] = *e.english;
            ej["variants"] = std::move(variants);
            entries.push_back(std::move(ej));
        }

        json root{{"schemaVersion", kSchemaVersion},
                  {"modelId", file.modelId},
                  {"promptVersion", file.promptVersion},
                  {"entries", std::move(entries)}};
        if (file.kind == CacheKind::base) {
            root["kind"] = "base";
        } else {
            json eff = json::object();
            for (const auto& [k, h] : file.effects) eff[k] = ToHex16(h);
            root["effects"] = std::move(eff);
        }
        return root.dump(2, ' ', false, json::error_handler_t::replace) + "\n";
    }

    std::optional<RejectReason> Revalidate(const TextEntry& entry, ZeroSet zero, std::string_view text,
                                           std::optional<std::string_view> englishRewrite, const LanguagePacks& packs) {
        const auto masked = Mask(entry.original);
        const auto candidate = MaskLike(text, masked.values);
        const auto* own = packs.Find(entry.language);
        if (!englishRewrite && own) {
            // Direct path: checked with the rules of the text's own language pack.
            return Validate(masked.text, candidate, std::nullopt, zero, *own);
        }
        const auto* english = packs.English();
        if (!english) return RejectReason::worker_error;
        if (!englishRewrite) return RejectReason::mirror_mismatch;  // round trip without its English pair
        // Round trip: keywords on the English rewrite, the direct check of the text's own pack
        // when it has one (a text that fell back from the direct path), then the
        // original-language edit must mirror the English one.
        if (!entry.english) return RejectReason::mirror_mismatch;
        if (const auto r = CheckRoundTrip(masked.text, candidate, MaskLike(*entry.english, masked.values),
                                          MaskLike(*englishRewrite, masked.values), zero, *english, own)) {
            return r->reason;
        }
        return std::nullopt;
    }
}
