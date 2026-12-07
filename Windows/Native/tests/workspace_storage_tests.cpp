#include "app/draft_recovery.h"
#include "app/workspace_history.h"
#include "platform/draft_store.h"
#include "platform/recent_documents.h"

#include <windows.h>
#include <objbase.h>

#include <atomic>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <source_location>
#include <stdexcept>
#include <thread>

namespace {

namespace fs = std::filesystem;
namespace doc = easymarkdown::document;
namespace platform = easymarkdown::platform;
namespace app = easymarkdown::app;
using namespace std::chrono_literals;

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
        wchar_t name[39]{};
        require(SUCCEEDED(CoCreateGuid(&id)) && StringFromGUID2(id, name, static_cast<int>(std::size(name))));
        directory = fs::temp_directory_path() / (std::wstring(L"easymarkdown-workspace-test-") + name);
        require(fs::create_directory(directory));
    }

    ~Fixture() {
        std::error_code error;
        fs::remove_all(directory, error);
    }

    Fixture(const Fixture&) = delete;
    Fixture& operator=(const Fixture&) = delete;

    fs::path directory;
};

const std::chrono::sys_seconds test_time = std::chrono::sys_days{2026y / std::chrono::December / 5d};

void draft_round_trip_and_baseline() {
    const Fixture fixture;
    const auto data = fixture.directory / L"data";
    const auto path = fixture.directory / L"文档 🚀.md";
    const platform::DraftStore store(data);
    require(!unwrap(store.load(path)));
    require(!unwrap(store.remove(path, {})));
    require(!fs::exists(data));
    const auto disk_version = unwrap(doc::save_file(path, "# baseline\n", {}, std::nullopt)).version;
    const doc::DocumentFormat format{doc::TextEncoding::utf16_be, doc::LineEnding::crlf};
    const auto revision = unwrap(store.save(path, "# 草稿 🚀\r\n未保存", format, disk_version, test_time));
    const auto external_version = unwrap(doc::save_file(path, "# external\n", {}, disk_version)).version;
    require(external_version != disk_version);
    const auto draft = unwrap(platform::DraftStore(data).load(path));
    require(draft.has_value());
    require(draft->revision == revision && draft->saved_at == test_time);
    require(draft->text == "# 草稿 🚀\r\n未保存" && draft->baseline == disk_version);
    require(draft->format.encoding == doc::TextEncoding::utf16_be && draft->format.line_ending == doc::LineEnding::crlf);
    require(unwrap(doc::read_file(path)).text == "# external\n");
    require(!doc::save_file(path, draft->text, draft->format, draft->baseline));
}

void draft_identity_and_guarded_remove() {
    const Fixture fixture;
    const auto data = fixture.directory / L"data";
    const auto target = fixture.directory / L"nested" / L"one.md";
    const auto alias = fixture.directory / L"NESTED" / L"other" / L".." / L"ONE.md";
    const auto other = fixture.directory / L"one.md";
    const platform::DraftStore store(data);
    const auto initial = unwrap(store.save(target, "first", {}, {}, test_time));
    const auto latest = unwrap(store.save(alias, "latest", {}, {}, test_time));
    std::ignore = unwrap(store.save(other, "other", {}, {}, test_time));
    require(initial != latest);
    require(!unwrap(store.remove(target, initial)));
    require(unwrap(store.load(target))->text == "latest");
    require(unwrap(store.remove(target, latest)));
    require(!unwrap(store.remove(target, latest)) && !unwrap(store.load(alias)));
    require(unwrap(store.load(other))->text == "other");
}

void draft_baselines_for_one_path_remain_independent() {
    const Fixture fixture;
    const auto root = fixture.directory / L"data";
    const auto target = fixture.directory / L"one.md";
    const platform::DraftStore store(root);
    const doc::FileVersion first_disk{1};
    const doc::FileVersion second_disk{2};
    const auto first = unwrap(store.save(target, "based on first", {}, first_disk, test_time));
    const auto second = unwrap(store.save(target, "based on second", {}, second_disk, test_time + 1s));
    require(unwrap(store.load(target))->revision == second);
    require(unwrap(store.remove(target, second)));
    const auto prior = unwrap(store.load(target));
    require(prior && prior->revision == first && prior->baseline == first_disk && prior->text == "based on first");
    require(unwrap(store.remove(target, first)));
    require(!unwrap(store.load(target)));
}

