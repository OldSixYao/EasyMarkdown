#include "platform/update_feed_crypto.h"

#include <Windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <utility>

namespace easymarkdown::platform::updates {
namespace {

struct CloseFile {
    void operator()(HANDLE handle) const noexcept { CloseHandle(handle); }
};

struct CloseAlgorithm {
    void operator()(BCRYPT_ALG_HANDLE handle) const noexcept { BCryptCloseAlgorithmProvider(handle, 0); }
};

struct DestroyHash {
    void operator()(BCRYPT_HASH_HANDLE handle) const noexcept { BCryptDestroyHash(handle); }
};

struct DestroyKey {
    void operator()(BCRYPT_KEY_HANDLE key) const noexcept { BCryptDestroyKey(key); }
};

using FileHandle = std::unique_ptr<void, CloseFile>;
using AlgorithmHandle = std::unique_ptr<void, CloseAlgorithm>;
using HashHandle = std::unique_ptr<void, DestroyHash>;
using KeyHandle = std::unique_ptr<void, DestroyKey>;

[[nodiscard]] std::expected<FileHandle, UpdateError> open_package(const std::filesystem::path& path) {
    const HANDLE raw = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (raw == INVALID_HANDLE_VALUE) {
        return std::unexpected(UpdateError::package_unavailable);
    }
    FileHandle handle(raw);
    FILE_ATTRIBUTE_TAG_INFO traits{};
    if (GetFileType(handle.get()) != FILE_TYPE_DISK ||
        !GetFileInformationByHandleEx(handle.get(), FileAttributeTagInfo, &traits, sizeof(traits)) ||
        (traits.FileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) != 0) {
        return std::unexpected(UpdateError::package_unavailable);
    }
    return handle;
}

[[nodiscard]] std::expected<Sha256Digest, UpdateError> hash_package(HANDLE file, std::uint64_t length) {
    BCRYPT_HASH_HANDLE raw{};
    if (!BCRYPT_SUCCESS(BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &raw, nullptr, 0, nullptr, 0, 0))) {
        return std::unexpected(UpdateError::cryptography_failed);
    }
    const HashHandle hash(raw);
    std::array<unsigned char, 64 * 1024> buffer;
    for (std::uint64_t remaining = length; remaining > 0;) {
        const auto request = static_cast<DWORD>(std::min<std::uint64_t>(buffer.size(), remaining));
        DWORD read{};
        if (!ReadFile(file, buffer.data(), request, &read, nullptr)) {
            return std::unexpected(UpdateError::package_unavailable);
        }
        if (read == 0) {
            return std::unexpected(UpdateError::package_length_mismatch);
        }
        if (!BCRYPT_SUCCESS(BCryptHashData(hash.get(), buffer.data(), read, 0))) {
            return std::unexpected(UpdateError::cryptography_failed);
        }
        remaining -= read;
    }
    DWORD trailing{};
    if (!ReadFile(file, buffer.data(), 1, &trailing, nullptr) && GetLastError() != ERROR_HANDLE_EOF) {
        return std::unexpected(UpdateError::package_unavailable);
    }
    if (trailing != 0) {
        return std::unexpected(UpdateError::package_length_mismatch);
    }
    Sha256Digest digest{};
    if (!BCRYPT_SUCCESS(BCryptFinishHash(hash.get(), digest.data(), static_cast<ULONG>(digest.size()), 0))) {
        return std::unexpected(UpdateError::cryptography_failed);
    }
    return digest;
}

}

