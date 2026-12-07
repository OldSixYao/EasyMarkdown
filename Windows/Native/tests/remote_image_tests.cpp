#include "reader/remote_image.h"
#include "reader/remote_image_text.h"

#include <winsock2.h>
#include <ws2tcpip.h>

#include "reader/gif_animation_decode_slot.h"
#include "reader/local_image_queue.h"

#include <array>
#include <chrono>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <semaphore>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace std::chrono_literals;
using easymarkdown::reader::decode_data_image;
using easymarkdown::reader::download_remote_image;
using easymarkdown::reader::maximum_inline_image_url_bytes;
using easymarkdown::reader::maximum_remote_image_bytes;

void check(bool condition, const char* reason) {
    if (!condition) {
        throw std::runtime_error(reason);
    }
}

class Winsock {
public:
    Winsock() {
        WSADATA data{};
        check(WSAStartup(MAKEWORD(2, 2), &data) == 0, "Winsock initialization failed");
    }
    ~Winsock() { WSACleanup(); }
    Winsock(const Winsock&) = delete;
    Winsock& operator=(const Winsock&) = delete;
};

class Socket {
public:
    explicit Socket(SOCKET value) noexcept : value_(value) {}
    ~Socket() { if (value_ != INVALID_SOCKET) closesocket(value_); }
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
    [[nodiscard]] SOCKET get() const noexcept { return value_; }
private:
    SOCKET value_;
};

bool send_all(SOCKET socket, std::string_view bytes) noexcept {
    while (!bytes.empty()) {
        const int sent = send(socket, bytes.data(), static_cast<int>(bytes.size()), 0);
        if (sent <= 0) {
            return false;
        }
        bytes.remove_prefix(static_cast<std::size_t>(sent));
    }
    return true;
}

using Reply = std::function<void(SOCKET, std::stop_token)>;

Reply response(std::string bytes) {
    return [bytes = std::move(bytes)](SOCKET socket, std::stop_token) {
        static_cast<void>(send_all(socket, bytes));
    };
}

class LoopbackServer {
public:
    explicit LoopbackServer(std::vector<Reply> replies)
        : listener_(socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)), replies_(std::move(replies)) {
        check(listener_.get() != INVALID_SOCKET, "socket creation failed");
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        check(bind(listener_.get(), reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0,
            "bind to loopback failed");
        check(listen(listener_.get(), SOMAXCONN) == 0, "loopback listen failed");
        int size = sizeof(address);
        check(getsockname(listener_.get(), reinterpret_cast<sockaddr*>(&address), &size) == 0,
            "could not determine loopback port");
        port_ = ntohs(address.sin_port);
        worker_ = std::jthread([this](std::stop_token stop) { serve(stop); });
    }

    [[nodiscard]] std::uint16_t port() const noexcept { return port_; }

    [[nodiscard]] std::wstring url(std::wstring_view path = L"/image.png") const {
        return (L"http://127.0.0.1:" + std::to_wstring(port_)).append(path);
    }

    [[nodiscard]] std::vector<std::string> requests() const {
        const std::scoped_lock lock(mutex_);
        return requests_;
    }

private:
    bool ready() const {
        fd_set read_set{};
        FD_SET(listener_.get(), &read_set);
        TIMEVAL slice{0, 20'000};
        return select(0, &read_set, nullptr, nullptr, &slice) > 0;
    }

    bool collect_request(SOCKET client) {
        constexpr DWORD timeout_ms = 2000;
        const auto* value = reinterpret_cast<const char*>(&timeout_ms);
        setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, value, sizeof(timeout_ms));
        setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, value, sizeof(timeout_ms));
        std::string request;
        std::array<char, 1024> chunk{};
        while (request.size() < 32 * 1024) {
            const auto read = recv(client, chunk.data(), static_cast<int>(chunk.size()), 0);
            if (read <= 0) {
                return false;
            }
            request.append(chunk.data(), static_cast<std::size_t>(read));
            if (request.find("\r\n\r\n") != std::string::npos) {
                const std::scoped_lock lock(mutex_);
                requests_.push_back(std::move(request));
                return true;
            }
        }
        return false;
    }

    void serve(std::stop_token stop) {
        std::size_t count = 0;
        while (!stop.stop_requested()) {
            if (!ready()) {
                continue;
            }
            const Socket client(accept(listener_.get(), nullptr, nullptr));
            if (client.get() != INVALID_SOCKET && collect_request(client.get()) && count < replies_.size()) {
                replies_[count++](client.get(), stop);
            }
        }
    }

    Socket listener_;
    std::vector<Reply> replies_;
    std::uint16_t port_{};
    mutable std::mutex mutex_;
    std::vector<std::string> requests_;
    std::jthread worker_;
};

