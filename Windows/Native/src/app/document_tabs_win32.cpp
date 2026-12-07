#include "app/document_tabs.h"
#include "platform/localization.h"
#include "platform/window_theme.h"

#include <commctrl.h>
#include <windowsx.h>

#include <algorithm>
#include <cstdlib>
#include <iterator>
#include <unordered_map>
#include <utility>

namespace easymarkdown::app {
namespace {

using platform::dark_colors;
using platform::fill_theme_rect;

DocumentTabId tab_id(HWND window) noexcept {
    return reinterpret_cast<DocumentTabId>(window);
}

HWND window_for(DocumentTabId id) noexcept {
    return reinterpret_cast<HWND>(id);
}

int scaled(int pixels, UINT dpi) noexcept {
    return MulDiv(pixels, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI);
}

std::optional<LRESULT> paint_dark_control(HWND window, UINT message, WPARAM wparam, LPARAM lparam, const auto& draw) noexcept {
    if ((message != WM_ERASEBKGND && message != WM_PRINT && message != WM_PRINTCLIENT && message != WM_PAINT) ||
        !platform::window_is_dark(window)) {
        return std::nullopt;
    }
    if (message == WM_ERASEBKGND) return 1;
    if (message == WM_PRINT) return DefWindowProcW(window, message, wparam, lparam);
    if (message == WM_PRINTCLIENT) {
        draw(reinterpret_cast<HDC>(wparam));
        return 0;
    }
    PAINTSTRUCT paint{};
    const auto dc = BeginPaint(window, &paint);
    if (dc) draw(dc);
    EndPaint(window, &paint);
    return 0;
}

void draw_tab_arrows(HWND window, HDC dc) noexcept {
    RECT area{};
    GetClientRect(window, &area);
    const LONG middle = area.right / 2;
    int first{}, last{};
    SendMessageW(window, UDM_GETRANGE32, reinterpret_cast<WPARAM>(&first), reinterpret_cast<LPARAM>(&last));
    const auto position = static_cast<int>(SendMessageW(window, UDM_GETPOS32, 0, 0));
    fill_theme_rect(dc, area, dark_colors.button);
    POINT cursor{};
    if (GetCursorPos(&cursor) && ScreenToClient(window, &cursor) && PtInRect(&area, cursor)) {
        const bool left = cursor.x < middle;
        if (left ? position > first : position < last) {
            const RECT box{left ? 0 : middle, 0, left ? middle : area.right, area.bottom};
            fill_theme_rect(dc, box, GetCapture() == window ? dark_colors.pressed : dark_colors.hover);
        }
    }
    fill_theme_rect(dc, {middle, 0, middle + 1, area.bottom}, dark_colors.border);
    const LONG length = std::max(2L, std::min(area.bottom, middle) / 5);
    const LONG y = area.bottom / 2;
    const auto pen = SelectObject(dc, GetStockObject(DC_PEN));
    const auto previous_color = SetDCPenColor(dc, position > first ? dark_colors.text : dark_colors.muted);
    const LONG left = middle / 2;
    const LONG right = (middle + area.right) / 2;
    const POINT backward[]{{left + length / 2, y - length}, {left - length / 2, y}, {left + length / 2, y + length}};
    const POINT forward[]{{right - length / 2, y - length}, {right + length / 2, y}, {right - length / 2, y + length}};
    Polyline(dc, backward, static_cast<int>(std::size(backward)));
    SetDCPenColor(dc, position < last ? dark_colors.text : dark_colors.muted);
    Polyline(dc, forward, static_cast<int>(std::size(forward)));
    SetDCPenColor(dc, previous_color);
    SelectObject(dc, pen);
}

LRESULT CALLBACK tab_arrows_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id, DWORD_PTR) noexcept {
    if (auto result = paint_dark_control(window, message, wparam, lparam, [=](HDC dc) { draw_tab_arrows(window, dc); })) {
        return *result;
    }
    if ((message == WM_MOUSEMOVE || message == WM_MOUSELEAVE) && platform::window_is_dark(window)) {
        if (message == WM_MOUSEMOVE) {
            TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE, window, 0};
            TrackMouseEvent(&tracking);
        }
        InvalidateRect(window, nullptr, FALSE);
    }
    if (message == WM_NCDESTROY) RemoveWindowSubclass(window, tab_arrows_proc, id);
    return DefSubclassProc(window, message, wparam, lparam);
}