namespace detail {

std::expected<void, UpdateError> verify_signature(std::string_view signed_payload, const P256PublicKey& trusted_key,
    const P256Signature& signature) {
    BCRYPT_ALG_HANDLE algorithm_raw{};
    if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&algorithm_raw, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0))) {
        return std::unexpected(UpdateError::cryptography_failed);
    }
    const AlgorithmHandle algorithm(algorithm_raw);

    const BCRYPT_ECCKEY_BLOB header{BCRYPT_ECDSA_PUBLIC_P256_MAGIC, 32};
    std::array<unsigned char, sizeof(header) + P256PublicKey{}.size()> blob{};
    std::memcpy(blob.data(), &header, sizeof(header));
    std::copy(trusted_key.begin(), trusted_key.end(), blob.begin() + sizeof(header));
    BCRYPT_KEY_HANDLE key_raw{};
    if (!BCRYPT_SUCCESS(BCryptImportKeyPair(algorithm.get(), nullptr, BCRYPT_ECCPUBLIC_BLOB, &key_raw,
            blob.data(), static_cast<ULONG>(blob.size()), 0))) {
        return std::unexpected(UpdateError::invalid_signature);
    }
    const KeyHandle key(key_raw);

    Sha256Digest digest{};
    // BCrypt takes a mutable pointer but reads the signing input and signature.
    auto* const bytes = reinterpret_cast<unsigned char*>(const_cast<char*>(signed_payload.data()));
    if (!BCRYPT_SUCCESS(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, bytes,
            static_cast<ULONG>(signed_payload.size()), digest.data(), static_cast<ULONG>(digest.size())))) {
        return std::unexpected(UpdateError::cryptography_failed);
    }
    auto* const signature_bytes = const_cast<unsigned char*>(signature.data());
    if (!BCRYPT_SUCCESS(BCryptVerifySignature(key.get(), nullptr, digest.data(), static_cast<ULONG>(digest.size()),
            signature_bytes, static_cast<ULONG>(signature.size()), 0))) {
        return std::unexpected(UpdateError::invalid_signature);
    }
    return {};
}

}

VerifiedPackage::~VerifiedPackage() {
    close();
}

VerifiedPackage::VerifiedPackage(VerifiedPackage&& other) noexcept
    : handle_(std::exchange(other.handle_, nullptr)), size_(std::exchange(other.size_, 0)),
      architecture_(other.architecture_) {}

VerifiedPackage& VerifiedPackage::operator=(VerifiedPackage&& other) noexcept {
    if (this != &other) {
        close();
        handle_ = std::exchange(other.handle_, nullptr);
        size_ = std::exchange(other.size_, 0);
        architecture_ = other.architecture_;
    }
    return *this;
}

void VerifiedPackage::close() noexcept {
    if (handle_ != nullptr) {
        CloseHandle(std::exchange(handle_, nullptr));
    }
}

std::expected<std::size_t, UpdateError> VerifiedPackage::read_at(std::uint64_t offset, std::span<std::byte> buffer) {
    if (handle_ == nullptr || offset > size_) {
        return std::unexpected(UpdateError::package_unavailable);
    }
    const auto request = static_cast<DWORD>(std::min<std::uint64_t>(buffer.size(), size_ - offset));
    if (request == 0) {
        return 0;
    }

    LARGE_INTEGER position{};
    position.QuadPart = static_cast<LONGLONG>(offset);
    DWORD read{};
    if (!SetFilePointerEx(handle_, position, nullptr, FILE_BEGIN) ||
        !ReadFile(handle_, buffer.data(), request, &read, nullptr)) {
        return std::unexpected(UpdateError::package_unavailable);
    }
    if (read != request) {
        return std::unexpected(UpdateError::package_length_mismatch);
    }
    return read;
}

std::expected<VerifiedPackage, UpdateError> open_verified_package(const VerifiedUpdate& update,
    const std::filesystem::path& path) {
    auto file = open_package(path);
    if (!file) {
        return std::unexpected(file.error());
    }
    LARGE_INTEGER length{};
    if (!GetFileSizeEx(file->get(), &length)) {
        return std::unexpected(UpdateError::package_unavailable);
    }
    if (length.QuadPart < 0 || static_cast<std::uint64_t>(length.QuadPart) != update.package_bytes()) {
        return std::unexpected(UpdateError::package_length_mismatch);
    }
    const auto digest = hash_package(file->get(), update.package_bytes());
    if (!digest) {
        return std::unexpected(digest.error());
    }
    if (*digest != update.package_digest()) {
        return std::unexpected(UpdateError::package_digest_mismatch);
    }
    return VerifiedPackage(file->release(), update);
}

std::expected<void, UpdateError> verify_package(const VerifiedUpdate& update, const std::filesystem::path& path) {
    const auto package = open_verified_package(update, path);
    if (!package) {
        return std::unexpected(package.error());
    }
    return {};
}

}