constexpr std::string_view gif_header{"GIF89a"};

std::string redirect(std::string_view location, std::string_view extra = {}) {
    return std::string("HTTP/1.1 302 Found\r\nConnection: close\r\nContent-Length: 0\r\nLocation: ")
        .append(location).append("\r\n").append(extra).append("\r\n");
}

void data_images() {
    const std::vector<std::uint8_t> gif(gif_header.begin(), gif_header.end());
    check(decode_data_image(L"DATA:IMAGE/GIF;base64,R0lGODlh") == gif, "base64 GIF was not decoded");
    check(decode_data_image(L"data:image/png;charset=utf-8;BASE64,TQ%3D%3D") == std::vector<std::uint8_t>{'M'},
        "percent-encoded padding was not decoded");
    check(decode_data_image(L"data:image/png,%00%ff+春") ==
        std::vector<std::uint8_t>{0, 255, '+', 0xe6, 0x98, 0xa5}, "percent data was not decoded as UTF-8 bytes");
    for (const auto malformed : {L"data:text/html;base64,QQ==", L"data:image/png;base64,", L"data:image/png,%x0",
             L"data:image/png;base64,Q===", L"data:image/png;base64,QR==", L"data:image/png;base64,Q Q=", L"data:image/,,,"}) {
        check(!decode_data_image(malformed), "a malformed data URL was accepted");
    }
    std::wstring huge = L"data:image/png,";
    huge.append(maximum_inline_image_url_bytes / 2, L'字');
    check(!decode_data_image(huge), "the data URL allowance was not enforced in UTF-8 bytes");
    check(easymarkdown::reader::is_data_image_reference(L"dAtA:image/jpeg,x"), "data scheme not recognized");
    check(easymarkdown::reader::is_remote_image_reference(L"HtTpS://example.invalid/path"), "HTTPS not recognized");
}

void successful_requests_and_relative_redirect() {
    const auto ok = response("HTTP/1.1 200 OK\r\nContent-Type: image/gif; test=1\r\n"
        "Transfer-Encoding: chunked\r\nConnection: close\r\n\r\n3\r\nGIF\r\n3\r\n89a\r\n0\r\n\r\n");
    const LoopbackServer server({response(redirect("../second%20image.gif?sample=2",
        "Set-Cookie: tracker=never-send\r\n")), ok});
    const auto bytes = download_remote_image(server.url(L"/first/source.gif#ignored"));
    check(bytes == std::vector<std::uint8_t>(gif_header.begin(), gif_header.end()), "redirected image bytes differ");
    const auto requests = server.requests();
    check(requests.size() == 2 && requests[0].starts_with("GET /first/source.gif HTTP/") &&
        requests[1].starts_with("GET /second%20image.gif?sample=2 HTTP/"), "unexpected requests after the redirect");
    check(requests[1].find("tracker=never-send") == std::string::npos &&
        requests[1].find("Referer:") == std::string::npos, "the redirect leaked credentials or context");
}