void refresh_tab_arrows(HWND tabs) noexcept {
    if (const auto arrows = FindWindowExW(tabs, nullptr, UPDOWN_CLASSW, nullptr)) {
        SetWindowSubclass(arrows, tab_arrows_proc, 1, 0);
        InvalidateRect(arrows, nullptr, TRUE);
    }
}

enum class Presentation { keep, normal, maximized };

Presentation inherit_placement(HWND from, HWND to, std::size_t cascade = 0) noexcept {
    WINDOWPLACEMENT placement{sizeof(placement)};
    if (!from || (from == to && cascade == 0) || !GetWindowPlacement(from, &placement)) {
        return Presentation::keep;
    }
    const bool maximized = !cascade && (placement.showCmd == SW_SHOWMAXIMIZED ||
        (placement.flags & WPF_RESTORETOMAXIMIZED));
    const auto dpi = GetDpiForWindow(from);
    const int offset = scaled(static_cast<int>(cascade % 8) * 27, dpi);
    OffsetRect(&placement.rcNormalPosition, offset, offset);
    placement.showCmd = SW_HIDE;
    placement.flags = 0;
    if (!SetWindowPlacement(to, &placement)) {
        return Presentation::keep;
    }
    return maximized ? Presentation::maximized : Presentation::normal;
}

void present(HWND window, bool activate, Presentation presentation = Presentation::keep) noexcept {
    if (presentation == Presentation::maximized) {
        ShowWindow(window, SW_SHOWMAXIMIZED);
    } else if (presentation == Presentation::normal) {
        ShowWindow(window, activate ? SW_SHOWNORMAL : SW_SHOWNOACTIVATE);
    } else if (activate && IsIconic(window)) {
        ShowWindow(window, SW_RESTORE);
    } else if (!IsWindowVisible(window)) {
        ShowWindow(window, activate ? SW_SHOW : SW_SHOWNA);
    }
    if (activate) {
        SetForegroundWindow(window);
    }
}

} // namespace

class DocumentTabCoordinator::Impl {
public:
    Impl(HINSTANCE instance, UINT open_command, UINT close_command, bool enabled)
        : model(enabled), instance_(instance), open_command_(open_command), close_command_(close_command) {}

    [[nodiscard]] bool attach(HWND host, const std::filesystem::path& path, bool modified, HWND origin);
    void update(HWND host, const std::filesystem::path& path, bool modified);
    void remove(HWND host) noexcept;
    void activate(HWND host, bool keep_tab_focus = false);
    void detach(HWND host);
    void set_enabled(bool enabled);
    [[nodiscard]] HWND tab_control(HWND host) const noexcept;
    void refresh_theme(HWND host) noexcept;
    [[nodiscard]] int layout(HWND host, RECT client, int top, UINT dpi) noexcept;

    DocumentTabs model;

private:
    class TabBar;

    void refresh(HWND host);
    void hide_bar(HWND host) noexcept;
    void move_tab(DocumentTabId id, std::size_t index);
    void close_tab(DocumentTabId id);

    HINSTANCE instance_;
    UINT open_command_, close_command_;
    std::unordered_map<HWND, std::unique_ptr<TabBar>> bars_;
};

class DocumentTabCoordinator::Impl::TabBar {
public:
    TabBar(Impl& owner, HWND host) noexcept : owner_(owner), host_(host) {}
    ~TabBar() {
        if (band_ && IsWindow(band_)) {
            DestroyWindow(band_);
        }
    }
    TabBar(const TabBar&) = delete;
    TabBar& operator=(const TabBar&) = delete;

