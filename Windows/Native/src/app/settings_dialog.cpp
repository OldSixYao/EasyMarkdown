#include "app/settings_dialog.h"
#include "platform/document_fonts.h"
#include "platform/window_theme.h"

#include <array>
#include <cwchar>
#include <span>
#include <vector>

namespace easymarkdown::app {
namespace settings_detail {
namespace {

constexpr wchar_t modal_state_property[] = L"EasyMarkdown.ModalState";

struct ModalState {
    DLGPROC procedure;
    LPARAM argument;
    std::optional<platform::Appearance> appearance;
    DWORD error{};
    bool applying_theme{};
};

void refresh_modal_theme(HWND dialog, ModalState& state) noexcept {
    if (state.applying_theme) return;
    state.applying_theme = true;
    const bool dark = state.appearance
        ? platform::resolve_appearance(*state.appearance) == platform::Appearance::dark
        : platform::window_is_dark(GetWindow(dialog, GW_OWNER));
    platform::apply_window_theme(dialog, dark);
    state.applying_theme = false;
}

INT_PTR CALLBACK modal_proc(HWND dialog, UINT message, WPARAM wparam, LPARAM lparam) noexcept {
    if (message == WM_INITDIALOG) {
        auto& state = *reinterpret_cast<ModalState*>(lparam);
        if (!SetPropW(dialog, modal_state_property, &state)) {
            state.error = GetLastError();
            if (!state.error) state.error = ERROR_NOT_ENOUGH_MEMORY;
            EndDialog(dialog, IDCANCEL);
            return TRUE;
        }
        const auto result = state.procedure(dialog, message, wparam, state.argument);
        if (IsWindow(dialog)) refresh_modal_theme(dialog, state);
        return result;
    }

    auto* state = static_cast<ModalState*>(GetPropW(dialog, modal_state_property));
    if (!state) return FALSE;
    switch (message) {
    case WM_SETTINGCHANGE:
    case WM_SYSCOLORCHANGE:
    case WM_THEMECHANGED:
        refresh_modal_theme(dialog, *state);
        break;
    case WM_NCDESTROY:
        RemovePropW(dialog, modal_state_property);
        break;
    }
    return state->procedure(dialog, message, wparam, lparam);
}

} // namespace

void DialogTemplate::write_word(WORD word) { words_.push_back(word); }

void DialogTemplate::write_dword(DWORD value) {
    write_word(static_cast<WORD>(value));
    write_word(static_cast<WORD>(value >> 16));
}

void DialogTemplate::write_rect(WORD x, WORD y, WORD width, WORD height) {
    write_word(x);
    write_word(y);
    write_word(width);
    write_word(height);
}

void DialogTemplate::write_text(std::wstring_view text) {
    words_.insert(words_.end(), text.begin(), text.end());
    write_word(0);
}

void DialogTemplate::align_to_dword() {
    if (words_.size() % 2 != 0) {
        write_word(0);
    }
}

void DialogTemplate::add_item(WORD window_class, DWORD style, WORD x, WORD y, WORD width, WORD height, DWORD id, PCWSTR text) {
    align_to_dword();
    write_dword(0); // Help ID
    write_dword(0); // Extended style
    write_dword(WS_CHILD | WS_VISIBLE | style);
    write_rect(x, y, width, height);
    write_dword(id);
    write_word(0xffff);
    write_word(window_class);
    write_text(text);
    write_word(0); // No creation data
    ++count_;
}

const DLGTEMPLATE* DialogTemplate::finish(PCWSTR caption, WORD width, WORD height) {
    std::vector<WORD> controls;
    controls.swap(words_);
    write_word(1); // DLGTEMPLATEEX version
    write_word(0xffff);
    write_dword(0);
    write_dword(0);
    write_dword(WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_CENTER | DS_SETFONT);
    write_word(count_);
    write_rect(0, 0, width, height);
    write_word(0); // Menu
    write_word(0); // Default dialog window class
    write_text(caption);
    write_word(9);
    write_word(FW_NORMAL);
    write_word(DEFAULT_CHARSET << 8); // Italic and charset bytes
    write_text(L"Segoe UI");
    align_to_dword();
    words_.insert(words_.end(), controls.begin(), controls.end());
    return reinterpret_cast<const DLGTEMPLATE*>(words_.data());
}

std::expected<INT_PTR, DWORD> run_modal_dialog(HWND owner, const DLGTEMPLATE* dialog, DLGPROC procedure,
    LPARAM state, std::optional<platform::Appearance> appearance) noexcept {
    const auto previous_focus = GetFocus();
    const auto instance = owner ? reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(owner, GWLP_HINSTANCE)) : GetModuleHandleW(nullptr);
    ModalState modal{procedure, state, appearance};
    const auto result = DialogBoxIndirectParamW(instance, dialog, owner, modal_proc, reinterpret_cast<LPARAM>(&modal));
    if (result == -1) {
        return std::unexpected(GetLastError());
    }
    const auto active = GetActiveWindow();
    if ((!active || active == owner) && owner && previous_focus && IsChild(owner, previous_focus) &&
        IsWindowEnabled(previous_focus) && IsWindowVisible(previous_focus) && previous_focus != GetFocus()) {
        SetFocus(previous_focus);
    }
    if (modal.error) return std::unexpected(modal.error);
    return result;
}

} // namespace settings_detail