void draft_rejects_bad_or_large_input() {
    const Fixture fixture;
    const auto target = fixture.directory / L"doc.md";
    const platform::DraftStore store(fixture.directory / L"data");
    const auto revision = unwrap(store.save(target, "existing", {}, {}, test_time));
    const auto binary = store.save(target, std::string_view("ab\0cd", 5), {}, {}, test_time);
    require(!binary && binary.error().kind == doc::FileErrorKind::invalid_text);
    const auto invalid = store.save(target, "\xc0\xaf", {}, {}, test_time);
    require(!invalid && invalid.error().kind == doc::FileErrorKind::invalid_text);
    const doc::DocumentFormat invalid_format{doc::TextEncoding::utf8, static_cast<doc::LineEnding>(-1)};
    require(!store.save(target, "valid", invalid_format, {}, test_time));
    const auto big = store.save(target, std::string(platform::maximum_draft_text_bytes + 1, 'x'), {}, {}, test_time);
    require(!big && big.error().kind == doc::FileErrorKind::too_large);
    require(!store.save({}, "invalid path", {}, {}, test_time));
    require(unwrap(store.load(target))->revision == revision);
}

void draft_recovery_decision() {
    const Fixture fixture;
    const platform::DraftStore store(fixture.directory / L"data");
    const auto target = fixture.directory / L"doc.md";
    const auto original = unwrap(doc::save_file(target, "original", {}, std::nullopt)).version;
    const auto disk = unwrap(doc::read_file(target));
    require(!unwrap(app::inspect_recovery(store, target, &disk)));

    const auto same_text = unwrap(store.save(target, disk.text, disk.format, original, test_time));
    require(!unwrap(app::inspect_recovery(store, target, &disk)));
    require(unwrap(store.load(target))->revision == same_text);

    const auto changed_text = unwrap(store.save(target, "draft", disk.format, original, test_time));
    const auto recover = unwrap(app::inspect_recovery(store, target, &disk));
    require(recover && recover->disk_state == app::RecoveryDiskState::unchanged && recover->draft.revision == changed_text);
    const auto other = unwrap(doc::save_file(target, "other", {}, original)).version;
    const auto external = unwrap(doc::read_file(target));
    const auto conflict = unwrap(app::inspect_recovery(store, target, &external));
    require(conflict && conflict->disk_state == app::RecoveryDiskState::changed);
    require(conflict->draft.baseline == original && external.version == other);
    require(unwrap(app::inspect_recovery(store, target, nullptr))->disk_state == app::RecoveryDiskState::missing);
    const auto newest = unwrap(store.save(target, "newest", disk.format, original, test_time + 1s));
    require(!unwrap(app::discard_draft_recovery(store, target, *recover)));
    require(unwrap(store.load(target))->revision == newest);
    const auto newest_recovery = unwrap(app::inspect_recovery(store, target, &external));
    require(unwrap(app::discard_draft_recovery(store, target, *newest_recovery)));
    require(!unwrap(store.load(target)));
}

void draft_expiration_and_disk_budget() {
    const Fixture fixture;
    const auto root = fixture.directory / L"data";
    const auto old = fixture.directory / L"doc1.md";
    const auto fresh = fixture.directory / L"doc2.md";
    const auto other = fixture.directory / L"doc3.md";
    const platform::DraftStore initial_store(root);
    const std::string text(250, 'x');
    std::ignore = unwrap(initial_store.save(old, text, {}, {}, test_time - std::chrono::days{31}));
    const auto fresh_revision = unwrap(initial_store.save(fresh, text, {}, {}, test_time));
    std::uintmax_t two_drafts_size = 0;
    for (const auto& file : fs::directory_iterator(root / L"Drafts")) {
        if (file.path().extension() == L".draft") {
            two_drafts_size += file.file_size();
        }
    }
    const platform::DraftStore store(root, {two_drafts_size, std::chrono::days{30}});
    require(unwrap(store.load(old)).has_value());
    const auto marker = root / L"Drafts" / L"other-file.txt";
    std::ofstream(marker) << "keep";
    std::ignore = unwrap(store.save(other, text, {}, {}, test_time));
    require(!unwrap(store.load(old)));
    require(unwrap(store.load(fresh))->revision == fresh_revision && fs::exists(marker));
    const auto over = store.save(fresh, std::string(1000, 'y'), {}, {}, test_time);
    require(!over && over.error().kind == doc::FileErrorKind::too_large);
    require(unwrap(store.load(fresh))->text == text);
    require(unwrap(store.load(other))->text == text);
}

