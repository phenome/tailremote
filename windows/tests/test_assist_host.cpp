#include <winsock2.h>
#include <ws2tcpip.h>
#include "AssistHost.h"
#include "I18n.h"
#include "WinFs.h"

#include <cstdio>

using namespace tv;
using namespace tv::assist;
using State = View::State;

namespace tv::assist {
#include "AssistText.inc"
}

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::exit(1);                                                        \
        }                                                                        \
    } while (0)

struct Reply {
    int status = 0;
    std::string body;
};

static Reply request(int port, const std::string& method, const std::string& path, const std::string& headers,
                     const std::string& body = {}) {
    const SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(u_short(port));
    to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    Reply reply;
    if (!connect(s, reinterpret_cast<sockaddr*>(&to), sizeof(to))) {
        const std::string host = "127.0.0.1:" + std::to_string(port);
        const std::string text = method + ' ' + path + " HTTP/1.1\r\nHost: " + host + "\r\nOrigin: http://" + host +
                                 "\r\nConnection: close\r\n" + headers + "Content-Length: " + std::to_string(body.size()) +
                                 "\r\n\r\n" + body;
        send(s, text.data(), int(text.size()), 0);
        std::string got;
        char chunk[4096];
        for (int n; (n = recv(s, chunk, sizeof(chunk), 0)) > 0;) got.append(chunk, n);
        if (got.size() > 12) reply.status = std::atoi(got.c_str() + 9);
        if (const size_t at = got.find("\r\n\r\n"); at != got.npos) reply.body = got.substr(at + 4);
    }
    closesocket(s);
    return reply;
}

// What the fake helper got: page/assist/#PORT/PID/SECRET/KEY
struct Link {
    int port = 0;
    DWORD pid = 0;
    std::string secret, key;

    explicit Link(const std::string& text) {
        char s[80]{}, k[80]{};
        unsigned long p = 0;
        CHECK(std::sscanf(text.c_str(), "page/assist/#%d/%lu/%79[^/]/%79s", &port, &p, s, k) == 4);
        pid = p, secret = s, key = k;
    }
    Reply as(const char* viewer, const std::string& method, const std::string& path, const std::string& body = {}) const {
        return request(port, method, path, "X-TailRemote-Tailcat: " + secret + "\r\nX-TailRemote-Viewer: " + viewer + "\r\n", body);
    }
    Reply offer(const char* viewer, const char* clientId, const std::string& display) const {
        static const char* sdp =
            "v=0\\r\\no=- 1 2 IN IP4 127.0.0.1\\r\\ns=-\\r\\nt=0 0\\r\\na=group:BUNDLE 0\\r\\nm=video 9 UDP/TLS/RTP/SAVPF 104\\r\\n"
            "c=IN IP4 127.0.0.1\\r\\na=candidate:1 1 udp 2122260223 127.0.0.1 9 typ host generation 0\\r\\na=ice-ufrag:peerufrg\\r\\n"
            "a=ice-pwd:peerpassword123456789012\\r\\na=fingerprint:sha-256 "
            "00:11:22:33:44:55:66:77:88:99:AA:BB:CC:DD:EE:FF:00:11:22:33:44:55:66:77:88:99:AA:BB:CC:DD:EE:FF\\r\\n"
            "a=setup:active\\r\\na=mid:0\\r\\na=recvonly\\r\\na=rtcp-mux\\r\\na=rtpmap:104 H264/90000\\r\\n"
            "a=fmtp:104 level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=42e01f\\r\\n";
        return as(viewer, "POST", "/api/offer", std::string("{\"fps\":30,\"displayID\":\"") + display + "\",\"clientId\":\"" +
                                                    clientId + "\",\"sdp\":\"" + sdp + "\"}");
    }
};

