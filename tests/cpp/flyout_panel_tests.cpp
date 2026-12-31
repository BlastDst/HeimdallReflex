#include "../../src/ui/flyout_panel.hpp"
#include "../../src/ui/theme.hpp"

#include <iostream>
#include <stdexcept>

namespace {

void expect(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

} // namespace

int main() {
    using heimdall::ConnectionState;
    using heimdall::FlyoutAction;
    using heimdall::FlyoutPanel;
    const auto state = ConnectionState::AttachedStandby;
    expect(FlyoutPanel::actionAt({285, 95}, state) == FlyoutAction::ToggleEnabled, "Master switch");
    expect(FlyoutPanel::actionAt({285, 95}, ConnectionState::VersionMismatch) == FlyoutAction::None,
           "Version mismatch blocks master switch");
    expect(FlyoutPanel::actionAt({285, 95}, ConnectionState::WaitingForHero) == FlyoutAction::None,
           "Waiting for hero blocks master switch");
    expect(FlyoutPanel::actionAt({285, 95}, ConnectionState::WaitingForHero, true) == FlyoutAction::ToggleEnabled,
           "Pending automatic enable can be cancelled from master switch");
    expect(FlyoutPanel::actionAt({73, 179}, state) == FlyoutAction::SelectAutomatic, "Automatic mode");
    expect(FlyoutPanel::actionAt({218, 179}, state) == FlyoutAction::SelectOnBlock, "Block mode");
    expect(FlyoutPanel::actionAt({285, 240}, state) == FlyoutAction::ToggleDirection, "Direction switch");
    expect(FlyoutPanel::actionAt({285, 292}, state) == FlyoutAction::ToggleSound, "Sound switch");
    expect(FlyoutPanel::actionAt({267, 349}, state) == FlyoutAction::Quit, "Quit action");
    expect(FlyoutPanel::actionAt({310, 375}, state) == FlyoutAction::None, "Blank margin");

    Microsoft::WRL::ComPtr<IDWriteFactory> writeFactory;
    expect(SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_ISOLATED, __uuidof(IDWriteFactory),
                                        reinterpret_cast<IUnknown**>(writeFactory.GetAddressOf()))),
           "Create DirectWrite test factory");
    FlyoutPanel panel(*writeFactory.Get());
    Microsoft::WRL::ComPtr<ID2D1Factory> factory;
    expect(SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory.GetAddressOf())),
           "Create Direct2D test factory");
    const HDC dc = CreateCompatibleDC(nullptr);
    expect(dc != nullptr, "Create test DC");

    for (int dpi : {96, 120, 144, 192}) {
        const int width = MulDiv(heimdall::theme::panelWidth, dpi, 96);
        const int height = MulDiv(heimdall::theme::panelHeight, dpi, 96);
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = -height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        void* rawPixels;
        const HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &rawPixels, nullptr, 0);
        expect(bitmap != nullptr, "Create flyout bitmap");
        const auto original = SelectObject(dc, bitmap);
        expect(original != nullptr, "Select flyout bitmap");
        const auto properties = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_SOFTWARE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
            static_cast<float>(dpi), static_cast<float>(dpi));
        Microsoft::WRL::ComPtr<ID2D1DCRenderTarget> target;
        expect(SUCCEEDED(factory->CreateDCRenderTarget(&properties, target.GetAddressOf())),
               "Create flyout render target");
        const RECT region{0, 0, width, height};
        expect(SUCCEEDED(target->BindDC(dc, &region)), "Bind flyout render target");
        const auto* pixels = static_cast<const std::uint32_t*>(rawPixels);
        const auto pixel = [&](int x, int y) {
            return pixels[MulDiv(y, dpi, 96) * width + MulDiv(x, dpi, 96)] & 0xffffff;
        };

        heimdall::UiStateSnapshot snapshot;
        for (auto drawState : {ConnectionState::WaitingForGame, ConnectionState::WaitingForHero,
                               ConnectionState::PrivilegeDenied, ConnectionState::VersionMismatch,
                               ConnectionState::AttachedStandby, ConnectionState::Armed}) {
            snapshot.conn = drawState;
            snapshot.enabled = drawState == ConnectionState::Armed;
            target->BeginDraw();
            panel.draw(*target.Get(), snapshot);
            expect(SUCCEEDED(target->EndDraw()), "Draw flyout");
            GdiFlush();
            expect(pixel(2, 2) == heimdall::theme::panel, "Flyout background");
            expect(pixel(200, 81) == (snapshot.enabled ? 0x342B22 : heimdall::theme::card),
                   "Master switch state color");
            expect(pixel(218, 352) == heimdall::theme::card, "Quit stays inside the flyout");
            expect(pixel(156, 0) == (snapshot.enabled ? heimdall::theme::gold : heimdall::theme::borderIdle),
                   "Flyout outer border reflects enabled state");
        }
        snapshot.conn = ConnectionState::WaitingForHero;
        snapshot.enabled = false;
        for (const bool pending : {true, false}) {
            snapshot.pendingEnable = pending;
            target->BeginDraw(); panel.draw(*target.Get(), snapshot);
            expect(SUCCEEDED(target->EndDraw()), "Draw pending/cancelled switch");
            GdiFlush();
            expect(pixel(269, 83) == (pending ? heimdall::theme::gold : 0x303849),
                   "Pending automatic enable and cancellation change switch pixels");
        }
        target.Reset();
        SelectObject(dc, original);
        DeleteObject(bitmap);
    }
    DeleteDC(dc);
    std::cout << "Flyout: hit tests and six states at 100%, 125%, 150%, 200% passed\n";
}