namespace {

using platform::AppLanguage;
using platform::Appearance;
using platform::Preferences;
using platform::ReaderWidth;
using namespace settings_detail;

constexpr Localized title{L"设置", L"設定", L"Settings"};
constexpr Localized appearance_label{L"外观(&A)", L"外觀(&A)", L"&Appearance"};
constexpr Localized language_label{L"界面语言(&L)", L"介面語言(&L)", L"App &language"};
constexpr Localized language_hint{L"语言在下次启动时生效。", L"語言於下次啟動時生效。", L"Applies next time the app opens."};
constexpr Localized width_label{L"阅读宽度(&W)", L"閱讀寬度(&W)", L"Reading &width"};
constexpr Localized font_family_label{L"文档字体(&F)", L"文件字型(&F)", L"Document &font"};
constexpr Localized reader_size_label{L"阅读字号(&R)", L"閱讀字級(&R)", L"&Reading font size"};
constexpr Localized editor_size_label{L"源码字号(&E)", L"原始碼字級(&E)", L"&Source font size"};
constexpr Localized line_numbers_label{L"显示行号(&N)", L"顯示行號(&N)", L"Show line &numbers"};
constexpr Localized tabs_label{L"启用文档标签(&T)", L"啟用文件分頁(&T)", L"Enable document &tabs"};
constexpr Localized remote_images_label{L"加载远程图片(&I)", L"載入遠端圖片(&I)", L"Load remote &images"};
constexpr Localized software_update_label{L"软件更新", L"軟體更新", L"Software Update"};
constexpr Localized check_update_label{L"检查更新…", L"檢查更新…", L"Check for Updates…"};
constexpr Localized automatic_update_label{L"每天自动检查更新", L"每日自動檢查更新", L"Check for updates daily"};
constexpr Localized no_update_check_label{L"尚未检查更新。", L"尚未檢查更新。", L"No update checks yet."};
constexpr Localized last_update_check_label{L"上次检查", L"上次檢查", L"Last checked"};
constexpr Localized accept_label{L"确定", L"確定", L"OK"};
constexpr Localized cancel_label{L"取消", L"取消", L"Cancel"};
constexpr Localized system_option{L"跟随系统", L"跟隨系統", L"System"};
constexpr Localized default_font_option{L"默认", L"預設", L"Default"};
constexpr Localized unavailable_font_suffix{L"（不可用）", L"（無法使用）", L" (unavailable)"};

constexpr std::array<Localized, 3> appearances{
    system_option, Localized{L"浅色", L"淺色", L"Light"}, Localized{L"深色", L"深色", L"Dark"},
};
constexpr std::array<Localized, 4> languages{
    system_option, Localized{L"简体中文", L"简体中文", L"简体中文"}, Localized{L"繁體中文", L"繁體中文", L"繁體中文"},
    Localized{L"English", L"English", L"English"},
};
constexpr std::array<Localized, 4> widths{
    Localized{L"紧凑", L"緊湊", L"Compact"}, Localized{L"适中", L"適中", L"Standard"},
    Localized{L"宽松", L"寬鬆", L"Wide"}, Localized{L"全宽", L"全寬", L"Full width"},
};
constexpr std::array width_values{ReaderWidth::compact, ReaderWidth::standard, ReaderWidth::wide, ReaderWidth::full};

constexpr WORD dialog_width = 270;
constexpr WORD outer_margin = 12;
constexpr WORD label_width = 77;
constexpr WORD combo_left = outer_margin + label_width + 4;
constexpr WORD combo_width = dialog_width - outer_margin - combo_left;
constexpr WORD size_combo_width = 48;
constexpr WORD row_step = 21;
constexpr INT_PTR install_requested = 100;
constexpr UINT_PTR update_status_timer = 1;

class SettingsLayout {
public:
    explicit SettingsLayout(AppLanguage language) : language_(language) {}

