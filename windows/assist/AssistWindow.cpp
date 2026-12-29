#include <initguid.h>
#include <winsock2.h>
#include "AssistHost.h"
#include "I18n.h"
#include "WinFs.h"
#include <commctrl.h>
#include <dwmapi.h>
#include <oleacc.h>
#include <shellapi.h>
#include <uiautomation.h>
#include <uxtheme.h>
#include <windows.system.userprofile.h>
#include <windowsx.h>
#include <wrl/client.h>
#include <wrl/wrappers/corewrappers.h>

namespace tv::assist {
#include "AssistText.inc"

constexpr wchar_t kName[] = L"Tail Assist";
constexpr int kWidth = 240, kHeight = 320, kEdge = 18; // of the inside, at 100 %
constexpr COLORREF kText = RGB(27, 27, 31), kGrey = RGB(97, 97, 105), kGreen = RGB(11, 122, 87), kRed = RGB(179, 38, 30);

// Everything on the card, from top to bottom.
enum Control { kStatus = 100, kTitle, kBody, kLeft, kCopy, kDisconnect, kNewLink, kLinks, kEnd };
struct {
    const wchar_t* type;
    DWORD style;
    int size, weight;
    COLORREF color;
} constexpr kControls[] = {
    {WC_STATICW, SS_CENTER | SS_NOPREFIX, 12, FW_NORMAL, kGrey},
    {WC_STATICW, SS_CENTER | SS_NOPREFIX, 16, FW_SEMIBOLD, kText},
    {WC_EDITW, ES_CENTER | ES_MULTILINE | ES_READONLY | WS_VSCROLL, 12, FW_NORMAL, kGrey}, // can scroll a long reason
    {WC_STATICW, SS_CENTER | SS_NOPREFIX, 26, FW_SEMIBOLD, kText},
    {WC_BUTTONW, WS_TABSTOP, 13, FW_SEMIBOLD, kGreen},
    {WC_BUTTONW, WS_TABSTOP, 13, FW_SEMIBOLD, kRed},
    {WC_BUTTONW, WS_TABSTOP, 13, FW_SEMIBOLD, kGreen},
    {WC_LINK, WS_TABSTOP | LWS_USECUSTOMTEXT, 12, FW_NORMAL, kGrey},
};

struct Page {
    std::wstring texts[kEnd - kStatus]; // a control without one is hidden
    COLORREF dot = 0;                   // before the status
    bool isConnected = false;

    std::wstring& operator[](int control) { return texts[control - kStatus]; }
    void add(const std::wstring& text) {
        std::wstring& body = (*this)[kBody];
        if (!text.empty()) body += (body.empty() ? L"" : L"\r\n\r\n") + text;
    }
    bool operator==(const Page&) const = default;
};

// Ours, or the system's one in a contrast theme.
bool hasContrastTheme() {
    HIGHCONTRASTW contrast{sizeof(contrast)};
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) && contrast.dwFlags & HCF_HIGHCONTRASTON;
}
COLORREF background() { return hasContrastTheme() ? GetSysColor(COLOR_WINDOW) : RGB(255, 255, 255); }
HBRUSH brush(HDC dc, COLORREF color) {
    SetDCBrushColor(dc, color);
    return HBRUSH(GetStockObject(DC_BRUSH));
}

// The languages in Windows' settings, the preferred one first. Without any, the one Windows itself is in.
std::vector<std::string> languages() {
    std::vector<std::string> tags;
    Microsoft::WRL::ComPtr<ABI::Windows::System::UserProfile::IGlobalizationPreferencesStatics> windows;
    Microsoft::WRL::ComPtr<ABI::Windows::Foundation::Collections::IVectorView<HSTRING>> found;
    const Microsoft::WRL::Wrappers::HStringReference name(RuntimeClass_Windows_System_UserProfile_GlobalizationPreferences);
    unsigned count = 0;
    if (SUCCEEDED(RoGetActivationFactory(name.Get(), IID_PPV_ARGS(&windows))) && SUCCEEDED(windows->get_Languages(&found))) found->get_Size(&count);
    for (unsigned i = 0; i < count; ++i) {
        HSTRING tag = nullptr;
        if (SUCCEEDED(found->GetAt(i, &tag))) tags.push_back(i18n::toUtf8(WindowsGetStringRawBuffer(tag, nullptr)));
        WindowsDeleteString(tag);
    }
    if (tags.empty()) tags.push_back(i18n::detectSystemLanguage());
    return tags;
}

