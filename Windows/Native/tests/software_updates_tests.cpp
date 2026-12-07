#include "app/software_updates_job.h"
#include "platform/localization.h"
#include "platform/preferences.h"

#include <bcrypt.h>
#include <commctrl.h>
#include <objbase.h>
#include <oleacc.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <iostream>
#include <memory>
#include <mutex>
#include <source_location>
#include <stdexcept>
#include <utility>

#pragma comment(linker, "/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' " \
    "version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

namespace {

namespace app = easymarkdown::app;
namespace controller = app::software_update_detail;
namespace updates = easymarkdown::platform::updates;
namespace fs = std::filesystem;
using namespace std::chrono_literals;

constexpr updates::P256PublicKey test_key{
    0xd8, 0x06, 0xc5, 0x53, 0x31, 0xbf, 0x6c, 0x9b, 0x80, 0xa6, 0x21, 0x4b, 0x84, 0x1b, 0x92, 0x86,
    0x14, 0x2e, 0x4b, 0x52, 0xd2, 0xf8, 0x48, 0x51, 0xa3, 0xc0, 0x8d, 0x71, 0xa3, 0x76, 0x64, 0x35,
    0xaf, 0x50, 0xca, 0x53, 0xfe, 0xa1, 0x59, 0x05, 0x7b, 0x76, 0x06, 0x82, 0x8d, 0xbb, 0x87, 0x9c,
    0x42, 0xce, 0x3b, 0xbc, 0x97, 0x2a, 0xf2, 0xe8, 0x18, 0xec, 0xab, 0xfa, 0xc0, 0xcc, 0x2b, 0xa4,
};
constexpr std::string_view test_feed = "EasyMarkdown-Windows-Update-v1\n"
    "0.1.47\t48\tx64\t10.0.19045\t3\tba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad\n"
    "signature\t17e0ca76e76f934169dd795c80df06220506f3a4cddb0ac0c19fe855867fa64d4d"
    "715662ddd1183d7a1075964bb0fcb8ed7243b765fe4846e1b76b8c5027deb0\n";
constexpr std::string_view package_asset =
    "https://github.com/OldSixYao/EasyMarkdown/releases/download/v0.1.47/EasyMarkdown-0.1.47-windows-x64.zip";
constexpr std::string_view notes_asset =
    "https://github.com/OldSixYao/EasyMarkdown/releases/download/v0.1.47/EasyMarkdown-0.1.47-windows-x64-notes-v1.txt";
constexpr std::string_view sample_digest = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
constexpr std::wstring_view visible_notes = L"• 文件保存更可靠。\n• <按原文显示>";

constexpr updates::UpdateTarget older{{0, 1, 46, 47}, updates::Architecture::x64, {10, 0, 19045}};
constexpr updates::UpdateTarget current{{0, 1, 47, 48}, updates::Architecture::x64, {10, 0, 19045}};
constexpr auto test_time = std::chrono::sys_days{2026y / 12 / 5} + 8h;

void require(bool result, const std::source_location& where = std::source_location::current()) {
    if (!result) {
        throw std::runtime_error(std::string(where.file_name()) + ':' + std::to_string(where.line()));
    }
}

struct CloseAlgorithm {
    void operator()(BCRYPT_ALG_HANDLE handle) const noexcept { BCryptCloseAlgorithmProvider(handle, 0); }
};

struct DestroyKey {
    void operator()(BCRYPT_KEY_HANDLE handle) const noexcept { BCryptDestroyKey(handle); }
};

class NotesSigner {
public:
    NotesSigner() {
        BCRYPT_ALG_HANDLE algorithm{};
        require(BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0)));
        algorithm_.reset(algorithm);
        BCRYPT_KEY_HANDLE key{};
        require(BCRYPT_SUCCESS(BCryptGenerateKeyPair(algorithm_.get(), &key, 256, 0)));
        key_.reset(key);
        require(BCRYPT_SUCCESS(BCryptFinalizeKeyPair(key_.get(), 0)));
    }

    updates::P256PublicKey public_key() const {
        updates::P256PublicKey result{};
        std::array<unsigned char, sizeof(BCRYPT_ECCKEY_BLOB) + result.size()> blob{};
        ULONG size{};
        require(BCRYPT_SUCCESS(BCryptExportKey(key_.get(), nullptr, BCRYPT_ECCPUBLIC_BLOB,
            blob.data(), static_cast<ULONG>(blob.size()), &size, 0)) && size == blob.size());
        std::copy_n(blob.begin() + sizeof(BCRYPT_ECCKEY_BLOB), result.size(), result.begin());
        return result;
    }

    std::string sign(std::string payload) const {
        std::array<unsigned char, 32> digest{};
        require(BCRYPT_SUCCESS(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
            reinterpret_cast<unsigned char*>(payload.data()), static_cast<ULONG>(payload.size()),
            digest.data(), static_cast<ULONG>(digest.size()))));
        std::array<unsigned char, 64> signature{};
        ULONG size{};
        require(BCRYPT_SUCCESS(BCryptSignHash(key_.get(), nullptr, digest.data(), static_cast<ULONG>(digest.size()),
            signature.data(), static_cast<ULONG>(signature.size()), &size, 0)) && size == signature.size());
        payload.append("signature\t");
        constexpr std::string_view digits = "0123456789abcdef";
        for (const auto byte : signature) {
            payload.push_back(digits[byte >> 4]);
            payload.push_back(digits[byte & 15]);
        }
        payload.push_back('\n');
        return payload;
    }

    std::string feed() const {
        return sign(std::string("EasyMarkdown-Windows-Update-v1\n0.1.47\t48\tx64\t10.0.19045\t3\t")
            .append(sample_digest).append("\n"));
    }

    std::string notes() const {
        return sign(std::string("EasyMarkdown-Windows-Notes-v1\n0.1.47\t48\tx64\t")
            .append(sample_digest).append("\n").append("• 文件保存更可靠。\n• <按原文显示>\n"));
    }