void invalid_destinations_and_authentication() {
    using easymarkdown::reader::image_reference::allows_remote_scheme;
    check(!allows_remote_scheme(L"HTTP://127.0.0.1", true) && allows_remote_scheme(L"HTTPS://127.0.0.1", true),
        "the secure redirect rule allowed a protocol downgrade");
    const LoopbackServer forbidden({});
    const auto port = std::to_wstring(forbidden.port());
    for (const auto& url : {L"http://alice:secret@127.0.0.1:" + port, L"http://%61lice@127.0.0.1:" + port,
             L"http://@127.0.0.1:" + port, L"http://127.0.0.1:" + port + L"/x\r\nOther: x",
             L"http://127.0.0.1:" + port + L"/back\\slash", L"ftp://127.0.0.1:" + port}) {
        check(!download_remote_image(url), "an invalid initial URL was accepted");
    }
    const auto bad_redirect = "//user@127.0.0.1:" + std::to_string(forbidden.port()) + "/image.gif";
    const LoopbackServer source({response(redirect(bad_redirect)), response(redirect("file:///C:/unused.jpg")),
        response("HTTP/1.1 401 Unauthorized\r\nWWW-Authenticate: Negotiate\r\nContent-Length: 0\r\nConnection: close\r\n\r\n")});
    check(!download_remote_image(source.url()), "a credential-bearing redirect was accepted");
    check(!download_remote_image(source.url()), "a file redirect was accepted");
    check(!download_remote_image(source.url()), "the client authenticated or accepted a 401");
    check(source.requests().size() == 3 && forbidden.requests().empty(), "the client requested an unsafe destination or retried authentication");
}

void redirect_limit() {
    const LoopbackServer server(std::vector<Reply>(12, response(redirect("/loop.gif"))));
    check(!download_remote_image(server.url()), "a redirect loop succeeded");
    check(server.requests().size() >= 2 && server.requests().size() <= 6, "the redirect count was not bounded");
}

void response_limits() {
    const auto oversized = response("HTTP/1.1 200 OK\r\nContent-Type: image/png\r\nConnection: close\r\nContent-Length: " +
        std::to_string(maximum_remote_image_bytes + 1) + "\r\n\r\n");
    const auto wrong_mime = response("HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nConnection: close\r\nContent-Length: 6\r\n\r\nGIF89a");
    const auto compressed = response("HTTP/1.1 200 OK\r\nContent-Type: image/gif\r\nContent-Encoding: gzip\r\n"
        "Content-Length: 6\r\nConnection: close\r\n\r\nGIF89a");
    const auto truncated = response("HTTP/1.1 200 OK\r\nContent-Type: image/gif\r\nConnection: close\r\nContent-Length: 100\r\n\r\nGIF89a");
    const auto unlimited = [](SOCKET socket, std::stop_token stop) {
        constexpr std::size_t chunk_size = 64 * 1024;
        const std::string chunk = "10000\r\n" + std::string(chunk_size, 'a') + "\r\n";
        if (!send_all(socket, "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nContent-Type: image/png\r\nConnection: close\r\n\r\n")) {
            return;
        }
        for (std::size_t sent = 0; sent <= maximum_remote_image_bytes && !stop.stop_requested(); sent += chunk_size) {
            if (!send_all(socket, chunk)) {
                return;
            }
        }
        static_cast<void>(send_all(socket, "0\r\n\r\n"));
    };
    const LoopbackServer server({oversized, wrong_mime, compressed, truncated, unlimited});
    for (const auto message : {"oversized Content-Length was accepted", "non-image MIME was accepted", "compressed transport was accepted",
             "truncated Content-Length was accepted", "oversized chunked response was accepted"}) {
        check(!download_remote_image(server.url()), message);
    }
    check(server.requests().size() == 5, "not all response limits were exercised");
}

void cancel_pending_read() {
    std::binary_semaphore headers_sent{0};
    const LoopbackServer server({[&headers_sent](SOCKET socket, std::stop_token stop) {
        static_cast<void>(send_all(socket, "HTTP/1.1 200 OK\r\nContent-Type: image/gif\r\nContent-Length: 600\r\n\r\nGIF89a"));
        headers_sent.release();
        while (!stop.stop_requested()) {
            std::this_thread::sleep_for(5ms);
        }
    }});
    std::stop_source request;
    std::optional<std::vector<std::uint8_t>> bytes;
    std::jthread download([&] { bytes = download_remote_image(server.url(), request.get_token()); });
    const bool started = headers_sent.try_acquire_for(2s);
    const auto start = std::chrono::steady_clock::now();
    request.request_stop();
    download.join();
    check(started && server.requests().size() == 1, "the server did not see the canceled request");
    check(!bytes && std::chrono::steady_clock::now() - start < 2s, "canceling did not promptly interrupt the pending transfer");
    check(!download_remote_image(server.url(), request.get_token()) && server.requests().size() == 1,
        "a pre-canceled download started a request");
}

