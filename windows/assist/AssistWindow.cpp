#include <winsock2.h>
#include "AssistHost.h"
#include "I18n.h"
#include "WinFs.h"
#include <commctrl.h>
#include <shellapi.h>

namespace tv::assist {
#include "AssistText.inc"

constexpr wchar_t kName[] = L"TailRemote Assist";
enum Button { kCopy = 100, kDisconnect, kNewLink };

struct Page {
    std::wstring title, text, footer;
    std::vector<TASKDIALOG_BUTTON> buttons;
    bool warns = false, connected = false;

    bool hasButtonsOf(const Page& other) const { // each text of a button is a constant of its own
        return std::ranges::equal(buttons, other.buttons, [](const auto& a, const auto& b) {
            return a.nButtonID == b.nButtonID && a.pszButtonText == b.pszButtonText;
        });
    }
};

// The person who helps types on this computer too. Their keys must not end the connection.
bool isConnected = false;
LRESULT CALLBACK ignoreKeys(int code, WPARAM key, LPARAM l) {
    INPUT_MESSAGE_SOURCE source{};
    const bool isTheirs = isConnected && (!GetCurrentInputMessageSource(&source) || source.originId != IMO_HARDWARE);
    const bool ignored = key == VK_ESCAPE || (isTheirs && (key == VK_RETURN || key == VK_SPACE));
    return code == HC_ACTION && ignored ? 1 : CallNextHookEx(nullptr, code, key, l);
}

class Window {
public:
    int run();

private:
    Page describe() const;
    void show(Page page);
    void refresh(HWND window);
    HRESULT on(HWND window, UINT event, WPARAM w, LPARAM l);

