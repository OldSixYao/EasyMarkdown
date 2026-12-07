# This is the static target from the pinned release's win32/scintilla.mak.
file(GLOB scintilla_core_sources "${scintilla_source}/src/*.cxx")
add_library(EasyMarkdownScintilla STATIC
    ${scintilla_core_sources}
    "${scintilla_source}/win32/HanjaDic.cxx"
    "${scintilla_source}/win32/ListBox.cxx"
    "${scintilla_source}/win32/PlatWin.cxx"
    "${scintilla_source}/win32/ScintillaWin.cxx"
    "${scintilla_source}/win32/SurfaceD2D.cxx"
    "${scintilla_source}/win32/SurfaceGDI.cxx")
set_target_properties(EasyMarkdownScintilla PROPERTIES CXX_STANDARD 20)
target_include_directories(EasyMarkdownScintilla SYSTEM PUBLIC "${scintilla_source}/include")
target_include_directories(EasyMarkdownScintilla PRIVATE "${scintilla_source}/src")
target_compile_options(EasyMarkdownScintilla PRIVATE /utf-8 /MP)
target_link_libraries(EasyMarkdownScintilla PRIVATE imm32 ole32 oleaut32)
