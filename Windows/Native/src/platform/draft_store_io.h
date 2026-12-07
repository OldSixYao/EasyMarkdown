#pragma once

#include "document/document_file.h"

#include <windows.h>

#include <memory>
#include <span>

namespace easymarkdown::platform::workspace_storage {

namespace fs = std::filesystem;

template <typename T>
using Result = std::expected<T, document::FileError>;

struct CloseHandleDeleter {
    void operator()(HANDLE handle) const noexcept;
};

using OwnedHandle = std::unique_ptr<void, CloseHandleDeleter>;

inline constexpr std::size_t maximum_path_bytes = 32'768 * 3;

[[nodiscard]] std::unexpected<document::FileError> failure(document::FileErrorKind kind, PCWSTR message);
[[nodiscard]] Result<fs::path> normalized_document_path(const fs::path& path);
[[nodiscard]] Result<std::string> path_key(const fs::path& normalized_path);
[[nodiscard]] Result<std::string> encode_utf8(std::wstring_view text);
[[nodiscard]] Result<std::wstring> decode_utf8(std::string_view text);
[[nodiscard]] bool valid_utf8(std::string_view text) noexcept;

[[nodiscard]] Result<OwnedHandle> lock(const fs::path& directory, PCWSTR filename);
[[nodiscard]] Result<std::optional<std::string>> read_file(const fs::path& path, std::size_t limit,
    std::optional<std::size_t> prefix = std::nullopt);
[[nodiscard]] Result<void> write_atomic(const fs::path& target, PCWSTR pending_name,
    std::span<const std::string_view> parts);
[[nodiscard]] Result<bool> remove_file(const fs::path& path);

} // namespace easymarkdown::platform::workspace_storage
