#include "tray_host.hpp"
#include "tray_icons.hpp"
#include "theme.hpp"
#include "../core/win32_error.hpp"
#include <dwmapi.h>
#include <windowsx.h>
#include <algorithm>
#include <cmath>

namespace heimdall {
namespace {
constexpr UINT trayMessage = WM_APP + 1, wakeMessage = WM_APP + 2;
constexpr UINT_PTR pollTimer = 1, clickTimer = 2, dismissTimer = 3, contextTimer = 4;
constexpr wchar_t className[] = L"HeimdallReflex_TrayHost";
void check(HRESULT result, const char* operation) {
    if (FAILED(result)) throw std::runtime_error(std::string(operation) + ": " + std::to_string(result));
}
unsigned windowDpi(HWND window) {
    const auto dpi = GetDpiForWindow(window);
    return dpi ? dpi : 96;
}
POINT clampToWorkArea(POINT point, int width, int height, const RECT& work, int margin) {
    const auto xMargin = std::min<LONG>(margin, std::max<LONG>(0, work.right - work.left - width) / 2);
    const auto yMargin = std::min<LONG>(margin, std::max<LONG>(0, work.bottom - work.top - height) / 2);
    const auto left = work.left + xMargin, top = work.top + yMargin;
    point.x = std::clamp(point.x, left, std::max(left, work.right - width - xMargin));
    point.y = std::clamp(point.y, top, std::max(top, work.bottom - height - yMargin));
    return point;
}
DWORD WINAPI playTone(void* value) {
    const auto enabled = reinterpret_cast<UINT_PTR>(value) != 0;
    Beep(enabled ? 880 : 440, enabled ? 55 : 65);
    return 0;
}
}

TrayHost::TrayHost(HINSTANCE instance, AppController& controller) : instance_(instance), controller_(controller) {
    check(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d_.GetAddressOf()), "D2D1CreateFactory");
    check(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(write_.GetAddressOf())), "DWriteCreateFactory");
    panel_ = std::make_unique<FlyoutPanel>(*write_.Get());
    WNDCLASSEXW cls{}; cls.cbSize = sizeof(cls); cls.lpfnWndProc = windowProc;
    cls.hInstance = instance_; cls.lpszClassName = className;
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW); cls.style = CS_DBLCLKS;
    if (!RegisterClassExW(&cls)) throw win32Error("RegisterClassExW");
    window_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, className, L"HeimdallReflex",
        WS_POPUP, 0, 0, 312, 376, nullptr, nullptr, instance_, this);
    if (!window_) throw win32Error("CreateWindowExW");
    const DWORD rounded = 2, dark = 1;
    hasSystemRoundedCorners_ = SUCCEEDED(DwmSetWindowAttribute(window_, 33, &rounded, sizeof(rounded)));
    if (FAILED(DwmSetWindowAttribute(window_, 20, &dark, sizeof(dark))))
        DwmSetWindowAttribute(window_, 19, &dark, sizeof(dark));
    taskbarCreated_ = RegisterWindowMessageW(L"TaskbarCreated");
    icon_.cbSize = sizeof(icon_); icon_.hWnd = window_; icon_.uID = 1;
    icon_.uCallbackMessage = trayMessage;
    controller_.poll(); refresh();
    if (!SetTimer(window_, pollTimer, 1000, nullptr)) throw win32Error("SetTimer(poll)");
    const auto& config = controller_.config();
    if (config.hotkeyVk && !RegisterHotKey(window_, 1, config.hotkeyMods | MOD_NOREPEAT, config.hotkeyVk))
        throw win32Error("RegisterHotKey: configured hotkey is unavailable");
}

TrayHost::~TrayHost() {
    UnregisterHotKey(window_, 1);
    if (iconAdded_) Shell_NotifyIconW(NIM_DELETE, &icon_);
    if (icon_.hIcon) DestroyIcon(icon_.hIcon);
    if (window_) DestroyWindow(window_);
    UnregisterClassW(className, instance_);
}

