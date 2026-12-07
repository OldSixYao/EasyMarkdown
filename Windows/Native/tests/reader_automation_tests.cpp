#include <windows.h>
#include <ole2.h>
#include <UIAutomation.h>
#include <wrl/client.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

constexpr int reader_id = 205;
constexpr int editor_id = 202;
constexpr WPARAM save_command = 1002;
constexpr UINT scintilla_current_position = 2008;
constexpr UINT scintilla_length = 2006;
constexpr UINT scintilla_character = 2007;
constexpr UINT scintilla_go_to_position = 2025;
constexpr UINT scintilla_selections = 2570;
constexpr UINT scintilla_undo = 2176;
constexpr UINT scintilla_read_only = 2140;
constexpr UINT scintilla_modified = 2159;
constexpr std::wstring_view edit_prompt_title = L"开始编辑";
constexpr std::wstring_view final_sentence = L"A distant paragraph for the accessibility test.";

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void require(HRESULT result, const char* message) {
    if (FAILED(result)) {
        std::cerr << "HRESULT 0x" << std::hex << static_cast<unsigned long>(result) << '\n';
        throw std::runtime_error(message);
    }
}

std::wstring desktop_name(HDESK desktop) {
    DWORD bytes{};
    GetUserObjectInformationW(desktop, UOI_NAME, nullptr, 0, &bytes);
    if (bytes < sizeof(wchar_t) || bytes > 4096) {
        return {};
    }
    std::wstring name(bytes / sizeof(wchar_t), L'\0');
    if (!GetUserObjectInformationW(desktop, UOI_NAME, name.data(), bytes, &bytes)) {
        return {};
    }
    name.resize(std::char_traits<wchar_t>::length(name.c_str()));
    return name;
}

std::wstring environment_value(PCWSTR variable) {
    const auto capacity = GetEnvironmentVariableW(variable, nullptr, 0);
    if (capacity <= 1 || capacity > 32767) {
        return {};
    }
    std::wstring value(capacity, L'\0');
    const auto length = GetEnvironmentVariableW(variable, value.data(), capacity);
    if (!length || length >= capacity) {
        return {};
    }
    value.resize(length);
    return value;
}

bool same_desktop(const std::wstring& left, const std::wstring& right) noexcept {
    return CompareStringOrdinal(left.c_str(), -1, right.c_str(), -1, TRUE) == CSTR_EQUAL;
}

std::wstring isolated_desktop() {
    const auto expected = environment_value(L"EASYMARKDOWN_TEST_DESKTOP");
    const auto current = desktop_name(GetThreadDesktop(GetCurrentThreadId()));
    require(!expected.empty() && !current.empty() && same_desktop(current, expected),
        "Start the UI Automation check through the isolated desktop launcher.");
    require(!environment_value(L"EASYMARKDOWN_TEST_DATA").empty(), "The UI Automation check needs isolated application data.");

    const std::unique_ptr<std::remove_pointer_t<HDESK>, decltype(&CloseDesktop)> input(
        OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS), &CloseDesktop);
    auto active = input ? desktop_name(input.get()) : std::wstring{};
    if (active.empty()) {
        active = environment_value(L"EASYMARKDOWN_TEST_INPUT_DESKTOP");
    }
    require(!active.empty() && !same_desktop(active, current), "The UI Automation check cannot use the input desktop.");
    return current;
}

class Fixture {
public:
    Fixture() {
        GUID guid{};
        wchar_t token[39]{};
        require(CoCreateGuid(&guid), "Could not create a fixture identifier.");
        require(StringFromGUID2(guid, token, static_cast<int>(std::size(token))) > 0, "Could not format the identifier.");
        path = fs::temp_directory_path() / (std::wstring{L"EasyMarkdown-uia-"} + token + L".md");
        plain_path = path;
        plain_path.replace_extension(L".txt");
        std::ofstream document(path, std::ios::binary);
        document << "# Accessible reading\r\n\r\nRead **bold text** and 中文 😀.\r\n\r\n";
        for (int i = 0; i < 130; ++i) {
            document << "A plain paragraph at line " << i << ".\r\n\r\n";
        }
        document << "## Later\r\n\r\nA distant paragraph for the accessibility test.\r\n\r\n"
            "<details><summary>Extra information</summary><p>Folded content marker</p></details>\r\n\r\n"
            "```text\r\nstart " << std::string(3000, 'x') << " code-right-edge\r\nsecond line\r\n```\r\n\r\n";
        for (int column = 0; column < 13; ++column) document << "| Header " << column << ' ';
        document << "| Tail header |\r\n";
        for (int column = 0; column < 14; ++column) document << "| --- ";
        document << "|\r\n";
        for (int column = 0; column < 13; ++column) document << "| Entry " << column << ' ';
        document << "| Tail data |\r\n";
        document << "\r\n[Reveal linked cell](#inner-answer)\r\n\r\n"
            "> - <table><tr><td>Before fold<details><summary>Table fold</summary>\r\n>\r\n"
            ">   <table><tr><td id='inner-answer'>Nested answer</td><td>Two</td><td>Three</td><td>Four</td><td>Five</td>"
            "<td>Nested neighbour</td></tr></table>"
            "</details>After fold</td><td>Side cell</td></tr></table>\r\n";
        document.close();
        require(document.good(), "Could not create the temporary Markdown document.");
        std::ofstream plain(plain_path, std::ios::binary);
        plain << "\xef\xbb\xbfOriginal\r\n";
        plain.close();
        require(plain.good(), "Could not create the temporary source document.");
    }

    ~Fixture() {
        std::error_code ignored;
        fs::remove(path, ignored);
        fs::remove(plain_path, ignored);
    }

    fs::path path;
    fs::path plain_path;
};

