#pragma once

#include <initializer_list>
#include <string>
#include <string_view>

namespace easymarkdown::platform {

enum class AppLanguage;

// Resolve the system preference before setting the language for a new process.
void set_ui_language(AppLanguage resolved) noexcept;

// The pointer overload preserves the original null-terminated string on a lookup miss.
[[nodiscard]] const wchar_t* tr(const wchar_t* source) noexcept;
[[nodiscard]] std::wstring_view tr(std::wstring_view source) noexcept;

// Translated templates support positional {0} through {9} fields.
[[nodiscard]] std::wstring tr_format(std::wstring_view source, std::initializer_list<std::wstring_view> values);

} // namespace easymarkdown::platform