void TrayHost::refresh(bool recreate) {
    const auto& state = controller_.state();
    const bool add = !iconAdded_ || recreate;
    const bool stateChanged = state.conn != iconState_;
    if (!icon_.hIcon || stateChanged) {
        const auto next = createTrayIcon(*d2d_.Get(), state.conn, GetSystemMetrics(SM_CXSMICON));
        if (icon_.hIcon) DestroyIcon(icon_.hIcon);
        icon_.hIcon = next; iconState_ = state.conn;
    }
    const auto text = L"HeimdallReflex · " + state.statusHeadline;
    const bool tipChanged = text != lastTip_;
    if (add || stateChanged || tipChanged) {
        wcsncpy_s(icon_.szTip, text.c_str(), _TRUNCATE);
        lastTip_ = text;
        icon_.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP | NIF_SHOWTIP;
        if (!Shell_NotifyIconW(add ? NIM_ADD : NIM_MODIFY, &icon_))
            throw win32Error("Shell_NotifyIconW");
        iconAdded_ = true;
        if (add) {
            icon_.uVersion = NOTIFYICON_VERSION_4;
            if (!Shell_NotifyIconW(NIM_SETVERSION, &icon_)) throw win32Error("Shell_NotifyIconW(version)");
        }
    }
    if (state != lastPanelState_) {
        lastPanelState_ = state;
        if (IsWindowVisible(window_)) InvalidateRect(window_, nullptr, FALSE);
    }
}

