#include "flyout_panel.hpp"
#include "theme.hpp"
#include "tray_icons.hpp"

#include <stdexcept>
#include <string_view>
#include <system_error>

namespace heimdall {
namespace {

constexpr D2D1_RECT_F master{14, 61, 298, 121};
constexpr D2D1_RECT_F automatic{18, 148, 154, 195};
constexpr D2D1_RECT_F onBlock{158, 148, 294, 195};
constexpr D2D1_RECT_F direction{14, 214, 298, 267};
constexpr D2D1_RECT_F sound{14, 267, 298, 318};
constexpr D2D1_RECT_F quit{207, 335, 298, 363};
constexpr D2D1_RECT_F statusPill{211, 20, 298, 41};

bool canToggle(ConnectionState state) {
    return state == ConnectionState::AttachedStandby || state == ConnectionState::Armed;
}

bool contains(D2D1_RECT_F rect, D2D1_POINT_2F point) {
    return point.x >= rect.left && point.x < rect.right && point.y >= rect.top && point.y < rect.bottom;
}

void require(HRESULT result, const char* operation) {
    if (FAILED(result)) throw std::system_error(result, std::system_category(), operation);
}

struct Status {
    std::wstring_view title;
    std::uint32_t color;
};

Status statusFor(ConnectionState state) {
    switch (state) {
        case ConnectionState::WaitingForGame: return {L"等待游戏", theme::slate};
        case ConnectionState::WaitingForHero: return {L"等待角色", theme::slate};
        case ConnectionState::PrivilegeDenied: return {L"权限不足", theme::warning};
        case ConnectionState::VersionMismatch: return {L"版本不符", theme::error};
        case ConnectionState::AttachedStandby: return {L"已连接", theme::connected};
        case ConnectionState::Armed: return {L"已开启", theme::goldBright};
    }
    throw std::logic_error("Unknown flyout state");
}

class Painter {
public:
    explicit Painter(ID2D1RenderTarget& target) : target_(target) {
        require(target_.CreateSolidColorBrush(D2D1::ColorF(theme::text), brush_.GetAddressOf()),
                "Create flyout brush");
    }

    void box(D2D1_RECT_F rect, float radius, std::uint32_t color) {
        brush_->SetColor(D2D1::ColorF(color));
        target_.FillRoundedRectangle(D2D1::RoundedRect(rect, radius, radius), brush_.Get());
    }

    void border(D2D1_RECT_F rect, float radius, std::uint32_t color) {
        brush_->SetColor(D2D1::ColorF(color));
        target_.DrawRoundedRectangle(D2D1::RoundedRect(rect, radius, radius), brush_.Get(), 1.0f);
    }

    void dot(float x, float y, float radius, std::uint32_t color) {
        brush_->SetColor(D2D1::ColorF(color));
        target_.FillEllipse(D2D1::Ellipse({x, y}, radius, radius), brush_.Get());
    }

