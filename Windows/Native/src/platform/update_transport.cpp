#include "platform/update_transport.h"
#include "platform/update_package_internal.h"

#include <winhttp.h>

#include <algorithm>
#include <charconv>
#include <condition_variable>
#include <mutex>
#include <utility>

namespace easymarkdown::platform::updates {
namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

constexpr std::size_t chunk_bytes = 32 * 1024;
constexpr std::size_t maximum_url_length = 8192;
constexpr std::size_t maximum_redirects = 4;
constexpr int connection_timeout_ms = 5000;
constexpr int transfer_timeout_ms = 10000;
constexpr auto feed_timeout = 20s;
constexpr auto notes_timeout = 5s;
constexpr auto package_timeout = 120s;

[[nodiscard]] std::unexpected<TransportError> fail(TransportErrorKind kind, DWORD status = 0) noexcept {
    return std::unexpected(TransportError{kind, status});
}

[[nodiscard]] std::expected<void, TransportError> ready(std::stop_token stop, UpdateDeadline deadline) noexcept {
    if (stop.stop_requested()) {
        return fail(TransportErrorKind::canceled);
    }
    if (Clock::now() >= deadline) {
        return fail(TransportErrorKind::timeout);
    }
    return {};
}

[[nodiscard]] std::unexpected<TransportError> network_failure(DWORD status) noexcept {
    return fail(status == ERROR_WINHTTP_TIMEOUT ? TransportErrorKind::timeout : TransportErrorKind::network, status);
}

struct HttpsUrl {
    std::string_view host, target;
};

[[nodiscard]] int hex_value(char ch) noexcept {
    constexpr std::string_view digits = "0123456789abcdef";
    const auto position = digits.find(ch >= 'A' && ch <= 'F' ? static_cast<char>(ch + ('a' - 'A')) : ch);
    return position != std::string_view::npos ? static_cast<int>(position) : -1;
}

[[nodiscard]] bool valid_target(std::string_view target) noexcept {
    constexpr std::string_view punctuation = "-._~!$&'()*+,;=:@/?";
    auto query = false;
    for (std::size_t index = 0; index < target.size(); ++index) {
        const char ch = target[index];
        if (ch == '?') {
            query = true;
        }
        if (ch == '%' && query && target.size() - index > 2) {
            const auto high = hex_value(target[index + 1]);
            const auto low = hex_value(target[index + 2]);
            if (high >= 0 && low >= 0 && high * 16 + low >= 32 && high * 16 + low != 127) {
                index += 2;
                continue;
            }
        }
        if (!(ch >= 'a' && ch <= 'z') && !(ch >= 'A' && ch <= 'Z') && !(ch >= '0' && ch <= '9') &&
            punctuation.find(ch) == std::string_view::npos) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] std::optional<HttpsUrl> https_url(std::string_view url) noexcept {
    constexpr std::string_view scheme = "https://";
    if (url.size() > maximum_url_length || !url.starts_with(scheme)) {
        return std::nullopt;
    }
    url.remove_prefix(scheme.size());
    const auto slash = url.find('/');
    if (slash == 0 || slash == url.npos) {
        return std::nullopt;
    }
    const auto host = url.substr(0, slash);
    const auto target = url.substr(slash);
    if (host.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789.-") != host.npos || !valid_target(target)) {
        return std::nullopt;
    }
    return HttpsUrl{host, target};
}

[[nodiscard]] bool asset_redirect(std::string_view location) noexcept {
    const auto parsed = https_url(location);
    if (!parsed) {
        return false;
    }
    const auto path = parsed->target.substr(0, parsed->target.find('?'));
    const auto prefix = parsed->host == "release-assets.githubusercontent.com"
        ? std::string_view("/github-production-release-asset/")
        : std::string_view("/github-production-release-asset-2e65be/");
    if ((parsed->host != "release-assets.githubusercontent.com" && parsed->host != "objects.githubusercontent.com") ||
        !path.starts_with(prefix) || path.size() == prefix.size()) {
        return false;
    }
    auto segments = path.substr(prefix.size());
    while (!segments.empty()) {
        const auto next = segments.find('/');
        const auto segment = segments.substr(0, next);
        if (segment.empty() || segment == "." || segment == "..") {
            return false;
        }
        if (next == segments.npos) {
            return true;
        }
        segments.remove_prefix(next + 1);
    }
    return false;
}

[[nodiscard]] bool redirect_status(unsigned status) noexcept {
    return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
}

struct FinalResponse {
    std::unique_ptr<UpdateResponse> response;
    std::string url;
};

[[nodiscard]] std::expected<FinalResponse, TransportError> get_response(UpdateTransport& transport,
    std::string_view url, bool can_redirect, std::stop_token stop, UpdateDeadline deadline) {
    std::array<std::string, maximum_redirects + 1> visited;
    visited[0] = url;
    for (std::size_t index = 0; index < visited.size(); ++index) {
        if (const auto state = ready(stop, deadline); !state) {
            return std::unexpected(state.error());
        }
        auto reply = transport.get(visited[index], stop, deadline);
        if (!reply) {
            return std::unexpected(reply.error());
        }
        if (!*reply) {
            return fail(TransportErrorKind::invalid_response);
        }
        if (const auto state = ready(stop, deadline); !state) {
            return std::unexpected(state.error());
        }
        const auto& headers = (*reply)->headers();
        if (headers.status == 200) {
            if (headers.encoded) {
                return fail(TransportErrorKind::invalid_response);
            }
            return FinalResponse{std::move(*reply), std::move(visited[index])};
        }
        if (!redirect_status(headers.status)) {
            return fail(TransportErrorKind::http_failure, headers.status);
        }
        const auto seen = std::span(visited).first(index + 1);
        if (!can_redirect || index == maximum_redirects || !asset_redirect(headers.location) ||
            std::ranges::find(seen, headers.location) != seen.end()) {
            return fail(TransportErrorKind::redirect_blocked, headers.status);
        }
        visited[index + 1] = headers.location;
    }
    return fail(TransportErrorKind::redirect_blocked);
}

template <typename Consume>
[[nodiscard]] std::expected<void, TransportError> receive(UpdateResponse& response, std::uint64_t maximum,
    std::optional<std::uint64_t> expected, std::stop_token stop, UpdateDeadline deadline, Consume&& consume) {
    std::array<std::byte, chunk_bytes> buffer;
    std::uint64_t total{};
    for (;;) {
        const auto remaining = expected.value_or(maximum) - total;
        const auto capacity = static_cast<std::size_t>(std::min<std::uint64_t>(buffer.size(), remaining + 1));
        auto bytes = std::span(buffer).first(capacity);
        if (const auto state = ready(stop, deadline); !state) {
            return state;
        }
        const auto read = response.read(bytes, stop, deadline);
        if (!read) {
            return std::unexpected(read.error());
        }
        if (const auto state = ready(stop, deadline); !state) {
            return state;
        }
        if (*read > bytes.size()) {
            return fail(TransportErrorKind::invalid_response);
        }
        if (*read > remaining || (*read == 0 && expected && total != *expected)) {
            return fail(expected ? TransportErrorKind::length_mismatch : TransportErrorKind::too_large);
        }
        if (*read == 0) {
            return {};
        }
        if (const auto result = consume(bytes.first(*read)); !result) {
            return result;
        }
        total += *read;
    }
}

[[nodiscard]] std::expected<DownloadedFeed, TransportError> fetch_text(UpdateTransport& transport,
    std::string_view url, bool can_redirect, std::size_t maximum, std::stop_token stop, UpdateDeadline deadline) {
    auto response = get_response(transport, url, can_redirect, stop, deadline);
    if (!response) {
        return std::unexpected(response.error());
    }
    const auto length = response->response->headers().content_length;
    if (length && *length > maximum) {
        return fail(TransportErrorKind::too_large);
    }
    DownloadedFeed result{std::move(response->url), {}};
    if (length) {
        result.envelope.reserve(static_cast<std::size_t>(*length));
    }
    const auto completed = receive(*response->response, maximum, length, stop, deadline,
        [&result](std::span<const std::byte> bytes) -> std::expected<void, TransportError> {
            result.envelope.append(reinterpret_cast<const char*>(bytes.data()), bytes.size());
            return {};
        });
    if (!completed) {
        return std::unexpected(completed.error());
    }
    return result;
}

struct CloseHttpHandle {
    void operator()(HINTERNET handle) const noexcept { WinHttpCloseHandle(handle); }
};

using HttpHandle = std::unique_ptr<void, CloseHttpHandle>;

struct RequestState {
    std::mutex mutex;
    std::condition_variable_any signaled;
    std::array<std::byte, chunk_bytes> buffer;
    DWORD completion{}, length{}, error{};
};

using SharedState = std::shared_ptr<RequestState>;

void CALLBACK http_callback(HINTERNET, DWORD_PTR context, DWORD status, void* details, DWORD length) noexcept {
    auto* shared = reinterpret_cast<SharedState*>(context);
    if (!shared) {
        return;
    }
    if (status == WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING) {
        delete shared;
        return;
    }
    // WinHTTP guarantees that HANDLE_CLOSING follows all other callbacks for this request.
    auto& pending = **shared;
    {
        const std::scoped_lock lock(pending.mutex);
        pending.completion = status;
        pending.length = length;
        if (status == WINHTTP_CALLBACK_STATUS_REQUEST_ERROR) {
            pending.error = details && length >= sizeof(WINHTTP_ASYNC_RESULT)
                ? static_cast<WINHTTP_ASYNC_RESULT*>(details)->dwError : ERROR_WINHTTP_INTERNAL_ERROR;
        }
    }
    pending.signaled.notify_all();
}

[[nodiscard]] bool set_option(HINTERNET handle, DWORD option, DWORD value) noexcept {
    return WinHttpSetOption(handle, option, &value, sizeof(value)) != FALSE;
}

[[nodiscard]] std::expected<std::optional<std::string>, TransportError> query_header(HINTERNET handle, DWORD header) {
    std::array<wchar_t, maximum_url_length + 1> buffer;
    DWORD index{};
    DWORD bytes = sizeof(buffer);
    if (!WinHttpQueryHeaders(handle, header, WINHTTP_HEADER_NAME_BY_INDEX, buffer.data(), &bytes, &index)) {
        const auto error = GetLastError();
        if (error == ERROR_WINHTTP_HEADER_NOT_FOUND) {
            return std::nullopt;
        }
        return fail(TransportErrorKind::invalid_response, error);
    }
    DWORD extra_bytes{};
    if (WinHttpQueryHeaders(handle, header, WINHTTP_HEADER_NAME_BY_INDEX, nullptr, &extra_bytes, &index) ||
        GetLastError() != ERROR_WINHTTP_HEADER_NOT_FOUND || bytes % sizeof(wchar_t) != 0 || bytes >= sizeof(buffer)) {
        return fail(TransportErrorKind::invalid_response);
    }
    const auto value = std::wstring_view(buffer.data(), bytes / sizeof(wchar_t));
    std::string text;
    text.reserve(value.size());
    for (const auto character : value) {
        if (character < 32 || character > 126) {
            return fail(TransportErrorKind::invalid_response);
        }
        text.push_back(static_cast<char>(character));
    }
    return text;
}

[[nodiscard]] std::string ascii_lower(std::string text) {
    for (auto& ch : text) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch + ('a' - 'A'));
        }
    }
    return text;
}

