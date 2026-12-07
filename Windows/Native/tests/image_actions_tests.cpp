#include "reader/image_actions.h"
#include "reader/local_image.h"

#include <objbase.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
namespace reader = easymarkdown::reader;
using Byte = std::uint8_t;
using namespace std::literals;

void check(bool condition, const char* description) {
    if (!condition) throw std::runtime_error(description);
}

class Fixture {
public:
    Fixture() {
        GUID guid{};
        wchar_t text[39]{};
        check(SUCCEEDED(CoCreateGuid(&guid)) && StringFromGUID2(guid, text, 39) != 0, "create fixture identity");
        directory = parent_ / (L"easymarkdown-original-image-test-"s + text);
        check(fs::create_directory(directory), "create fixture directory");
        check(fs::create_directory(directory / L"documents"), "create document directory");
    }

    ~Fixture() {
        std::error_code error;
        if (directory.parent_path() == parent_ && directory.filename().native().starts_with(L"easymarkdown-original-image-test-") &&
            !fs::is_symlink(fs::symlink_status(directory, error))) {
            fs::remove_all(directory, error);
        }
    }

    [[nodiscard]] fs::path source(std::wstring_view name) const { return directory / L"documents" / name; }

    fs::path directory;

private:
    const fs::path parent_ = fs::temp_directory_path();
};

constexpr Byte red_bmp[]{
    'B', 'M', 58, 0, 0, 0, 0, 0, 0, 0, 54, 0, 0, 0, 40, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0,
    1, 0, 24, 0, 0, 0, 0, 0, 4, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 255, 0,
};

void write_bytes(const fs::path& file, std::span<const Byte> bytes) {
    std::ofstream stream(file, std::ios::binary | std::ios::trunc);
    stream.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    check(stream.good(), "write fixture bytes");
}

void write_text(const fs::path& file, std::string_view text) {
    write_bytes(file, {reinterpret_cast<const Byte*>(text.data()), text.size()});
}

std::string read_text(const fs::path& file) {
    std::ifstream stream(file, std::ios::binary);
    check(stream.good(), "read staged fixture bytes");
    return std::string(std::istreambuf_iterator<char>(stream), {});
}

void check_browser_validation(const Fixture& fixture) {
    using enum reader::OriginalImageSource;
    for (const auto invalid : {L"javascript:alert(1)", L"data:image/png;base64,AQID", L"https://", L"https://user@host/a",
            L"https://user%40host/a", L"https://host\\folder", L"https://host/a b", L"https://host:0/file", L"https://host:65536/file",
            L"https:///nohost", L"//server/f.png"}) {
        check(reader::original_image_source(invalid) == unavailable, "reject malformed or unsupported external references");
        check(!reader::prepare_original_image(fixture.source(L"doc.md"), invalid, {}, fixture.directory), "do not stage or contact invalid targets");
    }
    constexpr auto browser_url = L"HTTPS://example.invalid/picture.png?scale=2#top"sv;
    const auto prepared = reader::prepare_original_image(fixture.source(L"doc.md"), browser_url, {}, fixture.directory);
    check(prepared && prepared->source() == remote && prepared->target() == browser_url, "prepare intact browser URL without networking");
    check(!fs::exists(fixture.directory / L"OriginalImages"), "remote image preparation does not stage a file");
}

