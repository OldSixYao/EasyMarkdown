#pragma once

#include <cstddef>
#include <filesystem>
#include <optional>
#include <span>
#include <vector>

namespace easymarkdown::platform::instance_detail {

inline constexpr std::size_t maximum_paths = 32;
inline constexpr std::size_t maximum_message_units = 32768;

[[nodiscard]] std::optional<std::vector<wchar_t>> encode_open_message(std::span<const std::filesystem::path> paths);
[[nodiscard]] std::optional<std::vector<std::filesystem::path>> decode_open_message(std::span<const wchar_t> message);

} // namespace easymarkdown::platform::instance_detail
