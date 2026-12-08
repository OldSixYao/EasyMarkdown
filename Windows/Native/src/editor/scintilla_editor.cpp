#include "editor/scintilla_editor.h"

#include <Scintilla.h>
#include <commctrl.h>
#include <imm.h>
#include <ole2.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace easymarkdown::editor {
namespace {

constexpr std::size_t undo_budget = 32 * 1024 * 1024;
constexpr std::size_t undo_record_overhead = 64;
constexpr int unreachable_save_point = -1;
constexpr int number_margin = 0;
constexpr unsigned max_automatic_wrap_bytes = 1 * 1024 * 1024;
constexpr std::array light_code_colors{
    RGB(50, 50, 50), RGB(72, 102, 80), RGB(106, 33, 150), RGB(145, 37, 33), RGB(43, 79, 150),
    RGB(40, 79, 139), RGB(29, 84, 142), RGB(78, 87, 100), RGB(170, 28, 41)
};
constexpr std::array dark_code_colors{
    RGB(228, 232, 238), RGB(150, 184, 153), RGB(211, 160, 245), RGB(235, 168, 143), RGB(152, 189, 250),
    RGB(148, 190, 239), RGB(148, 208, 245), RGB(180, 187, 202), RGB(249, 144, 153)
};

int eol_mode(std::optional<document::LineEnding> ending) noexcept {
    if (ending == document::LineEnding::lf) {
        return SC_EOL_LF;
    }
    if (ending == document::LineEnding::cr) {
        return SC_EOL_CR;
    }
    return SC_EOL_CRLF;
}

const auto default_font_utf8 = [] {
    std::array<char, 3 * platform::maximum_document_font_family + 1> family{};
    WideCharToMultiByte(CP_UTF8, 0, platform::default_document_font_family, -1, family.data(),
        static_cast<int>(family.size()), nullptr, nullptr);
    return family;
}();

bool system_high_contrast() noexcept {
    HIGHCONTRASTW contrast{sizeof(contrast)};
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
        (contrast.dwFlags & HCF_HIGHCONTRASTON) != 0;
}

} // namespace

bool register_control(HINSTANCE instance) noexcept {
    return Scintilla_RegisterClasses(instance) != 0;
}

void release_control() noexcept {
    Scintilla_ReleaseResources();
}

ScintillaEditor::ScintillaEditor(HWND parent, HINSTANCE instance, UINT_PTR id, std::string_view text,
    std::optional<document::LineEnding> line_ending, UINT read_only_edit_request) noexcept
    : handle_(CreateWindowExW(0, L"Scintilla", nullptr, WS_CHILD | WS_CLIPSIBLINGS | WS_TABSTOP |
        WS_VSCROLL | WS_HSCROLL, 0, 0, 0, 0, parent, reinterpret_cast<HMENU>(id), instance, nullptr)),
      read_only_edit_request_(read_only_edit_request) {
    if (!handle_) {
        return;
    }
    if (read_only_edit_request_ && !SetWindowSubclass(handle_, composition_proc, id, reinterpret_cast<DWORD_PTR>(this))) {
        DestroyWindow(handle_);
        handle_ = nullptr;
        return;
    }
    // Let Explorer deliver file drops over the whole workspace, including the editor.
    RevokeDragDrop(handle_);
    configure(line_ending);
    send(SCI_SETUNDOCOLLECTION, false);
    send(SCI_SETSTATUS, SC_STATUS_OK);
    if (!text.empty()) {
        send(SCI_ALLOCATE, text.size() + 1);
        send(SCI_ADDTEXT, text.size(), reinterpret_cast<LPARAM>(text.data()));
    }
    if (send(SCI_GETSTATUS) != SC_STATUS_OK || static_cast<std::size_t>(send(SCI_GETLENGTH)) != text.size()) {
        DestroyWindow(handle_);
        handle_ = nullptr;
        return;
    }
    send(SCI_GOTOPOS, 0);
    refresh_wrapping();
    send(SCI_SETUNDOCOLLECTION, true);
    send(SCI_SETSAVEPOINT);
    send(SCI_SETMODEVENTMASK, SC_MOD_INSERTTEXT | SC_MOD_DELETETEXT);
    set_read_only(true);
    update_margin();
}