class Application {
public:
    Application(const fs::path& executable, const fs::path& path, std::wstring desktop) {
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        startup.lpDesktop = desktop.data();
        auto arguments = L"\"" + executable.native() + L"\" \"" + path.native() + L"\"";
        require(CreateProcessW(executable.c_str(), arguments.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr,
            &startup, &process_) != FALSE, "Could not start the native application.");
        CloseHandle(process_.hThread);
    }

    ~Application() {
        if (WaitForSingleObject(process_.hProcess, 0) == WAIT_TIMEOUT) {
            if (parent_) {
                PostMessageW(parent_, WM_CLOSE, 0, 0);
            }
            if (WaitForSingleObject(process_.hProcess, 1500) == WAIT_TIMEOUT) {
                TerminateProcess(process_.hProcess, 1);
                WaitForSingleObject(process_.hProcess, 1500);
            }
        }
        CloseHandle(process_.hProcess);
    }

    HWND wait_for_pane(int id) {
        for (int attempt = 0; attempt < 120; ++attempt) {
            EnumWindows(&find_parent, reinterpret_cast<LPARAM>(this));
            if (const HWND pane = GetDlgItem(parent_, id); IsWindowVisible(pane)) {
                return pane;
            }
            if (WaitForSingleObject(process_.hProcess, 50) != WAIT_TIMEOUT) {
                break;
            }
        }
        throw std::runtime_error("The document did not open in the expected native pane.");
    }

    [[nodiscard]] HWND parent() const noexcept { return parent_; }

    [[nodiscard]] HWND edit_prompt() const noexcept {
        HWND next{};
        const std::pair<HWND, HWND*> search{parent_, &next};
        EnumWindows(&find_prompt, reinterpret_cast<LPARAM>(&search));
        return next;
    }

    [[nodiscard]] HWND wait_for_edit_prompt() const {
        for (int attempt = 0; attempt < 80; ++attempt) {
            if (const HWND dialog = edit_prompt()) {
                return dialog;
            }
            if (WaitForSingleObject(process_.hProcess, 25) != WAIT_TIMEOUT) {
                break;
            }
        }
        throw std::runtime_error("A read-only IME start did not display the edit confirmation.");
    }

    void close() const {
        require(PostMessageW(parent_, WM_CLOSE, 0, 0) != FALSE, "Could not close the test window.");
        require(WaitForSingleObject(process_.hProcess, 5000) == WAIT_OBJECT_0, "The test window did not close.");
    }

private:
    static BOOL CALLBACK find_parent(HWND window, LPARAM context) noexcept {
        auto& app = *reinterpret_cast<Application*>(context);
        DWORD process{};
        GetWindowThreadProcessId(window, &process);
        wchar_t name[64]{};
        if (process == app.process_.dwProcessId && GetClassNameW(window, name, 64) &&
            std::wstring_view{name} == L"EasyMarkdown.Native") {
            app.parent_ = window;
            return FALSE;
        }
        return TRUE;
    }

    static BOOL CALLBACK find_prompt(HWND window, LPARAM context) noexcept {
        const auto& [parent, found] = *reinterpret_cast<const std::pair<HWND, HWND*>*>(context);
        if (IsWindowVisible(window) && GetWindow(window, GW_OWNER) == parent) {
            wchar_t title[64]{};
            GetWindowTextW(window, title, static_cast<int>(std::size(title)));
            if (std::wstring_view(title) == edit_prompt_title) {
                *found = window;
                return FALSE;
            }
        }
        return TRUE;
    }

    PROCESS_INFORMATION process_{};
    HWND parent_{};
};

class ScopedString {
public:
    explicit ScopedString(std::wstring_view value)
        : value_(SysAllocStringLen(value.data(), static_cast<UINT>(value.size()))) {
        require(value_ != nullptr, "Could not allocate a UI Automation search string.");
    }
    ~ScopedString() { SysFreeString(value_); }
    ScopedString(const ScopedString&) = delete;
    ScopedString& operator=(const ScopedString&) = delete;
    [[nodiscard]] BSTR get() const noexcept { return value_; }

private:
    BSTR value_;
};

std::wstring contents(IUIAutomationTextRange& range, int max_units = -1) {
    BSTR text{};
    require(range.GetText(max_units, &text), "Could not read the provider text range.");
    const std::wstring value(text ? text : L"", SysStringLen(text));
    SysFreeString(text);
    return value;
}

LRESULT window_message(HWND window, UINT message, WPARAM key = 0, LPARAM value = 0) {
    DWORD_PTR result{};
    require(SendMessageTimeoutW(window, message, key, value, SMTO_ABORTIFHUNG | SMTO_ERRORONEXIT, 2000,
        &result) != 0, "The isolated window did not respond to the test message.");
    return static_cast<LRESULT>(result);
}

void focus_readonly_pane(HWND pane) {
    // Target this control's input queue on the inactive test desktop.
    const LPARAM inside = MAKELPARAM(90, 85);
    static_cast<void>(window_message(pane, WM_LBUTTONDOWN, MK_LBUTTON, inside));
    static_cast<void>(window_message(pane, WM_LBUTTONUP, 0, inside));
    GUITHREADINFO state{};
    state.cbSize = sizeof(state);
    const auto thread = GetWindowThreadProcessId(pane, nullptr);
    require(thread && GetGUIThreadInfo(thread, &state) && state.hwndFocus == pane, "The isolated document pane did not get local focus.");
}

void close_edit_prompt(HWND dialog, int button) {
    const HWND control = GetDlgItem(dialog, button);
    require(control && PostMessageW(control, BM_CLICK, 0, 0), "Could not respond to the isolated edit confirmation.");
    for (int attempt = 0; IsWindow(dialog) && attempt < 80; ++attempt) {
        Sleep(25);
    }
    require(!IsWindow(dialog), "The edit confirmation did not close.");
}

