include("${CMAKE_CURRENT_LIST_DIR}/SvgRendererNotices.cmake")

set(svg_rust_version "1.96.0")
set(svg_rust_target "x86_64-pc-windows-msvc")
set(svg_rust_dist "https://static.rust-lang.org/dist/2026-05-28")
set(svg_rust_directory "${native_dependency_cache}/rust-${svg_rust_version}")
set(svg_rust_suffix "${svg_rust_version}-${svg_rust_target}")
set(svg_std_package "${svg_rust_directory}/std/rust-std-${svg_rust_suffix}")

function(restore_svg_rust)
    file(MAKE_DIRECTORY "${svg_rust_directory}")
    file(LOCK "${svg_rust_directory}/restore.lock" GUARD FUNCTION TIMEOUT 600)
    set(std_sha256 "48b22b9237d5d43cbec4f7076e816a4d0b1b682932dfa82afd2573434d43fc53")
    # Official x64 MSVC artifacts pinned to the Rust release manifest.
    restore_archive("${svg_rust_dist}/rustc-${svg_rust_suffix}.tar.xz?easymarkdown=1.96.0"
        "cfba935dbd6d0deaf0a02339f9b6c0573b30f41697919ba7532b60ef2e6306b4"
        "${svg_rust_directory}/compiler" "rustc-${svg_rust_suffix}/rustc/bin/rustc.exe" "rustc-${svg_rust_suffix}.tar.xz")
    restore_archive("${svg_rust_dist}/cargo-${svg_rust_suffix}.tar.xz?easymarkdown=1.96.0"
        "a1ba24b0a35d1c3ce86dd24cf8633ad0d0b0eb1e5eaa1d01644417dea28351ee"
        "${svg_rust_directory}/cargo" "cargo-${svg_rust_suffix}/cargo/bin/cargo.exe" "cargo-${svg_rust_suffix}.tar.xz")
    restore_archive("${svg_rust_dist}/rust-std-${svg_rust_suffix}.tar.xz?easymarkdown=1.96.0" "${std_sha256}"
        "${svg_rust_directory}/std" "rust-std-${svg_rust_suffix}/COPYRIGHT" "rust-std-${svg_rust_suffix}.tar.xz")
    set(std_lib "${svg_std_package}/rust-std-${svg_rust_target}/lib/rustlib/${svg_rust_target}/lib")
    set(sysroot "${svg_rust_directory}/compiler/rustc-${svg_rust_suffix}/rustc/lib/rustlib/${svg_rust_target}")
    if(NOT EXISTS "${sysroot}/lib/.std-${std_sha256}")
        file(COPY "${std_lib}" DESTINATION "${sysroot}")
        file(WRITE "${sysroot}/lib/.std-${std_sha256}" "${std_sha256}")
    endif()
endfunction()

restore_svg_rust()
set(svg_rustc "${svg_rust_directory}/compiler/rustc-${svg_rust_suffix}/rustc/bin/rustc.exe")
set(svg_cargo "${svg_rust_directory}/cargo/cargo-${svg_rust_suffix}/cargo/bin/cargo.exe")
set(svg_crate "${CMAKE_CURRENT_SOURCE_DIR}/svg-renderer")
set(svg_manifest "${svg_crate}/Cargo.toml")
set(svg_usvg_root "${native_dependency_cache}/usvg-cascade")
set(svg_usvg_parser_dir "${svg_usvg_root}/usvg-0.50.0/src/parser")
set(svg_usvg_parser "${svg_usvg_parser_dir}/svgtree/parse.rs")
set(svg_usvg_entry "${svg_usvg_parser_dir}/mod.rs")
set(svg_usvg_converter "${svg_usvg_parser_dir}/converter.rs")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${svg_manifest}" "${svg_crate}/Cargo.lock")

cmake_path(GET CMAKE_CXX_COMPILER PARENT_PATH svg_msvc_bin)
cmake_path(SET svg_msvc_root NORMALIZE "${svg_msvc_bin}/../../..")
set(svg_rust_env "${CMAKE_COMMAND}" -E env --unset=RUSTFLAGS --unset=CARGO_ENCODED_RUSTFLAGS --unset=RUSTC_WRAPPER
    "CARGO_HOME=${svg_rust_directory}/registry"
    "CARGO_TARGET_DIR=${CMAKE_BINARY_DIR}/svg-renderer"
    "RUSTC=${svg_rustc}"
    "CARGO_TARGET_X86_64_PC_WINDOWS_MSVC_LINKER=${svg_msvc_bin}/link.exe"
    "CARGO_TARGET_X86_64_PC_WINDOWS_MSVC_RUSTFLAGS=-C target-feature=+crt-static"
    "LIB=${svg_msvc_root}/lib/x64\;${native_sdk_x64_root}/c/um/x64\;${native_sdk_x64_root}/c/ucrt/x64")