void draft_recognizes_corruption() {
    const Fixture fixture;
    const auto root = fixture.directory / L"data";
    const auto target = fixture.directory / L"document.md";
    const platform::DraftStore store(root);
    std::ignore = unwrap(store.save(target, "existing", {}, {}, test_time));
    for (const auto& file : fs::directory_iterator(root / L"Drafts")) {
        if (file.path().extension() == L".draft") {
            std::ofstream(file.path(), std::ios::binary | std::ios::trunc) << "invalid data";
        }
    }
    const auto bad = store.load(target);
    require(!bad && bad.error().kind == doc::FileErrorKind::invalid_text);
}

void draft_recovery_after_interrupted_write() {
    const Fixture fixture;
    const auto root = fixture.directory / L"data";
    const auto target = fixture.directory / L"document.md";
    const platform::DraftStore store(root);
    const auto revision = unwrap(store.save(target, "first", {}, {}, test_time));
    const auto pending = root / L"Drafts" / L"draft-pending.tmp";
    std::ofstream(pending) << "staged before process interruption";
    require(unwrap(platform::DraftStore(root).load(target))->revision == revision);

    HANDLE handle = INVALID_HANDLE_VALUE;
    for (const auto& file : fs::directory_iterator(pending.parent_path())) {
        if (file.path().extension() == L".draft") {
            handle = CreateFileW(file.path().c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                FILE_ATTRIBUTE_NORMAL, nullptr);
        }
    }
    require(handle != INVALID_HANDLE_VALUE);
    const auto blocked = store.save(target, "second", {}, {}, test_time);
    CloseHandle(handle);
    require(!blocked && blocked.error().kind == doc::FileErrorKind::io);
    require(unwrap(platform::DraftStore(root).load(target))->revision == revision);
    require(!fs::exists(pending));
    const auto latest = unwrap(store.save(target, "third", {}, {}, test_time));
    require(unwrap(platform::DraftStore(root).load(target))->revision == latest);
}

void draft_concurrent_writes_are_readable() {
    const Fixture fixture;
    const auto root = fixture.directory / L"data";
    const auto target = fixture.directory / L"document.md";
    const platform::DraftStore store(root);
    const std::string left(64 * 1024, 'a');
    const std::string right(64 * 1024, 'b');
    std::atomic<bool> failed{false};
    const auto write = [&](const std::string& value) {
        for (int write = 0; write < 6; ++write) {
            if (!platform::DraftStore(root).save(target, value, {}, {}, test_time)) {
                failed = true;
            }
        }
    };
    {
        const std::jthread first(write, std::cref(left));
        const std::jthread second(write, std::cref(right));
        for (int read = 0; read < 10; ++read) {
            const auto draft = unwrap(store.load(target));
            require(!draft || draft->text == left || draft->text == right);
        }
    }
    require(!failed && unwrap(store.load(target)).has_value());
}

void recents_persist_and_reorder() {
    const Fixture fixture;
    const auto root = fixture.directory / L"data";
    const platform::RecentDocuments store(root);
    const auto one = fixture.directory / L"性能 🚀.md";
    const auto two = fixture.directory / L"two.txt";
    require(unwrap(store.list()).empty() && !fs::exists(root));
    unwrap(store.record(one));
    unwrap(store.record(two));
    unwrap(store.record(fixture.directory / L"any" / L".." / L"性能 🚀.MD"));
    const auto list = unwrap(platform::RecentDocuments(root).list());
    require(list.size() == 2 && list[0].stem() == one.stem() && list[1] == two);
    unwrap(store.clear());
    require(unwrap(platform::RecentDocuments(root).list()).empty());
}

void parallel_recent_writers_and_list_limit() {
    const Fixture fixture;
    const auto root = fixture.directory / L"data";
    const platform::RecentDocuments store(root);
    std::atomic<int> failed{0};
    const auto writer = [&](int first) {
        for (int i = first; i < first + 6; ++i) {
            const auto path = fixture.directory / (std::to_wstring(i) + L".md");
            if (!platform::RecentDocuments(root).record(path)) {
                ++failed;
            }
        }
    };
    {
        const std::jthread first(writer, 0);
        const std::jthread second(writer, 6);
    }
    require(failed == 0 && unwrap(store.list()).size() == platform::maximum_recent_documents);
    const auto next = fixture.directory / L"new.md";
    unwrap(store.record(next));
    const auto list = unwrap(store.list());
    require(list.size() == platform::maximum_recent_documents && list.front() == next);
}