class Window {
public:
    explicit Window(const Texts& texts) : texts_(texts) {}
    void run();

private:
    Page describe() const;
    void refresh();
    void show(Page page);
    void setDpi(UINT dpi);
    void layout();
    void paint();
    void drawButton(const NMCUSTOMDRAW& button);
    void press(int button);
    bool isIgnored(const MSG& message) const;
    INT_PTR on(UINT message, WPARAM w, LPARAM l);

    HWND control(int id) const { return GetDlgItem(window_, id); }
    int px(int size) const { return MulDiv(size, dpi_, 96); }
    SIZE measure(int id) const;

    const Texts& texts_;
    AssistHost host_;
    Page page_;
    HWND window_ = nullptr;
    Microsoft::WRL::ComPtr<IAccPropServices> reader_;
    UINT dpi_ = 96;
    int buttons_ = 0;
    HFONT fonts_[kEnd - kStatus]{};
    HICON icon_ = nullptr; // hidden if the text needs its place
    RECT iconAt_{}, dotAt_{};
    uint64_t copiedUntil_ = 0;
    std::string copyError_;
};

Page Window::describe() const {
    using State = View::State;
    const View view = host_.view();
    const auto& problem = texts_.problems[int(view.problem)];
    Page page;
    page[kStatus] = kName;
    page[kLinks] = std::wstring(L"<a>") + texts_.source + L"</a> · <a>" + texts_.licenses + L"</a>";
    if (view.problem != Problem::None) page.add(problem.text);
    if (!view.reason.empty()) page.add(texts_.details + view.reason);
    switch (view.state) {
    case State::Starting:
        page[kTitle] = texts_.starting;
        break;
    case State::Failed:
        if (view.problem < Problem::Policy) page[kNewLink] = texts_.tryAgain;
        break;
    case State::Waiting:
        page[kTitle] = texts_.waiting;
        page.add(texts_.send);
        if (view.problem == Problem::None && copyError_.empty()) page.add(texts_.firewall);
        break;
    case State::Connected:
        page.isConnected = true;
        page.dot = RGB(22, 163, 74);
        page[kStatus] = texts_.isConnected;
        page[kTitle] = texts_.connected;
        page.add(texts_.whatTheyCan);
        page[kDisconnect] = texts_.disconnect;
        break;
    case State::Lost: {
        const uint64_t seconds = (view.leftMs + 999) / 1000;
        wchar_t left[16];
        swprintf_s(left, L"%u:%02u", unsigned(seconds / 60), unsigned(seconds % 60));
        page[kStatus] = texts_.isLost;
        page[kTitle] = texts_.lost;
        page.add(texts_.stillWorks);
        page[kLeft] = left;
        page[kDisconnect] = texts_.disconnect;
        break;
    }
    case State::Ended:
        page[kTitle] = texts_.ended;
        page.add(texts_.nobody);
        page[kNewLink] = texts_.newLink;
        break;
    }
    if (view.state == State::Waiting || view.state == State::Lost) page[kCopy] = GetTickCount64() < copiedUntil_ ? texts_.copied : texts_.copy;
    if ((view.problem == Problem::NoInternet || view.problem == Problem::Unreachable) && page[kDisconnect].empty()) page[kNewLink] = texts_.newLink;
    if (view.problem != Problem::None) page[kTitle] = problem.title;
    if (view.problem != Problem::None || view.state == State::Lost) page.dot = RGB(217, 119, 6);
    if (!copyError_.empty()) page.add(std::wstring(texts_.cannotCopy) + L"\r\n" + texts_.details + i18n::toWide(copyError_));
    return page;
}

