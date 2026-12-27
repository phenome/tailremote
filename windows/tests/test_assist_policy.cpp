#include "../assist/AssistPolicy.h"

#include <cstdio>
#include <cstdlib>
#include <map>

using namespace tv::assist;
using State = LinkClock::State;

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::exit(1);                                                        \
        }                                                                        \
    } while (0)

// The host with a made-up clock. A silent viewer's session goes after 27.5 s, or 15 s over the relay,
// and one that never connects after 40 s, as Session::expired does.
struct Host {
    struct Active {
        std::string clientId;
        bool connected;
        uint64_t goneAt;
    };
    static constexpr uint64_t kStays = UINT64_MAX;
    uint64_t now = 1000;
    std::map<int, Active> sessions;
    LinkClock link;
    int next = 0;

    Host() { link.open(); }
    void tick() {
        std::erase_if(sessions, [&](const auto& s) { return now >= s.second.goneAt; });
        bool connected = false;
        for (const auto& [id, s] : sessions) connected |= s.connected;
        if (link.update(now, connected, !sessions.empty() && !connected)) {
            link.end();
            sessions.clear();
        }
    }
    void wait(uint64_t ms) {
        for (const uint64_t end = now + ms; now < end;) {
            now += 200;
            tick();
        }
    }
    void sleep(uint64_t ms) { // the computer, so nothing runs
        now += ms;
        tick();
    }
    int offer(const std::string& clientId) { // 0: refused
        if (link.state() == State::Ended || isBusy(sessions, clientId)) return 0;
        sessions[++next] = {clientId, false, now + 40000};
        return next;
    }
    int connect(const std::string& clientId) {
        const int id = offer(clientId);
        if (id) {
            wait(1000);
            sessions.at(id).connected = true;
            sessions.at(id).goneAt = kStays;
            tick();
        }
        return id;
    }
    void vanish(int id, uint64_t noticedAfter = 27500) { sessions.at(id).goneAt = now + noticedAfter; }
    void leave(int id) {
        sessions.erase(id);
        tick();
    }
    State state() const { return link.state(); }
    uint64_t left() const { return link.leftMs(now); }
};

static void testWhoGetsIn() {
    Host h; // a second person: refused, and the first one stays
    const int a = h.connect("A");
    CHECK(a && !h.connect("B") && !h.connect("") && h.sessions.size() == 1 && h.state() == State::Connected);

    h.vanish(a); // the same browser comes back before the loss is noticed
    h.wait(2000);
    CHECK(!h.connect("B"));
    const int again = h.connect("A");
    CHECK(again && h.sessions.size() == 2);
    h.wait(30000);
    CHECK(h.sessions.size() == 1 && h.state() == State::Connected);

    h.leave(again); // a reload
    CHECK(h.state() == State::Lost);
    const int first = h.connect("A");
    CHECK(first && h.state() == State::Connected);

    const int second = h.connect("A"); // a second tab
    h.leave(first);
    CHECK(second && h.state() == State::Connected && !h.connect("B"));
    h.leave(second);
    CHECK(h.state() == State::Lost);

    CHECK(h.connect("") && !h.connect("")); // two browsers that tell no ID
}

static void testDirectPathFails() {
    Host h;
    const int direct = h.offer("A");
    h.wait(5000);
    CHECK(direct && h.state() == State::Waiting && !h.offer("B"));
    CHECK(h.connect("A") && h.state() == State::Connected); // over the relay
    h.wait(40000);
    CHECK(h.sessions.size() == 1 && h.state() == State::Connected);
}

static void testPhoneSleeps() {
    Host h;
    h.vanish(h.connect("A"));
    h.wait(27400);
    CHECK(h.state() == State::Connected);
    h.wait(200);
    CHECK(h.state() == State::Lost && h.left() == LinkClock::kGraceMs);
    h.wait(4 * 60 * 1000);
    CHECK(h.left() == 60 * 1000 && h.connect("A") && h.state() == State::Connected && h.left() == 0);
}

static void testClock() {
    Host h; // never starts before the first connection
    h.wait(60 * 60 * 1000);
    CHECK(h.state() == State::Waiting && h.left() == 0);

    h.leave(h.connect("A"));
    h.wait(LinkClock::kGraceMs - 200);
    CHECK(h.state() == State::Lost && h.left() == 200);
    h.leave(h.connect("A")); // each loss starts a full 5 minutes
    CHECK(h.left() == LinkClock::kGraceMs);
    h.wait(LinkClock::kGraceMs - 200);
    CHECK(h.state() == State::Lost);
    h.wait(200);
    CHECK(h.state() == State::Ended && h.left() == 0 && !h.connect("A"));
    h.wait(60 * 1000);
    CHECK(h.state() == State::Ended);

    h.link.open(); // New link
    CHECK(h.state() == State::Waiting && h.connect("A"));
    h.link.end(); // Disconnect
    h.tick();
    CHECK(h.state() == State::Ended);
}

static void testTimeUpWhileConnecting() {
    Host h; // this one may finish
    h.leave(h.connect("A"));
    h.wait(LinkClock::kGraceMs - 400);
    CHECK(h.connect("A") && h.state() == State::Connected);

    Host never; // one try after the other does not keep the link
    never.leave(never.connect("A"));
    never.wait(LinkClock::kGraceMs - 200);
    CHECK(never.offer("A"));
    never.wait(30000);
    CHECK(never.state() == State::Lost && never.left() == 0 && never.offer("A"));
    never.wait(10200);
    CHECK(never.state() == State::Ended);
}

static void testComputerSleeps() {
    Host lost;
    lost.leave(lost.connect("A"));
    lost.sleep(LinkClock::kGraceMs);
    CHECK(lost.state() == State::Ended);

    Host connected;
    connected.vanish(connected.connect("A"));
    connected.sleep(8 * 60 * 60 * 1000);
    CHECK(connected.state() == State::Lost && connected.left() == LinkClock::kGraceMs);

    Host waiting;
    waiting.sleep(8 * 60 * 60 * 1000);
    CHECK(waiting.state() == State::Waiting);
}

int main() {
    testWhoGetsIn();
    testDirectPathFails();
    testPhoneSleeps();
    testClock();
    testTimeUpWhileConnecting();
    testComputerSleeps();
    std::puts("test_assist_policy: PASS");
}