    [[nodiscard]] bool create(HINSTANCE instance) noexcept;
    void refresh(std::span<const DocumentTabId> order, DocumentTabId selected);
    void refresh_theme() const noexcept;
    void hide() noexcept { ShowWindow(band_, SW_HIDE); }
    [[nodiscard]] HWND handle() const noexcept { return tabs_; }
    [[nodiscard]] int layout(RECT client, int top, UINT dpi) noexcept;

private:
    static LRESULT CALLBACK band_proc(HWND band, UINT message, WPARAM wparam, LPARAM lparam,
        UINT_PTR, DWORD_PTR context) noexcept;
    static LRESULT CALLBACK tab_proc(HWND tabs, UINT message, WPARAM wparam, LPARAM lparam,
        UINT_PTR, DWORD_PTR context) noexcept;
    [[nodiscard]] LRESULT notify(NMHDR& notification);
    [[nodiscard]] std::optional<LRESULT> input(UINT message, WPARAM wparam, LPARAM lparam);
    void draw_tabs(HDC dc) const noexcept;
    [[nodiscard]] int hit(POINT point) const noexcept;
    [[nodiscard]] DocumentTabId item(int index) const noexcept;
    void begin_press(POINT point) noexcept;
    void track_press(POINT point) noexcept;
    void finish_press(POINT point);
    void clear_press() noexcept;
    void popup(POINT screen);

    struct Press {
        DocumentTabId id;
        POINT start;
        bool dragging{};
    };

    Impl& owner_;
    HWND host_;
    HWND band_{}, tabs_{}, new_tab_{};
    std::wstring tooltip_;
    std::optional<Press> press_;
    int highlighted_{-1};
    int hot_tab_{-1};
};

bool DocumentTabCoordinator::Impl::TabBar::create(HINSTANCE instance) noexcept {
    band_ = CreateWindowExW(0, WC_STATICW, nullptr, WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
        0, 0, 0, 0, host_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(document_tab_band_id)), instance, nullptr);
    if (!band_ || !SetWindowSubclass(band_, band_proc, 1, reinterpret_cast<DWORD_PTR>(this))) {
        return false;
    }
    platform::theme_container(band_);
    tabs_ = CreateWindowExW(0, WC_TABCONTROLW, platform::tr(L"文档标签"), WS_CHILD | WS_VISIBLE | WS_TABSTOP |
        WS_CLIPSIBLINGS | WS_CLIPCHILDREN | TCS_TOOLTIPS | TCS_HOTTRACK | TCS_FIXEDWIDTH,
        0, 0, 0, 0, band_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(document_tab_control_id)), instance, nullptr);
    if (!tabs_ || !SetWindowSubclass(tabs_, tab_proc, 1, reinterpret_cast<DWORD_PTR>(this))) {
        return false;
    }
    new_tab_ = CreateWindowExW(0, WC_BUTTONW, platform::tr(L"新建标签"), WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        0, 0, 0, 0, band_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(new_document_tab_button_id)), instance, nullptr);
    if (!new_tab_) {
        return false;
    }
    SendMessageW(tabs_, CCM_SETUNICODEFORMAT, TRUE, 0);
    SendMessageW(tabs_, WM_SETFONT, reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)), FALSE);
    SendMessageW(new_tab_, WM_SETFONT, reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)), FALSE);
    refresh_theme();
    return true;
}

