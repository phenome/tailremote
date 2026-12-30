#include <winsock2.h>
#include "AssistHost.h"
#include "DisplayModes.h"
#include "I18n.h"
#include "LzmaBcj.h"
#include "SettingsStore.h"
#include "TarUnpack.h"
#include "WinFs.h"
#include "media/DesktopSync.h"
#include <netlistmgr.h>
#include <roapi.h>
#include <shlobj.h>
#include <wrl/client.h>

namespace tv::assist {
using namespace host_detail;

static std::wstring windowsMessage(DWORD error) {
    wchar_t text[512]{};
    DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, error, 0, text, 512, nullptr);
    while (n && iswspace(text[n - 1])) --n;
    return std::wstring(text, n) + L" (" + std::to_wstring(error) + L")";
}

// No, if Windows can't say.
static bool isOffline() {
    Microsoft::WRL::ComPtr<INetworkListManager> networks;
    NLM_CONNECTIVITY found{};
    return SUCCEEDED(CoCreateInstance(CLSID_NetworkListManager, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&networks))) &&
           SUCCEEDED(networks->GetConnectivity(&found)) &&
           !(found & (NLM_CONNECTIVITY_IPV4_INTERNET | NLM_CONNECTIVITY_IPV6_INTERNET));
}

// Windows is locked, or shows an admin prompt or another protected screen. No, if Windows can't say.
static bool isScreenProtected() {
    return isCurrentProcessSessionLocked() || checkThreadInputDesktop().lastError == ERROR_ACCESS_DENIED;
}

// Needs `mutex`.
static void clearError(HostState& state) {
    state.lastSessionError.clear();
    state.lastSessionErrorCode.clear();
}

static void remove(const std::wstring& folder) {
    for (int i = 0; i < 30 && !folder.empty() && !fs::removeAll(folder); ++i) Sleep(100); // a scanner may still read them
}

AssistHost::AssistHost() {
    PWSTR local = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local))) folder_ = fs::join(local, L"Tail Assist");
    CoTaskMemFree(local);
    helper_ = fs::join(folder_, L"Tail Assist Helper.exe");
    state_.available = [] { return displays(); };
    state_.busy = [this](const std::string& clientId) { return isBusy(state_.sessions, clientId); };
    registerTailcatAuth(server_, state_);
    registerSessionRoutes(server_, true, state_);
    registerStatus();
    thread_ = std::thread([this] { run(); });
}

AssistHost::~AssistHost() {
    request(Request::Quit);
    thread_.join();
}

View AssistHost::view() const {
    std::lock_guard lock(mutex_);
    return view_;
}

void AssistHost::request(Request request) {
    std::lock_guard lock(mutex_);
    request_ = request;
    wake_.notify_all();
}

void AssistHost::run() {
    RoInitialize(RO_INIT_MULTITHREADED);
    state_.rtc.startHevcProbe();
    for (Request request;;) {
        {
            std::unique_lock lock(mutex_);
            wake_.wait_for(lock, std::chrono::milliseconds(200), [&] { return request_ != Request::None; });
            request = request_;
            if (request != Request::Quit) request_ = Request::None;
        }
        if (request == Request::Quit) break;
        if (request == Request::NewLink) openLink();
        if (request == Request::Disconnect) endLink();
        watch();
    }
    endLink();
    tailcat_.stop();
    if (listener_.joinable()) listener_.join();
    CloseHandle(helperFile_);
    remove(folder_);
    RoUninitialize();
}

void AssistHost::openLink() {
    if (link_.state() != LinkClock::State::Ended) endLink();
    tailcat_.stop();
    {
        std::lock_guard lock(mutex_);
        view_ = {};
    }
    ticks_ = 0; // look at the network and the screens again
    if (!unpack() || !listen()) return;
    const std::string secret = settings::generateLocalKey(), key = settings::generateLocalKey();
    {
        std::lock_guard lock(state_.mutex);
        state_.tailcatSecret = secret;
        clearError(state_);
        link_.open();
    }
    tailcat_.start(helper_, state_.port, secret, key);
}

