#include "platform/open_instance_security.h"
#include "platform/open_instance_message.h"

#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <climits>
#include <cstring>
#include <span>

namespace easymarkdown::platform::instance_detail {
namespace {

std::optional<std::vector<unsigned char>> token_information(HANDLE token, TOKEN_INFORMATION_CLASS kind) {
    constexpr DWORD maximum_token_bytes = 64 * 1024;
    DWORD needed{};
    GetTokenInformation(token, kind, nullptr, 0, &needed);
    if (needed == 0 || needed > maximum_token_bytes) {
        return std::nullopt;
    }
    std::vector<unsigned char> buffer(needed);
    if (!GetTokenInformation(token, kind, buffer.data(), needed, &needed)) {
        return std::nullopt;
    }
    return buffer;
}

bool read_user_token(HANDLE token, ProcessIdentity& identity) {
    const auto user_info = token_information(token, TokenUser);
    const auto integrity_info = token_information(token, TokenIntegrityLevel);
    if (!user_info || !integrity_info) {
        return false;
    }
    const auto* user = reinterpret_cast<const TOKEN_USER*>(user_info->data());
    const auto* label = reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(integrity_info->data());
    if (!IsValidSid(user->User.Sid) || !IsValidSid(label->Label.Sid)) {
        return false;
    }
    const auto subauthorities = *GetSidSubAuthorityCount(label->Label.Sid);
    if (subauthorities == 0) {
        return false;
    }
    identity.integrity = *GetSidSubAuthority(label->Label.Sid, subauthorities - 1);
    identity.user.resize(GetLengthSid(user->User.Sid));
    return CopySid(static_cast<DWORD>(identity.user.size()), identity.user.data(), user->User.Sid) != FALSE;
}

std::optional<std::wstring> query_image(HANDLE process) {
    std::wstring filename(32768, L'\0');
    auto length = static_cast<DWORD>(filename.size());
    if (!QueryFullProcessImageNameW(process, 0, filename.data(), &length) || length == 0 || length >= filename.size()) {
        return std::nullopt;
    }
    filename.resize(length);
    return filename;
}

bool read_image_id(ProcessIdentity& identity) {
    const auto raw = CreateFileW(identity.image.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE |
        FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (raw == INVALID_HANDLE_VALUE) {
        return false;
    }
    const Handle image(raw);
    return GetFileType(image.get()) == FILE_TYPE_DISK &&
        GetFileInformationByHandleEx(image.get(), FileIdInfo, &identity.file_id, sizeof(identity.file_id));
}

bool same_file_id(const FILE_ID_INFO& left, const FILE_ID_INFO& right) noexcept {
    return left.VolumeSerialNumber == right.VolumeSerialNumber &&
        std::memcmp(left.FileId.Identifier, right.FileId.Identifier, sizeof(left.FileId.Identifier)) == 0;
}

std::wstring uppercase(std::wstring_view text) {
    if (text.empty() || text.size() > INT_MAX) {
        return {};
    }
    const auto units = static_cast<int>(text.size());
    const auto size = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, text.data(), units,
        nullptr, 0, nullptr, nullptr, 0);
    if (!size) {
        return {};
    }
    std::wstring output(static_cast<std::size_t>(size), L'\0');
    if (!LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, text.data(), units,
        output.data(), size, nullptr, nullptr, 0)) {
        return {};
    }
    return output;
}

std::wstring hex_digest(std::span<const unsigned char> digest) {
    constexpr std::wstring_view hexadecimal = L"0123456789abcdef";
    std::wstring output;
    output.reserve(digest.size() * 2);
    for (const auto byte : digest) {
        output.push_back(hexadecimal[byte >> 4]);
        output.push_back(hexadecimal[byte & 0x0F]);
    }
    return output;
}

std::optional<ProcessIdentity> identify(DWORD process_id, const ProcessIdentity* expected) {
    ProcessIdentity identity;
    if (!ProcessIdToSessionId(process_id, &identity.session)) {
        return std::nullopt;
    }
    const Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process_id));
    HANDLE raw_token{};
    if (!process || !OpenProcessToken(process.get(), TOKEN_QUERY, &raw_token)) {
        return std::nullopt;
    }
    const Handle token(raw_token);
    if (!read_user_token(token.get(), identity) || (expected &&
        (expected->user != identity.user || expected->integrity != identity.integrity))) {
        return std::nullopt;
    }
    auto filename = query_image(process.get());
    if (!filename || (expected &&
        CompareStringOrdinal(filename->c_str(), -1, expected->image.c_str(), -1, TRUE) != CSTR_EQUAL)) {
        return std::nullopt;
    }
    identity.image = std::move(*filename);
    if (!read_image_id(identity)) {
        return std::nullopt;
    }
    return identity;
}

} // namespace