[[nodiscard]] std::expected<UpdateHttpHeaders, TransportError> response_headers(HINTERNET handle) {
    UpdateHttpHeaders result;
    DWORD bytes = sizeof(result.status);
    if (!WinHttpQueryHeaders(handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
            &result.status, &bytes, WINHTTP_NO_HEADER_INDEX) || bytes != sizeof(result.status)) {
        return fail(TransportErrorKind::invalid_response, GetLastError());
    }
    if (redirect_status(result.status)) {
        auto location = query_header(handle, WINHTTP_QUERY_LOCATION);
        if (!location) {
            return std::unexpected(location.error());
        }
        result.location = std::move(*location).value_or(std::string{});
    } else if (result.status == 200) {
        const auto size = query_header(handle, WINHTTP_QUERY_CONTENT_LENGTH);
        const auto transfer = query_header(handle, WINHTTP_QUERY_TRANSFER_ENCODING);
        const auto encoding = query_header(handle, WINHTTP_QUERY_CONTENT_ENCODING);
        if (!size || !transfer || !encoding || (*transfer && (*size || ascii_lower(**transfer) != "chunked"))) {
            return fail(TransportErrorKind::invalid_response);
        }
        if (*size) {
            const auto& content_length = **size;
            std::uint64_t parsed{};
            const auto end = content_length.data() + content_length.size();
            const auto [next, error] = std::from_chars(content_length.data(), end, parsed);
            if (error != std::errc{} || next != end) {
                return fail(TransportErrorKind::invalid_response);
            }
            result.content_length = parsed;
        }
        result.encoded = *encoding && ascii_lower(**encoding) != "identity";
    }
    return result;
}

