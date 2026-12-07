#include "reader/local_image.h"
#include "reader/remote_image.h"
#include "reader/remote_image_text.h"

#include <windows.h>
#include <shlwapi.h>
#include <winhttp.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <expected>
#include <memory>
#include <semaphore>
#include <string>
#include <variant>

namespace easymarkdown::reader {
namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using ImageBytes = std::vector<std::uint8_t>;
using Response = std::variant<ImageBytes, std::wstring>;
using Header = std::expected<std::optional<std::wstring>, DWORD>;
using image_reference::equal_case_insensitive;
using image_reference::trim_header_value;

constexpr DWORD maximum_url_characters = 32 * 1024;
constexpr DWORD maximum_header_bytes = 64 * 1024;
constexpr unsigned maximum_redirects = 5;
constexpr auto transfer_timeout = 30s;
std::counting_semaphore<2> network_slots{2};
static_assert(maximum_remote_image_bytes <= maximum_image_buffer_bytes);

struct InternetCloser {
    void operator()(HINTERNET handle) const noexcept { WinHttpCloseHandle(handle); }
};

struct EventCloser {
    void operator()(HANDLE handle) const noexcept { CloseHandle(handle); }
};

using InternetHandle = std::unique_ptr<void, InternetCloser>;
using Event = std::unique_ptr<void, EventCloser>;

struct Url {
    std::wstring host;
    std::wstring target;
    INTERNET_PORT port{};
    bool secure{};
};

class TransferSlot {
public:
    TransferSlot() = default;
    ~TransferSlot() { if (acquired_) network_slots.release(); }
    TransferSlot(const TransferSlot&) = delete;
    TransferSlot& operator=(const TransferSlot&) = delete;

