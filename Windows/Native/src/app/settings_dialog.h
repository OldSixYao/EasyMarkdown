#pragma once

#include "platform/preferences.h"

#include <windows.h>

#include <chrono>
#include <expected>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace easymarkdown::app {

enum class SettingsControl : int {
    appearance = 4401,
    language,
    reader_width,
    reader_font_size,
    editor_font_size,
    line_numbers,
    document_tabs,
    remote_images,
    automatic_updates,
    update_version,
    update_last_check,
    check_updates,
    font_family,
};

struct SettingsOptions {
    bool appearance{};
    bool language{};
    bool reader_size{};
    bool editor_size{};
    bool line_numbers{};
    bool document_tabs{};
    bool remote_images{};
    bool font_family{};
};

struct SettingsSoftwareUpdate {
    std::wstring version;
    std::wstring unavailable_notice;
    std::function<std::optional<std::chrono::sys_seconds>()> last_check;
    // An accepted install closes the modal before the caller starts the shared exit flow.
    std::function<bool(HWND dialog)> check;
};

enum class SettingsAction { canceled, apply, install_update };

struct SettingsResponse {
    SettingsAction action;
    platform::Preferences preferences;
};

using SettingsResult = std::expected<SettingsResponse, DWORD>;

[[nodiscard]] SettingsResult show_settings_dialog(HWND owner, const platform::Preferences& current,
    platform::AppLanguage ui_language, SettingsOptions options, const SettingsSoftwareUpdate* updates = nullptr);

namespace settings_detail {

struct Localized {
    PCWSTR simplified;
    PCWSTR traditional;
    PCWSTR english;

    [[nodiscard]] PCWSTR for_language(platform::AppLanguage language) const noexcept {
        switch (language) {
        case platform::AppLanguage::simplified_chinese: return simplified;
        case platform::AppLanguage::traditional_chinese: return traditional;
        default: return english;
        }
    }
};

inline constexpr WORD window_button = 0x0080;
inline constexpr WORD window_edit = 0x0081;
inline constexpr WORD window_static = 0x0082;
inline constexpr WORD window_list_box = 0x0083;
inline constexpr WORD window_combo_box = 0x0085;
inline constexpr DWORD static_id = 0xffffffff;

class DialogTemplate {
public:
    void add_item(WORD window_class, DWORD style, WORD x, WORD y, WORD width, WORD height, DWORD id, PCWSTR text);
    [[nodiscard]] const DLGTEMPLATE* finish(PCWSTR caption, WORD width, WORD height);

private:
    void write_word(WORD word);
    void write_dword(DWORD value);
    void write_rect(WORD x, WORD y, WORD width, WORD height);
    void write_text(std::wstring_view text);
    void align_to_dword();

    std::vector<WORD> words_;
    WORD count_{};
};

[[nodiscard]] std::expected<INT_PTR, DWORD> run_modal_dialog(HWND owner, const DLGTEMPLATE* dialog,
    DLGPROC procedure, LPARAM state, std::optional<platform::Appearance> appearance = std::nullopt) noexcept;

} // namespace settings_detail

} // namespace easymarkdown::app
