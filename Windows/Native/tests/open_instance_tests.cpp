#include "platform/open_instance.h"
#include "platform/open_instance_message.h"
#include "platform/open_instance_security.h"

#include <windows.h>

#include <array>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace fs = std::filesystem;
using easymarkdown::platform::OpenInstance;
using easymarkdown::platform::open_instance_message;
namespace detail = easymarkdown::platform::instance_detail;

struct CloseHandleOnExit {
    void operator()(HANDLE handle) const noexcept { CloseHandle(handle); }
};
using Handle = std::unique_ptr<void, CloseHandleOnExit>;

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

class Fixture {
public:
    Fixture() {
        const auto base = fs::temp_directory_path();
        folder = base / (L"EasyMarkdown-open-instance-" + std::to_wstring(GetCurrentProcessId()) +
            L"-" + std::to_wstring(GetTickCount64()));
        require(fs::create_directory(folder), "create unique test directory");
        first = folder / L"第一 🪶.md";
        second = folder / L"Second.txt";
        alternate = folder / L"Different copy.exe";
        std::ofstream(first, std::ios::binary).write("one", 3);
        std::ofstream(second, std::ios::binary).write("two", 3);
    }

    ~Fixture() {
        std::error_code error;
        fs::remove(first, error);
        fs::remove(second, error);
        fs::remove(alternate, error);
        fs::remove(folder, error);
    }

    fs::path folder, first, second, alternate;
};