void Window::refresh() {
    Page next = describe();
    if (next[kTitle] != page_[kTitle] && !std::exchange(copyError_, {}).empty()) next = describe();
    if (next != page_) show(std::move(next));
    // A new button gets the focus, but only in the active window: another one would come to the front.
    const HWND focus = GetFocus();
    if (!buttons_ || GetActiveWindow() != window_ || (focus != control(kTitle) && IsWindowVisible(focus))) return;
    int id = kCopy;
    while (page_[id].empty()) ++id;
    SendMessageW(window_, WM_NEXTDLGCTL, WPARAM(control(id)), TRUE);
}

void Window::show(Page page) {
    std::swap(page_, page);
    for (int id = kStatus; id < kEnd; ++id)
        if (page_[id] != page[id]) SetWindowTextW(control(id), page_[id].c_str());
    if (reader_) reader_->SetHwndPropStr(control(kTitle), DWORD(OBJID_CLIENT), CHILDID_SELF, PROPID_ACC_NAME, (page_[kTitle] + L". " + page_[kBody] + L" " + page_[kLeft]).c_str());
    page[kLeft] = page_[kLeft];
    if (page == page_) return; // only the countdown
    layout();
    if (page_[kTitle] != page[kTitle] || page_[kBody] != page[kBody]) NotifyWinEvent(EVENT_OBJECT_LIVEREGIONCHANGED, control(kTitle), OBJID_CLIENT, CHILDID_SELF);
}