private:
    std::unique_ptr<void, CloseAlgorithm> algorithm_;
    std::unique_ptr<void, DestroyKey> key_;
};

class Fixture {
public:
    Fixture() : root_(fs::canonical(fs::temp_directory_path())) {
        GUID token{};
        wchar_t guid[39]{};
        require(SUCCEEDED(CoCreateGuid(&token)) && StringFromGUID2(token, guid, static_cast<int>(std::size(guid))));
        path = root_ / (std::wstring(L"EasyMarkdown-update-ui-test-") + guid);
        require(fs::create_directory(path));
    }
    ~Fixture() {
        std::error_code error;
        const auto resolved = fs::canonical(path, error);
        if (!error && resolved == path && resolved.parent_path() == root_) {
            fs::remove_all(resolved, error);
        }
    }

    fs::path path;

private:
    fs::path root_;
};

class Pause {
public:
    void wait(std::stop_token stop, updates::UpdateDeadline deadline) {
        entered = true;
        std::unique_lock lock(mutex_);
        changed_.wait_until(lock, stop, deadline, [this] { return released_; });
    }

    void release() {
        {
            std::lock_guard lock(mutex_);
            released_ = true;
        }
        changed_.notify_all();
    }

    std::atomic<bool> entered{};

private:
    std::mutex mutex_;
    std::condition_variable_any changed_;
    bool released_{};
};

class LocalResponse final : public updates::UpdateResponse {
public:
    explicit LocalResponse(std::string bytes, std::shared_ptr<Pause> pause, unsigned status = 200)
        : bytes_(std::move(bytes)), pause_(std::move(pause)), headers_{.status = status, .content_length = bytes_.size()} {}

    const updates::UpdateHttpHeaders& headers() const noexcept override { return headers_; }

    std::expected<std::size_t, updates::TransportError> read(std::span<std::byte> destination,
        std::stop_token stop, updates::UpdateDeadline deadline) override {
        if (pause_ && cursor_ == 1) {
            pause_->wait(stop, deadline);
        }
        if (stop.stop_requested()) {
            return std::unexpected(updates::TransportError{updates::TransportErrorKind::canceled});
        }
        const auto size = std::min({std::size_t{1}, bytes_.size() - cursor_, destination.size()});
        std::memcpy(destination.data(), bytes_.data() + cursor_, size);
        cursor_ += size;
        return size;
    }

private:
    std::string bytes_;
    std::shared_ptr<Pause> pause_;
    updates::UpdateHttpHeaders headers_;
    std::size_t cursor_{};
};