void check_local_snapshot(const Fixture& fixture) {
    using enum reader::OriginalImageSource;
    const auto source = fixture.source(L"图片.bmp");
    write_bytes(source, red_bmp);
    fs::path staged;
    {
        auto prepared = reader::prepare_original_image(fixture.source(L"doc.md"), L"%E5%9B%BE%E7%89%87.bmp", {}, fixture.directory);
        check(prepared && prepared->source() == local, "resolve and validate local raster bytes");
        auto moved = std::move(*prepared);
        staged = fs::path(moved.target());
        check(staged != source && staged.extension() == L".bmp", "give the generated snapshot a trusted image extension");
        check(read_text(staged) == std::string(reinterpret_cast<const char*>(red_bmp), sizeof(red_bmp)), "retain every byte of original raster");
        const auto writer = CreateFileW(staged.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        if (writer != INVALID_HANDLE_VALUE) CloseHandle(writer);
        check(writer == INVALID_HANDLE_VALUE, "the snapshot cannot be rewritten before the viewer handoff");
        write_text(source, "Changed after preparation.");
        check(static_cast<unsigned char>(read_text(staged).back()) == 0, "a changed source cannot replace the verified snapshot");
    }
    check(!fs::exists(staged), "discard a prepared file when the action was abandoned");
}

void check_new_original_image_types(const Fixture& fixture) {
    constexpr Byte tiff[]{
        'I', 'I', 42, 0, 8, 0, 0, 0, 9, 0,
        0, 1, 3, 0, 1, 0, 0, 0, 1, 0, 0, 0, // width
        1, 1, 3, 0, 1, 0, 0, 0, 1, 0, 0, 0, // height
        2, 1, 3, 0, 1, 0, 0, 0, 8, 0, 0, 0, // bits per sample
        3, 1, 3, 0, 1, 0, 0, 0, 1, 0, 0, 0, // uncompressed
        6, 1, 3, 0, 1, 0, 0, 0, 1, 0, 0, 0, // black-is-zero grayscale
        17, 1, 4, 0, 1, 0, 0, 0, 122, 0, 0, 0, // strip offset
        21, 1, 3, 0, 1, 0, 0, 0, 1, 0, 0, 0, // samples per pixel
        22, 1, 4, 0, 1, 0, 0, 0, 1, 0, 0, 0, // rows per strip
        23, 1, 4, 0, 1, 0, 0, 0, 1, 0, 0, 0, // strip bytes
        0, 0, 0, 0, 127,
    };
    constexpr Byte ico[]{
        0, 0, 1, 0, 1, 0, 1, 1, 0, 0, 1, 0, 32, 0, 48, 0, 0, 0, 22, 0, 0, 0,
        40, 0, 0, 0, 1, 0, 0, 0, 2, 0, 0, 0, 1, 0, 32, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 255, 255, 0, 0, 0, 0,
    };
    constexpr Byte webp[]{
        0x52, 0x49, 0x46, 0x46, 0x1c, 0x00, 0x00, 0x00, 0x57, 0x45, 0x42, 0x50, 0x56, 0x50, 0x38, 0x4c,
        0x10, 0x00, 0x00, 0x00, 0x2f, 0x01, 0x00, 0x00, 0x10, 0x07, 0x50, 0xc0, 0xfa, 0x47, 0x01, 0x03,
        0x11, 0xd1, 0xff, 0x00,
    };
    const auto verify = [&](std::wstring_view name, std::wstring_view extension, std::span<const Byte> bytes) {
        write_bytes(fixture.source(name), bytes);
        const auto prepared = reader::prepare_original_image(fixture.source(L"doc.md"), name, {}, fixture.directory);
        check(prepared && fs::path(prepared->target()).extension() == extension, "stage original using actual raster format");
        check(read_text(fs::path(prepared->target())) == std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()),
            "keep the original image bytes at handoff");
    };
    verify(L"page.TIF", L".tiff", tiff);
    verify(L"icon.ico", L".ico", ico);
    verify(L"picture.WebP", L".webp", webp);
}

void check_original_image_byte_budget(const Fixture& fixture) {
    const auto source = fixture.source(L"full-size.bmp");
    write_bytes(source, red_bmp);
    fs::resize_file(source, 64 * 1024 * 1024);
    const auto prepared = reader::prepare_original_image(fixture.source(L"doc.md"), L"full-size.bmp", {}, fixture.directory);
    check(prepared && fs::file_size(fs::path(prepared->target())) == fs::file_size(source), "stage an intact image at the 64 MiB limit");
    fs::resize_file(source, 64 * 1024 * 1024 + 1);
    check(!reader::prepare_original_image(fixture.source(L"doc.md"), L"full-size.bmp", {}, fixture.directory),
        "reject an original source above the single-image byte budget");
}

