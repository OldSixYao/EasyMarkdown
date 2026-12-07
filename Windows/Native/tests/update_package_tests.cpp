#include "platform/update_package.h"

#include <Windows.h>
#include <bcrypt.h>
#include <objbase.h>

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <source_location>
#include <stdexcept>
#include <vector>

namespace {

namespace updates = easymarkdown::platform::updates;
namespace fs = std::filesystem;

void require(bool condition, const std::source_location& location = std::source_location::current()) {
    if (!condition) {
        throw std::runtime_error(std::string(location.file_name()) + ':' + std::to_string(location.line()));
    }
}

class Fixture {
public:
    Fixture() {
        GUID guid{};
        wchar_t id[39]{};
        require(SUCCEEDED(CoCreateGuid(&guid)) && StringFromGUID2(guid, id, 39) != 0);
        path = fs::temp_directory_path() / (std::wstring(L"easymarkdown-package-test-") + id);
        require(fs::create_directory(path));
    }

    ~Fixture() {
        std::error_code error;
        fs::remove_all(path, error);
    }

    Fixture(const Fixture&) = delete;
    Fixture& operator=(const Fixture&) = delete;

    fs::path path;
};

void write_file(const fs::path& path, std::string_view bytes) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    file.close();
    require(file.good());
}

[[nodiscard]] std::string read_file(const fs::path& path) {
    const auto size = fs::file_size(path);
    std::string bytes(static_cast<std::size_t>(size), '\0');
    std::ifstream file(path, std::ios::binary);
    file.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    require(file.good());
    return bytes;
}

struct CloseAlgorithm {
    void operator()(BCRYPT_ALG_HANDLE handle) const noexcept { BCryptCloseAlgorithmProvider(handle, 0); }
};

struct DestroyKey {
    void operator()(BCRYPT_KEY_HANDLE key) const noexcept { BCryptDestroyKey(key); }
};

[[nodiscard]] updates::Sha256Digest sha256(std::string_view data) {
    updates::Sha256Digest digest{};
    auto* const bytes = reinterpret_cast<unsigned char*>(const_cast<char*>(data.data()));
    require(BCRYPT_SUCCESS(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, bytes,
        static_cast<ULONG>(data.size()), digest.data(), static_cast<ULONG>(digest.size()))));
    return digest;
}

template <std::size_t count>
[[nodiscard]] std::string to_hex(const std::array<unsigned char, count>& data) {
    constexpr std::string_view digits = "0123456789abcdef";
    std::string hex;
    for (const auto byte : data) {
        hex.push_back(digits[byte >> 4]);
        hex.push_back(digits[byte & 15]);
    }
    return hex;
}

[[nodiscard]] updates::VerifiedPackage authenticated_zip(const Fixture& fixture, std::string_view zip) {
    BCRYPT_ALG_HANDLE algorithm_raw{};
    require(BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&algorithm_raw, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0)));
    const std::unique_ptr<void, CloseAlgorithm> algorithm(algorithm_raw);
    BCRYPT_KEY_HANDLE key_raw{};
    require(BCRYPT_SUCCESS(BCryptGenerateKeyPair(algorithm.get(), &key_raw, 256, 0)));
    const std::unique_ptr<void, DestroyKey> key(key_raw);
    require(BCRYPT_SUCCESS(BCryptFinalizeKeyPair(key.get(), 0)));

    updates::P256PublicKey public_key{};
    std::array<unsigned char, sizeof(BCRYPT_ECCKEY_BLOB) + public_key.size()> blob{};
    ULONG written{};
    require(BCRYPT_SUCCESS(BCryptExportKey(key.get(), nullptr, BCRYPT_ECCPUBLIC_BLOB,
        blob.data(), static_cast<ULONG>(blob.size()), &written, 0)) && written == blob.size());
    std::copy_n(blob.begin() + sizeof(BCRYPT_ECCKEY_BLOB), public_key.size(), public_key.begin());

    auto feed = "EasyMarkdown-Windows-Update-v1\n0.1.47\t48\tx64\t10.0.19045\t"
        + std::to_string(zip.size()) + '\t' + to_hex(sha256(zip)) + '\n';
    auto digest = sha256(feed);
    std::array<unsigned char, 64> signature{};
    require(BCRYPT_SUCCESS(BCryptSignHash(key.get(), nullptr, digest.data(), static_cast<ULONG>(digest.size()),
        signature.data(), static_cast<ULONG>(signature.size()), &written, 0)) && written == signature.size());
    feed.append("signature\t").append(to_hex(signature)).append("\n");
    const auto update = updates::check_update(updates::feed_url, feed, public_key,
        {{0, 1, 46, 47}, updates::Architecture::x64, {10, 0, 19045}});
    require(update && *update);
    const auto package_path = fixture.path / L"package.zip";
    write_file(package_path, zip);
    auto package = updates::open_verified_package(**update, package_path);
    require(package.has_value());
    return std::move(*package);
}