class LocalTransport final : public updates::UpdateTransport {
public:
    std::expected<std::unique_ptr<updates::UpdateResponse>, updates::TransportError> get(std::string_view url,
        std::stop_token, updates::UpdateDeadline) override {
        if (url == updates::feed_url) {
            ++feed_requests;
            if (fail_feed) {
                return std::unexpected(updates::TransportError{updates::TransportErrorKind::network});
            }
            return std::make_unique<LocalResponse>(feed, pause_feed);
        }
        if (url == notes_asset) {
            ++notes_requests;
            if (!notes) {
                return std::make_unique<LocalResponse>(std::string{}, nullptr, 404);
            }
            return std::make_unique<LocalResponse>(*notes, pause_notes);
        }
        require(url == package_asset);
        ++package_requests;
        return std::make_unique<LocalResponse>(package, pause_package);
    }

    std::string feed{test_feed};
    std::string package{"abc"};
    std::optional<std::string> notes;
    std::shared_ptr<Pause> pause_feed;
    std::shared_ptr<Pause> pause_package;
    std::shared_ptr<Pause> pause_notes;
    std::atomic<int> feed_requests{};
    std::atomic<int> package_requests{};
    std::atomic<int> notes_requests{};
    bool fail_feed{};
};

template<typename Predicate>
void wait_until(controller::UpdateJob& job, Predicate done) {
    const auto end = std::chrono::steady_clock::now() + 3s;
    do {
        job.poll();
        if (done()) {
            return;
        }
        std::this_thread::sleep_for(5ms);
    } while (std::chrono::steady_clock::now() < end);
    require(false);
}

void settle(controller::UpdateJob& job) {
    wait_until(job, [&job] { return !job.running(); });
}

void disabled_without_release_key() {
    Fixture fixture;
    const auto transport = std::make_shared<LocalTransport>();
    controller::UpdateJob job(fixture.path, std::nullopt, older, transport);
    require(!job.configured());
    require(!job.begin_check(controller::CheckKind::explicit_request, test_time));
    require(!job.begin_check(controller::CheckKind::daily, test_time));
    require(!job.begin_download());
    require(transport->feed_requests == 0 && transport->package_requests == 0);
    require(!job.last_check());
}

void explicit_download_verifies_and_transfers_ownership() {
    Fixture fixture;
    const auto transport = std::make_shared<LocalTransport>();
    const auto pause = std::make_shared<Pause>();
    transport->pause_package = pause;
    controller::UpdateJob job(fixture.path, test_key, older, transport);
    require(job.configured() && job.begin_check(controller::CheckKind::explicit_request, test_time));
    require(!job.begin_check(controller::CheckKind::explicit_request, test_time));
    settle(job);
    require(job.phase() == controller::UpdatePhase::available && job.offer()->version == current.installed);
    require(job.offer()->package_bytes == 3 && transport->package_requests == 0);
    require(job.offer()->release_notes.empty() && transport->notes_requests == 1);
    require(!job.take_ready());
    require(job.begin_download());
    wait_until(job, [&] { return pause->entered.load(); });
    require(job.progress().received == 1 && job.progress().total == 3);
    pause->release();
    settle(job);
    require(job.phase() == controller::UpdatePhase::ready);
    auto ready = job.take_ready();
    require(ready && ready->signed_feed == test_feed && ready->release.version() == current.installed);
    const auto path = ready->package.path();
    require(fs::is_regular_file(path) && updates::verify_package(ready->release, path).has_value());
    require(job.phase() == controller::UpdatePhase::idle && !job.take_ready());
    ready.reset();
    require(!fs::exists(path) && !fs::exists(path.parent_path()));
}