function(restore_usvg_cascade)
    # Apply the author-origin cascade fix to a separate, verified source tree.
    restore_archive("https://static.crates.io/crates/usvg/usvg-0.50.0.crate"
        "bdb896f04730b97805bbc3191fc57e4bf03face0f14577dd42e783c4d8c98802"
        "${svg_usvg_root}" "usvg-0.50.0/src/parser/svgtree/parse.rs")
    set(expected "c819ccface60a0a6089083971a96d39e5abcb03cb9ef211577c227f76951392e")
    file(READ "${svg_usvg_parser}" source)
    string(REPLACE "\r\n" "\n" source "${source}")
    string(SHA256 hash "${source}")
    if(hash STREQUAL expected)
        return()
    endif()
    if(NOT hash STREQUAL "ad49cf3199637b91868359fef72d89430efe03e9d3940946f4218dfbf55bc5ea")
        message(FATAL_ERROR "Unexpected usvg parser source in ${svg_usvg_parser}.")
    endif()
    string(FIND "${source}" "                // See https://developer.mozilla.org/en-US/docs/Web/CSS/important" begin)
    string(FIND "${source}" "                if has_precedence {" end)
    string(SUBSTRING "${source}" 0 ${begin} left)
    string(SUBSTRING "${source}" ${end} -1 right)
    set(cascade [=[                // These declarations share the author origin. Importance wins first,
                // then the specificity and source order supplied by the caller.
                let has_precedence = important || !doc.attrs[existing_idx].important;

]=])
    set(patched "${left}${cascade}${right}")
    string(SHA256 hash "${patched}")
    if(NOT hash STREQUAL expected)
        message(FATAL_ERROR "Unexpected usvg cascade patch result.")
    endif()
    file(WRITE "${svg_usvg_parser}" "${patched}")
endfunction()

function(patch_usvg_source path original_hash patched_hash before after)
    file(READ "${path}" source)
    string(REPLACE "\r\n" "\n" source "${source}")
    string(SHA256 hash "${source}")
    if(hash STREQUAL patched_hash)
        return()
    endif()
    if(NOT hash STREQUAL original_hash)
        message(FATAL_ERROR "Unexpected usvg source in ${path}.")
    endif()
    string(REPLACE "${before}" "${after}" patched "${source}")
    string(SHA256 hash "${patched}")
    if(NOT hash STREQUAL patched_hash)
        message(FATAL_ERROR "Unexpected usvg patch result in ${path}.")
    endif()
    file(WRITE "${path}" "${patched}")
endfunction()

