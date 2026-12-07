#include "reader/image_actions.h"

#include "reader/gif_animation_decode_slot.h"
#include "reader/local_image_path.h"
#include "reader/remote_image_text.h"
#include "reader/svg_advanced.h"
#include "reader/svg_image_xml.h"

#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <winhttp.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <exception>
#include <mutex>
#include <span>
#include <string>
#include <utility>

namespace easymarkdown::reader {
namespace {

namespace fs = std::filesystem;
using Bytes = std::vector<std::uint8_t>;
using FileHandle = std::unique_ptr<void, decltype(&CloseHandle)>;
constexpr std::wstring_view snapshot_prefix = L"easymarkdown-image-";
constexpr std::uint64_t snapshot_retention = 2ULL * 24 * 60 * 60 * 10'000'000;
constexpr std::size_t maximum_snapshots = 16;
constexpr std::uint64_t maximum_snapshot_bytes = 2ULL * maximum_local_image_source_bytes;
constexpr std::size_t maximum_reference_units = 32'767;

bool safe_reference_characters(std::wstring_view value, bool web) noexcept {
    return !value.empty() && value.size() <= maximum_reference_units && std::ranges::none_of(value, [web](wchar_t unit) {
        return unit < L' ' || (unit >= 0x7f && unit <= 0x9f) || unit == L'"' || (web && (unit == L' ' || unit == L'\\'));
    });
}

bool valid_url_port(std::wstring_view port) noexcept {
    if (port.empty() || port.size() > 5) return false;
    unsigned value{};
    for (const auto digit : port) {
        if (digit < L'0' || digit > L'9') return false;
        value = value * 10 + static_cast<unsigned>(digit - L'0');
    }
    return value > 0 && value <= 65'535;
}

bool valid_browser_url(std::wstring_view value) noexcept {
    if (!safe_reference_characters(value, true)) return false;
    const auto start = value.find(L"://") + 3;
    const auto authority = value.substr(start).substr(0, value.substr(start).find_first_of(L"/?#"));
    if (authority.empty() || authority.find_first_of(L"@%") != authority.npos) return false;
    const auto closing = authority.starts_with(L'[') ? authority.find(L']') : 0;
    if (closing == authority.npos) return false;
    const auto port = authority.find(L':', closing);
    if (port != authority.npos && !valid_url_port(authority.substr(port + 1))) return false;
    URL_COMPONENTSW parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = parts.dwSchemeLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(value.data(), static_cast<DWORD>(value.size()), ICU_REJECT_USERPWD, &parts)) return false;
    return parts.dwHostNameLength > 0 && parts.nPort != 0 &&
        (parts.nScheme == INTERNET_SCHEME_HTTP || parts.nScheme == INTERNET_SCHEME_HTTPS);
}

bool local_drive_prefix(std::wstring_view path) noexcept {
    if (path.size() < 3 || path[1] != L':' || (path[2] != L'\\' && path[2] != L'/')) return false;
    const auto letter = image_reference::ascii_lower(path.front());
    return letter >= L'a' && letter <= L'z';
}

bool supported_local_drive(std::wstring_view path) noexcept {
    if (path.size() < 3 || !local_drive_prefix(path)) return false;
    const wchar_t root[]{path.front(), L':', L'\\', L'\0'};
    const auto type = GetDriveTypeW(root);
    return type == DRIVE_FIXED || type == DRIVE_REMOVABLE || type == DRIVE_RAMDISK;
}

class ComApartment {
public:
    ComApartment() = default;
    ~ComApartment() { if (SUCCEEDED(status_)) CoUninitialize(); }
    ComApartment(const ComApartment&) = delete;
    ComApartment& operator=(const ComApartment&) = delete;
    [[nodiscard]] bool ready() const noexcept { return SUCCEEDED(status_) || status_ == RPC_E_CHANGED_MODE; }

private:
    const HRESULT status_ = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
};

const wchar_t* validate_local_type(Bytes& bytes, std::stop_token stop, SvgMedia media) {
    if (const auto* extension = original_raster_extension(bytes, stop)) return extension;
    if (stop.stop_requested() || bytes.size() > maximum_vector_image_bytes) return nullptr;
    const auto slot = acquire_image_decode_slot(stop);
    if (!slot.owns_lock()) return nullptr;
    const ComApartment apartment;
    if (!apartment.ready()) return nullptr;
    auto svg = svg::read_drawing(bytes, stop);
    if (!svg) {
        auto normalized = svg::export_extended(bytes, stop, media);
        if (!normalized) return nullptr;
        bytes = std::move(*normalized);
        return L".svg";
    }
    STATSTG metadata{};
    if (FAILED(svg->markup->Stat(&metadata, STATFLAG_NONAME)) || !metadata.cbSize.QuadPart ||
        metadata.cbSize.QuadPart > maximum_vector_image_bytes) return nullptr;
    // Browsers may interpret source-only XML attributes. Export the safe reconstructed drawing.
    bytes.resize(static_cast<std::size_t>(metadata.cbSize.QuadPart));
    ULONG read{};
    if (FAILED(svg->markup->Read(bytes.data(), static_cast<ULONG>(bytes.size()), &read)) || read != bytes.size()) return nullptr;
    return L".svg";
}

FileHandle disk_handle(HANDLE handle) noexcept {
    return {handle == INVALID_HANDLE_VALUE ? nullptr : handle, &CloseHandle};
}

bool ordinary_object(HANDLE handle, bool directory) noexcept {
    FILE_ATTRIBUTE_TAG_INFO info{};
    return handle && GetFileType(handle) == FILE_TYPE_DISK && GetFileInformationByHandleEx(handle, FileAttributeTagInfo, &info, sizeof(info)) &&
        (info.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0 &&
        ((info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) == directory;
}

FileHandle open_cache_directory(const fs::path& path) {
    if (!CreateDirectoryW(path.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return disk_handle(nullptr);
    auto opened = disk_handle(CreateFileW(path.c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    if (!ordinary_object(opened.get(), true)) opened.reset();
    return opened;
}

std::optional<std::vector<FileHandle>> pin_cache_ancestors(const fs::path& parent, std::stop_token stop) {
    fs::path root(L"\\\\?\\" + parent.root_path().native());
    std::vector<FileHandle> pinned;
    auto handle = disk_handle(CreateFileW(root.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    if (!ordinary_object(handle.get(), true)) return std::nullopt;
    pinned.push_back(std::move(handle));
    for (const auto& component : parent.relative_path()) {
        const auto name = std::wstring_view(component.native());
        if (stop.stop_requested() || name.empty() || name == L"." || name == L".." || name.back() == L'.' ||
            name.back() == L' ' || pinned.size() >= 512) return std::nullopt;
        root /= component;
        auto directory = disk_handle(CreateFileW(root.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
            nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr));
        if (!ordinary_object(directory.get(), true)) return std::nullopt;
        pinned.push_back(std::move(directory));
    }
    return pinned;
}

fs::path default_cache_parent() {
    PWSTR value{};
    const auto status = SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DONT_VERIFY, nullptr, &value);
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> owned(value, &CoTaskMemFree);
    return SUCCEEDED(status) && owned ? fs::path(owned.get()) / L"EasyMarkdown" : fs::path{};
}

bool known_snapshot_name(std::wstring_view name) noexcept {
    constexpr std::size_t guid_units = 38;
    if (!name.starts_with(snapshot_prefix) || name.size() <= snapshot_prefix.size() + guid_units) return false;
    name.remove_prefix(snapshot_prefix.size());
    const auto id = name.substr(0, guid_units);
    if (!id.starts_with(L'{') || !id.ends_with(L'}')) return false;
    for (std::size_t index = 1; index < guid_units - 1; ++index) {
        const auto unit = image_reference::ascii_lower(id[index]);
        const bool dash = index == 9 || index == 14 || index == 19 || index == 24;
        if (dash ? unit != L'-' : !((unit >= L'0' && unit <= L'9') || (unit >= L'a' && unit <= L'f'))) return false;
    }
    const auto extension = name.substr(guid_units);
    constexpr std::wstring_view extensions[]{L".png", L".jpg", L".gif", L".bmp", L".tiff", L".ico", L".webp", L".svg",
        L".avif", L".heic", L".heif", L".heics"};
    return std::ranges::contains(extensions, extension);
}

std::uint64_t file_ticks(FILETIME value) noexcept {
    return (static_cast<std::uint64_t>(value.dwHighDateTime) << 32) | value.dwLowDateTime;
}

bool file_matches(HANDLE file, const FILE_ID_INFO& wanted) noexcept {
    FILE_ID_INFO current{};
    return ordinary_object(file, false) && GetFileInformationByHandleEx(file, FileIdInfo, &current, sizeof(current)) &&
        current.VolumeSerialNumber == wanted.VolumeSerialNumber && std::ranges::equal(current.FileId.Identifier, wanted.FileId.Identifier);
}

bool remove_snapshot(const fs::path& path, std::uint64_t cutoff, const FILE_ID_INFO* identity = nullptr) noexcept {
    const auto file = disk_handle(CreateFileW(path.c_str(), DELETE | FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    FILETIME modified{};
    if (identity) {
        if (!file_matches(file.get(), *identity)) return false;
    } else if (!ordinary_object(file.get(), false) || !GetFileTime(file.get(), nullptr, nullptr, &modified) || file_ticks(modified) > cutoff) {
        return false;
    }
    FILE_DISPOSITION_INFO disposition{TRUE};
    return SetFileInformationByHandle(file.get(), FileDispositionInfo, &disposition, sizeof(disposition)) != FALSE;
}

bool cache_has_room(const fs::path& directory, std::size_t bytes, std::stop_token stop) {
    FILETIME clock{};
    GetSystemTimeAsFileTime(&clock);
    const auto now = file_ticks(clock);
    const auto cutoff = now - std::min(now, snapshot_retention);
    WIN32_FIND_DATAW entry{};
    const auto raw = FindFirstFileW((directory / L"easymarkdown-image-*").c_str(), &entry);
    if (raw == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND;
    const std::unique_ptr<void, decltype(&FindClose)> files(raw, &FindClose);
    std::size_t existing{};
    std::uint64_t used{};
    do {
        if (stop.stop_requested()) return false;
        if (!known_snapshot_name(entry.cFileName) || (entry.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY))) continue;
        if (file_ticks(entry.ftLastWriteTime) <= cutoff && remove_snapshot(directory / entry.cFileName, cutoff)) continue;
        const auto size = (static_cast<std::uint64_t>(entry.nFileSizeHigh) << 32) | entry.nFileSizeLow;
        used += std::min(maximum_snapshot_bytes, size);
        ++existing;
    } while (FindNextFileW(files.get(), &entry));
    return GetLastError() == ERROR_NO_MORE_FILES && existing < maximum_snapshots && used + bytes <= maximum_snapshot_bytes;
}

bool write_snapshot(HANDLE file, std::span<const std::uint8_t> bytes, std::stop_token stop) noexcept {
    while (!bytes.empty() && !stop.stop_requested()) {
        const auto portion = bytes.first(std::min<std::size_t>(bytes.size(), 1u << 20));
        DWORD written{};
        if (!WriteFile(file, portion.data(), static_cast<DWORD>(portion.size()), &written, nullptr) || written != portion.size()) return false;
        bytes = bytes.subspan(written);
    }
    return bytes.empty() && !stop.stop_requested();
}

struct Snapshot {
    fs::path path;
    FILE_ID_INFO identity;
    std::vector<FileHandle> directories;
    FileHandle data;
};

std::optional<Snapshot> stage(const fs::path& cache_parent, const wchar_t* extension, const Bytes& bytes, std::stop_token stop) {
    const auto parent = cache_parent.empty() ? default_cache_parent() : cache_parent;
    const auto directory = parent / L"OriginalImages";
    if (!parent.is_absolute() || parent.filename().empty() || !supported_local_drive(parent.native())) return std::nullopt;
    auto ancestors = pin_cache_ancestors(parent.parent_path(), stop);
    if (!ancestors) return std::nullopt;
    auto parent_guard = open_cache_directory(parent);
    if (!parent_guard) return std::nullopt;
    auto directory_guard = open_cache_directory(directory);
    if (!directory_guard) return std::nullopt;
    ancestors->push_back(std::move(parent_guard));
    ancestors->push_back(std::move(directory_guard));
    const auto lock = disk_handle(CreateFileW((directory / L"cache.lock").c_str(), GENERIC_READ | GENERIC_WRITE, 0,
        nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_HIDDEN | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!ordinary_object(lock.get(), false) || !cache_has_room(directory, bytes.size(), stop)) return std::nullopt;
    GUID id{};
    wchar_t name[39]{};
    if (FAILED(CoCreateGuid(&id)) || StringFromGUID2(id, name, 39) == 0) return std::nullopt;
    auto snapshot = directory / (std::wstring(snapshot_prefix).append(name).append(extension));
    auto output = disk_handle(CreateFileW(snapshot.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!ordinary_object(output.get(), false)) return std::nullopt;
    FILE_ID_INFO identity{};
    const bool written = GetFileInformationByHandleEx(output.get(), FileIdInfo, &identity, sizeof(identity)) &&
        write_snapshot(output.get(), bytes, stop);
    if (!written) {
        output.reset();
        DeleteFileW(snapshot.c_str());
        return std::nullopt;
    }
    auto transition = disk_handle(CreateFileW(snapshot.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    output.reset();
    auto locked = disk_handle(CreateFileW(snapshot.c_str(), GENERIC_READ, FILE_SHARE_READ,
        nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!transition || !file_matches(locked.get(), identity)) {
        locked.reset();
        transition.reset();
        static_cast<void>(remove_snapshot(snapshot, 0, &identity));
        return std::nullopt;
    }
    return Snapshot{std::move(snapshot), identity, std::move(*ancestors), std::move(locked)};
}

std::optional<std::wstring> default_program(const wchar_t* association, ASSOCF flags) {
    DWORD size{};
    if (AssocQueryStringW(flags, ASSOCSTR_PROGID, association, nullptr, nullptr, &size) != S_FALSE || size < 2 || size > 4096) {
        return std::nullopt;
    }
    std::wstring result(size, L'\0');
    if (AssocQueryStringW(flags, ASSOCSTR_PROGID, association, nullptr, result.data(), &size) != S_OK) return std::nullopt;
    result.resize(size - 1);
    return image_reference::equal_case_insensitive(result, L"Unknown") ? std::nullopt : std::optional(std::move(result));
}

} // namespace

struct PreparedOriginalImage::Target {
    OriginalImageSource source{};
    fs::path path;
    std::wstring url;
    const wchar_t* association{};
    FILE_ID_INFO identity{};
    std::vector<FileHandle> directories;
    FileHandle data{nullptr, &CloseHandle};
    bool handed_off{};

    ~Target() {
        data.reset();
        if (!handed_off && !path.empty()) static_cast<void>(remove_snapshot(path, 0, &identity));
    }
};

OriginalImageSource original_image_source(std::wstring_view reference) noexcept {
    using enum OriginalImageSource;
    if (image_reference::allows_remote_scheme(reference)) return valid_browser_url(reference) ? remote : unavailable;
    if (!safe_reference_characters(reference, false) || reference.starts_with(L"//") || reference.starts_with(L"\\\\")) return unavailable;
    if (reference.find(L':') == reference.npos || local_drive_prefix(reference) || image_reference::starts_with(reference, L"file:/")) return local;
    return unavailable;
}

PreparedOriginalImage::PreparedOriginalImage(std::unique_ptr<Target> target) noexcept : target_(std::move(target)) {}
PreparedOriginalImage::~PreparedOriginalImage() = default;
PreparedOriginalImage::PreparedOriginalImage(PreparedOriginalImage&&) noexcept = default;
PreparedOriginalImage& PreparedOriginalImage::operator=(PreparedOriginalImage&&) noexcept = default;

OriginalImageSource PreparedOriginalImage::source() const noexcept {
    return target_ ? target_->source : OriginalImageSource::unavailable;
}

std::wstring_view PreparedOriginalImage::target() const noexcept {
    if (!target_) return {};
    return target_->source == OriginalImageSource::remote ? target_->url : target_->path.native();
}

bool PreparedOriginalImage::open(HWND owner) {
    if (!target_ || target_->handed_off) return false;
    const bool browser = target_->source == OriginalImageSource::remote;
    if (!browser && !file_matches(target_->data.get(), target_->identity)) return false;
    const auto program = default_program(target_->association, browser ? ASSOCF_IS_PROTOCOL : ASSOCF_NONE);
    if (!program) return false;
    SHELLEXECUTEINFOW launch{};
    launch.cbSize = sizeof(launch);
    launch.fMask = SEE_MASK_CLASSNAME | SEE_MASK_FLAG_NO_UI | SEE_MASK_ASYNCOK;
    launch.hwnd = owner;
    launch.lpVerb = L"open";
    launch.lpFile = browser ? target_->url.c_str() : target_->path.c_str();
    launch.lpClass = program->c_str();
    launch.nShow = SW_SHOWNORMAL;
    target_->handed_off = ShellExecuteExW(&launch) != FALSE;
    return target_->handed_off;
}

std::optional<PreparedOriginalImage> prepare_original_image(const fs::path& document, std::wstring_view reference,
    std::stop_token stop, const fs::path& cache_parent, SvgMedia media) {
    const auto source = original_image_source(reference);
    if (stop.stop_requested() || source == OriginalImageSource::unavailable) return std::nullopt;
    auto target = std::make_unique<PreparedOriginalImage::Target>();
    target->source = source;
    if (source == OriginalImageSource::remote) {
        target->url = reference;
        target->association = image_reference::starts_with(reference, L"https://") ? L"https" : L"http";
    } else {
        const EncodedImageSlot input(stop);
        if (!input.ready()) return std::nullopt;
        auto bytes = read_local_image_file(document, reference, stop);
        if (!bytes || stop.stop_requested()) return std::nullopt;
        target->association = validate_local_type(*bytes, stop, media);
        if (!target->association || stop.stop_requested()) return std::nullopt;
        auto snapshot = stage(cache_parent, target->association, *bytes, stop);
        if (!snapshot) return std::nullopt;
        target->path = std::move(snapshot->path);
        target->identity = snapshot->identity;
        target->directories = std::move(snapshot->directories);
        target->data = std::move(snapshot->data);
    }
    return PreparedOriginalImage(std::move(target));
}

struct OriginalImageRequest::Work {
    Work(HWND receiver, UINT message, WPARAM generation, fs::path document, std::wstring_view reference, SvgMedia media)
        : receiver(receiver), message(message), generation(generation), document(std::move(document)), reference(reference), media(media) {}

    static void CALLBACK run(PTP_CALLBACK_INSTANCE, void* context) noexcept {
        const std::unique_ptr<std::shared_ptr<Work>> work(static_cast<std::shared_ptr<Work>*>(context));
        std::optional<PreparedOriginalImage> prepared;
        try {
            prepared = prepare_original_image((*work)->document, (*work)->reference, (*work)->stop.get_token(), {}, (*work)->media);
        } catch (const std::exception&) {
            // Report an unavailable image through the ordinary completion path.
        }
        const std::scoped_lock lock((*work)->mutex);
        if ((*work)->stop.stop_requested()) return;
        if (PostMessageW((*work)->receiver, (*work)->message, (*work)->generation, 0)) {
            (*work)->completed = Completion{std::move(prepared)};
        }
    }

    const HWND receiver;
    const UINT message;
    const WPARAM generation;
    const fs::path document;
    const std::wstring reference;
    const SvgMedia media;
    std::mutex mutex;
    std::stop_source stop;
    std::optional<Completion> completed;
};

OriginalImageRequest::~OriginalImageRequest() { cancel(); }

bool OriginalImageRequest::start(HWND receiver, UINT completion_message, fs::path document, std::wstring_view reference,
    SvgMedia media) noexcept {
    if (active_) return true;
    if (!receiver) return false;
    try {
        static std::atomic<WPARAM> sequence{1};
        auto work = std::make_shared<Work>(receiver, completion_message, sequence.fetch_add(1, std::memory_order_relaxed),
            std::move(document), reference, media);
        auto context = std::make_unique<std::shared_ptr<Work>>(work);
        if (!TrySubmitThreadpoolCallback(&Work::run, context.get(), nullptr)) return false;
        static_cast<void>(context.release());
        active_ = std::move(work);
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

std::optional<OriginalImageRequest::Completion> OriginalImageRequest::take(WPARAM expected) {
    if (!active_ || active_->generation != expected) return std::nullopt;
    const auto work = active_;
    const std::scoped_lock lock(work->mutex);
    if (!work->completed) return std::nullopt;
    active_.reset();
    return std::move(work->completed);
}

void OriginalImageRequest::cancel() noexcept {
    if (!active_) return;
    auto stopped = std::move(active_);
    const std::scoped_lock lock(stopped->mutex);
    stopped->stop.request_stop();
}

} // namespace easymarkdown::reader