// The helper goes on, but only tells whoever opens the link why it has ended.
void AssistHost::endLink(const std::string& reason) {
    tailcat_.end(reason);
    std::vector<std::shared_ptr<Session>> ended;
    {
        std::lock_guard lock(state_.mutex);
        state_.tailcatSecret.clear();
        for (auto& [id, active] : state_.sessions) ended.push_back(std::move(active.session));
        state_.sessions.clear();
        link_.end();
    }
    server_.stop(); // also what is still being copied
    for (const auto& session : ended) session->end("link-" + reason);
    for (int i = 0; i < 10 && !std::ranges::all_of(ended, &Session::expired, [](auto& s) -> auto& { return *s; }); ++i)
        Sleep(100); // the page leaves when it has the message, which can take a moment over the relay
    ended.clear();
    if (std::exchange(awake_, false)) SetThreadExecutionState(ES_CONTINUOUS);
    std::lock_guard lock(mutex_);
    view_ = {View::State::Ended};
}

bool AssistHost::fail(Problem problem, DWORD winError) {
    endLink();
    tailcat_.stop();
    if (winError == ERROR_VIRUS_INFECTED || winError == ERROR_VIRUS_DELETED) problem = Problem::Antivirus;
    // Group policy, or one of the codes of Smart App Control and other code integrity policies.
    if (winError == ERROR_ACCESS_DISABLED_BY_POLICY || (winError >= 4550 && winError <= 4560)) problem = Problem::Policy;
    std::lock_guard lock(mutex_);
    view_ = {View::State::Failed, problem};
    if (problem == Problem::Folder) view_.reason = folder_ + L": ";
    if (problem == Problem::Folder || problem == Problem::CannotStart || problem == Problem::Port)
        view_.reason += windowsMessage(winError);
    return false;
}

