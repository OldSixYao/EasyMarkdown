#include "app/document_status.h"
#include "platform/window_theme.h"

#include <Scintilla.h>
#include <commctrl.h>
#include <initguid.h>
#include <oleacc.h>
#include <wrl/client.h>

#include <algorithm>
#include <initializer_list>
#include <limits>

namespace easymarkdown::app {
namespace {

using document::ByteRange;
using document::DocumentStatisticsIndex;
using document::StatisticsText;
using document::TextStatistics;
using platform::AppLanguage;

constexpr PCWSTR class_name = L"EasyMarkdown.DocumentStatus";
constexpr COLORREF dark_background = RGB(31, 35, 42);
constexpr COLORREF dark_foreground = RGB(224, 227, 232);
constexpr COLORREF dark_border = RGB(55, 59, 67);

int scale(int pixels, UINT dpi) noexcept {
    return MulDiv(pixels, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI);
}

LRESULT editor_message(HWND editor, UINT message, WPARAM first = 0, LPARAM second = 0) noexcept {
    return SendMessageW(editor, message, first, second);
}

std::size_t index_of(LRESULT position) noexcept {
    return static_cast<std::size_t>(std::max<LRESULT>(0, position));
}

std::string_view editor_piece(void* context, std::size_t start, std::size_t maximum) {
    const auto editor = static_cast<HWND>(context);
    const auto gap = index_of(editor_message(editor, SCI_GETGAPPOSITION));
    const auto length = start < gap ? std::min(maximum, gap - start) : maximum;
    // A range entirely on one side of the gap leaves Scintilla's edit buffer in place.
    const auto* text = reinterpret_cast<const char*>(editor_message(editor, SCI_GETRANGEPOINTER, start,
        static_cast<LPARAM>(length)));
    return text ? std::string_view(text, length) : std::string_view{};
}

StatisticsText editor_text(HWND editor) {
    return {index_of(editor_message(editor, SCI_GETLENGTH)), editor, &editor_piece};
}

std::vector<ByteRange> editor_selections(HWND editor) {
    if (editor_message(editor, SCI_GETSELECTIONEMPTY)) {
        return {};
    }
    const auto count = index_of(editor_message(editor, SCI_GETSELECTIONS));
    std::vector<ByteRange> result;
    result.reserve(count);
    for (std::size_t index = 0; index < count; ++index) {
        const auto start = index_of(editor_message(editor, SCI_GETSELECTIONNSTART, index));
        const auto end = index_of(editor_message(editor, SCI_GETSELECTIONNEND, index));
        if (end > start) {
            result.push_back({start, end - start});
        }
    }
    return result;
}

std::optional<std::string> utf8(std::wstring_view text) {
    if (text.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        return std::nullopt;
    }
    if (text.empty()) {
        return std::string{};
    }
    const auto size = static_cast<int>(text.size());
    const auto bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), size, nullptr, 0, nullptr, nullptr);
    if (bytes <= 0) {
        return std::nullopt;
    }
    std::string output(static_cast<std::size_t>(bytes), '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), size, output.data(), bytes,
            nullptr, nullptr) != bytes) {
        return std::nullopt;
    }
    return output;
}

PCWSTR count_help(AppLanguage language) noexcept {
    switch (language) {
    case AppLanguage::english: return L"Character counts exclude whitespace";
    case AppLanguage::traditional_chinese: return L"字元數不含空白字元";
    default: return L"字符数不含空白字符";
    }
}

void describe_controls(std::initializer_list<HWND> controls, PCWSTR description) noexcept {
    Microsoft::WRL::ComPtr<IAccPropServices> properties;
    if (FAILED(CoCreateInstance(CLSID_AccPropServices, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&properties)))) {
        return;
    }
    for (const HWND control : controls) {
        if (description) {
            properties->SetHwndPropStr(control, static_cast<DWORD>(OBJID_CLIENT), CHILDID_SELF,
                PROPID_ACC_DESCRIPTION, description);
        } else {
            properties->ClearHwndProps(control, static_cast<DWORD>(OBJID_CLIENT), CHILDID_SELF,
                &PROPID_ACC_DESCRIPTION, 1);
        }
    }
}