fs::path current_program() {
    std::wstring buffer(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    require(length != 0 && length < buffer.size(), "determine test program path");
    buffer.resize(length);
    return buffer;
}

Handle start_sender(const fs::path& program, const fs::path& scope, std::span<const fs::path> paths,
    const fs::path& directory, std::wstring_view mode = L"--send") {
    std::wstring command = L"\"" + program.native() + L"\" ";
    command.append(mode).append(L" \"").append(scope.native()).append(L"\"");
    for (const auto& path : paths) {
        command += L" \"" + path.native() + L"\"";
    }
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    require(CreateProcessW(program.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
        nullptr, directory.c_str(), &startup, &process) != FALSE, "start a hidden sender process");
    CloseHandle(process.hThread);
    return Handle(process.hProcess);
}

DWORD wait_for_sender(const Handle& sender) {
    if (WaitForSingleObject(sender.get(), 4000) != WAIT_OBJECT_0) {
        TerminateProcess(sender.get(), 1);
        throw std::runtime_error("sender did not return within its deadline");
    }
    DWORD code = 0;
    require(GetExitCodeProcess(sender.get(), &code) != FALSE, "read sender status");
    return code;
}

unsigned drain_notifications() {
    MSG message{};
    unsigned count = 0;
    while (PeekMessageW(&message, nullptr, open_instance_message, open_instance_message, PM_REMOVE)) {
        ++count;
    }
    return count;
}

void test_delivery(const Fixture& fixture, const fs::path& program) {
    const auto scope = fixture.folder / L"delivery";
    OpenInstance receiver(scope);
    require(receiver.listen(), "create the first endpoint");
    OpenInstance duplicate(scope);
    require(!duplicate.listen(), "prevent another listener using the same endpoint");

    const std::array input{fixture.first.filename(), fs::path(L".\\Second.txt")};
    auto client = start_sender(program, scope, input, fixture.folder);
    require(wait_for_sender(client) == 0, "forward a multiple-file request");
    require(!receiver.pause_if_idle(), "do not close with an accepted request waiting");
    require(drain_notifications() == 1, "post a notification to the listening thread");
    require(receiver.take_pending() == std::vector<fs::path>{fixture.first, fixture.second},
        "retain Unicode paths and use the sender's working directory");
    require(receiver.take_pending().empty(), "take each path once");

    const std::array next{fixture.second};
    require(receiver.pause_if_idle(), "stop accepting requests before closing the last window");
    client = start_sender(program, scope, next, fixture.folder);
    require(wait_for_sender(client) == 5, "a paused app makes a new launch open locally");
    require(receiver.take_pending().empty(), "paused requests are not silently accepted");
    receiver.resume();
    client = start_sender(program, scope, next, fixture.folder);
    require(wait_for_sender(client) == 0, "accept a second request after disconnecting");
    require(drain_notifications() == 1 && receiver.take_pending() == std::vector{fixture.second},
        "wake the owner for another request");
}

void test_isolation(const Fixture& fixture, const fs::path& program) {
    const auto scope = fixture.folder / L"same-scope";
    OpenInstance receiver(scope);
    require(receiver.listen(), "start an isolated listener");
    const std::array request{fixture.first};

    auto other_scope = start_sender(program, fixture.folder / L"other-scope", request, fixture.folder);
    require(wait_for_sender(other_scope) == 5, "do not forward across different scopes");
    require(fs::copy_file(program, fixture.alternate), "create a disposable copy to test installation isolation");
    auto other_program = start_sender(fixture.alternate, scope, request, fixture.folder);
    require(wait_for_sender(other_program) == 5, "do not forward across installation paths");
    require(drain_notifications() == 0 && receiver.take_pending().empty(), "discard foreign requests");
}

void test_validation(const Fixture& fixture, const fs::path& program) {
    const auto scope = fixture.folder / L"validation";
    OpenInstance receiver(scope);
    require(receiver.listen(), "start endpoint for validation");
    for (const auto& path : {fs::path(L"\\\\server\\share\\example.md"), fs::path(L"\\\\.\\PhysicalDrive0"),
             fixture.folder / L"Second.txt:hidden", fixture.folder / L"nUl.txt", fixture.folder / L"trailing.md. "}) {
        const std::array request{fixture.first, path};
        auto client = start_sender(program, scope, request, fixture.folder);
        require(wait_for_sender(client) == 5, "reject the entire request when one path is unsupported");
    }
    const std::vector oversized(33, fixture.first);
    auto client = start_sender(program, scope, oversized, fixture.folder);
    require(wait_for_sender(client) == 5, "reject more than 32 paths");
    require(drain_notifications() == 0 && receiver.take_pending().empty(), "invalid requests never reach the window thread");
}

void test_decoding(const Fixture& fixture) {
    const std::array paths{fixture.first, fixture.second};
    const auto encoded = detail::encode_open_message(paths);
    require(encoded.has_value(), "encode the portable request");
    require(detail::decode_open_message(*encoded) == std::vector<fs::path>{fixture.first, fixture.second},
        "decode the matching protocol version");
    for (std::size_t length = 0; length < encoded->size(); ++length) {
        require(!detail::decode_open_message(std::span(encoded->data(), length)), "reject a truncated packet");
    }
    auto invalid = *encoded;
    invalid[1] = 90;
    require(!detail::decode_open_message(invalid), "reject an unknown protocol version");
    invalid = *encoded;
    invalid.push_back(L'x');
    require(!detail::decode_open_message(invalid), "reject extraneous payload");
    invalid = *encoded;
    invalid[4] = L'\0';
    require(!detail::decode_open_message(invalid), "reject a UTF-16 path with embedded NUL");
}

void test_timeout(const Fixture& fixture, const fs::path& program) {
    const auto scope = fixture.folder / L"stalled-endpoint";
    const auto token = L"Local\\EasyMarkdownOpenTest-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
        std::to_wstring(GetTickCount64());
    const Handle ready(CreateEventW(nullptr, TRUE, FALSE, (token + L"-ready").c_str()));
    const Handle done(CreateEventW(nullptr, TRUE, FALSE, (token + L"-done").c_str()));
    require(ready && done, "prepare private test events");
    const std::array arguments{fs::path(token + L"-ready"), fs::path(token + L"-done")};
    const auto listener = start_sender(program, scope, arguments, fixture.folder, L"--stall");
    require(WaitForSingleObject(ready.get(), 4000) == WAIT_OBJECT_0, "wait for a valid endpoint to become ready");
    const OpenInstance sender(scope);
    const std::array request{fixture.first};
    const auto start = GetTickCount64();
    const auto forwarded = sender.forward(request);
    const auto elapsed = GetTickCount64() - start;
    SetEvent(done.get());
    require(wait_for_sender(listener) == 0, "close a stalled test receiver");
    require(!forwarded && elapsed >= 700 && elapsed < 2500, "return when a valid peer does not confirm");
}

int run_stalled_listener(const wchar_t* scope, const wchar_t* ready_event, const wchar_t* done_event) {
    const auto identity = detail::process_identity(GetCurrentProcessId());
    require(identity.has_value(), "identify the stalled test process");
    const auto endpoint = detail::instance_pipe_name(*identity, scope);
    require(endpoint.has_value(), "name the stalled test pipe");
    const Handle ready(OpenEventW(EVENT_MODIFY_STATE, FALSE, ready_event));
    const Handle done(OpenEventW(SYNCHRONIZE, FALSE, done_event));
    const auto pipe = detail::create_listening_pipe(*identity, *endpoint);
    require(ready && done && pipe && SetEvent(ready.get()), "signal the test endpoint is ready");
    require(WaitForSingleObject(done.get(), 4000) == WAIT_OBJECT_0, "receive the test shutdown signal");
    return 0;
}

int run_sender(int count, wchar_t** arguments) {
    OpenInstance instance(arguments[2]);
    std::vector<fs::path> paths;
    for (int index = 3; index < count; ++index) {
        paths.emplace_back(arguments[index]);
    }
    return instance.forward(paths) ? 0 : 5;
}

} // namespace

int wmain(int count, wchar_t** arguments) {
    try {
        if (count >= 3 && std::wstring_view(arguments[1]) == L"--send") {
            return run_sender(count, arguments);
        }
        if (count == 5 && std::wstring_view(arguments[1]) == L"--stall") {
            return run_stalled_listener(arguments[2], arguments[3], arguments[4]);
        }
        const Fixture fixture;
        const auto program = current_program();
        test_delivery(fixture, program);
        test_isolation(fixture, program);
        test_validation(fixture, program);
        test_decoding(fixture);
        test_timeout(fixture, program);
        std::puts("Passed delivery, installation isolation, path validation, malformed messages, and timeout recovery.");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