    bool acquire(Clock::time_point deadline, std::stop_token stop) {
        while (!stop.stop_requested() && Clock::now() < deadline) {
            if (network_slots.try_acquire_for(25ms)) {
                acquired_ = true;
                return !stop.stop_requested() && Clock::now() < deadline;
            }
        }
        return false;
    }

private:
    bool acquired_{};
};

struct RequestState {
    Event completed{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    std::atomic<DWORD> completion{};
    std::atomic<DWORD> count{};
    std::array<std::uint8_t, 16 * 1024> buffer{};
    std::shared_ptr<RequestState> callback_lifetime;
};

bool url_text_is_valid(std::wstring_view text) noexcept {
    return !text.empty() && text.size() < maximum_url_characters && std::ranges::none_of(text, [](wchar_t value) {
        return value <= L' ' || (value >= 0x7f && value <= 0x9f) || value == L'\\';
    });
}

bool valid_port(std::wstring_view suffix) noexcept {
    if (suffix.empty()) {
        return true;
    }
    if (!suffix.starts_with(L':') || suffix.size() < 2 || suffix.size() > 6) {
        return false;
    }
    unsigned port = 0;
    for (const auto digit : suffix.substr(1)) {
        if (digit < L'0' || digit > L'9') {
            return false;
        }
        port = port * 10 + static_cast<unsigned>(digit - L'0');
    }
    return port > 0 && port <= 65'535;
}

bool valid_authority(std::wstring_view value) noexcept {
    if (value.empty() || value.find_first_of(L"@%") != value.npos) {
        return false;
    }
    if (value.starts_with(L'[')) {
        const auto end = value.find(L']');
        return end != value.npos && end > 1 && valid_port(value.substr(end + 1));
    }
    const auto delimiter = value.find(L':');
    return delimiter == value.npos || (delimiter > 0 && valid_port(value.substr(delimiter)));
}

std::optional<std::wstring> ascii_host(std::wstring_view host) {
    if (std::ranges::all_of(host, [](wchar_t value) { return value < 0x80; })) {
        return std::wstring(host);
    }
    std::array<wchar_t, 256> punycode{};
    const auto size = IdnToAscii(IDN_USE_STD3_ASCII_RULES, host.data(), static_cast<int>(host.size()),
        punycode.data(), static_cast<int>(punycode.size()));
    if (size <= 0) {
        return std::nullopt;
    }
    return std::wstring(punycode.data(), static_cast<std::size_t>(size));
}

std::optional<Url> parse_url(std::wstring_view reference) {
    if (!is_remote_image_reference(reference) || !url_text_is_valid(reference)) {
        return std::nullopt;
    }
    const auto first = reference.find(L"://") + 3;
    const auto last = reference.find_first_of(L"/?#", first);
    if (!valid_authority(reference.substr(first, last == reference.npos ? last : last - first))) {
        return std::nullopt;
    }
    reference = reference.substr(0, reference.find(L'#'));
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwSchemeLength = parts.dwHostNameLength = parts.dwUrlPathLength = parts.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(reference.data(), static_cast<DWORD>(reference.size()), ICU_REJECT_USERPWD, &parts) ||
        parts.dwHostNameLength == 0 || (parts.nScheme != INTERNET_SCHEME_HTTP && parts.nScheme != INTERNET_SCHEME_HTTPS)) {
        return std::nullopt;
    }
    auto host = ascii_host({parts.lpszHostName, parts.dwHostNameLength});
    if (!host) {
        return std::nullopt;
    }
    std::wstring target = parts.dwUrlPathLength ? std::wstring(parts.lpszUrlPath, parts.dwUrlPathLength) : L"/";
    if (parts.dwExtraInfoLength) {
        target.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
    }
    return Url{std::move(*host), std::move(target), parts.nPort, parts.nScheme == INTERNET_SCHEME_HTTPS};
}

std::optional<std::wstring> next_url(const std::wstring& base, bool secure, std::wstring_view location) {
    if (!url_text_is_valid(location)) {
        return std::nullopt;
    }
    if (location.starts_with(L"//")) {
        return std::wstring(secure ? L"https:" : L"http:").append(location);
    }
    const auto delimiter = location.find_first_of(L":/?#");
    if (delimiter != location.npos && location[delimiter] == L':') {
        return std::wstring(location);
    }
    DWORD length = maximum_url_characters;
    std::wstring combined(length, L'\0');
    const std::wstring relative(location);
    if (FAILED(UrlCombineW(base.c_str(), relative.c_str(), combined.data(), &length, 0))) {
        return std::nullopt;
    }
    combined.resize(length);
    return combined;
}

void CALLBACK request_status(HINTERNET, DWORD_PTR context, DWORD status, LPVOID, DWORD size) noexcept {
    auto* state = reinterpret_cast<RequestState*>(context);
    if (!state) {
        return;
    }
    if (status == WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING) {
        // The final notification releases the buffer even when a canceled read was pending.
        auto lifetime = std::move(state->callback_lifetime);
        return;
    }
    state->count.store(size, std::memory_order_relaxed);
    state->completion.store(status, std::memory_order_release);
    SetEvent(state->completed.get());
}

bool configure_request(HINTERNET handle, const std::shared_ptr<RequestState>& state) noexcept {
    DWORD disabled = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_AUTHENTICATION |
        WINHTTP_DISABLE_KEEP_ALIVE;
    DWORD auto_logon = WINHTTP_AUTOLOGON_SECURITY_LEVEL_HIGH;
    DWORD header_limit = maximum_header_bytes;
    auto context = reinterpret_cast<DWORD_PTR>(state.get());
    if (!state->completed ||
        !WinHttpSetOption(handle, WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled)) ||
        !WinHttpSetOption(handle, WINHTTP_OPTION_AUTOLOGON_POLICY, &auto_logon, sizeof(auto_logon)) ||
        !WinHttpSetOption(handle, WINHTTP_OPTION_MAX_RESPONSE_HEADER_SIZE, &header_limit, sizeof(header_limit)) ||
        !WinHttpSetOption(handle, WINHTTP_OPTION_CONTEXT_VALUE, &context, sizeof(context))) {
        return false;
    }
    if (WinHttpSetStatusCallback(handle, request_status, WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS |
        WINHTTP_CALLBACK_FLAG_HANDLES, 0) == WINHTTP_INVALID_STATUS_CALLBACK) {
        return false;
    }
    state->callback_lifetime = state;
    return true;
}