struct ArchiveEntry {
    std::string name;
    std::string bytes;
    std::uint32_t external_attributes{};
    std::uint16_t compression{};
    bool invalid_crc{};
    std::string encoded;
    std::optional<std::uint32_t> advertised_size;

    [[nodiscard]] std::string_view payload() const noexcept { return encoded.empty() ? bytes : encoded; }
};

void append_number(std::string& bytes, std::uint32_t value, unsigned width = 2) {
    for (unsigned index = 0; index < width; ++index) {
        bytes.push_back(static_cast<char>((value >> (8 * index)) & 0xff));
    }
}

[[nodiscard]] std::uint32_t checksum(std::string_view bytes) {
    std::uint32_t crc = 0xffffffffu;
    for (const auto byte : bytes) {
        crc ^= static_cast<unsigned char>(byte);
        for (unsigned bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0);
        }
    }
    return ~crc;
}

void append_fields(std::string& record, const ArchiveEntry& item) {
    append_number(record, 20); // Extraction version.
    append_number(record, 0); // General-purpose flags.
    append_number(record, item.compression);
    record.append(4, '\0'); // Date and time.
    append_number(record, checksum(item.bytes) ^ static_cast<std::uint32_t>(item.invalid_crc), 4);
    append_number(record, static_cast<std::uint32_t>(item.payload().size()), 4);
    append_number(record, item.advertised_size.value_or(static_cast<std::uint32_t>(item.bytes.size())), 4);
    append_number(record, static_cast<std::uint32_t>(item.name.size()));
    append_number(record, 0); // Extra field length.
}

[[nodiscard]] std::string archive_bytes(const std::vector<ArchiveEntry>& entries) {
    std::string local;
    std::string central;
    for (const auto& item : entries) {
        const auto offset = static_cast<std::uint32_t>(local.size());
        append_number(local, 0x04034b50, 4);
        append_fields(local, item);
        local.append(item.name).append(item.payload());

        append_number(central, 0x02014b50, 4);
        append_number(central, 0x0314); // Unix creator.
        append_fields(central, item);
        central.append(6, '\0'); // Comment length, starting disk and internal attributes.
        append_number(central, item.external_attributes, 4);
        append_number(central, offset, 4);
        central.append(item.name);
    }
    const auto entries_count = static_cast<std::uint32_t>(entries.size());
    std::string end;
    append_number(end, 0x06054b50, 4);
    end.append(4, '\0'); // Disk and central-directory disk.
    append_number(end, entries_count);
    append_number(end, entries_count);
    append_number(end, static_cast<std::uint32_t>(central.size()), 4);
    append_number(end, static_cast<std::uint32_t>(local.size()), 4);
    append_number(end, 0); // Archive comment length.
    return local.append(central).append(end);
}