template <typename AfterClose>
void try_readonly_composition(Application& app, HWND pane, bool allow_edit, const AfterClose& after_close) {
    static_cast<void>(window_message(pane, WM_IME_STARTCOMPOSITION));
    const HWND dialog = app.wait_for_edit_prompt();
    static_cast<void>(window_message(pane, WM_IME_STARTCOMPOSITION));
    static_cast<void>(window_message(pane, WM_IME_COMPOSITION));
    static_cast<void>(window_message(pane, WM_IME_CHAR, L'中'));
    close_edit_prompt(dialog, allow_edit ? IDOK : IDCANCEL);
    after_close();
    if (IsWindow(pane)) {
        static_cast<void>(window_message(pane, WM_IME_CHAR, L'文'));
        static_cast<void>(window_message(pane, WM_IME_ENDCOMPOSITION));
    }
    for (int check = 0; check < 8; ++check) {
        require(!app.edit_prompt(), "One composition repeated the edit confirmation.");
        Sleep(25);
    }
}

ComPtr<IUIAutomationTextRange> first_range(IUIAutomationTextRangeArray& ranges) {
    int count{};
    require(ranges.get_Length(&count), "Could not count the text ranges.");
    require(count == 1, "The provider did not return a single ordered text range.");
    ComPtr<IUIAutomationTextRange> result;
    require(ranges.GetElement(0, &result), "Could not obtain the text range.");
    require(static_cast<bool>(result), "The provider returned an empty text range pointer.");
    return result;
}

ComPtr<IUIAutomationTextRange> selected_range(IUIAutomationTextPattern& pattern) {
    ComPtr<IUIAutomationTextRangeArray> selection;
    require(pattern.GetSelection(&selection), "Could not obtain the selection.");
    require(static_cast<bool>(selection), "The provider returned no selection array.");
    return first_range(*selection.Get());
}

std::wstring visible_text(IUIAutomationTextPattern& pattern) {
    ComPtr<IUIAutomationTextRangeArray> visible;
    require(pattern.GetVisibleRanges(&visible), "Could not obtain the visible ranges.");
    require(static_cast<bool>(visible), "The provider returned no visible range array.");
    int count{};
    require(visible->get_Length(&count), "Could not count the visible ranges.");
    std::wstring text;
    for (int index = 0; index < count; ++index) {
        ComPtr<IUIAutomationTextRange> range;
        require(visible->GetElement(index, &range), "Could not read a visible range.");
        text += contents(*range.Get());
        text.push_back(L'\n');
    }
    return text;
}

void check_selection(IUIAutomationTextPattern& pattern, IUIAutomationTextRange& sentence, HWND reader) {
    require(sentence.Select(), "Could not set the native selection through UI Automation.");
    require(contents(*selected_range(pattern).Get()) == final_sentence, "The selected text differs from the range.");
    const auto status = GetDlgItem(GetParent(reader), 215);
    const auto selection = GetDlgItem(status, 217);
    require(selection != nullptr, "The document did not create a selection status control.");
    const auto count = final_sentence.size() - static_cast<std::size_t>(std::ranges::count(final_sentence, L' '));
    const auto expected = L"已选 1 行 · " + std::to_wstring(count) + L" 字符";
    const auto reports_selection = [&] {
        wchar_t value[96]{};
        const auto length = window_message(selection, WM_GETTEXT, std::size(value), reinterpret_cast<LPARAM>(value));
        return IsWindowVisible(selection) && length > 0 && std::wstring_view(value) == expected;
    };
    for (int attempt = 0; attempt < 40 && !reports_selection(); ++attempt) Sleep(25);
    require(reports_selection(), "The visible status bar did not report the rendered text selection.");

    static_cast<void>(window_message(reader, WM_KEYDOWN, VK_LEFT, 1));
    require(contents(*selected_range(pattern).Get()) != final_sentence, "Keyboard navigation did not move the active range.");
    // Clear through the text provider so the status assertion is independent of live modifier keys.
    ComPtr<IUIAutomationTextRange> collapsed;
    require(sentence.Clone(&collapsed), "Could not clone a text range for clearing the selection.");
    require(collapsed->MoveEndpointByRange(TextPatternRangeEndpoint_End, &sentence, TextPatternRangeEndpoint_Start),
        "Could not collapse the text range.");
    require(collapsed->Select(), "Could not clear the selection through UI Automation.");
    for (int attempt = 0; attempt < 40 && IsWindowVisible(selection); ++attempt) Sleep(25);
    require(!IsWindowVisible(selection), "The status bar retained the cleared selection.");
}

void check_scroll(IUIAutomationTextPattern& pattern, IUIAutomationTextRange& sentence) {
    const auto text = visible_text(pattern);
    require(text.contains(L"Accessible reading"), "The visible range omitted the heading.");
    require(!text.contains(final_sentence), "The visible range included offscreen text.");
    require(sentence.ScrollIntoView(FALSE), "Could not scroll to the offscreen range.");
    require(visible_text(pattern).contains(final_sentence), "Scrolling did not reveal the target text.");
}

ComPtr<IUIAutomationTextRange> find(IUIAutomationTextRange& source, std::wstring_view text) {
    const ScopedString query(text);
    ComPtr<IUIAutomationTextRange> result;
    require(source.FindText(query.get(), FALSE, TRUE, &result), "The TextPattern search failed.");
    require(static_cast<bool>(result), "The TextPattern search omitted a match.");
    return result;
}

