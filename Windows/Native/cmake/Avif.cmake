set(dav1d_version "1.5.5")
set(avif_source "${native_dependency_cache}/libavif-1.4.2")
set(avif_commit "c5240fc79fe5c2407e10afd35f5505ef6333ea49")
set(avif_manifest "${CMAKE_CURRENT_LIST_DIR}/libavif-1.4.2-sources.txt")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${avif_manifest}")

function(restore_avif_sources result)
    file(LOCK "${native_dependency_cache}/restore.lock" GUARD FUNCTION TIMEOUT 600)
    restore_archive("https://downloads.videolan.org/pub/videolan/dav1d/${dav1d_version}/dav1d-${dav1d_version}.tar.xz"
        "ca96b1d0ba3f01f55de7231d775892b64994ba061aaeeaaa4f662a390b3abf9e"
        "${native_dependency_cache}/dav1d-archive-${dav1d_version}"
        "dav1d-${dav1d_version}/include/dav1d/dav1d.h")

    file(STRINGS "${avif_manifest}" inventory)
    set(sources "")
    foreach(entry IN LISTS inventory)
        if(NOT entry MATCHES "^([0-9a-f]+) (LICENSE|include/avif/[a-z_]+[.]h|src/[a-z0-9_]+[.]c|third_party/libyuv/[a-zA-Z0-9_/]+([.][ch])?)$")
            message(FATAL_ERROR "Malformed AVIF source inventory entry: ${entry}")
        endif()
        set(digest "${CMAKE_MATCH_1}")
        set(relative "${CMAKE_MATCH_2}")
        set(target "${avif_source}/${relative}")
        set(current "")
        if(EXISTS "${target}")
            file(SHA256 "${target}" current)
        endif()
        if(NOT current STREQUAL digest)
            cmake_path(GET target PARENT_PATH directory)
            file(MAKE_DIRECTORY "${directory}")
            file(DOWNLOAD "https://raw.githubusercontent.com/AOMediaCodec/libavif/${avif_commit}/${relative}"
                "${target}" EXPECTED_HASH "SHA256=${digest}" TLS_VERIFY ON INACTIVITY_TIMEOUT 15 TIMEOUT 180)
        endif()
        if(relative MATCHES "[.]c$")
            list(APPEND sources "${target}")
        endif()
    endforeach()
    set(${result} "${sources}" PARENT_SCOPE)
endfunction()

restore_avif_sources(avif_sources)
set(dav1d_source "${native_dependency_cache}/dav1d-archive-${dav1d_version}/dav1d-${dav1d_version}")
set(dav1d_generated "${CMAKE_CURRENT_BINARY_DIR}/dav1d")
configure_file("${CMAKE_CURRENT_LIST_DIR}/Dav1dConfig.h.in" "${dav1d_generated}/config.h" @ONLY)
file(CONFIGURE OUTPUT "${dav1d_generated}/vcs_version.h" CONTENT "#define DAV1D_VERSION \"${dav1d_version}\"\n")

# The portable decoder sources and the two bit-depth object groups come from dav1d's src/meson.build.
set(dav1d_sources cdf.c cpu.c ctx.c data.c decode.c dequant_tables.c getbits.c intra_edge.c
    itx_1d.c lf_mask.c lib.c log.c mem.c msac.c obu.c pal.c picture.c qm.c ref.c refmvs.c
    scan.c tables.c thread_task.c warpmv.c wedge.c win32/thread.c)
set(dav1d_bitdepth_sources cdef_apply_tmpl.c cdef_tmpl.c fg_apply_tmpl.c filmgrain_tmpl.c ipred_prepare_tmpl.c
    ipred_tmpl.c itx_tmpl.c lf_apply_tmpl.c loopfilter_tmpl.c looprestoration_tmpl.c lr_apply_tmpl.c
    mc_tmpl.c recon_tmpl.c)
list(TRANSFORM dav1d_sources PREPEND "${dav1d_source}/src/")
list(TRANSFORM dav1d_bitdepth_sources PREPEND "${dav1d_source}/src/")

function(configure_dav1d target)
    target_include_directories(${target} PRIVATE "${dav1d_generated}" "${dav1d_source}"
        "${dav1d_source}/include" "${dav1d_source}/include/dav1d" "${dav1d_source}/include/compat/msvc")
    target_compile_options(${target} PRIVATE /utf-8 /Gy)
    set_target_properties(${target} PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON)
endfunction()

foreach(depth IN ITEMS 8 16)
    set(target "EasyMarkdownDav1d${depth}")
    add_library(${target} OBJECT ${dav1d_bitdepth_sources})
    configure_dav1d(${target})
    target_compile_definitions(${target} PRIVATE "BITDEPTH=${depth}")
endforeach()
add_library(EasyMarkdownDav1d STATIC ${dav1d_sources} $<TARGET_OBJECTS:EasyMarkdownDav1d8> $<TARGET_OBJECTS:EasyMarkdownDav1d16>)
configure_dav1d(EasyMarkdownDav1d)
target_include_directories(EasyMarkdownDav1d SYSTEM INTERFACE "${dav1d_source}/include")

add_library(EasyMarkdownAvif STATIC ${avif_sources})
target_include_directories(EasyMarkdownAvif SYSTEM PUBLIC "${avif_source}/include")
target_include_directories(EasyMarkdownAvif SYSTEM PRIVATE "${avif_source}/third_party/libyuv/include")
target_compile_definitions(EasyMarkdownAvif PRIVATE AVIF_CODEC_DAV1D=1 _CRT_SECURE_NO_WARNINGS)
target_compile_options(EasyMarkdownAvif PRIVATE /utf-8 /Gy)
set_target_properties(EasyMarkdownAvif PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON)
target_link_libraries(EasyMarkdownAvif PRIVATE EasyMarkdownDav1d)

file(READ "${avif_source}/LICENSE" avif_notice)
file(READ "${avif_source}/third_party/libyuv/AUTHORS" libyuv_authors)
file(READ "${dav1d_source}/COPYING" dav1d_notice)
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/AVIF-LICENSES.txt"
    CONTENT "libavif 1.4.2\n${avif_notice}\nBundled libyuv authors\n${libyuv_authors}\ndav1d ${dav1d_version}\n${dav1d_notice}" @ONLY NEWLINE_STYLE LF)
