#pragma once
#include "../core/app_controller.hpp"
#include "flyout_panel.hpp"
#include <shellapi.h>
#include <functional>

namespace heimdall {

class TrayHost {
public:
    TrayHost(HINSTANCE instance, AppController& controller);
    ~TrayHost();
    int run();
private:
    static LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
    LRESULT message(UINT message, WPARAM wParam, LPARAM lParam);
    void refresh(bool recreate = false);
    void show();
    void updateWindowRegion();
    void menu();
    bool acceptsMenuMessage() const;
    void action(FlyoutAction action);
    void paint();
    void stop();
    HINSTANCE instance_;
    AppController& controller_;
    HWND window_ = nullptr;
    NOTIFYICONDATAW icon_{};
    UINT taskbarCreated_ = 0;
    bool quitting_ = false;
    bool iconAdded_ = false;
    bool hasSystemRoundedCorners_ = false;
    bool doubleClickUp_ = false;
    bool menuOpen_ = false;
    DWORD menuClosedAt_ = 0;
    UiStateSnapshot lastPanelState_;
    ConnectionState iconState_ = ConnectionState::WaitingForGame;
    std::wstring lastTip_;
    Microsoft::WRL::ComPtr<ID2D1Factory> d2d_;
    Microsoft::WRL::ComPtr<IDWriteFactory> write_;
    Microsoft::WRL::ComPtr<ID2D1HwndRenderTarget> target_;
    std::unique_ptr<FlyoutPanel> panel_;
    std::exception_ptr failure_;
};

} // namespace heimdall