void offers_only_verified_notes_and_falls_back_to_the_old_download() {
    Fixture fixture;
    const NotesSigner signer;
    const auto transport = std::make_shared<LocalTransport>();
    transport->feed = signer.feed();
    transport->notes = signer.notes();
    controller::UpdateJob job(fixture.path, signer.public_key(), older, transport);
    require(job.begin_check(controller::CheckKind::explicit_request, test_time));
    settle(job);
    require(job.phase() == controller::UpdatePhase::available && job.offer()->release_notes == visible_notes);
    require(transport->notes_requests == 1 && transport->package_requests == 0);

    const auto different_key = NotesSigner{}.notes();
    const std::optional<std::string> ignored[] = {"not signed", different_key, std::nullopt};
    for (const auto& notes : ignored) {
        transport->notes = notes;
        require(job.begin_check(controller::CheckKind::explicit_request, test_time + 1s));
        settle(job);
        require(job.phase() == controller::UpdatePhase::available && job.offer()->release_notes.empty());
    }
    require(transport->notes_requests == 4 && job.begin_download());
    settle(job);
    require(job.phase() == controller::UpdatePhase::ready && transport->package_requests == 1);

    transport->notes = signer.notes();
    require(job.begin_check(controller::CheckKind::explicit_request, test_time + 2s));
    settle(job);
    require(job.phase() == controller::UpdatePhase::available && job.offer()->release_notes == visible_notes);
    require(transport->notes_requests == 5 && transport->package_requests == 1);
}

void cancellation_while_receiving_notes_suppresses_the_offer() {
    Fixture fixture;
    const NotesSigner signer;
    const auto transport = std::make_shared<LocalTransport>();
    transport->feed = signer.feed();
    transport->notes = signer.notes();
    transport->pause_notes = std::make_shared<Pause>();
    controller::UpdateJob job(fixture.path, signer.public_key(), older, transport);
    require(job.begin_check(controller::CheckKind::explicit_request, test_time));
    wait_until(job, [&] { return transport->pause_notes->entered.load(); });
    job.cancel();
    settle(job);
    require(job.phase() == controller::UpdatePhase::canceled && !job.offer() && transport->package_requests == 0);
    transport->pause_notes.reset();
    require(job.begin_check(controller::CheckKind::explicit_request, test_time + 1s));
    settle(job);
    require(job.phase() == controller::UpdatePhase::available && job.offer()->release_notes == visible_notes);
}

void verifies_signatures_and_reports_current_version() {
    Fixture fixture;
    auto transport = std::make_shared<LocalTransport>();
    controller::UpdateJob job(fixture.path, test_key, current, transport);
    require(job.begin_check(controller::CheckKind::explicit_request, test_time));
    settle(job);
    require(job.phase() == controller::UpdatePhase::up_to_date);
    require(!job.offer() && !job.begin_download() && transport->notes_requests == 0);

    transport->feed[25] = 'X';
    require(job.begin_check(controller::CheckKind::explicit_request, test_time + 1s));
    settle(job);
    require(job.phase() == controller::UpdatePhase::failed && job.failure() == controller::UpdateFailure::signature);
    require(transport->package_requests == 0 && transport->notes_requests == 0);
}

void rejects_same_size_package_damage_and_leaves_no_package() {
    Fixture fixture;
    const auto transport = std::make_shared<LocalTransport>();
    transport->package = "abd";
    controller::UpdateJob job(fixture.path, test_key, older, transport);
    require(job.begin_check(controller::CheckKind::explicit_request, test_time));
    settle(job);
    require(job.begin_download());
    settle(job);
    require(job.phase() == controller::UpdatePhase::failed && job.failure() == controller::UpdateFailure::package);
    require(!job.take_ready() && fs::is_empty(fixture.path / L"Updates"));
}

void cancel_interrupts_check_or_package_and_discards_results() {
    Fixture fixture;
    const auto transport = std::make_shared<LocalTransport>();
    const auto pause = std::make_shared<Pause>();
    transport->pause_feed = pause;
    controller::UpdateJob job(fixture.path, test_key, older, transport);
    require(job.begin_check(controller::CheckKind::explicit_request, test_time));
    wait_until(job, [&] { return pause->entered.load(); });
    job.cancel();
    settle(job);
    require(job.phase() == controller::UpdatePhase::canceled && !job.offer());

    transport->pause_feed.reset();
    const auto downloading = std::make_shared<Pause>();
    transport->pause_package = downloading;
    require(job.begin_check(controller::CheckKind::explicit_request, test_time));
    settle(job);
    require(job.begin_download());
    wait_until(job, [&] { return downloading->entered.load(); });
    job.cancel();
    settle(job);
    require(job.phase() == controller::UpdatePhase::canceled && !job.take_ready());
    require(fs::is_empty(fixture.path / L"Updates"));
}