void DocumentTabCoordinator::Impl::TabBar::refresh_theme() const noexcept {
    platform::set_tooltip_theme(TabCtrl_GetToolTips(tabs_), platform::window_is_dark(host_));
    RedrawWindow(band_, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
}

void DocumentTabCoordinator::Impl::TabBar::refresh(std::span<const DocumentTabId> order, DocumentTabId selected) {
    clear_press();
    hot_tab_ = -1;
    SendMessageW(tabs_, WM_SETREDRAW, FALSE, 0);
    struct RepaintOnExit {
        HWND tabs;
        ~RepaintOnExit() {
            SendMessageW(tabs, WM_SETREDRAW, TRUE, 0);
            InvalidateRect(tabs, nullptr, TRUE);
        }
    } redraw{tabs_};
    SendMessageW(tabs_, TCM_DELETEALLITEMS, 0, 0);
    int selected_index = 0;
    for (std::size_t index = 0; index < order.size(); ++index) {
        const auto id = order[index];
        auto title = owner_.model.label(id);
        TCITEMW item{};
        item.mask = TCIF_TEXT | TCIF_PARAM;
        item.pszText = title.data();
        item.lParam = static_cast<LPARAM>(id);
        const auto position = SendMessageW(tabs_, TCM_INSERTITEMW, index, reinterpret_cast<LPARAM>(&item));
        if (id == selected && position >= 0) {
            selected_index = static_cast<int>(position);
        }
    }
    SendMessageW(tabs_, TCM_SETCURSEL, selected_index, 0);
    refresh_tab_arrows(tabs_);
    ShowWindow(band_, SW_SHOWNA);
}

int DocumentTabCoordinator::Impl::TabBar::layout(RECT client, int top, UINT dpi) noexcept {
    if (!band_) {
        return top;
    }
    const int height = scaled(33, dpi);
    const int inset = scaled(4, dpi);
    const int button = std::max(0, std::min<int>(scaled(84, dpi), client.right - inset * 2));
    const int width = std::max<int>(0, client.right - button - inset * 3);
    const auto count = std::max<LRESULT>(1, SendMessageW(tabs_, TCM_GETITEMCOUNT, 0, 0));
    const auto tab_width = std::clamp<int>(static_cast<int>(width / count), scaled(105, dpi), scaled(218, dpi));
    SendMessageW(tabs_, TCM_SETITEMSIZE, 0, MAKELPARAM(tab_width, height - inset));
    MoveWindow(band_, 0, top, client.right, height, TRUE);
    MoveWindow(tabs_, inset, inset, width, height, TRUE);
    MoveWindow(new_tab_, inset * 2 + width, inset, button, height - inset * 2, TRUE);
    refresh_tab_arrows(tabs_);
    return top + height;
}

LRESULT CALLBACK DocumentTabCoordinator::Impl::TabBar::band_proc(HWND band, UINT message, WPARAM wparam,
    LPARAM lparam, UINT_PTR, DWORD_PTR context) noexcept {
    auto& bar = *reinterpret_cast<TabBar*>(context);
    try {
        if (message == WM_NOTIFY && lparam) {
            auto& notification = *reinterpret_cast<NMHDR*>(lparam);
            if (notification.hwndFrom == bar.tabs_ || notification.hwndFrom == TabCtrl_GetToolTips(bar.tabs_)) {
                return bar.notify(notification);
            }
        }
        if (message == WM_COMMAND && LOWORD(wparam) == new_document_tab_button_id && HIWORD(wparam) == BN_CLICKED) {
            PostMessageW(bar.host_, WM_COMMAND, MAKEWPARAM(bar.owner_.open_command_, 0), 0);
            return 0;
        }
    } catch (...) {
        MessageBeep(MB_ICONERROR);
    }
    if (message == WM_NCDESTROY) {
        RemoveWindowSubclass(band, band_proc, 1);
        bar.band_ = nullptr;
    }
    return DefSubclassProc(band, message, wparam, lparam);
}

LRESULT CALLBACK DocumentTabCoordinator::Impl::TabBar::tab_proc(HWND tabs, UINT message, WPARAM wparam,
    LPARAM lparam, UINT_PTR, DWORD_PTR context) noexcept {
    auto& bar = *reinterpret_cast<TabBar*>(context);
    try {
        if (auto result = paint_dark_control(tabs, message, wparam, lparam, [&](HDC dc) { bar.draw_tabs(dc); })) {
            return *result;
        }
        if (auto handled = bar.input(message, wparam, lparam)) {
            return *handled;
        }
    } catch (...) {
        MessageBeep(MB_ICONERROR);
    }
    if (message == WM_NCDESTROY) {
        RemoveWindowSubclass(tabs, tab_proc, 1);
        bar.tabs_ = nullptr;
    }
    return DefSubclassProc(tabs, message, wparam, lparam);
}

LRESULT DocumentTabCoordinator::Impl::TabBar::notify(NMHDR& notification) {
    if (notification.hwndFrom == tabs_ && notification.code == TCN_SELCHANGE) {
        const auto chosen = static_cast<int>(SendMessageW(tabs_, TCM_GETCURSEL, 0, 0));
        owner_.activate(window_for(item(chosen)), true);
    } else if (notification.hwndFrom == TabCtrl_GetToolTips(tabs_) && notification.code == TTN_GETDISPINFOW) {
        auto& description = reinterpret_cast<NMTTDISPINFOW&>(notification);
        const auto* entry = owner_.model.entry(item(static_cast<int>(notification.idFrom)));
        if (entry) {
            tooltip_ = entry->identity.path.native();
            description.lpszText = tooltip_.data();
        }
    }
    return 0;
}

void DocumentTabCoordinator::Impl::TabBar::draw_tabs(HDC dc) const noexcept {
    RECT client{};
    GetClientRect(tabs_, &client);
    fill_theme_rect(dc, client, dark_colors.surface);
    const int saved = SaveDC(dc);
    if (!saved) return;
    if (const auto arrows = FindWindowExW(tabs_, nullptr, UPDOWN_CLASSW, nullptr); arrows && IsWindowVisible(arrows)) {
        RECT area{};
        if (GetWindowRect(arrows, &area)) {
            MapWindowPoints(nullptr, tabs_, reinterpret_cast<POINT*>(&area), 2);
            IntersectClipRect(dc, client.left, client.top, area.left, client.bottom);
        }
    }
    if (const auto font = SendMessageW(tabs_, WM_GETFONT, 0, 0)) SelectObject(dc, reinterpret_cast<HFONT>(font));
    SetBkMode(dc, TRANSPARENT);
    const auto count = TabCtrl_GetItemCount(tabs_);
    const auto selected = TabCtrl_GetCurSel(tabs_);
    const bool focused = GetFocus() == tabs_ && !(SendMessageW(tabs_, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS);
    const auto dpi = GetDpiForWindow(tabs_);
    for (int index = 0; index < count; ++index) {
        RECT area{};
        if (!TabCtrl_GetItemRect(tabs_, index, &area) || !RectVisible(dc, &area)) continue;
        const bool active = index == selected;
        const auto background = index == highlighted_ ? dark_colors.pressed : index == hot_tab_ ? dark_colors.hover
            : active ? dark_colors.button : dark_colors.field;
        fill_theme_rect(dc, area, dark_colors.border);
        InflateRect(&area, -1, -1);
        fill_theme_rect(dc, area, background);
        if (active) fill_theme_rect(dc, {area.left, area.top, area.right, area.top + scaled(2, dpi)}, dark_colors.accent);
        if (active && focused) DrawFocusRect(dc, &area);

        wchar_t text[512]{};
        TCITEMW item{.mask = TCIF_TEXT, .pszText = text, .cchTextMax = static_cast<int>(std::size(text))};
        if (TabCtrl_GetItem(tabs_, index, &item)) {
            InflateRect(&area, -scaled(7, dpi), 0);
            SetTextColor(dc, active || index == hot_tab_ ? dark_colors.text : dark_colors.muted);
            DrawTextW(dc, text, -1, &area, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        }
    }
    RestoreDC(dc, saved);
}

std::optional<LRESULT> DocumentTabCoordinator::Impl::TabBar::input(UINT message, WPARAM wparam, LPARAM lparam) {
    const POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
    switch (message) {
    case WM_LBUTTONDOWN:
        if (hit(point) >= 0) {
            begin_press(point);
            return 0;
        }
        break;
    case WM_MOUSEMOVE:
    case WM_MOUSELEAVE:
        if (message == WM_MOUSEMOVE && press_ && (wparam & MK_LBUTTON)) {
            track_press(point);
            return 0;
        }
        if (message == WM_MOUSELEAVE || platform::window_is_dark(host_)) {
            const int index = message == WM_MOUSEMOVE ? hit(point) : -1;
            if (std::exchange(hot_tab_, index) != index) InvalidateRect(tabs_, nullptr, FALSE);
            if (index >= 0) {
                TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE, tabs_, 0};
                TrackMouseEvent(&tracking);
            }
        }
        break;
    case WM_LBUTTONUP:
        if (press_) {
            finish_press(point);
            return 0;
        }
        break;
    case WM_CAPTURECHANGED:
    case WM_CANCELMODE:
        clear_press();
        break;
    case WM_MBUTTONUP:
        owner_.close_tab(item(hit(point)));
        return 0;
    case WM_CONTEXTMENU:
        popup(point);
        return 0;
    }
    return std::nullopt;
}

int DocumentTabCoordinator::Impl::TabBar::hit(POINT point) const noexcept {
    TCHITTESTINFO tested{point, 0};
    return static_cast<int>(SendMessageW(tabs_, TCM_HITTEST, 0, reinterpret_cast<LPARAM>(&tested)));
}

DocumentTabId DocumentTabCoordinator::Impl::TabBar::item(int index) const noexcept {
    TCITEMW item{};
    item.mask = TCIF_PARAM;
    return index >= 0 && SendMessageW(tabs_, TCM_GETITEMW, index, reinterpret_cast<LPARAM>(&item))
        ? static_cast<DocumentTabId>(item.lParam) : 0;
}

void DocumentTabCoordinator::Impl::TabBar::begin_press(POINT point) noexcept {
    const auto id = item(hit(point));
    if (id) {
        press_ = Press{id, point};
        SetFocus(tabs_);
        SetCapture(tabs_);
    }
}

void DocumentTabCoordinator::Impl::TabBar::track_press(POINT point) noexcept {
    const auto dpi = GetDpiForWindow(host_);
    const auto distance = std::max(std::abs(point.x - press_->start.x), std::abs(point.y - press_->start.y));
    if (!press_->dragging && distance < scaled(6, dpi)) {
        return;
    }
    press_->dragging = true;
    const auto index = hit(point);
    if (index == highlighted_) {
        return;
    }
    if (highlighted_ >= 0) {
        SendMessageW(tabs_, TCM_HIGHLIGHTITEM, highlighted_, FALSE);
    }
    highlighted_ = index;
    if (index >= 0) {
        SendMessageW(tabs_, TCM_HIGHLIGHTITEM, index, TRUE);
    }
}

void DocumentTabCoordinator::Impl::TabBar::finish_press(POINT point) {
    const auto press = *press_;
    const auto index = hit(point);
    clear_press();
    if (!press.dragging) {
        if (item(index) == press.id) {
            owner_.activate(window_for(press.id), true);
        }
        return;
    }
    if (index >= 0) {
        owner_.move_tab(press.id, static_cast<std::size_t>(index));
        return;
    }
    const int threshold = scaled(24, GetDpiForWindow(host_));
    RECT client{};
    GetClientRect(tabs_, &client);
    if (point.y < -threshold || point.y > client.bottom + threshold) {
        owner_.detach(window_for(press.id));
    }
}

void DocumentTabCoordinator::Impl::TabBar::clear_press() noexcept {
    press_.reset();
    if (highlighted_ >= 0) {
        SendMessageW(tabs_, TCM_HIGHLIGHTITEM, std::exchange(highlighted_, -1), FALSE);
    }
    if (GetCapture() == tabs_ && tabs_) {
        ReleaseCapture();
    }
}

void DocumentTabCoordinator::Impl::TabBar::popup(POINT screen) {
    int index = static_cast<int>(SendMessageW(tabs_, TCM_GETCURSEL, 0, 0));
    if (screen.x == -1 && screen.y == -1) {
        RECT item_bounds{};
        if (TabCtrl_GetItemRect(tabs_, index, &item_bounds)) {
            screen = {item_bounds.left, item_bounds.bottom};
            ClientToScreen(tabs_, &screen);
        }
    } else {
        auto client = screen;
        ScreenToClient(tabs_, &client);
        index = hit(client);
    }
    const auto id = item(index);
    if (!id) {
        return;
    }

    const HMENU menu = CreatePopupMenu();
    if (!menu) {
        return;
    }
    const auto count = owner_.model.group(id).size();
    AppendMenuW(menu, MF_STRING, 1, platform::tr(L"关闭标签"));
    AppendMenuW(menu, MF_STRING, 2, platform::tr(L"移到独立窗口"));
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (index > 0 ? MF_ENABLED : MF_GRAYED), 3, platform::tr(L"左移"));
    AppendMenuW(menu, MF_STRING | (static_cast<std::size_t>(index + 1) < count ? MF_ENABLED : MF_GRAYED), 4, platform::tr(L"右移"));
    const auto action = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screen.x, screen.y, 0, band_, nullptr);
    DestroyMenu(menu);
    switch (action) {
    case 1: owner_.close_tab(id); break;
    case 2: owner_.detach(window_for(id)); break;
    case 3: owner_.move_tab(id, static_cast<std::size_t>(index - 1)); break;
    case 4: owner_.move_tab(id, static_cast<std::size_t>(index + 1)); break;
    }
}