void check_forbidden_local_files(const Fixture& fixture) {
    constexpr auto document_name = L"doc.md"sv;
    write_bytes(fixture.directory / L"outside.bmp", red_bmp);
    write_text(fixture.source(L"program.png"), "MZ this must never indirectly open as a document");
    write_text(fixture.source(L"site.svg"), "<html><body>not a picture</body></html>");
    write_text(fixture.source(L"broken.bmp"), "BM");
    write_text(fixture.source(L"active.svg"), R"(<svg xmlns="http://www.w3.org/2000/svg" width="12" height="12"><script>unsafe</script><rect width="12" height="12"/></svg>)");
    for (const auto rejected : {L"../outside.bmp", L"program.png", L"broken.bmp", L"site.svg", L"active.svg", L"picture.bmp:payload.exe"}) {
        check(!reader::prepare_original_image(fixture.source(document_name), rejected, {}, fixture.directory),
            "reject an escaped path, an executable, corrupt raster or active vector");
    }
    std::stop_source canceled;
    canceled.request_stop();
    check(!reader::prepare_original_image(fixture.source(document_name), L"https://example.invalid/image.png", canceled.get_token(), fixture.directory),
        "respect cancellation before preparing an action");
}

void check_svg_is_self_contained(const Fixture& fixture) {
    write_text(fixture.source(L"drawing.svg"), R"(<svg xmlns="http://www.w3.org/2000/svg" width="12" height="12"><rect width="12" height="12" fill="red" systemLanguage="zh"/></svg>)");
    const auto prepared = reader::prepare_original_image(fixture.source(L"doc.md"), L"drawing.svg", {}, fixture.directory);
    check(prepared && fs::path(prepared->target()).extension() == L".svg", "prepare supported vector with an explicit handler type");
    const auto data = read_text(fs::path(prepared->target()));
    check(data.find("<rect") != data.npos && data.find("systemLanguage") == data.npos,
        "stage the reconstructed safe vector drawing");
}

void check_extended_svg_snapshot_keeps_a_filter(const Fixture& fixture) {
    constexpr auto source = R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="12" height="12">
        <title>Filter test</title>
        <defs><filter id="shadow"><feGaussianBlur stdDeviation="1"/></filter></defs>
        <rect x="2" y="2" width="8" height="8" fill="red" filter="url(#shadow)"/>
    </svg>)svg";
    write_text(fixture.source(L"filtered.svg"), source);
    const auto prepared = reader::prepare_original_image(fixture.source(L"doc.md"), L"filtered.svg", {}, fixture.directory);
    check(prepared && fs::path(prepared->target()).extension() == L".svg", "prepare safe SVG effects without launching a viewer");
    const auto saved = read_text(fs::path(prepared->target()));
    check(saved.find("<feGaussianBlur") != saved.npos && saved.find("Filter test") == saved.npos,
        "export normalized SVG while retaining its filter");
    write_text(fixture.source(L"filtered.svg"), R"svg(<svg xmlns="http://www.w3.org/2000/svg">
        <filter id="shadow"><feImage href="https://example.invalid/assets.svg"/></filter>
        <rect width="8" height="8" filter="url(#shadow)"/>
    </svg>)svg");
    check(!reader::prepare_original_image(fixture.source(L"doc.md"), L"filtered.svg", {}, fixture.directory),
        "reject an extended SVG referencing a remote image at export");
}

void check_svg_snapshot_retains_embedded_image(const Fixture& fixture) {
    constexpr auto source = R"(<svg width="12" height="12"><image width="12" height="12"
        href="data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGP438DQAAAGAQIADTyPKQAAAABJRU5ErkJggg=="/>
    </svg>)";
    write_text(fixture.source(L"embedded.svg"), source);
    const auto prepared = reader::prepare_original_image(fixture.source(L"doc.md"), L"embedded.svg", {}, fixture.directory);
    check(prepared && fs::path(prepared->target()).extension() == L".svg", "stage SVG with a self-contained bitmap");
    const auto saved = read_text(fs::path(prepared->target()));
    check(saved.find("data:image/png;base64,") != saved.npos && saved.find("easymarkdown-embedded:") == saved.npos,
        "published vector markup references data, not a private image identifier");
    const auto preview = reader::decode_image_bytes({saved.begin(), saved.end()});
    check(preview && preview->width == 12 && preview->pixels[3] == 128, "normalized SVG decodes through the same image service");
}