ScintillaEditor::~ScintillaEditor() {
    if (handle_ && IsWindow(handle_)) {
        DestroyWindow(handle_);
    }
}

LRESULT CALLBACK ScintillaEditor::composition_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam,
    UINT_PTR subclass, DWORD_PTR data) noexcept {
    auto& editor = *reinterpret_cast<ScintillaEditor*>(data);
    switch (message) {
    case WM_IME_STARTCOMPOSITION:
        ++editor.composition_generation_;
        if (editor.read_only()) {
            editor.active_composition_ = false;
            if (!std::exchange(editor.ignored_composition_, true)) {
                PostMessageW(GetParent(window), editor.read_only_edit_request_, 0, reinterpret_cast<LPARAM>(window));
            }
            return 0;
        }
        editor.ignored_composition_ = false;
        editor.active_composition_ = true;
        break;
    case WM_IME_COMPOSITION:
    case WM_IME_CHAR:
        if (editor.ignored_composition_) return 0;
        break;
    case WM_IME_ENDCOMPOSITION: {
        const auto generation = editor.composition_generation_;
        const bool ignored = std::exchange(editor.ignored_composition_, false);
        const auto result = ignored ? 0 : DefSubclassProc(window, message, wparam, lparam);
        if (editor.composition_generation_ == generation && (std::exchange(editor.active_composition_, false) || ignored)) {
            PostMessageW(GetParent(window), composition_ended, static_cast<WPARAM>(generation), reinterpret_cast<LPARAM>(window));
        }
        return result;
    }
    case WM_NCDESTROY:
        RemoveWindowSubclass(window, composition_proc, subclass);
        break;
    }
    return DefSubclassProc(window, message, wparam, lparam);
}

LRESULT ScintillaEditor::send(UINT message, WPARAM wparam, LPARAM lparam) const noexcept {
    return SendMessageW(handle_, message, wparam, lparam);
}

void ScintillaEditor::request_composition_completion() noexcept {
    if (!active_composition_) return;
    const auto window = handle_;
    if (const auto context = ImmGetContext(window)) {
        if (ImmGetCompositionStringW(context, GCS_COMPSTR, nullptr, 0) > 0) {
            ImmNotifyIME(context, NI_COMPOSITIONSTR, CPS_COMPLETE, 0);
        }
        ImmReleaseContext(window, context);
    }
}

void ScintillaEditor::configure(std::optional<document::LineEnding> line_ending) noexcept {
    send(SCI_SETCODEPAGE, SC_CP_UTF8);
    send(SCI_SETTECHNOLOGY, SC_TECHNOLOGY_DIRECTWRITE);
    send(SCI_SETFONTQUALITY, SC_EFF_QUALITY_LCD_OPTIMIZED);
    send(SCI_SETTABWIDTH, 4);
    send(SCI_SETEOLMODE, static_cast<WPARAM>(eol_mode(line_ending)));
    send(SCI_SETHSCROLLBAR, true);
    send(SCI_SETSCROLLWIDTHTRACKING, true);
    send(SCI_SETSCROLLWIDTH, 1);
    send(SCI_SETMARGINLEFT, 0, 8);
    send(SCI_SETMARGINRIGHT, 0, 8);
    send(SCI_SETMARGINTYPEN, number_margin, SC_MARGIN_NUMBER);
    send(SCI_SETMARGINWIDTHN, 1, 0);
    send(SCI_SETMODEVENTMASK, 0);
    apply_system_colors();
}