bool DocumentTabCoordinator::Impl::attach(HWND host, const std::filesystem::path& path, bool modified, HWND origin) {
    const auto origin_id = model.entry(tab_id(origin)) ? tab_id(origin) : model.active();
    const HWND previous = model.enabled() ? window_for(model.selected(origin_id)) : nullptr;
    if (!IsWindow(host) || !model.insert({tab_id(host), identify_document(path), modified}, origin_id)) {
        return false;
    }
    const auto placement = inherit_placement(previous, host);
    refresh(host);
    present(host, true, placement);
    if (previous && previous != host) {
        ShowWindow(previous, SW_HIDE);
    }
    return true;
}

void DocumentTabCoordinator::Impl::update(HWND host, const std::filesystem::path& path, bool modified) {
    const auto id = tab_id(host);
    const auto* tab = model.entry(id);
    if (!tab) {
        return;
    }
    auto identity = modified && tab->identity.path == path ? tab->identity : identify_document(path);
    const bool label_changed = tab->modified != modified || tab->identity.path != identity.path;
    if (model.update({id, std::move(identity), modified}) && label_changed) {
        refresh(window_for(model.selected(id)));
    }
}

void DocumentTabCoordinator::Impl::remove(HWND host) noexcept {
    const auto id = tab_id(host);
    const auto order = model.group(id);
    const auto previous_selection = model.selected(id);
    const auto next = order.size() > 1 ? (order.front() == id ? order[1] : order.front()) : 0;
    const bool was_active = model.active() == id;
    model.remove(id);
    bars_.erase(host);
    const HWND revealed = next ? window_for(model.selected(next)) : was_active ? window_for(model.active()) : nullptr;
    if (!revealed) {
        return;
    }
    try {
        refresh(revealed);
    } catch (...) {
        hide_bar(revealed);
    }
    if (next && previous_selection == id) {
        const auto placement = inherit_placement(host, revealed);
        present(revealed, was_active, placement);
        ShowWindow(host, SW_HIDE);
    } else if (was_active) {
        present(revealed, true);
    }
}