// The payload is a tar file that starts with the helper. Each link gets new files, as somebody may have removed some.
bool AssistHost::unpack() {
    const HRSRC found = FindResourceW(nullptr, MAKEINTRESOURCEW(201), RT_RCDATA);
    const DWORD packedSize = SizeofResource(nullptr, found);
    const auto packed = static_cast<const uint8_t*>(LockResource(LoadResource(nullptr, found)));
    TrLzmaHeader header{};
    if (!packed || !TrLzmaParseHeader(packed, packedSize, &header)) return fail(Problem::Damaged);
    std::vector<uint8_t> tar(size_t(header.uncompressedSize)), scratch(header.probsBytes);
    if (tar.size() < 512 || !TrLzmaBcjDecode(packed, packedSize, tar.data(), tar.size(), scratch.data(), scratch.size()))
        return fail(Problem::Damaged);
    if (folder_.empty()) return fail(Problem::Folder, ERROR_PATH_NOT_FOUND);
    if (helperFile_ != INVALID_HANDLE_VALUE) CloseHandle(std::exchange(helperFile_, INVALID_HANDLE_VALUE));
    remove(folder_); // if a file stays, writing it again says why
    if (!fs::createDirectories(folder_)) return fail(Problem::Folder, GetLastError());
    DWORD error = 0;
    if (!TrTarExtractStrict(tar.data(), tar.size(), folder_.c_str(), &error))
        return fail(error ? Problem::Folder : Problem::Damaged, error);

    helperFile_ = CreateFileW(helper_.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (helperFile_ == INVALID_HANDLE_VALUE) {
        error = GetLastError();
        return fail(error == ERROR_FILE_NOT_FOUND ? Problem::Antivirus : Problem::Folder, error);
    }
    std::vector<uint8_t> written(std::strtoul(reinterpret_cast<const char*>(tar.data()) + 124, nullptr, 8));
    DWORD n = 0;
    if (!ReadFile(helperFile_, written.data(), DWORD(written.size()), &n, nullptr)) error = GetLastError();
    if (error || n != written.size() || !std::equal(written.begin(), written.end(), tar.begin() + 512)) {
        CloseHandle(std::exchange(helperFile_, INVALID_HANDLE_VALUE));
        return fail(error ? Problem::Folder : Problem::Antivirus, error);
    }
    return true;
}

bool AssistHost::listen() {
    if (listener_.joinable()) listener_.join();
    server_.mount(fs::join(folder_, L"Web"));
    state_.port = server_.bind_to_any_port("127.0.0.1");
    if (state_.port <= 0) return fail(Problem::Port, WSAGetLastError());
    listenError_ = 0;
    listener_ = std::thread([this] {
        server_.listen_after_bind();
        const int error = WSAGetLastError();
        listenError_ = error ? error : WSAENETDOWN;
    });
    return true;
}

void AssistHost::watch() {
    if (link_.state() == LinkClock::State::Ended) return;
    const auto helper = tailcat_.status();
    if (helper.state == Tailcat::State::CannotStart) {
        const bool missing = helper.winError == ERROR_FILE_NOT_FOUND;
        fail(missing ? Problem::Antivirus : Problem::CannotStart, helper.winError);
        return;
    }
    if (listenError_) {
        fail(Problem::Port, listenError_);
        return;
    }

    const uint64_t now = GetTickCount64();
    std::vector<std::shared_ptr<Session>> gone, connected;
    std::string captureError;
    bool ended = false;
    View next;
    {
        std::lock_guard lock(state_.mutex);
        for (auto it = state_.sessions.begin(); it != state_.sessions.end();) {
            const auto diag = it->second.session->diagnostics();
            recordSessionDiagLocked(state_, diag);
            if (it->second.session->expired()) {
                gone.push_back(std::move(it->second.session));
                it = state_.sessions.erase(it);
                continue;
            }
            if (diag.connectionState == "connected") {
                connected.push_back(it->second.session);
                captureError = diag.error;
                if (captureError.empty()) clearError(state_); // the picture is back
            }
            ++it;
        }
        ended = link_.update(now, !connected.empty(), state_.sessions.size() > connected.size());
        next.state = link_.state() == LinkClock::State::Connected ? View::State::Connected
                   : link_.state() == LinkClock::State::Lost      ? View::State::Lost
                                                                  : View::State::Waiting;
        next.leftMs = link_.leftMs(now);
    }
    gone.clear(); // outside the lock
    if (ended) return endLink("expired");

    if (awake_ == connected.empty()) {
        awake_ = !awake_;
        if (awake_) state_.transfer.syncSequence();
        SetThreadExecutionState(awake_ ? ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED : ES_CONTINUOUS);
    }
    if (awake_ && ticks_ % 2 == 0)
        if (const auto copied = state_.transfer.pollClipboard())
            for (const auto& session : connected) session->sendBinary(*copied);
    const bool isProtected = isScreenProtected();
    if (isProtected && ticks_ % 5 == 0)
        for (const auto& session : connected) session->sendMessage("screen-protected"); // the page shows it for 3 s
    if (ticks_++ % 10 == 0) {
        offline_ = isOffline();
        screenError_.clear();
        noScreen_ = displays(&screenError_).empty();
    }

    next.link = helper.state == Tailcat::State::Ready ? helper.text : view().link;
    if (helper.state == Tailcat::State::Ready) next.link.insert(next.link.find('#'), "assist/"); // this program's own page
    if (next.link.empty()) next.state = View::State::Starting;
    if (helper.state == Tailcat::State::Stopped) next.problem = Problem::HelperStopped;
    else if (offline_ && !awake_) next.problem = Problem::NoInternet;
    else if (helper.state == Tailcat::State::Unreachable) next.problem = Problem::Unreachable, next.reason = i18n::toWide(helper.text);
    else if (isProtected) next.problem = Problem::Protected;
    else if (!captureError.empty()) next.problem = Problem::Screen, next.reason = i18n::toWide(captureError);
    else if (!screenError_.empty()) next.problem = Problem::Screen, next.reason = i18n::toWide(screenError_);
    else if (noScreen_) next.problem = Problem::NoScreen;
    std::lock_guard lock(mutex_);
    view_ = std::move(next);
}

void AssistHost::registerStatus() {
    server_.Get("/api/status", [this](const Req&, Res& res) {
        auto doc = MutJsonDoc::object();
        auto out = doc.root();
        std::string error;
        const auto screens = displays(&error);
        if (!error.empty()) return replyError(res, error, 500);
        out.set("name", deviceName())
           .set("platform", "windows");
        auto codecs = out.addArr("codecs");
        if (state_.rtc.hevcSupported()) codecs.push("H265");
        codecs.push("H264");
        auto rows = out.addArr("displays");
        for (const auto& display : screens) modes::writeRow(rows.pushObj(), display);
        out.set("ctrlAltDel", false)
           .set("displayModes", false)
           .set("virtualDisplays", false);
        std::lock_guard lock(state_.mutex);
        out.set("connections", uint64_t(state_.sessions.size()));
        if (state_.lastSessionErrorCode == "session-locked" && !isCurrentProcessSessionLocked()) clearError(state_);
        if (!state_.lastSessionError.empty()) out.set("lastSessionError", state_.lastSessionError);
        if (!state_.lastSessionErrorCode.empty()) out.set("lastSessionErrorCode", state_.lastSessionErrorCode);
        reply(res, doc);
    });
}
}
