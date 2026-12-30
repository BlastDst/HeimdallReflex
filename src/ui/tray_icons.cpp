#include "tray_icons.hpp"
#include "theme.hpp"

#include <stdexcept>
#include <system_error>
#include <vector>
#include <wrl/client.h>

namespace heimdall {
namespace {

using Microsoft::WRL::ComPtr;

void check(HRESULT result, const char* operation) {
    if (FAILED(result)) throw std::system_error(result, std::system_category(), operation);
}

struct TrayBitmap {
    HDC dc = nullptr;
    HBITMAP color = nullptr;
    HBITMAP mask = nullptr;
    HGDIOBJ original = nullptr;

    ~TrayBitmap() {
        if (original) SelectObject(dc, original);
        if (mask) DeleteObject(mask);
        if (color) DeleteObject(color);
        if (dc) DeleteDC(dc);
    }
};

struct ShieldColors {
    std::uint32_t fill;
    std::uint32_t outline;
    std::uint32_t rune;
};

ShieldColors shieldColors(ConnectionState state) {
    switch (state) {
        case ConnectionState::WaitingForGame:
        case ConnectionState::WaitingForHero:
            return {0x232934, theme::slate, theme::slate};
        case ConnectionState::AttachedStandby:
            return {0x1E242E, 0xB9944E, theme::secondary};
        case ConnectionState::Armed:
            return {theme::gold, theme::goldBright, 0x302214};
        case ConnectionState::VersionMismatch:
        case ConnectionState::PrivilegeDenied:
            return {0x2D1A1E, theme::error, 0xF69C9C};
    }
    throw std::logic_error("Unknown shield state");
}

} // namespace

void drawShield(ID2D1RenderTarget& target, ConnectionState state, D2D1_RECT_F bounds) {
    const auto colors = shieldColors(state);
    const float scale = (bounds.right - bounds.left) / 24;
    const auto point = [&](float x, float y) {
        return D2D1::Point2F(bounds.left + x * scale, bounds.top + y * scale);
    };
    ComPtr<ID2D1Factory> factory;
    target.GetFactory(factory.GetAddressOf());
    ComPtr<ID2D1PathGeometry> outline;
    check(factory->CreatePathGeometry(outline.GetAddressOf()), "Create shield outline");
    ComPtr<ID2D1GeometrySink> sink;
    check(outline->Open(sink.GetAddressOf()), "Open shield outline");
    sink->BeginFigure(point(12, 2.5f), D2D1_FIGURE_BEGIN_FILLED);
    sink->AddLine(point(4.5f, 5.6f));
    sink->AddLine(point(4.5f, 11.8f));
    sink->AddBezier(D2D1::BezierSegment(point(4.5f, 16.5f), point(7.7f, 20.5f), point(12, 22)));
    sink->AddBezier(D2D1::BezierSegment(point(16.3f, 20.5f), point(19.5f, 16.5f), point(19.5f, 11.8f)));
    sink->AddLine(point(19.5f, 5.6f));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    check(sink->Close(), "Close shield outline");

    ComPtr<ID2D1SolidColorBrush> brush;
    check(target.CreateSolidColorBrush(D2D1::ColorF(colors.fill), brush.GetAddressOf()), "Create shield brush");
    target.FillGeometry(outline.Get(), brush.Get());
    brush->SetColor(D2D1::ColorF(colors.outline));
    target.DrawGeometry(outline.Get(), brush.Get(), 1.8f * scale);
    brush->SetColor(D2D1::ColorF(colors.rune));

    if (state == ConnectionState::VersionMismatch || state == ConnectionState::PrivilegeDenied) {
        target.DrawLine(point(9.5f, 9.5f), point(14.5f, 14.5f), brush.Get(), 1.8f * scale);
        target.DrawLine(point(14.5f, 9.5f), point(9.5f, 14.5f), brush.Get(), 1.8f * scale);
    } else {
        target.DrawLine(point(12, 7.2f), point(12, 16.8f), brush.Get(), 1.6f * scale);
        target.DrawLine(point(9, 10.2f), point(12, 7.2f), brush.Get(), 1.6f * scale);
        target.DrawLine(point(15, 10.2f), point(12, 7.2f), brush.Get(), 1.6f * scale);
    }
    if (state == ConnectionState::AttachedStandby) {
        const auto dot = D2D1::Ellipse(point(18.2f, 18.2f), 3.4f * scale, 3.4f * scale);
        brush->SetColor(D2D1::ColorF(theme::connected));
        target.FillEllipse(dot, brush.Get());
        brush->SetColor(D2D1::ColorF(theme::well));
        target.DrawEllipse(dot, brush.Get(), 1.4f * scale);
    }
}

HICON createTrayIcon(ID2D1Factory& factory, ConnectionState state, int size) {
    TrayBitmap bitmap;
    bitmap.dc = CreateCompatibleDC(nullptr);
    if (!bitmap.dc) throw std::runtime_error("Create tray icon DC failed");
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = size;
    info.bmiHeader.biHeight = -size;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* pixels;
    bitmap.color = CreateDIBSection(bitmap.dc, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
    if (!bitmap.color) throw std::runtime_error("Create tray icon color bitmap failed");

    bitmap.original = SelectObject(bitmap.dc, bitmap.color);
    if (!bitmap.original) throw std::runtime_error("Select tray icon bitmap failed");
    const auto properties = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96, 96);
    ComPtr<ID2D1DCRenderTarget> target;
    check(factory.CreateDCRenderTarget(&properties, target.GetAddressOf()), "Create tray icon render target");
    const RECT rect{0, 0, size, size};
    check(target->BindDC(bitmap.dc, &rect), "Bind tray icon DC");
    target->BeginDraw();
    target->Clear(D2D1::ColorF(0u, 0.0f));
    drawShield(*target.Get(), state, D2D1::RectF(0, 0, static_cast<float>(size), static_cast<float>(size)));
    check(target->EndDraw(), "Draw tray icon");

    GdiFlush();
    const auto* color = static_cast<const std::uint32_t*>(pixels);
    const int maskStride = ((size + 15) / 16) * 2;
    std::vector<std::uint8_t> mask(maskStride * size);
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            if ((color[y * size + x] >> 24) == 0) {
                mask[y * maskStride + x / 8] |= 0x80 >> (x % 8);
            }
        }
    }
    bitmap.mask = CreateBitmap(size, size, 1, 1, mask.data());
    if (!bitmap.mask) throw std::runtime_error("Create tray icon mask failed");
    ICONINFO iconInfo{TRUE, 0, 0, bitmap.mask, bitmap.color};
    const HICON icon = CreateIconIndirect(&iconInfo);
    if (!icon) throw std::system_error(GetLastError(), std::system_category(), "Create tray icon");
    return icon;
}

} // namespace heimdall
