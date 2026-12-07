#include "platform/update_feed.h"

#include <Windows.h>
#include <bcrypt.h>
#include <objbase.h>

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <memory>
#include <source_location>
#include <stdexcept>
#include <utility>

namespace {

namespace updates = easymarkdown::platform::updates;
namespace fs = std::filesystem;

constexpr std::string_view header = "EasyMarkdown-Windows-Update-v1\n";
constexpr std::string_view notes_header = "EasyMarkdown-Windows-Notes-v1\n";
constexpr std::string_view sample_hash = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
constexpr updates::UpdateTarget windows_10{{0, 1, 46, 47}, updates::Architecture::x64, {10, 0, 19045}};

void require(bool condition, const std::source_location& where = std::source_location::current()) {
    if (!condition) {
        throw std::runtime_error(std::string(where.file_name()) + ':' + std::to_string(where.line()));
    }
}

struct CloseAlgorithm {
    void operator()(BCRYPT_ALG_HANDLE handle) const noexcept { BCryptCloseAlgorithmProvider(handle, 0); }
};

struct DestroyKey {
    void operator()(BCRYPT_KEY_HANDLE key) const noexcept { BCryptDestroyKey(key); }
};

class Signer {
public:
    Signer() {
        BCRYPT_ALG_HANDLE algorithm{};
        require(BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0)));
        algorithm_.reset(algorithm);
        BCRYPT_KEY_HANDLE key{};
        require(BCRYPT_SUCCESS(BCryptGenerateKeyPair(algorithm_.get(), &key, 256, 0)));
        key_.reset(key);
        require(BCRYPT_SUCCESS(BCryptFinalizeKeyPair(key_.get(), 0)));
    }

    [[nodiscard]] updates::P256PublicKey public_key() const {
        updates::P256PublicKey key{};
        std::array<unsigned char, sizeof(BCRYPT_ECCKEY_BLOB) + key.size()> blob{};
        ULONG written{};
        require(BCRYPT_SUCCESS(BCryptExportKey(key_.get(), nullptr, BCRYPT_ECCPUBLIC_BLOB,
            blob.data(), static_cast<ULONG>(blob.size()), &written, 0)));
        require(written == blob.size());
        std::copy_n(blob.begin() + sizeof(BCRYPT_ECCKEY_BLOB), key.size(), key.begin());
        return key;
    }

    [[nodiscard]] std::string envelope(std::string payload) const {
        std::array<unsigned char, 32> digest{};
        require(BCRYPT_SUCCESS(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
            reinterpret_cast<unsigned char*>(payload.data()), static_cast<ULONG>(payload.size()),
            digest.data(), static_cast<ULONG>(digest.size()))));
        std::array<unsigned char, 64> signature{};
        ULONG written{};
        require(BCRYPT_SUCCESS(BCryptSignHash(key_.get(), nullptr, digest.data(), static_cast<ULONG>(digest.size()),
            signature.data(), static_cast<ULONG>(signature.size()), &written, 0)));
        require(written == signature.size());
        payload.append("signature\t");
        for (const auto byte : signature) {
            static constexpr std::string_view hex = "0123456789abcdef";
            payload.push_back(hex[byte >> 4]);
            payload.push_back(hex[byte & 0x0f]);
        }
        payload.push_back('\n');
        return payload;
    }

private:
    std::unique_ptr<void, CloseAlgorithm> algorithm_;
    std::unique_ptr<void, DestroyKey> key_;
};

class PackageFixture {
public:
    PackageFixture() {
        GUID token{};
        wchar_t name[39]{};
        require(SUCCEEDED(CoCreateGuid(&token)));
        require(StringFromGUID2(token, name, static_cast<int>(std::size(name))) != 0);
        directory = fs::temp_directory_path() / (std::wstring(L"easymarkdown-update-") + name);
        require(fs::create_directory(directory));
    }

    ~PackageFixture() {
        std::error_code error;
        fs::remove(link(), error);
        fs::remove(file(), error);
        fs::remove(directory, error);
    }

    PackageFixture(const PackageFixture&) = delete;
    PackageFixture& operator=(const PackageFixture&) = delete;

    [[nodiscard]] fs::path file() const { return directory / L"待验证.zip"; }
    [[nodiscard]] fs::path link() const { return directory / L"重解析.zip"; }

