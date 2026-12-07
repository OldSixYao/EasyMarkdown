#pragma once

#include <windows.h>
#include <commctrl.h>

namespace easymarkdown::platform {

[[nodiscard]] HRESULT show_task_dialog(const TASKDIALOGCONFIG& config, int* button = nullptr) noexcept;

} // namespace easymarkdown::platform
