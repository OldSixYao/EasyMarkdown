set(sdk_package_version "10.0.28000.3231")
set(sdk_platform_version "10.0.28000.0")
set(native_dependency_cache "${CMAKE_CURRENT_SOURCE_DIR}/../../.build/windows-native/dependencies")
cmake_path(NORMAL_PATH native_dependency_cache)
set(native_sdk_root "${native_dependency_cache}/sdk-${sdk_package_version}")
set(native_sdk_x64_root "${native_dependency_cache}/sdk-x64-${sdk_package_version}")
set(scintilla_archive_root "${native_dependency_cache}/scintilla-5.7.0")
set(scintilla_source "${scintilla_archive_root}/scintilla")
set(md4c_commit "7fc1815a5eeba2af7d6120a76202bf59f3b6e6e4")
set(md4c_archive_root "${native_dependency_cache}/md4c-0.6.0")
set(md4c_source "${md4c_archive_root}/md4c-${md4c_commit}")
set(lexilla_archive_root "${native_dependency_cache}/lexilla-5.6.0")
set(lexilla_source "${lexilla_archive_root}/lexilla")
set(webp_commit "4fa21912338357f89e4fd51cf2368325b59e9bd9")
set(webp_archive_root "${native_dependency_cache}/webp-1.6.0")
set(webp_source "${webp_archive_root}/libwebp-${webp_commit}")

function(restore_archive url sha256 directory member)
    set(stamp "${directory}/.archive-sha256")
    if(EXISTS "${stamp}" AND EXISTS "${directory}/${member}")
        file(READ "${stamp}" extracted_hash)
        if(extracted_hash STREQUAL sha256)
            return()
        endif()
    endif()

    if(ARGC GREATER 4)
        set(filename "${ARGV4}")
    else()
        cmake_path(GET url FILENAME filename)
    endif()
    set(archive "${native_dependency_cache}/${filename}")
    set(archive_hash "")
    if(EXISTS "${archive}")
        file(SHA256 "${archive}" archive_hash)
    endif()
    if(NOT archive_hash STREQUAL sha256)
        file(DOWNLOAD "${url}" "${archive}"
            EXPECTED_HASH "SHA256=${sha256}" TLS_VERIFY ON INACTIVITY_TIMEOUT 45 TIMEOUT 600)
    endif()
    file(MAKE_DIRECTORY "${directory}")
    file(ARCHIVE_EXTRACT INPUT "${archive}" DESTINATION "${directory}")
    if(NOT EXISTS "${directory}/${member}")
        message(FATAL_ERROR "Missing ${member} in ${filename}")
    endif()
    file(WRITE "${stamp}" "${sha256}")
endfunction()

function(restore_native_dependencies)
    file(MAKE_DIRECTORY "${native_dependency_cache}")
    file(LOCK "${native_dependency_cache}/restore.lock" GUARD FUNCTION TIMEOUT 600)
    set(nuget "https://api.nuget.org/v3-flatcontainer")
    restore_archive(
        "${nuget}/microsoft.windows.sdk.cpp/${sdk_package_version}/microsoft.windows.sdk.cpp.${sdk_package_version}.nupkg"
        "bd4d044d4ebde9841fcb89572f803ecf617f13740c433a87a5c1bab6e275fece"
        "${native_sdk_root}" "c/bin/${sdk_platform_version}/x64/rc.exe")
    restore_archive(
        "${nuget}/microsoft.windows.sdk.cpp.x64/${sdk_package_version}/microsoft.windows.sdk.cpp.x64.${sdk_package_version}.nupkg"
        "283f33573d4a2208247400dec0a62b287d7f35777b4cd039ac09500ffc12b020"
        "${native_sdk_x64_root}" "c/um/x64/kernel32.Lib")
    # Official archive for Scintilla tag rel-5-7-0 (d514f026a7346e51b8fcf94c75140b366be35a3d).
    restore_archive("https://www.scintilla.org/scintilla570.zip"
        "3c295e5d84694b35e5cb7094b78fad617fcc0287390935e381ec2b66d09bb32e"
        "${scintilla_archive_root}" "scintilla/include/Scintilla.h")
    # MD4C release v0.6.0.
    restore_archive("https://codeload.github.com/mity/md4c/tar.gz/${md4c_commit}"
        "924d9a5443b7fa44a341feb027ae7bfd5db7696278920b17474799dce06ed959"
        "${md4c_archive_root}" "md4c-${md4c_commit}/src/md4c.h" "md4c-0.6.0.tar.gz")
    restore_archive("https://www.scintilla.org/lexilla560.zip"
        "141f6b226e537205ae42ebbc847d912884aff7b6dc3a0b2b63a1225348ac2fb9"
        "${lexilla_archive_root}" "lexilla/include/Lexilla.h")
    # WebP release v1.6.0.
    restore_archive("https://codeload.github.com/webmproject/libwebp/tar.gz/${webp_commit}"
        "923f3382a47a2af185c3240c954cf004428b237bd7317413a95146d01eb4b94b"
        "${webp_archive_root}" "libwebp-${webp_commit}/src/webp/decode.h" "libwebp-1.6.0.tar.gz")
endfunction()

restore_native_dependencies()
set(ENV{CMAKE_WINDOWS_KITS_10_DIR} "${native_sdk_root}/c")
string(REPLACE "&" "&amp;" sdk_root_xml "${native_sdk_root}")
string(REPLACE "&" "&amp;" sdk_x64_root_xml "${native_sdk_x64_root}")
configure_file("${CMAKE_CURRENT_LIST_DIR}/Directory.Build.props.in" "${CMAKE_BINARY_DIR}/Directory.Build.props" @ONLY)
configure_file("${CMAKE_CURRENT_LIST_DIR}/WindowsSdk.props.in" "${CMAKE_BINARY_DIR}/WindowsSdk.props" @ONLY)
