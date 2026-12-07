#include "platform/update_transport.h"

#include <Windows.h>
#include <objbase.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <source_location>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {

namespace updates = easymarkdown::platform::updates;
namespace fs = std::filesystem;

constexpr std::string_view release_asset =
    "https://github.com/OldSixYao/EasyMarkdown/releases/download/v0.1.47/EasyMarkdown-0.1.47-windows-x64.zip";
constexpr std::string_view notes_asset =
    "https://github.com/OldSixYao/EasyMarkdown/releases/download/v0.1.47/EasyMarkdown-0.1.47-windows-x64-notes-v1.txt";
constexpr std::string_view signed_asset =
    "https://release-assets.githubusercontent.com/github-production-release-asset/123/abc?sig=a%2Bb&name=EasyMarkdown.zip";
constexpr std::string_view older_asset =
    "https://objects.githubusercontent.com/github-production-release-asset-2e65be/123/abc?sig=a%2Bb";

constexpr updates::P256PublicKey public_key{
    0xd8, 0x06, 0xc5, 0x53, 0x31, 0xbf, 0x6c, 0x9b, 0x80, 0xa6, 0x21, 0x4b, 0x84, 0x1b, 0x92, 0x86,
    0x14, 0x2e, 0x4b, 0x52, 0xd2, 0xf8, 0x48, 0x51, 0xa3, 0xc0, 0x8d, 0x71, 0xa3, 0x76, 0x64, 0x35,
    0xaf, 0x50, 0xca, 0x53, 0xfe, 0xa1, 0x59, 0x05, 0x7b, 0x76, 0x06, 0x82, 0x8d, 0xbb, 0x87, 0x9c,
    0x42, 0xce, 0x3b, 0xbc, 0x97, 0x2a, 0xf2, 0xe8, 0x18, 0xec, 0xab, 0xfa, 0xc0, 0xcc, 0x2b, 0xa4,
};
constexpr std::string_view envelope = "EasyMarkdown-Windows-Update-v1\n"
    "0.1.47\t48\tx64\t10.0.19045\t3\tba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad\n"
    "signature\t17e0ca76e76f934169dd795c80df06220506f3a4cddb0ac0c19fe855867fa64d4d"
    "715662ddd1183d7a1075964bb0fcb8ed7243b765fe4846e1b76b8c5027deb0\n";
constexpr updates::UpdateTarget target{{0, 1, 46, 47}, updates::Architecture::x64, {10, 0, 19045}};

void require(bool condition, const std::source_location& location = std::source_location::current()) {
    if (!condition) {
        throw std::runtime_error(std::string(location.file_name()) + ':' + std::to_string(location.line()));
    }
}

class Fixture {
public:
    Fixture() {
        GUID guid{};
        wchar_t name[39]{};
        require(SUCCEEDED(CoCreateGuid(&guid)) && StringFromGUID2(guid, name, 39) != 0);
        path = fs::temp_directory_path() / (std::wstring(L"easymarkdown-transport-test-") + name);
        require(fs::create_directory(path));
    }
    ~Fixture() {
        std::error_code error;
        fs::remove(path / L"link", error);
        fs::remove(path / L"other", error);
        fs::remove(path, error);
    }
    Fixture(const Fixture&) = delete;
    Fixture& operator=(const Fixture&) = delete;
    fs::path path;
};

struct Reply {
    updates::UpdateHttpHeaders headers;
    std::string bytes;
    std::size_t fragment = 2;
    std::stop_source* cancel_after_read{};
    std::optional<std::chrono::seconds> maximum_deadline{};
};

class ScriptedResponse : public updates::UpdateResponse {
public:
    explicit ScriptedResponse(Reply reply) : reply_(std::move(reply)) {}

    [[nodiscard]] const updates::UpdateHttpHeaders& headers() const noexcept override { return reply_.headers; }

    [[nodiscard]] std::expected<std::size_t, updates::TransportError> read(std::span<std::byte> buffer,
        std::stop_token stop, updates::UpdateDeadline deadline) override {
        require(deadline > std::chrono::steady_clock::now());
        if (stop.stop_requested()) {
            return std::unexpected(updates::TransportError{updates::TransportErrorKind::canceled});
        }
        const auto amount = std::min({reply_.bytes.size() - position_, buffer.size(), reply_.fragment});
        std::memcpy(buffer.data(), reply_.bytes.data() + position_, amount);
        position_ += amount;
        if (reply_.cancel_after_read && position_ == reply_.bytes.size()) {
            reply_.cancel_after_read->request_stop();
        }
        return amount;
    }

private:
    Reply reply_;
    std::size_t position_{};
};

