#pragma once

#include "platform/update_feed.h"

namespace easymarkdown::app {

[[nodiscard]] std::optional<platform::updates::P256PublicKey> trusted_update_key() noexcept;
[[nodiscard]] platform::updates::UpdateTarget installed_update_target() noexcept;
[[nodiscard]] std::wstring installed_version_label();

} // namespace easymarkdown::app
