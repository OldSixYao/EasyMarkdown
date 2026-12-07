#pragma once

#include "reader/local_image.h"

namespace easymarkdown::reader {

[[nodiscard]] std::optional<std::vector<std::uint8_t>> read_local_image_file(
    const std::filesystem::path& document, std::wstring_view reference, std::stop_token stop);

} // namespace easymarkdown::reader
