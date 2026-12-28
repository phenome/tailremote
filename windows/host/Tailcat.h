#pragma once
#include <windows.h>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

namespace tv {
// Runs the Tailcat helper, which makes the listener on a loopback port reachable through a link.
class Tailcat {
public:
    enum class State { Starting, Ready, Unreachable, Stopped, CannotStart };
    struct Status {
        State state = State::Starting;
        std::string text;     // Ready: the link. Unreachable: the helper's reason, it tries again by itself
        DWORD winError = 0;   // CannotStart
    };

    Tailcat();
    ~Tailcat();
    // `key` has 256 bits in hex. A helper that stops comes back after 5 s with the same link.
    void start(const std::wstring& exe, int port, const std::string& secret, const std::string& key);
    void end(const std::string& reason); // the link leads nowhere from now on, but tells viewers the reason
    void stop(); // returns once the helper is gone
    Status status() const;

private:
    void run(std::stop_token stop, std::wstring exe, std::string input, std::string key);
    DWORD launch(std::stop_token stop, std::wstring exe, HANDLE& input, HANDLE& output);
    void set(State state, std::string text = {}, DWORD winError = 0);

    HANDLE job_; // Windows ends the helper with this program
    std::mutex launch_;
    mutable std::mutex mutex_;
    std::condition_variable_any wake_;
    Status status_;
    HANDLE input_ = nullptr; // the helper's, while it runs
    std::string ended_;
    std::jthread thread_;
};
}