template <class Done>
static bool within(int ms, Done done) {
    for (const uint64_t end = GetTickCount64() + ms; GetTickCount64() < end; Sleep(50))
        if (done()) return true;
    return false;
}
static bool isRunning(DWORD pid) {
    const HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, pid);
    const bool running = process && WaitForSingleObject(process, 0) == WAIT_TIMEOUT;
    if (process) CloseHandle(process);
    return running;
}
static Link waitForLink(const AssistHost& host) {
    CHECK(within(10000, [&] { return host.view().state == State::Waiting && host.view().problem != Problem::HelperStopped; }));
    return Link(host.view().link);
}
static std::string field(const std::string& json, const std::string& name) {
    const size_t at = json.find('"' + name + "\":\"");
    return at == json.npos ? "" : json.substr(at + name.size() + 4, json.find('"', at + name.size() + 4) - at - name.size() - 4);
}

static void disconnect(AssistHost& host) {
    host.disconnect();
    CHECK(within(2000, [&] { return host.view().state == State::Ended; }));
}

static void testOnlyWithTheSecret(const Link& link) {
    const std::string name = "X-TailRemote-Tailcat: ", viewer = "X-TailRemote-Viewer: fd7a::1\r\n";
    CHECK(link.secret.size() == 64 && link.key.size() == 64 && link.secret != link.key);
    for (const auto& headers : {viewer, name + "\r\n" + viewer, name + link.key + "\r\n" + viewer,
                                name + link.secret.substr(1) + "\r\n" + viewer})
        for (const char* path : {"/", "/api/status", "/api/clipboard"}) CHECK(request(link.port, "GET", path, headers).status == 403);
    CHECK(link.as("a", "GET", "/").status == 200);
}

static std::string testStatus(const Link& link) {
    const Reply status = link.as("a", "GET", "/api/status");
    CHECK(status.status == 200);
    for (const char* absent : {"\"lan\"", "\"direct\"", "\"update\"", "\"url\"", "\"sessions\"", "\"mac\""})
        CHECK(status.body.find(absent) == std::string::npos);
    CHECK(status.body.find("\"ctrlAltDel\":false") != std::string::npos);
    CHECK(status.body.find("\"displayModes\":false") != std::string::npos);
    const std::string display = field(status.body.substr(status.body.find("\"displays\"")), "id");
    CHECK(!display.empty());
    return display;
}

static void testOnePerson(const Link& link, const std::string& display) {
    CHECK(link.as("a", "GET", "/api/clipboard").status == 404); // nobody has a session yet
    const Reply a = link.offer("a", "A", display);
    CHECK(a.status == 200);
    const std::string session = "/api/sessions/" + field(a.body, "sessionID");
    CHECK(link.offer("b", "B", display).status == 423 && link.offer("b", "", display).status == 423);
    CHECK(link.as("b", "GET", "/api/status").status == 200);
    for (const std::string& path : {std::string("/api/clipboard"), std::string("/api/files/download?token=1"),
                                    std::string("/api/drop-target?x=0&y=0"), session + "/stats"}) {
        const Reply other = link.as("b", "GET", path);
        CHECK(other.status == 404 && other.body.find("Session closed") != other.body.npos);
    }
    for (const char* path : {"/api/clipboard", "/api/files/upload", "/api/control-state", "/api/drop-target"})
        CHECK(link.as("b", "POST", path, "{\"text\":\"x\"}").body.find("Session closed") != std::string::npos);
    CHECK(link.as("b", "DELETE", session).status == 404);
    CHECK(link.as("a", "GET", "/api/clipboard").status == 200 && link.as("a", "GET", session + "/stats").status == 200);
    CHECK(link.offer("a2", "A", display).status == 200); // a second tab
    for (const char* path : {"/api/displays", "/api/peers", "/api/identity", "/api/no-such-route"})
        CHECK(link.as("a", "GET", path).status == 404);
    for (const char* path : {"/api/settings", "/api/direct", "/api/wake", "/api/update/check", "/api/update/install", "/api/auth",
                             "/api/displays/virtual", "/api/displays/virtual/driver"})
        CHECK(link.as("a", "POST", path, "{}").status == 404);
    CHECK(link.as("a", "DELETE", session).status == 200 && link.as("a2", "POST", "/api/control-state").status == 200);
}

