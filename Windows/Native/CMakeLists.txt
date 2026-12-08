cmake_minimum_required(VERSION 4.5.1)

if(NOT CMAKE_HOST_WIN32 OR NOT CMAKE_GENERATOR STREQUAL "Visual Studio 18 2026" OR
        NOT CMAKE_GENERATOR_PLATFORM STREQUAL "x64,version=10.0.28000.0")
    message(FATAL_ERROR "Configure on Windows with the windows-x64 preset.")
endif()
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_BINARY_DIR)
    message(FATAL_ERROR "Use a build directory outside the source directory.")
endif()

option(EASYMARKDOWN_LOCAL_TOOLCHAIN "Allow a locally installed Visual Studio 2026 for development" OFF)
if(NOT EASYMARKDOWN_LOCAL_TOOLCHAIN)
    if(NOT CMAKE_VERSION VERSION_EQUAL "4.5.1")
        message(FATAL_ERROR "The Windows build uses CMake 4.5.1.")
    endif()
    set(vswhere "$ENV{ProgramFiles\(x86\)}/Microsoft Visual Studio/Installer/vswhere.exe")
    execute_process(COMMAND "${vswhere}" -utf8 -latest -products Microsoft.VisualStudio.Product.BuildTools
        -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64
        -version "[18.12.12412.261,18.12.12412.262)" -property installationPath
        OUTPUT_VARIABLE vs_path OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    if(NOT vs_path)
        message(FATAL_ERROR "Visual Studio Build Tools 2026 18.12.1 is required. Use windows-x64-local for development with another installed toolchain.")
    endif()
    set(CMAKE_GENERATOR_INSTANCE "${vs_path},version=18.12.12412.261" CACHE STRING "Visual Studio instance" FORCE)
endif()

include(cmake/NativeDependencies.cmake)
project(EasyMarkdownNative LANGUAGES C CXX RC)
if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "MSVC" OR MSVC_VERSION LESS 1951 OR
        NOT CMAKE_VS_PLATFORM_NAME STREQUAL "x64")
    message(FATAL_ERROR "An x64 MSVC 14.51 or newer compiler is required.")
endif()
if(NOT EASYMARKDOWN_LOCAL_TOOLCHAIN AND
        (NOT MSVC_VERSION EQUAL 1952 OR CMAKE_CXX_COMPILER_VERSION VERSION_LESS "19.52.37029"))
    message(FATAL_ERROR "The Windows build uses MSVC 14.52.")
endif()
if(NOT CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION STREQUAL sdk_platform_version)
    message(FATAL_ERROR "Expected SDK ${sdk_platform_version}; got ${CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION}.")
endif()

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
if(MSVC_VERSION LESS 1952)
    set(CMAKE_CXX23_STANDARD_COMPILE_OPTION "-std:c++23preview")
endif()

set(version_file "${CMAKE_CURRENT_SOURCE_DIR}/../../scripts/Info.plist")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${version_file}")
file(READ "${version_file}" version_plist)
if(NOT version_plist MATCHES "<key>CFBundleShortVersionString</key>[ \t\r\n]*<string>([0-9]+)\\.([0-9]+)\\.([0-9]+)</string>")
    message(FATAL_ERROR "Missing project version in scripts/Info.plist.")
endif()
set(version_name "${CMAKE_MATCH_1}.${CMAKE_MATCH_2}.${CMAKE_MATCH_3}")
set(version_major "${CMAKE_MATCH_1}")
set(version_minor "${CMAKE_MATCH_2}")
set(version_patch "${CMAKE_MATCH_3}")
set(version_tuple "${CMAKE_MATCH_1},${CMAKE_MATCH_2},${CMAKE_MATCH_3}")
if(NOT version_plist MATCHES "<key>CFBundleVersion</key>[ \t\r\n]*<string>([0-9]+)</string>")
    message(FATAL_ERROR "Missing build number in scripts/Info.plist.")