    void add_combo(const Localized& label, SettingsControl control) {
        add_labeled_combo(label, control, outer_margin, combo_left, combo_width);
        line_ += row_step;
    }

    void add_font_sizes(bool reading, bool source) {
        constexpr WORD trailing_label = combo_left + size_combo_width + 9;
        constexpr WORD trailing_combo = dialog_width - outer_margin - size_combo_width;
        if (reading) {
            add_labeled_combo(reader_size_label, SettingsControl::reader_font_size, outer_margin, combo_left, size_combo_width);
        }
        if (source) {
            add_labeled_combo(editor_size_label, SettingsControl::editor_font_size,
                reading ? trailing_label : outer_margin, reading ? trailing_combo : combo_left, size_combo_width);
        }
        line_ += row_step;
    }

    void add_hint(const Localized& hint) {
        template_.add_item(window_static, SS_LEFT, outer_margin, line_, dialog_width - 2 * outer_margin, 11,
            static_id, hint.for_language(language_));
        line_ += 15;
    }

    void add_checkbox(const Localized& label, SettingsControl control) {
        template_.add_item(window_button, WS_TABSTOP | BS_AUTOCHECKBOX,
            outer_margin, line_, dialog_width - 2 * outer_margin, 14,
            static_cast<DWORD>(control), label.for_language(language_));
        line_ += row_step;
    }

    void add_software_update(const SettingsSoftwareUpdate& update) {
        constexpr WORD inset = 8;
        constexpr WORD group_width = dialog_width - 2 * outer_margin;
        constexpr WORD group_height = 66;
        constexpr WORD action_width = 84;
        constexpr WORD content_left = outer_margin + inset;
        constexpr WORD content_width = group_width - 2 * inset;
        constexpr WORD status_style = SS_LEFT | SS_NOPREFIX;
        const WORD top = line_ + 3;

        template_.add_item(window_button, BS_GROUPBOX | WS_GROUP, outer_margin, top, group_width, group_height,
            static_id, software_update_label.for_language(language_));
        template_.add_item(window_static, status_style, content_left, top + 17, content_width - action_width - 4, 13,
            static_cast<DWORD>(SettingsControl::update_version), update.version.c_str());
        template_.add_item(window_button, WS_TABSTOP | BS_PUSHBUTTON | (update.check ? 0 : WS_DISABLED),
            content_left + content_width - action_width, top + 14, action_width, 16,
            static_cast<DWORD>(SettingsControl::check_updates), check_update_label.for_language(language_));
        template_.add_item(window_button, WS_TABSTOP | BS_AUTOCHECKBOX | (update.unavailable_notice.empty() ? 0 : WS_DISABLED),
            content_left, top + 32, content_width, 14,
            static_cast<DWORD>(SettingsControl::automatic_updates), automatic_update_label.for_language(language_));
        template_.add_item(window_static, status_style, content_left, top + 47, content_width, 18,
            static_cast<DWORD>(SettingsControl::update_last_check), L"");
        line_ = top + group_height + 9;
    }