function(restore_usvg_viewport)
    patch_usvg_source("${svg_usvg_entry}"
        "3e220e75e3cacadd8b0965254d5167f3c741a484ee5bccc4daa424845f618369"
        "d8964aace282cde535e8953c41ae11b97a4c539125129125401ead3684dc13f7"
        [=[    pub fn from_xmltree(doc: &roxmltree::Document, opt: &Options) -> Result<Self, Error> {
        let doc = svgtree::Document::parse_tree(doc, opt.style_sheet.as_deref(), opt.max_depth)?;
        self::converter::convert_doc(&doc, opt)
    }]=]
        [=[    pub fn from_xmltree(doc: &roxmltree::Document, opt: &Options) -> Result<Self, Error> {
        Self::from_xmltree_with_viewport(doc, opt, None)
    }

    /// Parses an SVG with an optional root viewport, preserving its XML attributes.
    pub fn from_xmltree_with_viewport(
        doc: &roxmltree::Document,
        opt: &Options,
        viewport: Option<crate::Size>,
    ) -> Result<Self, Error> {
        let doc = svgtree::Document::parse_tree(doc, opt.style_sheet.as_deref(), opt.max_depth)?;
        self::converter::convert_doc_with_viewport(&doc, opt, viewport)
    }]=])
    patch_usvg_source("${svg_usvg_converter}"
        "753831a7699924084adfd6c7a822d87ac81354c27efd873f444f17cd3629706c"
        "07febbd46eacd6475a31b4e54af29b4ec263b658be61181b469c76c6dd787da1"
        [=[pub(crate) fn convert_doc(svg_doc: &svgtree::Document, opt: &Options) -> Result<Tree, Error> {
    let svg = svg_doc.root_element();
    let (size, restore_viewbox) = resolve_svg_size(&svg, opt);]=]
        [=[pub(crate) fn convert_doc(svg_doc: &svgtree::Document, opt: &Options) -> Result<Tree, Error> {
    convert_doc_with_viewport(svg_doc, opt, None)
}

pub(crate) fn convert_doc_with_viewport(
    svg_doc: &svgtree::Document,
    opt: &Options,
    viewport: Option<Size>,
) -> Result<Tree, Error> {
    let svg = svg_doc.root_element();
    let (size, restore_viewbox) = match viewport {
        Some(size) => (Ok(size), false),
        None => resolve_svg_size(&svg, opt),
    };]=])
endfunction()

function(restore_svg_crates)
    file(LOCK "${svg_rust_directory}/crates.lock" GUARD FUNCTION TIMEOUT 600)
    restore_usvg_cascade()
    restore_usvg_viewport()
    execute_process(COMMAND ${svg_rust_env} "${svg_cargo}" fetch --locked --offline --target "${svg_rust_target}"
        --manifest-path "${svg_manifest}" RESULT_VARIABLE present ERROR_QUIET)
    if(NOT present EQUAL 0)
        execute_process(COMMAND ${svg_rust_env} "${svg_cargo}" fetch --locked --target "${svg_rust_target}"
            --manifest-path "${svg_manifest}" COMMAND_ERROR_IS_FATAL ANY)
    endif()
    execute_process(COMMAND ${svg_rust_env} "${svg_cargo}" metadata --locked --offline --format-version 1
        --filter-platform "${svg_rust_target}" --manifest-path "${svg_manifest}" OUTPUT_VARIABLE metadata
        COMMAND_ERROR_IS_FATAL ANY)
    write_svg_notices("${metadata}" "${svg_std_package}" "${CMAKE_BINARY_DIR}/SVG-RENDERER-LICENSES.txt")
endfunction()

restore_svg_crates()
set(svg_static_library "${CMAKE_BINARY_DIR}/svg-renderer/${svg_rust_target}/release/easymarkdown_svg.lib")
add_custom_command(OUTPUT "${svg_static_library}"
    COMMAND ${svg_rust_env} "${svg_cargo}" build --lib --release --locked --offline --jobs 1
        --target "${svg_rust_target}" --manifest-path "${svg_manifest}"
    DEPENDS "${svg_manifest}" "${svg_crate}/Cargo.lock" "${svg_crate}/src/lib.rs" "${svg_crate}/src/input.rs"
        "${svg_crate}/src/budget.rs" "${svg_crate}/src/raster.rs" "${svg_crate}/src/heif.rs" "${svg_crate}/src/timeline.rs" "${svg_crate}/src/motion.rs"
        "${svg_crate}/src/css_animation.rs" "${svg_crate}/src/css_media.rs" "${svg_crate}/src/css_media_viewport.rs"
        "${svg_crate}/src/css_timing.rs" "${svg_crate}/src/svg_viewport.rs"
        "${svg_crate}/src/values.rs" "${svg_crate}/src/shape.rs"
        "${svg_crate}/src/filter_values.rs"
        "${svg_crate}/src/timing.rs" "${svg_crate}/src/svg_timing.rs" "${svg_crate}/src/easing.rs" "${svg_crate}/src/raster_animation.rs"
        "${svg_crate}/src/zip_inflate.rs"
        "${svg_usvg_parser}" "${svg_usvg_entry}" "${svg_usvg_converter}" "${CMAKE_CURRENT_LIST_FILE}"
    WORKING_DIRECTORY "${svg_crate}"
    COMMENT "Building the offline SVG renderer"
    VERBATIM)
add_custom_target(EasyMarkdownSvgBuild DEPENDS "${svg_static_library}")
add_library(EasyMarkdownSvgRenderer STATIC IMPORTED GLOBAL)
add_dependencies(EasyMarkdownSvgRenderer EasyMarkdownSvgBuild)
set_target_properties(EasyMarkdownSvgRenderer PROPERTIES IMPORTED_LOCATION "${svg_static_library}")
target_link_libraries(EasyMarkdownSvgRenderer INTERFACE bcrypt ntdll userenv ws2_32)

add_custom_target(EasyMarkdownSvgUnit
    COMMAND ${svg_rust_env} "${svg_cargo}" test --lib --locked --offline --jobs 1
        --target "${svg_rust_target}" --manifest-path "${svg_manifest}"
    WORKING_DIRECTORY "${svg_crate}"
    VERBATIM)