void daily_interval_is_shared_and_failures_throttled() {
    Fixture fixture;
    const auto transport = std::make_shared<LocalTransport>();
    transport->fail_feed = true;
    controller::UpdateJob first(fixture.path, test_key, older, transport);
    controller::UpdateJob concurrent(fixture.path, test_key, older, transport);
    require(first.daily_check_due(test_time) && concurrent.daily_check_due(test_time));
    require(first.begin_check(controller::CheckKind::daily, test_time));
    settle(first);
    require(first.phase() == controller::UpdatePhase::failed && first.failure() == controller::UpdateFailure::network);
    require(first.last_check() == test_time && transport->feed_requests == 1);
    require(!first.daily_check_due(test_time + 24h - 1s));
    require(first.daily_check_due(test_time + 24h));

    require(concurrent.begin_check(controller::CheckKind::daily, test_time + 1s));
    settle(concurrent);
    require(concurrent.phase() == controller::UpdatePhase::idle && transport->feed_requests == 1);
    require(concurrent.last_check() == test_time);
    controller::UpdateJob restarted(fixture.path, test_key, older, transport);
    require(restarted.last_check() == test_time && !restarted.begin_check(controller::CheckKind::daily, test_time + 1h));
    require(restarted.begin_check(controller::CheckKind::explicit_request, test_time + 1h));
    settle(restarted);
    require(restarted.last_check() == test_time + 1h && transport->feed_requests == 2);
}

void reports_staging_failure_and_inconsistent_download() {
    Fixture fixture;
    const auto transport = std::make_shared<LocalTransport>();
    controller::UpdateJob job(fixture.path, test_key, older, transport);
    require(job.begin_check(controller::CheckKind::explicit_request, test_time));
    settle(job);
    // An ordinary file occupies the staging folder path.
    const auto blocked = fixture.path / L"Updates";
    const auto file = CreateFileW(blocked.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr);
    require(file != INVALID_HANDLE_VALUE && CloseHandle(file));
    require(job.begin_download());
    settle(job);
    require(job.phase() == controller::UpdatePhase::failed && job.failure() == controller::UpdateFailure::storage);
    require(!job.take_ready() && transport->package_requests == 0);
    require(fs::remove(blocked));

    transport->package = "ab";
    require(job.begin_check(controller::CheckKind::explicit_request, test_time));
    settle(job);
    require(job.begin_download());
    settle(job);
    require(job.phase() == controller::UpdatePhase::failed && job.failure() == controller::UpdateFailure::package);
    require(!job.take_ready() && transport->package_requests == 1);
}

std::wstring desktop_name(HDESK desktop) {
    std::array<wchar_t, 256> name{};
    return desktop && GetUserObjectInformationW(desktop, UOI_NAME, name.data(), sizeof(name), nullptr) ? name.data() : L"";
}

std::wstring environment_name(PCWSTR variable) {
    std::array<wchar_t, 256> value{};
    const auto length = GetEnvironmentVariableW(variable, value.data(), static_cast<DWORD>(value.size()));
    return length > 0 && length < value.size() ? value.data() : L"";
}

bool test_desktop() {
    const auto expected = environment_name(L"EASYMARKDOWN_TEST_DESKTOP");
    const auto thread_desktop = desktop_name(GetThreadDesktop(GetCurrentThreadId()));
    const HDESK input_desktop = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    const auto input = input_desktop ? desktop_name(input_desktop) : environment_name(L"EASYMARKDOWN_TEST_INPUT_DESKTOP");
    if (input_desktop) {
        CloseDesktop(input_desktop);
    }
    return !expected.empty() && !input.empty() && thread_desktop == expected && thread_desktop != input;
}

