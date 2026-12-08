#include "app/external_preview.h"
#include "app/settings_dialog.h"
#include "editor/scintilla_editor.h"
#include "platform/localization.h"
#include "reader/markdown_reader.h"

#include <algorithm>
#include <array>
#include <memory>
#include <new>
#include <utility>

namespace easymarkdown::app {
namespace {

using platform::tr;

constexpr int margin = 12;
constexpr int gap = 8;
constexpr int button_height = 29;
constexpr int minimum_width = 468;
constexpr int minimum_height = 265;
constexpr int follow_document_link = 4525;

struct PreviewState {
    const std::filesystem::path& path;
    document::DocumentSnapshot snapshot;
    const platform::Preferences& preferences;
    bool source_available;
    DWORD error{};
    std::unique_ptr<reader::MarkdownReader> reader;
    std::unique_ptr<editor::ScintillaEditor> source;
    std::optional<reader::DocumentLink> link;

    [[nodiscard]] HWND content() const noexcept {
        return reader ? reader->handle() : source ? source->handle() : nullptr;
    }
};

int scaled(int dips, UINT dpi) noexcept {
    return MulDiv(dips, static_cast<int>(dpi ? dpi : USER_DEFAULT_SCREEN_DPI), USER_DEFAULT_SCREEN_DPI);
}

std::array<int, 3> button_widths(HWND dialog, UINT dpi) noexcept {
    constexpr std::array ids{external_preview_save_as_id, external_preview_load_id, IDCANCEL};
    std::array widths{scaled(168, dpi), scaled(141, dpi), scaled(83, dpi)};
    const auto dc = GetDC(dialog);
    if (dc) {
        for (std::size_t index = 0; index < ids.size(); ++index) {
            const auto button = GetDlgItem(dialog, ids[index]);
            wchar_t text[112]{};
            const auto count = GetWindowTextW(button, text, static_cast<int>(std::size(text)));
            const auto font = reinterpret_cast<HFONT>(SendMessageW(button, WM_GETFONT, 0, 0));
            const auto previous = font ? SelectObject(dc, font) : nullptr;
            SIZE size{};
            if (count > 0 && GetTextExtentPoint32W(dc, text, count, &size)) {
                widths[index] = std::max(widths[index], static_cast<int>(size.cx) + scaled(24, dpi));
            }
            if (previous && previous != HGDI_ERROR) {
                SelectObject(dc, previous);
            }
        }
        ReleaseDC(dialog, dc);
    }
    return widths;
}

void layout(HWND dialog, HWND content) noexcept {
    RECT client{};
    GetClientRect(dialog, &client);
    const auto dpi = GetDpiForWindow(dialog);
    const auto inset = scaled(margin, dpi);
    const auto spacing = scaled(gap, dpi);
    const auto height = scaled(button_height, dpi);
    const auto width = std::max(0, static_cast<int>(client.right) - 2 * inset);
    const auto widths = button_widths(dialog, dpi);
    const bool two_rows = widths[0] + widths[1] + widths[2] + 2 * spacing > width;
    const auto bottom = std::max(inset, static_cast<int>(client.bottom) - inset - height);
    const auto top = two_rows ? std::max(inset, bottom - height - spacing) : bottom;
    const auto right = width + inset;
    const auto close_width = std::min(width, widths[2]);
    const auto load_width = std::min(width, widths[1]);
    const auto close_left = right - close_width;
    const auto load_left = two_rows ? std::max(inset, right - load_width) : close_left - spacing - load_width;
    const auto save_width = std::min(widths[0], std::max(0, two_rows ? close_left - spacing - inset : load_left - spacing - inset));

    int content_top = inset;
    if (const auto notice = GetDlgItem(dialog, external_preview_limit_notice_id)) {
        const int notice_height = scaled(26, dpi);
        MoveWindow(notice, inset, inset, width, notice_height, TRUE);
        content_top += notice_height;
    }
    MoveWindow(content, inset, content_top, width, std::max(0, top - inset - content_top), TRUE);
    MoveWindow(GetDlgItem(dialog, external_preview_save_as_id), inset, bottom, save_width, height, TRUE);
    MoveWindow(GetDlgItem(dialog, external_preview_load_id), load_left, top, load_width, height, TRUE);
    MoveWindow(GetDlgItem(dialog, IDCANCEL), close_left, bottom, close_width, height, TRUE);
}

void center_and_resize(HWND dialog) noexcept {
    const auto owner = GetWindow(dialog, GW_OWNER);
    MONITORINFO monitor{sizeof(monitor)};
    if (!GetMonitorInfoW(MonitorFromWindow(owner ? owner : dialog, MONITOR_DEFAULTTONEAREST), &monitor)) {
        return;
    }
    const auto dpi = GetDpiForWindow(dialog);
    const auto work = monitor.rcWork;
    RECT anchor = work;
    if (owner) {
        GetWindowRect(owner, &anchor);
    }
    const auto width = std::min<LONG>(work.right - work.left, scaled(820, dpi));
    const auto height = std::min<LONG>(work.bottom - work.top, scaled(600, dpi));
    const auto x = std::clamp(anchor.left + (anchor.right - anchor.left - width) / 2, work.left, work.right - width);
    const auto y = std::clamp(anchor.top + (anchor.bottom - anchor.top - height) / 2, work.top, work.bottom - height);
    SetWindowLongPtrW(dialog, GWL_STYLE, GetWindowLongPtrW(dialog, GWL_STYLE) | WS_THICKFRAME | WS_CLIPCHILDREN);
    SetWindowPos(dialog, nullptr, x, y, width, height, SWP_FRAMECHANGED | SWP_NOACTIVATE | SWP_NOZORDER);
}

void format_content(PreviewState& state) {
    const auto& preferences = state.preferences;
    const auto dark = platform::resolve_appearance(preferences.appearance) == platform::Appearance::dark;
    if (state.reader) {
        state.reader->set_formatting(static_cast<float>(preferences.reader_font_size),
            static_cast<float>(platform::reader_width_dips(preferences.reader_width)), dark, preferences.font_family);
        state.reader->set_remote_images_allowed(preferences.remote_images);
    } else if (state.source) {
        state.source->set_appearance(static_cast<float>(preferences.editor_font_size), preferences.show_line_numbers, dark,
            preferences.font_family);
    }
}

bool create_content(HWND dialog, PreviewState& state) {
    const auto instance = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(dialog, GWLP_HINSTANCE));
    if (document::is_markdown(state.path)) {
        constexpr auto mode = document::MarkdownMode::full;
        if (auto model = document::parse_markdown(state.snapshot.text, mode)) {
            auto view = std::make_unique<reader::MarkdownReader>(dialog, instance, external_preview_reader_id,
                std::move(*model), mode, state.path);
            if (view->handle()) {
                state.reader = std::move(view);
            }
        }
    }
    if (!state.reader && state.source_available) {
        auto source = std::make_unique<editor::ScintillaEditor>(dialog, instance, external_preview_source_id,
            state.snapshot.text, state.snapshot.format.line_ending);
        if (source->handle()) {
            source->set_source_language(document::language_for_path(state.path));
            source->disable_undo();
            state.source = std::move(source);
        }
    }
    if (!state.content()) {
        return false;
    }
    std::string{}.swap(state.snapshot.text);
    format_content(state);
    return true;
}

INT_PTR init_dialog(HWND dialog, PreviewState& state) {
    SetWindowLongPtrW(dialog, DWLP_USER, reinterpret_cast<LONG_PTR>(&state));
    auto caption = std::wstring(tr(L"外部版本"));
    caption.append(L" — ").append(state.path.filename().native());
    SetWindowTextW(dialog, caption.c_str());
    center_and_resize(dialog);
    if (!create_content(dialog, state)) {
        state.error = ERROR_NOT_READY;
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    }
    if (state.reader && state.reader->model().truncated) {
        const auto notice = CreateWindowExW(0, L"STATIC", tr(L"预览最多显示前 50 万个字符"),
            WS_CHILD | WS_VISIBLE | SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX | SS_ENDELLIPSIS, 0, 0, 0, 0, dialog,
            reinterpret_cast<HMENU>(static_cast<UINT_PTR>(external_preview_limit_notice_id)),
            reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(dialog, GWLP_HINSTANCE)), nullptr);
        if (notice) SendMessageW(notice, WM_SETFONT, SendMessageW(dialog, WM_GETFONT, 0, 0), FALSE);
    }
    const auto child = state.content();
    SetWindowPos(child, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    layout(dialog, child);
    ShowWindow(child, SW_SHOW);
    SetFocus(child);
    return FALSE;
}

bool close_command(HWND dialog, UINT command) noexcept {
    switch (command) {
    case IDCANCEL:
    case external_preview_load_id:
    case external_preview_save_as_id:
        EndDialog(dialog, command);
        return true;
    default:
        return false;
    }
}

INT_PTR CALLBACK preview_proc(HWND dialog, UINT message, WPARAM wparam, LPARAM lparam) noexcept {
    auto* state = reinterpret_cast<PreviewState*>(GetWindowLongPtrW(dialog, DWLP_USER));
    try {
        if (message == WM_INITDIALOG) {
            state = reinterpret_cast<PreviewState*>(lparam);
            return init_dialog(dialog, *state);
        }
        if (!state) {
            return FALSE;
        }
        switch (message) {
        case WM_CLOSE:
            return close_command(dialog, IDCANCEL);
        case WM_COMMAND:
            return close_command(dialog, LOWORD(wparam));
        case reader::document_link_requested:
            if (state->reader && state->reader->handle() == reinterpret_cast<HWND>(lparam)) {
                state->link = state->reader->take_document_link();
                if (state->link) EndDialog(dialog, follow_document_link);
            }
            return TRUE;
        case WM_SIZE:
            if (const auto child = state->content()) {
                layout(dialog, child);
            }
            return TRUE;
        case WM_GETMINMAXINFO: {
            const auto dpi = GetDpiForWindow(dialog);
            auto& limits = *reinterpret_cast<MINMAXINFO*>(lparam);
            limits.ptMinTrackSize.x = scaled(minimum_width, dpi);
            limits.ptMinTrackSize.y = scaled(minimum_height, dpi);
            return TRUE;
        }
        case WM_SETTINGCHANGE:
        case WM_SYSCOLORCHANGE:
        case WM_THEMECHANGED:
            format_content(*state);
            if (state->reader) state->reader->refresh_appearance();
            break;
        case WM_NCDESTROY:
            SetWindowLongPtrW(dialog, DWLP_USER, 0);
            break;
        }
        return FALSE;
    } catch (const std::bad_alloc&) {
        state->error = ERROR_OUTOFMEMORY;
    } catch (...) {
        state->error = ERROR_GEN_FAILURE;
    }
    EndDialog(dialog, IDCANCEL);
    return TRUE;
}

} // namespace

