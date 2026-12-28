#include "Tailcat.h"
#include <chrono>
#include <utility>

namespace tv {
Tailcat::Tailcat() : job_(CreateJobObjectW(nullptr, nullptr)) {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job_, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
}

Tailcat::~Tailcat() {
    stop();
    CloseHandle(job_);
}

void Tailcat::start(const std::wstring& exe, int port, const std::string& secret, const std::string& key) {
    stop();
    set(State::Starting);
    ended_.clear();
    thread_ = std::jthread([=, this](std::stop_token stop) { run(stop, exe, std::to_string(port) + ' ' + secret + ' ', key); });
}

void Tailcat::end(const std::string& reason) {
    std::lock_guard lock(mutex_);
    ended_ = reason + '\n';
    DWORD n = 0;
    if (input_) WriteFile(input_, ended_.data(), DWORD(ended_.size()), &n, nullptr);
}

void Tailcat::stop() {
    if (!thread_.joinable()) return;
    thread_.request_stop();
    {
        std::lock_guard lock(launch_);
        TerminateJobObject(job_, 0);
    }
    thread_.join();
}

Tailcat::Status Tailcat::status() const {
    std::lock_guard lock(mutex_);
    return status_;
}

void Tailcat::set(State state, std::string text, DWORD winError) {
    std::lock_guard lock(mutex_);
    status_ = {state, std::move(text), winError};
}

DWORD Tailcat::launch(std::stop_token stop, std::wstring exe, HANDLE& input, HANDLE& output) {
    std::lock_guard lock(launch_);
    if (stop.stop_requested()) return ERROR_CANCELLED;
    SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
    HANDLE ends[2]{}; // the helper's
    if (!CreatePipe(&ends[0], &input, &inherit, 0)) return GetLastError();
    if (!CreatePipe(&output, &ends[1], &inherit, 0)) {
        const DWORD error = GetLastError();
        CloseHandle(ends[0]);
        CloseHandle(input);
        return error;
    }
    DWORD64 windowsDllsFirst = PROCESS_CREATION_MITIGATION_POLICY_IMAGE_LOAD_PREFER_SYSTEM32_ALWAYS_ON; // others can write next to the helper
    alignas(void*) char buffer[256];
    const auto attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(buffer);
    SIZE_T size = sizeof(buffer);
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = ends[0];
    startup.StartupInfo.hStdOutput = ends[1];
    startup.lpAttributeList = attributes;
    PROCESS_INFORMATION process{};
    std::wstring command = L'"' + exe + L'"';
    DWORD error = 0;
    if (InitializeProcThreadAttributeList(attributes, 3, 0, &size) &&
        UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, ends, sizeof(ends), nullptr, nullptr) &&
        UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, &job_, sizeof(job_), nullptr, nullptr) &&
        UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY, &windowsDllsFirst, sizeof(windowsDllsFirst), nullptr, nullptr) &&
        CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT,
                       nullptr, nullptr, &startup.StartupInfo, &process)) {
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    } else {
        error = GetLastError();
        CloseHandle(input);
        CloseHandle(output);
    }
    CloseHandle(ends[0]);
    CloseHandle(ends[1]);
    return error;
}

void Tailcat::run(std::stop_token stop, std::wstring exe, std::string input, std::string key) {
    while (!stop.stop_requested()) {
        HANDLE in{}, out{};
        if (const DWORD error = launch(stop, exe, in, out)) return set(State::CannotStart, {}, error);
        DWORD n = 0;
        {
            std::lock_guard lock(mutex_);
            const std::string first = input + key + '\n' + ended_;
            WriteFile(in, first.data(), DWORD(first.size()), &n, nullptr); // if this fails, the helper has stopped
            input_ = in;
        }
        std::string text;
        char chunk[512];
        while (ReadFile(out, chunk, sizeof(chunk), &n, nullptr) && n) {
            text.append(chunk, n);
            for (size_t end; (end = text.find('\n')) != std::string::npos; text.erase(0, end + 1)) {
                const std::string line = text.substr(0, end);
                const size_t space = line.find(' ');
                if (line.starts_with('!')) {
                    set(State::Unreachable, line.substr(1));
                } else if (space != std::string::npos) {
                    key = line.substr(space + 1); // now with the relay's region, so the link stays the same
                    set(State::Ready, line.substr(0, space));
                }
            }
        }
        {
            std::lock_guard lock(mutex_);
            CloseHandle(std::exchange(input_, nullptr));
        }
        CloseHandle(out);
        if (stop.stop_requested()) return;
        set(State::Stopped);
        std::unique_lock lock(mutex_);
        wake_.wait_for(lock, stop, std::chrono::seconds(5), [] { return false; });
    }
}
}