endif()
set(build_number "${CMAKE_MATCH_1}")
set(resource_root "${CMAKE_CURRENT_SOURCE_DIR}/resources")
set(EASYMARKDOWN_WINDOWS_UPDATE_PUBLIC_KEY "" CACHE STRING "Trusted Windows release key (128 lowercase P-256 hex digits)")
if(NOT EASYMARKDOWN_WINDOWS_UPDATE_PUBLIC_KEY STREQUAL "")
    string(LENGTH "${EASYMARKDOWN_WINDOWS_UPDATE_PUBLIC_KEY}" update_key_length)
    if(NOT update_key_length EQUAL 128 OR NOT EASYMARKDOWN_WINDOWS_UPDATE_PUBLIC_KEY MATCHES "^[0-9a-f]+$")
        message(FATAL_ERROR "The Windows update public key must be 128 lowercase hexadecimal digits.")
    endif()
endif()
configure_file(resources/EasyMarkdown.rc.in EasyMarkdown.rc @ONLY)
configure_file(cmake/update_build_info.h.in generated/update_build_info.h @ONLY)

add_library(EasyMarkdownBuildOptions INTERFACE)
target_compile_definitions(EasyMarkdownBuildOptions INTERFACE
    UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX WINVER=0x0A00 _WIN32_WINNT=0x0A00
    NTDDI_VERSION=NTDDI_WIN10_VB)
target_compile_options(EasyMarkdownBuildOptions INTERFACE
    $<$<COMPILE_LANGUAGE:CXX>:/utf-8;/W4;/permissive-;/Zc:__cplusplus>)

include(cmake/Md4c.cmake)
add_library(EasyMarkdownMd4c STATIC "${md4c_native_c}" "${md4c_source}/src/entity.c")
set_target_properties(EasyMarkdownMd4c PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON)
target_include_directories(EasyMarkdownMd4c SYSTEM PUBLIC "${md4c_source}/src")
target_compile_options(EasyMarkdownMd4c PRIVATE /utf-8)

include(cmake/Lexilla.cmake)
add_library(EasyMarkdownLocalization STATIC src/platform/localization.cpp)
target_include_directories(EasyMarkdownLocalization PUBLIC src)
target_link_libraries(EasyMarkdownLocalization PRIVATE EasyMarkdownBuildOptions)

add_library(EasyMarkdownTheme STATIC
    src/platform/window_theme.cpp src/platform/window_theme_controls.cpp src/platform/menu_theme.cpp
    src/platform/task_dialog_theme.cpp src/platform/workspace_appearance.cpp src/platform/document_fonts.cpp)
target_include_directories(EasyMarkdownTheme PUBLIC src)
target_link_libraries(EasyMarkdownTheme PRIVATE EasyMarkdownBuildOptions EasyMarkdownLocalization comctl32 dwrite dwmapi uxtheme)

add_library(EasyMarkdownDocument STATIC
    src/document/code_highlight.cpp
    src/document/code_highlight_lexer.cpp
    src/document/code_highlight_configuration.cpp
    src/document/document_file.cpp
    src/document/markdown.cpp
    src/document/markdown_disclosures.cpp
    src/document/markdown_parser.cpp
    src/document/markdown_builder_html.cpp
    src/document/markdown_builder_table.cpp
    src/document/markdown_builder_disclosure.cpp
    src/document/markdown_source.cpp
    src/document/markdown_text.cpp
    src/document/markdown_html.cpp
    src/document/markdown_editing.cpp
    src/document/document_statistics.cpp
    src/document/document_formatting.cpp
    src/document/document_formatting_xml.cpp
    src/platform/document_storage.cpp)
target_include_directories(EasyMarkdownDocument PUBLIC src)
target_link_libraries(EasyMarkdownDocument PRIVATE EasyMarkdownBuildOptions EasyMarkdownLocalization
    EasyMarkdownMd4c EasyMarkdownLexilla
    bcrypt ole32 xmllite shlwapi)

add_library(EasyMarkdownWorkspace STATIC
    src/platform/draft_store.cpp
    src/platform/draft_store_io.cpp
    src/platform/file_associations.cpp
    src/platform/file_associations_registry.cpp
    src/platform/open_instance.cpp
    src/platform/open_instance_message.cpp
    src/platform/open_instance_security.cpp
    src/platform/preferences.cpp
    src/platform/reading_positions.cpp
    src/platform/recent_documents.cpp
    src/platform/update_feed.cpp
    src/platform/update_feed_crypto.cpp
    src/platform/update_transport.cpp
    src/platform/update_handoff.cpp
    src/platform/update_handoff_install.cpp
    src/platform/update_handoff_process.cpp
    src/platform/update_package.cpp
    src/platform/update_package_install.cpp)
