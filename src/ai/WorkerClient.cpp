#include "ai/WorkerClient.h"

#include <windows.h>

#include "PCH.h"

namespace AiDescriptions {
    namespace {
        HANDLE H(void* p) { return static_cast<HANDLE>(p); }

        void CloseIf(void*& h) {
            if (h && h != INVALID_HANDLE_VALUE) ::CloseHandle(H(h));
            h = nullptr;
        }

        std::wstring Quote(const std::wstring& s) { return L"\"" + s + L"\""; }
    }

    WorkerClient::~WorkerClient() {
        Terminate();
        if (reader_.joinable()) reader_.join();
        CloseHandles();
    }

    bool WorkerClient::Start(const RDDM_AI::AiPack& pack, int threads) {
        SECURITY_ATTRIBUTES sa{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
        HANDLE childStdinRead = nullptr;
        HANDLE parentStdinWrite = nullptr;
        HANDLE parentStdoutRead = nullptr;
        HANDLE childStdoutWrite = nullptr;
        HANDLE nul = INVALID_HANDLE_VALUE;
        LPPROC_THREAD_ATTRIBUTE_LIST attrs = nullptr;
        std::vector<char> attrBuf;
        bool ok = false;

        do {
            if (!::CreatePipe(&childStdinRead, &parentStdinWrite, &sa, 0)) break;
            if (!::CreatePipe(&parentStdoutRead, &childStdoutWrite, &sa, 0)) break;
            // The parent's ends must not be inherited, or the pipes never report EOF.
            ::SetHandleInformation(parentStdinWrite, HANDLE_FLAG_INHERIT, 0);
            ::SetHandleInformation(parentStdoutRead, HANDLE_FLAG_INHERIT, 0);
            nul = ::CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0,
                                nullptr);
            if (nul == INVALID_HANDLE_VALUE) break;

            // Inherit only these three handles, not every inheritable handle of the game.
            SIZE_T size = 0;
            ::InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
            attrBuf.resize(size);
            attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrBuf.data());
            if (!::InitializeProcThreadAttributeList(attrs, 1, 0, &size)) {
                attrs = nullptr;
                break;
            }
            HANDLE inherit[3] = {childStdinRead, childStdoutWrite, nul};
            if (!::UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit, sizeof(inherit),
                                             nullptr, nullptr)) {
                break;
            }

            STARTUPINFOEXW si{};
            si.StartupInfo.cb = sizeof(si);
            si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
            si.StartupInfo.hStdInput = childStdinRead;
            si.StartupInfo.hStdOutput = childStdoutWrite;
            si.StartupInfo.hStdError = nul;
            si.lpAttributeList = attrs;

            std::wstring cmd = Quote(pack.exe.wstring()) + L" --serve --manifest " + Quote(pack.manifest.wstring()) +
                               L" --threads " + std::to_wstring(threads);

            PROCESS_INFORMATION pi{};
            if (!::CreateProcessW(
                    pack.exe.c_str(), cmd.data(), nullptr, nullptr, TRUE,
                    CREATE_NO_WINDOW | CREATE_SUSPENDED | IDLE_PRIORITY_CLASS | EXTENDED_STARTUPINFO_PRESENT, nullptr,
                    pack.dir.c_str(), &si.StartupInfo, &pi)) {
                spdlog::error("[RD][AI] Could not start the worker (error {}).", ::GetLastError());
                break;
            }
            process_ = pi.hProcess;

            job_ = ::CreateJobObjectW(nullptr, nullptr);
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
            limits.BasicLimitInformation.LimitFlags =
                JOB_OBJECT_LIMIT_PROCESS_MEMORY | JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            limits.ProcessMemoryLimit = static_cast<SIZE_T>(kMemoryLimitBytes);
            if (!job_ ||
                !::SetInformationJobObject(H(job_), JobObjectExtendedLimitInformation, &limits, sizeof(limits)) ||
                !::AssignProcessToJobObject(H(job_), pi.hProcess)) {
                spdlog::error("[RD][AI] Could not place the worker in a job object (error {}).", ::GetLastError());
                ::TerminateProcess(pi.hProcess, 1);
                ::CloseHandle(pi.hThread);
                break;
            }
            ::ResumeThread(pi.hThread);
            ::CloseHandle(pi.hThread);

