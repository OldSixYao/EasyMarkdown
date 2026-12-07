#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace easymarkdown::reader {

struct DocumentLink {
    std::filesystem::path path;
    std::wstring fragment;
};

[[nodiscard]] bool is_document_link(std::wstring_view target) noexcept;
[[nodiscard]] std::optional<DocumentLink> resolve_document_link(const std::filesystem::path& source,
    std::wstring_view target);

} // namespace easymarkdown::reader