    [[nodiscard]] const DLGTEMPLATE* finish() {
        add_actions();
        return template_.finish(title.for_language(language_), dialog_width, line_);
    }

private:
    void add_labeled_combo(const Localized& label, SettingsControl control, WORD label_x, WORD field_x, WORD field_width) {
        template_.add_item(window_static, WS_GROUP | SS_LEFT, label_x, line_ + 3, field_x - label_x - 4, 12,
            static_id, label.for_language(language_));
        template_.add_item(window_combo_box, WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST | CBS_HASSTRINGS,
            field_x, line_, field_width, 122, static_cast<DWORD>(control), L"");
    }

    void add_actions() {
        constexpr WORD button_width = 55;
        constexpr WORD button_height = 16;
        constexpr WORD button_gap = 6;
        constexpr WORD cancel_x = dialog_width - outer_margin - button_width;
        template_.add_item(window_button, WS_TABSTOP | WS_GROUP | BS_DEFPUSHBUTTON,
            cancel_x - button_width - button_gap, line_, button_width, button_height,
            IDOK, accept_label.for_language(language_));
        template_.add_item(window_button, WS_TABSTOP | BS_PUSHBUTTON, cancel_x, line_, button_width, button_height,
            IDCANCEL, cancel_label.for_language(language_));
        line_ += button_height + outer_margin;
    }

    AppLanguage language_;
    DialogTemplate template_;
    WORD line_{outer_margin};
};

struct DialogState {
    Preferences settings;
    AppLanguage language;
    SettingsOptions options;
    const SettingsSoftwareUpdate* updates{};
    std::vector<platform::DocumentFontFamily> fonts;
    std::optional<std::chrono::sys_seconds> displayed_check;
    bool check_label_initialized{};
    bool checking_updates{};
    DWORD error{};
};

void add_settings(SettingsLayout& dialog, SettingsOptions options) {
    if (options.appearance) {
        dialog.add_combo(appearance_label, SettingsControl::appearance);
    }
    if (options.language) {
        dialog.add_combo(language_label, SettingsControl::language);
        dialog.add_hint(language_hint);
    }
    if (options.reader_size) {
        dialog.add_combo(width_label, SettingsControl::reader_width);
    }
    if (options.font_family) {
        dialog.add_combo(font_family_label, SettingsControl::font_family);
    }
    if (options.reader_size || options.editor_size) {
        dialog.add_font_sizes(options.reader_size, options.editor_size);
    }
    if (options.line_numbers) {
        dialog.add_checkbox(line_numbers_label, SettingsControl::line_numbers);
    }
    if (options.document_tabs) {
        dialog.add_checkbox(tabs_label, SettingsControl::document_tabs);
    }
    if (options.remote_images) {
        dialog.add_checkbox(remote_images_label, SettingsControl::remote_images);
    }
}

LRESULT dlg_message(HWND parent, SettingsControl control, UINT message, WPARAM param = 0, LPARAM value = 0) noexcept {
    return SendDlgItemMessageW(parent, static_cast<int>(control), message, param, value);
}

bool add_combo_choice(HWND dialog, SettingsControl control, PCWSTR text) noexcept {
    return dlg_message(dialog, control, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text)) >= 0;
}

bool select_combo(HWND dialog, SettingsControl control, int row) noexcept {
    return dlg_message(dialog, control, CB_SETCURSEL, static_cast<WPARAM>(row)) != CB_ERR;
}

bool populate_combo(HWND dialog, SettingsControl control, std::span<const Localized> choices,
    AppLanguage language, int selected) noexcept {
    for (const auto& choice : choices) {
        if (!add_combo_choice(dialog, control, choice.for_language(language))) {
            return false;
        }
    }
    return select_combo(dialog, control, selected);
}

bool populate_numbers(HWND dialog, SettingsControl control, int minimum, int maximum, int value) noexcept {
    for (int size = minimum; size <= maximum; ++size) {
        wchar_t text[4]{};
        if (swprintf_s(text, L"%d", size) < 0 || !add_combo_choice(dialog, control, text)) {
            return false;
        }
    }
    const int selected = value >= minimum && value <= maximum ? value - minimum : 0;
    return select_combo(dialog, control, selected);
}