void DocumentTabCoordinator::Impl::activate(HWND host, bool keep_tab_focus) {
    const HWND previous = window_for(model.selected(tab_id(host)));
    if (!previous || !IsWindowEnabled(host) || !model.select(tab_id(host))) {
        return;
    }
    if (previous != host) {
        const auto placement = inherit_placement(previous, host);
        refresh(host);
        present(host, true, placement);
        ShowWindow(previous, SW_HIDE);
    } else {
        present(host, true);
    }
    if (keep_tab_focus) {
        SetFocus(tab_control(host));
    }
}

void DocumentTabCoordinator::Impl::detach(HWND host) {
    const auto id = tab_id(host);
    const auto order = model.group(id);
    if (order.size() < 2) {
        return;
    }
    const HWND previous = window_for(model.selected(id));
    const auto other = order.front() == id ? order[1] : order.front();
    if (!model.detach(id)) {
        return;
    }
    const HWND remaining = window_for(model.selected(other));
    const auto remaining_placement = previous == host ? inherit_placement(previous, remaining) : Presentation::keep;
    const auto detached_placement = inherit_placement(previous, host, 1);
    refresh(remaining);
    refresh(host);
    present(remaining, false, remaining_placement);
    present(host, true, detached_placement);
}

void DocumentTabCoordinator::Impl::set_enabled(bool enabled) {
    if (enabled == model.enabled()) {
        return;
    }
    const auto visible = model.visible();
    if (!model.set_enabled(enabled)) {
        return;
    }
    const HWND active = window_for(model.active());
    if (enabled) {
        for (const auto id : visible) {
            if (id != model.active()) {
                ShowWindow(window_for(id), SW_HIDE);
            }
        }
        refresh(active);
        return;
    }

    std::size_t cascade = 1;
    for (const auto id : model.visible()) {
        const HWND host = window_for(id);
        if (std::ranges::find(visible, id) == visible.end()) {
            const auto placement = inherit_placement(active, host, cascade++);
            present(host, false, placement);
        }
        refresh(host);
    }
}

