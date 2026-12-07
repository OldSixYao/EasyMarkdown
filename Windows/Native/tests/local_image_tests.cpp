#include "reader/local_image.h"
#include "reader/avif_image.h"
#include "reader/gif_animation_composition.h"
#include "reader/heif_image.h"
#include "reader/local_image_queue.h"
#include "reader/local_image_path.h"
#include "reader/remote_image.h"

#include <windows.h>
#include <objbase.h>
#include <wincodec.h>
#include <winioctl.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>
#include <source_location>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>

namespace {

namespace fs = std::filesystem;
namespace reader = easymarkdown::reader;
using Microsoft::WRL::ComPtr;
using Byte = std::uint8_t;

void require(bool condition, const std::source_location& origin = std::source_location::current()) {
    if (!condition) {
        throw std::runtime_error(std::string(origin.file_name()) + ":" + std::to_string(origin.line()));
    }
}

class Fixture {
public:
    Fixture() {
        GUID guid{};
        wchar_t token[39]{};
        require(SUCCEEDED(CoCreateGuid(&guid)) && StringFromGUID2(guid, token, static_cast<int>(std::size(token))) != 0);
        root_ = temp_ / (std::wstring(L"easymarkdown-images-") + token);
        require(fs::create_directory(root_));
        require(fs::create_directory(root_ / L"documents"));
        require(fs::create_directory(root_ / L"documents-neighbor"));
    }

    ~Fixture() {
        for (const auto& junction : junctions_) {
            RemoveDirectoryW(junction.c_str());
        }
        const auto attrs = GetFileAttributesW(root_.c_str());
        if (root_.is_absolute() && root_.parent_path() == temp_ && attrs != INVALID_FILE_ATTRIBUTES &&
            (attrs & FILE_ATTRIBUTE_REPARSE_POINT) == 0) {
            std::error_code error;
            fs::remove_all(root_, error);
        }
    }

    Fixture(const Fixture&) = delete;
    Fixture& operator=(const Fixture&) = delete;

    [[nodiscard]] fs::path document() const { return inside(L"test.md"); }
    [[nodiscard]] fs::path inside(std::wstring_view name) const { return root_ / L"documents" / name; }
    [[nodiscard]] fs::path neighbor(std::wstring_view name) const { return root_ / L"documents-neighbor" / name; }

