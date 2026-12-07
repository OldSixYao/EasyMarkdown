#include "platform/update_feed.h"
#include "platform/update_feed_crypto.h"

#include <Windows.h>

#include <algorithm>
#include <charconv>
#include <span>
#include <utility>

namespace easymarkdown::platform::updates {
namespace {

constexpr std::string_view version_header = "EasyMarkdown-Windows-Update-v1\n";
constexpr std::string_view release_notes_header = "EasyMarkdown-Windows-Notes-v1\n";
constexpr std::string_view signature_prefix = "signature\t";
constexpr std::string_view release_base = "https://github.com/OldSixYao/EasyMarkdown/releases/download/v";
constexpr std::size_t maximum_entries = 64;
constexpr WindowsVersion windows_10_22h2{10, 0, 19045};

struct FeedEntry {
    Version version;
    WindowsVersion minimum_system;
    Architecture architecture;
    std::string_view release;
    std::string_view architecture_name;
    std::uint64_t package_bytes;
    Sha256Digest package_digest;
};

struct PublishedRelease {
    Architecture architecture;
    std::uint16_t build;
    std::string_view release;
};

template <std::size_t count>
[[nodiscard]] std::optional<std::array<std::string_view, count>> fields(std::string_view text, char separator) noexcept {
    std::array<std::string_view, count> result{};
    for (auto& item : std::span(result).first(count - 1)) {
        const auto split = text.find(separator);
        if (split == std::string_view::npos) {
            return std::nullopt;
        }
        item = text.substr(0, split);
        text.remove_prefix(split + 1);
    }
    if (text.find(separator) != std::string_view::npos) {
        return std::nullopt;
    }
    result.back() = text;
    return result;
}

template <class Number>
[[nodiscard]] std::optional<Number> parse_number(std::string_view text) noexcept {
    if (text.empty() || (text.size() > 1 && text.front() == '0')) {
        return std::nullopt;
    }
    Number value{};
    const auto* const end = text.data() + text.size();
    const auto [next, error] = std::from_chars(text.data(), end, value);
    if (error != std::errc{} || next != end) {
        return std::nullopt;
    }
    return value;
}

template <class Number>
[[nodiscard]] std::optional<std::array<Number, 3>> parse_triplet(std::string_view text) noexcept {
    const auto parts = fields<3>(text, '.');
    if (!parts) {
        return std::nullopt;
    }
    const auto first = parse_number<Number>((*parts)[0]);
    const auto second = parse_number<Number>((*parts)[1]);
    const auto third = parse_number<Number>((*parts)[2]);
    if (!first || !second || !third) {
        return std::nullopt;
    }
    return std::array{*first, *second, *third};
}

template <std::size_t count>
[[nodiscard]] std::optional<std::array<unsigned char, count>> parse_hex(std::string_view text) noexcept {
    constexpr std::string_view digits = "0123456789abcdef";
    if (text.size() != count * 2) {
        return std::nullopt;
    }
    std::array<unsigned char, count> bytes{};
    for (std::size_t index = 0; index < bytes.size(); ++index) {
        const auto high = digits.find(text[index * 2]);
        const auto low = digits.find(text[index * 2 + 1]);
        if (high == std::string_view::npos || low == std::string_view::npos) {
            return std::nullopt;
        }
        bytes[index] = static_cast<unsigned char>(high * 16 + low);
    }
    return bytes;
}

[[nodiscard]] std::optional<Architecture> parse_architecture(std::string_view text) noexcept {
    if (text == "x64") {
        return Architecture::x64;
    }
    if (text == "arm64") {
        return Architecture::arm64;
    }
    return std::nullopt;
}

[[nodiscard]] std::optional<FeedEntry> parse_entry(std::string_view row) noexcept {
    const auto values = fields<6>(row, '\t');
    if (!values) {
        return std::nullopt;
    }
    const auto& [release, build, architecture_name, windows, length, sha256] = *values;
    const auto version = parse_version(release, build);
    const auto architecture = parse_architecture(architecture_name);
    const auto system = parse_triplet<std::uint32_t>(windows);
    const auto package_bytes = parse_number<std::uint64_t>(length);
    const auto package_digest = parse_hex<Sha256Digest{}.size()>(sha256);
    if (!version || !architecture || !system || !package_bytes || !package_digest ||
        *package_bytes == 0 || *package_bytes > maximum_package_bytes) {
        return std::nullopt;
    }
    const auto& [major, minor, windows_build] = *system;
    const WindowsVersion minimum_system{major, minor, windows_build};
    if (minimum_system < windows_10_22h2) {
        return std::nullopt;
    }
    return FeedEntry{*version, minimum_system, *architecture, release, architecture_name, *package_bytes, *package_digest};
}

[[nodiscard]] bool compatible(const FeedEntry& entry, UpdateTarget target) noexcept {
    return entry.architecture == target.architecture && entry.minimum_system <= target.system &&
        entry.version.build > target.installed.build && entry.version > target.installed;
}

[[nodiscard]] std::expected<std::optional<FeedEntry>, UpdateError> select_entry(std::string_view payload,
    UpdateTarget target) {
    if (!payload.starts_with(version_header)) {
        return std::unexpected(UpdateError::malformed_feed);
    }
    payload.remove_prefix(version_header.size());
    std::array<PublishedRelease, maximum_entries> seen{};
    std::size_t count{};
    std::optional<FeedEntry> selected;
    while (!payload.empty()) {
        const auto end = payload.find('\n');
        if (count == maximum_entries || end == std::string_view::npos) {
            return std::unexpected(UpdateError::malformed_feed);
        }
        const auto entry = parse_entry(payload.substr(0, end));
        if (!entry) {
            return std::unexpected(UpdateError::malformed_feed);
        }
        const auto previous = std::span(seen).first(count);
        const auto duplicate = [&entry](const PublishedRelease& other) {
            return entry->architecture == other.architecture &&
                (entry->version.build == other.build || entry->release == other.release);
        };
        if (std::ranges::any_of(previous, duplicate)) {
            return std::unexpected(UpdateError::malformed_feed);
        }
        seen[count++] = {entry->architecture, entry->version.build, entry->release};
        if (compatible(*entry, target) && (!selected || entry->version.build > selected->version.build)) {
            selected = entry;
        }
        payload.remove_prefix(end + 1);
    }
    return selected;
}

[[nodiscard]] std::string package_url(const FeedEntry& entry) {
    std::string url(release_base);
    return url.append(entry.release).append("/EasyMarkdown-").append(entry.release).append("-windows-")
        .append(entry.architecture_name).append(".zip");
}

[[nodiscard]] std::expected<std::string_view, UpdateError> authenticated_payload(std::string_view envelope,
    std::size_t maximum_bytes, UpdateError malformed, const P256PublicKey& trusted_key) {
    if (envelope.size() < 2 || envelope.size() > maximum_bytes || envelope.back() != '\n') {
        return std::unexpected(malformed);
    }
    envelope.remove_suffix(1);
    const auto separator = envelope.rfind('\n');
    if (separator == std::string_view::npos || !envelope.substr(separator + 1).starts_with(signature_prefix)) {
        return std::unexpected(malformed);
    }
    const auto payload = envelope.substr(0, separator + 1);
    const auto signature = parse_hex<detail::P256Signature{}.size()>(envelope.substr(separator + signature_prefix.size() + 1));
    if (!signature) {
        return std::unexpected(UpdateError::invalid_signature);
    }
    if (auto verified = detail::verify_signature(payload, trusted_key, *signature); !verified) {
        return std::unexpected(verified.error());
    }
    return payload;
}

[[nodiscard]] bool valid_note_line(std::wstring_view line) noexcept {
    if (line.empty() || line.size() > maximum_release_note_line_units || line.front() == L' ' || line.back() == L' ') {
        return false;
    }
    static constexpr std::wstring_view unsafe = L"\u061c\u200e\u200f\u2028\u2029\u202a\u202b\u202c\u202d\u202e"
        L"\u2066\u2067\u2068\u2069\ufeff";
    return std::ranges::none_of(line, [](wchar_t unit) {
        return unit < L' ' || (unit >= 0x7f && unit <= 0x9f) || unsafe.find(unit) != unsafe.npos;
    });
}

[[nodiscard]] std::expected<std::wstring, UpdateError> plain_notes(std::string_view text) {
    if (text.size() < 2 || text.back() != '\n') {
        return std::unexpected(UpdateError::malformed_notes);
    }
    text.remove_suffix(1);
    const auto bytes = static_cast<int>(text.size());
    const auto units = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), bytes, nullptr, 0);
    if (units == 0) {
        return std::unexpected(UpdateError::malformed_notes);
    }
    std::wstring message(static_cast<std::size_t>(units), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), bytes, message.data(), units) != units) {
        return std::unexpected(UpdateError::malformed_notes);
    }
    auto remainder = std::wstring_view(message);
    for (std::size_t count = 0; count < maximum_release_note_lines; ++count) {
        const auto end = remainder.find(L'\n');
        if (!valid_note_line(remainder.substr(0, end))) {
            break;
        }
        if (end == remainder.npos) {
            return message;
        }
        remainder.remove_prefix(end + 1);
    }
    return std::unexpected(UpdateError::malformed_notes);
}

}