class WinHttpResponse final : public UpdateResponse {
public:
    WinHttpResponse(HttpHandle session, HttpHandle connection, HttpHandle request)
        : session_(std::move(session)), connection_(std::move(connection)), request_(std::move(request)) {}

    [[nodiscard]] std::expected<void, TransportError> send(std::stop_token stop, UpdateDeadline deadline) {
        if (auto setup = prepare_request(); !setup) {
            return setup;
        }
        const auto sent = await(WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE, stop, deadline, [this] {
            return WinHttpSendRequest(request_.get(), L"Accept-Encoding: identity\r\n", DWORD(-1),
                WINHTTP_NO_REQUEST_DATA, 0, 0, context_);
        });
        if (!sent) {
            return std::unexpected(sent.error());
        }
        const auto received = await(WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE, stop, deadline, [this] {
            return WinHttpReceiveResponse(request_.get(), nullptr);
        });
        if (!received) {
            return std::unexpected(received.error());
        }
        auto metadata = response_headers(request_.get());
        if (!metadata) {
            return std::unexpected(metadata.error());
        }
        headers_ = std::move(*metadata);
        return {};
    }

    [[nodiscard]] const UpdateHttpHeaders& headers() const noexcept override { return headers_; }

    [[nodiscard]] std::expected<std::size_t, TransportError> read(std::span<std::byte> bytes,
        std::stop_token stop, UpdateDeadline deadline) override {
        const auto capacity = std::min(bytes.size(), state_->buffer.size());
        if (capacity == 0) {
            return 0;
        }
        const auto completed = await(WINHTTP_CALLBACK_STATUS_READ_COMPLETE, stop, deadline, [this, capacity] {
            return WinHttpReadData(request_.get(), state_->buffer.data(), static_cast<DWORD>(capacity), nullptr);
        });
        if (!completed) {
            return std::unexpected(completed.error());
        }
        if (*completed > capacity) {
            return fail(TransportErrorKind::invalid_response);
        }
        std::copy_n(state_->buffer.begin(), *completed, bytes.begin());
        return *completed;
    }

private:
    [[nodiscard]] std::expected<void, TransportError> prepare_request() {
        constexpr DWORD disabled = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_AUTHENTICATION;
        if (!set_option(request_.get(), WINHTTP_OPTION_DISABLE_FEATURE, disabled) ||
            !set_option(request_.get(), WINHTTP_OPTION_REDIRECT_POLICY, WINHTTP_OPTION_REDIRECT_POLICY_NEVER) ||
            !set_option(request_.get(), WINHTTP_OPTION_AUTOLOGON_POLICY, WINHTTP_AUTOLOGON_SECURITY_LEVEL_HIGH) ||
            !set_option(request_.get(), WINHTTP_OPTION_MAX_RESPONSE_HEADER_SIZE, 32 * 1024)) {
            return network_failure(GetLastError());
        }
        constexpr DWORD flags = WINHTTP_CALLBACK_FLAG_SENDREQUEST_COMPLETE | WINHTTP_CALLBACK_FLAG_HEADERS_AVAILABLE |
            WINHTTP_CALLBACK_FLAG_READ_COMPLETE | WINHTTP_CALLBACK_FLAG_REQUEST_ERROR | WINHTTP_CALLBACK_FLAG_HANDLES;
        if (WinHttpSetStatusCallback(request_.get(), &http_callback, flags, 0) == WINHTTP_INVALID_STATUS_CALLBACK) {
            return network_failure(GetLastError());
        }
        // The callback retains the buffer until WinHTTP finishes cancellation and closes the handle.
        auto lifetime = std::make_unique<SharedState>(state_);
        context_ = reinterpret_cast<DWORD_PTR>(lifetime.get());
        if (!WinHttpSetOption(request_.get(), WINHTTP_OPTION_CONTEXT_VALUE, &context_, sizeof(context_))) {
            return network_failure(GetLastError());
        }
        static_cast<void>(lifetime.release());
        return {};
    }