std::wstring status_text(TextStatistics statistics, bool selection, AppLanguage language) {
    const auto lines = std::to_wstring(statistics.line_count);
    const auto characters = std::to_wstring(statistics.character_count);
    switch (language) {
    case AppLanguage::english:
        return (selection ? L"Selected lines: " : L"Total lines: ") + lines + L" · Characters: " + characters;
    case AppLanguage::traditional_chinese:
        return (selection ? L"已選 " : L"共 ") + lines + L" 行 · " + characters + L" 字元";
    default:
        return (selection ? L"已选 " : L"共 ") + lines + L" 行 · " + characters + L" 字符";
    }
}

} // namespace

DocumentStatus::~DocumentStatus() {
    if (bar_) {
        DestroyWindow(bar_);
    }
    if (dark_background_) {
        DeleteObject(dark_background_);
    }
}

bool DocumentStatus::create(HWND parent, HINSTANCE instance) noexcept {
    WNDCLASSW type{};
    type.lpfnWndProc = &DocumentStatus::window_proc;
    type.hInstance = instance;
    type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    type.lpszClassName = class_name;
    if (!RegisterClassW(&type) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }
    parent_ = parent;
    bar_ = CreateWindowExW(0, class_name, L"", WS_CHILD | WS_CLIPCHILDREN, 0, 0, 0, 0, parent_,
        reinterpret_cast<HMENU>(static_cast<UINT_PTR>(document_status_id)), instance, this);
    if (!bar_) {
        return false;
    }
    const auto label = [&](UINT_PTR id, DWORD alignment) {
        return CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_CENTERIMAGE | SS_NOPREFIX |
            SS_ENDELLIPSIS | alignment, 0, 0, 0, 0, bar_, reinterpret_cast<HMENU>(id), instance, nullptr);
    };
    total_label_ = label(document_total_id, SS_LEFT);
    selection_label_ = label(document_selection_id, SS_RIGHT);
    if (!total_label_ || !selection_label_) {
        DestroyWindow(bar_);
        return false;
    }
    describe_controls({total_label_, selection_label_}, count_help(language_));

    tooltip_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr,
        WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, 0, 0, 0, 0, bar_, nullptr, instance, nullptr);
    if (tooltip_) {
        for (const HWND control : {bar_, total_label_, selection_label_}) {
            TOOLINFOW tool{};
            tool.cbSize = sizeof(tool);
            tool.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
            tool.hwnd = bar_;
            tool.uId = reinterpret_cast<UINT_PTR>(control);
            tool.lpszText = const_cast<PWSTR>(count_help(language_));
            SendMessageW(tooltip_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&tool));
        }
    }
    return true;
}

void DocumentStatus::clear() noexcept {
    editor_ = nullptr;
    index_.reset();
    pending_edit_.reset();
    reader_selection_.reset();
    rendered_.reset();
    editor_active_ = false;
    rebuild_needed_ = false;
    if (bar_) {
        ShowWindow(bar_, SW_HIDE);
    }
}

void DocumentStatus::bind_editor(HWND editor) noexcept {
    if (!editor || !bar_) {
        clear();
        return;
    }
    if (editor_ != editor) {
        editor_ = editor;
        pending_edit_.reset();
        rebuild_needed_ = true;
    }
    activate_editor();
    ShowWindow(bar_, SW_SHOWNA);
    refresh_editor();
}

void DocumentStatus::bind_snapshot(std::string_view text) noexcept {
    if (!bar_) {
        return;
    }
    editor_ = nullptr;
    editor_active_ = false;
    rebuild_needed_ = false;
    pending_edit_.reset();
    reader_selection_.reset();
    try {
        index_.emplace(text);
        render({index_->total(), std::nullopt});
        ShowWindow(bar_, SW_SHOWNA);
    } catch (...) {
        clear();
    }
}

void DocumentStatus::activate_editor() noexcept {
    editor_active_ = editor_ != nullptr;
    if (editor_active_) {
        queue_refresh();
    }
}

void DocumentStatus::queue_refresh() noexcept {
    if (!refresh_queued_ && bar_) {
        refresh_queued_ = PostMessageW(parent_, document_status_refresh, 0, 0) != FALSE;
    }
}