    void create_junction(const fs::path& junction, const fs::path& target) {
        struct MountPointBuffer {
            DWORD tag;
            WORD length;
            WORD reserved;
            WORD substitute_offset;
            WORD substitute_length;
            WORD display_offset;
            WORD display_length;
            std::array<wchar_t, 1024> path;
        } data{};
        const auto substitution = L"\\??\\" + target.native();
        require(substitution.size() + target.native().size() + 2 <= data.path.size());
        data.tag = IO_REPARSE_TAG_MOUNT_POINT;
        data.substitute_length = static_cast<WORD>(substitution.size() * sizeof(wchar_t));
        data.display_length = static_cast<WORD>(target.native().size() * sizeof(wchar_t));
        data.display_offset = static_cast<WORD>(data.substitute_length + sizeof(wchar_t));
        data.length = static_cast<WORD>(8 + data.display_offset + data.display_length + sizeof(wchar_t));
        substitution.copy(data.path.data(), substitution.size());
        target.native().copy(data.path.data() + substitution.size() + 1, target.native().size());
        require(fs::create_directory(junction));
        junctions_.push_back(junction);
        const auto handle = CreateFileW(junction.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        require(handle != INVALID_HANDLE_VALUE);
        DWORD written{};
        const bool ok = DeviceIoControl(handle, FSCTL_SET_REPARSE_POINT, &data, 8 + data.length,
            nullptr, 0, &written, nullptr) != FALSE;
        CloseHandle(handle);
        require(ok && fs::equivalent(junction, target));
    }

private:
    const fs::path temp_ = fs::temp_directory_path();
    fs::path root_;
    std::vector<fs::path> junctions_;
};

void write_bytes(const fs::path& path, std::span<const Byte> bytes) {
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    stream.close();
    require(stream.good());
}

fs::path image_fixture(std::wstring_view name) {
    return fs::path(EASYMARKDOWN_IMAGE_FIXTURES) / name;
}

std::vector<Byte> fixture_bytes(std::wstring_view name) {
    std::ifstream stream(image_fixture(name), std::ios::binary);
    require(stream.is_open());
    const std::vector<char> bytes{std::istreambuf_iterator<char>(stream), {}};
    require(!bytes.empty());
    std::vector<Byte> result(bytes.size());
    std::ranges::transform(bytes, result.begin(), [](char value) { return static_cast<Byte>(value); });
    return result;
}

constexpr Byte rgba_png[]{
    0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52,
    0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x06, 0x00, 0x00, 0x00, 0x1f, 0x15, 0xc4,
    0x89, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9c, 0x63, 0xf8, 0xdf, 0xc0, 0xd0,
    0x00, 0x00, 0x06, 0x01, 0x02, 0x00, 0x0d, 0x3c, 0x8f, 0x29, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45,
    0x4e, 0x44, 0xae, 0x42, 0x60, 0x82,
};

constexpr wchar_t data_png[]{L"data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGP438DQAAAGAQIADTyPKQAAAABJRU5ErkJggg=="};
// A lossless 2 × 1 WebP with RGBA (254, 128, 0, 128), independent of Windows codecs.
constexpr Byte alpha_webp[]{
    0x52, 0x49, 0x46, 0x46, 0x1c, 0x00, 0x00, 0x00, 0x57, 0x45, 0x42, 0x50, 0x56, 0x50, 0x38, 0x4c,
    0x10, 0x00, 0x00, 0x00, 0x2f, 0x01, 0x00, 0x00, 0x10, 0x07, 0x50, 0xc0, 0xfa, 0x47, 0x01, 0x03,
    0x11, 0xd1, 0xff, 0x00,
};

// A 2 x 2 AVIF with a separate alpha item and uniform translucent orange pixels.
constexpr wchar_t avif_alpha_data[] =
    L"data:image/avif;base64,"
    L"AAAAIGZ0eXBhdmlmAAAAAGF2aWZtaWYxbWlhZk1BMUIAAAGGbWV0YQAAAAAAAAAhaGRscgAAAAAAAAAAcGljdAAAAA"
    L"AAAAAAAAAAAAAAAAAOcGl0bQAAAAAAAQAAACxpbG9jAAAAAEQAAAIAAQAAAAEAAAG/AAAAKgACAAAAAQAAAa4AAAAR"
    L"AAAAQmlpbmYAAAAAAAIAAAAaaW5mZQIAAAAAAQAAYXYwMUNvbG9yAAAAABppbmZlAgAAAAACAABhdjAxQWxwaGEAAA"
    L"AAGmlyZWYAAAAAAAAADmF1eGwAAgABAAEAAADDaXBycAAAAJ1pcGNvAAAAFGlzcGUAAAAAAAAAAgAAAAIAAAAQcGl4"
    L"aQAAAAADCAgIAAAADGF2MUOBAAwAAAAAE2NvbHJuY2x4AAEADQAGgAAAAA5waXhpAAAAAAEIAAAADGF2MUOBABwAAA"
    L"AAOGF1eEMAAAAAdXJuOm1wZWc6bXBlZ0I6Y2ljcDpzeXN0ZW1zOmF1eGlsaWFyeTphbHBoYQAAAAAeaXBtYQAAAAAA"
    L"AAACAAEEAQKDBAACBAEFhgcAAABDbWRhdBIACgQYADYVMgcUAAwxABCgEgAKCBgANogIaDQgMhwUx4eGZQIIIJ5QAA"
    L"AASFrZXNXlidlMnuzgzVyA";

void put_le(std::span<Byte> bytes, std::uint32_t value) {
    for (auto& byte : bytes) {
        byte = static_cast<Byte>(value);
        value >>= 8;
    }
}

std::vector<Byte> ico() {
    constexpr std::size_t directory = 6;
    constexpr std::size_t entry_length = 16;
    std::vector<Byte> bytes(directory + 2 * entry_length);
    bytes[2] = 1;
    bytes[4] = 2;
    for (const Byte edge : {Byte{1}, Byte{2}}) {
        constexpr std::size_t header_length = 40;
        const auto image_length = header_length + static_cast<std::size_t>(edge) * edge * 4 + edge * 4;
        auto entry = std::span(bytes).subspan(directory + (edge - 1) * entry_length, entry_length);
        entry[0] = entry[1] = edge;
        entry[4] = 1;
        entry[6] = 32;
        put_le(entry.subspan(8, 4), static_cast<std::uint32_t>(image_length));
        put_le(entry.subspan(12, 4), static_cast<std::uint32_t>(bytes.size()));
        bytes.resize(bytes.size() + image_length);
        auto image = std::span(bytes).last(image_length);
        put_le(image.first(4), header_length);
        put_le(image.subspan(4, 4), edge);
        put_le(image.subspan(8, 4), edge * 2u);
        put_le(image.subspan(12, 2), 1);
        put_le(image.subspan(14, 2), 32);
        for (std::size_t pixel = 0; pixel < static_cast<std::size_t>(edge) * edge; ++pixel) {
            image[header_length + 4 * pixel + 2] = 255;
            image[header_length + 4 * pixel + 3] = 255;
        }
    }
    return bytes;
}

std::vector<Byte> gif(std::size_t images) {
    constexpr Byte header[]{'G', 'I', 'F', '8', '9', 'a', 1, 0, 1, 0, 0x80, 0, 0,
        255, 0, 0, 0, 255, 0};
    constexpr Byte first[]{0x2c, 0, 0, 0, 0, 1, 0, 1, 0, 0, 2, 2, 0x44, 0x01, 0};
    constexpr Byte next[]{0x2c, 0, 0, 0, 0, 1, 0, 1, 0, 0, 2, 2, 0x4c, 0x01, 0};
    std::vector<Byte> bytes(std::begin(header), std::end(header));
    bytes.insert(bytes.end(), std::begin(first), std::end(first));
    for (std::size_t index = 1; index < images; ++index) {
        bytes.insert(bytes.end(), std::begin(next), std::end(next));
    }
    bytes.push_back(0x3b);
    return bytes;
}

std::vector<Byte> bmp(unsigned int width, unsigned int height) {
    const auto row_bytes = ((width + 31) / 32) * 4;
    const auto data_offset = 62u;
    std::vector<Byte> bytes(data_offset + row_bytes * height);
    const auto write_le = [&](std::size_t index, unsigned int value) {
        for (unsigned int byte = 0; byte < sizeof(value); ++byte) {
            bytes[index + byte] = static_cast<Byte>(value >> (byte * 8));
        }
    };
    bytes[0] = 'B';
    bytes[1] = 'M';
    write_le(2, static_cast<unsigned int>(bytes.size()));
    write_le(10, data_offset);
    write_le(14, 40);
    write_le(18, width);
    write_le(22, height);
    bytes[26] = 1;
    bytes[28] = 1;
    bytes[58] = 255;
    bytes[59] = 255;
    bytes[60] = 255;
    return bytes;
}

void write_jpeg(const fs::path& path, unsigned short orientation = 1) {
    ComPtr<IWICImagingFactory> factory;
    require(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory1, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))));
    ComPtr<IWICStream> stream;
    require(SUCCEEDED(factory->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)));
    ComPtr<IWICBitmapEncoder> encoder;
    require(SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, &encoder)));
    require(SUCCEEDED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)));
    ComPtr<IWICBitmapFrameEncode> frame;
    require(SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)));
    require(SUCCEEDED(frame->Initialize(nullptr)) && SUCCEEDED(frame->SetSize(2, 1)));
    auto format = GUID_WICPixelFormat24bppBGR;
    require(SUCCEEDED(frame->SetPixelFormat(&format)) && IsEqualGUID(format, GUID_WICPixelFormat24bppBGR));
    if (orientation != 1) {
        ComPtr<IWICMetadataQueryWriter> metadata;
        require(SUCCEEDED(frame->GetMetadataQueryWriter(&metadata)));
        PROPVARIANT value{};
        value.vt = VT_UI2;
        value.uiVal = orientation;
        require(SUCCEEDED(metadata->SetMetadataByName(L"/app1/ifd/{ushort=274}", &value)));
    }
    Byte colors[]{0, 0, 255, 0, 0, 255};
    require(SUCCEEDED(frame->WritePixels(1, 6, 6, colors)));
    require(SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit()));
}