void check_heading_navigation(IUIAutomationTextRange& document) {
    VARIANT heading_two{};
    heading_two.vt = VT_I4;
    heading_two.lVal = StyleId_Heading2;
    ComPtr<IUIAutomationTextRange> heading;
    require(document.FindAttribute(UIA_StyleIdAttributeId, heading_two, FALSE, &heading),
        "Could not search for a heading style.");
    require(static_cast<bool>(heading), "A rendered level-two heading was omitted from the accessible structure.");
    require(contents(*heading.Get()) == L"Later\r\n", "The level-two style selected the wrong heading.");
    VARIANT style{};
    require(heading->GetAttributeValue(UIA_StyleIdAttributeId, &style), "Could not read the heading style value.");
    const bool correct = style.vt == VT_I4 && style.lVal == StyleId_Heading2;
    VariantClear(&style);
    require(correct, "The heading reported the wrong style value.");
}

void check_range_navigation(IUIAutomationTextRange& document) {
    auto emoji = find(document, L"😀");
    auto cross_block = find(document, L"Accessible reading\r\nRead bold text");
    require(contents(*cross_block.Get()) == L"Accessible reading\r\nRead bold text", "Range search changed a paragraph break.");
    require(contents(*emoji.Get(), 1).empty(), "GetText split a surrogate pair.");
    int direction{};
    require(emoji->CompareEndpoints(TextPatternRangeEndpoint_End, cross_block.Get(), TextPatternRangeEndpoint_End,
        &direction), "Could not compare range endpoints.");
    require(direction > 0, "The later TextRange endpoint was not ordered after the first paragraph.");
    ComPtr<IUIAutomationTextRange> clone;
    require(emoji->Clone(&clone), "Could not clone an emoji range.");
    require(static_cast<bool>(clone), "The provider returned no cloned emoji range.");
    BOOL same{};
    require(emoji->Compare(clone.Get(), &same), "Could not compare a clone.");
    require(same != FALSE, "Cloning changed the range.");
    require(clone->MoveEndpointByRange(TextPatternRangeEndpoint_End, emoji.Get(), TextPatternRangeEndpoint_Start),
        "Could not collapse a range to the emoji boundary.");
    int moved{};
    require(clone->MoveEndpointByUnit(TextPatternRangeEndpoint_End, TextUnit_Character, 1, &moved),
        "Could not advance a single text character.");
    require(moved == 1 && contents(*clone.Get()) == L"😀", "Character movement did not treat an emoji as one unit.");
}

void check_screen_geometry(IUIAutomationTextPattern& pattern, IUIAutomationTextRange& range, std::wstring_view first_character) {
    SAFEARRAY* bounds{};
    require(range.GetBoundingRectangles(&bounds), "Could not get visible physical rectangles.");
    const std::unique_ptr<SAFEARRAY, decltype(&SafeArrayDestroy)> handle(bounds, &SafeArrayDestroy);
    require(bounds != nullptr && SafeArrayGetDim(bounds) == 1, "The rectangle array has an invalid dimension.");
    LONG first{}, last{};
    require(SafeArrayGetLBound(bounds, 1, &first), "Could not read rectangle array bounds.");
    require(SafeArrayGetUBound(bounds, 1, &last), "Could not read rectangle array bounds.");
    require(last - first + 1 >= 4 && (last - first + 1) % 4 == 0, "A visible range omitted its rectangle.");
    double rectangle[4]{};
    for (LONG index = 0; index < 4; ++index) {
        LONG element = first + index;
        require(SafeArrayGetElement(bounds, &element, &rectangle[index]), "Could not read a rectangle value.");
    }
    require(rectangle[2] > 0 && rectangle[3] > 0, "Text geometry returned an empty rectangle.");
    const POINT inside{static_cast<LONG>(rectangle[0] + 1), static_cast<LONG>(rectangle[1] + rectangle[3] / 2)};
    ComPtr<IUIAutomationTextRange> hit;
    require(pattern.RangeFromPoint(inside, &hit), "Could not map a screen point into a text range.");
    require(static_cast<bool>(hit), "The provider returned no range for the visible point.");
    int ordering{};
    require(hit->CompareEndpoints(TextPatternRangeEndpoint_Start, &range, TextPatternRangeEndpoint_Start, &ordering),
        "Could not compare the point to the visible text.");
    require(ordering == 0, "The first visible glyph did not map to the start of its sentence.");
    int moved{};
    require(hit->MoveEndpointByUnit(TextPatternRangeEndpoint_End, TextUnit_Character, 1, &moved),
        "Could not obtain the character under the screen point.");
    require(moved == 1 && contents(*hit.Get()) == first_character, "The screen point mapped to the wrong character.");
}

void check_horizontal_scroll(HWND reader, IUIAutomationTextPattern& pattern, IUIAutomationTextRange& document) {
    const auto scroll_position = [&] {
        SCROLLINFO info{sizeof(SCROLLINFO), SIF_POS};
        require(GetScrollInfo(reader, SB_HORZ, &info) != FALSE, "The reader did not provide a horizontal scrollbar.");
        return info.nPos;
    };
    const auto code = find(document, L"code-right-edge");
    require(code->ScrollIntoView(TRUE), "Could not reveal the end of an unwrapped code line.");
    require(scroll_position() > 1000, "Revealing long code did not scroll horizontally.");
    check_screen_geometry(pattern, *code.Get(), L"c");
    require(code->Select(), "Could not select the first logical line's last code token.");
    static_cast<void>(window_message(reader, WM_KEYDOWN, VK_HOME, 1));
    require(scroll_position() == 0, "Home did not reveal the beginning of the long code line.");
    static_cast<void>(window_message(reader, WM_KEYDOWN, VK_END, 1));
    require(scroll_position() > 1000, "End did not reveal the end of the same logical code line.");
    check_screen_geometry(pattern, *code.Get(), L"c");
    static_cast<void>(window_message(reader, WM_HSCROLL, SB_LEFT));
    require(scroll_position() == 0, "The horizontal scrollbar did not return to the start of the code.");
    static_cast<void>(window_message(reader, WM_HSCROLL, SB_RIGHT));
    check_screen_geometry(pattern, *code.Get(), L"c");

    const auto table = find(document, L"Tail header");
    const auto cell = find(document, L"Tail data");
    require(table->ScrollIntoView(TRUE), "Could not reveal the last column of the wide table.");
    require(scroll_position() > 0, "Revealing the table cell did not scroll horizontally.");
    check_screen_geometry(pattern, *table.Get(), L"T");
    check_screen_geometry(pattern, *cell.Get(), L"T");
    static_cast<void>(window_message(reader, WM_HSCROLL, SB_LEFT));
    require(scroll_position() == 0, "The table scrollbar did not return to the first column.");
    require(code->ScrollIntoView(TRUE), "Could not return to the long code block.");
    require(scroll_position() > 1000, "Independent horizontal positions were not restored.");
    std::cout << "Horizontal scroll, separate code/table offsets and UI Automation hit testing passed.\n";
}