void DocumentStatus::record_edit(std::size_t start, std::size_t inserted, std::size_t removed) noexcept {
    if (!pending_edit_) {
        pending_edit_ = PendingEdit{start, start + removed, start + inserted};
        return;
    }
    const auto previous = *pending_edit_;
    const auto unchanged_after = start + removed > previous.new_end ? start + removed - previous.new_end : 0;
    const auto removed_inside = std::min(removed, std::max(start, previous.new_end) - start);
    pending_edit_ = PendingEdit{std::min(previous.start, start), previous.old_end + unchanged_after,
        std::max(previous.new_end, start) - removed_inside + inserted};
}

void DocumentStatus::on_editor_notification(const NMHDR& notification) noexcept {
    if (!editor_ || notification.hwndFrom != editor_) {
        return;
    }
    if (notification.code == NM_SETFOCUS || notification.code == SCN_FOCUSIN) {
        activate_editor();
        return;
    }
    if (notification.code != SCN_MODIFIED && notification.code != SCN_UPDATEUI) {
        return;
    }
    const auto& details = reinterpret_cast<const SCNotification&>(notification);
    if (notification.code == SCN_UPDATEUI) {
        if (editor_active_ && (details.updated & (SC_UPDATE_SELECTION | SC_UPDATE_CONTENT))) {
            queue_refresh();
        }
        return;
    }
    const auto modified = details.modificationType & (SC_MOD_INSERTTEXT | SC_MOD_DELETETEXT);
    if (modified && details.position >= 0 && details.length > 0) {
        const auto start = index_of(details.position);
        const auto length = index_of(details.length);
        if (!rebuild_needed_) {
            record_edit(start, modified & SC_MOD_INSERTTEXT ? length : 0,
                modified & SC_MOD_DELETETEXT ? length : 0);
        }
        queue_refresh();
    }
}

void DocumentStatus::refresh_editor() noexcept {
    refresh_queued_ = false;
    if (!editor_ || !bar_) {
        return;
    }
    try {
        const auto active_selection = editor_active_ ? editor_selections(editor_) : std::vector<ByteRange>{};
        const auto text = editor_text(editor_);
        if (!index_ || rebuild_needed_) {
            index_.emplace(text);
        } else if (pending_edit_) {
            const auto change = *pending_edit_;
            index_->apply_edit(text, {change.start, change.new_end - change.start}, change.old_end - change.start);
        } else if (index_->byte_size() != text.size()) {
            index_->rebuild(text);
        }
        pending_edit_.reset();
        rebuild_needed_ = false;
        render(editor_active_ ? index_->statistics(text, active_selection)
            : document::DocumentStatistics{index_->total(), reader_selection_});
        ShowWindow(bar_, SW_SHOWNA);
    } catch (...) {
        pending_edit_.reset();
        index_.reset();
        rebuild_needed_ = true;
        ShowWindow(bar_, SW_HIDE);
    }
}

void DocumentStatus::show_rendered_selection(std::wstring_view text) noexcept {
    editor_active_ = false;
    try {
        reader_selection_.reset();
        if (const auto bytes = utf8(text); bytes && !bytes->empty()) {
            auto counts = DocumentStatisticsIndex(*bytes);
            const ByteRange all{0, bytes->size()};
            reader_selection_ = counts.statistics(*bytes, std::span(&all, 1)).selection;
        }
        if (index_) {
            render({index_->total(), reader_selection_});
        }
    } catch (...) {
        reader_selection_.reset();
    }
}

void DocumentStatus::render(document::DocumentStatistics statistics) noexcept {
    if (!bar_ || statistics == rendered_) {
        return;
    }
    try {
        const auto total = status_text(statistics.total, false, language_);
        const auto selection = statistics.selection ? status_text(*statistics.selection, true, language_) : std::wstring{};
        SetWindowTextW(total_label_, total.c_str());
        SetWindowTextW(selection_label_, selection.c_str());
        ShowWindow(selection_label_, statistics.selection ? SW_SHOWNA : SW_HIDE);
        rendered_ = statistics;
    } catch (...) {
        rendered_.reset();
    }
}

