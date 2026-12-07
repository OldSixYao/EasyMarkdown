#pragma once

#include "platform/update_feed.h"

namespace easymarkdown::platform::updates::detail {

using P256Signature = std::array<unsigned char, 64>;

[[nodiscard]] std::expected<void, UpdateError> verify_signature(std::string_view signed_payload,
    const P256PublicKey& trusted_key, const P256Signature& signature);

}