struct MonitorList {
    std::vector<HMONITOR> handles;

    static BOOL CALLBACK collect(HMONITOR monitor, HDC, LPRECT, LPARAM context) noexcept {
        auto& list = *reinterpret_cast<MonitorList*>(context);
        try {
            list.handles.push_back(monitor);
            return TRUE;
        } catch (...) {
            return FALSE;
        }
    }
};

void move_to_monitor(HWND window, HMONITOR monitor) {
    MONITORINFO display{};
    display.cbSize = sizeof(display);
    require(GetMonitorInfoW(monitor, &display) != FALSE, "Could not query the destination monitor.");
    require(SetWindowPos(window, nullptr, display.rcWork.left + 12, display.rcWork.top + 12, 0, 0,
        SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_ASYNCWINDOWPOS) != FALSE,
        "Could not move the isolated test window to the destination monitor.");
    for (int attempt = 0; attempt < 80; ++attempt) {
        if (MonitorFromWindow(window, MONITOR_DEFAULTTONULL) == monitor) {
            static_cast<void>(window_message(window, WM_NULL));
            return;
        }
        Sleep(25);
    }
    throw std::runtime_error("The isolated test window did not reach the destination monitor.");
}

void verify_monitor_position(HWND window, IUIAutomationTextPattern& pattern, IUIAutomationTextRange& marker) {
    static_cast<void>(isolated_desktop());
    require(GetForegroundWindow() != window, "The isolated test window reached the input foreground.");
    require(visible_text(pattern).contains(final_sentence), "The monitor move lost the reading position.");
    require(contents(*selected_range(pattern).Get()) == L"distant", "The monitor move changed the selected source text.");
    check_screen_geometry(pattern, marker, L"d");
}

void check_per_monitor_dpi(HWND reader, IUIAutomationTextPattern& pattern, IUIAutomationTextRange& sentence) {
    const HWND window = GetAncestor(reader, GA_ROOT);
    require(window && AreDpiAwarenessContextsEqual(GetWindowDpiAwarenessContext(window),
        DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2), "The application window is not per-monitor DPI aware.");
    const HMONITOR original = MonitorFromWindow(window, MONITOR_DEFAULTTONULL);
    const auto original_dpi = GetDpiForWindow(reader);
    require(original && original_dpi && original_dpi == GetDpiForWindow(window), "The reader has an invalid initial display DPI.");
    MonitorList monitors;
    require(EnumDisplayMonitors(nullptr, nullptr, &MonitorList::collect, reinterpret_cast<LPARAM>(&monitors)) != FALSE,
        "Could not enumerate monitors for the isolated DPI check.");
    if (monitors.handles.size() < 2) {
        std::cout << "Cross-monitor DPI check unavailable on this single-display session.\n";
        return;
    }
    const auto marker = find(sentence, L"distant");
    require(marker->Select(), "Could not select the retained text before changing monitors.");
    for (const HMONITOR destination : monitors.handles) {
        if (destination == original) {
            continue;
        }
        move_to_monitor(window, destination);
        const auto destination_dpi = GetDpiForWindow(reader);
        require(destination_dpi && destination_dpi == GetDpiForWindow(window), "The reader did not inherit the destination DPI.");
        verify_monitor_position(window, pattern, *marker.Get());
        move_to_monitor(window, original);
        require(GetDpiForWindow(reader) == original_dpi, "The reader did not restore its original display DPI.");
        verify_monitor_position(window, pattern, *marker.Get());
        if (destination_dpi != original_dpi) {
            std::cout << "Retained reading position, selection and screen hit across DPI " << original_dpi << " -> "
                << destination_dpi << " -> " << original_dpi << ".\n";
            return;
        }
    }
    std::cout << "Monitors use the same DPI. Cross-monitor location and selection passed.\n";
}

ComPtr<IUIAutomationTextRange> check_document(IUIAutomationTextPattern& pattern) {
    ComPtr<IUIAutomationTextRange> document;
    require(pattern.get_DocumentRange(&document), "Could not obtain the document range.");
    require(static_cast<bool>(document), "The provider returned no document range.");
    const auto text = contents(*document.Get());
    require(text.contains(L"Accessible reading") && text.contains(L"Read bold text and 中文 😀."),
        "The UI Automation text does not match the rendered Markdown.");
    require(text.contains(final_sentence), "The document range omitted offscreen text.");
    require(contents(*document.Get(), 10) == L"Accessible", "GetText did not honor the character limit.");

    VARIANT value{};
    require(document->GetAttributeValue(UIA_IsReadOnlyAttributeId, &value), "Could not read the IsReadOnly attribute.");
    const bool read_only = value.vt == VT_BOOL && value.boolVal == VARIANT_TRUE;
    VariantClear(&value);
    require(read_only, "The document is not exposed as read-only.");
    return document;
}