    void write(std::string_view bytes) const {
        std::ofstream file_stream(file(), std::ios::binary | std::ios::trunc);
        file_stream.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        file_stream.close();
        require(file_stream.good());
    }

    fs::path directory;
};

[[nodiscard]] std::string row(std::string_view fields = "0.1.47\t48\tx64\t10.0.19045\t3\t") {
    return std::string(fields) + std::string(sample_hash) + '\n';
}

[[nodiscard]] std::string note_payload(std::string_view body,
    std::string_view identity = "0.1.47\t48\tx64\t", std::string_view digest = sample_hash) {
    return std::string(notes_header).append(identity).append(digest).append("\n").append(body);
}

void release_notes_require_the_verified_release_identity() {
    const Signer signer;
    const auto key = signer.public_key();
    const auto update = updates::check_update(updates::feed_url, signer.envelope(std::string(header) + row()), key, windows_10);
    require(update && *update);
    const auto& release = **update;
    require(updates::release_notes_url(release) ==
        "https://github.com/OldSixYao/EasyMarkdown/releases/download/v0.1.47/EasyMarkdown-0.1.47-windows-x64-notes-v1.txt");
    const std::string_view body = "修复中文输入 👩‍💻。\n<正文按纯文本显示>\n";
    const auto signed_notes = signer.envelope(note_payload(body));
    const auto notes = updates::verify_release_notes(release, signed_notes, key);
    require(notes && *notes == L"修复中文输入 👩‍💻。\n<正文按纯文本显示>");

    for (const auto* identity : {"0.1.48\t48\tx64\t", "0.1.47\t49\tx64\t", "0.1.47\t48\tarm64\t"}) {
        require(!updates::verify_release_notes(release, signer.envelope(note_payload(body, identity)), key));
    }
    require(!updates::verify_release_notes(release, signer.envelope(note_payload(body, "0.1.47\t48\tx64\t",
        std::string(sample_hash.size(), 'a'))), key));
    const Signer foreign;
    require(!updates::verify_release_notes(release, signed_notes, foreign.public_key()));
    auto tampered = signed_notes;
    tampered[tampered.find('<')] = '!';
    require(!updates::verify_release_notes(release, tampered, key));
}

void signed_release_notes_reject_malformed_or_excessive_text() {
    const Signer signer;
    const auto key = signer.public_key();
    const auto update = updates::check_update(updates::feed_url, signer.envelope(std::string(header) + row()), key, windows_10);
    require(update && *update);
    const std::string_view invalid[] = {
        "", "\n", " \n", "line without terminator", "first\r\n", "old\tnew\n", "text\x1b\n", "text\x7f\n",
        std::string_view("text\0more\n", 10), "bad\xffutf8\n", "bidi\u202eoverride\n", "invisible\u0085noise\n",
        "very\u2028long\n", "unexpected BOM\ufeffhere\n",
    };
    for (const auto body : invalid) {
        require(!updates::verify_release_notes(**update, signer.envelope(note_payload(body)), key));
    }
    std::string lines;
    for (std::size_t i = 0; i <= updates::maximum_release_note_lines; ++i) {
        lines.append("paragraph\n");
    }
    require(!updates::verify_release_notes(**update, signer.envelope(note_payload(lines)), key));
    std::string long_line(updates::maximum_release_note_line_units + 1, 'a');
    long_line.push_back('\n');
    require(!updates::verify_release_notes(**update, signer.envelope(note_payload(long_line)), key));
    const std::string huge(updates::maximum_release_notes_bytes + 1, 'h');
    require(!updates::verify_release_notes(**update, signer.envelope(note_payload(huge + '\n')), key));
}

void version_fields_are_bounded_and_canonical() {
    require(updates::parse_version("0.1.47", "48") == updates::Version{0, 1, 47, 48});
    require(updates::parse_version("65535.0.65535", "65535") == updates::Version{65535, 0, 65535, 65535});
    require(!updates::parse_version("v0.1.47", "48"));
    require(!updates::parse_version("0.1.47.0", "48"));
    require(!updates::parse_version("0.1", "48"));
    require(!updates::parse_version("0..47", "48"));
    require(!updates::parse_version("0.1.47", "+48"));
    require(!updates::parse_version("00.1.47", "48"));
    require(!updates::parse_version("0.1.47", "0"));
    require(!updates::parse_version("0.1.47", "65536"));
}