struct PageSize { UINT width, height; };

void write_tiff(const fs::path& path, std::span<const PageSize> pages) {
    ComPtr<IWICImagingFactory> factory;
    require(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory1, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))));
    ComPtr<IWICStream> stream;
    require(SUCCEEDED(factory->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)));
    ComPtr<IWICBitmapEncoder> encoder;
    require(SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatTiff, nullptr, &encoder)));
    require(SUCCEEDED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)));
    for (const auto [width, height] : pages) {
        ComPtr<IWICBitmapFrameEncode> frame;
        require(SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)) && SUCCEEDED(frame->Initialize(nullptr)));
        require(SUCCEEDED(frame->SetSize(width, height)));
        auto format = GUID_WICPixelFormat24bppBGR;
        require(SUCCEEDED(frame->SetPixelFormat(&format)) && IsEqualGUID(format, GUID_WICPixelFormat24bppBGR));
        std::vector<Byte> pixels(static_cast<std::size_t>(width) * height * 3u);
        for (std::size_t offset = 2; offset < pixels.size(); offset += 3) pixels[offset] = 255;
        require(SUCCEEDED(frame->WritePixels(height, width * 3u, static_cast<UINT>(pixels.size()), pixels.data())));
        require(SUCCEEDED(frame->Commit()));
    }
    require(SUCCEEDED(encoder->Commit()));
}

void png_conversion_and_local_paths() {
    const Fixture fixture;
    require(fs::create_directory(fixture.inside(L"illustrations")));
    const auto file = fixture.inside(L"illustrations/中文 image.PNG");
    write_bytes(file, rgba_png);
    const auto image = reader::decode_local_image(fixture.document(), L"./illustrations/%E4%B8%AD%E6%96%87%20image.PNG#preview");
    require(image.has_value());
    require(image->width == 1 && image->height == 1 && image->source_width == 1 && image->source_height == 1);
    require(image->stride() == 4 && image->decoded_bytes() == 4);
    require(image->pixels == std::vector<Byte>{0, 64, 128, 128});
    require(reader::decode_local_image(fixture.document(), file.native()).has_value());
    require(reader::decode_local_image(fixture.document(), std::wstring_view(file.native()).substr(2)).has_value());
    require(reader::decode_local_image(fixture.document(), L"file:///" + file.generic_wstring()).has_value());
    require(reader::decode_local_image(fixture.document(), L"FILE://localhost/" + file.generic_wstring()).has_value());
}

void gif_first_frame_and_frame_limit() {
    const Fixture fixture;
    const auto file = fixture.inside(L"animated.gif");
    write_bytes(file, gif(300));
    const auto image = reader::decode_local_image(fixture.document(), L"animated.gif");
    require(image.has_value() && image->pixels == std::vector<Byte>{0, 0, 255, 255});
    write_bytes(file, gif(301));
    require(!reader::decode_local_image(fixture.document(), L"animated.gif"));
}

void jpeg_type_is_supported() {
    const Fixture fixture;
    const auto file = fixture.inside(L"image.jpeg");
    write_jpeg(file);
    const auto image = reader::decode_local_image(fixture.document(), L"image.jpeg");
    require(image && image->width == 2 && image->height == 1);
    require(image->pixels[2] > 240 && image->pixels[3] == 255);
    write_jpeg(file, 6);
    const auto upright = reader::decode_local_image(fixture.document(), L"image.jpeg");
    require(upright && upright->width == 1 && upright->height == 2);
    require(upright->source_width == 2 && upright->source_height == 1);
    require(upright->layout_size().width == 1 && upright->layout_size().height == 2);
}

void tiff_and_ico_use_builtin_decoders() {
    const Fixture fixture;
    write_tiff(fixture.inside(L"pages.TIF"), std::array{PageSize{3, 2}, PageSize{1, 1}});
    const auto tiff = reader::decode_local_image(fixture.document(), L"pages.TIF");
    require(tiff && tiff->width == 3 && tiff->height == 2);
    require(std::ranges::equal(std::span(tiff->pixels).first(4), std::array<Byte, 4>{0, 0, 255, 255}));
    auto variants = ico();
    write_bytes(fixture.inside(L"variants.ico"), variants);
    const auto icon = reader::decode_local_image(fixture.document(), L"variants.ico");
    require(icon && icon->width == 2 && icon->height == 2);
    require(std::ranges::equal(std::span(icon->pixels).first(4), std::array<Byte, 4>{0, 0, 255, 255}));
    variants[2] = 2;
    require(!reader::decode_image_bytes(std::move(variants)));
}

void webp_decodes_with_premultiplied_alpha() {
    const Fixture fixture;
    const auto path = fixture.inside(L"image.WeBp");
    write_bytes(path, alpha_webp);
    const auto image = reader::decode_local_image(fixture.document(), L"image.WeBp");
    require(image && image->width == 2 && image->height == 1 &&
        image->pixels == std::vector<Byte>{0, 64, 126, 128, 0, 64, 126, 128});
    const auto loaded = reader::decode_image_bytes({std::begin(alpha_webp), std::end(alpha_webp)});
    require(loaded && loaded->pixels == image->pixels);
    auto corrupt = std::vector<Byte>(std::begin(alpha_webp), std::end(alpha_webp) - 5);
    require(!reader::decode_image_bytes(std::move(corrupt)));
    std::stop_source stopped;
    stopped.request_stop();
    require(!reader::decode_image_bytes({std::begin(alpha_webp), std::end(alpha_webp)}, stopped.get_token()));
}

