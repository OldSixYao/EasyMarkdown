#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <stop_token>
#include <string_view>
#include <vector>

namespace easymarkdown::reader {

inline constexpr std::size_t maximum_remote_image_bytes = 64 * 1024 * 1024;
inline constexpr std::size_t maximum_inline_image_url_bytes = 2 * 1024 * 1024;

[[nodiscard]] bool is_remote_image_reference(std::wstring_view reference) noexcept;
[[nodiscard]] bool is_data_image_reference(std::wstring_view reference) noexcept;

// Call on the image worker after the user enables remote images. The returned bytes
// still require validation and decoding by the raster image loader.
[[nodiscard]] std::optional<std::vector<std::uint8_t>> download_remote_image(
    std::wstring_view reference, std::stop_token stop = {});
[[nodiscard]] std::optional<std::vector<std::uint8_t>> decode_data_image(std::wstring_view reference);

} // namespace easymarkdown::reader