void selects_latest_compatible_signed_update() {
    const Signer signer;
    const auto payload = std::string(header) + row("0.2.0\t50\tx64\t10.0.22621\t3\t") + row()
        + row("0.1.49\t49\tarm64\t10.0.19045\t3\t");
    const auto envelope = signer.envelope(payload);
    const auto trusted_key = signer.public_key();
    const auto selected = updates::check_update(updates::feed_url, envelope, trusted_key, windows_10);
    require(selected && *selected);
    require((*selected)->version() == updates::Version{0, 1, 47, 48});
    require((*selected)->minimum_system() == windows_10.system);
    require((*selected)->package_bytes() == 3);
    require((*selected)->package_url() ==
        "https://github.com/OldSixYao/EasyMarkdown/releases/download/v0.1.47/EasyMarkdown-0.1.47-windows-x64.zip");

    const updates::UpdateTarget windows_11{windows_10.installed, updates::Architecture::x64, {10, 0, 22621}};
    const auto newer = updates::check_update(updates::feed_url, envelope, trusted_key, windows_11);
    require(newer && *newer && (*newer)->version().build == 50);
    const updates::UpdateTarget arm{windows_10.installed, updates::Architecture::arm64, windows_10.system};
    const auto native_arm = updates::check_update(updates::feed_url, envelope, trusted_key, arm);
    require(native_arm && *native_arm && (*native_arm)->architecture() == updates::Architecture::arm64);
}

void verifies_canonical_signature_from_dotnet() {
    // The .NET ECDsa signer used an ephemeral test key; only its public coordinates remain.
    constexpr updates::P256PublicKey public_key{
        0xd8, 0x06, 0xc5, 0x53, 0x31, 0xbf, 0x6c, 0x9b, 0x80, 0xa6, 0x21, 0x4b, 0x84, 0x1b, 0x92, 0x86,
        0x14, 0x2e, 0x4b, 0x52, 0xd2, 0xf8, 0x48, 0x51, 0xa3, 0xc0, 0x8d, 0x71, 0xa3, 0x76, 0x64, 0x35,
        0xaf, 0x50, 0xca, 0x53, 0xfe, 0xa1, 0x59, 0x05, 0x7b, 0x76, 0x06, 0x82, 0x8d, 0xbb, 0x87, 0x9c,
        0x42, 0xce, 0x3b, 0xbc, 0x97, 0x2a, 0xf2, 0xe8, 0x18, 0xec, 0xab, 0xfa, 0xc0, 0xcc, 0x2b, 0xa4,
    };
    constexpr std::string_view signature = "signature\t"
        "17e0ca76e76f934169dd795c80df06220506f3a4cddb0ac0c19fe855867fa64d4d"
        "715662ddd1183d7a1075964bb0fcb8ed7243b765fe4846e1b76b8c5027deb0\n";
    const auto envelope = (std::string(header) + row()).append(signature);
    const auto result = updates::check_update(updates::feed_url, envelope, public_key, windows_10);
    require(result && *result && (*result)->version().build == 48);
}

void rejects_unexpected_origins_and_untrusted_content() {
    const Signer signer;
    const Signer foreign_signer;
    const auto envelope = signer.envelope(std::string(header) + row());
    for (const std::string_view url : {
        "http://raw.githubusercontent.com/OldSixYao/EasyMarkdown/main/updates/windows-v1.txt",
        "https://raw.githubusercontent.com.example/OldSixYao/EasyMarkdown/main/updates/windows-v1.txt",
        "https://raw.githubusercontent.com@elsewhere.example/windows-v1.txt",
        "https://raw.githubusercontent.com/OldSixYao/EasyMarkdown/main/updates/windows-v1.txt?variant=1",
    }) {
        const auto result = updates::check_update(url, envelope, signer.public_key(), windows_10);
        require(!result && result.error() == updates::UpdateError::unexpected_source);
    }
    const auto wrong_key = updates::check_update(updates::feed_url, envelope, foreign_signer.public_key(), windows_10);
    require(!wrong_key && wrong_key.error() == updates::UpdateError::invalid_signature);

    auto edited = envelope;
    edited[header.size() + 5] = '8';
    const auto modified = updates::check_update(updates::feed_url, edited, signer.public_key(), windows_10);
    require(!modified && modified.error() == updates::UpdateError::invalid_signature);
    edited = envelope;
    edited[edited.size() - 2] = edited[edited.size() - 2] == '0' ? '1' : '0';
    const auto corrupt_signature = updates::check_update(updates::feed_url, edited, signer.public_key(), windows_10);
    require(!corrupt_signature && corrupt_signature.error() == updates::UpdateError::invalid_signature);
}