target_include_directories(EasyMarkdownWorkspace PUBLIC src)
target_link_libraries(EasyMarkdownWorkspace PRIVATE EasyMarkdownBuildOptions EasyMarkdownLocalization
    bcrypt ole32 shell32 uuid advapi32 shlwapi winhttp)

include(cmake/WebP.cmake)
include(cmake/SvgRenderer.cmake)
target_link_libraries(EasyMarkdownWorkspace PRIVATE EasyMarkdownSvgRenderer)
include(cmake/Avif.cmake)
add_library(EasyMarkdownReader STATIC
    src/reader/markdown_reader.cpp
    src/reader/markdown_reader_paint.cpp
    src/reader/reader_preview_activity.cpp
    src/reader/reader_snapshot.cpp
    src/reader/reader_layout.cpp
    src/reader/reader_layout_table.cpp
    src/reader/reader_layout_images.cpp
    src/reader/reader_horizontal_scroll.cpp
    src/reader/reader_disclosures.cpp
    src/reader/reader_selection.cpp
    src/reader/document_link.cpp
    src/reader/reader_automation.cpp
    src/reader/reader_automation_disclosure.cpp
    src/reader/reader_accessibility.cpp
    src/reader/reader_automation_range.cpp
    src/reader/reader_automation_text.cpp
    src/reader/local_image.cpp
    src/reader/heif_image.cpp
    src/reader/raster_frame_collector.cpp
    src/reader/local_image_path.cpp
    src/reader/local_image_queue.cpp
    src/reader/image_cache_budget.cpp
    src/reader/image_actions.cpp
    src/reader/svg_image.cpp
    src/reader/svg_advanced.cpp
    src/reader/svg_image_xml.cpp
    src/reader/svg_image_attributes.cpp
    src/reader/svg_image_text.cpp
    src/reader/svg_image_css.cpp
    src/reader/gif_animation.cpp
    src/reader/gif_animation_composition.cpp
    src/reader/webp_image.cpp
    src/reader/apng_image.cpp
    src/reader/avif_image.cpp
    src/reader/remote_image.cpp
    src/reader/remote_image_data.cpp)
target_include_directories(EasyMarkdownReader PUBLIC src)
target_link_libraries(EasyMarkdownReader PUBLIC EasyMarkdownDocument PRIVATE EasyMarkdownBuildOptions EasyMarkdownLocalization
    EasyMarkdownTheme EasyMarkdownWebP EasyMarkdownSvgRenderer EasyMarkdownAvif
    d2d1 dwrite shell32 uuid windowscodecs ole32 oleaut32 uiautomationcore icu winhttp shlwapi normaliz xmllite)

include(cmake/Scintilla.cmake)
add_executable(EasyMarkdown WIN32
    src/app/application.cpp
    src/app/application_updates.cpp
    src/app/update_configuration.cpp
    src/app/software_updates.cpp
    src/app/software_updates_job.cpp
    src/app/document_tabs.cpp
    src/app/document_tabs_win32.cpp
    src/app/main.cpp
    src/app/main_window.cpp
    src/app/document_actions.cpp
    src/app/document_format_job.cpp
    src/app/view_actions.cpp
    src/app/document_outline.cpp
    src/app/search_outline.cpp
    src/app/split_workspace.cpp
    src/app/editing_toolbar.cpp
    src/app/workspace_edit_menu.cpp
    src/app/workspace_toolbar.cpp
    src/app/workspace_chrome.cpp
    src/app/settings_dialog.cpp
    src/app/settings_associations.cpp
    src/app/document_status.cpp
    src/app/draft_recovery.cpp
    src/app/external_preview.cpp
    src/app/workspace_history.cpp
    src/app/window_preferences.cpp
    src/app/window_history.cpp
    src/app/window_formatting.cpp
    src/editor/scintilla_editor.cpp
    src/editor/workspace_edit.cpp
    src/platform/dialogs.cpp
    src/platform/change_monitor.cpp
    "${CMAKE_CURRENT_BINARY_DIR}/EasyMarkdown.rc")
