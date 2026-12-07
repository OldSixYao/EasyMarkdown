set(lexilla_support
    Accessor CharacterCategory CharacterSet DefaultLexer InList LexAccessor
    LexerBase LexerModule LexerSimple OptionSet PropSetSimple StyleContext WordList)
set(lexilla_languages
    LexBash LexCPP LexCSS LexHTML LexLua LexMarkdown LexPowerShell
    LexPython LexRuby LexRust LexSQL LexTOML)
list(TRANSFORM lexilla_support PREPEND "${lexilla_source}/lexlib/")
list(TRANSFORM lexilla_support APPEND ".cxx")
list(TRANSFORM lexilla_languages PREPEND "${lexilla_source}/lexers/")
list(TRANSFORM lexilla_languages APPEND ".cxx")

add_library(EasyMarkdownLexilla STATIC ${lexilla_support} ${lexilla_languages})
set_target_properties(EasyMarkdownLexilla PROPERTIES CXX_STANDARD 20)
target_include_directories(EasyMarkdownLexilla SYSTEM PUBLIC
    "${lexilla_source}/include" "${lexilla_source}/lexlib" "${scintilla_source}/include")
target_compile_definitions(EasyMarkdownLexilla PRIVATE _CRT_SECURE_NO_WARNINGS)
target_compile_options(EasyMarkdownLexilla PRIVATE /utf-8 /MP)