template<typename Start>
bool complete_request(RequestState& state, HANDLE canceled, Clock::time_point deadline, DWORD completion, Start start) {
    if (WaitForSingleObject(canceled, 0) != WAIT_TIMEOUT || Clock::now() >= deadline) {
        return false;
    }
    if (!ResetEvent(state.completed.get())) {
        return false;
    }
    state.completion.store(0, std::memory_order_relaxed);
    if (!start() && GetLastError() != ERROR_IO_PENDING) {
        return false;
    }
    const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now());
    const auto timeout = static_cast<DWORD>(std::max(remaining, 0ms).count());
    const HANDLE events[]{canceled, state.completed.get()};
    return WaitForMultipleObjects(2, events, FALSE, timeout) == WAIT_OBJECT_0 + 1 &&
        state.completion.load(std::memory_order_acquire) == completion;
}

Header query_header(HINTERNET request, DWORD header) {
    DWORD size = 0;
    if (!WinHttpQueryHeaders(request, header, WINHTTP_HEADER_NAME_BY_INDEX, nullptr, &size, WINHTTP_NO_HEADER_INDEX)) {
        const auto error = GetLastError();
        if (error == ERROR_WINHTTP_HEADER_NOT_FOUND) {
            return std::nullopt;
        }
        if (error != ERROR_INSUFFICIENT_BUFFER) {
            return std::unexpected(error);
        }
    }
    if (size == 0 || size > maximum_header_bytes || size % sizeof(wchar_t) != 0) {
        return std::unexpected(ERROR_INVALID_DATA);
    }
    std::wstring value(size / sizeof(wchar_t), L'\0');
    if (!WinHttpQueryHeaders(request, header, WINHTTP_HEADER_NAME_BY_INDEX, value.data(), &size, WINHTTP_NO_HEADER_INDEX)) {
        return std::unexpected(GetLastError());
    }
    value.resize(size / sizeof(wchar_t));
    return std::optional{std::move(value)};
}

std::optional<std::size_t> checked_length(std::wstring_view value) noexcept {
    value = trim_header_value(value);
    if (value.empty()) {
        return std::nullopt;
    }
    std::size_t size = 0;
    for (const auto digit : value) {
        if (digit < L'0' || digit > L'9') {
            return std::nullopt;
        }
        size = size * 10 + static_cast<std::size_t>(digit - L'0');
        if (size > maximum_remote_image_bytes) {
            return std::nullopt;
        }
    }
    return size;
}

bool accept_headers(HINTERNET request) {
    const auto encoding = query_header(request, WINHTTP_QUERY_CONTENT_ENCODING);
    if (!encoding || (*encoding && !equal_case_insensitive(trim_header_value(**encoding), L"identity"))) {
        return false;
    }
    const auto media = query_header(request, WINHTTP_QUERY_CONTENT_TYPE);
    if (!media || !*media) {
        return media.has_value();
    }
    const auto type = trim_header_value(std::wstring_view(**media).substr(0, (**media).find(L';')));
    // A common static-file response supplies a generic media type. WIC checks the actual raster format.
    return image_reference::is_image_media_type(type) || equal_case_insensitive(type, L"application/octet-stream");
}

std::optional<ImageBytes> read_bytes(HINTERNET request, RequestState& state, HANDLE canceled, Clock::time_point deadline) {
    if (!accept_headers(request)) {
        return std::nullopt;
    }
    const auto declared = query_header(request, WINHTTP_QUERY_CONTENT_LENGTH);
    if (!declared) {
        return std::nullopt;
    }
    const auto limit = *declared ? checked_length(**declared) : std::optional{maximum_remote_image_bytes};
    if (!limit || *limit == 0) {
        return std::nullopt;
    }
    ImageBytes bytes;
    while (true) {
        const auto wanted = static_cast<DWORD>(std::min(state.buffer.size(), *limit - bytes.size() + 1));
        if (!complete_request(state, canceled, deadline, WINHTTP_CALLBACK_STATUS_READ_COMPLETE,
                [&] { return WinHttpReadData(request, state.buffer.data(), wanted, nullptr); })) {
            return std::nullopt;
        }
        const auto count = state.count.load(std::memory_order_relaxed);
        if (count == 0) {
            return !bytes.empty() && (!*declared || bytes.size() == *limit) ? std::optional{std::move(bytes)} : std::nullopt;
        }
        if (count > wanted || count > *limit - bytes.size()) {
            return std::nullopt;
        }
        const auto new_size = bytes.size() + count;
        if (new_size > bytes.capacity()) {
            bytes.reserve(std::min(*limit, std::max(new_size, bytes.capacity() * 2)));
        }
        bytes.insert(bytes.end(), state.buffer.begin(), state.buffer.begin() + count);
    }
}