void avif_decodes_with_alpha_from_data_and_disk() {
    const Fixture fixture;
    auto source = reader::decode_data_image(avif_alpha_data);
    require(source.has_value());
    write_bytes(fixture.inside(L"translucent.AVIF"), *source);
    const auto disk = reader::decode_local_image(fixture.document(), L"translucent.AVIF");
    require(disk && disk->source_width == 2 && disk->source_height == 2);
    require(disk->width == 2 && disk->height == 2 && disk->pixels.size() == 16);
    require(disk->pixels[0] < 4 && disk->pixels[1] >= 62 && disk->pixels[1] <= 66 &&
        disk->pixels[2] >= 123 && disk->pixels[2] <= 129 && disk->pixels[3] == 128);
    const auto inline_image = reader::decode_image_bytes(*source);
    require(inline_image && inline_image->pixels == disk->pixels);
    const auto* extension = reader::original_raster_extension(*source);
    require(extension && std::wstring_view(extension) == L".avif");

    auto corrupt = *source;
    corrupt.resize(corrupt.size() - 8);
    require(!reader::decode_image_bytes(std::move(corrupt)));
    std::stop_source stopped;
    stopped.request_stop();
    require(!reader::decode_image_bytes(*source, stopped.get_token()));
}

std::span<const Byte, 4> pixel_at(const reader::LocalImage& image, std::size_t x, std::size_t y) {
    require(x < image.width && y < image.height);
    return std::span<const Byte, 4>(image.pixels.data() + y * image.stride() + x * 4u, 4);
}

void avif_downscales_and_applies_transforms() {
    const auto wide = reader::decode_image_bytes(fixture_bytes(L"scale.avif"));
    require(wide && wide->source_width == 1500 && wide->source_height == 6);
    require(wide->width == 1280 && wide->height == 5);
    require(pixel_at(*wide, 200, 2)[2] > 230 && pixel_at(*wide, 1000, 2)[0] > 230);
    const auto rotated = reader::decode_image_bytes(fixture_bytes(L"rotate.avif"));
    require(rotated && rotated->source_width == 6 && rotated->source_height == 1500);
    require(rotated->width == 5 && rotated->height == 1280);
    require(pixel_at(*rotated, 2, 200)[2] > 230 && pixel_at(*rotated, 2, 1000)[0] > 230);

    const auto cropped = reader::decode_image_bytes(fixture_bytes(L"crop.avif"));
    require(cropped && cropped->source_width == 400 && cropped->source_height == 4);
    require(cropped->width == 400 && cropped->height == 4 && pixel_at(*cropped, 386, 2)[2] > 230);
}

void heic_decodes_the_cropped_photo_without_a_system_codec() {
    const Fixture fixture;
    auto source = fixture_bytes(L"color-bars.heic");
    write_bytes(fixture.inside(L"color-bars.HEIC"), source);
    const auto local_bytes = reader::read_local_image_file(fixture.document(), L"color-bars.HEIC", {});
    require(local_bytes && *local_bytes == source);

    // The coded tile is padded to 64 × 64. The clean aperture restores the 12 × 8 colour bars.
    const auto preview = reader::decode_local_image(fixture.document(), L"color-bars.HEIC");
    require(preview && preview->width == 12 && preview->height == 8 &&
        preview->source_width == 12 && preview->source_height == 8);
    const auto red = pixel_at(*preview, 2, 3);
    const auto blue = pixel_at(*preview, 9, 3);
    require(red[0] < 20 && red[1] < 20 && red[2] > 230 && red[3] == 255);
    require(blue[0] > 230 && blue[1] < 20 && blue[2] < 20 && blue[3] == 255);
    const auto* extension = reader::original_raster_extension(source);
    require(extension && std::wstring_view(extension) == L".heic");
    std::stop_source canceled;
    canceled.request_stop();
    require(!reader::decode_image_bytes(source, canceled.get_token()));
    source.resize(24);
    require(!reader::decode_image_bytes(source) && !reader::original_raster_extension(source));
}

void heic_rotates_and_scales_premultiplied_pixels() {
    // The unrotated raw image has a translucent red left half and an opaque blue right half.
    const auto image = reader::decode_image_bytes(fixture_bytes(L"rotated-alpha.heic"));
    require(image && image->source_width == 16 && image->source_height == 1440);
    require(image->width == 14 && image->height == 1280);
    const auto top = pixel_at(*image, 6, 200);
    const auto bottom = pixel_at(*image, 6, 1000);
    require(top[0] < 10 && top[1] < 10 && top[2] >= 120 && top[2] <= 128 && top[3] == 128);
    require(bottom[0] > 230 && bottom[1] < 20 && bottom[2] < 20 && bottom[3] == 255);
}

void largest_frame_dimensions_bound_tiff_pages() {
    const Fixture fixture;
    write_tiff(fixture.inside(L"at-limit.tiff"), std::array{PageSize{4'000, 1}, PageSize{1, 4'000}});
    const auto admitted = reader::decode_local_image(fixture.document(), L"at-limit.tiff");
    require(admitted && admitted->source_width == 4'000 && admitted->width == 1'280);
    write_tiff(fixture.inside(L"over-limit.tiff"), std::array{PageSize{4'000, 1}, PageSize{1, 4'001}});
    require(!reader::decode_local_image(fixture.document(), L"over-limit.tiff"));
}

