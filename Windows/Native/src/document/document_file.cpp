#include "document/document_file.h"
#include "platform/document_storage.h"
#include "platform/localization.h"

#include <Windows.h>

#include <algorithm>
#include <utility>

namespace easymarkdown::document {
namespace {

constexpr std::string_view utf8_marker = "\xef\xbb\xbf";
constexpr std::string_view utf16_le_marker = "\xff\xfe";
constexpr std::string_view utf16_be_marker = "\xfe\xff";
constexpr std::string_view line_breaks = "\r\n";
static_assert(sizeof(wchar_t) == 2);

std::unexpected<FileError> invalid_encoding() {
    return std::unexpected(FileError{FileErrorKind::invalid_text,
        platform::tr(L"文件需要使用有效的 UTF-8 或带字节序标记的 UTF-16 编码。"), std::nullopt});
}

std::unexpected<FileError> null_character() {
    return std::unexpected(FileError{FileErrorKind::invalid_text,
        platform::tr(L"文件包含空字符，无法作为文本编辑。"), std::nullopt});
}

std::unexpected<FileError> too_large() {
    return std::unexpected(FileError{FileErrorKind::too_large,
        platform::tr_format(L"当前版本支持不超过 {0} MiB 的文本文件。", {std::to_wstring(maximum_file_mebibytes)}),
        std::nullopt});
}

std::pair<TextEncoding, std::size_t> detect_encoding(std::string_view bytes) {
    if (bytes.starts_with(utf8_marker)) {
        return {TextEncoding::utf8_bom, utf8_marker.size()};
    }
    if (bytes.starts_with(utf16_le_marker)) {
        return {TextEncoding::utf16_le, utf16_le_marker.size()};
    }
    if (bytes.starts_with(utf16_be_marker)) {
        return {TextEncoding::utf16_be, utf16_be_marker.size()};
    }
    return {TextEncoding::utf8, 0};
}

std::expected<int, FileError> utf16_length(std::string_view text) {
    if (text.empty()) {
        return 0;
    }
    if (text.find('\0') != std::string_view::npos) {
        return null_character();
    }
    const auto units = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
        static_cast<int>(text.size()), nullptr, 0);
    if (units == 0) {
        return invalid_encoding();
    }
    return units;
}

std::expected<std::string, FileError> decode_utf16(std::string_view bytes, bool little_endian) {
    if (bytes.empty()) {
        return std::string{};
    }
    if (bytes.size() % 2 != 0) {
        return invalid_encoding();
    }
    std::wstring units(bytes.size() / 2, L'\0');
    const std::size_t low_byte = little_endian ? 0 : 1;
    for (std::size_t index = 0; index < units.size(); ++index) {
        const auto low = static_cast<unsigned char>(bytes[2 * index + low_byte]);
        const auto high = static_cast<unsigned char>(bytes[2 * index + 1 - low_byte]);
        if (low == 0 && high == 0) {
            return null_character();
        }
        units[index] = static_cast<wchar_t>((high << 8) | low);
    }
    const auto unit_count = static_cast<int>(units.size());
    const auto length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, units.data(), unit_count,
        nullptr, 0, nullptr, nullptr);
    if (length == 0) {
        return invalid_encoding();
    }
    std::string text(static_cast<std::size_t>(length), '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, units.data(), unit_count,
            text.data(), length, nullptr, nullptr) != length) {
        return invalid_encoding();
    }
    return text;
}

std::pair<LineEnding, std::size_t> line_ending_at(std::string_view text, std::size_t position) {
    if (text[position] == '\n') {
        return {LineEnding::lf, 1};
    }
    if (position + 1 < text.size() && text[position + 1] == '\n') {
        return {LineEnding::crlf, 2};
    }
    return {LineEnding::cr, 1};
}

std::optional<LineEnding> consistent_line_ending(std::string_view text) {
    std::optional<LineEnding> first;
    auto position = text.find_first_of(line_breaks);
    while (position != std::string_view::npos) {
        const auto [ending, length] = line_ending_at(text, position);
        if (first && first != ending) {
            return std::nullopt;
        }
        first = ending;
        position = text.find_first_of(line_breaks, position + length);
    }
    return first;
}

std::string_view line_ending_bytes(LineEnding ending) {
    switch (ending) {
    case LineEnding::crlf: return "\r\n";
    case LineEnding::cr: return "\r";
    default: return "\n";
    }
}

