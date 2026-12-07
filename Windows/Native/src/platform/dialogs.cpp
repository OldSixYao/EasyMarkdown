#include "platform/dialogs.h"
#include "platform/localization.h"
#include "platform/task_dialog_theme.h"
#include "platform/window_theme.h"

#include <commctrl.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <memory>
#include <string>
#include <utility>

namespace easymarkdown::platform {
namespace {

using Microsoft::WRL::ComPtr;

HRESULT show_file_dialog(HWND owner, IFileDialog& dialog, PCWSTR title, FILEOPENDIALOGOPTIONS options) {
    HRESULT result = dialog.SetOptions(options | FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR | FOS_DONTADDTORECENT);
    if (SUCCEEDED(result)) {
        result = dialog.SetTitle(tr(title));
    }
    if (SUCCEEDED(result)) {
        const COMDLG_FILTERSPEC file_types[]{
            {tr(L"Markdown 文档"), L"*.md;*.markdown;*.mdown;*.mkd"},
            {tr(L"文本文件"), L"*.txt;*.json;*.xml;*.yaml;*.yml;*.toml;*.ini;*.conf;*.cfg;*.log"},
            {tr(L"所有文件"), L"*.*"},
        };
        result = dialog.SetFileTypes(static_cast<UINT>(std::size(file_types)), file_types);
    }
    return SUCCEEDED(result) ? dialog.Show(owner) : result;
}

std::expected<std::filesystem::path, HRESULT> filesystem_path(IShellItem& item) {
    PWSTR path{};
    const auto result = item.GetDisplayName(SIGDN_FILESYSPATH, &path);
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> owned_path(path, &CoTaskMemFree);
    if (FAILED(result)) return std::unexpected(result);
    if (!path || !*path) return std::unexpected(E_UNEXPECTED);
    return std::filesystem::path(owned_path.get());
}

} // namespace

OpenFileChoices choose_open_files(HWND owner) {
    ComPtr<IFileOpenDialog> dialog;
    auto result = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&dialog));
    if (FAILED(result)) return std::unexpected(result);
    result = show_file_dialog(owner, *dialog.Get(), L"打开文件", FOS_PATHMUSTEXIST | FOS_FILEMUSTEXIST | FOS_ALLOWMULTISELECT);
    if (result == HRESULT_FROM_WIN32(ERROR_CANCELLED)) return std::vector<std::filesystem::path>{};
    if (FAILED(result)) return std::unexpected(result);

    ComPtr<IShellItemArray> items;
    if (FAILED(result = dialog->GetResults(&items))) return std::unexpected(result);
    DWORD count{};
    if (FAILED(result = items->GetCount(&count))) return std::unexpected(result);
    std::vector<std::filesystem::path> paths;
    paths.reserve(count);
    for (DWORD index = 0; index < count; ++index) {
        ComPtr<IShellItem> item;
        if (FAILED(result = items->GetItemAt(index, &item))) return std::unexpected(result);
        auto path = filesystem_path(*item.Get());
        if (!path) return std::unexpected(path.error());
        paths.push_back(std::move(*path));
    }
    return paths;
}

FileChoice choose_save_file(HWND owner, const std::filesystem::path& current) {
    ComPtr<IFileSaveDialog> dialog;
    HRESULT result = CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&dialog));
    if (FAILED(result)) {
        return std::unexpected(result);
    }
    const auto extension = current.extension().native();
    if (!extension.empty()) {
        result = dialog->SetDefaultExtension(extension.c_str() + 1);
    }
    if (SUCCEEDED(result)) {
        result = dialog->SetFileName(current.filename().c_str());
    }
    if (FAILED(result)) {
        return std::unexpected(result);
    }
    ComPtr<IShellItem> directory;
    if (SUCCEEDED(SHCreateItemFromParsingName(current.parent_path().c_str(), nullptr, IID_PPV_ARGS(&directory)))) {
        dialog->SetFolder(directory.Get());
    }
    // The application asks for replacement permission after recording the existing version.
    result = show_file_dialog(owner, *dialog.Get(), L"另存为", FOS_PATHMUSTEXIST | FOS_NOTESTFILECREATE);
    if (result == HRESULT_FROM_WIN32(ERROR_CANCELLED)) return std::nullopt;
    if (FAILED(result)) return std::unexpected(result);
    ComPtr<IShellItem> item;
    if (FAILED(result = dialog->GetResult(&item))) return std::unexpected(result);
    auto path = filesystem_path(*item.Get());
    if (!path) return std::unexpected(path.error());
    return std::move(*path);
}