    template <class Start>
    [[nodiscard]] std::expected<DWORD, TransportError> await(DWORD completion, std::stop_token stop,
        UpdateDeadline deadline, Start&& start) {
        if (const auto state = ready(stop, deadline); !state) {
            return std::unexpected(state.error());
        }
        {
            const std::scoped_lock lock(state_->mutex);
            state_->completion = 0;
        }
        if (!start()) {
            const auto error = GetLastError();
            if (error != ERROR_IO_PENDING) {
                return network_failure(error);
            }
        }
        std::unique_lock lock(state_->mutex);
        const auto done = state_->signaled.wait_until(lock, stop, deadline, [this, completion] {
            return state_->completion == completion || state_->completion == WINHTTP_CALLBACK_STATUS_REQUEST_ERROR;
        });
        if (const auto state = ready(stop, deadline); !state) {
            return std::unexpected(state.error());
        }
        if (!done) {
            return fail(TransportErrorKind::timeout);
        }
        if (state_->completion == WINHTTP_CALLBACK_STATUS_REQUEST_ERROR) {
            return network_failure(state_->error);
        }
        return state_->length;
    }

    SharedState state_ = std::make_shared<RequestState>();
    HttpHandle session_, connection_, request_;
    UpdateHttpHeaders headers_;
    DWORD_PTR context_{};
};