bool populate_fonts(HWND dialog, const DialogState& state) {
    constexpr auto control = SettingsControl::font_family;
    const auto& preferred = state.settings.font_family;
    if (!add_combo_choice(dialog, control, default_font_option.for_language(state.language))) return false;
    int selected = 0;
    int row = 1;
    for (const auto& family : state.fonts) {
        if (!add_combo_choice(dialog, control, family.label.c_str())) return false;
        if (family.name == preferred || family.label == preferred) selected = row;
        ++row;
    }
    if (selected == 0 && !preferred.empty()) {
        const auto label = preferred + unavailable_font_suffix.for_language(state.language);
        if (!add_combo_choice(dialog, control, label.c_str())) return false;
        selected = row;
    }
    const auto popup_width = MulDiv(260, static_cast<int>(GetDpiForWindow(dialog)), USER_DEFAULT_SCREEN_DPI);
    dlg_message(dialog, control, CB_SETDROPPEDWIDTH, popup_width);
    return select_combo(dialog, control, selected);
}

int width_index(ReaderWidth width) noexcept {
    for (std::size_t i = 0; i < width_values.size(); ++i) {
        if (width_values[i] == width) {
            return static_cast<int>(i);
        }
    }
    return 1;
}

bool fill_combos(HWND dialog, const DialogState& state) {
    const auto& settings = state.settings;
    const auto language = state.language;
    const auto& options = state.options;
    if (options.appearance && !populate_combo(dialog, SettingsControl::appearance, appearances, language,
            static_cast<int>(settings.appearance))) {
        return false;
    }
    if (options.language && !populate_combo(dialog, SettingsControl::language, languages, language,
            static_cast<int>(settings.language))) {
        return false;
    }
    if (options.font_family && !populate_fonts(dialog, state)) {
        return false;
    }
    if (options.reader_size &&
        (!populate_combo(dialog, SettingsControl::reader_width, widths, language, width_index(settings.reader_width)) ||
         !populate_numbers(dialog, SettingsControl::reader_font_size, platform::minimum_reader_font_size,
            platform::maximum_reader_font_size, settings.reader_font_size))) {
        return false;
    }
    return !options.editor_size || populate_numbers(dialog, SettingsControl::editor_font_size,
        platform::minimum_editor_font_size, platform::maximum_editor_font_size, settings.editor_font_size);
}

void initialize_checkboxes(HWND dialog, const Preferences& settings) noexcept {
    dlg_message(dialog, SettingsControl::line_numbers, BM_SETCHECK, settings.show_line_numbers ? BST_CHECKED : BST_UNCHECKED);
    dlg_message(dialog, SettingsControl::document_tabs, BM_SETCHECK, settings.document_tabs_enabled ? BST_CHECKED : BST_UNCHECKED);
    dlg_message(dialog, SettingsControl::remote_images, BM_SETCHECK, settings.remote_images ? BST_CHECKED : BST_UNCHECKED);
    dlg_message(dialog, SettingsControl::automatic_updates, BM_SETCHECK, settings.automatic_updates ? BST_CHECKED : BST_UNCHECKED);
}

int selected_index(HWND dialog, SettingsControl control, int fallback) noexcept {
    const auto index = dlg_message(dialog, control, CB_GETCURSEL);
    return index == CB_ERR ? fallback : static_cast<int>(index);
}

std::wstring selected_font(HWND dialog, const DialogState& state) {
    const auto row = selected_index(dialog, SettingsControl::font_family, -1);
    if (row == 0) return {};
    if (row > 0 && static_cast<std::size_t>(row) <= state.fonts.size()) return state.fonts[static_cast<std::size_t>(row - 1)].name;
    // The optional last row represents the saved family when it is unavailable.
    return state.settings.font_family;
}

bool checked(HWND dialog, SettingsControl control) noexcept {
    return dlg_message(dialog, control, BM_GETCHECK) == BST_CHECKED;
}

PCWSTR display_locale(AppLanguage language) noexcept {
    switch (language) {
    case AppLanguage::simplified_chinese: return L"zh-CN";
    case AppLanguage::traditional_chinese: return L"zh-TW";
    default: return L"en-US";
    }
}