void scales_bitmaps_and_bounds_source_dimensions() {
    const Fixture fixture;
    const auto file = fixture.inside(L"large.bmp");
    write_bytes(file, bmp(20'000, 8));
    const auto wide = reader::decode_local_image(fixture.document(), L"large.bmp");
    require(wide && wide->source_width == 20'000 && wide->width == 1'280 && wide->height == 1);
    write_bytes(file, bmp(8'000, 4'000));
    const auto tall = reader::decode_local_image(fixture.document(), L"large.bmp");
    require(tall && tall->source_height == 4'000 && tall->width == 1'280 && tall->height == 640);
    write_bytes(file, bmp(8'000, 4'001));
    require(!reader::decode_local_image(fixture.document(), L"large.bmp"));
}

void rejects_unsupported_or_oversized_inputs() {
    const Fixture fixture;
    const auto file = fixture.inside(L"image.png");
    write_bytes(file, rgba_png);
    fs::resize_file(file, 64 * 1024 * 1024);
    require(reader::decode_local_image(fixture.document(), L"image.png").has_value());
    fs::resize_file(file, 64 * 1024 * 1024 + 1);
    require(!reader::decode_local_image(fixture.document(), L"image.png"));
    write_bytes(file, std::span<const Byte>(rgba_png).first(20));
    require(!reader::decode_local_image(fixture.document(), L"image.png"));
    constexpr Byte mocked_svg[]{'<', 's', 'v', 'g', '/', '>'};
    write_bytes(file, mocked_svg);
    require(!reader::decode_local_image(fixture.document(), L"image.png"));
    write_bytes(fixture.inside(L"image.txt"), rgba_png);
    require(!reader::decode_local_image(fixture.document(), L"image.txt"));
    require(!reader::decode_local_image(fixture.document(), L"https://example.invalid/image.png"));
    require(!reader::decode_local_image(fixture.document(), L"//example.invalid/share/image.png"));
    require(!reader::decode_local_image(fixture.document(), L"file://example.invalid/share/image.png"));
    require(!reader::decode_local_image(fixture.document(), L"%00image.png"));
    require(!reader::decode_local_image(fixture.document(), L"%2f%2fexample.invalid/share/image.png"));
    require(!reader::decode_local_image(fixture.document(), L"image.png:alternate.png"));
    std::stop_source canceled;
    canceled.request_stop();
    write_bytes(file, rgba_png);
    require(!reader::decode_local_image(fixture.document(), L"image.png", canceled.get_token()));
}

void buffer_input_keeps_its_own_limit() {
    std::vector<Byte> bytes(std::begin(rgba_png), std::end(rgba_png));
    bytes.resize(reader::maximum_image_buffer_bytes);
    require(reader::decode_image_bytes(std::move(bytes)).has_value());
    require(!reader::decode_image_bytes(std::vector<Byte>(reader::maximum_image_buffer_bytes + 1)));
}

void rejects_directory_escape_and_reparse_points() {
    Fixture fixture;
    const auto outside = fixture.neighbor(L"image.png");
    write_bytes(outside, rgba_png);
    require(!reader::decode_local_image(fixture.document(), L"../documents-neighbor/image.png"));
    require(!reader::decode_local_image(fixture.document(), L"%2e%2e/documents-neighbor/image.png"));
    require(!reader::decode_local_image(fixture.document(), outside.native()));
    fixture.create_junction(fixture.inside(L"mount"), outside.parent_path());
    require(!reader::decode_local_image(fixture.document(), L"mount/image.png"));
    require(!reader::decode_local_image(fixture.inside(L"mount/document.md"), L"image.png"));
    const auto symlink = fixture.inside(L"image.png");
    if (CreateSymbolicLinkW(symlink.c_str(), outside.c_str(), SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE)) {
        require(fs::equivalent(symlink, outside));
        require(!reader::decode_local_image(fixture.document(), L"image.png"));
    } else {
        const auto status = GetLastError();
        require(status == ERROR_PRIVILEGE_NOT_HELD || status == ERROR_INVALID_PARAMETER || status == ERROR_NOT_SUPPORTED);
        std::cout << "SKIP symbolic link creation unavailable\n";
    }
}

class ImageNotifications {
public:
    ImageNotifications() : handle_(CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0,
        HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr)) { require(handle_ != nullptr); }
    ~ImageNotifications() { DestroyWindow(handle_); }
    ImageNotifications(const ImageNotifications&) = delete;
    ImageNotifications& operator=(const ImageNotifications&) = delete;

    [[nodiscard]] HWND window() const noexcept { return handle_; }

    [[nodiscard]] reader::ImageDecodeQueue queue(reader::ImageCacheBudget& budget = reader::process_image_cache(),
        HWND document = nullptr) const { return {handle_, image_message, budget, document}; }

    [[nodiscard]] bool budget_message() const {
        MSG message{};
        return PeekMessageW(&message, handle_, reader::image_cache_available, reader::image_cache_available, PM_REMOVE) != FALSE;
    }

    void wait_for(std::size_t count) const {
        using Clock = std::chrono::steady_clock;
        const auto end = Clock::now() + std::chrono::seconds(8);
        while (count != 0) {
            MSG message{};
            if (PeekMessageW(&message, handle_, image_message, image_message, PM_REMOVE)) {
                --count;
                continue;
            }
            require(Clock::now() < end);
            MsgWaitForMultipleObjectsEx(0, nullptr, 30, QS_POSTMESSAGE, MWMO_INPUTAVAILABLE);
        }
    }

private:
    static constexpr UINT image_message = WM_APP + 103;
    const HWND handle_;
};

void queue_releases_stale_results_and_loads_data_images() {
    const Fixture fixture;
    write_bytes(fixture.inside(L"image.png"), rgba_png);
    const ImageNotifications notifications;
    auto queue = notifications.queue();
    queue.replace_requests(fixture.document(), {{L"image.png"}});
    notifications.wait_for(1);
    queue.replace_requests(fixture.neighbor(L"different.md"), {{L"image.png"}, {data_png}, {L"image.png"}});
    notifications.wait_for(2);
    const auto results = queue.take_completed();
    require(results.size() == 2);
    require(results[0].request.reference == L"image.png" && !results[0].image);
    require(results[1].request.reference == data_png && results[1].image && results[1].image->width == 1);
    require(queue.take_completed().empty());
}

void queue_replaces_only_the_svg_variants_that_changed() {
    constexpr std::string_view svg = R"svg(<svg width="80" height="40" viewBox="0 0 80 40"><style>
        @media (min-width: 50px) { rect { fill: blue } }
        </style><rect width="80" height="40" fill="red"/></svg>)svg";
    const Fixture fixture;
    write_bytes(fixture.inside(L"adaptive.svg"), std::span(reinterpret_cast<const Byte*>(svg.data()), svg.size()));
    const ImageNotifications notifications;
    auto queue = notifications.queue();
    const reader::ImageRequest narrow{L"adaptive.svg", {24, 12}};
    const reader::ImageRequest stale{L"adaptive.svg", {40, 20}};
    const reader::ImageRequest wide{L"adaptive.svg", {72, 36}};
    queue.replace_requests(fixture.document(), {narrow, stale});
    notifications.wait_for(2);
    queue.replace_requests(fixture.document(), {narrow, wide});
    notifications.wait_for(1);
    const auto results = queue.take_completed();
    require(results.size() == 2 && results[0].request == narrow && results[1].request == wide);
    require(results[0].image && results[1].image && results[0].image->source_width == results[1].image->source_width);
    require(pixel_at(*results[0].image, 3, 3)[2] == 255 && pixel_at(*results[1].image, 3, 3)[0] == 255);
}