HWND DocumentTabCoordinator::Impl::tab_control(HWND host) const noexcept {
    const auto bar = bars_.find(host);
    return model.group(tab_id(host)).size() > 1 && bar != bars_.end() ? bar->second->handle() : nullptr;
}

void DocumentTabCoordinator::Impl::refresh_theme(HWND host) noexcept {
    const auto bar = bars_.find(host);
    if (bar != bars_.end()) bar->second->refresh_theme();
}

int DocumentTabCoordinator::Impl::layout(HWND host, RECT client, int top, UINT dpi) noexcept {
    const auto bar = bars_.find(host);
    return model.group(tab_id(host)).size() > 1 && bar != bars_.end() ? bar->second->layout(client, top, dpi) : top;
}

void DocumentTabCoordinator::Impl::refresh(HWND host) {
    if (!host || !IsWindow(host)) {
        return;
    }
    const auto id = tab_id(host);
    const auto order = model.group(id);
    if (order.size() < 2) {
        hide_bar(host);
    } else {
        auto bar = bars_.find(host);
        if (bar == bars_.end()) {
            auto created = std::make_unique<TabBar>(*this, host);
            if (!created->create(instance_)) {
                return;
            }
            bar = bars_.emplace(host, std::move(created)).first;
        }
        bar->second->refresh(order, model.selected(id));
    }
    PostMessageW(host, document_tabs_changed, 0, 0);
}