HWND task_dialog() noexcept {
    HWND found{};
    EnumThreadWindows(GetCurrentThreadId(), [](HWND window, LPARAM state) -> BOOL {
        std::array<wchar_t, 32> class_name{};
        GetClassNameW(window, class_name.data(), static_cast<int>(class_name.size()));
        if (std::wstring_view(class_name.data()) == L"#32770" && IsWindowVisible(window)) {
            *reinterpret_cast<HWND*>(state) = window;
            return FALSE;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&found));
    return found;
}

int progress_value(HWND dialog) noexcept {
    HWND found{};
    EnumChildWindows(dialog, [](HWND window, LPARAM state) -> BOOL {
        std::array<wchar_t, 42> class_name{};
        GetClassNameW(window, class_name.data(), static_cast<int>(class_name.size()));
        if (std::wstring_view(class_name.data()) == PROGRESS_CLASSW) {
            *reinterpret_cast<HWND*>(state) = window;
            return FALSE;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&found));
    return found ? static_cast<int>(SendMessageW(found, PBM_GETPOS, 0, 0)) : -1;
}

bool has_action(HWND dialog, PCWSTR caption) noexcept {
    EnumChildWindows(dialog, [](HWND window, LPARAM data) -> BOOL {
        auto& expected = *reinterpret_cast<PCWSTR*>(data);
        std::array<wchar_t, 64> text{}, class_name{};
        GetClassNameW(window, class_name.data(), static_cast<int>(class_name.size()));
        GetWindowTextW(window, text.data(), static_cast<int>(text.size()));
        if (std::wstring_view(class_name.data()) == L"Button" && std::wstring_view(text.data()) == expected) {
            expected = nullptr;
            return FALSE;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&caption));
    return caption == nullptr;
}

bool shows_release_notes(HWND dialog) noexcept {
    struct NoteLines { bool summary{}, literal{}; } found;
    // Task Dialog exposes the text through accessibility rather than child HWND captions.
    EnumChildWindows(dialog, [](HWND window, LPARAM data) -> BOOL {
        std::array<wchar_t, 32> cls{};
        GetClassNameW(window, cls.data(), static_cast<int>(cls.size()));
        if (!IsWindowVisible(window) || std::wstring_view(cls.data()) != L"DirectUIHWND") return TRUE;
        Microsoft::WRL::ComPtr<IAccessible> accessible;
        if (FAILED(AccessibleObjectFromWindow(window, static_cast<DWORD>(OBJID_CLIENT), IID_PPV_ARGS(&accessible)))) return TRUE;
        std::array<VARIANT, 32> children{};
        long count{};
        if (FAILED(AccessibleChildren(accessible.Get(), 0, static_cast<long>(children.size()), children.data(), &count))) return TRUE;
        auto& lines = *reinterpret_cast<NoteLines*>(data);
        for (long index = 0; index < count; ++index) {
            auto& child = children[static_cast<std::size_t>(index)];
            BSTR name{};
            if (child.vt == VT_DISPATCH) {
                Microsoft::WRL::ComPtr<IAccessible> element;
                VARIANT self{};
                self.vt = VT_I4;
                self.lVal = CHILDID_SELF;
                if (SUCCEEDED(child.pdispVal->QueryInterface(IID_PPV_ARGS(&element)))) element->get_accName(self, &name);
            } else if (child.vt == VT_I4) {
                accessible->get_accName(child, &name);
            }
            if (name) {
                const std::wstring_view value(name, SysStringLen(name));
                lines.summary |= value.find(L"文件保存更可靠。") != value.npos;
                lines.literal |= value.find(L"<按原文显示>") != value.npos;
                SysFreeString(name);
            }
            VariantClear(&child);
        }
        return !(lines.summary && lines.literal);
    }, reinterpret_cast<LPARAM>(&found));
    return found.summary && found.literal;
}

struct DialogProbe {
    const LocalTransport& transport;
    const std::chrono::steady_clock::time_point limit{std::chrono::steady_clock::now() + 8s};
    bool feed_progress{};
    bool download_offer{};
    bool release_notes{};
    bool byte_progress{};
    bool install_offer{};
    bool bad_order{};
    bool timed_out{};
};

void CALLBACK exercise_dialog(HWND owner, UINT, UINT_PTR, DWORD) {
    auto& probe = *reinterpret_cast<DialogProbe*>(GetWindowLongPtrW(owner, GWLP_USERDATA));
    const auto dialog = task_dialog();
    if (std::chrono::steady_clock::now() >= probe.limit) {
        probe.timed_out = true;
        if (dialog) {
            SendMessageW(dialog, WM_CLOSE, 0, 0);
        }
        return;
    }
    if (!dialog) {
        return;
    }
    if (has_action(dialog, L"下载")) {
        probe.download_offer = true;
        probe.bad_order = probe.transport.package_requests != 0;
        probe.release_notes = shows_release_notes(dialog);
        SendMessageW(dialog, TDM_CLICK_BUTTON, IDOK, 0);
    } else if (has_action(dialog, L"安装并重新启动")) {
        probe.install_offer = true;
        probe.bad_order = probe.bad_order || !probe.byte_progress;
        SendMessageW(dialog, TDM_CLICK_BUTTON, IDOK, 0);
    } else if (probe.transport.pause_feed->entered && !probe.feed_progress && progress_value(dialog) >= 0) {
        probe.feed_progress = true;
        probe.transport.pause_feed->release();
    } else if (probe.transport.pause_package->entered && progress_value(dialog) == 33) {
        probe.byte_progress = true;
        probe.transport.pause_package->release();
    }
}

void initialize_dialog_controls() {
    require(test_desktop());
    easymarkdown::platform::set_ui_language(easymarkdown::platform::AppLanguage::simplified_chinese);
    const INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_STANDARD_CLASSES | ICC_PROGRESS_CLASS};
    require(InitCommonControlsEx(&controls));
}

auto create_dialog_owner() {
    const auto module = GetModuleHandleW(nullptr);
    std::unique_ptr<std::remove_pointer_t<HWND>, decltype(&DestroyWindow)> owner(
        CreateWindowExW(0, L"STATIC", L"EasyMarkdown update test", WS_OVERLAPPEDWINDOW,
            CW_USEDEFAULT, CW_USEDEFAULT, 450, 340, nullptr, nullptr, module, nullptr), &DestroyWindow);
    require(owner != nullptr);
    ShowWindow(owner.get(), SW_SHOWNOACTIVATE);
    SetActiveWindow(owner.get());
    return owner;
}

void actual_task_dialogs() {
    auto owner = create_dialog_owner();
    Fixture fixture;
    const NotesSigner signer;
    const auto transport = std::make_shared<LocalTransport>();
    transport->feed = signer.feed();
    transport->notes = signer.notes();
    transport->pause_feed = std::make_shared<Pause>();
    transport->pause_package = std::make_shared<Pause>();
    bool installed{};
    auto pass_install = [&](HWND window, app::ReadyUpdate& update) {
        installed = window == owner.get() && update.signed_feed == transport->feed &&
            updates::verify_package(update.release, update.package.path()).has_value();
        return app::InstallChoice::canceled;
    };
    app::SoftwareUpdates updater(GetModuleHandleW(nullptr), fixture.path, signer.public_key(), older, pass_install, transport);
    require(updater.configured());
    DialogProbe probe{*transport};
    SetWindowLongPtrW(owner.get(), GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&probe));
    constexpr UINT_PTR timer = 55;
    require(SetTimer(owner.get(), timer, 30, &exercise_dialog));
    // An inactive desktop may not restore application foreground after a task dialog closes.
    // A fresh explicit check then continues the already available offer.
    for (int step = 0; step < 3 && !installed && !probe.timed_out; ++step) {
        updater.check(owner.get());
    }
    KillTimer(owner.get(), timer);
    if (!installed || !probe.feed_progress || !probe.download_offer || !probe.byte_progress || !probe.install_offer) {
        std::cerr << "Update dialog trace (checked, offered, downloaded, prompted, accepted): "
                  << probe.feed_progress << ',' << probe.download_offer << ',' << probe.byte_progress << ','
                  << probe.install_offer << ',' << installed << '\n';
    }
    require(installed && probe.feed_progress && probe.download_offer && probe.byte_progress && probe.install_offer);
    require(probe.release_notes);
    require(!probe.bad_order);
    require(!probe.timed_out);
    require(fs::is_empty(fixture.path / L"Updates"));
}

void actual_canceled_and_disabled_dialogs() {
    auto owner = create_dialog_owner();
    const auto module = GetModuleHandleW(nullptr);
    struct CancelProbe {
        UINT choice;
        bool clicked{};
    } probe{IDOK};
    SetWindowLongPtrW(owner.get(), GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&probe));
    constexpr UINT_PTR timer = 56;
    require(SetTimer(owner.get(), timer, 25, [](HWND window, UINT, UINT_PTR, DWORD) {
        auto& state = *reinterpret_cast<CancelProbe*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (const auto dialog = task_dialog()) {
            state.clicked = true;
            SendMessageW(dialog, TDM_CLICK_BUTTON, state.choice, 0);
        }
    }));

    Fixture fixture;
    const auto transport = std::make_shared<LocalTransport>();
    bool installed{};
    auto mark_install = [&](HWND, app::ReadyUpdate&) {
        installed = true;
        return app::InstallChoice::failed;
    };
    app::SoftwareUpdates disabled(module, fixture.path, std::nullopt, older, mark_install, transport);
    require(!disabled.configured());
    disabled.set_owner(owner.get());
    disabled.set_automatic(true);
    disabled.check(owner.get());
    require(probe.clicked && transport->feed_requests == 0 && transport->package_requests == 0 && !installed);

    probe = {IDCANCEL};
    transport->pause_feed = std::make_shared<Pause>();
    app::SoftwareUpdates canceled(module, fixture.path, test_key, older, mark_install, transport);
    canceled.check(owner.get());
    KillTimer(owner.get(), timer);
    require(probe.clicked && transport->package_requests == 0 && !installed);
}

