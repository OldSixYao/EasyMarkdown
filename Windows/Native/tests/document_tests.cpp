#include "document/document_file.h"
#include "platform/document_storage.h"

#include <Windows.h>
#include <objbase.h>

#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>
#include <source_location>
#include <stdexcept>
#include <utility>

namespace {

static_assert(easymarkdown::document::maximum_file_bytes == 24 * 1024 * 1024,
    "Windows and macOS must accept the same encoded document size");

namespace doc = easymarkdown::document;
namespace platform = easymarkdown::platform;
namespace fs = std::filesystem;

void require(bool condition, const std::source_location& origin = std::source_location::current()) {
    if (!condition) {
        throw std::runtime_error(std::string(origin.file_name()) + ":" + std::to_string(origin.line()));
    }
}

template <typename T>
T unwrap(std::expected<T, doc::FileError> result,
    const std::source_location& origin = std::source_location::current()) {
    if (!result) {
        std::wcerr << L"Unexpected file error: " << result.error().message << L'\n';
        require(false, origin);
    }
    return std::move(*result);
}

class Fixture {
public:
    Fixture() {
        GUID guid{};
        wchar_t name[39]{};
        require(SUCCEEDED(CoCreateGuid(&guid)));
        require(StringFromGUID2(guid, name, static_cast<int>(std::size(name))) != 0);
        directory_ = fs::temp_directory_path() / (std::wstring(L"easymarkdown-test-") + name);
        require(fs::create_directory(directory_));
    }

    ~Fixture() {
        std::error_code error;
        for (fs::directory_iterator file(directory_, error); !error && file != fs::directory_iterator{};
             file.increment(error)) {
            std::error_code remove_error;
            fs::remove(file->path(), remove_error);
        }
        fs::remove(directory_, error);
    }

    Fixture(const Fixture&) = delete;
    Fixture& operator=(const Fixture&) = delete;

