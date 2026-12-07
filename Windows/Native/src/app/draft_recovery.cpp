#include "app/draft_recovery.h"
#include "platform/localization.h"
#include "platform/task_dialog_theme.h"

#include <commctrl.h>

#include <iterator>

namespace easymarkdown::app {

DraftRecoveryChoice prompt_draft_recovery(HWND owner, const std::filesystem::path& path, const DraftRecovery& recovery) {
    const TASKDIALOG_BUTTON buttons[]{
        {restore_draft_button_id, platform::tr(L"恢复草稿")},
        {discard_draft_button_id, platform::tr(L"丢弃草稿")},
        {IDCANCEL, platform::tr(L"稍后")},
    };
    auto content = path.filename().native();
    if (recovery.disk_state == RecoveryDiskState::changed) {
        content.append(platform::tr(L"\n磁盘文件已更改。可恢复草稿后另存为。"));
    } else if (recovery.disk_state == RecoveryDiskState::missing) {
        content.append(platform::tr(L"\n磁盘文件已被移动或删除。可恢复草稿后另存为。"));
    }

    TASKDIALOGCONFIG config{};
    config.cbSize = sizeof(config);
    config.hwndParent = owner;
    config.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT;
    config.pszWindowTitle = platform::tr(L"恢复草稿");
    config.pszMainIcon = TD_INFORMATION_ICON;
    config.pszMainInstruction = platform::tr(L"发现未保存的草稿");
    config.pszContent = content.c_str();
    config.cButtons = static_cast<UINT>(std::size(buttons));
    config.pButtons = buttons;
    config.nDefaultButton = restore_draft_button_id;
    int choice = IDCANCEL;
    if (FAILED(platform::show_task_dialog(config, &choice))) {
        return DraftRecoveryChoice::later;
    }
    switch (choice) {
    case restore_draft_button_id: return DraftRecoveryChoice::restore;
    case discard_draft_button_id: return DraftRecoveryChoice::discard;
    default: return DraftRecoveryChoice::later;
    }
}

} // namespace easymarkdown::app