void authenticated_malformed_rows_are_rejected() {
    const Signer signer;
    const auto trusted_key = signer.public_key();
    const std::string invalid_payloads[] = {
        "EasyMarkdown-Windows-Update-v0\n" + row(),
        std::string(header) + row("0.1.47\t48\ti686\t10.0.19045\t3\t"),
        std::string(header) + row("0.1.47\t48\tx64\t10.0.19044\t3\t"),
        std::string(header) + row("0.1.47\t48\tx64\t10.0.19045\t0\t"),
        std::string(header) + row("0.1.47\t48\tx64\t10.0.19045\t67108865\t"),
        std::string(header) + row("0.1.47\t48\tx64\t10.0.19045\t3\t") + "https://extra.example/update.zip\n",
        std::string(header) + row() + row("0.2.0\t48\tx64\t10.0.19045\t3\t"),
        std::string(header) + row() + row("0.1.47\t49\tx64\t10.0.19045\t3\t"),
        std::string(header) + row().substr(0, row().size() - 3) + "\n",
        std::string(header) + row() + "\n",
    };
    for (const auto& payload : invalid_payloads) {
        const auto result = updates::check_update(updates::feed_url, signer.envelope(payload), trusted_key, windows_10);
        require(!result && result.error() == updates::UpdateError::malformed_feed);
    }
    std::string huge(64 * 1024 + 1, 'x');
    const auto result = updates::check_update(updates::feed_url, huge, trusted_key, windows_10);
    require(!result && result.error() == updates::UpdateError::malformed_feed);
}

void skips_installed_older_and_ineligible_releases() {
    const Signer signer;
    const auto trusted_key = signer.public_key();
    const auto payload = std::string(header) + row("0.1.46\t47\tx64\t10.0.19045\t3\t")
        + row("0.1.47\t45\tx64\t10.0.19045\t3\t") + row("0.1.45\t48\tx64\t10.0.19045\t3\t")
        + row("0.2.0\t50\tx64\t10.0.22621\t3\t") + row("0.2.0\t50\tarm64\t10.0.19045\t3\t");
    const auto result = updates::check_update(updates::feed_url, signer.envelope(payload), trusted_key, windows_10);
    require(result && !*result);
    const auto empty = updates::check_update(updates::feed_url, signer.envelope(std::string(header)), trusted_key, windows_10);
    require(empty && !*empty);
}

void checks_real_package_bytes_and_rejects_reparse_points() {
    const Signer signer;
    const auto update = updates::check_update(updates::feed_url, signer.envelope(std::string(header) + row()),
        signer.public_key(), windows_10);
    require(update && *update);
    const PackageFixture fixture;
    const auto missing = updates::verify_package(**update, fixture.file());
    require(!missing && missing.error() == updates::UpdateError::package_unavailable);
    const auto directory = updates::verify_package(**update, fixture.directory);
    require(!directory && directory.error() == updates::UpdateError::package_unavailable);

    fixture.write("ab");
    const auto short_file = updates::verify_package(**update, fixture.file());
    require(!short_file && short_file.error() == updates::UpdateError::package_length_mismatch);
    fixture.write("abcd");
    const auto long_file = updates::verify_package(**update, fixture.file());
    require(!long_file && long_file.error() == updates::UpdateError::package_length_mismatch);
    fixture.write("abd");
    const auto wrong_bytes = updates::verify_package(**update, fixture.file());
    require(!wrong_bytes && wrong_bytes.error() == updates::UpdateError::package_digest_mismatch);
    fixture.write("abc");
    require(updates::verify_package(**update, fixture.file()).has_value());

    if (CreateSymbolicLinkW(fixture.link().c_str(), fixture.file().c_str(), SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE)
        || CreateSymbolicLinkW(fixture.link().c_str(), fixture.file().c_str(), 0)) {
        const auto reparse_point = updates::verify_package(**update, fixture.link());
        require(!reparse_point && reparse_point.error() == updates::UpdateError::package_unavailable);
    } else {
        require(GetLastError() == ERROR_PRIVILEGE_NOT_HELD || GetLastError() == ERROR_NOT_SUPPORTED);
        std::cout << "SKIP package symlink (unavailable)\n";
    }
}