void check_discovery(IUIAutomation& automation, HWND reader, IUIAutomationElement& element) {
    ComPtr<IUIAutomationElement> root;
    require(automation.ElementFromHandle(GetParent(reader), &root), "Could not obtain the parent UI Automation element.");
    require(static_cast<bool>(root), "Windows returned no parent UI Automation element.");
    const ScopedString id(L"MarkdownReader");
    VARIANT expected{};
    expected.vt = VT_BSTR;
    expected.bstrVal = id.get();
    ComPtr<IUIAutomationCondition> condition;
    require(automation.CreatePropertyCondition(UIA_AutomationIdPropertyId, expected, &condition),
        "Could not create a reader discovery condition.");
    ComPtr<IUIAutomationElement> found;
    require(root->FindFirst(TreeScope_Descendants, condition.Get(), &found), "Could not traverse the host accessibility tree.");
    require(static_cast<bool>(found), "The read-only document is absent from its host accessibility tree.");
    BOOL matches{};
    require(automation.CompareElements(found.Get(), &element, &matches), "Could not compare discovered reader elements.");
    require(matches != FALSE, "The accessibility tree exposed a different reader element.");
}

void click_summary(IUIAutomationTextRange& summary, HWND reader) {
    require(summary.ScrollIntoView(FALSE), "Could not reveal the disclosure summary for mouse interaction.");
    SAFEARRAY* raw{};
    require(summary.GetBoundingRectangles(&raw), "Could not get the disclosure hit bounds.");
    const std::unique_ptr<SAFEARRAY, decltype(&SafeArrayDestroy)> bounds(raw, &SafeArrayDestroy);
    double rectangle[4]{};
    require(raw != nullptr, "The summary did not expose visible bounds.");
    for (LONG part = 0; part < 4; ++part) {
        require(SafeArrayGetElement(raw, &part, &rectangle[part]), "Could not read the summary bounds.");
    }
    POINT point{static_cast<LONG>(rectangle[0] + rectangle[2] / 2), static_cast<LONG>(rectangle[1] + rectangle[3] / 2)};
    require(ScreenToClient(reader, &point) != FALSE, "Could not convert the summary click to client coordinates.");
    const auto click = MAKELPARAM(point.x, point.y);
    static_cast<void>(window_message(reader, WM_LBUTTONDOWN, MK_LBUTTON, click));
    static_cast<void>(window_message(reader, WM_LBUTTONUP, 0, click));
}

void check_disclosure(IUIAutomationTextPattern& pattern, HWND reader) {
    const auto current_document = [&] {
        ComPtr<IUIAutomationTextRange> range;
        require(pattern.get_DocumentRange(&range), "Could not get the current disclosure document range.");
        return range;
    };
    const auto before = current_document();
    require(!contents(*before.Get()).contains(L"Folded content marker"), "A closed disclosure exposes its body.");
    const auto summary = find(*before.Get(), L"Extra information");
    require(summary->Select(), "Could not select the disclosure summary.");
    static_cast<void>(window_message(reader, WM_KEYDOWN, VK_RETURN, 1));
    const auto opened = current_document();
    require(contents(*opened.Get()).contains(L"Folded content marker"), "Enter did not expand and expose the disclosure.");
    BSTR stale{};
    const auto previous = before->GetText(-1, &stale);
    SysFreeString(stale);
    require(FAILED(previous), "An accessibility range survived a document structure change.");
    static_cast<void>(window_message(reader, WM_KEYDOWN, VK_SPACE, 1));
    const auto closed = current_document();
    require(!contents(*closed.Get()).contains(L"Folded content marker"), "Space did not collapse the focused disclosure.");

    click_summary(*find(*closed.Get(), L"Extra information").Get(), reader);
    const auto clicked = current_document();
    require(contents(*clicked.Get()).contains(L"Folded content marker"), "A summary click did not expand its body.");
    static_cast<void>(window_message(reader, WM_KEYDOWN, VK_SPACE, 1));
    const auto restored = current_document();
    require(!contents(*restored.Get()).contains(L"Folded content marker"), "The reader did not close the disclosure after clicking it.");
    static_cast<void>(window_message(reader, WM_VSCROLL, SB_TOP));
}

