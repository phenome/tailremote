#pragma once
#include "AssistPolicy.h"
#include "HostInternal.h"
#include "Tailcat.h"

namespace tv::assist {
enum class Problem {
    None, NoInternet, Unreachable, HelperStopped, NoScreen, Screen, Protected,       // goes on by itself
    Folder, Antivirus, CannotStart, Port,                                            // New link tries again
    Policy, Damaged,                                                                  // final
};

// What the window shows.
struct View {
    enum class State { Starting, Failed, Waiting, Connected, Lost, Ended } state = State::Starting;
    Problem problem = Problem::None;
    std::wstring reason;
    std::string link;
    uint64_t leftMs = 0; // Lost
};

// One link at a time to this computer, for one person at a time.
class AssistHost {
public:
    AssistHost();
    ~AssistHost(); // ends everything and deletes the unpacked files
    void newLink() { request(Request::NewLink); }
    void disconnect() { request(Request::Disconnect); }
    bool copyLink(std::string* err) { return state_.transfer.setClipboardText(view().link, err); }
    View view() const;
    const std::wstring& folder() const { return folder_; } // holds LICENSES.txt

private:
    enum class Request { None, NewLink, Disconnect, Quit };
    void request(Request request);
    void run();
    void openLink();
    void endLink(const std::string& reason = "ended");
    void watch();
    bool unpack();
    bool listen();
    bool fail(Problem problem, DWORD winError = 0);
    void registerStatus();

    host_detail::HostState state_;
    http::Server server_;
    std::thread listener_;
    std::atomic<int> listenError_{0};
    Tailcat tailcat_;
    LinkClock link_; // only for run()
    std::wstring folder_, helper_;
    HANDLE helperFile_ = INVALID_HANDLE_VALUE; // open, so that nobody changes the helper
    bool awake_ = false, offline_ = false, noScreen_ = false;
    std::string screenError_;
    unsigned ticks_ = 0;

    mutable std::mutex mutex_;
    std::condition_variable wake_;
    Request request_ = Request::NewLink;
    View view_;
    std::thread thread_;
};
}