void DocumentTabCoordinator::Impl::hide_bar(HWND host) noexcept {
    const auto bar = bars_.find(host);
    if (bar != bars_.end()) {
        bar->second->hide();
    }
}

void DocumentTabCoordinator::Impl::move_tab(DocumentTabId id, std::size_t index) {
    if (model.reorder(id, index)) {
        refresh(window_for(model.selected(id)));
    }
}

void DocumentTabCoordinator::Impl::close_tab(DocumentTabId id) {
    const HWND host = window_for(id);
    if (model.entry(id) && IsWindowEnabled(host)) {
        activate(host);
        PostMessageW(host, WM_COMMAND, MAKEWPARAM(close_command_, 0), 0);
    }
}

DocumentTabCoordinator::DocumentTabCoordinator(HINSTANCE instance, UINT open_command, UINT close_command, bool enabled)
    : impl_(std::make_unique<Impl>(instance, open_command, close_command, enabled)) {}

DocumentTabCoordinator::~DocumentTabCoordinator() = default;

HWND DocumentTabCoordinator::find_document(const std::filesystem::path& path) const {
    return window_for(impl_->model.find(identify_document(path)));
}

bool DocumentTabCoordinator::attach_window(HWND window, const std::filesystem::path& path, bool modified, HWND origin) {
    return impl_->attach(window, path, modified, origin);
}

void DocumentTabCoordinator::update_window(HWND window, const std::filesystem::path& path, bool modified) {
    impl_->update(window, path, modified);
}

void DocumentTabCoordinator::remove_window(HWND window) noexcept {
    impl_->remove(window);
}

void DocumentTabCoordinator::note_activation(HWND window) noexcept {
    const auto id = tab_id(window);
    if (id && impl_->model.selected(id) == id) {
        static_cast<void>(impl_->model.select(id));
    }
}

void DocumentTabCoordinator::activate(HWND window) {
    impl_->activate(window);
}

void DocumentTabCoordinator::advance(HWND window, bool backwards) {
    impl_->activate(window_for(impl_->model.adjacent(tab_id(window), backwards)));
}

void DocumentTabCoordinator::detach(HWND window) {
    impl_->detach(window);
}

void DocumentTabCoordinator::set_enabled(bool enabled) {
    impl_->set_enabled(enabled);
}

bool DocumentTabCoordinator::enabled() const noexcept {
    return impl_->model.enabled();
}

bool DocumentTabCoordinator::has_multiple_tabs(HWND window) const noexcept {
    return impl_->model.group(tab_id(window)).size() > 1;
}

HWND DocumentTabCoordinator::tab_control(HWND window) const noexcept {
    return impl_->tab_control(window);
}

void DocumentTabCoordinator::refresh_theme(HWND window) noexcept {
    impl_->refresh_theme(window);
}

int DocumentTabCoordinator::layout(HWND window, RECT client, int top, UINT dpi) noexcept {
    return impl_->layout(window, client, top, dpi);
}

} // namespace easymarkdown::app