void check_table_disclosure(IUIAutomation& automation, IUIAutomationElement& reader_element, IUIAutomationTextPattern& pattern, HWND reader) {
    const auto current_document = [&] {
        ComPtr<IUIAutomationTextRange> range;
        require(pattern.get_DocumentRange(&range), "Could not get the rendered table text.");
        return range;
    };
    auto text = current_document();
    require(!contents(*text.Get()).contains(L"Nested answer"), "A closed table disclosure exposed its body.");
    auto summary = find(*text.Get(), L"Table fold");
    require(summary->ScrollIntoView(TRUE), "Could not reach the table disclosure summary.");
    check_screen_geometry(pattern, *summary.Get(), L"T");

    const ScopedString name(L"Table fold");
    VARIANT wanted{};
    wanted.vt = VT_BSTR;
    wanted.bstrVal = name.get();
    ComPtr<IUIAutomationCondition> condition;
    require(automation.CreatePropertyCondition(UIA_NamePropertyId, wanted, &condition), "Could not build a disclosure lookup.");
    ComPtr<IUIAutomationElement> child;
    require(reader_element.FindFirst(TreeScope_Children, condition.Get(), &child), "Could not find the disclosure in the reader's accessibility tree.");
    require(static_cast<bool>(child), "The folded table summary did not expose an accessibility control.");
    ComPtr<IUIAutomationTextRange> child_text;
    require(pattern.RangeFromChild(child.Get(), &child_text), "Could not resolve the summary control to its text range.");
    require(child_text && contents(*child_text.Get()) == L"Table fold", "The disclosure returned a different text range.");
    ComPtr<IUIAutomationExpandCollapsePattern> control;
    require(child->GetCurrentPatternAs(UIA_ExpandCollapsePatternId, IID_PPV_ARGS(&control)), "The summary lacked its expand and collapse pattern.");
    ExpandCollapseState state{};
    require(control->get_CurrentExpandCollapseState(&state), "Could not get the initial collapsed state.");
    require(state == ExpandCollapseState_Collapsed, "The disclosure reported the wrong state.");
    require(control->Expand(), "Could not expand the table cell through accessibility.");
    require(control->get_CurrentExpandCollapseState(&state), "Could not get the expanded state.");
    require(state == ExpandCollapseState_Expanded, "The same control did not report its updated state.");
    text = current_document();
    auto answer = find(*text.Get(), L"Nested answer");
    auto neighbour = find(*text.Get(), L"Nested neighbour");
    require(answer->ScrollIntoView(TRUE), "Could not navigate to the nested table.");
    check_screen_geometry(pattern, *answer.Get(), L"N");
    require(neighbour->ScrollIntoView(TRUE), "Could not reveal the wide nested table's last cell.");
    require(GetScrollPos(reader, SB_HORZ) > 0, "The nested grid did not scroll independently.");
    check_screen_geometry(pattern, *neighbour.Get(), L"N");
    const auto visible = visible_text(pattern);
    require(visible.contains(L"neighbour"), "The visible ranges omitted the revealed column of the nested table.");
    require(!visible.contains(L"answer"), "The visible ranges included text clipped by the nested table.");
    static_cast<void>(window_message(reader, WM_HSCROLL, SB_LEFT));
    check_screen_geometry(pattern, *answer.Get(), L"N");
    require(control->Collapse(), "Could not collapse the table cell through accessibility.");
    text = current_document();
    require(!contents(*text.Get()).contains(L"Nested answer"), "Collapsing the table cell left its body accessible.");

    auto link = find(*text.Get(), L"Reveal linked cell");
    require(link->MoveEndpointByRange(TextPatternRangeEndpoint_End, link.Get(), TextPatternRangeEndpoint_Start),
        "Could not put the caret at the start of the anchor link.");
    require(link->Select(), "Could not select the link to the hidden nested cell.");
    static_cast<void>(window_message(reader, WM_KEYDOWN, VK_RETURN, 1));
    text = current_document();
    require(contents(*text.Get()).contains(L"Nested answer"), "The anchor failed to reveal the hidden nested cell.");
    summary = find(*text.Get(), L"Table fold");
    require(summary->Select(), "Could not move the cursor to the expanded summary.");
    static_cast<void>(window_message(reader, WM_KEYDOWN, VK_RETURN, 1));
    require(!contents(*current_document().Get()).contains(L"Nested answer"), "Enter did not collapse the table summary.");
    click_summary(*find(*current_document().Get(), L"Table fold").Get(), reader);
    require(contents(*current_document().Get()).contains(L"Nested answer"), "A mouse click did not open the table disclosure.");
    click_summary(*find(*current_document().Get(), L"Table fold").Get(), reader);
    require(!contents(*current_document().Get()).contains(L"Nested answer"), "A second mouse click did not close the table disclosure.");
    static_cast<void>(window_message(reader, WM_VSCROLL, SB_TOP));
}

void check_reader(const fs::path& executable, const fs::path& path, const std::wstring& desktop) {
    Application app(executable, path, desktop);
    const HWND reader = app.wait_for_pane(reader_id);
    ComPtr<IUIAutomation> automation;
    require(CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&automation)),
        "Could not create a UI Automation client.");
    require(static_cast<bool>(automation), "Windows returned no UI Automation client.");
    ComPtr<IUIAutomationElement> element;
    require(automation->ElementFromHandle(reader, &element), "The reader HWND has no UI Automation element.");
    require(static_cast<bool>(element), "Windows returned no reader element.");
    check_discovery(*automation.Get(), reader, *element.Get());
    CONTROLTYPEID type{};
    require(element->get_CurrentControlType(&type), "Could not read the reader control type.");
    require(type == UIA_DocumentControlTypeId, "The reader accessibility control type is not Document.");
    BSTR name{};
    require(element->get_CurrentName(&name), "Could not read the accessible name.");
    const auto name_length = SysStringLen(name);
    SysFreeString(name);
    require(name_length > 0, "The read-only document is missing an accessible name.");

    ComPtr<IUIAutomationTextPattern> pattern;
    require(element->GetCurrentPatternAs(UIA_TextPatternId, IID_PPV_ARGS(&pattern)), "The reader has no TextPattern.");
    require(static_cast<bool>(pattern), "The reader returned no TextPattern provider.");
    SupportedTextSelection selection_mode{};
    require(pattern->get_SupportedTextSelection(&selection_mode), "Could not query selection support.");
    require(selection_mode == SupportedTextSelection_Single, "The reader did not expose a single selection.");
    check_disclosure(*pattern.Get(), reader);
    check_table_disclosure(*automation.Get(), *element.Get(), *pattern.Get(), reader);
    const auto document = check_document(*pattern.Get());
    check_range_navigation(*document.Get());
    check_heading_navigation(*document.Get());
    check_horizontal_scroll(reader, *pattern.Get(), *document.Get());
    static_cast<void>(window_message(reader, WM_VSCROLL, SB_TOP));
    const auto sentence = find(*document.Get(), final_sentence);
    check_scroll(*pattern.Get(), *sentence.Get());
    check_screen_geometry(*pattern.Get(), *sentence.Get(), final_sentence.substr(0, 1));
    check_per_monitor_dpi(reader, *pattern.Get(), *sentence.Get());
    check_selection(*pattern.Get(), *sentence.Get(), reader);
    focus_readonly_pane(reader);
    try_readonly_composition(app, reader, false, [] {});
    require(IsWindow(reader) && contents(*document.Get()).contains(L"Read bold text and 中文 😀."),
        "Declining IME input changed the read-only document.");
    std::cout << "Read-only Markdown composition confirmation preserved the original text.\n";
    try_readonly_composition(app, reader, true, [&] { static_cast<void>(app.wait_for_pane(editor_id)); });
    const HWND editor = app.wait_for_pane(editor_id);
    require(!IsWindow(reader) && window_message(editor, scintilla_read_only) == 0,
        "Accepting the IME confirmation failed to replace the reading pane with an editable source.");
    BSTR stale{};
    const auto closed_result = document->GetText(-1, &stale);
    SysFreeString(stale);
    require(FAILED(closed_result), "A closed reader still served a stale document range.");
    app.close();
}