void queue_keeps_fractional_svg_dimensions_and_reloads_a_replaced_source() {
    constexpr std::string_view responsive = R"svg(<svg width="199.5" height="40" viewBox="0 0 200 40"><style>
        @media (min-width: 200px) { rect { fill: blue } }
        </style><rect width="200" height="40" fill="red"/></svg>)svg";
    constexpr std::string_view ordinary = R"svg(<svg width="80" height="40"><rect width="80" height="40" fill="lime"/></svg>)svg";
    const Fixture fixture;
    const auto file = fixture.inside(L"adaptive.svg");
    const auto write = [&](std::string_view source) {
        write_bytes(file, std::span(reinterpret_cast<const Byte*>(source.data()), source.size()));
    };
    write(responsive);
    const ImageNotifications notifications;
    auto queue = notifications.queue();
    queue.replace_requests(fixture.document(), {{L"adaptive.svg"}});
    notifications.wait_for(1);
    const auto probed = queue.take_completed();
    require(probed.size() == 1 && !probed[0].image);
    const auto natural = probed[0].responsive_intrinsic_size;
    require(natural.width == 199.5F && natural.height == 40);
    const reader::ImageRequest layout{L"adaptive.svg", natural};
    queue.replace_requests(fixture.document(), {layout});
    notifications.wait_for(1);
    const auto rendered = queue.take_completed();
    require(rendered.size() == 1 && rendered[0].responsive_intrinsic_size == natural && rendered[0].image);
    require(rendered[0].image->source_width == 200 && pixel_at(*rendered[0].image, 3, 3)[2] == 255);

    queue.clear();
    write(ordinary);
    queue.replace_requests(fixture.document(), {layout});
    notifications.wait_for(1);
    const auto replaced = queue.take_completed();
    require(replaced.size() == 1 && !replaced[0].responsive_intrinsic_size && replaced[0].image);
    require(replaced[0].image->width == 80 && pixel_at(*replaced[0].image, 3, 3)[1] == 255);
}

void queue_bounds_pending_ref_count_and_pixels() {
    const Fixture fixture;
    const ImageNotifications notifications;
    auto queue = notifications.queue();
    const auto bytes = bmp(1'280, 1'280);
    std::vector<reader::ImageRequest> files;
    for (std::size_t index = 0; index < reader::local_image_cache_entries + 1; ++index) {
        const auto file = std::to_wstring(index) + (index < 3 ? L".bmp" : L".png");
        if (index < 3) write_bytes(fixture.inside(file), bytes);
        else write_bytes(fixture.inside(file), rgba_png);
        files.push_back({file});
    }
    queue.replace_requests(fixture.document(), files);
    notifications.wait_for(reader::local_image_cache_entries);
    const auto results = queue.take_completed();
    require(results.size() == reader::local_image_cache_entries);
    require(results[0].image.has_value() && results[1].image.has_value() && !results[2].image && results[2].budget_limited());
    require(results.back().image && results.back().image->width == 1);
    std::size_t total{};
    for (const auto& result : results) if (result.image) total += result.image->decoded_bytes();
    require(total <= reader::local_image_cache_bytes);
    queue.replace_requests(fixture.document(), {files[2]});
    notifications.wait_for(1);
    const auto retry = queue.take_completed();
    require(retry.size() == 1 && retry[0].image && !retry[0].budget_limited());
}

void queue_delivers_more_than_six_distinct_thumbnails() {
    const Fixture fixture;
    const ImageNotifications notifications;
    auto queue = notifications.queue();
    std::vector<reader::ImageRequest> files;
    for (int index = 0; index < 12; ++index) {
        const auto file = L"thumbnail-" + std::to_wstring(index) + L".png";
        write_bytes(fixture.inside(file), rgba_png);
        files.push_back({file});
    }
    queue.replace_requests(fixture.document(), files);
    notifications.wait_for(files.size());
    const auto results = queue.take_completed();
    require(results.size() == files.size());
    require(std::ranges::equal(results, files, {}, &reader::ImageDecodeResult::request));
    require(std::ranges::all_of(results, [](const auto& result) { return result.image && result.image->width == 1; }));
}

