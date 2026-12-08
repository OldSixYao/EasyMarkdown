#include "app/editing_toolbar.h"
#include "platform/localization.h"
#include "platform/window_theme.h"
#include "platform/workspace_appearance.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <span>

namespace easymarkdown::app {
namespace {

using document::MarkdownCommand;

enum ButtonId : UINT {
    heading_one = 1101, heading_six = 1106, paragraph = 1107, bold, italic, strike, quote,
    bullet_list, ordered_list, task_list, inline_code, code_block, link, image, table, separator,
    headings = 1140, lists, code, insert,
};

struct Item {
    UINT id;
    PCWSTR title;
};

constexpr Item headings_menu[]{
    {1101, L"一级标题"}, {1102, L"二级标题"}, {1103, L"三级标题"}, {1104, L"四级标题"},
    {1105, L"五级标题"}, {1106, L"六级标题"}, {0, nullptr}, {paragraph, L"正文"},
};
constexpr Item lists_menu[]{
    {quote, L"引用"}, {bullet_list, L"无序列表"}, {ordered_list, L"有序列表"}, {task_list, L"任务列表"},
};
constexpr Item code_menu[]{{inline_code, L"行内代码"}, {code_block, L"代码块"}};
constexpr Item insert_menu[]{{link, L"链接"}, {image, L"图片"}, {table, L"表格"}, {separator, L"分隔线"}};

struct Button {
    UINT id;
    PCWSTR title;
    wchar_t glyph{};
};

// Use Segoe MDL2 Assets for the command symbols and a heading H in Segoe UI.
constexpr Button buttons[]{
    {headings, L"标题", L'H'}, {bold, L"粗体", L'\uE8DD'}, {italic, L"斜体", L'\uE8DB'},
    {strike, L"删除线", L'\uEDE0'}, {lists, L"列表", L'\uE8FD'}, {code, L"代码", L'\uE943'},
    {insert, L"插入", L'\uE710'}, {format_document_id, L"格式化"},
};
constexpr int icon_count = static_cast<int>(std::ranges::count_if(buttons, [](const Button& button) { return button.glyph != 0; }));
constexpr int icon_dips = 16;
constexpr int icon_button_width_dips = 40;
constexpr int button_gap_dips = 8;

constexpr MarkdownCommand actions[]{
    MarkdownCommand::paragraph, MarkdownCommand::bold, MarkdownCommand::italic, MarkdownCommand::strikethrough,
    MarkdownCommand::quote, MarkdownCommand::bullet_list, MarkdownCommand::ordered_list, MarkdownCommand::task_list,
    MarkdownCommand::inline_code, MarkdownCommand::code_block, MarkdownCommand::link, MarkdownCommand::image,
    MarkdownCommand::table, MarkdownCommand::horizontal_rule,
};

std::span<const Item> menu_items(UINT id) noexcept {
    switch (id) {
    case headings: return headings_menu;
    case lists: return lists_menu;
    case code: return code_menu;
    case insert: return insert_menu;
    default: return {};
    }
}

using Font = std::unique_ptr<std::remove_pointer_t<HFONT>, decltype(&DeleteObject)>;

Font icon_font(int size, int weight, PCWSTR face) noexcept {
    return Font(CreateFontW(-size, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
        CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, face), DeleteObject);
}

HIMAGELIST create_icon_strip(int size, COLORREF color) noexcept {
    BITMAPINFO format{};
    format.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    format.bmiHeader.biWidth = size * icon_count;
    format.bmiHeader.biHeight = -size;
    format.bmiHeader.biPlanes = 1;
    format.bmiHeader.biBitCount = 32;
    void* bits{};
    const std::unique_ptr<std::remove_pointer_t<HBITMAP>, decltype(&DeleteObject)> bitmap(
        CreateDIBSection(nullptr, &format, DIB_RGB_COLORS, &bits, nullptr, 0), DeleteObject);
    const auto heading_font = icon_font(size, FW_SEMIBOLD, L"Segoe UI");
    const auto symbols = icon_font(size, FW_NORMAL, L"Segoe MDL2 Assets");
    const std::unique_ptr<std::remove_pointer_t<HDC>, decltype(&DeleteDC)> dc(CreateCompatibleDC(nullptr), DeleteDC);
    if (!bitmap || !bits || !heading_font || !symbols || !dc) return nullptr;

    std::span pixels(static_cast<std::uint32_t*>(bits), static_cast<std::size_t>(size) * size * icon_count);
    std::ranges::fill(pixels, 0);
    const auto original = SelectObject(dc.get(), bitmap.get());
    if (!original) return nullptr;
    SetBkMode(dc.get(), TRANSPARENT);
    SetTextColor(dc.get(), RGB(255, 255, 255));
    RECT cell{0, 0, size, size};
    for (const auto& button : buttons) {
        if (!button.glyph) continue;
        if (!SelectObject(dc.get(), button.id == headings ? heading_font.get() : symbols.get()) ||
            !DrawTextW(dc.get(), &button.glyph, 1, &cell, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX)) {
            return nullptr;
        }
        OffsetRect(&cell, size, 0);
    }
    GdiFlush();
    SelectObject(dc.get(), original);

    // Convert the grayscale text coverage to premultiplied pixels in the current button color.
    for (auto& pixel : pixels) {
        const auto alpha = pixel & 0xff;
        const auto blend = [alpha](unsigned channel) { return (channel * alpha + 127) / 255; };
        pixel = (alpha << 24) | (blend(GetRValue(color)) << 16) | (blend(GetGValue(color)) << 8) | blend(GetBValue(color));
    }
    const auto images = ImageList_Create(size, size, ILC_COLOR32, icon_count, 0);
    if (images && ImageList_Add(images, bitmap.get(), nullptr) < 0) {
        ImageList_Destroy(images);
        return nullptr;
    }
    return images;
}

int icon_size(UINT dpi) noexcept {
    return MulDiv(icon_dips, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI);
}

void replace_icons(HWND toolbar, HIMAGELIST images) noexcept {
    const auto previous = reinterpret_cast<HIMAGELIST>(SendMessageW(toolbar, TB_SETIMAGELIST, 0, reinterpret_cast<LPARAM>(images)));
    if (previous) ImageList_Destroy(previous);
}

bool set_toolbar_icons(HWND toolbar, int size) noexcept {
    const auto color = platform::workspace_colors(toolbar).text;
    const auto images = create_icon_strip(size, color);
    if (!images) return false;
    replace_icons(toolbar, images);
    return true;
}

HIMAGELIST toolbar_images(HWND toolbar) noexcept {
    return reinterpret_cast<HIMAGELIST>(SendMessageW(toolbar, TB_GETIMAGELIST, 0, 0));
}

HWND toolbar_tooltip(HWND toolbar) noexcept {
    return reinterpret_cast<HWND>(SendMessageW(toolbar, TB_GETTOOLTIPS, 0, 0));
}

void update_tooltip_bounds(HWND toolbar) noexcept {
    const auto tooltip = toolbar_tooltip(toolbar);
    if (!tooltip) return;
    // Common controls can retain the rectangles from before the tooltip was themed.
    for (const auto& button : buttons) {
        TOOLINFOW tool{sizeof(tool)};
        tool.hwnd = toolbar;
        tool.uId = button.id;
        if (!SendMessageW(toolbar, TB_ISBUTTONHIDDEN, button.id, 0)) {
            SendMessageW(toolbar, TB_GETRECT, button.id, reinterpret_cast<LPARAM>(&tool.rect));
        }
        SendMessageW(tooltip, TTM_NEWTOOLRECTW, 0, reinterpret_cast<LPARAM>(&tool));
    }
}

int current_icon_size(HWND toolbar) noexcept {
    const auto images = toolbar_images(toolbar);
    int width{}, height{};
    return images && ImageList_GetIconSize(images, &width, &height) ? width : 0;
}

LRESULT CALLBACK toolbar_proc(HWND toolbar, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id, DWORD_PTR) noexcept {
    if (message == WM_NOTIFY && lparam) {
        auto& notice = *reinterpret_cast<NMHDR*>(lparam);
        if (notice.code == TTN_GETDISPINFOW && notice.hwndFrom == toolbar_tooltip(toolbar)) {
            // Fixed-width icon buttons need labels even when the toolbar suppresses its default tooltip text.
            const auto button = std::ranges::find(buttons, notice.idFrom, &Button::id);
            if (button != std::end(buttons)) {
                reinterpret_cast<NMTTDISPINFOW&>(notice).lpszText = const_cast<PWSTR>(platform::tr(button->title));
                return 0;
            }
        }
    } else if (message == WM_ERASEBKGND && !platform::high_contrast_enabled()) {
        return TRUE;
    } else if (message == WM_SYSCOLORCHANGE) {
        set_editing_toolbar_appearance(toolbar);
    } else if (message == WM_DESTROY) {
        replace_icons(toolbar, nullptr);
    } else if (message == WM_NCDESTROY) {
        RemoveWindowSubclass(toolbar, toolbar_proc, id);
    }
    return DefSubclassProc(toolbar, message, wparam, lparam);
}

void draw_toolbar_arrow(HWND toolbar, HDC dc, WPARAM index, RECT& bounds, COLORREF color) noexcept {
    const auto dpi = static_cast<int>(GetDpiForWindow(toolbar));
    RECT arrow{};
    const auto middle = (bounds.left + bounds.right) / 2;
    if (!SendMessageW(toolbar, TB_GETITEMDROPDOWNRECT, index, reinterpret_cast<LPARAM>(&arrow)) ||
        arrow.left < middle || arrow.right > bounds.right || arrow.left >= arrow.right || arrow.top >= arrow.bottom) {
        arrow = bounds;
        arrow.left = std::max(middle, bounds.right - MulDiv(12, dpi, USER_DEFAULT_SCREEN_DPI));
    }
    bounds.right = arrow.left;
    const auto x = (arrow.left + arrow.right) / 2;
    const auto y = (arrow.top + arrow.bottom) / 2;
    const int radius = MulDiv(3, dpi, USER_DEFAULT_SCREEN_DPI);
    const POINT triangle[]{{x - radius, y - 1}, {x + radius + 1, y - 1}, {x, y + radius}};
    SetDCBrushColor(dc, color);
    SelectObject(dc, GetStockObject(DC_BRUSH));
    SelectObject(dc, GetStockObject(NULL_PEN));
    Polygon(dc, triangle, static_cast<int>(std::size(triangle)));
}

void draw_toolbar_contents(HWND toolbar, HDC dc, RECT bounds, const TBBUTTON& button, PCWSTR label,
    COLORREF foreground, COLORREF background) noexcept {
    int width{}, height{};
    const auto images = toolbar_images(toolbar);
    if (button.iBitmap >= 0 && images && ImageList_GetIconSize(images, &width, &height)) {
        ImageList_DrawEx(images, button.iBitmap, dc, (bounds.left + bounds.right - width) / 2,
            (bounds.top + bounds.bottom - height) / 2, 0, 0, CLR_NONE, background,
            (button.fsState & TBSTATE_ENABLED) ? ILD_NORMAL : ILD_BLEND50);
        return;
    }
    if (const auto font = SendMessageW(toolbar, WM_GETFONT, 0, 0)) SelectObject(dc, reinterpret_cast<HFONT>(font));
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, foreground);
    DrawTextW(dc, label, -1, &bounds, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
}

bool draw_toolbar_button(const NMCUSTOMDRAW& draw, const platform::WorkspaceColors& colors) noexcept {
    const auto toolbar = draw.hdr.hwndFrom;
    const auto index = SendMessageW(toolbar, TB_COMMANDTOINDEX, draw.dwItemSpec, 0);
    if (index < 0 || static_cast<std::size_t>(index) >= std::size(buttons)) return false;
    TBBUTTON button{};
    if (!SendMessageW(toolbar, TB_GETBUTTON, static_cast<WPARAM>(index), reinterpret_cast<LPARAM>(&button))) return false;

    const int saved = SaveDC(draw.hdc);
    if (!saved) return false;
    const bool pressed = (draw.uItemState & (CDIS_SELECTED | CDIS_CHECKED)) || (button.fsState & (TBSTATE_PRESSED | TBSTATE_CHECKED));
    const bool hot = SendMessageW(toolbar, TB_GETHOTITEM, 0, 0) == index;
    const auto background = pressed ? colors.pressed : hot ? colors.hover : colors.toolbar;
    if (hot || pressed) platform::round_workspace_rect(draw.hdc, draw.rc,
        platform::workspace_scale(6, GetDpiForWindow(toolbar)), background, background);

    const bool disabled = (draw.uItemState & CDIS_DISABLED) || !(button.fsState & TBSTATE_ENABLED);
    const auto foreground = disabled ? colors.disabled : colors.text;
    auto bounds = draw.rc;
    if (button.fsStyle & BTNS_WHOLEDROPDOWN) draw_toolbar_arrow(toolbar, draw.hdc, static_cast<WPARAM>(index), bounds, foreground);
    draw_toolbar_contents(toolbar, draw.hdc, bounds, button, platform::tr(buttons[static_cast<std::size_t>(index)].title),
        foreground, background);
    if (hot && GetFocus() == toolbar && !(SendMessageW(toolbar, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS)) {
        auto focus = draw.rc;
        InflateRect(&focus, -2, -2);
        DrawFocusRect(draw.hdc, &focus);
    }
    RestoreDC(draw.hdc, saved);
    return true;
}

} // namespace

std::optional<MarkdownAction> markdown_action(UINT command) noexcept {
    if (command >= heading_one && command <= heading_six) {
        return MarkdownAction{MarkdownCommand::heading, static_cast<int>(command - heading_one + 1)};
    }
    if (command >= paragraph && command <= separator) {
        return MarkdownAction{actions[command - paragraph]};
    }
    return std::nullopt;
}

HWND create_editing_toolbar(HWND parent, HINSTANCE instance) noexcept {
    // TBSTYLE_LIST derives widths from the glyphs and ignores TBIF_SIZE for these buttons.
    const HWND toolbar = CreateWindowExW(0, TOOLBARCLASSNAMEW, platform::tr(L"编辑工具栏"),
        WS_CHILD | WS_TABSTOP | TBSTYLE_FLAT | TBSTYLE_TOOLTIPS |
        CCS_NODIVIDER | CCS_NOPARENTALIGN | CCS_NORESIZE, 0, 0, 0, 0, parent,
        reinterpret_cast<HMENU>(static_cast<UINT_PTR>(editing_toolbar_id)), instance, nullptr);
    if (!toolbar) {
        return nullptr;
    }

    SendMessageW(toolbar, TB_BUTTONSTRUCTSIZE, sizeof(TBBUTTON), 0);
    SendMessageW(toolbar, TB_SETEXTENDEDSTYLE, 0, TBSTYLE_EX_MIXEDBUTTONS | TBSTYLE_EX_DRAWDDARROWS);
    const bool have_icons = SetWindowSubclass(toolbar, toolbar_proc, editing_toolbar_id, 0) &&
        set_toolbar_icons(toolbar, icon_size(GetDpiForWindow(toolbar)));
    std::array<TBBUTTON, std::size(buttons)> definitions{};
    int image_index = 0;
    for (std::size_t index = 0; index < definitions.size(); ++index) {
        const auto& button = buttons[index];
        const BYTE dropdown = menu_items(button.id).empty() ? 0 : BTNS_WHOLEDROPDOWN;
        const bool icon_visible = have_icons && button.glyph;
        definitions[index].iBitmap = icon_visible ? image_index++ : I_IMAGENONE;
        definitions[index].idCommand = static_cast<int>(button.id);
        definitions[index].fsState = TBSTATE_ENABLED;
        definitions[index].fsStyle = static_cast<BYTE>((icon_visible ? 0 : BTNS_AUTOSIZE | BTNS_SHOWTEXT) | dropdown);
        definitions[index].iString = reinterpret_cast<INT_PTR>(platform::tr(button.title));
    }
    if (!SendMessageW(toolbar, TB_ADDBUTTONSW, definitions.size(), reinterpret_cast<LPARAM>(definitions.data()))) {
        DestroyWindow(toolbar);
        return nullptr;
    }
    platform::set_tooltip_theme(toolbar_tooltip(toolbar), platform::window_is_dark(toolbar));
    return toolbar;
}

void set_editing_toolbar_appearance(HWND toolbar) noexcept {
    if (!toolbar) return;
    if (const int size = current_icon_size(toolbar)) set_toolbar_icons(toolbar, size);
    platform::set_tooltip_theme(toolbar_tooltip(toolbar), platform::window_is_dark(toolbar));
    InvalidateRect(toolbar, nullptr, TRUE);
}

void show_editing_toolbar(HWND toolbar, bool markdown, bool can_format) noexcept {
    if (!toolbar) {
        return;
    }
    for (const auto& button : buttons) {
        const bool visible = button.id == format_document_id ? can_format : markdown;
        SendMessageW(toolbar, TB_HIDEBUTTON, button.id, MAKELPARAM(!visible, 0));
    }
    ShowWindow(toolbar, markdown || can_format ? SW_SHOWNA : SW_HIDE);
}

int layout_editing_toolbar(HWND toolbar, RECT client, int top, UINT dpi) noexcept {
    if (!toolbar || !(GetWindowLongW(toolbar, GWL_STYLE) & WS_VISIBLE)) {
        return 0;
    }
    const int size = icon_size(dpi);
    const int old_size = current_icon_size(toolbar);
    if (old_size && old_size != size) {
        set_toolbar_icons(toolbar, size);
    }
    const int inset = MulDiv(4, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI);
    const int button_size = MulDiv(33, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI);
    // At fractional scales the band still needs a whole pixel for the separator.
    const int height = std::max(MulDiv(38, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI), inset + button_size + 1);
    const TBMETRICS metrics{.cbSize = sizeof(TBMETRICS), .dwMask = TBMF_BUTTONSPACING,
        .cxButtonSpacing = MulDiv(button_gap_dips, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI)};
    SendMessageW(toolbar, TB_SETMETRICS, 0, reinterpret_cast<LPARAM>(&metrics));
    SendMessageW(toolbar, TB_SETBUTTONSIZE, 0, MAKELPARAM(button_size, button_size));
    if (old_size && !SendMessageW(toolbar, TB_ISBUTTONHIDDEN, headings, 0)) {
        const TBBUTTONINFOW info{.cbSize = sizeof(TBBUTTONINFOW), .dwMask = TBIF_SIZE,
            .cx = static_cast<WORD>(platform::workspace_scale(icon_button_width_dips, dpi))};
        for (const auto& button : buttons) {
            if (button.glyph) SendMessageW(toolbar, TB_SETBUTTONINFOW, button.id, reinterpret_cast<LPARAM>(&info));
        }
    }
    SIZE content{};
    SendMessageW(toolbar, TB_GETMAXSIZE, 0, reinterpret_cast<LPARAM>(&content));
    const int width = std::min<int>(std::max<int>(content.cx + inset * 2, 0), client.right);
    // Keep the last pixel row of the band available for the workspace separator.
    MoveWindow(toolbar, (client.right - width) / 2, top + inset, width, height - inset - 1, TRUE);
    update_tooltip_bounds(toolbar);
    return height;
}

std::optional<LRESULT> handle_editing_toolbar_draw(const NMHDR& notification) noexcept {
    if (notification.idFrom != editing_toolbar_id || notification.code != NM_CUSTOMDRAW) return std::nullopt;

    const auto colors = platform::workspace_colors(notification.hwndFrom);
    if (colors.high_contrast) return CDRF_DODEFAULT;
    const auto& draw = reinterpret_cast<const NMTBCUSTOMDRAW&>(notification).nmcd;
    switch (draw.dwDrawStage) {
    case CDDS_PREPAINT: {
        RECT bounds{};
        GetClientRect(notification.hwndFrom, &bounds);
        platform::fill_theme_rect(draw.hdc, bounds, colors.toolbar);
        return CDRF_NOTIFYITEMDRAW;
    }
    case CDDS_ITEMPREPAINT:
        if (draw_toolbar_button(draw, colors)) return CDRF_SKIPDEFAULT;
        break;
    }
    return CDRF_DODEFAULT;
}

bool handle_editing_toolbar_menu(HWND parent, const NMHDR& notification) noexcept {
    if (notification.idFrom != editing_toolbar_id || notification.code != TBN_DROPDOWN) {
        return false;
    }
    const auto& event = reinterpret_cast<const NMTOOLBARW&>(notification);
    const auto items = menu_items(static_cast<UINT>(event.iItem));
    if (items.empty()) {
        return false;
    }
    const HMENU menu = CreatePopupMenu();
    if (!menu) {
        return true;
    }
    for (const auto& item : items) {
        AppendMenuW(menu, item.title ? MF_STRING : MF_SEPARATOR, item.id, platform::tr(item.title));
    }
    RECT rect{};
    SendMessageW(notification.hwndFrom, TB_GETRECT, event.iItem, reinterpret_cast<LPARAM>(&rect));
    POINT origin{rect.left, rect.bottom};
    ClientToScreen(notification.hwndFrom, &origin);
    const auto command = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, origin.x, origin.y, 0, parent, nullptr);
    DestroyMenu(menu);
    if (command) {
        PostMessageW(parent, WM_COMMAND, static_cast<WPARAM>(command), 0);
    }
    return true;
}

} // namespace easymarkdown::app
