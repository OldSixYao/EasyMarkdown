#include "reader/remote_image.h"
#include "reader/remote_image_text.h"

#include <windows.h>

#include <string>

namespace easymarkdown::reader {
namespace {

using ImageBytes = std::vector<std::uint8_t>;
using image_reference::equal_case_insensitive;

constexpr char data_separator = ',';
constexpr std::size_t data_scheme_length = 5;

int hex_value(unsigned char value) noexcept {
    if (value >= '0' && value <= '9') {
        return value - '0';
    }
    if ((value | 0x20) >= 'a' && (value | 0x20) <= 'f') {
        return (value | 0x20) - 'a' + 10;
    }
    return -1;
}

std::optional<ImageBytes> unescape_payload(std::string_view payload) {
    ImageBytes bytes;
    bytes.reserve(payload.size());
    for (std::size_t index = 0; index < payload.size(); ++index) {
        const auto byte = static_cast<unsigned char>(payload[index]);
        if (byte != '%') {
            bytes.push_back(byte);
            continue;
        }
        if (payload.size() - index < 3) {
            return std::nullopt;
        }
        const auto high = hex_value(static_cast<unsigned char>(payload[index + 1]));
        const auto low = hex_value(static_cast<unsigned char>(payload[index + 2]));
        if (high < 0 || low < 0) {
            return std::nullopt;
        }
        bytes.push_back(static_cast<std::uint8_t>((high << 4) | low));
        index += 2;
    }
    return bytes;
}

int base64_value(unsigned char value) noexcept {
    if (value >= 'A' && value <= 'Z') {
        return value - 'A';
    }
    if (value >= 'a' && value <= 'z') {
        return value - 'a' + 26;
    }
    if (value >= '0' && value <= '9') {
        return value - '0' + 52;
    }
    return value == '+' ? 62 : value == '/' ? 63 : -1;
}

std::optional<ImageBytes> unbase64(const ImageBytes& encoded) {
    if (encoded.empty() || encoded.size() % 4 != 0) {
        return std::nullopt;
    }
    ImageBytes decoded;
    decoded.reserve(encoded.size() / 4 * 3);
    for (std::size_t index = 0; index < encoded.size(); index += 4) {
        const bool last = index + 4 == encoded.size();
        const auto a = base64_value(encoded[index]);
        const auto b = base64_value(encoded[index + 1]);
        const auto c = base64_value(encoded[index + 2]);
        const auto d = base64_value(encoded[index + 3]);
        if (a < 0 || b < 0 || (c < 0 && (!last || encoded[index + 2] != '=' || encoded[index + 3] != '=' || (b & 0xf))) ||
            (d < 0 && (!last || encoded[index + 3] != '=' || (c >= 0 && (c & 0x3))))) {
            return std::nullopt;
        }
        decoded.push_back(static_cast<std::uint8_t>((a << 2) | (b >> 4)));
        if (c >= 0) {
            decoded.push_back(static_cast<std::uint8_t>((b << 4) | (c >> 2)));
        }
        if (d >= 0) {
            decoded.push_back(static_cast<std::uint8_t>((c << 6) | d));
        }
    }
    return decoded;
}

bool has_base64_option(std::wstring_view metadata) noexcept {
    for (auto delimiter = metadata.find(L';'); delimiter != metadata.npos; delimiter = metadata.find(L';')) {
        metadata.remove_prefix(delimiter + 1);
        if (equal_case_insensitive(metadata.substr(0, metadata.find(L';')), L"base64")) {
            return true;
        }
    }
    return false;
}

std::optional<std::string> bounded_utf8(std::wstring_view text) {
    const auto size = static_cast<int>(text.size());
    const auto bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), size, nullptr, 0, nullptr, nullptr);
    if (bytes <= 0 || static_cast<std::size_t>(bytes) > maximum_inline_image_url_bytes) {
        return std::nullopt;
    }
    std::string result(static_cast<std::size_t>(bytes), '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), size,
            result.data(), bytes, nullptr, nullptr) != bytes) {
        return std::nullopt;
    }
    return result;
}

} // namespace

bool is_data_image_reference(std::wstring_view reference) noexcept {
    return image_reference::starts_with(reference, L"data:");
}

std::optional<std::vector<std::uint8_t>> decode_data_image(std::wstring_view reference) {
    if (reference.size() > maximum_inline_image_url_bytes || !is_data_image_reference(reference) ||
        reference.find(L'\0') != reference.npos) {
        return std::nullopt;
    }
    const auto comma = reference.find(data_separator);
    if (comma == reference.npos) {
        return std::nullopt;
    }
    const auto metadata = reference.substr(data_scheme_length, comma - data_scheme_length);
    const auto mime = metadata.substr(0, metadata.find(L';'));
    if (!image_reference::is_image_media_type(mime)) {
        return std::nullopt;
    }
    const auto utf8 = bounded_utf8(reference);
    if (!utf8) {
        return std::nullopt;
    }
    const auto payload = std::string_view(*utf8).substr(utf8->find(data_separator) + 1);
    auto bytes = unescape_payload(payload);
    if (!bytes || bytes->empty()) {
        return std::nullopt;
    }
    return has_base64_option(metadata) ? unbase64(*bytes) : std::move(bytes);
}

} // namespace easymarkdown::reader