void global_network_budget() {
    std::counting_semaphore<3> requests{0};
    const Reply pause = [&requests](SOCKET, std::stop_token stop) {
        requests.release();
        while (!stop.stop_requested()) {
            std::this_thread::sleep_for(5ms);
        }
    };
    const std::array servers{
        std::make_unique<LoopbackServer>(std::vector{pause}),
        std::make_unique<LoopbackServer>(std::vector{pause}),
        std::make_unique<LoopbackServer>(std::vector{pause}),
    };
    std::array<std::jthread, servers.size()> workers;
    for (std::size_t index = 0; index < workers.size(); ++index) {
        workers[index] = std::jthread([&, index](std::stop_token stop) {
            static_cast<void>(download_remote_image(servers[index]->url(), stop));
        });
    }
    check(requests.try_acquire_for(2s) && requests.try_acquire_for(2s), "the reader did not start two remote image requests");
    check(!requests.try_acquire_for(200ms), "the image workers exceeded the global network budget");
    for (std::size_t index = 0; index < servers.size(); ++index) {
        if (!servers[index]->requests().empty()) {
            workers[index].request_stop();
            break;
        }
    }
    check(requests.try_acquire_for(2s), "canceling an image request did not release its network slot");
}

easymarkdown::reader::ImageDecodeResult wait_for_image(easymarkdown::reader::ImageDecodeQueue& queue) {
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (std::chrono::steady_clock::now() < deadline) {
        auto results = queue.take_completed();
        if (!results.empty()) {
            check(results.size() == 1, "unexpected queued image result count");
            return std::move(results.front());
        }
        std::this_thread::sleep_for(5ms);
    }
    throw std::runtime_error("the image queue did not complete");
}

void queue_requires_remote_permission() {
    using easymarkdown::reader::ImageDecodeQueue;
    constexpr std::wstring_view pixel = L"data:image/png;base64,"
        L"iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGP438DQAAAGAQIADTyPKQAAAABJRU5ErkJggg==";
    const auto bytes = decode_data_image(pixel);
    check(bytes.has_value(), "invalid PNG fixture");
    std::string reply = "HTTP/1.1 200 OK\r\nContent-Type: image/png\r\nConnection: close\r\nContent-Length: " +
        std::to_string(bytes->size()) + "\r\n\r\n";
    reply.append(reinterpret_cast<const char*>(bytes->data()), bytes->size());
    const LoopbackServer server({response(std::move(reply))});
    const auto reference = server.url();
    ImageDecodeQueue queue(nullptr, WM_APP + 105);

    queue.replace_requests({}, {{reference}});
    check(!wait_for_image(queue).image && server.requests().empty(), "the default image queue contacted a remote endpoint");
    queue.replace_requests({}, {{reference}}, true);
    const auto loaded = wait_for_image(queue);
    check(loaded.image && loaded.image->width == 1 && loaded.image->height == 1 && server.requests().size() == 1,
        "explicit permission did not decode the remote PNG");
    queue.replace_requests({}, {{reference}}, false);
    check(!wait_for_image(queue).image && server.requests().size() == 1, "disabling remote images kept the downloaded resource");
}

void svg_viewports_share_one_remote_source_until_permission_changes() {
    using namespace easymarkdown::reader;
    constexpr std::string_view svg = R"svg(<svg width="80" height="40" viewBox="0 0 80 40"><style>
        @media (width &gt;= 50px) { rect { fill: blue } }
        </style><rect width="80" height="40" fill="red"/></svg>)svg";
    const auto reply = "HTTP/1.1 200 OK\r\nContent-Type: image/svg+xml\r\nConnection: close\r\nContent-Length: " +
        std::to_string(svg.size()) + "\r\n\r\n" + std::string(svg);
    const LoopbackServer server({response(reply)});
    const auto reference = server.url();
    ImageDecodeQueue queue(nullptr, WM_APP + 105);
    queue.replace_requests({}, {{reference}}, true);
    const auto metadata = wait_for_image(queue);
    check(metadata.responsive_intrinsic_size == SvgViewport{80, 40} && !metadata.image, "report the vector size before drawing its instances");

    queue.replace_requests({}, {{reference, {24, 12}}}, true);
    const auto narrow = wait_for_image(queue);
    check(narrow.image && narrow.image->width == 24 && narrow.image->source_width == 80 && narrow.image->pixels[2] == 255,
        "evaluate the first embedded viewport in CSS pixels");
    queue.replace_requests({}, {{reference, {72, 36}}}, true);
    const auto wide = wait_for_image(queue);
    check(wide.image && wide.image->width == 72 && wide.image->source_width == 80 && wide.image->pixels[0] == 255,
        "render a second instance from the same downloaded source");
    check(server.requests().size() == 1, "changing the viewport must not fetch a retained SVG again");

    queue.replace_requests({}, {{reference, {72, 36}}}, false);
    check(!wait_for_image(queue).image && server.requests().size() == 1, "disabling remote images must discard the retained SVG source");
}

