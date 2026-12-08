#pragma once

#include <expected>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <system_error>

namespace easymarkdown::platform {

enum class Appearance { system, light, dark };
enum class AppLanguage { system, simplified_chinese, traditional_chinese, english };
enum class ReaderWidth : int { full = 0, compact = 660, standard = 780, wide = 980 };

struct Preferences {
    Appearance appearance{Appearance::system};
    AppLanguage language{AppLanguage::system};
    ReaderWidth reader_width{ReaderWidth::standard};
    int reader_font_size{16};
    int editor_font_size{14};
    bool show_line_numbers{true};
    bool document_tabs_enabled{true};
    bool remote_images{false};
    bool automatic_updates{true};
    std::wstring font_family;

    bool operator==(const Preferences&) const = default;
};

inline constexpr int minimum_reader_font_size = 12;
inline constexpr int maximum_reader_font_size = 26;
inline constexpr int minimum_editor_font_size = 11;
inline constexpr int maximum_editor_font_size = 24;

[[nodiscard]] std::filesystem::path preferences_file();
[[nodiscard]] Preferences load_preferences(const std::filesystem::path& file);
[[nodiscard]] std::expected<void, std::error_code> save_preferences(const std::filesystem::path& file,
    const Preferences& preferences);

[[nodiscard]] AppLanguage select_ui_language(AppLanguage preference,
    std::span<const std::wstring_view> system_languages) noexcept;
[[nodiscard]] AppLanguage resolve_app_language(AppLanguage preference) noexcept;
[[nodiscard]] Appearance resolve_appearance(Appearance preference) noexcept;
[[nodiscard]] int reader_width_dips(ReaderWidth width) noexcept;

} // namespace easymarkdown::platform
