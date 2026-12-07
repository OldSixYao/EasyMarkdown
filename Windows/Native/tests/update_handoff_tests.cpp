#include "platform/update_handoff.h"
#include "platform/update_package.h"

#include <Windows.h>
#include <bcrypt.h>
#include <objbase.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <source_location>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {

namespace updates = easymarkdown::platform::updates;
namespace fs = std::filesystem;
using namespace std::chrono_literals;

constexpr updates::UpdateTarget target{{0, 1, 46, 47}, updates::Architecture::x64, {10, 0, 19045}};

void require(bool condition, const std::source_location& location = std::source_location::current()) {
    if (!condition) {
        throw std::runtime_error(std::string(location.file_name()) + ':' + std::to_string(location.line()));
    }
}

struct CloseAlgorithm {
    void operator()(BCRYPT_ALG_HANDLE handle) const noexcept { BCryptCloseAlgorithmProvider(handle, 0); }
};

struct DestroyKey {
    void operator()(BCRYPT_KEY_HANDLE key) const noexcept { BCryptDestroyKey(key); }
};

struct CloseHandle {
    void operator()(HANDLE handle) const noexcept { ::CloseHandle(handle); }
};

using Handle = std::unique_ptr<void, CloseHandle>;

class Fixture {
public:
    Fixture() {
        GUID guid{};
        wchar_t id[39]{};
        require(SUCCEEDED(CoCreateGuid(&guid)) && StringFromGUID2(guid, id, 39) != 0);
        temporary_ = fs::canonical(fs::temp_directory_path());
        path = temporary_ / (std::wstring(L"easymarkdown-handoff-test-") + id);
        require(fs::create_directory(path));
        require(fs::create_directory(path / L"Updates"));
        require(fs::create_directory(installed()));
    }

    ~Fixture() {
        const auto deadline = std::chrono::steady_clock::now() + 2s;
        do {
            std::error_code error;
            const auto resolved = fs::canonical(path, error);
            if (error || resolved != path || resolved.parent_path() != temporary_) {
                return;
            }
            fs::remove_all(resolved, error);
            if (!error) {
                return;
            }
            std::this_thread::sleep_for(20ms);
        } while (std::chrono::steady_clock::now() < deadline);
    }

    [[nodiscard]] fs::path installed() const { return path / L"测试 应用"; }

    fs::path path;

private:
    fs::path temporary_;
};

void write_file(const fs::path& path, std::string_view bytes) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    file.close();
    require(file.good());
}

std::string read_file(const fs::path& path) {
    std::string bytes(static_cast<std::size_t>(fs::file_size(path)), '\0');
    std::ifstream file(path, std::ios::binary);
    file.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    require(file.good());
    return bytes;
}

fs::path executable_path() {
    std::wstring path(32'768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    require(length > 0 && length < path.size());
    path.resize(length);
    return path;
}

template <std::size_t count>
std::string to_hex(const std::array<unsigned char, count>& data) {
    constexpr std::string_view digits = "0123456789abcdef";
    std::string hex;
    hex.reserve(count * 2);
    for (const auto byte : data) {
        hex.push_back(digits[byte >> 4]);
        hex.push_back(digits[byte & 15]);
    }
    return hex;
}

updates::Sha256Digest sha256(std::string_view data) {
    updates::Sha256Digest digest{};
    auto* const bytes = reinterpret_cast<unsigned char*>(const_cast<char*>(data.data()));
    require(BCRYPT_SUCCESS(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, bytes,
        static_cast<ULONG>(data.size()), digest.data(), static_cast<ULONG>(digest.size()))));
    return digest;
}

void sign_archive(const Fixture& fixture, std::string_view zip, bool damaged_signature = false) {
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
    write_file(fixture.path / L"test-public-key.bin",
        std::string_view(reinterpret_cast<const char*>(public_key.data()), public_key.size()));

    auto feed = "EasyMarkdown-Windows-Update-v1\n0.1.47\t48\tx64\t10.0.19045\t"
        + std::to_string(zip.size()) + '\t' + to_hex(sha256(zip)) + '\n';
    auto digest = sha256(feed);
    std::array<unsigned char, 64> signature{};
    require(BCRYPT_SUCCESS(BCryptSignHash(key.get(), nullptr, digest.data(), static_cast<ULONG>(digest.size()),
        signature.data(), static_cast<ULONG>(signature.size()), &written, 0)) && written == signature.size());
    if (damaged_signature) {
        signature.front() ^= 1;
    }
    feed.append("signature\t").append(to_hex(signature)).append("\n");
    write_file(fixture.path / L"release-feed.txt", feed);
}