void DocumentStatus::set_font(HFONT font) noexcept {
    for (const HWND label : {total_label_, selection_label_}) {
        if (label) {
            SendMessageW(label, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        }
    }
}

void DocumentStatus::set_appearance(bool dark) noexcept {
    const bool high_contrast = platform::high_contrast_enabled();
    if (dark && !high_contrast && !dark_background_) {
        dark_background_ = CreateSolidBrush(dark_background);
    }
    dark_ = dark && !high_contrast && dark_background_;
    platform::set_tooltip_theme(tooltip_, dark_);
    if (bar_) {
        RedrawWindow(bar_, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
    }
}

void DocumentStatus::set_language(AppLanguage language) noexcept {
    const auto resolved = language == AppLanguage::system ? platform::resolve_app_language(language) : language;
    if (language_ == resolved) {
        return;
    }
    language_ = resolved;
    if (bar_) {
        describe_controls({total_label_, selection_label_}, count_help(language_));
    }
    if (tooltip_) {
        for (const HWND control : {bar_, total_label_, selection_label_}) {
            TOOLINFOW tool{};
            tool.cbSize = sizeof(tool);
            tool.uFlags = TTF_IDISHWND;
            tool.hwnd = bar_;
            tool.uId = reinterpret_cast<UINT_PTR>(control);
            tool.lpszText = const_cast<PWSTR>(count_help(language_));
            SendMessageW(tooltip_, TTM_UPDATETIPTEXTW, 0, reinterpret_cast<LPARAM>(&tool));
        }
    }
    if (const auto saved = rendered_) {
        rendered_.reset();
        render(*saved);
    }
}

int DocumentStatus::layout(RECT client, UINT dpi) const noexcept {
    if (!bar_ || !(GetWindowLongW(bar_, GWL_STYLE) & WS_VISIBLE)) {
        return 0;
    }
    const auto height = std::min(scale(28, dpi), std::max<int>(0, client.bottom - client.top));
    const auto inset = scale(12, dpi);
    const auto width = std::max<int>(0, client.right - client.left);
    const auto text_width = std::max(0, width / 2 - inset);
    MoveWindow(bar_, client.left, client.bottom - height, width, height, TRUE);
    MoveWindow(total_label_, inset, 1, text_width, std::max(0, height - 1), TRUE);
    MoveWindow(selection_label_, width / 2, 1, text_width, std::max(0, height - 1), TRUE);
    return height;
}

LRESULT CALLBACK DocumentStatus::window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) noexcept {
    auto* self = reinterpret_cast<DocumentStatus*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        const auto& creation = *reinterpret_cast<const CREATESTRUCTW*>(lparam);
        self = static_cast<DocumentStatus*>(creation.lpCreateParams);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    if (self && message == WM_DESTROY && self->total_label_ && self->selection_label_) {
        describe_controls({self->total_label_, self->selection_label_}, nullptr);
    }
    if (self && message == WM_NCDESTROY) {
        self->bar_ = self->total_label_ = self->selection_label_ = self->tooltip_ = nullptr;
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
    }
    if (self && message == WM_CTLCOLORSTATIC) {
        const auto dc = reinterpret_cast<HDC>(wparam);
        SetBkMode(dc, OPAQUE);
        SetBkColor(dc, self->dark_ ? dark_background : GetSysColor(COLOR_BTNFACE));
        SetTextColor(dc, self->dark_ ? dark_foreground : GetSysColor(COLOR_BTNTEXT));
        return reinterpret_cast<LRESULT>(self->dark_ ? self->dark_background_ : GetSysColorBrush(COLOR_BTNFACE));
    }
    if (self && message == WM_PAINT) {
        PAINTSTRUCT paint{};
        const auto dc = BeginPaint(window, &paint);
        FillRect(dc, &paint.rcPaint, self->dark_ ? self->dark_background_ : GetSysColorBrush(COLOR_BTNFACE));
        RECT border{};
        GetClientRect(window, &border);
        border.bottom = 1;
        SetBkColor(dc, self->dark_ ? dark_border : GetSysColor(COLOR_3DSHADOW));
        ExtTextOutW(dc, 0, 0, ETO_OPAQUE, &border, nullptr, 0, nullptr);
        EndPaint(window, &paint);
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

} // namespace easymarkdown::app