void check_svg_snapshot_uses_current_media(const Fixture& fixture) {
    constexpr auto source = R"svg(<svg width="40" height="20" viewBox="0 0 40 20"><style>
        @media (prefers-color-scheme: dark) and (min-width: 40px) { rect { fill: blue; } }
        </style><rect width="40" height="20" fill="red"/></svg>)svg";
    write_text(fixture.source(L"themed.svg"), source);
    const auto prepared = reader::prepare_original_image(fixture.source(L"doc.md"), L"themed.svg", {}, fixture.directory, {.dark = true});
    check(prepared.has_value(), "prepare the selected SVG appearance without opening any application");
    const auto saved = read_text(fs::path(prepared->target()));
    const auto preview = reader::decode_image_bytes({saved.begin(), saved.end()});
    check(preview && preview->width == 40 && preview->height == 20 && preview->pixels[0] == 255 && preview->pixels[1] == 0 &&
        preview->pixels[2] == 0 && preview->pixels[3] == 255, "the original uses its intrinsic viewport with the reader's appearance");
}

void check_cache_reclamation(const Fixture& fixture) {
    const auto cache = fixture.directory / L"OriginalImages";
    const auto expired = cache / L"easymarkdown-image-{01234567-89AB-CDEF-0123-456789ABCDEF}.bmp";
    const auto unrelated = cache / L"easymarkdown-image-user-notes.bmp";
    write_bytes(expired, red_bmp);
    write_bytes(unrelated, red_bmp);
    const auto expired_time = fs::file_time_type::clock::now() - std::chrono::days(3);
    fs::last_write_time(expired, expired_time);
    fs::last_write_time(unrelated, expired_time);
    write_bytes(fixture.source(L"cache-clean.bmp"), red_bmp);
    const auto prepared = reader::prepare_original_image(fixture.source(L"doc.md"), L"cache-clean.bmp", {}, fixture.directory);
    check(prepared && !fs::exists(expired) && fs::exists(unrelated), "sweep only expired application snapshots");
}

void check_background_completion(const Fixture& fixture) {
    MSG ready{};
    constexpr UINT completed = WM_APP + 87;
    const auto raw = CreateWindowExW(0, L"STATIC", nullptr, 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
    // A message-only receiver has no top-level window, focus, or desktop drawing surface.
    const std::unique_ptr<std::remove_pointer_t<HWND>, decltype(&DestroyWindow)> receiver(raw, &DestroyWindow);
    check(raw != nullptr, "create message-only test receiver");
    reader::OriginalImageRequest request;
    check(request.start(raw, completed, fixture.source(L"doc.md"), L"https://canceled.invalid/original.png"), "queue a canceled request");
    request.cancel();
    check(request.start(raw, completed, fixture.source(L"doc.md"), L"https://example.invalid/original.png"), "queue original request on a worker");
    const auto start = GetTickCount64();
    while (GetTickCount64() - start < 2'000) {
        if (PeekMessageW(&ready, raw, completed, completed, PM_REMOVE)) {
            if (auto result = request.take(ready.wParam)) {
                check(result->image && result->image->target() == L"https://example.invalid/original.png", "only the live generation completes");
                return;
            }
        } else {
            Sleep(5);
        }
    }
    throw std::runtime_error("the original image worker did not complete");
}

} // namespace

int main() {
    try {
        const Fixture fixture;
        check_browser_validation(fixture);
        check_local_snapshot(fixture);
        check_new_original_image_types(fixture);
        check_original_image_byte_budget(fixture);
        check_forbidden_local_files(fixture);
        check_svg_is_self_contained(fixture);
        check_extended_svg_snapshot_keeps_a_filter(fixture);
        check_svg_snapshot_retains_embedded_image(fixture);
        check_svg_snapshot_uses_current_media(fixture);
        check_cache_reclamation(fixture);
        check_background_completion(fixture);
        std::cout << "Original image preparation checks passed without desktop actions.\n";
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