class WinHttpTransport final : public UpdateTransport {
public:
    [[nodiscard]] std::expected<std::unique_ptr<UpdateResponse>, TransportError> get(std::string_view url,
        std::stop_token stop, UpdateDeadline deadline) override {
        const auto parsed = https_url(url);
        if (!parsed) {
            return fail(TransportErrorKind::redirect_blocked);
        }
        HttpHandle session(WinHttpOpen(L"EasyMarkdown/Windows", WINHTTP_ACCESS_TYPE_NO_PROXY,
            WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC));
        if (!session || !configure_session(session.get())) {
            return network_failure(GetLastError());
        }
        const std::wstring host(parsed->host.begin(), parsed->host.end());
        const std::wstring target(parsed->target.begin(), parsed->target.end());
        HttpHandle connection(WinHttpConnect(session.get(), host.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0));
        if (!connection) {
            return network_failure(GetLastError());
        }
        HttpHandle request(WinHttpOpenRequest(connection.get(), L"GET", target.c_str(), nullptr, WINHTTP_NO_REFERER,
            WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE | WINHTTP_FLAG_ESCAPE_DISABLE | WINHTTP_FLAG_REFRESH));
        if (!request) {
            return network_failure(GetLastError());
        }
        auto response = std::make_unique<WinHttpResponse>(std::move(session), std::move(connection), std::move(request));
        if (const auto sent = response->send(stop, deadline); !sent) {
            return std::unexpected(sent.error());
        }
        return response;
    }

private:
    [[nodiscard]] static bool configure_session(HINTERNET session) noexcept {
        constexpr DWORD tls12 = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
        constexpr DWORD tls13 = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
        if (!set_option(session, WINHTTP_OPTION_SECURE_PROTOCOLS, tls12 | tls13) &&
            !set_option(session, WINHTTP_OPTION_SECURE_PROTOCOLS, tls12)) {
            return false;
        }
        return WinHttpSetTimeouts(session, connection_timeout_ms, connection_timeout_ms,
            transfer_timeout_ms, transfer_timeout_ms) != FALSE;
    }
};

}

DownloadedPackage::DownloadedPackage(fs::path path) noexcept : path_(std::move(path)) {}

DownloadedPackage::DownloadedPackage(DownloadedPackage&& other) noexcept : path_(std::exchange(other.path_, {})) {}