std::string source_bytes(HWND editor) {
    const auto length = window_message(editor, scintilla_length);
    require(length >= 0 && length < 100, "The test source buffer has an unexpected size.");
    std::string value;
    value.reserve(static_cast<std::size_t>(length));
    for (LRESULT i = 0; i < length; ++i) {
        value.push_back(static_cast<char>(window_message(editor, scintilla_character, static_cast<WPARAM>(i))));
    }
    return value;
}

void check_source_character_input(const fs::path& executable, const fs::path& path, const std::wstring& desktop) {
    Application app(executable, path, desktop);
    const HWND editor = app.wait_for_pane(editor_id);
    require(window_message(editor, scintilla_read_only) != 0, "Source-only view did not open read-only.");
    constexpr std::string_view original = "Original\r\n";
    constexpr std::wstring_view characters = L"中文输入😀";
    constexpr std::string_view expected = "Original\r\n中文输入😀";
    focus_readonly_pane(editor);
    try_readonly_composition(app, editor, false, [] {});
    require(window_message(editor, scintilla_read_only) != 0 && source_bytes(editor) == original,
        "Declining the IME confirmation changed the source view or text.");
    focus_readonly_pane(editor);
    try_readonly_composition(app, editor, true, [&] {
        for (int check = 0; check < 80 && window_message(editor, scintilla_read_only) != 0; ++check) {
            Sleep(25);
        }
        require(window_message(editor, scintilla_read_only) == 0, "The editor did not complete the mode change.");
    });
    require(window_message(editor, scintilla_read_only) == 0 && source_bytes(editor) == original,
        "Accepting the IME confirmation did not enable editing while preserving the source.");
    static_cast<void>(window_message(editor, scintilla_go_to_position, original.size()));
    // Deliver UTF-16 character messages only. This exercises the post-IME text path without invoking an input method.
    for (const wchar_t unit : characters) {
        static_cast<void>(window_message(editor, WM_CHAR, unit, 1));
    }
    require(source_bytes(editor) == expected &&
        window_message(editor, scintilla_current_position) == static_cast<LRESULT>(expected.size()),
        "The editor did not insert complete UTF-8 Chinese and supplementary characters.");
    for (int undo = 0; source_bytes(editor) != original && undo < 8; ++undo) {
        static_cast<void>(window_message(editor, scintilla_undo));
    }
    require(source_bytes(editor) == original && window_message(editor, scintilla_selections) == 1,
        "Undo did not restore the source and its single caret.");
    static_cast<void>(window_message(editor, scintilla_go_to_position, original.size()));
    for (const wchar_t unit : characters) {
        static_cast<void>(window_message(editor, WM_CHAR, unit, 1));
    }
    static_cast<void>(window_message(app.parent(), WM_NULL));
    require(PostMessageW(app.parent(), WM_COMMAND, save_command, 0) != FALSE, "Could not schedule saving the test document.");
    for (int check = 0; check < 80 && window_message(editor, scintilla_modified) != 0; ++check) {
        Sleep(25);
    }
    require(window_message(editor, scintilla_modified) == 0, "Saving did not clear the document's modified state.");
    app.close();
    std::ifstream saved(path, std::ios::binary);
    const std::string bytes(std::istreambuf_iterator<char>{saved}, {});
    require(bytes == std::string("\xef\xbb\xbf") + std::string(expected), "Saving changed the UTF-8 BOM, CRLF or inserted text.");
    std::cout << "Read-only IME confirmation, Chinese and supplementary input, undo and disk bytes passed.\n";
}

void run(const fs::path& executable) {
    const auto desktop = isolated_desktop();
    const fs::path settings = fs::path(environment_value(L"EASYMARKDOWN_TEST_DATA")) / L"preferences.ini";
    std::ofstream preferences(settings, std::ios::binary);
    preferences << "version=1\nlanguage=zh-Hans\n";
    preferences.close();
    require(preferences.good(), "Could not set the language in the isolated test preferences.");
    const Fixture fixture;
    check_reader(executable, fixture.path, desktop);
    check_source_character_input(executable, fixture.plain_path, desktop);
}

} // namespace

int wmain(int count, wchar_t* arguments[]) {
    if (count != 2) {
        std::cerr << "Pass the EasyMarkdown executable path.\n";
        return 1;
    }
    // Initialize screen-coordinate handling before creating the UI Automation client.
    if (!SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) &&
        !AreDpiAwarenessContextsEqual(GetThreadDpiAwarenessContext(), DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) {
        std::cerr << "Could not select per-monitor DPI handling for UI Automation screen coordinates.\n";
        return 1;
    }
    const auto initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(initialized)) {
        return 1;
    }
    int status = 0;
    try {
        run(fs::absolute(arguments[1]));
        std::cout << "UI Automation document, scrolling, selection and disconnect passed.\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        status = 1;
    }
    CoUninitialize();
    return status;
}