class ScriptedTransport : public updates::UpdateTransport {
public:
    explicit ScriptedTransport(std::vector<Reply> replies) : replies_(std::move(replies)) {}

    [[nodiscard]] std::expected<std::unique_ptr<updates::UpdateResponse>, updates::TransportError> get(
        std::string_view url, std::stop_token stop, updates::UpdateDeadline deadline) override {
        const auto now = std::chrono::steady_clock::now();
        require(deadline > now);
        require(!stop.stop_requested());
        const auto position = requests.size();
        requests.emplace_back(url);
        if (position == replies_.size()) {
            return std::unexpected(updates::TransportError{updates::TransportErrorKind::network, 1});
        }
        if (const auto maximum = replies_[position].maximum_deadline) {
            require(deadline - now <= *maximum);
        }
        return std::make_unique<ScriptedResponse>(std::move(replies_[position]));
    }

    std::vector<std::string> requests;

private:
    std::vector<Reply> replies_;
};

[[nodiscard]] updates::VerifiedUpdate signed_update() {
    const auto result = updates::check_update(updates::feed_url, envelope, public_key, target);
    require(result && *result && (*result)->package_url() == release_asset);
    return **result;
}

[[nodiscard]] Reply contents(std::string_view bytes, std::optional<std::uint64_t> length = std::nullopt) {
    return Reply{{.status = 200, .content_length = length}, std::string(bytes)};
}

[[nodiscard]] Reply redirect(std::string_view location, unsigned status = 302) {
    return Reply{{.status = status, .location = std::string(location)}, {}};
}

void fetches_feed_and_keeps_signature_input_unchanged() {
    ScriptedTransport transport({contents(envelope, envelope.size())});
    const auto result = updates::fetch_update_feed(transport);
    require(result && result->final_url == updates::feed_url && result->envelope == envelope);
    require(transport.requests == std::vector<std::string>{std::string(updates::feed_url)});
    const auto update = updates::check_update(result->final_url, result->envelope, public_key, target);
    require(update && *update && (*update)->package_url() == release_asset);
}

void limits_feed_before_and_during_streaming() {
    auto over_limit = contents("prefix", updates::maximum_feed_bytes + 1);
    ScriptedTransport header_limit({std::move(over_limit)});
    const auto from_header = updates::fetch_update_feed(header_limit);
    require(!from_header && from_header.error().kind == updates::TransportErrorKind::too_large);

    const std::string one_over(updates::maximum_feed_bytes + 1, 'x');
    ScriptedTransport body_limit({contents(one_over)});
    const auto from_stream = updates::fetch_update_feed(body_limit);
    require(!from_stream && from_stream.error().kind == updates::TransportErrorKind::too_large);

    const std::string exact(updates::maximum_feed_bytes, 'x');
    ScriptedTransport fits({contents(exact)});
    const auto accepted = updates::fetch_update_feed(fits);
    require(accepted && accepted->envelope == exact);
}

void rejects_unexpected_status_encoding_and_feed_redirects() {
    ScriptedTransport unavailable({Reply{{.status = 404}, {}}});
    const auto failure = updates::fetch_update_feed(unavailable);
    require(!failure && failure.error().kind == updates::TransportErrorKind::http_failure && failure.error().status == 404);

    auto compressed = contents("data");
    compressed.headers.encoded = true;
    ScriptedTransport compressed_feed({std::move(compressed)});
    const auto encoded = updates::fetch_update_feed(compressed_feed);
    require(!encoded && encoded.error().kind == updates::TransportErrorKind::invalid_response);

    ScriptedTransport redirected({redirect("https://raw.githubusercontent.com/OldSixYao/EasyMarkdown/other/windows-v1.txt")});
    const auto moved = updates::fetch_update_feed(redirected);
    require(!moved && moved.error().kind == updates::TransportErrorKind::redirect_blocked);
    require(redirected.requests.size() == 1);
}

void follows_only_trusted_package_hosts_and_hands_off_verified_bytes() {
    const Fixture fixture;
    ScriptedTransport transport({redirect(signed_asset), redirect(older_asset, 307), contents("abc", 3)});
    const auto update = signed_update();
    auto result = updates::download_update_package(transport, update, fixture.path);
    require(result.has_value());
    require(transport.requests == std::vector<std::string>{std::string(release_asset), std::string(signed_asset),
        std::string(older_asset)});
    {
        const auto verified = updates::open_verified_package(update, result->path());
        require(verified && verified->size() == 3);
    }
    const auto path = std::move(*result).release_for_installer();
    require(result->path().empty() && fs::exists(path));
    require(fs::remove(path) && fs::remove(path.parent_path()) && fs::is_empty(fixture.path));
}

