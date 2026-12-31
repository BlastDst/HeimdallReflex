#pragma once

#include "../core/types.hpp"

#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>

namespace heimdall {

enum class FlyoutAction {
    None,
    ToggleEnabled,
    SelectAutomatic,
    SelectOnBlock,
    ToggleDirection,
    ToggleSound,
    Quit,
};

class FlyoutPanel {
public:
    explicit FlyoutPanel(IDWriteFactory& factory);
    void draw(ID2D1RenderTarget& target, const UiStateSnapshot& state) const;
    [[nodiscard]] static FlyoutAction actionAt(D2D1_POINT_2F point, ConnectionState state, bool pendingEnable = false);

private:
    Microsoft::WRL::ComPtr<IDWriteTextFormat> title_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> label_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> small_;
};

} // namespace heimdall
