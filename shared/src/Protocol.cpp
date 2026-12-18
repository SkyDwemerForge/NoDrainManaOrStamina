#include "rd_shared/Protocol.h"

namespace rd::proto {
    using nlohmann::json;

    namespace {
        constexpr std::string_view kLevels[] = {"debug", "info", "warn", "error"};

        std::string_view ToString(LogLevel l) noexcept {
            const auto i = static_cast<std::size_t>(l);
            return i < std::size(kLevels) ? kLevels[i] : std::string_view{"info"};
        }

        std::optional<LogLevel> LevelFromString(std::string_view s) noexcept {
            for (std::size_t i = 0; i < std::size(kLevels); ++i) {
                if (kLevels[i] == s) return static_cast<LogLevel>(i);
            }
            return std::nullopt;
        }

        std::optional<std::string> OptString(const json& j, const char* key) {
            const auto it = j.find(key);
            if (it == j.end() || it->is_null()) return std::nullopt;
            if (!it->is_string()) throw json::type_error::create(302, "expected string", &j);
            return it->get<std::string>();
        }

        json OptJson(const std::optional<std::string>& s) { return s ? json(*s) : json(nullptr); }

        std::optional<Path> OptPath(const json& j, const char* key) {
            const auto it = j.find(key);
            if (it == j.end() || !it->is_string()) return std::nullopt;
            return PathFromString(it->get<std::string>());
        }

        std::optional<int> OptAttempts(const json& j, const char* key) {
            const auto it = j.find(key);
            if (it == j.end() || !it->is_number_integer()) return std::nullopt;
            const auto n = it->get<std::int64_t>();
            if (n < 1 || n > 1000) return std::nullopt;
            return static_cast<int>(n);
        }

        std::string Line(const json& j) { return DumpCompact(j) + '\n'; }

        JobMsg ParseJob(const json& j) {
            JobMsg m;
            m.id = j.at("id").get<std::int64_t>();
            m.language = j.at("language").get<std::string>();
            m.text = j.at("text").get<std::string>();
            m.variants = j.at("variants").get<std::vector<std::string>>();
            m.english = OptString(j, "english");
            return m;
        }

        HelloMsg ParseHello(const json& j) {
            HelloMsg m;
            m.protocol = j.at("protocol").get<int>();
            m.modelId = j.at("modelId").get<std::string>();
            m.promptVersion = j.at("promptVersion").get<std::string>();
            m.threads = j.value("threads", 0);
            return m;
        }

        std::optional<ResultMsg> ParseResult(const json& j) {
            ResultMsg m;
            m.id = j.at("id").get<std::int64_t>();
            m.english = OptString(j, "english");
            for (const auto& [key, val] : j.at("variants").items()) {
                auto v = VariantFromJson(val);
                if (!v) return std::nullopt;
                m.variants.emplace(key, std::move(*v));
            }
            return m;
        }
    }

    std::string_view ToString(Status s) noexcept {
        switch (s) {
            case Status::accepted:
                return "accepted";
            case Status::unchanged:
                return "unchanged";
            case Status::rejected:
                return "rejected";
        }
        return "rejected";
    }

    std::optional<Status> StatusFromString(std::string_view s) noexcept {
        if (s == "accepted") return Status::accepted;
        if (s == "unchanged") return Status::unchanged;
        if (s == "rejected") return Status::rejected;
        return std::nullopt;
    }

    std::string_view ToString(Path p) noexcept { return p == Path::round_trip ? "round_trip" : "direct"; }

    std::optional<Path> PathFromString(std::string_view s) noexcept {
        if (s == "direct") return Path::direct;
        if (s == "round_trip") return Path::round_trip;
        return std::nullopt;
    }

    std::string DumpCompact(const json& j) { return j.dump(-1, ' ', false, json::error_handler_t::replace); }

    json ToJson(const VariantResult& v) {
        json j;
        j["status"] = ToString(v.status);
        if (v.text) j["text"] = *v.text;
        if (v.englishRewrite) j["englishRewrite"] = *v.englishRewrite;
        if (v.reason) j["reason"] = rd::ToString(*v.reason);
        if (v.path) j["path"] = ToString(*v.path);
        if (v.attempts) j["attempts"] = *v.attempts;
        if (v.previous) {
            j["previous"] = {{"path", ToString(v.previous->path)},
                             {"attempts", v.previous->attempts},
                             {"reason", rd::ToString(v.previous->reason)}};
        }
        j["ms"] = v.ms;
        return j;
    }