std::optional<Response> request_image(HINTERNET session, const Url& url, HANDLE canceled, Clock::time_point deadline) {
    const InternetHandle connection(WinHttpConnect(session, url.host.c_str(), url.port, 0));
    if (!connection) {
        return std::nullopt;
    }
    auto state = std::make_shared<RequestState>();
    LPCWSTR accepted[]{L"image/*", nullptr};
    const InternetHandle request(WinHttpOpenRequest(connection.get(), L"GET", url.target.c_str(), nullptr,
        WINHTTP_NO_REFERER, accepted, url.secure ? WINHTTP_FLAG_SECURE : 0));
    if (!request || !configure_request(request.get(), state)) {
        return std::nullopt;
    }
    const bool sent = complete_request(*state, canceled, deadline, WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE, [&] {
        return WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0,
            reinterpret_cast<DWORD_PTR>(state.get()));
    });
    if (!sent || !complete_request(*state, canceled, deadline, WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE,
            [&] { return WinHttpReceiveResponse(request.get(), nullptr); })) {
        return std::nullopt;
    }
    DWORD status = 0;
    DWORD size = sizeof(status);
    if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX)) {
        return std::nullopt;
    }
    if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
        auto location = query_header(request.get(), WINHTTP_QUERY_LOCATION);
        return location && *location ? std::optional<Response>{std::move(**location)} : std::nullopt;
    }
    if (status < 200 || status >= 300) {
        return std::nullopt;
    }
    auto bytes = read_bytes(request.get(), *state, canceled, deadline);
    return bytes ? std::optional<Response>{std::move(*bytes)} : std::nullopt;
}

} // namespace

bool is_remote_image_reference(std::wstring_view reference) noexcept {
    return image_reference::allows_remote_scheme(reference);
}

std::optional<std::vector<std::uint8_t>> download_remote_image(std::wstring_view reference, std::stop_token stop) {
    auto parsed = parse_url(reference);
    if (!parsed || stop.stop_requested()) {
        return std::nullopt;
    }
    const auto deadline = Clock::now() + transfer_timeout;
    TransferSlot slot;
    if (!slot.acquire(deadline, stop)) {
        return std::nullopt;
    }
    const Event canceled(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!canceled) {
        return std::nullopt;
    }
    const std::stop_callback cancel(stop, [event = canceled.get()] { SetEvent(event); });
    const InternetHandle session(WinHttpOpen(L"EasyMarkdown", WINHTTP_ACCESS_TYPE_NO_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC));
    constexpr int request_timeout_ms = 15'000;
    if (!session || !WinHttpSetTimeouts(session.get(), request_timeout_ms, request_timeout_ms,
            request_timeout_ms, request_timeout_ms)) {
        return std::nullopt;
    }
    std::wstring current(reference);
    for (unsigned redirects = 0; redirects <= maximum_redirects && !stop.stop_requested(); ++redirects) {
        auto response = request_image(session.get(), *parsed, canceled.get(), deadline);
        if (!response || stop.stop_requested()) {
            return std::nullopt;
        }
        if (auto* bytes = std::get_if<ImageBytes>(&*response)) {
            return std::move(*bytes);
        }
        if (redirects == maximum_redirects) {
            return std::nullopt;
        }
        auto next = next_url(current, parsed->secure, std::get<std::wstring>(*response));
        if (!next || !image_reference::allows_remote_scheme(*next, parsed->secure)) {
            return std::nullopt;
        }
        parsed = parse_url(*next);
        if (!parsed) {
            return std::nullopt;
        }
        current = std::move(*next);
    }
    return std::nullopt;
}

} // namespace easymarkdown::reader