target_link_libraries(EasyMarkdown PRIVATE EasyMarkdownBuildOptions EasyMarkdownLocalization EasyMarkdownReader EasyMarkdownWorkspace
    EasyMarkdownScintilla EasyMarkdownTheme comctl32 ole32 shell32 uuid)
target_include_directories(EasyMarkdown PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
# The compiled resource contains the complete process manifest.
target_link_options(EasyMarkdown PRIVATE /MANIFEST:NO)

install(TARGETS EasyMarkdown RUNTIME DESTINATION .)
install(FILES "${scintilla_source}/License.txt" DESTINATION . RENAME Scintilla-LICENSE.txt)
install(FILES "${md4c_source}/LICENSE.md" DESTINATION . RENAME MD4C-LICENSE.md)
install(FILES "${webp_source}/COPYING" DESTINATION . RENAME WebP-LICENSE.txt)
install(FILES "${webp_source}/PATENTS" DESTINATION . RENAME WebP-PATENTS.txt)
install(FILES "${lexilla_source}/License.txt" DESTINATION . RENAME Lexilla-LICENSE.txt)
install(FILES src/document/document_statistics.unicode-license.txt DESTINATION . RENAME Unicode-LICENSE.txt)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/SVG-RENDERER-LICENSES.txt" DESTINATION .)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/AVIF-LICENSES.txt" DESTINATION .)

