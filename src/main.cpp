#include "core/app_controller.hpp"
#include "core/win32_error.hpp"
#include "ui/tray_host.hpp"
#include <array>
#include <fstream>

using namespace heimdall;

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    std::filesystem::path directory;
    HANDLE singleton = nullptr;
    try {
        std::array<wchar_t, 32768> path{};
        const auto length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (!length || length == path.size()) throw win32Error("GetModuleFileNameW");
        directory = std::filesystem::path(path.data()).parent_path();
        singleton = CreateMutexW(nullptr, FALSE, L"Local\\HeimdallReflex_SingleInstance");
        if (!singleton) throw win32Error("CreateMutexW");
        if (GetLastError() == ERROR_ALREADY_EXISTS) {
            const auto existing = FindWindowW(L"HeimdallReflex_TrayHost", nullptr);
            if (existing) PostMessageW(existing, WM_APP + 2, 0, 0);
            CloseHandle(singleton); return 0;
        }
        if (!SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) &&
            GetLastError() != ERROR_ACCESS_DENIED)
            throw win32Error("SetProcessDpiAwarenessContext");
        const auto result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (FAILED(result)) throw std::runtime_error("CoInitializeEx failed");
        int exit;
        { AppController controller(directory); TrayHost host(instance, controller); exit = host.run(); }
        CoUninitialize(); CloseHandle(singleton);
        return exit;
    } catch (const std::exception& error) {
        if (!directory.empty()) std::ofstream(directory / "HeimdallReflex.log", std::ios::app) << error.what() << '\n';
        const auto length = MultiByteToWideChar(CP_UTF8, 0, error.what(), -1, nullptr, 0);
        std::wstring text(length, L'\0');
        MultiByteToWideChar(CP_UTF8, 0, error.what(), -1, text.data(), length);
        MessageBoxW(nullptr, (text + L"\n\n错误已记录。若存在 recovery.bin，请保留它并重新打开工具恢复。").c_str(),
            L"HeimdallReflex", MB_OK | MB_ICONERROR);
        if (singleton) CloseHandle(singleton);
        return 1;
    }
}