void actual_no_update_and_error_dialogs() {
    auto owner = create_dialog_owner();
    struct NoticeProbe {
        bool progress{};
        bool notice{};
    } probe;
    SetWindowLongPtrW(owner.get(), GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&probe));
    constexpr UINT_PTR timer = 58;
    require(SetTimer(owner.get(), timer, 25, [](HWND window, UINT, UINT_PTR, DWORD) {
        if (const auto dialog = task_dialog()) {
            auto& state = *reinterpret_cast<NoticeProbe*>(GetWindowLongPtrW(window, GWLP_USERDATA));
            if (progress_value(dialog) >= 0) {
                state.progress = true;
            } else {
                state.notice = true;
                SendMessageW(dialog, TDM_CLICK_BUTTON, IDOK, 0);
            }
        }
    }));

    Fixture fixture;
    const auto transport = std::make_shared<LocalTransport>();
    const auto no_install = [](HWND, app::ReadyUpdate&) { return app::InstallChoice::failed; };
    app::SoftwareUpdates updater(GetModuleHandleW(nullptr), fixture.path, test_key, current, no_install, transport);
    updater.check(owner.get());
    require(probe.progress && probe.notice && transport->feed_requests == 1);
    probe = {};
    transport->feed[25] = 'X';
    updater.check(owner.get());
    KillTimer(owner.get(), timer);
    require(probe.progress && probe.notice && transport->feed_requests == 2);
    require(updater.last_check().has_value());
}

} // namespace

