#pragma once

// Starts RemoveDrainsLLM.exe and talks to it over JSON Lines (contracts/worker-protocol.md).
// Used only from the generation thread; never touches the engine.

#include <chrono>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include "ai/AiPack.h"
#include "rd_shared/Protocol.h"

namespace AiDescriptions {

    class WorkerClient {
    public:
        static constexpr std::uint64_t kMemoryLimitBytes = 2ULL * 1024 * 1024 * 1024;  // FR-008

        enum class NextStatus { message, timeout, eof };

        WorkerClient() = default;
        WorkerClient(const WorkerClient&) = delete;
        WorkerClient& operator=(const WorkerClient&) = delete;
        ~WorkerClient();

        // Starts the worker in a Job Object (2 GB, kill on close) at idle priority.
        bool Start(const RDDM_AI::AiPack& pack, int threads);

        // Writes one protocol line to the worker's stdin.
        bool Send(const std::string& line);

        // Waits for the next parsed message until `deadline`.
        NextStatus Next(rd::proto::AnyMsg& out, std::chrono::steady_clock::time_point deadline);

        // Sends shutdown, closes stdin, waits up to 5 s for exit, then terminates the job.
        void Shutdown();

        // Kills the worker immediately.
        void Terminate();

        // Exit code once the process has exited.
        [[nodiscard]] std::optional<unsigned long> ExitCode() const;

    private:
        void ReaderLoop();
        void CloseHandles();

        void* process_{nullptr};
        void* job_{nullptr};
        void* stdinWrite_{nullptr};
        void* stdoutRead_{nullptr};
        std::thread reader_;

        std::mutex mtx_;
        std::condition_variable cv_;
        std::deque<rd::proto::AnyMsg> queue_;
        bool eof_{false};
    };
}