static void testTwoAtOnce(const Link& link, const std::string& display) {
    Reply replies[2];
    std::thread other([&] { replies[1] = link.offer("d", "D", display); });
    replies[0] = link.offer("c", "C", display);
    other.join();
    CHECK(replies[0].status + replies[1].status == 200 + 423);
}

static void testLanListenerRefusesTheHeaders() {
    host_detail::HostState state;
    state.directCfg.enabled = true;
    state.directCfg.token = state.tailcatSecret = "token";
    http::Server lan;
    host_detail::registerDirectAuth(lan, state);
    lan.Get("/api/clipboard", [](const auto&, auto& res) { host_detail::replyEmpty(res); });
    const int port = lan.bind_to_any_port("127.0.0.1");
    std::thread thread([&] { lan.listen_after_bind(); });
    const std::string cookie = "Cookie: tr_direct=token\r\n";
    CHECK(request(port, "GET", "/api/clipboard", cookie).status == 200);
    CHECK(request(port, "GET", "/api/clipboard", cookie + "X-TailRemote-Tailcat: token\r\n").status == 403);
    CHECK(request(port, "GET", "/api/clipboard", cookie + "X-TailRemote-Viewer: a\r\n").status == 403);
    lan.stop();
    thread.join();
}

static void testMissingHelper() {
    Tailcat tailcat;
    tailcat.start(L"C:\\no\\such\\helper.exe", 1, "secret", "key");
    CHECK(within(2000, [&] { return tailcat.status().state == Tailcat::State::CannotStart; }));
    CHECK(tailcat.status().winError == ERROR_PATH_NOT_FOUND || tailcat.status().winError == ERROR_FILE_NOT_FOUND);
}

static void testReasonOfTheEnd(const std::wstring& helper) {
    Tailcat tailcat;
    unsigned long first = 0, second = 0;
    const auto told = [&](unsigned long& pid) { return std::sscanf(tailcat.status().text.c_str(), "page/#expired/%lu", &pid) == 1; };
    tailcat.start(helper, 1, "secret", "key");
    CHECK(within(2000, [&] { return tailcat.status().state == Tailcat::State::Ready; }) && !told(first));
    tailcat.end("expired");
    CHECK(within(2000, [&] { return told(first); }));
    TerminateProcess(OpenProcess(PROCESS_TERMINATE, FALSE, first), 1); // the next one knows it too
    CHECK(within(8000, [&] { return told(second) && second != first; }));
    tailcat.start(helper, 1, "secret", "key");
    CHECK(!within(1000, [&] { return told(second); }));
}

// Every language has every text, and a sentence keeps its end.
static void testTexts() {
    CHECK(std::size(kTexts) == 11);
    for (const Texts& t : kTexts) {
        const wchar_t* all[] = {t.font, t.starting, t.waiting, t.send, t.firewall, t.isConnected, t.connected, t.whatTheyCan, t.isLost, t.lost, t.stillWorks, t.ended, t.nobody,
                                t.copy, t.copied, t.cannotCopy, t.disconnect, t.newLink, t.tryAgain, t.source, t.licenses, t.details, t.noMedia};
        for (const wchar_t* text : all) CHECK(text && *text);
        for (int i = 1; i < int(std::size(t.problems)); ++i) CHECK(t.problems[i].title && *t.problems[i].title && !*t.problems[i].text == !*kTexts[0].problems[i].text);
        for (const Texts& other : kTexts) CHECK(&other == &t || (std::wstring(other.send) != t.send && std::string(other.language) != t.language));
    }
    const auto chosen = [](std::vector<std::string> languages) { return std::string(textsFor(languages).language); };
    CHECK(chosen({"pt-PT"}) == "pt" && chosen({"es-MX", "en-US"}) == "es" && chosen({"it-IT"}) == "it" && chosen({"ru-RU"}) == "ru" && chosen({"ja"}) == "ja");
    CHECK(chosen({"zh-CN"}) == "zh-Hans" && chosen({"zh-SG"}) == "zh-Hans" && chosen({"zh"}) == "zh-Hans" && chosen({"zh-Hans-HK"}) == "zh-Hans" && chosen({"zh-Hans-MO"}) == "zh-Hans" && chosen({"zh-Hans-TW"}) == "zh-Hans");
    CHECK(chosen({"zh-TW"}) == "zh-Hant" && chosen({"zh-HK"}) == "zh-Hant" && chosen({"zh-Hant-MO"}) == "zh-Hant");
    CHECK(chosen({"pl-PL", "de-CH", "fr-CH"}) == "de" && chosen({"kok-IN", "fil-PH"}) == "en" && chosen({}) == "en");
}