void rejects_package_redirect_escapes_and_loops() {
    const Fixture fixture;
    const auto update = signed_update();
    for (const auto* unsafe : {
        "http://release-assets.githubusercontent.com/github-production-release-asset/123",
        "https://release-assets.githubusercontent.com.attacker.example/github-production-release-asset/123",
        "https://release-assets.githubusercontent.com@evil.example/github-production-release-asset/123",
        "https://release-assets.githubusercontent.com:443/github-production-release-asset/123",
        "https://release-assets.githubusercontent.com\\@evil.example/github-production-release-asset/123",
        "https://release-assets.githubusercontent.com/github-production-release-asset/123?bad=%0d%0a",
        "https://release-assets.githubusercontent.com/github-production-release-asset/123#fragment",
        "https://release-assets.githubusercontent.com/unrelated-path/123",
        "https://github.com/Another/Repository/releases/download/a/b.zip",
        "https://release-assets.githubusercontent.com/github-production-release-asset/../unrelated-path/123",
        "https://release-assets.githubusercontent.com/github-production-release-asset/%2E%2e/unrelated/123",
        "https://release-assets.githubusercontent.com/github-production-release-asset/123?bad=%2",
        "/github-production-release-asset/123",
    }) {
        ScriptedTransport transport({redirect(unsafe)});
        const auto result = updates::download_update_package(transport, update, fixture.path);
        require(!result && result.error().kind == updates::TransportErrorKind::redirect_blocked);
        require(transport.requests.size() == 1);
    }
    ScriptedTransport loop({redirect(signed_asset), redirect(signed_asset)});
    const auto repeated = updates::download_update_package(loop, update, fixture.path);
    require(!repeated && repeated.error().kind == updates::TransportErrorKind::redirect_blocked);
    require(loop.requests.size() == 2 && fs::is_empty(fixture.path));

    std::vector<Reply> chain;
    for (unsigned index = 0; index < 6; ++index) {
        chain.push_back(redirect(std::string(signed_asset) + "&hop=" + std::to_string(index)));
    }
    ScriptedTransport excessive(std::move(chain));
    const auto exhausted = updates::download_update_package(excessive, update, fixture.path);
    require(!exhausted && exhausted.error().kind == updates::TransportErrorKind::redirect_blocked);
    require(excessive.requests.size() == 5 && fs::is_empty(fixture.path));
}

void drops_partial_files_on_wrong_lengths_or_cancellation() {
    const Fixture fixture;
    const auto update = signed_update();
    ScriptedTransport wrong_header({contents("abc", updates::maximum_package_bytes + 1)});
    const auto too_large = updates::download_update_package(wrong_header, update, fixture.path);
    require(!too_large && too_large.error().kind == updates::TransportErrorKind::too_large && fs::is_empty(fixture.path));

    for (const auto& invalid : {contents("abc", 2), contents("abcd"), contents("ab", 3)}) {
        ScriptedTransport wrong_size({invalid});
        const auto result = updates::download_update_package(wrong_size, update, fixture.path);
        require(!result && result.error().kind == updates::TransportErrorKind::length_mismatch && fs::is_empty(fixture.path));
    }

    std::stop_source pre_canceled;
    pre_canceled.request_stop();
    ScriptedTransport unused({});
    const auto canceled_feed = updates::fetch_update_feed(unused, pre_canceled.get_token());
    require(!canceled_feed && canceled_feed.error().kind == updates::TransportErrorKind::canceled && unused.requests.empty());
    const auto canceled_native = updates::fetch_update_feed(pre_canceled.get_token());
    require(!canceled_native && canceled_native.error().kind == updates::TransportErrorKind::canceled);

    std::stop_source cancel_while_reading;
    auto canceling = contents("abc", 3);
    canceling.cancel_after_read = &cancel_while_reading;
    ScriptedTransport interrupted({std::move(canceling)});
    const auto canceled_package = updates::download_update_package(interrupted, update, fixture.path, cancel_while_reading.get_token());
    require(!canceled_package && canceled_package.error().kind == updates::TransportErrorKind::canceled && fs::is_empty(fixture.path));
}