void append_number(std::string& bytes, std::uint32_t value, unsigned width = 2) {
    for (unsigned index = 0; index < width; ++index) {
        bytes.push_back(static_cast<char>((value >> (8 * index)) & 0xff));
    }
}

std::uint32_t checksum(std::string_view bytes) {
    std::uint32_t crc = 0xffffffffu;
    for (const auto byte : bytes) {
        crc ^= static_cast<unsigned char>(byte);
        for (unsigned bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0);
        }
    }
    return ~crc;
}

void append_fields(std::string& record, std::string_view name, std::string_view data) {
    append_number(record, 20);
    record.append(8, '\0');
    append_number(record, checksum(data), 4);
    append_number(record, static_cast<std::uint32_t>(data.size()), 4);
    append_number(record, static_cast<std::uint32_t>(data.size()), 4);
    append_number(record, static_cast<std::uint32_t>(name.size()));
    append_number(record, 0);
}

std::string archive_bytes(std::string_view image) {
    const std::pair<std::string_view, std::string_view> entries[]{
        {"EasyMarkdown.exe", image}, {"Scintilla-LICENSE.txt", "Scintilla"}, {"MD4C-LICENSE.md", "MD4C"},
        {"Lexilla-LICENSE.txt", "Lexilla"}, {"Unicode-LICENSE.txt", "Unicode"},
        {"WebP-LICENSE.txt", "WebP license"}, {"WebP-PATENTS.txt", "WebP patent grant"},
        {"SVG-RENDERER-LICENSES.txt", "SVG renderer notices"},
        {"AVIF-LICENSES.txt", "AVIF decoder notices"},
    };
    std::string local;
    std::string central;
    for (const auto& [name, data] : entries) {
        const auto offset = static_cast<std::uint32_t>(local.size());
        append_number(local, 0x04034b50, 4);
        append_fields(local, name, data);
        local.append(name).append(data);

        append_number(central, 0x02014b50, 4);
        append_number(central, 0x0314);
        append_fields(central, name, data);
        central.append(10, '\0');
        append_number(central, offset, 4);
        central.append(name);
    }
    std::string end;
    append_number(end, 0x06054b50, 4);
    end.append(4, '\0');
    append_number(end, static_cast<std::uint32_t>(std::size(entries)));
    append_number(end, static_cast<std::uint32_t>(std::size(entries)));
    append_number(end, static_cast<std::uint32_t>(central.size()), 4);
    append_number(end, static_cast<std::uint32_t>(local.size()), 4);
    append_number(end, 0);
    return local.append(central).append(end);
}

std::string gui_fixture_image(std::string image) {
    require(image.size() > sizeof(IMAGE_DOS_HEADER));
    std::uint32_t offset{};
    std::memcpy(&offset, image.data() + offsetof(IMAGE_DOS_HEADER, e_lfanew), sizeof(offset));
    const auto subsystem = offset + offsetof(IMAGE_NT_HEADERS64, OptionalHeader) + offsetof(IMAGE_OPTIONAL_HEADER64, Subsystem);
    require(image.size() > subsystem + 1);
    image[subsystem] = IMAGE_SUBSYSTEM_WINDOWS_GUI;
    image[subsystem + 1] = 0;
    return image;
}

fs::path fixture_root(const fs::path& executable) {
    auto folder = executable.parent_path();
    return folder.parent_path().filename() == L"Updates" ? folder.parent_path().parent_path() : folder.parent_path();
}

updates::P256PublicKey fixture_key(const fs::path& directory) {
    const auto raw = read_file(directory / L"test-public-key.bin");
    updates::P256PublicKey key{};
    require(raw.size() == key.size());
    std::copy(raw.begin(), raw.end(), key.begin());
    return key;
}

bool wait_for_file(const fs::path& path) {
    const auto until = std::chrono::steady_clock::now() + 12s;
    do {
        if (fs::exists(path)) {
            return true;
        }
        std::this_thread::sleep_for(20ms);
    } while (std::chrono::steady_clock::now() < until);
    return false;
}

