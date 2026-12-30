#pragma once
#include <windows.h>
#include <stdexcept>
#include <string>

namespace heimdall {
class Win32Error : public std::runtime_error {
public:
    Win32Error(const char* operation, DWORD value)
        : std::runtime_error(std::string(operation) + " failed (Win32 " + std::to_string(value) + ")"), code(value) {}
    DWORD code;
};
inline Win32Error win32Error(const char* operation, DWORD code = GetLastError()) { return {operation, code}; }
} // namespace heimdall