void never_accepts_a_reparse_point_as_the_staging_parent() {
    const Fixture fixture;
    const auto update = signed_update();
    require(fs::create_directory(fixture.path / L"other"));
    const auto reparse = fixture.path / L"link";
    const auto flags = SYMBOLIC_LINK_FLAG_DIRECTORY;
    if (!CreateSymbolicLinkW(reparse.c_str(), (fixture.path / L"other").c_str(), flags | SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE) &&
        !CreateSymbolicLinkW(reparse.c_str(), (fixture.path / L"other").c_str(), flags)) {
        const auto error = GetLastError();
        require(error == ERROR_PRIVILEGE_NOT_HELD || error == ERROR_ACCESS_DENIED || error == ERROR_NOT_SUPPORTED);
        std::cout << "SKIP staging symlink (unavailable)\n";
        return;
    }
    ScriptedTransport transport({contents("abc", 3)});
    const auto rejected = updates::download_update_package(transport, update, reparse);
    require(!rejected && rejected.error().kind == updates::TransportErrorKind::filesystem);
    require(fs::is_empty(fixture.path / L"other"));
}

void owns_successful_downloads_until_handoff() {
    const Fixture fixture;
    const auto update = signed_update();
    fs::path completed;
    {
        // The signed package length also constrains chunked bodies with no length header.
        ScriptedTransport transport({contents("abc")});
        std::vector<std::uint64_t> reported;
        const auto downloaded = updates::download_update_package(transport, update, fixture.path, {},
            [&reported](std::uint64_t received, std::uint64_t total) {
                require(total == 3);
                reported.push_back(received);
            });
        require(downloaded.has_value());
        require(reported == std::vector<std::uint64_t>{2, 3});
        completed = downloaded->path();
        require(updates::verify_package(update, completed).has_value());
    }
    require(!fs::exists(completed) && !fs::exists(completed.parent_path()) && fs::is_empty(fixture.path));
}

void release_notes_use_bounded_github_transport() {
    const auto update = signed_update();
    auto first_hop = redirect(signed_asset);
    first_hop.maximum_deadline = std::chrono::seconds(5);
    ScriptedTransport allowed({std::move(first_hop), contents("signed notes", 12)});
    const auto notes = updates::fetch_release_notes(allowed, update);
    require(notes && *notes == "signed notes");
    require(allowed.requests == std::vector<std::string>{std::string(notes_asset), std::string(signed_asset)});

    ScriptedTransport missing({Reply{{.status = 404}, {}}});
    const auto absent = updates::fetch_release_notes(missing, update);
    require(!absent && absent.error().kind == updates::TransportErrorKind::http_failure && absent.error().status == 404);

    ScriptedTransport untrusted({redirect("https://elsewhere.example/notes.txt")});
    const auto rejected = updates::fetch_release_notes(untrusted, update);
    require(!rejected && rejected.error().kind == updates::TransportErrorKind::redirect_blocked && untrusted.requests.size() == 1);

    ScriptedTransport excessive({contents(std::string(updates::maximum_release_notes_bytes + 1, 'x'))});
    const auto bounded = updates::fetch_release_notes(excessive, update);
    require(!bounded && bounded.error().kind == updates::TransportErrorKind::too_large);

    std::stop_source stop;
    auto interrupted = contents("shorter note");
    interrupted.cancel_after_read = &stop;
    ScriptedTransport canceling({std::move(interrupted)});
    const auto canceled = updates::fetch_release_notes(canceling, update, stop.get_token());
    require(!canceled && canceled.error().kind == updates::TransportErrorKind::canceled);
}

}

int main() {
    const struct Test { const char* name; void (*run)(); } tests[]{
        {"exact feed fetching and verification", fetches_feed_and_keeps_signature_input_unchanged},
        {"feed size limits", limits_feed_before_and_during_streaming},
        {"HTTP status, encoding and fixed feed redirect policy", rejects_unexpected_status_encoding_and_feed_redirects},
        {"trusted package redirect and handoff", follows_only_trusted_package_hosts_and_hands_off_verified_bytes},
        {"package redirect escapes and loops", rejects_package_redirect_escapes_and_loops},
        {"partial cleanup and cancellation", drops_partial_files_on_wrong_lengths_or_cancellation},
        {"staging directory reparse point", never_accepts_a_reparse_point_as_the_staging_parent},
        {"complete download cleanup", owns_successful_downloads_until_handoff},
        {"optional signed release notes transport", release_notes_use_bounded_github_transport},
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
