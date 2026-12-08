#include "app/document_tabs.h"
#include "platform/window_theme.h"
#include "platform/workspace_appearance.h"

#include <commctrl.h>

#include <algorithm>
#include <array>
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {

namespace app = easymarkdown::app;
namespace platform = easymarkdown::platform;
namespace fs = std::filesystem;

void require(bool condition, std::string_view message) {
    if (!condition) {
        throw std::runtime_error(std::string(message));
    }
}

app::DocumentTab tab(app::DocumentTabId id, const wchar_t* path, bool modified = false) {
    return {id, app::DocumentIdentity{fs::path(path), std::nullopt}, modified};
}

void test_selection_and_order() {
    app::DocumentTabs tabs;
    require(tabs.active() == 0 && tabs.visible().empty(), "empty workspace has no selection");
    require(tabs.insert(tab(1, L"C:\\one.md")), "insert initial document");
    require(tabs.insert(tab(2, L"C:\\two.md"), 1), "open another document in the group");
    require(tabs.insert(tab(3, L"C:\\three.md"), 2), "open a third document in the same group");
    require(std::ranges::equal(tabs.group(1), std::array{1u, 2u, 3u}), "open order");
    require(tabs.selected(1) == 3 && tabs.active() == 3, "most recent tab is visible");
    require(tabs.adjacent(3, false) == 1 && tabs.adjacent(1, true) == 3, "cycle across group boundaries");
    require(tabs.reorder(3, 0), "move last tab first");
    require(tabs.reorder(1, 2), "move middle tab last");
    require(std::ranges::equal(tabs.group(1), std::array{3u, 2u, 1u}), "dragging updates order without changing tab identity");
    require(tabs.select(2) && tabs.selected(3) == 2 && tabs.active() == 2, "selection independent of open window");
    tabs.remove(2);
    require(tabs.active() == 1 && tabs.selected(3) == 1, "closing the active tab selects the next one");
    tabs.remove(3);
    require(tabs.group(1).size() == 1 && tabs.active() == 1, "closing a background tab does not activate a different document");
    tabs.remove(1);
    require(tabs.active() == 0 && tabs.visible().empty(), "closing the last document clears the group");
}

void test_detach_and_preferences() {
    app::DocumentTabs tabs;
    require(tabs.insert(tab(1, L"C:\\one.md", true)) && tabs.insert(tab(2, L"C:\\two.md")) &&
        tabs.insert(tab(3, L"C:\\three.md")), "prepare three tabs");
    require(tabs.select(1) && tabs.detach(1), "move selected tab into an independent window");
    require(std::ranges::equal(tabs.visible(), std::array{1u, 2u}) && tabs.active() == 1, "show the detached tab and its neighbor");
    require(tabs.entry(1)->modified, "moving a tab preserves its unsaved state");
    require(tabs.reorder(3, 0), "reorder the original group");
    require(tabs.set_enabled(false), "switch to separate windows");
    require(std::ranges::equal(tabs.visible(), std::array{1u, 3u, 2u}), "each document is visible and keeps group order when split");
    require(tabs.insert(tab(4, L"C:\\four.md"), 2) && tabs.group(2).size() == 1,
        "opening while disabled creates an independent window");
    require(tabs.select(1) && tabs.set_enabled(true), "turn grouping on while keeping focus");
    require(std::ranges::equal(tabs.group(1), std::array{1u, 3u, 2u, 4u}) && tabs.selected(4) == 1,
        "regroup in the prior order on the previously selected tab");
    require(!tabs.reorder(1, 4) && !tabs.detach(99) && !tabs.select(99), "reject invalid tab operations");
}

void test_document_identity_and_labels() {
    app::DocumentTabs tabs;
    require(tabs.insert(tab(1, L"C:\\ParentA\\work\\notes.md")), "insert first path");
    require(tabs.insert(tab(2, L"C:\\ParentB\\work\\notes.md", true)), "same filename in a different directory opens independently");
    require(tabs.find(tab(3, L"c:\\parenta\\WORK\\NOTES.md").identity) == 1,
        "case-only differences resolve to the already open document");
    require(!tabs.insert(tab(3, L"c:\\parenta\\WORK\\NOTES.md")), "duplicate path never creates a second tab");
    require(!tabs.update(tab(2, L"C:\\ParentA\\work\\notes.md")), "renaming to an open document is rejected");
    require(tabs.label(1).find(L"ParentA") != std::wstring::npos &&
        tabs.label(2).starts_with(L"* notes.md") && tabs.label(2).find(L"ParentB") != std::wstring::npos,
        "the labels disambiguate identical names and show the unsaved marker");
    require(tabs.update(tab(2, L"C:\\ParentB\\work\\renamed.md")), "rename updates the existing tab");
    require(tabs.label(2) == L"renamed.md" && tabs.label(1) == L"notes.md" &&
        tabs.find(tab(3, L"C:\\ParentB\\work\\notes.md").identity) == 0, "rename refreshes document lookup and clears ambiguity");

    const app::DocumentFileId file_a{123, {1, 2, 3}};
    const app::DocumentFileId file_b{123, {1, 2, 4}};
    require(tabs.insert({4, {L"C:\\link.md", file_a}}), "insert a file id");
    require(tabs.find({L"C:\\alias.md", file_a}) == 4, "hard links use one session");
    require(tabs.find({L"C:\\LINK.md", file_b}) == 0, "known distinct files in a case-sensitive directory stay separate");
    require(tabs.find({L"C:\\link.md", file_b}) == 4, "an atomic replacement of the same named file reuses its open tab");
}

struct FileFixture {
    fs::path directory;
    fs::path path;
    fs::path alias;

    ~FileFixture() {
        std::error_code error;
        fs::remove(alias, error);
        fs::remove(path, error);
        fs::remove(directory, error);
    }
};

void test_actual_file_identity() {
    const auto directory = fs::temp_directory_path() /
        (L"easymarkdown-tabs-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
    require(fs::create_directory(directory), "create an isolated directory for file identity tests");
    const FileFixture files{directory, directory / L"中文文档.md", directory / L"另一入口.md"};
    const auto file = CreateFileW(files.path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    require(file != INVALID_HANDLE_VALUE, "create Unicode document");
    CloseHandle(file);
    require(CreateHardLinkW(files.alias.c_str(), files.path.c_str(), nullptr), "create a hardlink in the fixture directory");

    const auto identity = app::identify_document(files.directory / L"." / files.path.filename());
    require(identity.path == files.path && identity.file_id.has_value(), "the real path is normalized and resolved to a Windows file ID");
    app::DocumentTabs tabs;
    require(tabs.insert({1, identity}), "attach a document with a real file identity");
    require(tabs.find(app::identify_document(files.alias)) == 1, "hardlinked path resolves to the existing session");
}

bool on_isolated_desktop() noexcept {
    const auto input = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (!input) {
        return false;
    }
    wchar_t foreground[256]{}, current[256]{};
    const auto thread = GetThreadDesktop(GetCurrentThreadId());
    const bool names = GetUserObjectInformationW(input, UOI_NAME, foreground, sizeof(foreground), nullptr) &&
        GetUserObjectInformationW(thread, UOI_NAME, current, sizeof(current), nullptr);
    CloseDesktop(input);
    return names && std::wstring_view(foreground) != std::wstring_view(current);
}

struct NativeWindows {
    HINSTANCE instance = GetModuleHandleW(nullptr);
    HWND first = CreateWindowExW(0, WC_STATICW, L"First tab fixture", WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, 520, 240, nullptr, nullptr, instance, nullptr);
    HWND second = CreateWindowExW(0, WC_STATICW, L"Second tab fixture", WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, 520, 240, nullptr, nullptr, instance, nullptr);

    ~NativeWindows() {
        if (first) DestroyWindow(first);
        if (second) DestroyWindow(second);
    }
};

COLORREF sample_tab_color(HWND pane, POINT point) {
    RECT client{};
    require(GetClientRect(pane, &client) && PtInRect(&client, point), "tab pixel is inside the client area");
    BITMAPINFO format{};
    format.bmiHeader = {sizeof(BITMAPINFOHEADER), client.right, -client.bottom, 1, 24, BI_RGB};
    void* pixels{};
    const std::unique_ptr<std::remove_pointer_t<HBITMAP>, decltype(&DeleteObject)> bitmap(
        CreateDIBSection(nullptr, &format, DIB_RGB_COLORS, &pixels, nullptr, 0), DeleteObject);
    const std::unique_ptr<std::remove_pointer_t<HDC>, decltype(&DeleteDC)> dc(CreateCompatibleDC(nullptr), DeleteDC);
    require(bitmap && dc, "create a surface to capture the tab strip");
    const auto old = SelectObject(dc.get(), bitmap.get());
    require(old && old != HGDI_ERROR, "select the tab capture surface");
    constexpr auto uncaptured = RGB(255, 0, 255);
    const bool marked = SetPixelV(dc.get(), point.x, point.y, uncaptured) != FALSE;
    SendMessageW(pane, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(dc.get()), PRF_CLIENT | PRF_ERASEBKGND);
    const auto color = GetPixel(dc.get(), point.x, point.y);
    SelectObject(dc.get(), old);
    require(marked && color != CLR_INVALID && color != uncaptured, "capture the actual tab color");
    return color;
}

void test_native_appearance(app::DocumentTabCoordinator& tabs, HWND host, HWND pane, const RECT& selected) {
    HIGHCONTRASTW contrast{sizeof(contrast)};
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) && (contrast.dwFlags & HCF_HIGHCONTRASTON)) return;
    const auto dpi = GetDpiForWindow(pane);
    const POINT point{selected.left + platform::workspace_scale(7, dpi), (selected.top + selected.bottom) / 2};
    platform::apply_window_theme(host, false);
    tabs.refresh_theme(host);
    const auto light = sample_tab_color(pane, point);
    const auto light_colors = platform::workspace_colors(host);
    require(light == light_colors.raised, "the selected light tab is raised above the strip");
    require(sample_tab_color(pane, {selected.left + 1, selected.top + 1}) == light_colors.sidebar,
        "the selected tab leaves an inset around its surface");
    platform::apply_window_theme(host, true);
    tabs.refresh_theme(host);
    const auto dark = sample_tab_color(pane, point);
    require(dark == platform::workspace_colors(host).raised && dark != light,
        "the native tab strip applies the application dark theme");
    RECT after{};
    require(TabCtrl_GetItemRect(pane, 1, &after) && EqualRect(&selected, &after) && TabCtrl_GetCurSel(pane) == 1,
        "switching theme preserves the native tab geometry and selection");
    platform::apply_window_theme(host, false);
    tabs.refresh_theme(host);
    require(sample_tab_color(pane, point) == light, "switching back restores the light tab strip");
}

void test_native_control() {
    require(on_isolated_desktop(), "The Win32 window test requires a desktop other than the input desktop.");
    const INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_TAB_CLASSES};
    require(InitCommonControlsEx(&controls), "initialize Win32 tab controls");
    const NativeWindows windows;
    require(windows.first && windows.second, "create isolated windows");

    constexpr UINT open = 1200, close = 1201;
    app::DocumentTabCoordinator tabs(windows.instance, open, close);
    require(tabs.attach_window(windows.first, L"C:\\test alpha.md", true), "register first window");
    tabs.activate(windows.first);
    require(tabs.layout(windows.first, {0, 0, 500, 200}, 0, 96) == 0, "single tab doesn't occupy the client area");
    require(tabs.attach_window(windows.second, L"C:\\test beta.md", false, windows.first), "open second as a tab");
    require(!IsWindowVisible(windows.first) && IsWindowVisible(windows.second), "only the selected document window is visible");
    require(tabs.layout(windows.second, {0, 0, 500, 200}, 0, 96) > 0, "a visible tab strip occupies measured space");
    const HWND pane = tabs.tab_control(windows.second);
    require(IsWindowVisible(pane) && SendMessageW(pane, TCM_GETITEMCOUNT, 0, 0) == 2 &&
        SendMessageW(pane, TCM_GETCURSEL, 0, 0) == 1, "real tab control reports both tabs and current selection");
    require(tabs.find_document(L"c:\\test alpha.md") == windows.first, "find a document in the other real window");
    const auto band = GetParent(pane);
    const auto add_button = GetDlgItem(band, app::new_document_tab_button_id);
    require(IsWindowVisible(add_button), "the new-tab button is visible and native");
    SendMessageW(add_button, BM_CLICK, 0, 0);
    MSG posted{};
    require(PeekMessageW(&posted, windows.second, WM_COMMAND, WM_COMMAND, PM_REMOVE) &&
        LOWORD(posted.wParam) == open, "new-tab invokes the owning window's open command");
    NMTTDISPINFOW tooltip{};
    tooltip.hdr.hwndFrom = TabCtrl_GetToolTips(pane);
    tooltip.hdr.code = TTN_GETDISPINFOW;
    SendMessageW(band, WM_NOTIFY, 0, reinterpret_cast<LPARAM>(&tooltip));
    require(tooltip.lpszText && std::wstring_view(tooltip.lpszText) == L"C:\\test alpha.md",
        "native tooltip displays the path, including for clipped labels");

    RECT first{}, second{};
    require(TabCtrl_GetItemRect(pane, 0, &first) && TabCtrl_GetItemRect(pane, 1, &second), "tab item geometry is accessible");
    test_native_appearance(tabs, windows.second, pane, second);
    const auto center = [](RECT area) { return MAKELPARAM((area.left + area.right) / 2, (area.top + area.bottom) / 2); };
    SendMessageW(pane, WM_LBUTTONDOWN, MK_LBUTTON, center(first));
    SendMessageW(pane, WM_MOUSEMOVE, MK_LBUTTON, center(second));
    SendMessageW(pane, WM_LBUTTONUP, 0, center(second));
    require(SendMessageW(pane, TCM_GETCURSEL, 0, 0) == 0, "dragging updates the underlying order while preserving selection");

    require(TabCtrl_GetItemRect(pane, 1, &second), "read the reordered tab geometry");
    SendMessageW(pane, WM_LBUTTONDOWN, MK_LBUTTON, center(second));
    SendMessageW(pane, WM_LBUTTONUP, 0, center(second));
    require(IsWindowVisible(windows.first) && !IsWindowVisible(windows.second), "clicking another tab reveals the existing window");
    tabs.advance(windows.first, true);
    require(!IsWindowVisible(windows.first) && IsWindowVisible(windows.second), "Ctrl+Shift+Tab action reveals the adjacent window");
    tabs.activate(windows.first);
    tabs.set_enabled(false);
    require(IsWindowVisible(windows.first) && IsWindowVisible(windows.second) &&
        tabs.layout(windows.first, {0, 0, 500, 200}, 0, 96) == 0, "disable tabs by splitting existing windows");
    tabs.set_enabled(true);
    require(IsWindowVisible(windows.first) && !IsWindowVisible(windows.second), "regroup at the prior document");
    ShowWindow(windows.first, SW_MAXIMIZE);
    tabs.activate(windows.second);
    require(IsZoomed(windows.second), "selecting a tab preserves the group's maximized state");
    tabs.detach(windows.second);
    require(IsWindowVisible(windows.first) && IsWindowVisible(windows.second) &&
        IsZoomed(windows.first) && !IsZoomed(windows.second), "detaching keeps the old group maximized and reveals an independent window");
    tabs.set_enabled(false);
    tabs.set_enabled(true);
    tabs.activate(windows.first);
    const auto closing_tab = tabs.tab_control(windows.first);
    require(tabs.layout(windows.first, {0, 0, 500, 200}, 0, 96) > 0, "closing uses the active tab band");
    const auto closing_index = static_cast<int>(SendMessageW(closing_tab, TCM_GETCURSEL, 0, 0));
    RECT closing_bounds{};
    require(TabCtrl_GetItemRect(closing_tab, closing_index, &closing_bounds), "the selected tab has a clickable rectangle");
    SendMessageW(closing_tab, WM_MBUTTONUP, 0, center(closing_bounds));
    require(PeekMessageW(&posted, windows.first, WM_COMMAND, WM_COMMAND, PM_REMOVE) &&
        LOWORD(posted.wParam) == close && tabs.has_multiple_tabs(windows.first),
        "closing a tab goes through the owning window's existing confirmation command");
    tabs.remove_window(windows.first);
    require(IsWindowVisible(windows.second) && !tabs.has_multiple_tabs(windows.second), "closing the selected tab reveals its neighbor");
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    try {
        if (argc == 2 && std::wstring_view(argv[1]) == L"--desktop") {
            test_native_control();
            std::cout << "PASS: Win32 tab control and independent windows\n";
        } else {
            test_selection_and_order();
            test_detach_and_preferences();
            test_document_identity_and_labels();
            test_actual_file_identity();
            std::cout << "PASS: tab order, selection, grouping, and document identity\n";
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
