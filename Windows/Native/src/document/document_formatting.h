#pragma once

#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace easymarkdown::document {

enum class FormatKind { json, xml };

struct FormatError {
    std::wstring message;
};

[[nodiscard]] std::optional<FormatKind> formatting_kind(const std::filesystem::path& path);
[[nodiscard]] std::expected<std::string, FormatError> format_document(std::string_view source, FormatKind kind);

} // namespace easymarkdown::document