VerifiedUpdate::VerifiedUpdate(Version version, WindowsVersion minimum_system, Architecture architecture,
    std::string url, std::uint64_t package_bytes, Sha256Digest package_digest)
    : version_(version), minimum_system_(minimum_system), architecture_(architecture), package_url_(std::move(url)),
      package_bytes_(package_bytes), package_digest_(package_digest) {}

std::optional<Version> parse_version(std::string_view release, std::string_view build) noexcept {
    const auto release_fields = parse_triplet<std::uint16_t>(release);
    const auto build_number = parse_number<std::uint16_t>(build);
    if (!release_fields || !build_number || *build_number == 0) {
        return std::nullopt;
    }
    const auto& [major, minor, patch] = *release_fields;
    return Version{major, minor, patch, *build_number};
}

std::expected<std::optional<VerifiedUpdate>, UpdateError> check_update(std::string_view final_url,
    std::string_view envelope, const P256PublicKey& trusted_key, UpdateTarget target) {
    if (final_url != feed_url) {
        return std::unexpected(UpdateError::unexpected_source);
    }
    const auto payload = authenticated_payload(envelope, maximum_feed_bytes, UpdateError::malformed_feed, trusted_key);
    if (!payload) {
        return std::unexpected(payload.error());
    }
    const auto result = select_entry(*payload, target);
    if (!result) {
        return std::unexpected(result.error());
    }
    if (!*result) {
        return std::nullopt;
    }
    const auto& entry = **result;
    return VerifiedUpdate(entry.version, entry.minimum_system, entry.architecture, package_url(entry),
        entry.package_bytes, entry.package_digest);
}