void recents_rejects_malformed_record() {
    const Fixture fixture;
    const platform::RecentDocuments store(fixture.directory);
    std::ofstream(fixture.directory / L"recent-documents.bin", std::ios::binary) << "invalid data";
    const auto bad = store.list();
    require(!bad && bad.error().kind == doc::FileErrorKind::invalid_text);
    const auto path = fixture.directory / L"document.md";
    unwrap(store.record(path));
    require(unwrap(store.list()) == std::vector{path});
}

void workspace_storage_reports_bad_locations() {
    const Fixture fixture;
    require(!platform::DraftStore({}).load(fixture.directory / L"a.md"));
    require(!platform::RecentDocuments({}).list());
    const auto data_file = fixture.directory / L"not-a-directory";
    std::ofstream(data_file) << "keep";
    const auto path = fixture.directory / L"a.md";
    require(!platform::DraftStore(data_file).save(path, "text", {}, {}, test_time));
    require(!platform::RecentDocuments(data_file).record(path));
    require(!platform::RecentDocuments(fixture.directory).record(fs::path(L"unsupported\nname.md")));
    require(fs::is_regular_file(data_file));
}

void history_debounces_and_discards_latest_draft() {
    const Fixture fixture;
    const auto root = fixture.directory / L"data";
    const auto target = fixture.directory / L"doc.md";
    app::WorkspaceHistory history(root);
    const app::WorkspaceHistory::TimePoint start{};
    require(!history.edited(true, start));
    history.attach(target, {}, {});
    int calls = 0;
    const app::WorkspaceHistory::Snapshot write = [&calls] {
        ++calls;
        return std::string("edited text");
    };
    require(history.edited(true, start) == start + 500ms);
    require(history.edited(true, start + 400ms) == start + 900ms);
    require(history.edited(true, start + 800ms) == start + 1300ms);
    require(history.edited(true, start + 1200ms) == start + 1700ms);
    require(history.edited(true, start + 1600ms) == start + 2s);
    require(unwrap(history.flush_if_due(start + 1999ms, write)) == start + 2s);
    require(calls == 0 && !unwrap(history.drafts().load(target)));
    require(unwrap(history.flush_if_due(start + 2s, write)).has_value());
    require(calls == 1);
    unwrap(history.discard());
    require(!unwrap(history.drafts().load(target)));
    require(!unwrap(history.flush_if_due(start + 3s, write)));
}

void history_failed_flush_leaves_new_edit_scheduled() {
    const Fixture fixture;
    const auto unavailable = fixture.directory / L"data-is-a-file";
    std::ofstream(unavailable) << "keep";
    app::WorkspaceHistory history(unavailable);
    const app::WorkspaceHistory::TimePoint start{};
    const app::WorkspaceHistory::Snapshot text = [] { return std::string("draft"); };
    history.attach(fixture.directory / L"doc.md", {}, {});
    require(history.edited(true, start) == start + 500ms);
    require(unwrap(history.flush_if_due(start + 500ms, text)).has_value());
    require(history.edited(true, start + 550ms).has_value());
    for (const auto deadline = std::chrono::steady_clock::now() + 2s; std::chrono::steady_clock::now() < deadline;) {
        const auto result = history.flush_if_due(start + 600ms, text);
        if (!result) {
            require(result.error().kind == doc::FileErrorKind::io);
            require(history.next_flush(start + 600ms) == start + 1050ms);
            return;
        }
        std::this_thread::sleep_for(10ms);
    }
    require(false);
}