    std::optional<VariantResult> VariantFromJson(const json& j) noexcept {
        try {
            if (!j.is_object()) return std::nullopt;
            VariantResult v;
            const auto status = StatusFromString(j.at("status").get<std::string>());
            if (!status) return std::nullopt;
            v.status = *status;
            v.text = OptString(j, "text");
            v.englishRewrite = OptString(j, "englishRewrite");
            if (const auto r = OptString(j, "reason")) {
                v.reason = RejectReasonFromString(*r);
                if (!v.reason) return std::nullopt;
            }
            v.ms = j.value("ms", std::int64_t{0});
            // Retry fields (protocol 2): optional; an invalid value is dropped, never fatal.
            v.path = OptPath(j, "path");
            v.attempts = OptAttempts(j, "attempts");
            if (const auto prev = j.find("previous"); prev != j.end() && prev->is_object()) {
                const auto path = OptPath(*prev, "path");
                const auto attempts = OptAttempts(*prev, "attempts");
                const auto reason = prev->contains("reason") && (*prev)["reason"].is_string()
                                        ? RejectReasonFromString((*prev)["reason"].get<std::string>())
                                        : std::nullopt;
                if (path && attempts && reason) v.previous = PathOutcome{*path, *attempts, *reason};
            }
            if (v.status == Status::accepted && !v.text) return std::nullopt;
            if (v.status == Status::rejected && !v.reason) return std::nullopt;
            return v;
        } catch (...) {
            return std::nullopt;
        }
    }

    std::string ToLine(const JobMsg& m) {
        json variants = json::array();
        for (const auto& v : m.variants) variants.push_back(v);
        return Line(json{{"type", "job"},
                         {"id", m.id},
                         {"language", m.language},
                         {"text", m.text},
                         {"variants", std::move(variants)},
                         {"english", OptJson(m.english)}});
    }

    std::string ToLine(const ShutdownMsg&) { return Line(json{{"type", "shutdown"}}); }

    std::string ToLine(const HelloMsg& m) {
        return Line(json{{"type", "hello"},
                         {"protocol", m.protocol},
                         {"modelId", m.modelId},
                         {"promptVersion", m.promptVersion},
                         {"threads", m.threads}});
    }

    std::string ToLine(const ResultMsg& m) {
        json variants = json::object();
        for (const auto& [k, v] : m.variants) variants[k] = ToJson(v);
        json j{{"type", "result"}, {"id", m.id}, {"variants", std::move(variants)}};
        if (m.english) j["english"] = *m.english;
        return Line(j);
    }

    std::string ToLine(const LogMsg& m) {
        return Line(json{{"type", "log"}, {"level", ToString(m.level)}, {"msg", m.msg}});
    }

    std::string ToLine(const FatalMsg& m) {
        return Line(json{{"type", "fatal"}, {"reason", m.reason}, {"msg", m.msg}});
    }

    std::string ToLine(const ProgressMsg& m) { return Line(json{{"type", "progress"}, {"id", m.id}}); }

    std::optional<AnyMsg> ParseLine(std::string_view line) noexcept {
        try {
            while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.remove_suffix(1);
            const json j = json::parse(line);
            if (!j.is_object()) return std::nullopt;
            const auto type = j.at("type").get<std::string>();
            if (type == "job") return ParseJob(j);
            if (type == "shutdown") return ShutdownMsg{};
            if (type == "hello") return ParseHello(j);
            if (type == "result") {
                if (auto r = ParseResult(j)) return std::move(*r);
                return std::nullopt;
            }
            if (type == "log") {
                const auto level = LevelFromString(j.at("level").get<std::string>());
                if (!level) return std::nullopt;
                return LogMsg{*level, j.at("msg").get<std::string>()};
            }
            if (type == "progress") return ProgressMsg{j.at("id").get<std::int64_t>()};
            if (type == "fatal") {
                return FatalMsg{j.at("reason").get<std::string>(), j.value("msg", std::string{})};
            }
            return std::nullopt;
        } catch (...) {
            return std::nullopt;
        }
    }
}
