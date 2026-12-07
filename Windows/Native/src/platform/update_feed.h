#pragma once

#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace easymarkdown::platform::updates {

inline constexpr std::string_view feed_url =
    "https://raw.githubusercontent.com/OldSixYao/EasyMarkdown/main/updates/windows-v1.txt";
inline constexpr std::size_t maximum_feed_bytes = 64 * 1024;
inline constexpr std::uint64_t maximum_package_bytes = 64 * 1024 * 1024;
inline constexpr std::size_t maximum_release_notes_bytes = 4 * 1024;
inline constexpr std::size_t maximum_release_note_lines = 8;
inline constexpr std::size_t maximum_release_note_line_units = 320;

using P256PublicKey = std::array<unsigned char, 64>; // 32-byte big-endian X followed by Y.
using Sha256Digest = std::array<unsigned char, 32>;

enum class Architecture { x64, arm64 };

struct Version {
    std::uint16_t major{}, minor{}, patch{}, build{};
    auto operator<=>(const Version&) const = default;
};

struct WindowsVersion {
    std::uint32_t major{}, minor{}, build{};
    auto operator<=>(const WindowsVersion&) const = default;
};

struct UpdateTarget {
    Version installed;
    Architecture architecture;
    WindowsVersion system;
};

enum class UpdateError {
    unexpected_source, malformed_feed, invalid_signature, cryptography_failed,
    package_unavailable, package_length_mismatch, package_digest_mismatch,
    malformed_notes, notes_release_mismatch,
};

class VerifiedUpdate {
public:
    [[nodiscard]] Version version() const noexcept { return version_; }
    [[nodiscard]] WindowsVersion minimum_system() const noexcept { return minimum_system_; }
    [[nodiscard]] Architecture architecture() const noexcept { return architecture_; }
    [[nodiscard]] std::string_view package_url() const noexcept { return package_url_; }
    [[nodiscard]] std::uint64_t package_bytes() const noexcept { return package_bytes_; }
    [[nodiscard]] const Sha256Digest& package_digest() const noexcept { return package_digest_; }

private:
    VerifiedUpdate(Version version, WindowsVersion minimum_system, Architecture architecture,
        std::string package_url, std::uint64_t package_bytes, Sha256Digest package_digest);

    Version version_;
    WindowsVersion minimum_system_;
    Architecture architecture_;
    std::string package_url_;
    std::uint64_t package_bytes_;
    Sha256Digest package_digest_;

    friend std::expected<std::optional<VerifiedUpdate>, UpdateError> check_update(std::string_view final_url,
        std::string_view envelope, const P256PublicKey& trusted_key, UpdateTarget target);
};

[[nodiscard]] std::optional<Version> parse_version(std::string_view release, std::string_view build) noexcept;

// The signing input is the versioned header and all LF-terminated release rows. Each
// tab-delimited row carries release, build, architecture, minimum Windows, length and SHA-256.
// The envelope appends an LF-terminated "signature\t" line with hex-encoded P-256 r || s.
// The transport supplies the final URL after redirects. The key comes from release configuration.
[[nodiscard]] std::expected<std::optional<VerifiedUpdate>, UpdateError> check_update(std::string_view final_url,
    std::string_view envelope, const P256PublicKey& trusted_key, UpdateTarget target);

// The optional notes are a sibling release asset. Its signed payload is a header,
// a version/build/architecture/SHA-256 row, and LF-terminated UTF-8 plain text.
[[nodiscard]] std::string release_notes_url(const VerifiedUpdate& update);
[[nodiscard]] std::expected<std::wstring, UpdateError> verify_release_notes(const VerifiedUpdate& update,
    std::string_view envelope, const P256PublicKey& trusted_key);

class VerifiedPackage {
public:
    ~VerifiedPackage();
    VerifiedPackage(VerifiedPackage&& other) noexcept;
    VerifiedPackage& operator=(VerifiedPackage&& other) noexcept;
    VerifiedPackage(const VerifiedPackage&) = delete;
    VerifiedPackage& operator=(const VerifiedPackage&) = delete;

    [[nodiscard]] std::uint64_t size() const noexcept { return size_; }
    [[nodiscard]] Architecture architecture() const noexcept { return architecture_; }
    // Read through the authenticated handle. Callers serialize reads on each package.
    [[nodiscard]] std::expected<std::size_t, UpdateError> read_at(std::uint64_t offset, std::span<std::byte> buffer);

private:
    VerifiedPackage(void* handle, const VerifiedUpdate& update) noexcept
        : handle_(handle), size_(update.package_bytes()), architecture_(update.architecture()) {}
    void close() noexcept;

    void* handle_{};
    std::uint64_t size_{};
    Architecture architecture_{};

    friend std::expected<VerifiedPackage, UpdateError> open_verified_package(const VerifiedUpdate& update,
        const std::filesystem::path& path);
};

// Retain a read handle that excludes writes and deletion for the lifetime of the package.
[[nodiscard]] std::expected<VerifiedPackage, UpdateError> open_verified_package(const VerifiedUpdate& update,
    const std::filesystem::path& path);

// Verify an app-owned staged file. An installer must also authenticate any later handle it opens.
[[nodiscard]] std::expected<void, UpdateError> verify_package(const VerifiedUpdate& update,
    const std::filesystem::path& path);

}