SaveChoice confirm_save_changes(HWND owner, const std::filesystem::path& file) {
    constexpr int save_button = 3001;
    constexpr int discard_button = 3002;
    const TASKDIALOG_BUTTON buttons[]{
        {save_button, tr(L"保存")}, {discard_button, tr(L"不保存")}, {IDCANCEL, tr(L"取消")},
    };
    const auto name = file.filename().native();
    TASKDIALOGCONFIG config{};
    config.cbSize = sizeof(config);
    config.hwndParent = owner;
    config.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT;
    config.pszWindowTitle = tr(L"未保存的更改");
    config.pszMainIcon = TD_WARNING_ICON;
    config.pszMainInstruction = tr(L"要保存更改吗？");
    config.pszContent = name.c_str();
    config.cButtons = static_cast<UINT>(std::size(buttons));
    config.pButtons = buttons;
    config.nDefaultButton = save_button;
    int choice = IDCANCEL;
    if (FAILED(show_task_dialog(config, &choice))) {
        return SaveChoice::cancel;
    }
    switch (choice) {
    case save_button: return SaveChoice::save;
    case discard_button: return SaveChoice::discard;
    default: return SaveChoice::cancel;
    }
}

bool confirm_replace(HWND owner, const std::filesystem::path& file) {
    const std::wstring message = tr(L"要替换以下文件吗？\n\n") + file.native();
    return show_message_box(owner, message.c_str(), tr(L"替换文件"), MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) == IDYES;
}

bool confirm_reload(HWND owner) {
    return show_message_box(owner, tr(L"重新加载会丢弃当前未保存的更改。要继续吗？"), tr(L"重新加载"),
        MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) == IDYES;
}

bool confirm_external_reload(HWND owner, const std::filesystem::path& file, bool modified) {
    const auto name = file.filename().native();
    const auto message = tr_format(L"文档「{0}」已在其他位置修改，是否更新为最新内容？", {name});
    const TASKDIALOG_BUTTON buttons[]{{IDYES, tr(L"确定")}, {IDNO, tr(L"否")}};
    TASKDIALOGCONFIG config{};
    config.cbSize = sizeof(config);
    config.hwndParent = owner;
    config.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW | TDF_SIZE_TO_CONTENT;
    config.pszWindowTitle = tr(L"重新加载");
    config.pszMainInstruction = message.c_str();
    config.pszContent = modified ? tr(L"更新将放弃当前尚未保存的修改。") : nullptr;
    config.pszMainIcon = modified ? TD_WARNING_ICON : TD_INFORMATION_ICON;
    config.cButtons = static_cast<UINT>(std::size(buttons));
    config.pButtons = buttons;
    config.nDefaultButton = IDNO;
    int choice = IDCANCEL;
    return SUCCEEDED(show_task_dialog(config, &choice)) && choice == IDYES;
}

void show_error(HWND owner, const wchar_t* title, const wchar_t* message) noexcept {
    show_message_box(owner, tr(message), tr(title), MB_OK | MB_ICONERROR);
}

void show_recovery(HWND owner, std::wstring_view message, const std::filesystem::path& backup) {
    std::wstring detail{tr(message)};
    detail.append(L"\n\n").append(backup.native());
    show_message_box(owner, detail.c_str(), tr(L"保留的文件备份"), MB_OK | MB_ICONWARNING);
}

} // namespace easymarkdown::platform