int wmain(int count, wchar_t** arguments) {
    if (count == 2 && std::wstring_view(arguments[1]) == L"--desktop") {
        const auto apartment = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (FAILED(apartment)) return 1;
        const std::unique_ptr<void, decltype([](void*) { CoUninitialize(); })> com_guard(reinterpret_cast<void*>(1));
        try {
            initialize_dialog_controls();
            actual_task_dialogs();
            std::cout << "PASS isolated update dialogs and actual byte progress\n";
            actual_canceled_and_disabled_dialogs();
            std::cout << "PASS isolated cancellation and missing-key notice\n";
            actual_no_update_and_error_dialogs();
            std::cout << "PASS isolated current-version and signature error notices\n";
            return 0;
        } catch (const std::exception& error) {
            std::cerr << "FAIL update dialogs: " << error.what() << '\n';
            return 1;
        }
    }
    struct Test { const char* name; void (*run)(); };
    constexpr Test tests[]{
        {"disabled without release key", disabled_without_release_key},
        {"explicit download and ownership", explicit_download_verifies_and_transfers_ownership},
        {"signed notes and old update fallback", offers_only_verified_notes_and_falls_back_to_the_old_download},
        {"release notes cancellation", cancellation_while_receiving_notes_suppresses_the_offer},
        {"signature and existing version", verifies_signatures_and_reports_current_version},
        {"damaged package cleanup", rejects_same_size_package_damage_and_leaves_no_package},
        {"check and download cancellation", cancel_interrupts_check_or_package_and_discards_results},
        {"persisted interval and explicit override", daily_interval_is_shared_and_failures_throttled},
        {"staging and invalid download failures", reports_staging_failure_and_inconsistent_download},
    };
    for (const auto& [name, run] : tests) {
        try {
            run();
            std::cout << "PASS " << name << '\n';
        } catch (const std::exception& error) {
            std::cerr << "FAIL " << name << ": " << error.what() << '\n';
            return 1;
        }
    }
}