int main() {
    testTexts();
    std::wstring folder, helper;
    DWORD last = 0;
    {
        AssistHost host;
        folder = host.folder();
        helper = fs::join(folder, L"Tail Assist Helper.exe");
        const Link link = waitForLink(host);
        CHECK(fs::exists(fs::join(folder, L"LICENSES.txt")) && !DeleteFileW(helper.c_str()));
        testOnlyWithTheSecret(link);
        const std::string display = testStatus(link);
        testOnePerson(link, display);
        testTwoAtOnce(link, display);

        // The helper crashes: same link, now with the region the helper had told.
        TerminateProcess(OpenProcess(PROCESS_TERMINATE, FALSE, link.pid), 1);
        CHECK(within(2000, [&] { return host.view().problem == Problem::HelperStopped; }));
        const Link again = waitForLink(host);
        CHECK(again.pid != link.pid && again.port == link.port && again.secret == link.secret && again.key == link.key + ":7");

        // Disconnect while someone else asks: nobody stays.
        std::atomic_bool done = false;
        std::thread asking([&] { while (!done) again.offer("c", "C", display); });
        Sleep(200);
        disconnect(host);
        CHECK(!again.as("c", "GET", "/").status && !again.offer("c", "C", display).status); // nothing answers
        done = true;
        asking.join();
        CHECK(host.view().state == State::Ended && host.view().link.empty());

        host.newLink();
        const Link fresh = waitForLink(host);
        CHECK(!isRunning(again.pid)); // it told the reason until now
        Link old = again;
        old.port = fresh.port;
        CHECK(fresh.secret != link.secret && fresh.key != link.key && old.as("a", "GET", "/").status == 403);
        CHECK(fresh.as("a", "GET", "/api/status").body.find("\"connections\":0") != std::string::npos);

        disconnect(host);
        SetEnvironmentVariableW(L"FAKE_TAILCAT", L"silent");
        host.newLink();
        CHECK(within(2000, [&] { return host.view().state == State::Starting; }));
        CHECK(!within(2000, [&] { return host.view().state != State::Starting; }));
        disconnect(host);
        SetEnvironmentVariableW(L"FAKE_TAILCAT", L"unreachable");
        host.newLink();
        CHECK(within(5000, [&] { return host.view().problem == Problem::Unreachable; })); // needs the internet, or NoInternet hides it
        CHECK(host.view().state == State::Starting && host.view().reason.starts_with(L"Relay <a href=\"calc\">gone</a>"));
        SetEnvironmentVariableW(L"FAKE_TAILCAT", nullptr);
        DeleteFileW(fs::join(folder, L"Web\\index.html").c_str());
        host.newLink(); // without Disconnect before
        const Link repaired = waitForLink(host);
        CHECK(repaired.as("a", "GET", "/").status == 200);
        testReasonOfTheEnd(helper);
        disconnect(host);
        last = repaired.pid;
        CHECK(isRunning(last));
    }
    CHECK(!fs::exists(folder) && !isRunning(last));

    // Someone else holds the file.
    CHECK(fs::createDirectories(folder));
    const HANDLE held = CreateFileW(helper.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    {
        AssistHost host;
        CHECK(within(10000, [&] { return host.view().state == State::Failed; }));
        CHECK(host.view().problem == Problem::Folder && host.view().reason.find(L"(32)") != std::wstring::npos);
        CloseHandle(held);
        host.newLink();
        waitForLink(host);
    }
    CHECK(!fs::exists(folder));
    testLanListenerRefusesTheHeaders();
    testMissingHelper();
    std::puts("test_assist_host: PASS");
}
