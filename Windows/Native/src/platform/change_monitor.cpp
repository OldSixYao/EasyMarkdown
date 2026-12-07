#include "platform/change_monitor.h"

namespace easymarkdown::platform {

ChangeMonitor::~ChangeMonitor() {
    close();
}

void ChangeMonitor::watch(const std::filesystem::path& directory) noexcept {
    close();
    notification_ = FindFirstChangeNotificationW(directory.c_str(), FALSE,
        FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE);
}

void ChangeMonitor::close() noexcept {
    if (notification_ != INVALID_HANDLE_VALUE) {
        FindCloseChangeNotification(notification_);
        notification_ = INVALID_HANDLE_VALUE;
    }
}

bool ChangeMonitor::check() noexcept {
    if (notification_ == INVALID_HANDLE_VALUE) {
        return true;
    }
    const DWORD status = WaitForSingleObject(notification_, 0);
    if (status == WAIT_TIMEOUT) {
        return false;
    }
    if (status != WAIT_OBJECT_0 || !FindNextChangeNotification(notification_)) {
        close();
    }
    return true;
}

} // namespace easymarkdown::platform
