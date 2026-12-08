#pragma once

namespace easymarkdown::app {

enum class WindowCommand : unsigned short {
    open = 1001,
    save,
    save_as,
    close_document,
    exit,
    toggle_edit,
    reload,
    read,
    full,
    source,
    toggle_outline,
    find,
    find_next,
    find_previous,
    request_edit,
    close_find,
    toggle_split,
    synchronize_split,
    settings,
    default_editor,
    next_tab,
    previous_tab,
    detach_tab,
    exit_all,
    find_replace,
    replace_one,
    replace_all,
    check_updates,
    about,
    external_version,
    undo,
    redo,
    cut,
    copy,
    paste,
    select_all,
    welcome,
    new_tab,
    workspace_reading,
    workspace_edit_source,
    workspace_edit_split,
};

inline constexpr unsigned short open_button_id = 201;
inline constexpr unsigned short editor_id = 202;
inline constexpr unsigned short change_notice_id = 203;
inline constexpr unsigned short reload_button_id = 204;
inline constexpr unsigned short reader_id = 205;
inline constexpr unsigned short outline_id = 206;
inline constexpr unsigned short find_input_id = 207;
inline constexpr unsigned short find_previous_id = 208;
inline constexpr unsigned short find_next_id = 209;
inline constexpr unsigned short find_count_id = 210;
inline constexpr unsigned short find_close_id = 211;
inline constexpr unsigned short split_divider_id = 213;
inline constexpr unsigned short outline_divider_id = 214;
inline constexpr unsigned short source_preview_id = 218;
inline constexpr unsigned short find_replace_id = 219;
inline constexpr unsigned short replace_input_id = 223;
inline constexpr unsigned short replace_one_id = 224;
inline constexpr unsigned short replace_all_id = 225;
inline constexpr unsigned short external_version_id = 226;
inline constexpr unsigned short external_save_as_id = 227;
inline constexpr unsigned short preview_notice_id = 228;
inline constexpr unsigned short workspace_outline_id = 229;
inline constexpr unsigned short workspace_find_id = 230;
inline constexpr unsigned short workspace_edit_id = 231;
inline constexpr unsigned short workspace_split_id = 232;
inline constexpr unsigned short workspace_sync_id = 233;
inline constexpr unsigned short workspace_save_id = 234;
inline constexpr unsigned short workspace_done_id = 235;
inline constexpr unsigned short workspace_status_id = 236;
inline constexpr unsigned short first_welcome_recent_id = 237;
inline constexpr unsigned short workspace_reading_id = 241;
inline constexpr unsigned short workspace_source_id = 242;
inline constexpr unsigned short workspace_source_edit_id = 243;
inline constexpr unsigned short outline_label_id = 244;
inline constexpr unsigned short welcome_title_id = 245;
inline constexpr unsigned short welcome_hint_id = 246;
inline constexpr unsigned short welcome_recent_label_id = 247;
inline constexpr unsigned short first_recent_id = 1180;
inline constexpr unsigned short clear_recent_id = 1193;

} // namespace easymarkdown::app
