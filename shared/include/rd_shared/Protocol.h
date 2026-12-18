#pragma once

// Plugin <-> worker JSON Lines protocol (contracts/worker-protocol.md; version 2 adds the retry
// fields and "progress", specs/002-validator-feedback-retry/contracts/worker-protocol-changes.md).

#include <cstdint>
#include <map>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "rd_shared/Validator.h"

namespace rd::proto {

    inline constexpr int kProtocolVersion = 2;

    enum class Status { accepted, unchanged, rejected };

    std::string_view ToString(Status s) noexcept;
    std::optional<Status> StatusFromString(std::string_view s) noexcept;

    // How a variant was rewritten: in its own language with its pack, or through English.
    enum class Path { direct, round_trip };

    std::string_view ToString(Path p) noexcept;
    std::optional<Path> PathFromString(std::string_view s) noexcept;

    // Outcome of the first path when a second one was tried.
    struct PathOutcome {
        Path path{Path::direct};
        int attempts{1};
        RejectReason reason{RejectReason::worker_error};
    };

    // One checked model answer (worker-local, eval report only).
    struct Attempt {
        Path path{Path::direct};
        std::string step;  // "rewrite" | "apply" (apply: round trip only)
        std::string kind;  // "first" | "chained" | "retry"
        std::string candidate;
        std::optional<Rejection> rejection;  // absent = accepted
    };

    struct VariantResult {
        Status status{Status::rejected};
        std::optional<std::string> text;
        std::optional<std::string> englishRewrite;
        std::optional<RejectReason> reason;
        std::int64_t ms{0};
        // Worker-local diagnostics only (eval report): the masked text the model produced for a
        // rejected variant. Never sent over the protocol.
        std::optional<std::string> candidate;
        // Path that produced the final status and the checked answers on it (>= 1; chained tries
        // count as the first). Absent for "unchanged" and for entries of older caches.
        std::optional<Path> path;
        std::optional<int> attempts;
        // The first path, when the second one was tried.
        std::optional<PathOutcome> previous;
        // Worker-local: every checked answer, in order. Never sent or cached.
        std::vector<Attempt> history;
    };

    struct JobMsg {
        std::int64_t id{0};
        std::string language;
        std::string text;
        std::vector<std::string> variants;
        std::optional<std::string> english;
    };

    struct ShutdownMsg {};

    struct HelloMsg {
        int protocol{kProtocolVersion};
        std::string modelId;
        std::string promptVersion;
        int threads{0};
    };

    struct ResultMsg {
        std::int64_t id{0};
        std::optional<std::string> english;
        std::map<std::string, VariantResult> variants;
    };

    enum class LogLevel { debug, info, warn, error };

    struct LogMsg {
        LogLevel level{LogLevel::info};
        std::string msg;
    };

    struct FatalMsg {
        std::string reason;
        std::string msg;
    };

    // Sent by the worker after every checked answer of a job: it is still working on it.
    struct ProgressMsg {
        std::int64_t id{0};
    };

    using AnyMsg = std::variant<JobMsg, ShutdownMsg, HelloMsg, ResultMsg, LogMsg, FatalMsg, ProgressMsg>;

    // JSON conversion of a variant result (also used by the description cache).
    nlohmann::json ToJson(const VariantResult& v);
    std::optional<VariantResult> VariantFromJson(const nlohmann::json& j) noexcept;

    // One line, '\n'-terminated. Invalid UTF-8 is replaced, never thrown.
    std::string ToLine(const JobMsg& m);
    std::string ToLine(const ShutdownMsg& m);
    std::string ToLine(const HelloMsg& m);
    std::string ToLine(const ResultMsg& m);
    std::string ToLine(const LogMsg& m);
    std::string ToLine(const FatalMsg& m);
    std::string ToLine(const ProgressMsg& m);

    // Never throws; nullopt for malformed input or an unknown type.
    std::optional<AnyMsg> ParseLine(std::string_view line) noexcept;

    // json::dump that never throws on invalid UTF-8.
    std::string DumpCompact(const nlohmann::json& j);
}