DownloadedPackage::~DownloadedPackage() {
    if (path_.empty()) {
        return;
    }
    try {
        const auto parent = path_.parent_path();
        auto directory = detail::open_directory(parent);
        if (directory) {
            if (!DeleteFileW(path_.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND) {
                OutputDebugStringW(L"EasyMarkdown: cannot remove a staged download.\n");
            }
            directory.reset();
            if (!RemoveDirectoryW(parent.c_str())) {
                OutputDebugStringW(L"EasyMarkdown: cannot remove a staged download directory.\n");
            }
        }
    } catch (const std::exception&) {
        OutputDebugStringW(L"EasyMarkdown: staged download cleanup failed.\n");
    }
}

fs::path DownloadedPackage::release_for_installer() && noexcept {
    return std::exchange(path_, {});
}

std::expected<DownloadedFeed, TransportError> fetch_update_feed(std::stop_token stop) {
    WinHttpTransport transport;
    return fetch_update_feed(transport, stop);
}

std::expected<DownloadedFeed, TransportError> fetch_update_feed(UpdateTransport& transport, std::stop_token stop) {
    return fetch_text(transport, feed_url, false, maximum_feed_bytes, stop, Clock::now() + feed_timeout);
}

std::expected<std::string, TransportError> fetch_release_notes(const VerifiedUpdate& update, std::stop_token stop) {
    WinHttpTransport transport;
    return fetch_release_notes(transport, update, stop);
}

std::expected<std::string, TransportError> fetch_release_notes(UpdateTransport& transport,
    const VerifiedUpdate& update, std::stop_token stop) {
    const auto address = release_notes_url(update);
    if (address.empty()) {
        return fail(TransportErrorKind::invalid_response);
    }
    return fetch_text(transport, address, true, maximum_release_notes_bytes, stop, Clock::now() + notes_timeout)
        .transform([](DownloadedFeed&& value) { return std::move(value.envelope); });
}

std::expected<DownloadedPackage, TransportError> download_update_package(const VerifiedUpdate& update,
    const fs::path& staging_parent, std::stop_token stop, const UpdateProgress& progress) {
    WinHttpTransport transport;
    return download_update_package(transport, update, staging_parent, stop, progress);
}

std::expected<DownloadedPackage, TransportError> download_update_package(UpdateTransport& transport,
    const VerifiedUpdate& update, const fs::path& staging_parent, std::stop_token stop, const UpdateProgress& progress) {
    const auto deadline = Clock::now() + package_timeout;
    auto response = get_response(transport, update.package_url(), true, stop, deadline);
    if (!response) {
        return std::unexpected(response.error());
    }
    const auto length = response->response->headers().content_length;
    if (length && *length > maximum_package_bytes) {
        return fail(TransportErrorKind::too_large);
    }
    if (length && *length != update.package_bytes()) {
        return fail(TransportErrorKind::length_mismatch);
    }

    const auto parent = detail::open_directory(staging_parent);
    const auto path = parent ? detail::final_directory(parent.get()) : std::nullopt;
    const auto id = detail::unique_id();
    if (!path || !id) {
        return fail(TransportErrorKind::filesystem);
    }
    const auto directory = *path / (L".easymarkdown-download-" + *id);
    auto filename = directory / L"EasyMarkdown.zip";
    if (!CreateDirectoryW(directory.c_str(), nullptr)) {
        return fail(TransportErrorKind::filesystem, GetLastError());
    }
    DownloadedPackage result(std::move(filename));
    const auto held_directory = detail::open_directory(directory);
    if (!held_directory) {
        return fail(TransportErrorKind::filesystem);
    }
    const auto raw = CreateFileW(result.path().c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (raw == INVALID_HANDLE_VALUE) {
        return fail(TransportErrorKind::filesystem, GetLastError());
    }
    const detail::FileHandle file(raw);
    const auto package_bytes = update.package_bytes();
    const auto written = receive(*response->response, maximum_package_bytes, package_bytes, stop, deadline,
        [&file, &progress, package_bytes, received = std::uint64_t{}](std::span<const std::byte> bytes) mutable
            -> std::expected<void, TransportError> {
            DWORD count{};
            if (!WriteFile(file.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr)) {
                return fail(TransportErrorKind::filesystem, GetLastError());
            }
            if (count != bytes.size()) {
                return fail(TransportErrorKind::filesystem, ERROR_WRITE_FAULT);
            }
            if (progress) {
                received += count;
                progress(received, package_bytes);
            }
            return {};
        });
    if (!written) {
        return std::unexpected(written.error());
    }
    if (!FlushFileBuffers(file.get())) {
        return fail(TransportErrorKind::filesystem, GetLastError());
    }
    if (const auto state = ready(stop, deadline); !state) {
        return std::unexpected(state.error());
    }
    return result;
}

}