include(CTest)
if(BUILD_TESTING)
    add_executable(EasyMarkdownIsolatedDesktop tests/isolated_desktop.cpp)
    target_link_libraries(EasyMarkdownIsolatedDesktop PRIVATE EasyMarkdownBuildOptions user32)
    function(add_isolated_desktop_test test timeout executable)
        add_test(NAME "${test}" COMMAND EasyMarkdownIsolatedDesktop "${executable}" ${ARGN})
        set_tests_properties("${test}" PROPERTIES TIMEOUT "${timeout}" LABELS desktop RUN_SERIAL TRUE)
    endfunction()
    add_isolated_desktop_test(native-desktop-isolation 20 "$<TARGET_FILE:EasyMarkdownIsolatedDesktop>" --verify)

    add_executable(EasyMarkdownDocumentTests tests/document_tests.cpp)
    target_link_libraries(EasyMarkdownDocumentTests PRIVATE EasyMarkdownBuildOptions EasyMarkdownDocument)
    add_test(NAME native-document COMMAND EasyMarkdownDocumentTests)
    set_tests_properties(native-document PROPERTIES TIMEOUT 45)
    add_executable(EasyMarkdownMarkdownTests tests/markdown_tests.cpp)
    target_link_libraries(EasyMarkdownMarkdownTests PRIVATE EasyMarkdownBuildOptions EasyMarkdownDocument)
    add_test(NAME native-markdown COMMAND EasyMarkdownMarkdownTests)
    set_tests_properties(native-markdown PROPERTIES TIMEOUT 30)
    add_executable(EasyMarkdownEditingTests tests/markdown_editing_tests.cpp)
    target_link_libraries(EasyMarkdownEditingTests PRIVATE EasyMarkdownBuildOptions EasyMarkdownDocument)
    add_test(NAME native-editing COMMAND EasyMarkdownEditingTests)
    set_tests_properties(native-editing PROPERTIES TIMEOUT 20)
    add_executable(EasyMarkdownImageTests tests/local_image_tests.cpp)
    target_link_libraries(EasyMarkdownImageTests PRIVATE EasyMarkdownBuildOptions EasyMarkdownReader)
    target_compile_definitions(EasyMarkdownImageTests PRIVATE
        "EASYMARKDOWN_IMAGE_FIXTURES=L\"${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures\"")
    add_test(NAME native-images COMMAND EasyMarkdownImageTests)
    set_tests_properties(native-images PROPERTIES TIMEOUT 30)
    add_executable(EasyMarkdownSvgTests tests/svg_image_tests.cpp)
    target_link_libraries(EasyMarkdownSvgTests PRIVATE EasyMarkdownBuildOptions EasyMarkdownReader)
    add_test(NAME native-svg COMMAND EasyMarkdownSvgTests)
    set_tests_properties(native-svg PROPERTIES TIMEOUT 25)
    add_executable(EasyMarkdownGifTests tests/gif_animation_tests.cpp tests/reader_idle_tests.cpp)
    target_link_libraries(EasyMarkdownGifTests PRIVATE EasyMarkdownBuildOptions EasyMarkdownReader comctl32)
    target_compile_definitions(EasyMarkdownGifTests PRIVATE
        "EASYMARKDOWN_IMAGE_FIXTURES=L\"${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures\"")
    add_test(NAME native-gif COMMAND EasyMarkdownGifTests)
    set_tests_properties(native-gif PROPERTIES TIMEOUT 25)
    add_isolated_desktop_test(native-gif-window 25 "$<TARGET_FILE:EasyMarkdownGifTests>" --desktop)
    add_executable(EasyMarkdownRemoteImageTests tests/remote_image_tests.cpp)
    target_link_libraries(EasyMarkdownRemoteImageTests PRIVATE EasyMarkdownBuildOptions EasyMarkdownReader ws2_32)
    add_test(NAME native-remote-images COMMAND EasyMarkdownRemoteImageTests)
    set_tests_properties(native-remote-images PROPERTIES TIMEOUT 25)
    add_executable(EasyMarkdownImageActionsTests tests/image_actions_tests.cpp)
    target_link_libraries(EasyMarkdownImageActionsTests PRIVATE EasyMarkdownBuildOptions EasyMarkdownReader)
    add_test(NAME native-image-actions COMMAND EasyMarkdownImageActionsTests)
    set_tests_properties(native-image-actions PROPERTIES TIMEOUT 25)
    add_executable(EasyMarkdownFormattingTests tests/document_formatting_tests.cpp)
    target_link_libraries(EasyMarkdownFormattingTests PRIVATE EasyMarkdownBuildOptions EasyMarkdownDocument)
    add_test(NAME native-formatting COMMAND EasyMarkdownFormattingTests)
    set_tests_properties(native-formatting PROPERTIES TIMEOUT 20)
    add_executable(EasyMarkdownFormattingJobTests tests/document_format_job_tests.cpp src/app/document_format_job.cpp)
    target_link_libraries(EasyMarkdownFormattingJobTests PRIVATE EasyMarkdownBuildOptions EasyMarkdownDocument)
    add_test(NAME native-formatting-job COMMAND EasyMarkdownFormattingJobTests)
    set_tests_properties(native-formatting-job PROPERTIES TIMEOUT 20)
    add_executable(EasyMarkdownHighlightTests tests/code_highlight_tests.cpp)
    target_link_libraries(EasyMarkdownHighlightTests PRIVATE EasyMarkdownBuildOptions EasyMarkdownDocument)
    add_test(NAME native-highlight COMMAND EasyMarkdownHighlightTests)
    set_tests_properties(native-highlight PROPERTIES TIMEOUT 20)
    add_executable(EasyMarkdownWorkspaceStorageTests tests/workspace_storage_tests.cpp src/app/workspace_history.cpp)
    target_link_libraries(EasyMarkdownWorkspaceStorageTests PRIVATE EasyMarkdownBuildOptions
        EasyMarkdownWorkspace EasyMarkdownDocument)
    add_test(NAME native-workspace-storage COMMAND EasyMarkdownWorkspaceStorageTests)
    set_tests_properties(native-workspace-storage PROPERTIES TIMEOUT 25)
    add_executable(EasyMarkdownReadingPositionsTests tests/reading_positions_tests.cpp)
    target_link_libraries(EasyMarkdownReadingPositionsTests PRIVATE EasyMarkdownBuildOptions EasyMarkdownWorkspace)
    add_test(NAME native-reading-positions COMMAND EasyMarkdownReadingPositionsTests)
    set_tests_properties(native-reading-positions PROPERTIES TIMEOUT 20)
    add_executable(EasyMarkdownOpenInstanceTests tests/open_instance_tests.cpp)
    target_link_libraries(EasyMarkdownOpenInstanceTests PRIVATE EasyMarkdownBuildOptions EasyMarkdownWorkspace)
    add_test(NAME native-open-instance COMMAND EasyMarkdownOpenInstanceTests)
    set_tests_properties(native-open-instance PROPERTIES TIMEOUT 20)
    add_executable(EasyMarkdownUpdateTests tests/update_feed_tests.cpp)
    target_link_libraries(EasyMarkdownUpdateTests PRIVATE EasyMarkdownBuildOptions EasyMarkdownWorkspace)
    add_test(NAME native-update-feed COMMAND EasyMarkdownUpdateTests)
    set_tests_properties(native-update-feed PROPERTIES TIMEOUT 25)
    add_executable(EasyMarkdownUpdatePackageTests tests/update_package_tests.cpp)
    target_link_libraries(EasyMarkdownUpdatePackageTests PRIVATE EasyMarkdownBuildOptions EasyMarkdownWorkspace)
    add_test(NAME native-update-package COMMAND EasyMarkdownUpdatePackageTests)
    set_tests_properties(native-update-package PROPERTIES TIMEOUT 25)
    add_executable(EasyMarkdownUpdateTransportTests tests/update_transport_tests.cpp)
    target_link_libraries(EasyMarkdownUpdateTransportTests PRIVATE EasyMarkdownBuildOptions EasyMarkdownWorkspace)
    add_test(NAME native-update-transport COMMAND EasyMarkdownUpdateTransportTests)
    set_tests_properties(native-update-transport PROPERTIES TIMEOUT 25)
    add_executable(EasyMarkdownUpdateHandoffTests tests/update_handoff_tests.cpp)
    target_link_libraries(EasyMarkdownUpdateHandoffTests PRIVATE EasyMarkdownBuildOptions EasyMarkdownWorkspace)
    add_test(NAME native-update-handoff COMMAND EasyMarkdownUpdateHandoffTests)
    set_tests_properties(native-update-handoff PROPERTIES TIMEOUT 40)
    add_executable(EasyMarkdownSoftwareUpdatesTests tests/software_updates_tests.cpp
        src/app/software_updates.cpp src/app/software_updates_job.cpp)
    target_link_libraries(EasyMarkdownSoftwareUpdatesTests PRIVATE EasyMarkdownBuildOptions EasyMarkdownWorkspace
        EasyMarkdownLocalization EasyMarkdownTheme comctl32 oleacc oleaut32)
    add_test(NAME native-software-updates COMMAND EasyMarkdownSoftwareUpdatesTests)
    set_tests_properties(native-software-updates PROPERTIES TIMEOUT 25)
    add_isolated_desktop_test(native-software-updates-window 25 "$<TARGET_FILE:EasyMarkdownSoftwareUpdatesTests>" --desktop)
    add_executable(EasyMarkdownLocalizationTests tests/localization_tests.cpp)
    target_link_libraries(EasyMarkdownLocalizationTests PRIVATE EasyMarkdownBuildOptions EasyMarkdownLocalization)
    add_test(NAME native-localization COMMAND EasyMarkdownLocalizationTests)
    set_tests_properties(native-localization PROPERTIES TIMEOUT 15)
    add_isolated_desktop_test(native-localization-window 30 "$<TARGET_FILE:EasyMarkdownLocalizationTests>"
        "$<TARGET_FILE:EasyMarkdown>")
    add_executable(EasyMarkdownTabTests tests/document_tabs_tests.cpp src/app/document_tabs.cpp src/app/document_tabs_win32.cpp)
    target_link_libraries(EasyMarkdownTabTests PRIVATE EasyMarkdownBuildOptions EasyMarkdownLocalization EasyMarkdownTheme comctl32)
    add_test(NAME native-tab-model COMMAND EasyMarkdownTabTests)
    add_isolated_desktop_test(native-tabs 30 "$<TARGET_FILE:EasyMarkdownTabTests>" --desktop)
    add_executable(EasyMarkdownAssociationTests tests/file_associations_tests.cpp)
    target_link_libraries(EasyMarkdownAssociationTests PRIVATE EasyMarkdownBuildOptions EasyMarkdownWorkspace)
    add_test(NAME native-file-associations COMMAND EasyMarkdownAssociationTests)
    set_tests_properties(native-file-associations PROPERTIES TIMEOUT 25)
    add_executable(EasyMarkdownPreferencesTests tests/preferences_tests.cpp
        src/app/settings_dialog.cpp src/app/settings_associations.cpp)
    target_link_libraries(EasyMarkdownPreferencesTests PRIVATE EasyMarkdownBuildOptions EasyMarkdownWorkspace EasyMarkdownTheme comctl32)
    add_test(NAME native-preferences COMMAND EasyMarkdownPreferencesTests)
    set_tests_properties(native-preferences PROPERTIES TIMEOUT 20)
    add_isolated_desktop_test(native-settings-dialog 25 "$<TARGET_FILE:EasyMarkdownPreferencesTests>" --dialog)
    add_isolated_desktop_test(native-associations-dialog 25 "$<TARGET_FILE:EasyMarkdownPreferencesTests>" --associations-dialog)
    add_executable(EasyMarkdownExternalPreviewTests tests/external_preview_tests.cpp src/app/external_preview.cpp
        src/app/settings_dialog.cpp src/editor/scintilla_editor.cpp)
    target_link_libraries(EasyMarkdownExternalPreviewTests PRIVATE EasyMarkdownBuildOptions EasyMarkdownReader
        EasyMarkdownScintilla EasyMarkdownWorkspace EasyMarkdownLocalization EasyMarkdownTheme comctl32 ole32)
    add_isolated_desktop_test(native-external-preview 25 "$<TARGET_FILE:EasyMarkdownExternalPreviewTests>")
    add_executable(EasyMarkdownReaderAutomationTests tests/reader_automation_tests.cpp)
    target_link_libraries(EasyMarkdownReaderAutomationTests PRIVATE EasyMarkdownBuildOptions
        EasyMarkdownReader uiautomationcore oleaut32 ole32)
    add_isolated_desktop_test(native-reader-automation 40 "$<TARGET_FILE:EasyMarkdownReaderAutomationTests>" "$<TARGET_FILE:EasyMarkdown>")
    add_executable(EasyMarkdownReaderAutomationTextTests tests/reader_automation_text_tests.cpp)
    target_link_libraries(EasyMarkdownReaderAutomationTextTests PRIVATE EasyMarkdownBuildOptions EasyMarkdownReader)
    add_test(NAME native-reader-text COMMAND EasyMarkdownReaderAutomationTextTests)
    add_executable(EasyMarkdownEditingToolbarTests tests/editing_toolbar_tests.cpp src/app/editing_toolbar.cpp)
    target_include_directories(EasyMarkdownEditingToolbarTests PRIVATE src)
    target_link_libraries(EasyMarkdownEditingToolbarTests PRIVATE EasyMarkdownBuildOptions EasyMarkdownLocalization
        EasyMarkdownTheme comctl32 oleacc ole32 oleaut32)
    add_isolated_desktop_test(native-editing-toolbar 20 "$<TARGET_FILE:EasyMarkdownEditingToolbarTests>")
    add_executable(EasyMarkdownReaderLayoutTests tests/reader_layout_tests.cpp)
    target_link_libraries(EasyMarkdownReaderLayoutTests PRIVATE EasyMarkdownBuildOptions EasyMarkdownReader)
    add_test(NAME native-reader-layout COMMAND EasyMarkdownReaderLayoutTests)
    find_program(powershell_executable NAMES powershell.exe REQUIRED)
    add_isolated_desktop_test(native-window 90 "${powershell_executable}" -NoProfile -ExecutionPolicy Bypass
        -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/check-native-window.ps1"
        -Executable "$<TARGET_FILE:EasyMarkdown>")
    add_isolated_desktop_test(native-plain-text-appearance 30 "${powershell_executable}" -NoProfile -ExecutionPolicy Bypass
        -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/plain-text-appearance-check.ps1"
        -Executable "$<TARGET_FILE:EasyMarkdown>")
    add_isolated_desktop_test(native-navigation-window 45 "${powershell_executable}" -NoProfile -ExecutionPolicy Bypass
        -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/check-document-navigation.ps1"
        -Executable "$<TARGET_FILE:EasyMarkdown>")
    add_isolated_desktop_test(native-workspace-window 50 "${powershell_executable}" -NoProfile -ExecutionPolicy Bypass
        -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/check-workspace-history.ps1"
        -Executable "$<TARGET_FILE:EasyMarkdown>")
endif()