void TrayHost::show() {
    NOTIFYICONIDENTIFIER id{}; id.cbSize = sizeof(id); id.hWnd = window_; id.uID = 1;
    RECT iconRect{};
    if (FAILED(Shell_NotifyIconGetRect(&id, &iconRect))) {
        POINT cursor{};
        if (GetCursorPos(&cursor)) {
            iconRect = {cursor.x, cursor.y, cursor.x, cursor.y};
        } else {
            MONITORINFO fallback{}; fallback.cbSize = sizeof(fallback);
            if (!GetMonitorInfoW(MonitorFromWindow(nullptr, MONITOR_DEFAULTTOPRIMARY), &fallback))
                throw win32Error("GetMonitorInfoW");
            iconRect = {fallback.rcWork.right, fallback.rcWork.bottom,
                        fallback.rcWork.right, fallback.rcWork.bottom};
        }
    }
    const auto monitor = MonitorFromRect(&iconRect, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info{}; info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(monitor, &info)) throw win32Error("GetMonitorInfoW");
    // Move to the tray's monitor first so GetDpiForWindow reflects that monitor.
    SetWindowPos(window_, nullptr, iconRect.left, iconRect.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    const auto scale = windowDpi(window_) / 96.0f;
    const auto width = static_cast<int>(std::lround(312 * scale));
    const auto height = static_cast<int>(std::lround(376 * scale));
    const auto margin = static_cast<int>(std::lround(10 * scale));
    int x = iconRect.right - width;
    int y = info.rcWork.bottom - height - margin;
    if (iconRect.bottom <= info.rcWork.top) y = info.rcWork.top + margin;
    if (iconRect.right <= info.rcWork.left) x = info.rcWork.left + margin;
    if (iconRect.left >= info.rcWork.right) x = info.rcWork.right - width - margin;
    const auto point = clampToWorkArea({x, y}, width, height, info.rcWork, margin);
    if (!SetWindowPos(window_, HWND_TOPMOST, point.x, point.y, width, height, SWP_NOACTIVATE | SWP_SHOWWINDOW))
        throw win32Error("SetWindowPos(flyout)");
    updateWindowRegion();
    if (!SetTimer(window_, dismissTimer, 100, nullptr)) throw win32Error("SetTimer(dismiss)");
    InvalidateRect(window_, nullptr, FALSE);
}

void TrayHost::updateWindowRegion() {
    if (hasSystemRoundedCorners_) return;
    RECT rect{};
    if (!GetWindowRect(window_, &rect)) throw win32Error("GetWindowRect");
    const auto diameter = static_cast<int>(MulDiv(24, static_cast<int>(windowDpi(window_)), 96));
    HRGN region = CreateRoundRectRgn(0, 0, rect.right - rect.left + 1, rect.bottom - rect.top + 1,
                                     diameter, diameter);
    if (!region || !SetWindowRgn(window_, region, TRUE)) {
        if (region) DeleteObject(region);
        throw win32Error("SetWindowRgn");
    }
}

void TrayHost::paint() {
    PAINTSTRUCT paint{}; BeginPaint(window_, &paint);
    RECT client{}; GetClientRect(window_, &client);
    const auto dpi = static_cast<float>(windowDpi(window_));
    if (!target_) {
        auto properties = D2D1::RenderTargetProperties(); properties.dpiX = properties.dpiY = dpi;
        check(d2d_->CreateHwndRenderTarget(properties, D2D1::HwndRenderTargetProperties(window_,
            D2D1::SizeU(client.right, client.bottom)), target_.GetAddressOf()), "CreateHwndRenderTarget");
    }
    target_->SetDpi(dpi, dpi);
    check(target_->Resize(D2D1::SizeU(client.right, client.bottom)), "Resize flyout");
    target_->BeginDraw(); panel_->draw(*target_.Get(), controller_.state());
    const auto result = target_->EndDraw();
    EndPaint(window_, &paint);
    if (result == static_cast<HRESULT>(D2DERR_RECREATE_TARGET)) {
        target_.Reset();
        if (IsWindowVisible(window_)) InvalidateRect(window_, nullptr, FALSE);
    }
    else check(result, "Draw flyout");
}

void TrayHost::action(FlyoutAction value) {
    const auto wasEnabled = controller_.state().enabled;
    auto config = controller_.config();
    switch (value) {
    case FlyoutAction::ToggleEnabled: controller_.toggle(); break;
    case FlyoutAction::SelectAutomatic: config.mode = ParryMode::AutoPerfectParry; controller_.configure(config); break;
    case FlyoutAction::SelectOnBlock: config.mode = ParryMode::AlwaysPerfectOnBlock; controller_.configure(config); break;
    case FlyoutAction::ToggleDirection: config.omniDirectional = !config.omniDirectional; controller_.configure(config); break;
    case FlyoutAction::ToggleSound: config.soundFeedback = !config.soundFeedback; controller_.configure(config); break;
    case FlyoutAction::Quit: stop(); return;
    case FlyoutAction::None: return;
    }
    const auto enabled = controller_.state().enabled;
    if (config.soundFeedback && wasEnabled != enabled) {
        const auto thread = CreateThread(nullptr, 0, playTone, reinterpret_cast<void*>(UINT_PTR(enabled)), 0, nullptr);
        if (!thread) throw win32Error("CreateThread(tone)");
        CloseHandle(thread);
    }
    refresh();
}

bool TrayHost::acceptsMenuMessage() const {
    // Use the queued event's timestamp: a companion callback can be processed
    // only after the modal popup closes, even if it was posted much earlier.
    return !menuOpen_ && (!menuClosedAt_ || static_cast<LONG>(
        static_cast<DWORD>(GetMessageTime()) - menuClosedAt_) > 50);
}

void TrayHost::menu() {
    if (!acceptsMenuMessage()) return;
    const auto popup = CreatePopupMenu();
    if (!popup) throw win32Error("CreatePopupMenu");
    const auto& state = controller_.state();
    AppendMenuW(popup, MF_STRING | MF_DISABLED, 0, state.statusHeadline.c_str());
    AppendMenuW(popup, MF_SEPARATOR, 0, nullptr);
    const auto available = state.conn == ConnectionState::AttachedStandby || state.conn == ConnectionState::Armed || state.pendingEnable;
    AppendMenuW(popup, MF_STRING | (state.enabled ? MF_CHECKED : 0) | (available ? 0 : MF_GRAYED), 1,
                state.enabled ? L"关闭完美弹反" : state.pendingEnable ? L"取消自动开启" : L"启用完美弹反");
    AppendMenuW(popup, MF_STRING | (state.mode == ParryMode::AutoPerfectParry ? MF_CHECKED : 0), 2, L"全自动完美弹反");
    AppendMenuW(popup, MF_STRING | (state.mode == ParryMode::AlwaysPerfectOnBlock ? MF_CHECKED : 0), 3, L"举盾必完美弹反 (LB/L1)");
    AppendMenuW(popup, MF_STRING | (state.omniDirectional ? MF_CHECKED : 0), 4, L"360° 全向招架");
    AppendMenuW(popup, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(popup, MF_STRING, 5, L"打开控制浮窗");
    AppendMenuW(popup, MF_STRING, 6, L"退出并恢复原判定");
    POINT cursor{}; GetCursorPos(&cursor);
    SetForegroundWindow(window_);
    menuOpen_ = true;
    const auto selected = TrackPopupMenu(popup, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
        cursor.x, cursor.y, 0, window_, nullptr);
    menuOpen_ = false;
    menuClosedAt_ = GetTickCount();
    DestroyMenu(popup); PostMessageW(window_, WM_NULL, 0, 0);
    switch (selected) {
    case 1: action(FlyoutAction::ToggleEnabled); break;
    case 2: action(FlyoutAction::SelectAutomatic); break;
    case 3: action(FlyoutAction::SelectOnBlock); break;
    case 4: action(FlyoutAction::ToggleDirection); break;
    case 5: show(); break;
    case 6: stop(); break;
    }
}

void TrayHost::stop() {
    quitting_ = true;
    controller_.requestStop();
    if (controller_.stopped()) PostQuitMessage(0);
    else refresh();
}

LRESULT TrayHost::message(UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == taskbarCreated_) { refresh(true); return 0; }
    switch (msg) {
    case WM_PAINT: paint(); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_DPICHANGED: {
        const auto* suggested = reinterpret_cast<const RECT*>(lParam);
        const auto width = MulDiv(312, LOWORD(wParam), 96), height = MulDiv(376, HIWORD(wParam), 96);
        MONITORINFO info{}; info.cbSize = sizeof(info);
        if (!GetMonitorInfoW(MonitorFromRect(suggested, MONITOR_DEFAULTTONEAREST), &info))
            throw win32Error("GetMonitorInfoW(DPI)");
        const auto point = clampToWorkArea({suggested->left, suggested->top}, width, height,
            info.rcWork, MulDiv(10, LOWORD(wParam), 96));
        if (!SetWindowPos(window_, nullptr, point.x, point.y, width, height,
            SWP_NOZORDER | SWP_NOACTIVATE)) throw win32Error("SetWindowPos(DPI)");
        target_.Reset();
        updateWindowRegion();
        return 0;
    }
    case WM_LBUTTONUP: {
        const auto scale = windowDpi(window_) / 96.0f;
        action(FlyoutPanel::actionAt(D2D1::Point2F(GET_X_LPARAM(lParam) / scale, GET_Y_LPARAM(lParam) / scale),
            controller_.state().conn, controller_.state().pendingEnable)); return 0;
    }
    case WM_HOTKEY: action(FlyoutAction::ToggleEnabled); return 0;
    case WM_CLOSE: stop(); return 0;
    case WM_QUERYENDSESSION: controller_.requestStop(); return controller_.stopped();
    case wakeMessage: show(); return 0;
    case trayMessage:
        switch (LOWORD(lParam)) {
        case WM_LBUTTONUP:
            if (doubleClickUp_) doubleClickUp_ = false;
            else if (!SetTimer(window_, clickTimer, GetDoubleClickTime(), nullptr)) throw win32Error("SetTimer(click)");
            break;
        case NIN_KEYSELECT: show(); break;
        case WM_LBUTTONDBLCLK:
            KillTimer(window_, clickTimer); doubleClickUp_ = true; action(FlyoutAction::ToggleEnabled); break;
        case WM_CONTEXTMENU:
            KillTimer(window_, contextTimer); menu(); break;
        case WM_RBUTTONUP:
            if (acceptsMenuMessage() && !SetTimer(window_, contextTimer, 50, nullptr))
                throw win32Error("SetTimer(context)");
            break;
        }
        return 0;
    case WM_TIMER:
        if (wParam == clickTimer) { KillTimer(window_, clickTimer); show(); }
        else if (wParam == contextTimer) { KillTimer(window_, contextTimer); menu(); }
        else if (wParam == pollTimer) {
            if (quitting_) stop(); else { controller_.poll(); refresh(); }
        } else if (wParam == dismissTimer && IsWindowVisible(window_)) {
            POINT point{}; GetCursorPos(&point);
            RECT rect{}; GetWindowRect(window_, &rect);
            if ((GetAsyncKeyState(VK_ESCAPE) & 0x8000) ||
                (((GetAsyncKeyState(VK_LBUTTON) | GetAsyncKeyState(VK_RBUTTON)) & 0x8000) && !PtInRect(&rect, point))) {
                ShowWindow(window_, SW_HIDE); KillTimer(window_, dismissTimer);
            }
        }
        return 0;
    }
    return DefWindowProcW(window_, msg, wParam, lParam);
}

LRESULT CALLBACK TrayHost::windowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* self = reinterpret_cast<TrayHost*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        self = static_cast<TrayHost*>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams);
        self->window_ = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    if (!self) return DefWindowProcW(window, message, wParam, lParam);
    // Exceptions cannot cross the OS callback. Preserve the original exception
    // and rethrow it from run(), where the application logs and terminates.
    try { return self->message(message, wParam, lParam); }
    catch (...) {
        self->failure_ = std::current_exception();
        PostQuitMessage(1); return 0;
    }
}

int TrayHost::run() {
    MSG message{};
    BOOL result;
    while ((result = GetMessageW(&message, nullptr, 0, 0)) > 0) {
        TranslateMessage(&message); DispatchMessageW(&message);
    }
    if (result == -1) throw win32Error("GetMessageW");
    if (failure_) std::rethrow_exception(failure_);
    return static_cast<int>(message.wParam);
}

} // namespace heimdall