void queued_transfers_keep_permission_until_decode() {
    using namespace easymarkdown::reader;
    constexpr std::wstring_view pixel = L"data:image/png;base64,"
        L"iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGP438DQAAAGAQIADTyPKQAAAABJRU5ErkJggg==";
    const auto bytes = decode_data_image(pixel);
    check(bytes.has_value(), "invalid PNG fixture");
    std::string reply = "HTTP/1.1 200 OK\r\nContent-Type: image/png\r\nConnection: close\r\nContent-Length: " +
        std::to_string(bytes->size()) + "\r\n\r\n";
    reply.append(reinterpret_cast<const char*>(bytes->data()), bytes->size());
    std::counting_semaphore<3> replies{0};
    const Reply send_image = [&](SOCKET socket, std::stop_token) {
        static_cast<void>(send_all(socket, reply));
        replies.release();
    };
    const LoopbackServer server({send_image, send_image, send_image});
    auto held_decode = acquire_image_decode_slot({});
    check(held_decode.owns_lock(), "could not pause image decoding");
    // The queues are headless. These identities are used only as cache keys, never as receiver windows.
    std::array<int, 3> documents{};
    ImageCacheBudget budget;
    ImageDecodeQueue first(nullptr, WM_APP + 105, budget, reinterpret_cast<HWND>(&documents[0]));
    ImageDecodeQueue second(nullptr, WM_APP + 105, budget, reinterpret_cast<HWND>(&documents[1]));
    ImageDecodeQueue third(nullptr, WM_APP + 105, budget, reinterpret_cast<HWND>(&documents[2]));
    first.replace_requests({}, {{server.url(L"/first.png")}}, true);
    check(replies.try_acquire_for(2s), "the first transfer did not arrive");
    second.replace_requests({}, {{server.url(L"/second.png")}}, true);
    check(replies.try_acquire_for(2s), "the second transfer did not arrive");
    third.replace_requests({}, {{server.url(L"/third.png")}}, true);
    check(!replies.try_acquire_for(200ms), "another window fetched an image while both decoded results waited");

    first.replace_requests({}, {});
    check(replies.try_acquire_for(2s), "canceling a queued decode did not release the encoded image slot");
    held_decode.unlock();
    check(wait_for_image(second).image && wait_for_image(third).image && first.take_completed().empty(),
        "the live images did not decode or a canceled result escaped");
}

} // namespace

int main() {
    try {
        const Winsock winsock;
        const std::pair<const char*, void(*)()> tests[]{
            {"data image input", data_images},
            {"chunked image and safe relative redirect", successful_requests_and_relative_redirect},
            {"URL and authentication restrictions", invalid_destinations_and_authentication},
            {"redirect limit", redirect_limit},
            {"response type, length, and stream limits", response_limits},
            {"cancel an incomplete transfer", cancel_pending_read},
            {"global network budget", global_network_budget},
            {"image queue requires remote permission", queue_requires_remote_permission},
            {"SVG viewports share one permitted remote source", svg_viewports_share_one_remote_source_until_permission_changes},
            {"encoded budget spans transfer, decode, and cancellation", queued_transfers_keep_permission_until_decode},
        };
        for (const auto& [title, test] : tests) {
            test();
            std::cout << "PASS " << title << '\n';
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
