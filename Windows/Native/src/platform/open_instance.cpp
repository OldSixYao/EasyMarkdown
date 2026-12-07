#include "platform/open_instance.h"
#include "platform/open_instance_message.h"
#include "platform/open_instance_security.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <iterator>
#include <limits>
#include <mutex>
#include <thread>
#include <utility>

namespace easymarkdown::platform {
namespace {

namespace fs = std::filesystem;
using instance_detail::Handle;

constexpr DWORD transfer_timeout_ms = 1000;
constexpr DWORD reply_read_timeout_ms = 100;
constexpr ULONGLONG no_deadline = std::numeric_limits<ULONGLONG>::max();
constexpr std::size_t maximum_message_bytes = instance_detail::maximum_message_units * sizeof(wchar_t);
constexpr std::size_t maximum_pending_paths = 4 * instance_detail::maximum_paths;
constexpr std::size_t maximum_pending_units = 4 * instance_detail::maximum_message_units;
constexpr std::uint8_t confirmed = 1;
constexpr std::uint8_t receipt = 0xA5;

DWORD remaining(ULONGLONG deadline) noexcept {
    if (deadline == no_deadline) {
        return INFINITE;
    }
    const auto now = GetTickCount64();
    if (now >= deadline) {
        return 0;
    }
    return static_cast<DWORD>(std::min<ULONGLONG>(deadline - now, INFINITE - 1));
}

bool await_operation(HANDLE pipe, HANDLE stop, ULONGLONG deadline, OVERLAPPED& state, DWORD& transferred) noexcept {
    const HANDLE waits[]{state.hEvent, stop};
    if (WaitForMultipleObjects(stop ? 2 : 1, waits, FALSE, remaining(deadline)) == WAIT_OBJECT_0) {
        return GetOverlappedResult(pipe, &state, &transferred, FALSE) != FALSE;
    }
    CancelIoEx(pipe, &state);
    // Named-pipe I/O was canceled. The OVERLAPPED and transfer buffer stay alive until the cancellation completes.
    GetOverlappedResult(pipe, &state, &transferred, TRUE);
    return false;
}

template <class Operation>
bool transfer(HANDLE pipe, HANDLE stop, ULONGLONG deadline, Operation operation, DWORD* size = nullptr) noexcept {
    const Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!event || remaining(deadline) == 0) {
        return false;
    }
    OVERLAPPED state{};
    state.hEvent = event.get();
    DWORD transferred{};
    if (!operation(state, transferred)) {
        if (GetLastError() != ERROR_IO_PENDING || !await_operation(pipe, stop, deadline, state, transferred)) {
            return false;
        }
    }
    if (size) {
        *size = transferred;
    }
    return true;
}

enum class Connection { ready, departed, closed };

Connection connect_listener(HANDLE pipe, HANDLE stop) noexcept {
    DWORD status{};
    const bool connected = transfer(pipe, stop, no_deadline, [pipe, &status](OVERLAPPED& state, DWORD&) {
        if (ConnectNamedPipe(pipe, &state)) {
            return true;
        }
        status = GetLastError();
        return status == ERROR_PIPE_CONNECTED;
    });
    if (connected) {
        return Connection::ready;
    }
    return status == ERROR_NO_DATA ? Connection::departed : Connection::closed;
}

bool read_bytes(HANDLE pipe, HANDLE stop, ULONGLONG deadline, void* buffer, DWORD size, DWORD& received) noexcept {
    return transfer(pipe, stop, deadline, [pipe, buffer, size](OVERLAPPED& state, DWORD& transferred) {
        return ReadFile(pipe, buffer, size, &transferred, &state);
    }, &received);
}

bool write_bytes(HANDLE pipe, HANDLE stop, ULONGLONG deadline, const void* buffer, DWORD size) noexcept {
    DWORD written{};
    return transfer(pipe, stop, deadline, [pipe, buffer, size](OVERLAPPED& state, DWORD& transferred) {
        return WriteFile(pipe, buffer, size, &transferred, &state);
    }, &written) && written == size;
}

Handle connect_client(const std::wstring& endpoint, ULONGLONG deadline) noexcept {
    while (remaining(deadline)) {
        const HANDLE pipe = CreateFileW(endpoint.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
            FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
        if (pipe != INVALID_HANDLE_VALUE) {
            return Handle(pipe);
        }
        const auto status = GetLastError();
        const auto wait = remaining(deadline);
        if (status != ERROR_PIPE_BUSY || !wait || !WaitNamedPipeW(endpoint.c_str(), wait)) {
            return {};
        }
    }
    return {};
}

} // namespace

class OpenInstance::Impl {
public:
    explicit Impl(const fs::path& scope) : identity_(instance_detail::process_identity(GetCurrentProcessId())) {
        if (identity_) {
            name_ = instance_detail::instance_pipe_name(*identity_, scope);
        }
    }

    ~Impl() {
        if (worker_.joinable()) {
            SetEvent(stop_.get());
            worker_.join();
        }
    }