[[nodiscard]] std::string executable(std::uint16_t machine = IMAGE_FILE_MACHINE_AMD64) {
    std::string bytes = "MZ";
    bytes.resize(0x3c, '\0');
    append_number(bytes, 0x80, 4);
    bytes.resize(0x80, '\0');
    append_number(bytes, 0x00004550, 4);
    append_number(bytes, machine);
    append_number(bytes, 1); // One section.
    bytes.append(12, '\0');
    append_number(bytes, 240); // Optional header size.
    append_number(bytes, IMAGE_FILE_EXECUTABLE_IMAGE);
    append_number(bytes, IMAGE_NT_OPTIONAL_HDR64_MAGIC);
    bytes.append(66, '\0');
    append_number(bytes, IMAGE_SUBSYSTEM_WINDOWS_GUI);
    bytes.resize(0x80 + 24 + 240 + 40, '\0');
    return bytes;
}

[[nodiscard]] std::vector<ArchiveEntry> release_entries() {
    return {{"EasyMarkdown.exe", executable()}, {"Scintilla-LICENSE.txt", "scintilla"},
        {"MD4C-LICENSE.md", "md4c"}, {"Lexilla-LICENSE.txt", "lexilla"}, {"Unicode-LICENSE.txt", "Unicode"}};
}

void stages_known_files_and_cleans_unused_stage() {
    const Fixture fixture;
    const auto entries = release_entries();
    auto zip = authenticated_zip(fixture, archive_bytes(entries));
    fs::path directory;
    {
        auto stage = updates::stage_update_package(zip, fixture.path);
        require(stage.has_value());
        directory = stage->directory();
        for (const auto& item : entries) {
            require(read_file(directory / item.name) == item.bytes);
        }
    }
    require(!fs::exists(directory));
}