Handle start_fixture(const Fixture& fixture, std::wstring_view mode = L"--fixture-prepare") {
    const auto executable = fixture.installed() / L"EasyMarkdown.exe";
    auto command = L"\"" + executable.native() + L"\" " + std::wstring(mode);
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    require(CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
        fixture.path.c_str(), &startup, &process) != FALSE);
    const Handle thread(process.hThread);
    return Handle(process.hProcess);
}

void successful_handoff_waits_for_approval_exit_and_finalizes() {
    const Fixture fixture;
    const auto old = read_file(executable_path());
    const auto newer = gui_fixture_image(old);
    const auto zip = archive_bytes(newer);
    sign_archive(fixture, zip);
    write_file(fixture.path / L"package.zip", zip);
    write_file(fixture.installed() / L"EasyMarkdown.exe", old);
    const auto parent = start_fixture(fixture);
    require(wait_for_file(fixture.path / L"helper-prepared"));
    const auto backup = updates::previous_installation_path(fixture.installed());
    require(backup && !fs::exists(*backup));
    require(read_file(fixture.installed() / L"EasyMarkdown.exe") == old);
    require(WaitForSingleObject(parent.get(), 0) == WAIT_TIMEOUT);
    write_file(fixture.path / L"exit-approved", "yes");
    require(WaitForSingleObject(parent.get(), 8'000) == WAIT_OBJECT_0);
    require(wait_for_file(fixture.path / L"new-release-ready"));
    require(read_file(fixture.installed() / L"EasyMarkdown.exe") == newer);
    require(!fs::exists(*backup));
    require(fs::is_empty(fixture.path / L"Updates"));
    require(std::ranges::any_of(fs::directory_iterator(fixture.path), [&](const auto& entry) {
        return entry.path().filename().native().find(L".easymarkdown-kept-") != std::wstring::npos &&
            read_file(entry.path() / L"EasyMarkdown.exe") == old;
    }));
}

void failed_release_restarts_the_original_installation() {
    const Fixture fixture;
    const auto old = read_file(executable_path());
    auto bad_image = gui_fixture_image(old);
    bad_image.resize(4'096); // Valid PE headers with no corresponding executable sections.
    const auto zip = archive_bytes(bad_image);
    sign_archive(fixture, zip);
    write_file(fixture.path / L"package.zip", zip);
    write_file(fixture.installed() / L"EasyMarkdown.exe", old);
    const auto parent = start_fixture(fixture);
    require(wait_for_file(fixture.path / L"helper-prepared"));
    write_file(fixture.path / L"exit-approved", "yes");
    require(WaitForSingleObject(parent.get(), 8'000) == WAIT_OBJECT_0);
    require(wait_for_file(fixture.path / L"old-release-restarted"));
    require(read_file(fixture.installed() / L"EasyMarkdown.exe") == old);
    require(!fs::exists(fixture.path / L"new-release-ready"));
}

void startup_without_acknowledgement_keeps_the_previous_release() {
    const Fixture fixture;
    const auto old = read_file(executable_path());
    const auto zip = archive_bytes(gui_fixture_image(old));
    sign_archive(fixture, zip);
    write_file(fixture.path / L"package.zip", zip);
    write_file(fixture.path / L"fail-before-ready", "yes");
    write_file(fixture.installed() / L"EasyMarkdown.exe", old);
    const auto parent = start_fixture(fixture);
    require(wait_for_file(fixture.path / L"helper-prepared"));
    write_file(fixture.path / L"exit-approved", "yes");
    require(WaitForSingleObject(parent.get(), 8'000) == WAIT_OBJECT_0);
    require(wait_for_file(fixture.path / L"old-release-restarted"));
    require(!fs::exists(fixture.path / L"new-release-ready"));
    require(fs::exists(fixture.path / L"candidate-started"));
    require(read_file(fixture.installed() / L"EasyMarkdown.exe") == old);
    require(fs::is_empty(fixture.path / L"Updates"));
}

void rejects_an_unauthenticated_handoff() {
    const Fixture fixture;
    const auto old = read_file(executable_path());
    const auto zip = archive_bytes(gui_fixture_image(old));
    sign_archive(fixture, zip, true);
    write_file(fixture.path / L"package.zip", zip);
    write_file(fixture.installed() / L"EasyMarkdown.exe", old);
    const auto parent = start_fixture(fixture);
    require(WaitForSingleObject(parent.get(), 8'000) == WAIT_OBJECT_0);
    require(fs::exists(fixture.path / L"helper-rejected"));
    require(!fs::exists(fixture.path / L"helper-prepared"));
    require(read_file(fixture.installed() / L"EasyMarkdown.exe") == old);
    require(fs::is_empty(fixture.path / L"Updates"));
}

void rejects_a_malformed_package_before_the_parent_exits() {
    const Fixture fixture;
    const auto old = read_file(executable_path());
    const std::string malformed = "signed bytes that are not a release ZIP";
    sign_archive(fixture, malformed);
    write_file(fixture.path / L"package.zip", malformed);
    write_file(fixture.installed() / L"EasyMarkdown.exe", old);
    const auto parent = start_fixture(fixture);
    require(WaitForSingleObject(parent.get(), 8'000) == WAIT_OBJECT_0);
    require(fs::exists(fixture.path / L"helper-rejected"));
    require(!fs::exists(fixture.path / L"helper-prepared"));
    require(read_file(fixture.installed() / L"EasyMarkdown.exe") == old);
    require(fs::is_empty(fixture.path / L"Updates"));
}

void failed_staging_cleans_the_helper_copy() {
    const Fixture fixture;
    const auto old = read_file(executable_path());
    const auto package = fixture.path / L"package.zip";
    sign_archive(fixture, archive_bytes(gui_fixture_image(old)));
    require(!fs::exists(package));
    write_file(fixture.installed() / L"EasyMarkdown.exe", old);
    const auto parent = start_fixture(fixture);
    require(WaitForSingleObject(parent.get(), 8'000) == WAIT_OBJECT_0);
    require(fs::exists(fixture.path / L"helper-rejected"));
    require(!fs::exists(fixture.path / L"helper-prepared"));
    require(read_file(fixture.installed() / L"EasyMarkdown.exe") == old);
    require(fs::is_empty(fixture.path / L"Updates"));
}

void rejects_invalid_staging_paths_and_unrelated_launchers() {
    const Fixture fixture;
    const auto package = fixture.path / L"package.zip";
    const auto relative = updates::start_update_handoff(L"relative", package, "test feed");
    require(!relative && relative.error().status == ERROR_INVALID_PARAMETER);
    const auto other = updates::start_update_handoff(fixture.path / L"Updates", package, "test feed");
    require(!other && other.error().status == ERROR_INVALID_NAME);
    require(fs::is_empty(fixture.path / L"Updates"));
}

void rejects_update_while_another_copy_of_the_installation_is_running() {
    const Fixture fixture;
    const auto old = read_file(executable_path());
    const auto package = archive_bytes(gui_fixture_image(old));
    sign_archive(fixture, package);
    write_file(fixture.path / L"package.zip", package);
    write_file(fixture.installed() / L"EasyMarkdown.exe", old);
    const auto other = start_fixture(fixture, L"--fixture-keep-running");
    require(wait_for_file(fixture.path / L"other-running"));
    const auto parent = start_fixture(fixture);
    require(WaitForSingleObject(parent.get(), 8'000) == WAIT_OBJECT_0);
    require(fs::exists(fixture.path / L"helper-rejected"));
    require(!fs::exists(fixture.path / L"helper-prepared"));
    require(fs::is_empty(fixture.path / L"Updates"));
    require(WaitForSingleObject(other.get(), 0) == WAIT_TIMEOUT);
    require(read_file(fixture.installed() / L"EasyMarkdown.exe") == old);
    write_file(fixture.path / L"stop-other", "yes");
    require(WaitForSingleObject(other.get(), 8'000) == WAIT_OBJECT_0);
}

void keeps_the_installation_when_another_instance_starts_after_preparation() {
    const Fixture fixture;
    const auto old = read_file(executable_path());
    const auto package = archive_bytes(gui_fixture_image(old));
    sign_archive(fixture, package);
    write_file(fixture.path / L"package.zip", package);
    write_file(fixture.installed() / L"EasyMarkdown.exe", old);
    const auto parent = start_fixture(fixture);
    require(wait_for_file(fixture.path / L"helper-prepared"));
    const auto other = start_fixture(fixture, L"--fixture-keep-running");
    require(wait_for_file(fixture.path / L"other-running"));
    write_file(fixture.path / L"exit-approved", "yes");
    require(WaitForSingleObject(parent.get(), 8'000) == WAIT_OBJECT_0);
    require(wait_for_file(fixture.path / L"old-release-restarted"));
    require(!fs::exists(fixture.path / L"new-release-ready"));
    require(WaitForSingleObject(other.get(), 0) == WAIT_TIMEOUT);
    require(read_file(fixture.installed() / L"EasyMarkdown.exe") == old);
    write_file(fixture.path / L"stop-other", "yes");
    require(WaitForSingleObject(other.get(), 8'000) == WAIT_OBJECT_0);
}

void leaves_normal_startup_arguments_intact() {
    const std::array<std::wstring_view, 2> paths{L"中文 Markdown.md", L"other.txt"};
    const auto startup = updates::run_update_startup(paths, {}, target);
    require(!startup.exit_code && !startup.consumed && startup.restart == updates::UpdateRestart::none);
}

void rejects_startup_options_without_the_inherited_handles() {
    const std::array<std::wstring_view, 4> helper{L"--easymarkdown-update-helper", L"1", L"2", L"3"};
    const std::array<std::wstring_view, 4> ready{L"--easymarkdown-update-ready", L"7", L"09", L"installed"};
    for (const auto arguments : {helper, ready}) {
        const auto result = updates::run_update_startup(arguments, {}, target);
        require(result.consumed && result.exit_code && *result.exit_code != 0 && result.restart == updates::UpdateRestart::none);
    }
}

int fixture_operation(std::span<const std::wstring_view> arguments) {
    const auto root = fixture_root(executable_path());
    if (arguments.size() == 1 && arguments.front() == L"--fixture-keep-running") {
        write_file(root / L"other-running", "yes");
        return wait_for_file(root / L"stop-other") ? 0 : 3;
    }
    if (arguments.size() == 1 && arguments.front() == L"--fixture-prepare") {
        const auto launch = updates::start_update_handoff(root / L"Updates", root / L"package.zip",
            read_file(root / L"release-feed.txt"));
        write_file(root / (launch ? L"helper-prepared" : L"helper-rejected"), "done");
        return !launch || wait_for_file(root / L"exit-approved") ? 0 : 3;
    }
    auto startup = updates::run_update_startup(arguments, fixture_key(root), target);
    if (startup.exit_code) {
        return *startup.exit_code;
    }
    if (startup.restart == updates::UpdateRestart::none) {
        return 3;
    }
    if (startup.restart == updates::UpdateRestart::installed && fs::exists(root / L"fail-before-ready")) {
        write_file(root / L"candidate-started", "done");
        return 3;
    }
    updates::signal_update_ready(startup);
    write_file(root / (startup.restart == updates::UpdateRestart::installed ? L"new-release-ready" : L"old-release-restarted"),
        "done");
    return 0;
}

}

int wmain(int argc, wchar_t** argv) {
    try {
        if (argc > 1) {
            std::vector<std::wstring_view> arguments(argv + 1, argv + argc);
            return fixture_operation(arguments);
        }
        const std::array tests{
            std::pair{"normal startup", &leaves_normal_startup_arguments_intact},
            std::pair{"signed installation and restart", &successful_handoff_waits_for_approval_exit_and_finalizes},
            std::pair{"rollback and prior restart", &failed_release_restarts_the_original_installation},
            std::pair{"rollback after early startup failure", &startup_without_acknowledgement_keeps_the_previous_release},
            std::pair{"signature rejection", &rejects_an_unauthenticated_handoff},
            std::pair{"authenticated but invalid ZIP preflight", &rejects_a_malformed_package_before_the_parent_exits},
            std::pair{"private startup handle validation", &rejects_startup_options_without_the_inherited_handles},
            std::pair{"staging cleanup", &failed_staging_cleans_the_helper_copy},
            std::pair{"invalid launcher and directory rejection", &rejects_invalid_staging_paths_and_unrelated_launchers},
            std::pair{"running installation protection", &rejects_update_while_another_copy_of_the_installation_is_running},
            std::pair{"late concurrent launch protection", &keeps_the_installation_when_another_instance_starts_after_preparation},
        };
        for (const auto& [name, test] : tests) {
            test();
            std::cout << "PASS: " << name << '\n';
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
