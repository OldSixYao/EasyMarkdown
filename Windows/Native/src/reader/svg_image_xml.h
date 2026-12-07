#pragma once

#include "reader/svg_image_attributes.h"

#include <objidl.h>
#include <wrl/client.h>

#include <cstdint>
#include <span>
#include <stop_token>

namespace easymarkdown::reader::svg {

struct Drawing {
    Microsoft::WRL::ComPtr<IStream> markup;
    Dimensions dimensions;
};

[[nodiscard]] std::optional<Drawing> read_drawing(std::span<const std::uint8_t> bytes, std::stop_token stop);

} // namespace easymarkdown::reader::svg