void use_deflate_blocks(ArchiveEntry& item) {
    item.compression = 8;
    std::string_view remaining(item.bytes);
    while (!remaining.empty()) {
        const auto length = static_cast<std::uint32_t>(std::min<std::size_t>(remaining.size(), 64'000));
        item.encoded.push_back(remaining.size() == length ? '\x01' : '\0'); // BFINAL with a stored DEFLATE block.
        append_number(item.encoded, length);
        append_number(item.encoded, length ^ 0xffffu);
        item.encoded.append(remaining.substr(0, length));
        remaining.remove_prefix(length);
    }
}

void stages_compressed_executable_and_licenses_in_a_mixed_archive() {
    const Fixture fixture;
    auto entries = release_entries();
    entries.front().bytes.append(128'000, 'A');
    use_deflate_blocks(entries.front());
    use_deflate_blocks(entries.back());
    auto zip = authenticated_zip(fixture, archive_bytes(entries));
    const auto stage = updates::stage_update_package(zip, fixture.path);
    require(stage.has_value());
    for (const auto& item : entries) require(read_file(stage->directory() / item.name) == item.bytes);
}

void installs_both_webp_notices_as_a_pair() {
    const Fixture fixture;
    auto entries = release_entries();
    entries.push_back({"WebP-LICENSE.txt", "WebP copyright notice"});
    {
        auto zip = authenticated_zip(fixture, archive_bytes(entries));
        const auto stage = updates::stage_update_package(zip, fixture.path);
        require(!stage && stage.error() == updates::PackageError::missing_entry);
    }
    entries.push_back({"WebP-PATENTS.txt", "WebP patent grant"});
    {
        auto missing_required = entries;
        missing_required.erase(missing_required.begin() + 3, missing_required.begin() + 5);
        auto zip = authenticated_zip(fixture, archive_bytes(missing_required));
        const auto stage = updates::stage_update_package(zip, fixture.path);
        require(!stage && stage.error() == updates::PackageError::missing_entry);
    }
    auto zip = authenticated_zip(fixture, archive_bytes(entries));
    const auto target = fixture.path / L"App";
    require(fs::create_directory(target));
    write_file(target / L"EasyMarkdown.exe", executable() + "original");
    const auto backup = updates::install_verified_update(zip, target);
    require(backup.has_value());
    require(read_file(target / entries[5].name) == entries[5].bytes);
    require(read_file(target / entries[6].name) == entries[6].bytes);
    const auto displaced = updates::restore_previous_installation(target, *backup);
    require(displaced.has_value() && read_file(*displaced / entries[5].name) == entries[5].bytes);
}

void stages_svg_and_avif_notices_with_all_previous_licenses() {
    const Fixture fixture;
    auto entries = release_entries();
    entries.push_back({"WebP-LICENSE.txt", "WebP copyright notice"});
    entries.push_back({"WebP-PATENTS.txt", "WebP patent grant"});
    entries.push_back({"SVG-RENDERER-LICENSES.txt", "SVG renderer licenses and Rust runtime notices"});
    {
        auto zip = authenticated_zip(fixture, archive_bytes(entries));
        const auto stage = updates::stage_update_package(zip, fixture.path);
        require(stage && read_file(stage->directory() / entries.back().name) == entries.back().bytes);
    }
    entries.push_back({"AVIF-LICENSES.txt", "AVIF decoder notices"});
    {
        auto zip = authenticated_zip(fixture, archive_bytes(entries));
        const auto stage = updates::stage_update_package(zip, fixture.path);
        require(stage && read_file(stage->directory() / entries.back().name) == entries.back().bytes);
    }
    entries.erase(entries.begin() + 6);
    auto zip = authenticated_zip(fixture, archive_bytes(entries));
    const auto stage = updates::stage_update_package(zip, fixture.path);
    require(!stage && stage.error() == updates::PackageError::missing_entry);
}

void rejects_unsafe_archive_members_before_installing() {
    const Fixture fixture;
    for (const std::string_view unexpected_name : {"../Unicode-LICENSE.txt", "/Unicode-LICENSE.txt",
             "C:\\Unicode-LICENSE.txt", "Unicode-LICENSE.txt:extra", "readme.txt", "unicODE-licenSE.TXT"}) {
        auto entries = release_entries();
        entries[4].name = unexpected_name;
        auto zip = authenticated_zip(fixture, archive_bytes(entries));
        const auto stage = updates::stage_update_package(zip, fixture.path);
        require(!stage && stage.error() == updates::PackageError::unsafe_entry);
    }
    auto entries = release_entries();
    entries[4].name = entries[1].name;
    {
        auto zip = authenticated_zip(fixture, archive_bytes(entries));
        const auto stage = updates::stage_update_package(zip, fixture.path);
        require(!stage && stage.error() == updates::PackageError::unsafe_entry);
    }
    entries = release_entries();
    entries[4].external_attributes = 0120000u << 16; // Unix symbolic link.
    auto zip = authenticated_zip(fixture, archive_bytes(entries));
    const auto stage = updates::stage_update_package(zip, fixture.path);
    require(!stage && stage.error() == updates::PackageError::unsafe_entry);
    require(std::distance(fs::directory_iterator(fixture.path), fs::directory_iterator{}) == 1);
}

void rejects_unsupported_compression_damage_and_wrong_machine() {
    const Fixture fixture;
    auto check = [&fixture](const std::vector<ArchiveEntry>& entries, updates::PackageError error) {
        auto zip = authenticated_zip(fixture, archive_bytes(entries));
        const auto stage = updates::stage_update_package(zip, fixture.path);
        require(!stage && stage.error() == error);
    };
    auto entries = release_entries();
    entries[4].compression = 12;
    check(entries, updates::PackageError::invalid_zip);
    entries = release_entries();
    use_deflate_blocks(entries[4]);
    entries[4].encoded.pop_back();
    check(entries, updates::PackageError::invalid_zip);
    use_deflate_blocks(entries[3]);
    entries[4].encoded.clear();
    use_deflate_blocks(entries[4]);
    entries[4].encoded.push_back('x');
    check(entries, updates::PackageError::invalid_zip);
    entries[4].encoded.pop_back();
    entries[4].advertised_size = 1;
    check(entries, updates::PackageError::invalid_zip);
    entries[4].advertised_size = 1'100'000;
    check(entries, updates::PackageError::unsafe_entry);
    entries = release_entries();
    use_deflate_blocks(entries[0]);
    entries[0].advertised_size = static_cast<std::uint32_t>(updates::maximum_package_bytes);
    check(entries, updates::PackageError::unsafe_entry);
    entries = release_entries();
    entries[4].bytes.assign(1'100'000, 'a');
    check(entries, updates::PackageError::unsafe_entry);
    entries = release_entries();
    entries[4].invalid_crc = true;
    check(entries, updates::PackageError::checksum_mismatch);
    entries = release_entries();
    entries[0].bytes = executable(IMAGE_FILE_MACHINE_ARM64);
    use_deflate_blocks(entries[0]);
    check(entries, updates::PackageError::wrong_executable);
    entries = release_entries();
    entries.pop_back();
    check(entries, updates::PackageError::missing_entry);
    require(std::distance(fs::directory_iterator(fixture.path), fs::directory_iterator{}) == 1);
}

void switches_stopped_installation_and_retains_both_versions() {
    const Fixture fixture;
    const auto target = fixture.path / L"测试应用";
    require(fs::create_directory(target));
    const auto original = executable() + "original";
    write_file(target / L"EasyMarkdown.exe", original);
    write_file(target / L"Scintilla-LICENSE.txt", "old-license");

    const auto entries = release_entries();
    auto zip = authenticated_zip(fixture, archive_bytes(entries));
    const auto installed = updates::install_verified_update(zip, target);
    require(installed.has_value());
    require(read_file(target / L"EasyMarkdown.exe") == entries[0].bytes);
    require(read_file(*installed / L"EasyMarkdown.exe") == original);
    const auto restored = updates::restore_previous_installation(target, *installed);
    require(restored.has_value() && !restored->empty());
    require(read_file(target / L"EasyMarkdown.exe") == original);
    require(read_file(*restored / L"EasyMarkdown.exe") == entries[0].bytes);
}

void protects_user_files_and_recovers_absent_installed_path() {
    const Fixture fixture;
    const auto target = fixture.path / L"App";
    const auto unknown = target / L"user.md";
    require(fs::create_directory(target));
    const auto original = executable() + "original";
    write_file(target / L"EasyMarkdown.exe", original);
    write_file(unknown, "keep");
    auto zip = authenticated_zip(fixture, archive_bytes(release_entries()));
    const auto unsafe = updates::install_verified_update(zip, target);
    require(!unsafe && unsafe.error().kind == updates::InstallErrorKind::invalid_location);
    require(read_file(unknown) == "keep");

    require(fs::remove(unknown));
    const auto backup = updates::install_verified_update(zip, target);
    require(backup.has_value());
    const auto parked = fixture.path / L"parked";
    fs::rename(target, parked);
    const auto restored = updates::restore_previous_installation(target, *backup);
    require(restored.has_value() && restored->empty());
    require(read_file(target / L"EasyMarkdown.exe") == original);
    require(read_file(parked / L"EasyMarkdown.exe") == release_entries()[0].bytes);
}

void keeps_existing_backup_and_lock_and_rejects_mismatched_restore_path() {
    const Fixture fixture;
    const auto target = fixture.path / L"App";
    require(fs::create_directory(target));
    const auto original = executable() + "original";
    write_file(target / L"EasyMarkdown.exe", original);
    auto zip = authenticated_zip(fixture, archive_bytes(release_entries()));

    const auto lock = fixture.path / L".App.easymarkdown-update.lock";
    write_file(lock, "existing lock");
    const auto locked = updates::install_verified_update(zip, target);
    require(!locked && locked.error().kind == updates::InstallErrorKind::busy);
    require(read_file(lock) == "existing lock");
    require(fs::remove(lock));

    const auto previous = updates::previous_installation_path(target);
    require(previous && fs::create_directory(*previous));
    write_file(*previous / L"EasyMarkdown.exe", original + " earlier");
    const auto busy = updates::install_verified_update(zip, target);
    require(!busy && busy.error().kind == updates::InstallErrorKind::busy && busy.error().backup == *previous);
    require(read_file(target / L"EasyMarkdown.exe") == original);
    require(read_file(*previous / L"EasyMarkdown.exe") == original + " earlier");

    const auto unmatched = updates::restore_previous_installation(target, fixture.path / L"Other");
    require(!unmatched && unmatched.error().kind == updates::InstallErrorKind::invalid_location);
    require(read_file(target / L"EasyMarkdown.exe") == original);
    require(read_file(*previous / L"EasyMarkdown.exe") == original + " earlier");
}

void finalizes_successful_installation_without_erasing_previous_release() {
    const Fixture fixture;
    const auto target = fixture.path / L"App";
    require(fs::create_directory(target));
    const auto original = executable() + "original";
    write_file(target / L"EasyMarkdown.exe", original);
    auto zip = authenticated_zip(fixture, archive_bytes(release_entries()));
    const auto previous = updates::install_verified_update(zip, target);
    require(previous.has_value());

    const auto archived = updates::finalize_installation(target);
    require(archived && !archived->empty() && !fs::exists(*previous));
    require(read_file(*archived / L"EasyMarkdown.exe") == original);
    require(read_file(target / L"EasyMarkdown.exe") == release_entries()[0].bytes);
    const auto repeated = updates::finalize_installation(target);
    require(repeated && repeated->empty());

    const auto next = updates::install_verified_update(zip, target);
    require(next.has_value() && *next == *previous);
    require(read_file(*archived / L"EasyMarkdown.exe") == original);
}

void verifies_packaged_release(const fs::path& archive, const fs::path& installed_files) {
    const Fixture fixture;
    require(fs::is_regular_file(archive) && fs::file_size(archive) <= updates::maximum_package_bytes);
    auto package = authenticated_zip(fixture, read_file(archive));
    const auto target = fixture.path / L"Application";
    require(fs::create_directory(target));
    const auto previous = executable() + "previous test build";
    write_file(target / L"EasyMarkdown.exe", previous);
    const auto backup = updates::install_verified_update(package, target);
    require(backup.has_value());
    for (const auto& file : fs::directory_iterator(installed_files)) {
        require(file.is_regular_file() && read_file(target / file.path().filename()) == read_file(file.path()));
    }
    require(std::distance(fs::directory_iterator(installed_files), fs::directory_iterator{}) ==
        std::distance(fs::directory_iterator(target), fs::directory_iterator{}));
    const auto displaced = updates::restore_previous_installation(target, *backup);
    require(displaced.has_value() && read_file(target / L"EasyMarkdown.exe") == previous);
}

}

int wmain(int count, wchar_t* arguments[]) {
    if (count == 4 && std::wstring_view(arguments[1]) == L"--release") {
        try {
            verifies_packaged_release(arguments[2], arguments[3]);
            std::cout << "PASS actual release archive with authenticated installation and rollback\n";
            return EXIT_SUCCESS;
        } catch (const std::exception& error) {
            std::cerr << "FAIL actual release archive: " << error.what() << '\n';
            return EXIT_FAILURE;
        }
    }
    if (count != 1) return EXIT_FAILURE;
    const struct Test { const char* name; void (*run)(); } tests[]{
        {"stage complete signed release", stages_known_files_and_cleans_unused_stage},
        {"stage mixed compressed and stored members", stages_compressed_executable_and_licenses_in_a_mixed_archive},
        {"paired WebP license and patent notices", installs_both_webp_notices_as_a_pair},
        {"SVG and AVIF notices with previous licenses", stages_svg_and_avif_notices_with_all_previous_licenses},
        {"unsafe archive entry rejection", rejects_unsafe_archive_members_before_installing},
        {"compression, size, CRC and PE validation", rejects_unsupported_compression_damage_and_wrong_machine},
        {"offline installation and rollback", switches_stopped_installation_and_retains_both_versions},
        {"user files and absent destination recovery", protects_user_files_and_recovers_absent_installed_path},
        {"existing backup and install lock protection", keeps_existing_backup_and_lock_and_rejects_mismatched_restore_path},
        {"successful installation finalization", finalizes_successful_installation_without_erasing_previous_release},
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
    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