std::expected<std::string, FileError> rewrite_line_endings(std::string_view text,
    LineEnding ending, std::size_t limit) {
    const auto replacement = line_ending_bytes(ending);
    std::string result;
    result.reserve(std::min(text.size(), limit));
    std::size_t start = 0;
    while (start < text.size()) {
        const auto next = text.find_first_of(line_breaks, start);
        const auto fragment = text.substr(start, next == std::string_view::npos ? next : next - start);
        if (fragment.size() > limit - result.size()) {
            return too_large();
        }
        result.append(fragment);
        if (next == std::string_view::npos) {
            break;
        }
        if (replacement.size() > limit - result.size()) {
            return too_large();
        }
        result.append(replacement);
        start = next + line_ending_at(text, next).second;
    }
    return result;
}

std::expected<std::string, FileError> encode_utf16(std::string_view text, int length, bool little_endian) {
    const auto marker = little_endian ? utf16_le_marker : utf16_be_marker;
    const auto output_size = marker.size() + static_cast<std::size_t>(length) * 2;
    if (output_size > maximum_file_bytes) {
        return too_large();
    }
    std::wstring units(static_cast<std::size_t>(length), L'\0');
    if (length != 0 && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
            static_cast<int>(text.size()), units.data(), length) != length) {
        return invalid_encoding();
    }
    std::string bytes(output_size, '\0');
    bytes.replace(0, marker.size(), marker);
    const std::size_t low_byte = little_endian ? 0 : 1;
    for (std::size_t index = 0; index < units.size(); ++index) {
        const auto start = marker.size() + 2 * index;
        bytes[start + low_byte] = static_cast<char>(units[index] & 0xff);
        bytes[start + 1 - low_byte] = static_cast<char>(units[index] >> 8);
    }
    return bytes;
}

}

std::expected<DocumentSnapshot, FileError> read_file(const std::filesystem::path& path) {
    auto file = platform::read_document_bytes(path);
    if (!file) {
        return std::unexpected(std::move(file.error()));
    }
    const auto [encoding, marker_length] = detect_encoding(file->bytes);
    const auto payload = std::string_view(file->bytes).substr(marker_length);
    if (encoding == TextEncoding::utf16_le || encoding == TextEncoding::utf16_be) {
        auto text = decode_utf16(payload, encoding == TextEncoding::utf16_le);
        if (!text) {
            return std::unexpected(std::move(text.error()));
        }
        const auto ending = consistent_line_ending(*text);
        return DocumentSnapshot{std::move(*text), {encoding, ending}, file->version};
    }
    if (auto valid = utf16_length(payload); !valid) {
        return std::unexpected(std::move(valid.error()));
    }
    const auto ending = consistent_line_ending(payload);
    file->bytes.erase(0, marker_length);
    return DocumentSnapshot{std::move(file->bytes), {encoding, ending}, file->version};
}

std::expected<std::optional<FileVersion>, FileError> read_version(const std::filesystem::path& path) {
    return platform::read_document_version(path);
}

std::expected<SaveResult, FileError> save_file(const std::filesystem::path& path, std::string_view text,
    DocumentFormat format, std::optional<FileVersion> expected_version) {
    // Converting CRLF to a single code unit can halve the input even before encoding.
    if (text.size() > maximum_file_bytes * 2) {
        return too_large();
    }
    const bool utf16 = format.encoding == TextEncoding::utf16_le || format.encoding == TextEncoding::utf16_be;
    const auto limit = utf16 ? maximum_file_bytes / 2 * 3 : maximum_file_bytes;
    std::string normalized;
    if (format.line_ending && text.find_first_of(line_breaks) != std::string_view::npos
        && consistent_line_ending(text) != format.line_ending) {
        auto replacement = rewrite_line_endings(text, *format.line_ending, limit);
        if (!replacement) {
            return std::unexpected(std::move(replacement.error()));
        }
        normalized = std::move(*replacement);
        text = normalized;
    }
    if (text.size() > limit) {
        return too_large();
    }
    const auto length = utf16_length(text);
    if (!length) {
        return std::unexpected(length.error());
    }
    if (utf16) {
        const auto bytes = encode_utf16(text, *length, format.encoding == TextEncoding::utf16_le);
        if (!bytes) {
            return std::unexpected(bytes.error());
        }
        return platform::save_document_bytes(path, *bytes, expected_version);
    }
    if (format.encoding == TextEncoding::utf8_bom) {
        if (text.size() > maximum_file_bytes - utf8_marker.size()) {
            return too_large();
        }
        std::string bytes(utf8_marker);
        bytes.append(text);
        return platform::save_document_bytes(path, bytes, expected_version);
    }
    return platform::save_document_bytes(path, text, expected_version);
}

}