    const Texts& texts_ = i18n::detectSystemLanguage() == "pt" ? kPortuguese : kEnglish;
    AssistHost host_;
    Page page_;
    TASKDIALOGCONFIG config_{}; // with page_, stays valid while the dialog is open: it may keep the pointers
    uint64_t copiedUntil_ = 0;
    std::string copyError_;
};

Page Window::describe() const {
    using State = View::State;
    const View view = host_.view();
    const TASKDIALOG_BUTTON copy{kCopy, GetTickCount64() < copiedUntil_ ? texts_.copied : texts_.copy};
    const TASKDIALOG_BUTTON disconnect{kDisconnect, texts_.disconnect};
    Page page;
    page.footer = std::wstring(L"<a href=\"source\">") + texts_.source + L"</a> · <a href=\"licences\">" + texts_.licences + L"</a>";
    switch (view.state) {
    case State::Starting:
        page.title = texts_.starting;
        break;
    case State::Failed:
        page.title = texts_.notStarted;
        if (view.problem < Problem::Policy) page.buttons = {{kNewLink, texts_.tryAgain}};
        break;
    case State::Waiting:
        page.title = texts_.waiting;
        page.text = std::wstring(texts_.send) + L"\n";
        for (size_t i = 0; i < view.link.size(); i += 40) // a task dialog cuts long words instead of wrapping them
            page.text += L"\n" + i18n::toWide(view.link.substr(i, 40));
        page.text += std::wstring(L"\n\n") + texts_.firewall;
        page.buttons = {copy};
        break;
    case State::Connected:
        page.connected = true;
        page.title = texts_.connected;
        page.text = texts_.whatTheyCan;
        page.buttons = {disconnect};
        break;
    case State::Lost: {
        const uint64_t seconds = (view.leftMs + 999) / 1000;
        wchar_t left[16];
        swprintf_s(left, L"%u:%02u", unsigned(seconds / 60), unsigned(seconds % 60));
        page.title = texts_.lost;
        page.text = std::wstring(texts_.stillWorks) + left;
        page.buttons = {copy, disconnect};
        break;
    }
    case State::Ended:
        page.title = texts_.ended;
        page.text = texts_.nobody;
        page.buttons = {{kNewLink, texts_.newLink}};
        break;
    }
    if (view.problem == Problem::Unreachable && !page.connected) page.buttons.push_back({kNewLink, texts_.newLink});
    page.warns = view.problem != Problem::None;
    if (page.warns) {
        std::wstring problem = texts_.problems[int(view.problem)];
        if (!view.reason.empty()) problem += (view.problem == Problem::Folder ? L" " : L": ") + view.reason;
        page.text = page.text.empty() ? problem : problem + L"\n\n" + page.text;
    }
    if (!copyError_.empty()) page.text += L"\n\n" + (texts_.cannotCopy + i18n::toWide(copyError_));
    return page;
}

void Window::show(Page page) {
    page_ = std::move(page);
    isConnected = page_.connected;
    config_ = {sizeof(config_)};
    config_.hInstance = GetModuleHandleW(nullptr);
    config_.dwFlags = TDF_USE_HICON_MAIN | TDF_ENABLE_HYPERLINKS | TDF_ALLOW_DIALOG_CANCELLATION | TDF_CALLBACK_TIMER |
                     TDF_CAN_BE_MINIMIZED;
    config_.pszWindowTitle = kName;
    config_.hMainIcon = LoadIconW(config_.hInstance, MAKEINTRESOURCEW(101));
    if (page_.warns) {
        config_.dwFlags &= ~TDF_USE_HICON_MAIN;
        config_.pszMainIcon = TD_WARNING_ICON;
    }
    config_.pszMainInstruction = page_.title.c_str();
    config_.pszContent = page_.text.c_str();
    config_.pszFooter = page_.footer.c_str();
    config_.pButtons = page_.buttons.data();
    config_.cButtons = UINT(page_.buttons.size());
    if (page_.buttons.empty()) config_.dwCommonButtons = TDCBF_CLOSE_BUTTON;
    config_.cxWidth = 260;
    config_.lpCallbackData = LONG_PTR(this);
    config_.pfCallback = [](HWND window, UINT event, WPARAM w, LPARAM l, LONG_PTR self) {
        return reinterpret_cast<Window*>(self)->on(window, event, w, l);
    };
}

void Window::refresh(HWND window) {
    Page next = describe();
    if (next.title != page_.title || next.warns != page_.warns || !next.hasButtonsOf(page_)) {
        if (next.title != page_.title) copyError_.clear();
        show(std::move(next));
        SendMessageW(window, TDM_NAVIGATE_PAGE, 0, LPARAM(&config_));
    } else if (next.text != page_.text) {
        show(std::move(next));
        SendMessageW(window, TDM_SET_ELEMENT_TEXT, TDE_CONTENT, LPARAM(page_.text.c_str()));
    }
}

HRESULT Window::on(HWND window, UINT event, WPARAM w, LPARAM l) {
    if (event == TDN_TIMER) refresh(window);
    if (event == TDN_HYPERLINK_CLICKED) { // a reason from outside could hold a link too, so only ours open
        const std::wstring_view link = reinterpret_cast<const wchar_t*>(l);
        const std::wstring licences = fs::join(host_.folder(), L"LICENSES.txt");
        if (link == L"source") ShellExecuteW(window, nullptr, L"https://github.com/phenome/tailremote", nullptr, nullptr, SW_SHOWNORMAL);
        if (link == L"licences") ShellExecuteW(window, nullptr, licences.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
    if (event != TDN_BUTTON_CLICKED) return S_OK;
    if (w == IDCANCEL || w == IDCLOSE) return S_OK;
    if (w == kDisconnect) host_.disconnect();
    if (w == kNewLink) host_.newLink();
    if (w == kCopy) {
        copyError_.clear();
        if (host_.copyLink(&copyError_)) copiedUntil_ = GetTickCount64() + 2000;
        refresh(window);
    }
    return S_FALSE;
}

int Window::run() {
    show(describe());
    SetWindowsHookExW(WH_KEYBOARD, ignoreKeys, nullptr, GetCurrentThreadId());
    const HRESULT result = TaskDialogIndirect(&config_, nullptr, nullptr, nullptr);
    std::thread([] { // whatever hangs, nothing stays behind
        Sleep(5000);
        TerminateProcess(GetCurrentProcess(), 1);
    }).detach();
    return result;
}
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    // Windows' own DLLs, not one that lies next to this file in Downloads. Assist.cmake does it for the first ones.
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!LoadLibraryW(L"mfplat.dll")) FatalAppExitW(0, L"mfplat.dll is missing. Windows N needs the Media Feature Pack.");
    const HANDLE running = CreateMutexW(nullptr, FALSE, L"Local\\TailRemote.Assist");
    while (WaitForSingleObject(running, 100) == WAIT_TIMEOUT) {
        if (const HWND first = FindWindowW(L"#32770", tv::assist::kName)) {
            ShowWindow(first, SW_RESTORE);
            SetForegroundWindow(first);
            return 0;
        }
    }
    return tv::assist::Window().run();
}