void queues_share_the_application_image_limit() {
    const Fixture fixture;
    const ImageNotifications first_view, second_view, third_view;
    auto first = first_view.queue();
    auto second = second_view.queue();
    auto third = third_view.queue();
    std::vector<reader::ImageRequest> references;
    for (int index = 0; index < 32; ++index) {
        const auto file = L"resource-" + std::to_wstring(index) + L".png";
        write_bytes(fixture.inside(file), rgba_png);
        references.push_back({file});
    }
    first.replace_requests(fixture.inside(L"first.md"), references);
    first_view.wait_for(references.size());
    auto first_images = first.take_completed();
    require(first_images.size() == 32 && std::ranges::all_of(first_images, [](const auto& item) { return item.image.has_value(); }));
    second.replace_requests(fixture.inside(L"second.md"), references);
    second_view.wait_for(references.size());
    const auto held_by_second = second.take_completed();
    require(held_by_second.size() == 32 && std::ranges::all_of(held_by_second, [](const auto& item) { return item.image.has_value(); }));

    third.replace_requests(fixture.inside(L"third.md"), {references.front()});
    third_view.wait_for(1);
    const auto deferred = third.take_completed();
    require(deferred.size() == 1 && !deferred.front().image && deferred.front().budget_limited());
    first_images.clear();
    third.replace_requests(fixture.inside(L"third.md"), {references.front()});
    third_view.wait_for(1);
    const auto admitted = third.take_completed();
    require(admitted.size() == 1 && admitted.front().image && admitted.front().image->width == 1);
}

void preview_queues_share_an_owner_but_other_documents_can_load() {
    const Fixture fixture;
    const ImageNotifications main, external, other;
    reader::ImageCacheBudget budget({.document_count = 1, .process_count = 3});
    auto current = main.queue(budget);
    auto conflict = external.queue(budget, main.window());
    auto independent = other.queue(budget);
    current.replace_requests(fixture.document(), {{data_png}});
    main.wait_for(1);
    auto held = current.take_completed();
    require(held.size() == 1 && held.front().image);
    conflict.replace_requests(fixture.document(), {{data_png}});
    independent.replace_requests(fixture.inside(L"other.md"), {{data_png}});
    external.wait_for(1);
    other.wait_for(1);
    const auto pending = conflict.take_completed();
    const auto admitted = independent.take_completed();
    require(pending.size() == 1 && pending.front().deferred_bytes == 4);
    require(admitted.size() == 1 && admitted.front().image);
    budget.watch(external.window(), main.window(), pending.front().deferred_bytes);
    require(!external.budget_message());
    held.clear();
    require(external.budget_message() && !external.budget_message());
}

void source_reads_wait_for_their_document_and_can_be_canceled() {
    const Fixture fixture;
    const ImageNotifications main, external, other;
    reader::ImageCacheBudget budget;
    auto source = budget.acquire_source(main.window(), {});
    require(source.has_value());
    auto conflict = external.queue(budget, main.window());
    auto independent = other.queue(budget);
    conflict.replace_requests(fixture.document(), {{data_png}});
    independent.replace_requests(fixture.inside(L"other.md"), {{data_png}});
    other.wait_for(1);
    require(independent.take_completed().size() == 1 && conflict.take_completed().empty());

    conflict.clear();
    source.reset();
    conflict.replace_requests(fixture.document(), {{data_png}});
    external.wait_for(1);
    const auto result = conflict.take_completed();
    require(result.size() == 1 && result.front().image);
}

void cache_leases_release_bytes_and_notify_only_eligible_views() {
    const ImageNotifications primary, secondary, deferred;
    reader::ImageCacheBudget budget({.document_count = 2, .process_count = 3, .document_bytes = 60, .process_bytes = 84});
    auto first = budget.reserve(primary.window(), 60);
    auto second = budget.reserve(secondary.window(), 24);
    require(first && second && !budget.reserve(primary.window(), 1) && !budget.reserve(secondary.window(), 1));
    budget.watch(deferred.window(), secondary.window(), 12);
    first->shrink_to(49);
    require(!deferred.budget_message());
    first->shrink_to(48);
    require(deferred.budget_message() && !deferred.budget_message());
    auto third = budget.reserve(secondary.window(), 12);
    require(third && !budget.reserve(secondary.window(), 1));
    *second = std::move(*third);
    require(budget.can_reserve(secondary.window(), 24));
    budget.watch(deferred.window(), primary.window(), 13);
    require(!deferred.budget_message());
    budget.unwatch(deferred.window());
    first.reset();
    require(!deferred.budget_message());
    budget.watch(deferred.window(), primary.window(), 61);
    require(!deferred.budget_message());
    budget.watch(deferred.window(), primary.window(), 60);
    require(deferred.budget_message());
}

void queue_plays_avif_frames_within_the_existing_budget() {
    const Fixture fixture;
    const auto bytes = fixture_bytes(L"animation.avifs");
    write_bytes(fixture.inside(L"animation.avifs"), bytes);
    const ImageNotifications notifications;
    auto queue = notifications.queue();
    queue.replace_requests(fixture.document(), {{L"animation.avifs"}});
    notifications.wait_for(1);
    const auto results = queue.take_completed();
    require(results.size() == 1 && results[0].image && results[0].animation);
    auto poster = *results[0].image;
    const auto& sequence = *results[0].animation;
    require(poster.width == 6 && poster.height == 4 && pixel_at(poster, 2, 1)[2] > 230);
    require(sequence.poster_duration == std::chrono::milliseconds(120) && sequence.repeat_count == 0u);
    require(sequence.frames.size() == 1 && sequence.frames[0].duration == std::chrono::milliseconds(250));
    const auto& patch = sequence.frames[0];
    reader::gif::restore(poster, {patch.left, patch.top, patch.left + patch.width, patch.top + patch.height}, patch.pixels);
    require(pixel_at(poster, 2, 1)[0] > 230 && pixel_at(poster, 2, 1)[2] < 16);

    const auto only_poster = reader::decode_avif_image(bytes, {}, results[0].image->decoded_bytes());
    require(only_poster && !only_poster->animated() && only_poster->poster.pixels == results[0].image->pixels);
}