void Window::setDpi(UINT dpi) {
    dpi_ = dpi;
    for (int id = kStatus; id < kEnd; ++id) {
        const auto& style = kControls[id - kStatus];
        HFONT& font = fonts_[id - kStatus];
        DeleteObject(font);
        font = CreateFontW(-px(style.size), 0, 0, 0, style.weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, texts_.font);
        SendMessageW(control(id), WM_SETFONT, WPARAM(font), TRUE);
    }
    const auto loadIcon = [](int size, HICON& icon) {
        DestroyIcon(icon);
        LoadIconWithScaleDown(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(101), size, size, &icon);
    };
    loadIcon(px(62), icon_);
    for (const auto& [type, metric] : {std::pair{ICON_SMALL, SM_CXSMICON}, {ICON_BIG, SM_CXICON}}) {
        HICON icon = nullptr;
        loadIcon(GetSystemMetricsForDpi(metric, dpi_), icon);
        DestroyIcon(HICON(SendMessageW(window_, WM_SETICON, type, LPARAM(icon))));
    }
    RECT size{0, 0, px(kWidth), px(kHeight)};
    AdjustWindowRectExForDpi(&size, GetWindowStyle(window_), FALSE, GetWindowExStyle(window_), dpi_);
    SetWindowPos(window_, nullptr, 0, 0, size.right - size.left, size.bottom - size.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    SetWindowPos(control(kBody), nullptr, 0, 0, px(kWidth - 2 * kEdge), px(kHeight), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    layout();
}

SIZE Window::measure(int id) const {
    const std::wstring& text = page_.texts[id - kStatus];
    if (text.empty()) return {};
    const HDC dc = GetDC(window_);
    const HGDIOBJ old = SelectObject(dc, fonts_[id - kStatus]);
    RECT needed{0, 0, px(kWidth - 2 * kEdge), 0};
    DrawTextW(dc, text.c_str(), -1, &needed, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
    TEXTMETRICW metric;
    GetTextMetricsW(dc, &metric);
    if (id == kBody) needed.bottom = LONG(SendMessageW(control(id), EM_GETLINECOUNT, 0, 0)) * metric.tmHeight; // it wraps in its own way
    SelectObject(dc, old);
    ReleaseDC(window_, dc);
    return {needed.right, needed.bottom};
}

void Window::layout() {
    const int left = px(kEdge), width = px(kWidth) - 2 * left, gap = px(6);
    const auto place = [&](int id, int x, int y, int w, int h) {
        const bool visible = !page_[id].empty();
        SetWindowPos(control(id), nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS | (visible ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));
    };
    // From the bottom: the links and one or two buttons side by side.
    for (int i : {0, 1}) { // in the color of the text
        LITEM link{LIF_ITEMINDEX | LIF_STATE, i, LIS_DEFAULTCOLORS, LIS_DEFAULTCOLORS};
        SendMessageW(control(kLinks), LM_SETITEM, 0, LPARAM(&link));
    }
    SIZE links{};
    SendMessageW(control(kLinks), LM_GETIDEALSIZE, width, LPARAM(&links));
    int bottom = px(kHeight - 12) - links.cy;
    place(kLinks, left + (width - links.cx) / 2, bottom, links.cx, links.cy);
    bottom -= px(43);
    buttons_ = 0;
    for (int id = kCopy; id <= kNewLink; ++id) buttons_ += !page_[id].empty();
    int x = left;
    for (int id = kCopy; id <= kNewLink; ++id) {
        const int w = buttons_ > 1 ? (width - gap) / 2 : width;
        place(id, x, bottom, w, px(33));
        if (!page_[id].empty()) x += w + gap;
    }
    if (buttons_) bottom -= gap;
    else bottom += px(33);

    // From the top: the icon, unless a long text needs its place, and the texts.
    ShowScrollBar(control(kBody), SB_VERT, FALSE);
    const SIZE status = measure(kStatus);
    const int title = measure(kTitle).cy, body = measure(kBody).cy, count = measure(kLeft).cy;
    int y = px(2);
    const int room = bottom - y - status.cy - title - count - 2 * gap;
    iconAt_ = {};
    if (body <= room - px(70)) {
        iconAt_ = {px(kWidth - 62) / 2, y, px(62), px(62)};
        y += px(70);
    }
    const int dot = page_.dot ? px(8) : 0;
    x = (px(kWidth) - status.cx) / 2 + dot;
    dotAt_ = {x - 2 * dot, y + (status.cy - dot) / 2, dot, dot};
    place(kStatus, x, y, status.cx, status.cy);
    place(kTitle, left, y += status.cy + gap, width, title);
    place(kBody, left, y += title + gap, width, std::min(body, room));
    place(kLeft, left, y + std::min(body, room), width, count);
    const bool scrolls = body > room;
    ShowScrollBar(control(kBody), SB_VERT, scrolls);
    SetWindowLongW(control(kBody), GWL_STYLE, (GetWindowStyle(control(kBody)) & ~WS_TABSTOP) | (scrolls ? WS_TABSTOP : 0));
    InvalidateRect(window_, nullptr, TRUE);
}

// GDI's round corners are rough, so this draws them four times as large.
void drawRound(HDC dc, int x, int y, int w, int h, int corner, COLORREF around, COLORREF fill, COLORREF line) {
    const HDC large = CreateCompatibleDC(dc);
    const HGDIOBJ old[] = {SelectObject(large, CreateCompatibleBitmap(dc, 4 * w, 4 * h)), SelectObject(large, CreatePen(PS_INSIDEFRAME, 4, line))};
    const RECT all{0, 0, 4 * w, 4 * h};
    FillRect(large, &all, brush(large, around));
    SelectObject(large, brush(large, fill));
    RoundRect(large, 0, 0, 4 * w, 4 * h, 8 * corner, 8 * corner);
    SetStretchBltMode(dc, HALFTONE);
    StretchBlt(dc, x, y, w, h, large, 0, 0, 4 * w, 4 * h, SRCCOPY);
    for (const HGDIOBJ object : old) DeleteObject(SelectObject(large, object));
    DeleteDC(large);
}

void Window::paint() {
    PAINTSTRUCT ps;
    const HDC dc = BeginPaint(window_, &ps);
    if (iconAt_.right) DrawIconEx(dc, iconAt_.left, iconAt_.top, icon_, iconAt_.right, iconAt_.bottom, 0, nullptr, DI_NORMAL);
    if (dotAt_.right) drawRound(dc, dotAt_.left, dotAt_.top, dotAt_.right, dotAt_.bottom, dotAt_.right / 2, background(), page_.dot, page_.dot);
    EndPaint(window_, &ps);
}

void Window::drawButton(const NMCUSTOMDRAW& button) {
    const bool quiet = button.hdr.idFrom == kDisconnect;
    const int state = button.uItemState & CDIS_SELECTED ? 2 : button.uItemState & CDIS_HOT ? 1 : 0;
    const COLORREF fill = quiet ? std::array{RGB(255, 255, 255), RGB(253, 242, 241), RGB(250, 228, 226)}[state]
                                : std::array{kGreen, RGB(9, 104, 74), RGB(7, 88, 62)}[state];
    RECT at = button.rc;
    const COLORREF text = quiet ? kRed : RGB(255, 255, 255);
    drawRound(button.hdc, 0, 0, at.right, at.bottom, px(6), background(), fill, quiet ? RGB(217, 180, 177) : fill);
    if (button.uItemState & CDIS_FOCUS && !(SendMessageW(button.hdr.hwndFrom, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS))
        drawRound(button.hdc, px(3), px(3), at.right - px(6), at.bottom - px(6), px(4), fill, fill, text);
    SetBkMode(button.hdc, TRANSPARENT);
    SetTextColor(button.hdc, text);
    DrawTextW(button.hdc, page_[int(button.hdr.idFrom)].c_str(), -1, &at, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
}

void Window::press(int button) {
    if (button == kDisconnect) host_.disconnect();
    if (button == kNewLink) host_.newLink();
    if (button != kCopy) return;
    copyError_.clear();
    if (host_.copyLink(&copyError_)) copiedUntil_ = GetTickCount64() + 2000;
    refresh();
}

// The person who helps types on this computer too. Their keys must not end the connection.
bool Window::isIgnored(const MSG& message) const {
    const UINT kind = message.message; // characters only follow from these
    if (kind != WM_KEYDOWN && kind != WM_KEYUP && kind != WM_SYSKEYDOWN && kind != WM_SYSKEYUP) return false;
    INPUT_MESSAGE_SOURCE source{};
    return message.wParam == VK_ESCAPE || (page_.isConnected && (!GetCurrentInputMessageSource(&source) || source.originId != IMO_HARDWARE));
}

INT_PTR Window::on(UINT message, WPARAM w, LPARAM l) {
    switch (message) {
    case WM_TIMER:
        refresh();
        return TRUE;
    case WM_COMMAND:
        if (HIWORD(w) == BN_CLICKED) press(LOWORD(w));
        if (HIWORD(w) == EN_SETFOCUS) PostMessageW(HWND(l), EM_SETSEL, 0, 0); // a dialog selects the whole text
        return TRUE;
    case WM_NOTIFY: {
        const NMHDR& from = *reinterpret_cast<NMHDR*>(l);
        if (from.code == NM_CUSTOMDRAW && from.idFrom != kLinks && !hasContrastTheme()) {
            drawButton(*reinterpret_cast<NMCUSTOMDRAW*>(l));
            SetWindowLongPtrW(window_, DWLP_MSGRESULT, CDRF_SKIPDEFAULT);
        } else if (from.code == NM_CLICK || from.code == NM_RETURN) {
            const std::wstring licenses = fs::join(host_.folder(), L"LICENSES.txt");
            const wchar_t* opened = reinterpret_cast<NMLINK*>(l)->item.iLink ? licenses.c_str() : L"https://github.com/phenome/tailremote";
            ShellExecuteW(window_, nullptr, opened, nullptr, nullptr, SW_SHOWNORMAL);
        }
        return TRUE;
    }
    case WM_CTLCOLORDLG:
        return INT_PTR(brush(HDC(w), background()));
    case WM_CTLCOLORSTATIC:
        SetTextColor(HDC(w), hasContrastTheme() ? GetSysColor(COLOR_WINDOWTEXT) : kControls[GetDlgCtrlID(HWND(l)) - kStatus].color);
        SetBkMode(HDC(w), TRANSPARENT);
        return INT_PTR(brush(HDC(w), background()));
    case WM_PAINT:
        paint();
        return TRUE;
    case WM_DPICHANGED: {
        const RECT& there = *reinterpret_cast<RECT*>(l);
        SetWindowPos(window_, nullptr, there.left, there.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        setDpi(LOWORD(w));
        return TRUE;
    }
    case WM_CLOSE:
        DestroyWindow(window_);
        return TRUE;
    case WM_DESTROY:
        PostQuitMessage(0);
        return TRUE;
    }
    return FALSE;
}

void Window::run() {
    const HINSTANCE program = GetModuleHandleW(nullptr);
    const INITCOMMONCONTROLSEX links{sizeof(links), ICC_LINK_CLASS};
    InitCommonControlsEx(&links);
    const struct { DLGTEMPLATE dialog; WORD menu, type, title; } empty{{WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN}};
    static Window* self = this;
    window_ = CreateDialogIndirectParamW(program, &empty.dialog, nullptr, [](HWND, UINT message, WPARAM w, LPARAM l) {
        return self->window_ ? self->on(message, w, l) : FALSE;
    }, 0);
    SetWindowTextW(window_, kName);
    SetWindowThemeNonClientAttributes(window_, WTNCA_NODRAWCAPTION | WTNCA_NODRAWICON, WTNCA_NODRAWCAPTION | WTNCA_NODRAWICON);
    if (const COLORREF white = RGB(255, 255, 255); !hasContrastTheme()) DwmSetWindowAttribute(window_, DWMWA_CAPTION_COLOR, &white, sizeof(white));
    SetDialogDpiChangeBehavior(window_, DDC_DISABLE_ALL, DDC_DISABLE_ALL);
    for (int id = kStatus; id < kEnd; ++id) {
        const auto& kind = kControls[id - kStatus];
        CreateWindowExW(0, kind.type, L"", WS_CHILD | kind.style, 0, 0, 0, 0, window_, HMENU(INT_PTR(id)), program, nullptr);
    }

    // A screen reader says when the text changes. The title has all of it.
    VARIANT polite{};
    polite.vt = VT_I4;
    polite.lVal = Polite;
    if (SUCCEEDED(CoCreateInstance(CLSID_AccPropServices, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&reader_))))
        reader_->SetHwndProp(control(kTitle), DWORD(OBJID_CLIENT), CHILDID_SELF, LiveSetting_Property_GUID, polite);

    // At the right of the screen it was opened on, where it covers little.
    POINT cursor{};
    GetCursorPos(&cursor);
    MONITORINFO monitor{sizeof(monitor)};
    GetMonitorInfoW(MonitorFromPoint(cursor, MONITOR_DEFAULTTOPRIMARY), &monitor);
    const RECT& free = monitor.rcWork;
    SetWindowPos(window_, nullptr, free.left, free.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    setDpi(GetDpiForWindow(window_));
    RECT size;
    GetWindowRect(window_, &size);
    SetWindowPos(window_, nullptr, free.right - (size.right - size.left) - px(24), (free.top + free.bottom - (size.bottom - size.top)) / 2,
                 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    refresh();
    ShowWindow(window_, SW_SHOWNORMAL);
    SetFocus(control(kTitle)); // until there is a button

    SetTimer(window_, 1, 200, nullptr);
    for (MSG message; GetMessageW(&message, nullptr, 0, 0) > 0;) {
        if (isIgnored(message) || IsDialogMessageW(window_, &message)) continue;
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    std::thread([] { // whatever hangs, nothing stays behind
        Sleep(5000);
        TerminateProcess(GetCurrentProcess(), 1);
    }).detach();
}
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    // Windows' own DLLs, not one that lies next to this file in Downloads. Assist.cmake does it for the first ones.
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const auto& texts = tv::assist::textsFor(tv::assist::languages());
    if (!LoadLibraryW(L"mfplat.dll")) FatalAppExitW(0, texts.noMedia);
    const HANDLE running = CreateMutexW(nullptr, FALSE, L"Local\\TailRemote.Assist");
    while (WaitForSingleObject(running, 100) == WAIT_TIMEOUT) {
        if (const HWND first = FindWindowW(L"#32770", tv::assist::kName)) {
            ShowWindow(first, SW_RESTORE);
            SetForegroundWindow(first);
            return 0;
        }
    }
    tv::assist::Window(texts).run();
    return 0;
}