    [[nodiscard]] fs::path path(std::wstring_view filename) const { return directory_ / filename; }
    [[nodiscard]] auto file_count() const {
        return std::distance(fs::directory_iterator(directory_), fs::directory_iterator{});
    }

private:
    fs::path directory_;
};

void write_bytes(const fs::path& path, std::string_view bytes) {
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    stream.close();
    require(stream.good());
}

std::string read_bytes(const fs::path& path) {
    std::ifstream stream(path, std::ios::binary);
    require(stream.good());
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

std::string utf16_bytes(std::u16string_view text, bool little_endian) {
    std::string result = little_endian ? "\xff\xfe" : "\xfe\xff";
    for (const char16_t unit : text) {
        const char low = static_cast<char>(unit & 0xff);
        const char high = static_cast<char>(unit >> 8);
        result.push_back(little_endian ? low : high);
        result.push_back(little_endian ? high : low);
    }
    return result;
}

void encoding_and_newlines_round_trip() {
    const Fixture fixture;
    const auto path = fixture.path(L"文档🙂.md");
    struct Sample {
        doc::TextEncoding encoding;
        doc::LineEnding line_ending;
        std::string initial_bytes;
        std::string edited_bytes;
        std::string original_text;
    };
    const Sample samples[] = {
        {doc::TextEncoding::utf8, doc::LineEnding::lf, "甲\n乙\n", "甲🙂\n已编辑\n末尾\n", "甲\n乙\n"},
        {doc::TextEncoding::utf8_bom, doc::LineEnding::crlf, "\xef\xbb\xbf" "甲\r\n乙\r\n",
            "\xef\xbb\xbf" "甲🙂\r\n已编辑\r\n末尾\r\n", "甲\r\n乙\r\n"},
        {doc::TextEncoding::utf16_le, doc::LineEnding::crlf, utf16_bytes(u"甲\r\n乙\r\n", true),
            utf16_bytes(u"甲🙂\r\n已编辑\r\n末尾\r\n", true), "甲\r\n乙\r\n"},
        {doc::TextEncoding::utf16_be, doc::LineEnding::cr, utf16_bytes(u"甲\r乙\r", false),
            utf16_bytes(u"甲🙂\r已编辑\r末尾\r", false), "甲\r乙\r"},
    };
    for (const auto& sample : samples) {
        write_bytes(path, sample.initial_bytes);
        const auto original = unwrap(doc::read_file(path));
        require(original.text == sample.original_text);
        require(original.format.encoding == sample.encoding);
        require(original.format.line_ending == sample.line_ending);
        const auto saved = unwrap(doc::save_file(path, "甲🙂\r\n已编辑\n末尾\r\n", original.format, original.version));
        require(read_bytes(path) == sample.edited_bytes);
        require(unwrap(doc::read_version(path)) == saved.version);
        require(!saved.recovery_path);
        require(fixture.file_count() == 1);
    }
}

void mixed_newlines_and_empty_bom_stay_intact() {
    const Fixture fixture;
    const auto mixed_path = fixture.path(L"mixed.md");
    write_bytes(mixed_path, "a\r\nb\rc\n");
    const auto mixed = unwrap(doc::read_file(mixed_path));
    require(!mixed.format.line_ending);
    const auto updated = unwrap(doc::save_file(mixed_path, mixed.text + "x\n", mixed.format, mixed.version));
    require(!updated.recovery_path);
    require(read_bytes(mixed_path) == "a\r\nb\rc\nx\n");

    const auto empty_path = fixture.path(L"empty.md");
    write_bytes(empty_path, "\xfe\xff");
    const auto empty = unwrap(doc::read_file(empty_path));
    require(empty.text.empty());
    require(!empty.format.line_ending);
    require(empty.format.encoding == doc::TextEncoding::utf16_be);
    const auto saved = unwrap(doc::save_file(empty_path, "", empty.format, empty.version));
    require(saved.version == empty.version);
    require(!saved.recovery_path);
    require(read_bytes(empty_path) == "\xfe\xff");
    require(fixture.file_count() == 2);
}

void fingerprints_are_sha256_of_disk_bytes() {
    const Fixture fixture;
    const auto path = fixture.path(L"sha.md");
    write_bytes(path, "abc");
    constexpr doc::FileVersion expected = {0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea,
        0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23, 0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17,
        0x7a, 0x9c, 0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad};
    require(unwrap(doc::read_file(path)).version == expected);
    require(unwrap(doc::read_version(path)) == expected);
    const auto copy = fixture.path(L"copy.md");
    require(unwrap(doc::save_file(copy, "abc", {}, std::nullopt)).version == expected);
}

void stale_saves_cannot_overwrite_an_external_change() {
    const Fixture fixture;
    const auto path = fixture.path(L"conflict.md");
    write_bytes(path, "original");
    const auto original = unwrap(doc::read_file(path));
    const auto timestamp = fs::last_write_time(path);
    write_bytes(path, "external");
    fs::last_write_time(path, timestamp);

    const auto stale = doc::save_file(path, "mine", original.format, original.version);
    const auto unchanged = doc::save_file(path, original.text, original.format, original.version);
    require(!stale && stale.error().kind == doc::FileErrorKind::changed);
    require(!unchanged && unchanged.error().kind == doc::FileErrorKind::changed);
    require(read_bytes(path) == "external");
    require(fixture.file_count() == 1);
}

void deleting_a_file_cannot_be_reversed_by_a_stale_save() {
    const Fixture fixture;
    const auto path = fixture.path(L"deleted.md");
    write_bytes(path, "original");
    const auto original = unwrap(doc::read_file(path));
    require(fs::remove(path));
    require(!unwrap(doc::read_version(path)));
    const auto missing = doc::read_file(path);
    require(!missing && missing.error().kind == doc::FileErrorKind::missing);
    const auto stale = doc::save_file(path, "mine", original.format, original.version);
    require(!stale && stale.error().kind == doc::FileErrorKind::changed);
    require(!fs::exists(path));

    const auto copy = fixture.path(L"copy.md");
    const auto saved = unwrap(doc::save_file(copy, "mine", original.format, std::nullopt));
    require(!saved.recovery_path);
    require(read_bytes(copy) == "mine");
    require(fixture.file_count() == 1);
}

void concurrent_save_as_preserves_the_existing_file() {
    const Fixture fixture;
    const auto path = fixture.path(L"created-concurrently.md");
    const auto saved = platform::save_document_bytes(path, "mine", std::nullopt, [&] {
        write_bytes(path, "another program");
    });
    require(!saved && saved.error().kind == doc::FileErrorKind::already_exists);
    require(read_bytes(path) == "another program");
    require(fixture.file_count() == 1);
}

void concurrent_replacement_retains_real_recovery_bytes() {
    const Fixture fixture;
    const auto path = fixture.path(L"changed-concurrently.md");
    write_bytes(path, "original");
    const auto original = unwrap(doc::read_file(path));
    const auto saved = unwrap(platform::save_document_bytes(path, "mine", original.version, [&] {
        write_bytes(path, "late change");
    }));
    require(saved.recovery_path.has_value());
    require(saved.recovery_path->parent_path() == path.parent_path());
    require(read_bytes(*saved.recovery_path) == "late change");
    require(unwrap(doc::read_file(*saved.recovery_path)).text == "late change");
    require(read_bytes(path) == "mine");
    require(unwrap(doc::read_version(path)) == saved.version);
    require(fixture.file_count() == 2);
}

void an_unverifiable_backup_is_kept() {
    const Fixture fixture;
    const auto path = fixture.path(L"unverifiable.md");
    write_bytes(path, "original");
    const auto original = unwrap(doc::read_file(path));
    const auto saved = unwrap(platform::save_document_bytes(path, "mine", original.version, [&] {
        fs::resize_file(path, doc::maximum_file_bytes + 1);
    }));
    require(saved.recovery_path.has_value());
    require(fs::file_size(*saved.recovery_path) == doc::maximum_file_bytes + 1);
    require(read_bytes(path) == "mine");
    require(fixture.file_count() == 2);
}

void verification_does_not_follow_a_backup_symlink() {
    const Fixture fixture;
    const Fixture other_directory;
    const auto backup = fixture.path(L"unexpected-link.bak");
    const auto other = other_directory.path(L"untouched.md");
    write_bytes(other, "original");
    const auto original = unwrap(doc::read_file(other));
    constexpr DWORD allow_unprivileged = SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE;
    if (!CreateSymbolicLinkW(backup.c_str(), other.c_str(), allow_unprivileged)) {
        const auto status = GetLastError();
        if (status == ERROR_PRIVILEGE_NOT_HELD || status == ERROR_NOT_SUPPORTED) {
            std::cout << "SKIP backup symlink (symbolic links unavailable)\n";
            return;
        }
        require(false);
    }
    require(unwrap(doc::read_file(backup)).version == original.version);
    require(!platform::remove_verified_backup(backup, original.version));
    require(read_bytes(other) == "original");
    require(fs::is_symlink(backup));
    require(fixture.file_count() == 1);
}

void concurrent_deletion_does_not_create_a_new_file() {
    const Fixture fixture;
    const auto path = fixture.path(L"deleted-concurrently.md");
    write_bytes(path, "original");
    const auto original = unwrap(doc::read_file(path));
    const auto saved = platform::save_document_bytes(path, "mine", original.version, [&] {
        require(fs::remove(path));
    });
    require(!saved && saved.error().kind == doc::FileErrorKind::changed);
    require(!fs::exists(path));
    require(fixture.file_count() == 0);
}

void invalid_text_is_rejected() {
    const Fixture fixture;
    const auto path = fixture.path(L"invalid.md");
    const std::string samples[] = {"\xc3\x28", std::string("a\0b", 3), "\xff\xfe" "A",
        std::string("\xff\xfe\x00\xd8", 4), std::string("\xfe\xff\x00\x00", 4), "\xed\xa0\x80"};
    for (const auto& bytes : samples) {
        write_bytes(path, bytes);
        const auto loaded = doc::read_file(path);
        require(!loaded && loaded.error().kind == doc::FileErrorKind::invalid_text);
        require(unwrap(doc::read_version(path)).has_value());
    }
    const auto invalid = doc::save_file(fixture.path(L"new.md"), samples[1], {}, std::nullopt);
    require(!invalid && invalid.error().kind == doc::FileErrorKind::invalid_text);
    require(fixture.file_count() == 1);
}

void read_and_save_apply_the_limit_to_encoded_bytes() {
    const Fixture fixture;
    const auto path = fixture.path(L"limited.md");
    write_bytes(path, "original");
    fs::resize_file(path, doc::maximum_file_bytes + 1);
    const auto oversized = doc::read_file(path);
    const auto oversized_version = doc::read_version(path);
    require(!oversized && oversized.error().kind == doc::FileErrorKind::too_large);
    require(!oversized_version && oversized_version.error().kind == doc::FileErrorKind::too_large);

    write_bytes(path, "original");
    const auto original = unwrap(doc::read_file(path));
    const std::string full(doc::maximum_file_bytes, 'x');
    const auto oversized_bom = doc::save_file(path, full, {doc::TextEncoding::utf8_bom, {}}, original.version);
    const auto oversized_crlf = doc::save_file(path, std::string(doc::maximum_file_bytes / 2 + 1, '\n'),
        {doc::TextEncoding::utf8, doc::LineEnding::crlf}, original.version);
    require(!oversized_bom && oversized_bom.error().kind == doc::FileErrorKind::too_large);
    require(!oversized_crlf && oversized_crlf.error().kind == doc::FileErrorKind::too_large);
    require(read_bytes(path) == "original");
    const auto complete = unwrap(doc::save_file(path, full, original.format, original.version));
    require(unwrap(doc::read_file(path)).text == full);
    require(unwrap(doc::read_version(path)) == complete.version);
    require(fixture.file_count() == 1);
}

void utf16_that_expands_to_more_than_eight_mib_still_round_trips() {
    const Fixture fixture;
    const auto path = fixture.path(L"large-utf16.md");
    const std::u16string text((doc::maximum_file_bytes - 2) / 2, u'字');
    const auto encoded = utf16_bytes(text, true);
    write_bytes(path, encoded);
    const auto original = unwrap(doc::read_file(path));
    require(original.text.size() == text.size() * 3);
    const auto copy = fixture.path(L"copy.md");
    const auto saved = unwrap(doc::save_file(copy, original.text, original.format, std::nullopt));
    require(saved.version == original.version);
    require(read_bytes(copy) == encoded);
    require(fixture.file_count() == 2);
}

}

int main() {
    const std::pair<const char*, void (*)()> cases[] = {
        {"file encodings and consistent line endings", encoding_and_newlines_round_trip},
        {"mixed line endings and empty BOM", mixed_newlines_and_empty_bom_stay_intact},
        {"SHA-256 on disk bytes", fingerprints_are_sha256_of_disk_bytes},
        {"stale save with matching timestamps", stale_saves_cannot_overwrite_an_external_change},
        {"file deleted before save", deleting_a_file_cannot_be_reversed_by_a_stale_save},
        {"save as races with creation", concurrent_save_as_preserves_the_existing_file},
        {"replacement races with a write", concurrent_replacement_retains_real_recovery_bytes},
        {"an unverifiable replacement backup is kept", an_unverifiable_backup_is_kept},
        {"backup verification does not follow a symlink", verification_does_not_follow_a_backup_symlink},
        {"replacement races with deletion", concurrent_deletion_does_not_create_a_new_file},
        {"invalid text and binary files", invalid_text_is_rejected},
        {"encoded byte limit", read_and_save_apply_the_limit_to_encoded_bytes},
        {"UTF-16 expansion", utf16_that_expands_to_more_than_eight_mib_still_round_trips},
    };
    unsigned int failures = 0;
    for (const auto& [name, run] : cases) {
        try {
            run();
            std::cout << "PASS " << name << '\n';
        } catch (const std::exception& error) {
            ++failures;
            std::cerr << "FAIL " << name << " (" << error.what() << ")\n";
        }
    }
    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