void queue_plays_heic_sequence_with_transparency_and_timing() {
    const Fixture fixture;
    // Two red and blue colour fields, generated with the HEIF encoder from raw pixels.
    auto bytes = fixture_bytes(L"animation.heics");
    write_bytes(fixture.inside(L"animation.heics"), bytes);
    const auto* extension = reader::original_raster_extension(bytes);
    require(extension && std::wstring_view(extension) == L".heics");
    const ImageNotifications notifications;
    auto queue = notifications.queue();
    queue.replace_requests(fixture.document(), {{L"animation.heics"}});
    notifications.wait_for(1);
    const auto result = queue.take_completed();
    require(result.size() == 1 && result[0].image && result[0].animation);
    const auto& track = *result[0].animation;
    require(track.poster_duration == std::chrono::milliseconds(120) && !track.repeat_count && track.frames.size() == 1);
    require(track.frames[0].duration == std::chrono::milliseconds(250));
    auto image = *result[0].image;
    require(image.width == 32 && image.height == 24 && pixel_at(image, 10, 10)[2] > 245);
    const auto& patch = track.frames[0];
    reader::gif::restore(image, {patch.left, patch.top, patch.left + patch.width, patch.top + patch.height}, patch.pixels);
    const auto pixel = pixel_at(image, 10, 10);
    require(pixel[0] >= 124 && pixel[0] <= 128 && pixel[1] < 8 && pixel[2] < 8 && pixel[3] == 128);

    const auto still = reader::decode_heif_image(bytes, {}, 0);
    require(still && !still->animated() && still->poster.pixels == result[0].image->pixels);
    bytes.pop_back();
    require(!reader::decode_heif_image(bytes, {}) && !reader::original_raster_extension(bytes));
}

void queue_renders_svg_motion_and_freezes_the_final_frame() {
    const Fixture fixture;
    constexpr std::string_view svg = R"(<svg width="20" height="8"><rect id="box" x="8" y="1" width="4" height="4">
        <animate attributeName="x" href="#box" from="1" to="13" dur="240ms" fill="freeze"/>
        <animate attributeName="fill" values="red;blue" dur=".24s" fill="freeze"/>
    </rect></svg>)";
    write_bytes(fixture.inside(L"motion.svg"), std::span(reinterpret_cast<const Byte*>(svg.data()), svg.size()));
    const ImageNotifications notifications;
    auto queue = notifications.queue();
    queue.replace_requests(fixture.document(), {{L"motion.svg"}});
    notifications.wait_for(1);
    const auto result = queue.take_completed();
    require(result.size() == 1 && result[0].image && result[0].animation);
    auto pixels = *result[0].image;
    require(pixels.width == 20 && pixels.height == 8 && pixel_at(pixels, 2, 2)[2] == 255);
    const auto& timeline = *result[0].animation;
    require(!timeline.repeat_count && !timeline.frames.empty());
    auto elapsed = timeline.poster_duration;
    for (const auto& patch : timeline.frames) {
        reader::gif::restore(pixels, {patch.left, patch.top, patch.left + patch.width, patch.top + patch.height}, patch.pixels);
        if (&patch != &timeline.frames.back()) elapsed += patch.duration;
    }
    require(elapsed == std::chrono::milliseconds(240));
    require(pixel_at(pixels, 2, 2)[3] == 0 && pixel_at(pixels, 14, 2)[0] == 255 && pixel_at(pixels, 14, 2)[3] == 255);
}

} // namespace

int main() {
    const auto initialization = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(initialization)) {
        return EXIT_FAILURE;
    }
    const struct { const char* name; void (*test)(); } tests[]{
        {"PNG and local path handling", png_conversion_and_local_paths},
        {"GIF first frame and frame limit", gif_first_frame_and_frame_limit},
        {"JPEG decoder", jpeg_type_is_supported},
        {"TIFF pages and ICO variants", tiff_and_ico_use_builtin_decoders},
        {"static WebP and premultiplied alpha", webp_decodes_with_premultiplied_alpha},
        {"AVIF from a file and data URL, including alpha and original format", avif_decodes_with_alpha_from_data_and_disk},
        {"AVIF previews scale and preserve crop and orientation", avif_downscales_and_applies_transforms},
        {"HEIC decodes its cropped pixels offline", heic_decodes_the_cropped_photo_without_a_system_codec},
        {"HEIC rotates, scales and premultiplies the preview", heic_rotates_and_scales_premultiplied_pixels},
        {"TIFF separate maximum width and height budget", largest_frame_dimensions_bound_tiff_pages},
        {"bitmap scaling and source limits", scales_bitmaps_and_bounds_source_dimensions},
        {"invalid images, schemes, and sizes", rejects_unsupported_or_oversized_inputs},
        {"independent buffer byte limit", buffer_input_keeps_its_own_limit},
        {"directory containment and reparse points", rejects_directory_escape_and_reparse_points},
        {"viewport invalidation and embedded images", queue_releases_stale_results_and_loads_data_images},
        {"SVG results keyed by instance viewport", queue_replaces_only_the_svg_variants_that_changed},
        {"fractional SVG size and replacement of a responsive source", queue_keeps_fractional_svg_dimensions_and_reloads_a_replaced_source},
        {"viewport result count and memory budgets", queue_bounds_pending_ref_count_and_pixels},
        {"viewport with twelve distinct thumbnails", queue_delivers_more_than_six_distinct_thumbnails},
        {"shared process allowance across image queues", queues_share_the_application_image_limit},
        {"shared allowance for current and conflict views", preview_queues_share_an_owner_but_other_documents_can_load},
        {"serialized sources per document and queue cancellation", source_reads_wait_for_their_document_and_can_be_canceled},
        {"cache leases and notifications", cache_leases_release_bytes_and_notify_only_eligible_views},
        {"viewport animation and budget for AVIF sequences", queue_plays_avif_frames_within_the_existing_budget},
        {"viewport playback and alpha for HEIC sequences", queue_plays_heic_sequence_with_transparency_and_timing},
        {"declarative SVG motion, color and final frame", queue_renders_svg_motion_and_freezes_the_final_frame},
    };
    int failures = 0;
    for (const auto& [name, test] : tests) {
        try {
            test();
            std::cout << "PASS " << name << '\n';
        } catch (const std::exception& error) {
            ++failures;
            std::cerr << "FAIL " << name << " (" << error.what() << ")\n";
        }
    }
    CoUninitialize();
    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
