#include "platform/reading_positions.h"

#include <windows.h>
#include <objbase.h>

#include <barrier>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <limits>
#include <source_location>
#include <stdexcept>
#include <thread>

namespace {

namespace fs = std::filesystem;
namespace doc = easymarkdown::document;
namespace platform = easymarkdown::platform;
using Position = platform::ReadingPosition;
using Kind = platform::ReadingPositionKind;

void require(bool result, const std::source_location& origin = std::source_location::current()) {
    if (!result) {
        throw std::runtime_error(std::string(origin.file_name()) + ':' + std::to_string(origin.line()));
    }
}

template <typename T>
T unwrap(std::expected<T, doc::FileError> result,
    const std::source_location& origin = std::source_location::current()) {
    if (!result) {
        std::wcerr << result.error().message << L'\n';
        require(false, origin);
    }
    if constexpr (!std::is_void_v<T>) {
        return std::move(*result);
    }
}

struct Fixture {
    Fixture() {
        GUID id{};
        wchar_t text[39]{};
        require(SUCCEEDED(CoCreateGuid(&id)) && StringFromGUID2(id, text, static_cast<int>(std::size(text))));
        root = fs::temp_directory_path() / (std::wstring(L"easymarkdown-position-test-") + text);
        require(fs::create_directory(root));
    }

    ~Fixture() {
        std::error_code ignored;
        fs::remove_all(root, ignored);
    }

    Fixture(const Fixture&) = delete;
    Fixture& operator=(const Fixture&) = delete;