void history_preserves_other_revisions_and_rebinds() {
    const Fixture fixture;
    const auto root = fixture.directory / L"data";
    const auto first = fixture.directory / L"one.md";
    const auto second = fixture.directory / L"two.md";
    app::WorkspaceHistory history(root);
    const app::WorkspaceHistory::TimePoint start{};
    const auto one = unwrap(history.drafts().save(first, "one", {}, {}, test_time));
    const auto two = unwrap(history.drafts().save(second, "two", {}, {}, test_time));
    history.attach(first, {}, {}, one);
    const auto foreign = unwrap(history.drafts().save(first, "newer", {}, {}, test_time));
    unwrap(history.saved(second, {doc::TextEncoding::utf16_le, doc::LineEnding::lf}, {}));
    require(unwrap(history.drafts().load(first))->revision == foreign);
    require(unwrap(history.drafts().load(second))->revision == two);

    require(history.edited(true, start) == start + 500ms);
    std::ignore = unwrap(history.flush_if_due(start + 500ms, [] { return std::string("local"); }));
    history.detach();
    const auto stored = unwrap(history.drafts().load(second));
    require(stored->text == "local" && stored->format.encoding == doc::TextEncoding::utf16_le);
    require(unwrap(history.drafts().load(first))->revision == foreign);
}

void history_populates_recent_menu() {
    const Fixture fixture;
    const app::WorkspaceHistory history(fixture.directory / L"data");
    const auto one = fixture.directory / L"first" / L"A & B.md";
    const auto two = fixture.directory / L"second" / L"A & B.md";
    constexpr unsigned short first_id = 4200;
    constexpr unsigned short clear_id = 4220;
    const auto menu = CreatePopupMenu();
    require(menu != nullptr);
    try {
        require(unwrap(history.populate_recent_menu(menu, first_id, clear_id)).empty());
        require(GetMenuItemCount(menu) == 1 && (GetMenuState(menu, 0, MF_BYPOSITION) & MF_GRAYED));
        unwrap(history.recent().record(one));
        unwrap(history.recent().record(two));
        require(unwrap(history.populate_recent_menu(menu, first_id, clear_id)) == std::vector{two, one});
        require(GetMenuItemCount(menu) == 4 && GetMenuItemID(menu, 0) == first_id && GetMenuItemID(menu, 3) == clear_id);
        wchar_t title[256]{};
        const auto count = GetMenuStringW(menu, first_id, title, static_cast<int>(std::size(title)), MF_BYCOMMAND);
        const std::wstring_view label(title, static_cast<std::size_t>(count));
        require(label.find(L"A && B.md") != std::wstring_view::npos && label.find(L"second") != std::wstring_view::npos);
        require(!history.populate_recent_menu(menu, first_id, first_id));
        unwrap(history.recent().clear());
        require(unwrap(history.populate_recent_menu(menu, first_id, clear_id)).empty());
        require(GetMenuItemCount(menu) == 1);
    } catch (...) {
        DestroyMenu(menu);
        throw;
    }
    DestroyMenu(menu);
}

} // namespace

int main() {
    const std::pair<const char*, void(*)()> cases[]{
        {"Draft preserves source format, text, and old disk fingerprint", draft_round_trip_and_baseline},
        {"Draft path identity and conditional removal", draft_identity_and_guarded_remove},
        {"Drafts of different on-disk versions of the same path remain independent", draft_baselines_for_one_path_remain_independent},
        {"Draft write validation keeps the prior entry", draft_rejects_bad_or_large_input},
        {"Draft recovery keeps the old disk fingerprint when the document has changed", draft_recovery_decision},
        {"Draft expiry and total budget protect other entries", draft_expiration_and_disk_budget},
        {"Malformed draft cannot be loaded", draft_recognizes_corruption},
        {"Interrupted or failed draft replacement preserves the prior entry", draft_recovery_after_interrupted_write},
        {"Concurrent draft readers observe complete writes", draft_concurrent_writes_are_readable},
        {"Recent files persist, deduplicate, reorder, and clear", recents_persist_and_reorder},
        {"Concurrent recent file writes preserve entries up to the limit", parallel_recent_writers_and_list_limit},
        {"Recent record recovers from malformed storage", recents_rejects_malformed_record},
        {"Invalid storage and document paths do not write records", workspace_storage_reports_bad_locations},
        {"Draft queue debounces edits and clears the latest successful revision", history_debounces_and_discards_latest_draft},
        {"A newer draft stays scheduled after a background write fails", history_failed_flush_leaves_new_edit_scheduled},
        {"Saving a copy rebinds history without deleting an unrelated draft", history_preserves_other_revisions_and_rebinds},
        {"Recent menu reflects current paths and escapes file name mnemonics", history_populates_recent_menu},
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
