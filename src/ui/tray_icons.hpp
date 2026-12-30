#pragma once

#include "../core/types.hpp"

#include <windows.h>
#include <d2d1.h>

namespace heimdall {

// Draws the same badge on the tray and in the flyout header.
void drawShield(ID2D1RenderTarget& target, ConnectionState state, D2D1_RECT_F bounds);

// The caller owns the returned icon and releases it with DestroyIcon.
[[nodiscard]] HICON createTrayIcon(ID2D1Factory& factory, ConnectionState state, int size);

} // namespace heimdall