void ScintillaEditor::apply_system_colors() noexcept {
    const bool high_contrast = system_high_contrast();
    const bool dark = dark_ && !high_contrast;
    const DWORD foreground = dark ? RGB(228, 232, 238) : GetSysColor(COLOR_WINDOWTEXT);
    const DWORD background = dark ? RGB(26, 29, 35) : GetSysColor(COLOR_WINDOW);
    const auto family = font_family_.front() ? font_family_.data() : default_font_utf8.data();
    send(SCI_STYLESETFONT, STYLE_DEFAULT, reinterpret_cast<LPARAM>(family));
    send(SCI_STYLESETSIZEFRACTIONAL, STYLE_DEFAULT, static_cast<LPARAM>(std::lround(font_size_ * SC_FONT_SIZE_MULTIPLIER)));
    send(SCI_STYLESETFORE, STYLE_DEFAULT, foreground);
    send(SCI_STYLESETBACK, STYLE_DEFAULT, background);
    send(SCI_STYLECLEARALL);
    send(SCI_STYLESETFORE, STYLE_LINENUMBER, dark ? RGB(172, 180, 193) : GetSysColor(COLOR_BTNTEXT));
    send(SCI_STYLESETBACK, STYLE_LINENUMBER, dark ? RGB(34, 38, 46) : GetSysColor(COLOR_BTNFACE));
    send(SCI_SETCARETFORE, foreground);
    send(SCI_SETSELFORE, true, GetSysColor(COLOR_HIGHLIGHTTEXT));
    send(SCI_SETSELBACK, true, GetSysColor(COLOR_HIGHLIGHT));
    if (!high_contrast && loaded_language_ != document::CodeLanguage::plain) {
        const auto& palette = dark ? dark_code_colors : light_code_colors;
        for (unsigned index = 0; index <= STYLE_MAX; ++index) {
            if (index >= STYLE_DEFAULT && index <= STYLE_LASTPREDEFINED) {
                continue;
            }
            const auto style = document::highlight_style(loaded_language_, index);
            if (style != document::CodeStyle::plain) {
                send(SCI_STYLESETFORE, index, palette[static_cast<std::size_t>(style)]);
            }
        }
    }
}

void ScintillaEditor::update_margin() noexcept {
    if (!show_line_numbers_) {
        send(SCI_SETMARGINWIDTHN, number_margin, 0);
        return;
    }
    const auto lines = std::max<LRESULT>(send(SCI_GETLINECOUNT), 99);
    std::array<char, 24> sample{};
    std::size_t length = 1;
    sample.front() = ' ';
    for (auto value = lines; value > 0; value /= 10) {
        sample[length++] = '9';
    }
    sample[length] = ' ';
    const auto width = send(SCI_TEXTWIDTH, STYLE_LINENUMBER, reinterpret_cast<LPARAM>(sample.data()));
    send(SCI_SETMARGINWIDTHN, number_margin, width);
}

void ScintillaEditor::set_appearance(float font_size, bool show_line_numbers, bool dark, const std::wstring& font_family) noexcept {
    decltype(font_family_) family{};
    if (platform::document_font_available(font_family) &&
        WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, font_family.c_str(), -1, family.data(),
            static_cast<int>(family.size()), nullptr, nullptr) == 0) {
        family = {};
    }
    const bool font_changed = font_family_ != family;
    const auto top = font_changed ? first_visible_offset() : 0;
    font_family_ = family;
    font_size_ = std::clamp(font_size, 8.0F, 28.0F);
    dark_ = dark;
    apply_system_colors();
    set_line_numbers(show_line_numbers);
    if (font_changed) scroll_to_offset(top);
}

void ScintillaEditor::set_line_numbers(bool shown) noexcept {
    show_line_numbers_ = shown;
    update_margin();
}

void ScintillaEditor::set_source_language(document::CodeLanguage language) noexcept {
    language_ = language;
    refresh_highlighting();
}

void ScintillaEditor::refresh_highlighting() noexcept {
    using document::CodeLanguage;
    const auto language = static_cast<std::size_t>(length()) <= document::maximum_highlight_bytes
        ? language_ : CodeLanguage::plain;
    if (loaded_language_ == language) {
        return;
    }
    Scintilla::ILexer5* lexer = nullptr;
    try {
        lexer = document::create_code_lexer(language);
    } catch (...) {
        return;
    }
    loaded_language_ = lexer ? language : CodeLanguage::plain;
    // Clear old non-default style bytes before configuring a different lexer.
    send(SCI_SETILEXER, 0, reinterpret_cast<LPARAM>(lexer));
    send(SCI_CLEARDOCUMENTSTYLE);
    apply_system_colors();
    update_margin();
}

void ScintillaEditor::refresh_wrapping() noexcept {
    const int preferred = length() <= max_automatic_wrap_bytes ? SC_WRAP_WORD : SC_WRAP_NONE;
    if (send(SCI_GETWRAPMODE) != preferred) {
        send(SCI_SETWRAPMODE, preferred);
    }
}