std::expected<ExternalPreviewResult, DWORD> show_external_preview(HWND owner, const std::filesystem::path& path,
    document::DocumentSnapshot snapshot, const platform::Preferences& preferences, bool source_available) {
    using namespace settings_detail;
    DialogTemplate window;
    window.add_item(window_button, WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 0, 0, external_preview_save_as_id,
        tr(L"另存当前文档…"));
    window.add_item(window_button, WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 0, 0, external_preview_load_id,
        tr(L"加载外部版本"));
    window.add_item(window_button, WS_TABSTOP | BS_DEFPUSHBUTTON, 0, 0, 0, 0, IDCANCEL, tr(L"关闭"));
    PreviewState state{path, std::move(snapshot), preferences, source_available};
    const auto result = run_modal_dialog(owner, window.finish(tr(L"外部版本"), 360, 240), preview_proc,
        reinterpret_cast<LPARAM>(&state), preferences.appearance);
    if (!result || state.error) {
        return std::unexpected(result ? state.error : result.error());
    }
    switch (*result) {
    case external_preview_load_id: return ExternalPreviewResult{ExternalPreviewChoice::load, {}};
    case external_preview_save_as_id: return ExternalPreviewResult{ExternalPreviewChoice::save_as, {}};
    case follow_document_link: return ExternalPreviewResult{ExternalPreviewChoice::open_document, std::move(state.link)};
    default: return ExternalPreviewResult{ExternalPreviewChoice::closed, {}};
    }
}

} // namespace easymarkdown::app