    bool forward(std::span<const fs::path> paths) const {
        if (!name_ || paths.empty()) {
            return false;
        }
        const auto request = instance_detail::encode_open_message(paths);
        if (!request) {
            return false;
        }
        const auto deadline = GetTickCount64() + transfer_timeout_ms;
        const Handle pipe = connect_client(*name_, deadline);
        ULONG server{};
        if (!pipe || !GetNamedPipeServerProcessId(pipe.get(), &server) || !instance_detail::same_process_scope(*identity_, server)) {
            return false;
        }
        if (!write_bytes(pipe.get(), nullptr, deadline, request->data(), static_cast<DWORD>(request->size() * sizeof(wchar_t)))) {
            return false;
        }
        std::uint8_t result{};
        DWORD received{};
        if (!read_bytes(pipe.get(), nullptr, deadline, &result, sizeof(result), received) || received != sizeof(result)) {
            return false;
        }
        // The listener keeps the connection open until this receipt arrives or its short receipt deadline expires.
        write_bytes(pipe.get(), nullptr, deadline, &receipt, sizeof(receipt));
        return result == confirmed;
    }

    bool listen() {
        if (!name_) {
            return false;
        }
        if (worker_.joinable()) {
            return owner_ == GetCurrentThreadId();
        }
        auto pipe = instance_detail::create_listening_pipe(*identity_, *name_);
        if (!pipe) {
            return false;
        }
        stop_.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!stop_) {
            return false;
        }
        MSG create_message_queue{};
        PeekMessageW(&create_message_queue, nullptr, 0, 0, PM_NOREMOVE);
        owner_ = GetCurrentThreadId();
        worker_ = std::thread([this, pipe = std::move(pipe)] { run(pipe.get()); });
        return true;
    }

    std::vector<fs::path> take_pending() {
        const std::scoped_lock lock(pending_mutex_);
        pending_units_ = 0;
        return std::exchange(pending_, {});
    }

    bool pause_if_idle() noexcept {
        const std::scoped_lock lock(pending_mutex_);
        if (!pending_.empty()) {
            return false;
        }
        paused_ = true;
        return true;
    }

    void resume() noexcept {
        const std::scoped_lock lock(pending_mutex_);
        paused_ = false;
    }

private:
    void run(HANDLE pipe) noexcept {
        while (WaitForSingleObject(stop_.get(), 0) == WAIT_TIMEOUT) {
            const auto connected = connect_listener(pipe, stop_.get());
            if (connected == Connection::closed) {
                return;
            }
            if (connected == Connection::ready) {
                try {
                    exchange(pipe);
                } catch (...) {
                    // An invalid request or an allocation failure must remain local to this connection.
                }
            }
            DisconnectNamedPipe(pipe);
        }
    }

    void exchange(HANDLE pipe) {
        if (WaitForSingleObject(stop_.get(), 0) != WAIT_TIMEOUT) {
            return;
        }
        const auto deadline = GetTickCount64() + transfer_timeout_ms;
        ULONG client{};
        if (!GetNamedPipeClientProcessId(pipe, &client) || !instance_detail::same_process_scope(*identity_, client)) {
            return;
        }
        std::array<wchar_t, instance_detail::maximum_message_units> request;
        DWORD length{};
        if (!read_bytes(pipe, stop_.get(), deadline, request.data(), static_cast<DWORD>(maximum_message_bytes), length) ||
            length % sizeof(wchar_t) != 0) {
            return;
        }
        auto paths = instance_detail::decode_open_message(std::span(request.data(), length / sizeof(wchar_t)));
        const std::uint8_t result = paths && enqueue(*paths, length / sizeof(wchar_t)) ? confirmed : 0;
        if (write_bytes(pipe, stop_.get(), deadline, &result, sizeof(result))) {
            const auto receipt_deadline = std::min(deadline, GetTickCount64() + reply_read_timeout_ms);
            std::uint8_t read_receipt{};
            DWORD received{};
            read_bytes(pipe, stop_.get(), receipt_deadline, &read_receipt, sizeof(read_receipt), received);
        }
    }

    bool enqueue(std::vector<fs::path>& paths, std::size_t units) {
        const std::scoped_lock lock(pending_mutex_);
        if (paused_ || paths.size() > maximum_pending_paths - pending_.size() || units > maximum_pending_units - pending_units_) {
            return false;
        }
        if (pending_.empty()) {
            if (!PostThreadMessageW(owner_, open_instance_message, 0, 0)) {
                return false;
            }
            pending_ = std::move(paths);
        } else {
            pending_.insert(pending_.end(), std::make_move_iterator(paths.begin()), std::make_move_iterator(paths.end()));
        }
        pending_units_ += units;
        return true;
    }

    std::optional<instance_detail::ProcessIdentity> identity_;
    std::optional<std::wstring> name_;
    Handle stop_;
    DWORD owner_{};
    std::mutex pending_mutex_;
    std::vector<fs::path> pending_;
    std::size_t pending_units_{};
    bool paused_{};
    std::thread worker_;
};

OpenInstance::OpenInstance(const fs::path& scope) : impl_(std::make_unique<Impl>(scope)) {}
OpenInstance::~OpenInstance() = default;

bool OpenInstance::forward(std::span<const fs::path> paths) const noexcept {
    try {
        return impl_->forward(paths);
    } catch (...) {
        return false;
    }
}

bool OpenInstance::listen() noexcept {
    try {
        return impl_->listen();
    } catch (...) {
        return false;
    }
}

std::vector<fs::path> OpenInstance::take_pending() {
    return impl_->take_pending();
}

bool OpenInstance::pause_if_idle() noexcept { return impl_->pause_if_idle(); }
void OpenInstance::resume() noexcept { impl_->resume(); }

} // namespace easymarkdown::platform