std::string ScintillaEditor::text(std::size_t maximum_bytes) const {
    const auto full_length = static_cast<std::size_t>(length());
    const auto bytes = maximum_bytes >= full_length ? full_length
        : static_cast<std::size_t>(character_boundary(static_cast<std::intptr_t>(maximum_bytes)));
    std::string result(bytes + 1, '\0');
    send(SCI_GETTEXT, bytes, reinterpret_cast<LPARAM>(result.data()));
    result.resize(bytes);
    return result;
}

bool ScintillaEditor::read_only() const noexcept {
    return send(SCI_GETREADONLY) != 0;
}

bool ScintillaEditor::modified() const noexcept {
    return send(SCI_GETMODIFY) != 0;
}

std::intptr_t ScintillaEditor::length() const noexcept {
    return send(SCI_GETLENGTH);
}

void ScintillaEditor::set_read_only(bool read_only) noexcept {
    send(SCI_SETREADONLY, read_only);
}

void ScintillaEditor::mark_saved() noexcept {
    send(SCI_SETSAVEPOINT);
}

void ScintillaEditor::mark_unsaved() noexcept {
    send(SCI_SETUNDOSAVEPOINT, static_cast<WPARAM>(unreachable_save_point));
}

void ScintillaEditor::disable_undo() noexcept {
    send(SCI_SETUNDOCOLLECTION, false);
    send(SCI_EMPTYUNDOBUFFER);
}

bool ScintillaEditor::mirror_change(const NMHDR& notice) noexcept {
    if (notice.code != SCN_MODIFIED) {
        return true;
    }
    const auto& change = reinterpret_cast<const SCNotification&>(notice);
    const bool inserted = (change.modificationType & SC_MOD_INSERTTEXT) != 0;
    const bool deleted = (change.modificationType & SC_MOD_DELETETEXT) != 0;
    if (!(inserted || deleted)) {
        return true;
    }
    const auto position = change.position;
    if ((inserted && deleted) || position < 0 || change.length < 0 || position > length() ||
        (deleted && change.length > length() - position) || (inserted && !change.text)) {
        return false;
    }
    set_read_only(false);
    send(SCI_SETSTATUS, SC_STATUS_OK);
    send(SCI_SETTARGETRANGE, static_cast<WPARAM>(position), position + (deleted ? change.length : 0));
    const auto replacement_length = inserted ? change.length : 0;
    const auto result = send(SCI_REPLACETARGET, static_cast<WPARAM>(replacement_length),
        reinterpret_cast<LPARAM>(inserted ? change.text : ""));
    set_read_only(true);
    return result == replacement_length && send(SCI_GETSTATUS) == SC_STATUS_OK;
}

ViewPosition ScintillaEditor::position() const noexcept {
    return {send(SCI_GETANCHOR), send(SCI_GETCURRENTPOS), send(SCI_GETFIRSTVISIBLELINE), send(SCI_GETXOFFSET)};
}

std::intptr_t ScintillaEditor::first_visible_offset() const noexcept {
    const auto line = send(SCI_DOCLINEFROMVISIBLE, static_cast<WPARAM>(send(SCI_GETFIRSTVISIBLELINE)));
    if (send(SCI_GETWRAPMODE) != SC_WRAP_NONE) {
        const auto x = send(SCI_GETMARGINLEFT) + send(SCI_GETMARGINWIDTHN, number_margin);
        const auto found = send(SCI_POSITIONFROMPOINTCLOSE, static_cast<WPARAM>(x), 1);
        if (found >= 0 && send(SCI_LINEFROMPOSITION, static_cast<WPARAM>(found)) == line) {
            return found;
        }
    }
    return std::max<LRESULT>(0, send(SCI_POSITIONFROMLINE, static_cast<WPARAM>(line)));
}

std::intptr_t ScintillaEditor::visible_line_at(std::intptr_t offset) const noexcept {
    offset = character_boundary(offset);
    const auto line = send(SCI_LINEFROMPOSITION, static_cast<WPARAM>(offset));
    if (send(SCI_GETWRAPMODE) != SC_WRAP_NONE) {
        const auto height = send(SCI_TEXTHEIGHT, static_cast<WPARAM>(line));
        if (height > 0) {
            const auto y = send(SCI_POINTYFROMPOSITION, 0, offset);
            return std::max<LRESULT>(0, send(SCI_GETFIRSTVISIBLELINE) + y / height);
        }
    }
    return std::max<LRESULT>(0, send(SCI_VISIBLEFROMDOCLINE, static_cast<WPARAM>(line)));
}