void keeps_package_locked_while_reading_verified_bytes() {
    const Signer signer;
    const auto update = updates::check_update(updates::feed_url, signer.envelope(std::string(header) + row()),
        signer.public_key(), windows_10);
    require(update && *update);
    const PackageFixture fixture;
    fixture.write("abc");
    {
        auto opened = updates::open_verified_package(**update, fixture.file());
        require(opened && opened->size() == 3);
        auto package = std::move(*opened);
        require(opened->size() == 0);
        std::array<std::byte, 4> bytes{};
        require(!opened->read_at(0, bytes));
        require(package.read_at(1, bytes) == 2);
        require(bytes[0] == std::byte{'b'} && bytes[1] == std::byte{'c'});
        require(package.read_at(0, std::span(bytes).first(1)) == 1 && bytes[0] == std::byte{'a'});
        require(package.read_at(3, bytes) == 0);
        require(!package.read_at(4, bytes));

        const HANDLE writer = CreateFileW(fixture.file().c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        const DWORD write_error = GetLastError();
        if (writer != INVALID_HANDLE_VALUE) {
            CloseHandle(writer);
        }
        require(writer == INVALID_HANDLE_VALUE && write_error == ERROR_SHARING_VIOLATION);
        require(!MoveFileExW(fixture.file().c_str(), fixture.link().c_str(), 0) && GetLastError() == ERROR_SHARING_VIOLATION);
    }
    fixture.write("modified after closing");
}

void verifies_packages_across_hash_buffer_boundaries() {
    const Signer signer;
    constexpr std::string_view release = "0.1.47\t48\tx64\t10.0.19045\t90000\t"
        "baffd6ff12cb483fa62ad6751fc1108e8587bb00bd743115b508c03f583199d1\n";
    const auto update = updates::check_update(updates::feed_url, signer.envelope(std::string(header).append(release)),
        signer.public_key(), windows_10);
    require(update && *update);
    const PackageFixture fixture;
    std::string bytes(90'000, 'e');
    fixture.write(bytes);
    require(updates::verify_package(**update, fixture.file()).has_value());
    bytes.back() = 'x';
    fixture.write(bytes);
    const auto corrupt = updates::verify_package(**update, fixture.file());
    require(!corrupt && corrupt.error() == updates::UpdateError::package_digest_mismatch);
}

}

int main() {
    const struct Test {
        std::string_view name;
        void (*run)();
    } tests[] = {
        {"version fields", version_fields_are_bounded_and_canonical},
        {"signed compatible update", selects_latest_compatible_signed_update},
        {"release notes match the verified release", release_notes_require_the_verified_release_identity},
        {"release notes text limits and UTF-8", signed_release_notes_reject_malformed_or_excessive_text},
        {".NET signing interoperability", verifies_canonical_signature_from_dotnet},
        {"source and signature", rejects_unexpected_origins_and_untrusted_content},
        {"strict feed grammar", authenticated_malformed_rows_are_rejected},
        {"installed, old and incompatible versions", skips_installed_older_and_ineligible_releases},
        {"package length, digest and reparse points", checks_real_package_bytes_and_rejects_reparse_points},
        {"verified package handle", keeps_package_locked_while_reading_verified_bytes},
        {"streaming package hash", verifies_packages_across_hash_buffer_boundaries},
    };
    int failures{};
    for (const auto& test : tests) {
        try {
            test.run();
            std::cout << "PASS " << test.name << '\n';
        } catch (const std::exception& error) {
            ++failures;
            std::cerr << "FAIL " << test.name << ": " << error.what() << '\n';
        }
    }
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
