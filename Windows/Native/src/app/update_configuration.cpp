#include "app/update_configuration.h"
#include "platform/localization.h"
#include "update_build_info.h"

#include <windows.h>

#include <bit>

namespace easymarkdown::app {
namespace {

platform::updates::WindowsVersion operating_system_version() noexcept {
    using ReadVersion = LONG(WINAPI*)(OSVERSIONINFOW*);
    const auto ntdll = GetModuleHandleW(L"ntdll.dll");
    const auto address = ntdll ? GetProcAddress(ntdll, "RtlGetVersion") : nullptr;
    const auto read_version = std::bit_cast<ReadVersion>(address);
    OSVERSIONINFOW version{};
    version.dwOSVersionInfoSize = sizeof(version);
    if (!read_version || read_version(&version) != 0) {
        return {10, 0, 19045};
    }
    return {version.dwMajorVersion, version.dwMinorVersion, version.dwBuildNumber};
}

} // namespace

std::optional<platform::updates::P256PublicKey> trusted_update_key() noexcept {
    const std::string_view text(update_build::release_key);
    if (text.empty()) {
        return std::nullopt;
    }
    constexpr std::string_view digits = "0123456789abcdef";
    platform::updates::P256PublicKey key{};
    if (text.size() != key.size() * 2) {
        return std::nullopt;
    }
    for (std::size_t index = 0; index < key.size(); ++index) {
        const auto high = digits.find(text[index * 2]);
        const auto low = digits.find(text[index * 2 + 1]);
        if (high == digits.npos || low == digits.npos) {
            return std::nullopt;
        }
        key[index] = static_cast<unsigned char>(high * 16 + low);
    }
    return key;
}

platform::updates::UpdateTarget installed_update_target() noexcept {
#if defined(_M_ARM64)
    constexpr auto arch = platform::updates::Architecture::arm64;
#else
    constexpr auto arch = platform::updates::Architecture::x64;
#endif
    return {update_build::version, arch, operating_system_version()};
}

std::wstring installed_version_label() {
    return platform::tr_format(L"版本 {0}（构建号 {1}）",
        {update_build::release_name, std::to_wstring(update_build::version.build)});
}

} // namespace easymarkdown::app