std::optional<ProcessIdentity> process_identity(DWORD process_id) {
    return identify(process_id, nullptr);
}

bool same_process_scope(const ProcessIdentity& own, DWORD peer) {
    DWORD session{};
    if (!peer || peer == GetCurrentProcessId() || !ProcessIdToSessionId(peer, &session) || session != own.session) {
        return false;
    }
    const auto candidate = identify(peer, &own);
    return candidate && same_file_id(candidate->file_id, own.file_id);
}

std::optional<std::wstring> instance_pipe_name(const ProcessIdentity& identity, const std::filesystem::path& scope) {
    auto image = uppercase(identity.image);
    if (image.empty()) {
        return std::nullopt;
    }
    if (!scope.empty()) {
        std::error_code error;
        const auto absolute = std::filesystem::absolute(scope, error).lexically_normal().make_preferred();
        const auto key = uppercase(absolute.native());
        if (error || key.empty() || key.size() >= 32768 || key.find(L'\0') != std::wstring::npos) {
            return std::nullopt;
        }
        image.push_back(L'\0');
        image.append(key);
    }
    const auto name_bytes = reinterpret_cast<const unsigned char*>(image.data());
    std::vector<unsigned char> material(name_bytes, name_bytes + image.size() * sizeof(wchar_t));
    const auto* id_bytes = reinterpret_cast<const unsigned char*>(&identity.file_id.VolumeSerialNumber);
    material.insert(material.end(), id_bytes, id_bytes + sizeof(identity.file_id.VolumeSerialNumber));
    material.insert(material.end(), std::begin(identity.file_id.FileId.Identifier), std::end(identity.file_id.FileId.Identifier));
    material.insert(material.end(), identity.user.begin(), identity.user.end());
    std::array<unsigned char, 32> digest{};
    if (!BCRYPT_SUCCESS(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, material.data(),
        static_cast<ULONG>(material.size()), digest.data(), static_cast<ULONG>(digest.size())))) {
        return std::nullopt;
    }
    return L"\\\\.\\pipe\\EasyMarkdown.Native.Open.v1." + std::to_wstring(identity.session) + L"." +
        std::to_wstring(identity.integrity) + L"." + hex_digest(digest);
}

Handle create_listening_pipe(const ProcessIdentity& identity, const std::wstring& name) {
    std::vector<unsigned char> storage(sizeof(ACL) + sizeof(ACCESS_ALLOWED_ACE) + identity.user.size());
    auto* acl = reinterpret_cast<PACL>(storage.data());
    SECURITY_DESCRIPTOR descriptor{};
    if (!InitializeAcl(acl, static_cast<DWORD>(storage.size()), ACL_REVISION) ||
        !AddAccessAllowedAce(acl, ACL_REVISION, GENERIC_READ | GENERIC_WRITE, const_cast<unsigned char*>(identity.user.data())) ||
        !InitializeSecurityDescriptor(&descriptor, SECURITY_DESCRIPTOR_REVISION) ||
        !SetSecurityDescriptorDacl(&descriptor, TRUE, acl, FALSE)) {
        return {};
    }
    SECURITY_ATTRIBUTES attributes{sizeof(attributes), &descriptor, FALSE};
    constexpr DWORD max_message_bytes = maximum_message_units * sizeof(wchar_t);
    const auto pipe = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE | FILE_FLAG_OVERLAPPED,
        PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_REJECT_REMOTE_CLIENTS, 1, 64, max_message_bytes, 1000, &attributes);
    return Handle(pipe == INVALID_HANDLE_VALUE ? nullptr : pipe);
}

} // namespace easymarkdown::platform::instance_detail