std::wstring update_check_time(std::chrono::sys_seconds timestamp, AppLanguage language) {
    using namespace std::chrono;
    const auto day = floor<days>(timestamp);
    if (day < sys_days{year{1601} / January / 1} || day > sys_days{year{9999} / December / 31}) {
        return {};
    }
    const year_month_day date{day};
    const auto year = static_cast<int>(date.year());
    const hh_mm_ss time{timestamp - day};
    const SYSTEMTIME utc{static_cast<WORD>(year), static_cast<WORD>(static_cast<unsigned>(date.month())), 0,
        static_cast<WORD>(static_cast<unsigned>(date.day())), static_cast<WORD>(time.hours().count()),
        static_cast<WORD>(time.minutes().count()), static_cast<WORD>(time.seconds().count()), 0};
    SYSTEMTIME local{};
    if (!SystemTimeToTzSpecificLocalTimeEx(nullptr, &utc, &local)) {
        return {};
    }
    const auto locale = display_locale(language);
    std::array<wchar_t, 64> local_date{}, local_time{};
    if (!GetDateFormatEx(locale, DATE_SHORTDATE, &local, nullptr, local_date.data(), static_cast<int>(local_date.size()), nullptr) ||
        !GetTimeFormatEx(locale, TIME_NOSECONDS, &local, nullptr, local_time.data(), static_cast<int>(local_time.size()))) {
        return {};
    }
    return std::wstring(last_update_check_label.for_language(language)).append(L" ").append(local_date.data())
        .append(L" ").append(local_time.data());
}

void refresh_update_check(HWND dialog, DialogState& state) {
    if (!state.updates) {
        return;
    }
    const auto& update = *state.updates;
    const auto latest = update.unavailable_notice.empty() && update.last_check ? update.last_check() : std::nullopt;
    if (state.check_label_initialized && latest == state.displayed_check) {
        return;
    }
    auto text = !update.unavailable_notice.empty() ? update.unavailable_notice
        : latest ? update_check_time(*latest, state.language) : std::wstring{};
    if (text.empty()) {
        text = no_update_check_label.for_language(state.language);
    }
    SetDlgItemTextW(dialog, static_cast<int>(SettingsControl::update_last_check), text.c_str());
    state.displayed_check = latest;
    state.check_label_initialized = true;
}

Preferences read_dialog(HWND dialog, const DialogState& state) {
    auto settings = state.settings;
    const auto& options = state.options;
    if (options.appearance) {
        settings.appearance = static_cast<Appearance>(selected_index(dialog, SettingsControl::appearance,
            static_cast<int>(settings.appearance)));
    }
    if (options.language) {
        settings.language = static_cast<AppLanguage>(selected_index(dialog, SettingsControl::language,
            static_cast<int>(settings.language)));
    }
    if (options.font_family) {
        settings.font_family = selected_font(dialog, state);
    }
    if (options.reader_size) {
        const auto width = selected_index(dialog, SettingsControl::reader_width, width_index(settings.reader_width));
        settings.reader_width = width_values[static_cast<std::size_t>(width)];
        settings.reader_font_size = platform::minimum_reader_font_size + selected_index(dialog,
            SettingsControl::reader_font_size, settings.reader_font_size - platform::minimum_reader_font_size);
    }
    if (options.editor_size) {
        settings.editor_font_size = platform::minimum_editor_font_size + selected_index(dialog,
            SettingsControl::editor_font_size, settings.editor_font_size - platform::minimum_editor_font_size);
    }
    if (options.line_numbers) {
        settings.show_line_numbers = checked(dialog, SettingsControl::line_numbers);
    }
    if (options.document_tabs) {
        settings.document_tabs_enabled = checked(dialog, SettingsControl::document_tabs);
    }
    if (options.remote_images) {
        settings.remote_images = checked(dialog, SettingsControl::remote_images);
    }
    if (state.updates && state.updates->unavailable_notice.empty()) {
        settings.automatic_updates = checked(dialog, SettingsControl::automatic_updates);
    }
    return settings;
}

