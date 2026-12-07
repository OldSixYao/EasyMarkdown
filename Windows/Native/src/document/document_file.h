#pragma once

#include <array>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace easymarkdown::document {

inline constexpr std::size_t maximum_file_mebibytes = 24;
inline constexpr std::size_t maximum_file_bytes = maximum_file_mebibytes * 1024 * 1024;

enum class TextEncoding { utf8, utf8_bom, utf16_le, utf16_be };
enum class LineEnding { lf, crlf, cr };

struct DocumentFormat {
    TextEncoding encoding{TextEncoding::utf8};
    std::optional<LineEnding> line_ending;
};

using FileVersion = std::array<unsigned char, 32>;

struct DocumentSnapshot {
    std::string text;
    DocumentFormat format;
    FileVersion version;
};

struct SaveResult {
    FileVersion version;
    std::optional<std::filesystem::path> recovery_path;
};

enum class FileErrorKind { missing, changed, already_exists, too_large, invalid_text, io };

struct FileError {
    FileErrorKind kind;
    std::wstring message;
    std::optional<std::filesystem::path> recovery_path;
};

[[nodiscard]] std::expected<DocumentSnapshot, FileError> read_file(const std::filesystem::path& path);
[[nodiscard]] std::expected<std::optional<FileVersion>, FileError> read_version(const std::filesystem::path& path);
[[nodiscard]] std::expected<SaveResult, FileError> save_file(const std::filesystem::path& path,
    std::string_view text, DocumentFormat format, std::optional<FileVersion> expected_version);

}