    fs::path root;
};

void positions_round_trip_per_path_and_mode() {
    const Fixture fixture;
    const auto data = fixture.root / L"data";
    const auto path = fixture.root / L"nested" / L"文档 🚀.md";
    const auto alias = fixture.root / L"NESTED" / L"unused" / L".." / L"文档 🚀.MD";
    const auto different = fixture.root / L"文档 🚀.md";
    const Position source{203, 181, 131, 52, 0.0f};
    const Position reading{5, 11, 4, 0, -0.375f};
    const Position beginning{};
    const platform::ReadingPositions store(data);

    require(!unwrap(store.load(path, Kind::source)) && !fs::exists(data));
    unwrap(store.record(path, Kind::source, source));
    require(!unwrap(store.load(path, Kind::reading)));
    unwrap(store.record(alias, Kind::reading, reading));
    unwrap(store.record(different, Kind::source, beginning));
    const platform::ReadingPositions next_instance(data);
    require(unwrap(next_instance.load(alias, Kind::source)) == source);
    require(unwrap(next_instance.load(path, Kind::reading)) == reading);
    require(unwrap(next_instance.load(different, Kind::source)) == beginning);
    require(!unwrap(next_instance.load(different, Kind::reading)));
    const Position moved{111, 102, 72, 0, 0.375f};
    unwrap(store.record(alias, Kind::reading, moved));
    require(unwrap(next_instance.load(path, Kind::reading)) == moved);
    require(unwrap(next_instance.load(path, Kind::source)) == source);
}

void position_document_limit_keeps_recent_records() {
    const Fixture fixture;
    const platform::ReadingPositions store(fixture.root / L"data");
    const auto file = [&](std::size_t value) { return fixture.root / (std::to_wstring(value) + L".md"); };
    const Position source{250, 250, 200, 0, 0.0f};
    constexpr auto limit = platform::maximum_reading_position_documents;
    for (std::size_t index = 0; index < limit; ++index) {
        unwrap(store.record(file(index), Kind::source, source));
    }
    const Position reading{160, 181, 140, 0, 1.75f};
    unwrap(store.record(file(0), Kind::reading, reading));
    unwrap(store.record(file(limit), Kind::reading, reading));
    require(unwrap(store.load(file(0), Kind::source)) == source);
    require(unwrap(store.load(file(0), Kind::reading)) == reading);
    require(!unwrap(store.load(file(1), Kind::source)));
    require(unwrap(store.load(file(2), Kind::source)) == source);
    require(unwrap(store.load(file(limit), Kind::reading)) == reading);
}

void invalid_input_retains_the_existing_position() {
    const Fixture fixture;
    const platform::ReadingPositions store(fixture.root / L"data");
    const auto path = fixture.root / L"one.md";
    const Position valid{2, 1, 10, 5, 0.5f};
    unwrap(store.record(path, Kind::reading, valid));
    const Position values[]{
        {-1, 0, 0, 0, 0.0f},
        {0, 0, std::numeric_limits<std::intptr_t>::max(), 0, 0.0f},
        {0, 0, 0, -1, 0.0f},
        {0, 0, 0, 0, std::numeric_limits<float>::infinity()},
        {0, 0, 0, 0, std::numeric_limits<float>::quiet_NaN()},
    };
    for (const auto position : values) {
        const auto stored = store.record(path, Kind::reading, position);
        require(!stored && stored.error().kind == doc::FileErrorKind::invalid_text);
    }
    require(!store.record({}, Kind::reading, valid));
    require(!store.record(fixture.root / L"invalid\nname.md", Kind::reading, valid));
    require(!store.record(path, static_cast<Kind>(-1), valid));
    require(!store.load(path, static_cast<Kind>(-1)));
    require(unwrap(store.load(path, Kind::reading)) == valid);
}

void storage_rejects_truncation_and_recovers_on_write() {
    const Fixture fixture;
    const auto path = fixture.root / L"one.md";
    const auto file = fixture.root / L"reading-positions.bin";
    const platform::ReadingPositions store(fixture.root);
    const Position valid{100, 50, 30, 2, 0.0f};
    unwrap(store.record(path, Kind::source, valid));
    fs::resize_file(file, fs::file_size(file) - 1);
    const auto broken = store.load(path, Kind::source);
    require(!broken && broken.error().kind == doc::FileErrorKind::invalid_text);
    unwrap(store.record(path, Kind::source, valid));
    require(unwrap(store.load(path, Kind::source)) == valid);
}

void storage_rejects_invalid_fields_and_unbounded_files() {
    const Fixture fixture;
    const auto path = fixture.root / L"one.md";
    const auto file = fixture.root / L"reading-positions.bin";
    const platform::ReadingPositions store(fixture.root);
    const Position reading{7, 2, 0, 0, 0.375f};
    unwrap(store.record(path, Kind::reading, reading));
    {
        std::fstream output(file, std::ios::in | std::ios::out | std::ios::binary);
        output.seekp(-4, std::ios::end);
        const std::string_view infinity("\x00\x00\x80\x7f", 4);
        output.write(infinity.data(), static_cast<std::streamsize>(infinity.size()));
        require(output.good());
    }
    const auto corrupt = store.load(path, Kind::reading);
    require(!corrupt && corrupt.error().kind == doc::FileErrorKind::invalid_text);
    fs::resize_file(file, 1024 * 1024);
    const auto oversized = store.load(path, Kind::reading);
    require(!oversized && oversized.error().kind == doc::FileErrorKind::too_large);
    unwrap(store.record(path, Kind::reading, reading));
    require(unwrap(store.load(path, Kind::reading)) == reading);
}

void failed_atomic_replacement_leaves_previous_positions() {
    const Fixture fixture;
    const auto path = fixture.root / L"one.md";
    const auto file = fixture.root / L"reading-positions.bin";
    const platform::ReadingPositions store(fixture.root);
    const Position original{100, 50, 30, 2, 0.0f};
    unwrap(store.record(path, Kind::source, original));
    const auto handle = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    require(handle != INVALID_HANDLE_VALUE);
    const auto unchanged = store.record(path, Kind::source, original);
    const auto written = store.record(path, Kind::source, {});
    CloseHandle(handle);
    require(unchanged.has_value());
    require(!written && written.error().kind == doc::FileErrorKind::io);
    require(unwrap(store.load(path, Kind::source)) == original);
}

void parallel_views_merge_position_changes() {
    const Fixture fixture;
    const auto data = fixture.root / L"data";
    const auto path = fixture.root / L"one.md";
    std::barrier rendezvous(2);
    const Position source{111, 117, 90, 7, 0.0f};
    const Position reading{153, 143, 91, 0, 3.75f};
    std::expected<void, doc::FileError> first_result;
    std::expected<void, doc::FileError> second_result;
    {
        const std::jthread first([&] {
            rendezvous.arrive_and_wait();
            first_result = platform::ReadingPositions(data).record(path, Kind::source, source);
        });
        const std::jthread second([&] {
            rendezvous.arrive_and_wait();
            second_result = platform::ReadingPositions(data).record(path, Kind::reading, reading);
        });
    }
    require(first_result && second_result);
    const platform::ReadingPositions store(data);
    require(unwrap(store.load(path, Kind::source)) == source);
    require(unwrap(store.load(path, Kind::reading)) == reading);
}

} // namespace

int main() {
    const std::pair<const char*, void(*)()> cases[]{
        {"Position history survives reopening and keeps mode and Unicode path identity", positions_round_trip_per_path_and_mode},
        {"The two view modes share one slot in the 128-document limit", position_document_limit_keeps_recent_records},
        {"Invalid position and path values do not alter records", invalid_input_retains_the_existing_position},
        {"Truncated storage is rejected and can be rebuilt", storage_rejects_truncation_and_recovers_on_write},
        {"Invalid rendered offsets and oversized history files cannot be loaded", storage_rejects_invalid_fields_and_unbounded_files},
        {"Atomic replacement failure preserves previous positions", failed_atomic_replacement_leaves_previous_positions},
        {"Parallel source and reader records merge without lost updates", parallel_views_merge_position_changes},
    };
    for (const auto& [name, test] : cases) {
        try {
            test();
            std::cout << "PASS " << name << '\n';
        } catch (const std::exception& error) {
            std::cerr << "FAIL " << name << ": " << error.what() << '\n';
            return EXIT_FAILURE;
        }
    }
    return EXIT_SUCCESS;
}