std::string release_notes_url(const VerifiedUpdate& update) {
    constexpr std::string_view extension = ".zip";
    const auto package = update.package_url();
    if (!package.ends_with(extension)) {
        return {};
    }
    return std::string(package.substr(0, package.size() - extension.size())).append("-notes-v1.txt");
}

std::expected<std::wstring, UpdateError> verify_release_notes(const VerifiedUpdate& update,
    std::string_view envelope, const P256PublicKey& trusted_key) {
    const auto payload = authenticated_payload(envelope, maximum_release_notes_bytes, UpdateError::malformed_notes, trusted_key);
    if (!payload) {
        return std::unexpected(payload.error());
    }
    if (!payload->starts_with(release_notes_header)) {
        return std::unexpected(UpdateError::malformed_notes);
    }
    const auto content = payload->substr(release_notes_header.size());
    const auto end = content.find('\n');
    const auto parts = fields<4>(content.substr(0, end), '\t');
    if (end == content.npos || !parts) {
        return std::unexpected(UpdateError::malformed_notes);
    }
    const auto& [release, build, architecture_name, sha256] = *parts;
    const auto version = parse_version(release, build);
    const auto architecture = parse_architecture(architecture_name);
    const auto digest = parse_hex<Sha256Digest{}.size()>(sha256);
    if (!version || !architecture || !digest) {
        return std::unexpected(UpdateError::malformed_notes);
    }
    if (*version != update.version() || *architecture != update.architecture() || *digest != update.package_digest()) {
        return std::unexpected(UpdateError::notes_release_mismatch);
    }
    return plain_notes(content.substr(end + 1));
}

}