std::optional<TextMatch> ScintillaEditor::find(const std::string& query, std::intptr_t from,
    std::intptr_t to) const noexcept {
    if (query.empty() || from == to) {
        return std::nullopt;
    }
    Sci_TextToFindFull request{{from, to}, query.c_str(), {-1, -1}};
    if (send(SCI_FINDTEXTFULL, 0, reinterpret_cast<LPARAM>(&request)) < 0) {
        return std::nullopt;
    }
    return TextMatch{request.chrgText.cpMin, request.chrgText.cpMax};
}

std::intptr_t ScintillaEditor::character_boundary(std::intptr_t position) const noexcept {
    position = std::clamp<std::intptr_t>(position, 0, length());
    while (position > 0 && (send(SCI_GETCHARAT, static_cast<WPARAM>(position)) & 0xc0) == 0x80) {
        --position;
    }
    return position;
}

void ScintillaEditor::restore_position(ViewPosition position) noexcept {
    send(SCI_SETSEL, static_cast<WPARAM>(character_boundary(position.anchor)), character_boundary(position.caret));
    const auto line = std::max<std::intptr_t>(position.first_line, 0);
    send(SCI_SETFIRSTVISIBLELINE, static_cast<WPARAM>(line));
    send(SCI_SETXOFFSET, static_cast<WPARAM>(position.horizontal_offset));
}

void ScintillaEditor::reveal_match(TextMatch match) noexcept {
    send(SCI_SETSEL, static_cast<WPARAM>(match.start), match.end);
    send(SCI_SCROLLCARET);
}

void ScintillaEditor::scroll_to_offset(std::intptr_t offset) noexcept {
    send(SCI_SETFIRSTVISIBLELINE, static_cast<WPARAM>(visible_line_at(offset)));
}

EditorEvent ScintillaEditor::on_notification(const NMHDR& notice) noexcept {
    if (notice.code == SCN_SAVEPOINTLEFT || notice.code == SCN_SAVEPOINTREACHED) {
        return EditorEvent::save_point;
    }
    if (notice.code == SCN_MODIFYATTEMPTRO) {
        return EditorEvent::edit_requested;
    }
    if (notice.code == SCN_UPDATEUI) {
        const auto& update = reinterpret_cast<const SCNotification&>(notice);
        if ((update.updated & SC_UPDATE_CONTENT) != 0) {
            refresh_highlighting();
            refresh_wrapping();
        }
        if (update.updated & SC_UPDATE_V_SCROLL) return EditorEvent::scrolled;
        return update.updated & SC_UPDATE_SELECTION ? EditorEvent::selection_changed : EditorEvent::none;
    }
    if (notice.code != SCN_MODIFIED) {
        return EditorEvent::none;
    }
    const auto& change = *reinterpret_cast<const SCNotification*>(&notice);
    if (change.linesAdded != 0) {
        update_margin();
    }
    if ((change.modificationType & (SC_MOD_INSERTTEXT | SC_MOD_DELETETEXT)) == 0) {
        return EditorEvent::none;
    }
    if ((change.modificationType & SC_PERFORMED_USER) == 0 || undo_trim_posted_) {
        return EditorEvent::content_changed;
    }
    undo_bytes_ += static_cast<std::size_t>(change.length) + undo_record_overhead;
    if (undo_bytes_ < undo_budget) {
        return EditorEvent::content_changed;
    }
    undo_trim_posted_ = true;
    return EditorEvent::trim_undo;
}

void ScintillaEditor::trim_undo() noexcept {
    if (!undo_trim_posted_) {
        return;
    }
    const bool unsaved = modified();
    send(SCI_EMPTYUNDOBUFFER);
    if (unsaved) {
        mark_unsaved();
    }
    undo_bytes_ = 0;
    undo_trim_posted_ = false;
}

} // namespace easymarkdown::editor
