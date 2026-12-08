#pragma once

#include "app/window_commands.h"
#include "platform/workspace_appearance.h"

#include <windows.h>

#include <array>
#include <optional>

namespace easymarkdown::app {

struct WorkspaceToolbarState {
    bool document{};
    bool markdown{};
    bool outline_available{};
    bool outline_visible{};
    bool find_visible{};
    bool editing{};
    bool source{};
    bool split{};
    bool split_available{};
    bool synchronize{};
    bool modified{};
};

class WorkspaceToolbar {
public:
    using FocusControls = std::array<HWND, 10>;

    [[nodiscard]] bool update(HWND parent, HINSTANCE instance, WorkspaceToolbarState state, HFONT font) noexcept;
    void set_font(HFONT font) const noexcept;
    void refresh_theme() const noexcept;
    [[nodiscard]] FocusControls focus_controls() const noexcept;
    [[nodiscard]] std::optional<LRESULT> draw_button(const NMHDR& notice) const noexcept;
    void draw_status(const DRAWITEMSTRUCT& item) const noexcept;
    [[nodiscard]] std::optional<WindowCommand> command(HWND control, unsigned id) const noexcept;
    [[nodiscard]] int layout(RECT client, int top, UINT dpi) const noexcept;

private:
    bool create_controls(HWND parent, HINSTANCE instance, HFONT font) noexcept;

    HWND parent_{};
    HWND status_{};
    HWND tooltip_{};
    FocusControls buttons_{};
};

} // namespace easymarkdown::app
