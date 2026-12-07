#pragma once

#include "document/document_file.h"

#include <functional>

namespace easymarkdown::platform {

struct DocumentBytes {
    std::string bytes;
    document::FileVersion version;
};

[[nodiscard]] std::expected<DocumentBytes, document::FileError> read_document_bytes(
    const std::filesystem::path& path);
[[nodiscard]] std::expected<std::optional<document::FileVersion>, document::FileError> read_document_version(
    const std::filesystem::path& path);

// The optional observer lets the tests change another file precisely at the install boundary.
[[nodiscard]] std::expected<document::SaveResult, document::FileError> save_document_bytes(
    const std::filesystem::path& path, std::string_view bytes,
    std::optional<document::FileVersion> expected_version, const std::function<void()>& before_install = {});

[[nodiscard]] bool remove_verified_backup(const std::filesystem::path& path,
    const document::FileVersion& expected_version);

}