    void text(std::wstring_view value, IDWriteTextFormat* format,
              D2D1_RECT_F rect, std::uint32_t color) {
        brush_->SetColor(D2D1::ColorF(color));
        target_.DrawText(value.data(), static_cast<UINT32>(value.size()), format, rect, brush_.Get(),
                         D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }

    void toggle(float right, float y, bool active) {
        box({right - 35, y - 10, right, y + 10}, 10, active ? theme::gold : 0x303849);
        dot(right - (active ? 10 : 25), y, 7, active ? 0x3B2A17 : theme::secondary);
    }

private:
    ID2D1RenderTarget& target_;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush_;
};

} // namespace

FlyoutPanel::FlyoutPanel(IDWriteFactory& factory) {
    const auto create = [&](float size, DWRITE_FONT_WEIGHT weight,
                            Microsoft::WRL::ComPtr<IDWriteTextFormat>& format) {
        require(factory.CreateTextFormat(L"Segoe UI", nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
                                        DWRITE_FONT_STRETCH_NORMAL, size, L"zh-CN", format.GetAddressOf()),
                "Create flyout text format");
        require(format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP), "Set flyout text wrapping");
    };
    create(16, DWRITE_FONT_WEIGHT_SEMI_BOLD, title_);
    create(13, DWRITE_FONT_WEIGHT_SEMI_BOLD, label_);
    create(11, DWRITE_FONT_WEIGHT_NORMAL, small_);
}

void FlyoutPanel::draw(ID2D1RenderTarget& target, const UiStateSnapshot& state) const {
    target.Clear(D2D1::ColorF(theme::panel));
    target.SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    Painter paint(target);
    paint.box({14, 13, 49, 48}, 8, theme::well);
    drawShield(target, state.conn, {19, 18, 44, 43});
    paint.text(L"HeimdallReflex", title_.Get(), {58, 11, 201, 34}, theme::text);
    paint.text(L"GoWR-6685700", small_.Get(), {58, 35, 201, 50}, theme::secondary);
    const auto status = statusFor(state.conn);
    paint.box(statusPill, 10, theme::well);
    paint.dot(222, 30.5f, 3, status.color);
    paint.text(status.title, small_.Get(), {231, 23, 291, 39}, status.color);

    paint.box(master, 10, state.enabled ? 0x342B22 : theme::card);
    paint.text(L"自动完美弹反", label_.Get(), {25, 71, 157, 92}, theme::text);
    if (state.hotkeyVk == VK_F9 && state.hotkeyMods == 0) {
        paint.box({119, 72, 145, 90}, 4, theme::well);
        paint.text(L"F9", small_.Get(), {125, 74, 143, 89}, theme::goldBright);
    }
    std::wstring_view detail = state.detailLine;
    if (detail.empty()) detail = canToggle(state.conn) ? L"关闭即恢复原判定" : status.title;
    paint.text(detail, small_.Get(), {25, 98, 237, 114}, theme::secondary);
    paint.toggle(286, 91, state.enabled || state.pendingEnable);

    paint.text(L"触发模式", small_.Get(), {14, 127, 90, 144}, theme::secondary);
    paint.box({14, 144, 298, 199}, 8, theme::well);
    const auto segment = [&](D2D1_RECT_F rect, ParryMode mode, std::wstring_view title, std::wstring_view hint) {
        const bool selected = state.mode == mode;
        if (selected) paint.box(rect, 6, 0x342B22);
        paint.text(title, label_.Get(), {rect.left + 9, 154, rect.right - 4, 174},
                   selected ? theme::goldBright : theme::text);
        paint.text(hint, small_.Get(), {rect.left + 9, 175, rect.right - 4, 191}, theme::secondary);
    };
    segment(automatic, ParryMode::AutoPerfectParry, L"全自动完美弹反", L"免按 LB / L1");
    segment(onBlock, ParryMode::AlwaysPerfectOnBlock, L"举盾必完美弹反", L"按住 LB / L1");

    paint.box({14, 214, 298, 318}, 10, theme::card);
    paint.box({25, 266, 287, 267}, 0, 0x303849);
    paint.text(L"360° 全向自动招架", label_.Get(), {25, 220, 236, 241}, theme::text);
    paint.text(L"关闭时仅拦截正面对敌攻击", small_.Get(), {25, 243, 236, 260}, theme::secondary);
    paint.toggle(286, 240, state.omniDirectional);
    paint.text(L"热键切换提示音", label_.Get(), {25, 273, 236, 294}, theme::text);
    paint.text(L"开启高音，关闭低音", small_.Get(), {25, 295, 236, 313}, theme::secondary);
    paint.toggle(286, 293, state.soundFeedback);

    paint.text(state.hasBackupSnapshot ? L"已备份原字节" : L"纯内存补丁",
               small_.Get(), {14, 333, 205, 349}, theme::secondary);
    paint.text(L"红圈与双蓝圈自动放行", small_.Get(), {14, 349, 205, 365}, theme::secondary);
    paint.box(quit, 6, theme::card);
    paint.text(L"退出并恢复", small_.Get(), {225, 341, 292, 358}, 0xF3A1A1);
    paint.border({0.5f, 0.5f, 311.5f, 375.5f}, 12, state.enabled ? theme::gold : theme::borderIdle);
}

FlyoutAction FlyoutPanel::actionAt(D2D1_POINT_2F point, ConnectionState state, bool pendingEnable) {
    if (contains(master, point) && (canToggle(state) || (state == ConnectionState::WaitingForHero && pendingEnable)))
        return FlyoutAction::ToggleEnabled;
    if (contains(automatic, point)) return FlyoutAction::SelectAutomatic;
    if (contains(onBlock, point)) return FlyoutAction::SelectOnBlock;
    if (contains(direction, point)) return FlyoutAction::ToggleDirection;
    if (contains(sound, point)) return FlyoutAction::ToggleSound;
    if (contains(quit, point)) return FlyoutAction::Quit;
    return FlyoutAction::None;
}

} // namespace heimdall
