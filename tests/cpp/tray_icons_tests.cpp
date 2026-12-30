#include "../../src/ui/tray_icons.hpp"

#include <iostream>
#include <stdexcept>
#include <utility>
#include <vector>
#include <wrl/client.h>

namespace {

void expect(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

} // namespace

int main() {
    using heimdall::ConnectionState;
    Microsoft::WRL::ComPtr<ID2D1Factory> factory;
    expect(SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory.GetAddressOf())),
           "Create Direct2D test factory");
    const HDC dc = CreateCompatibleDC(nullptr);
    expect(dc != nullptr, "Create test DC");

    for (int size : {16, 24, 32}) {
        std::vector<std::vector<std::uint32_t>> variants;
        for (auto state : {ConnectionState::WaitingForGame, ConnectionState::AttachedStandby,
                           ConnectionState::Armed, ConnectionState::VersionMismatch}) {
            const HICON icon = heimdall::createTrayIcon(*factory.Get(), state, size);
            ICONINFO info{};
            expect(GetIconInfo(icon, &info), "Read test icon");
            BITMAPINFO bitmap{};
            bitmap.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            bitmap.bmiHeader.biWidth = size;
            bitmap.bmiHeader.biHeight = -size;
            bitmap.bmiHeader.biPlanes = 1;
            bitmap.bmiHeader.biBitCount = 32;
            bitmap.bmiHeader.biCompression = BI_RGB;
            std::vector<std::uint32_t> pixels(size * size);
            const int lines = GetDIBits(dc, info.hbmColor, 0, size, pixels.data(), &bitmap, DIB_RGB_COLORS);
            DeleteObject(info.hbmColor);
            DeleteObject(info.hbmMask);
            DestroyIcon(icon);

            expect(lines == size, "Read expected icon size");
            expect(pixels.front() == 0, "Icon corner is transparent");
            expect((pixels[size * (size / 2) + size / 2] >> 24) == 0xff, "Shield is opaque");
            for (const auto& variant : variants) {
                expect(variant != pixels, "Icon state has distinct pixels");
            }
            variants.push_back(std::move(pixels));
        }
    }
    DeleteDC(dc);
    std::cout << "Tray icons: four states at 16, 24, and 32 px passed\n";
}
