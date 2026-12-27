#pragma once
#include <algorithm>
#include <cstdint>
#include <string>

namespace tv::assist {
// Someone else holds a session. The same browser may come back or open a second tab.
template <class Sessions>
bool isBusy(const Sessions& sessions, const std::string& clientId) {
    return std::any_of(sessions.begin(), sessions.end(),
                       [&](const auto& s) { return clientId.empty() || s.second.clientId != clientId; });
}

// How long a link lives. The caller brings the time in ms, which must count sleep.
class LinkClock {
public:
    enum class State { Waiting, Connected, Lost, Ended };
    static constexpr uint64_t kGraceMs = 5 * 60 * 1000;
    static constexpr uint64_t kConnectMs = 40 * 1000; // Session::expired gives a new connection as long

    State state() const { return state_; }
    uint64_t leftMs(uint64_t now) const { return state_ == State::Lost && now < endsAt_ ? endsAt_ - now : 0; }
    void open() { state_ = State::Waiting; }
    void end() { state_ = State::Ended; }

    // Returns true once the link has to end. `connecting`: someone's connection is being set up.
    bool update(uint64_t now, bool connected, bool connecting) {
        if (state_ == State::Ended) return false;
        if (connected) {
            state_ = State::Connected;
        } else if (state_ == State::Connected) {
            state_ = State::Lost;
            endsAt_ = now + kGraceMs;
        }
        return state_ == State::Lost && now >= endsAt_ + (connecting ? kConnectMs : 0);
    }

private:
    State state_ = State::Ended;
    uint64_t endsAt_ = 0;
};
} // namespace tv::assist