BOOL initialize_dialog(HWND dialog, DialogState& state) {
    SetWindowLongPtrW(dialog, DWLP_USER, reinterpret_cast<LONG_PTR>(&state));
    if (!fill_combos(dialog, state)) {
        state.error = ERROR_NOT_ENOUGH_MEMORY;
        EndDialog(dialog, IDCANCEL);
        return FALSE;
    }
    initialize_checkboxes(dialog, state.settings);
    refresh_update_check(dialog, state);
    if (state.updates && state.updates->unavailable_notice.empty() && state.updates->last_check) {
        SetTimer(dialog, update_status_timer, 1000, nullptr);
    }
    return TRUE;
}

void check_for_update(HWND dialog, DialogState& state) {
    const auto button = GetDlgItem(dialog, static_cast<int>(SettingsControl::check_updates));
    if (!state.updates || !state.updates->check || !IsWindowEnabled(button) || state.checking_updates) {
        return;
    }
    EnableWindow(button, FALSE);
    state.checking_updates = true;
    const bool install = state.updates->check(dialog);
    state.checking_updates = false;
    if (!IsWindow(dialog)) {
        return;
    }
    if (install) {
        state.settings = read_dialog(dialog, state);
        EndDialog(dialog, install_requested);
        return;
    }
    EnableWindow(button, TRUE);
    refresh_update_check(dialog, state);
    if (GetActiveWindow() == dialog) {
        SetFocus(button);
    }
}

INT_PTR CALLBACK settings_proc(HWND dialog, UINT message, WPARAM wparam, LPARAM lparam) noexcept {
    auto* state = message == WM_INITDIALOG ? reinterpret_cast<DialogState*>(lparam)
        : reinterpret_cast<DialogState*>(GetWindowLongPtrW(dialog, DWLP_USER));
    if (!state) {
        return FALSE;
    }
    try {
        if (message == WM_INITDIALOG) {
            return initialize_dialog(dialog, *state);
        }
        if (message == WM_TIMER && wparam == update_status_timer) {
            refresh_update_check(dialog, *state);
            return TRUE;
        }
        if (message == WM_DESTROY) {
            KillTimer(dialog, update_status_timer);
        }
        if (message == WM_COMMAND && LOWORD(wparam) == static_cast<WORD>(SettingsControl::check_updates)) {
            check_for_update(dialog, *state);
            return TRUE;
        }
        const bool closing = message == WM_CLOSE || (message == WM_COMMAND && LOWORD(wparam) == IDCANCEL);
        if (state->checking_updates && (closing || (message == WM_COMMAND && LOWORD(wparam) == IDOK))) {
            return TRUE;
        }
        if (message == WM_COMMAND && LOWORD(wparam) == IDOK) {
            state->settings = read_dialog(dialog, *state);
            EndDialog(dialog, IDOK);
            return TRUE;
        }
        if (closing) {
            EndDialog(dialog, IDCANCEL);
            return TRUE;
        }
    } catch (...) {
        state->error = ERROR_UNHANDLED_EXCEPTION;
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    }
    return FALSE;
}

} // namespace

SettingsResult show_settings_dialog(HWND owner, const Preferences& current, AppLanguage language, SettingsOptions options,
    const SettingsSoftwareUpdate* updates) {
    const auto effective_language = platform::resolve_app_language(language);
    SettingsLayout dialog(effective_language);
    add_settings(dialog, options);
    if (updates) {
        dialog.add_software_update(*updates);
    }
    DialogState state{.settings = current, .language = effective_language, .options = options, .updates = updates};
    if (options.font_family) state.fonts = platform::system_document_fonts(display_locale(effective_language));
    const auto result = run_modal_dialog(owner, dialog.finish(), settings_proc, reinterpret_cast<LPARAM>(&state), current.appearance);
    if (!result) {
        return std::unexpected(result.error());
    }
    if (state.error != ERROR_SUCCESS) {
        return std::unexpected(state.error);
    }
    if (*result == IDOK) {
        return SettingsResponse{SettingsAction::apply, state.settings};
    }
    if (*result == install_requested) {
        return SettingsResponse{SettingsAction::install_update, state.settings};
    }
    return SettingsResponse{SettingsAction::canceled, current};
}

} // namespace easymarkdown::app