            stdinWrite_ = parentStdinWrite;
            stdoutRead_ = parentStdoutRead;
            parentStdinWrite = nullptr;
            parentStdoutRead = nullptr;
            ok = true;
        } while (false);

        if (attrs) ::DeleteProcThreadAttributeList(attrs);
        // The child's ends belong to the child now.
        if (childStdinRead) ::CloseHandle(childStdinRead);
        if (childStdoutWrite) ::CloseHandle(childStdoutWrite);
        if (nul != INVALID_HANDLE_VALUE) ::CloseHandle(nul);
        if (parentStdinWrite) ::CloseHandle(parentStdinWrite);
        if (parentStdoutRead) ::CloseHandle(parentStdoutRead);

        if (!ok) {
            CloseHandles();
            return false;
        }
        reader_ = std::thread([this] { ReaderLoop(); });
        return true;
    }

    void WorkerClient::ReaderLoop() {
        std::string pending;
        char buf[4096];
        try {
            for (;;) {
                DWORD n = 0;
                if (!::ReadFile(H(stdoutRead_), buf, sizeof(buf), &n, nullptr) || n == 0) break;
                pending.append(buf, n);
                std::size_t nl;
                while ((nl = pending.find('\n')) != std::string::npos) {
                    const std::string line = pending.substr(0, nl);
                    pending.erase(0, nl + 1);
                    if (auto msg = rd::proto::ParseLine(line)) {
                        std::lock_guard lk(mtx_);
                        queue_.push_back(std::move(*msg));
                        cv_.notify_all();
                    }
                }
            }
        } catch (...) {
        }
        std::lock_guard lk(mtx_);
        eof_ = true;
        cv_.notify_all();
    }

    bool WorkerClient::Send(const std::string& line) {
        if (!stdinWrite_) return false;
        DWORD written = 0;
        return ::WriteFile(H(stdinWrite_), line.data(), static_cast<DWORD>(line.size()), &written, nullptr) &&
               written == line.size();
    }

    WorkerClient::NextStatus WorkerClient::Next(rd::proto::AnyMsg& out,
                                                std::chrono::steady_clock::time_point deadline) {
        std::unique_lock lk(mtx_);
        if (!cv_.wait_until(lk, deadline, [this] { return !queue_.empty() || eof_; })) return NextStatus::timeout;
        if (!queue_.empty()) {
            out = std::move(queue_.front());
            queue_.pop_front();
            return NextStatus::message;
        }
        return NextStatus::eof;
    }

    void WorkerClient::Shutdown() {
        if (!process_) return;
        Send(rd::proto::ToLine(rd::proto::ShutdownMsg{}));
        CloseIf(stdinWrite_);
        if (::WaitForSingleObject(H(process_), 5000) != WAIT_OBJECT_0) {
            Terminate();
        }
    }

    void WorkerClient::Terminate() {
        CloseIf(stdinWrite_);
        if (job_) ::TerminateJobObject(H(job_), 1);
        if (process_) ::WaitForSingleObject(H(process_), 2000);
    }

    std::optional<unsigned long> WorkerClient::ExitCode() const {
        if (!process_) return std::nullopt;
        DWORD code = 0;
        if (!::GetExitCodeProcess(H(process_), &code) || code == STILL_ACTIVE) return std::nullopt;
        return code;
    }

    void WorkerClient::CloseHandles() {
        CloseIf(stdinWrite_);
        CloseIf(stdoutRead_);
        CloseIf(process_);
        CloseIf(job_);
    }
}
