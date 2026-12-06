# Keys: what each key does, apart from which key it is (Article 3). The
# presets are data (presets/*.keymap), put in at build time.
set(TEKITO_KEYMAP_PRESETS "")
foreach(preset tekito-jis tekito-us atok-jis atok-us google-jis google-us)
    set(file "${CMAKE_CURRENT_SOURCE_DIR}/presets/${preset}.keymap")
    file(READ "${file}" text)
    string(REPLACE "-" "_" symbol "${preset}")
    string(MAKE_C_IDENTIFIER "${symbol}" symbol)
    # kTekitoJis from tekito-jis.
    string(REGEX REPLACE "_([a-z])" ";\\1" parts "${symbol}")
    set(name "k")
    foreach(part ${parts})
        string(SUBSTRING "${part}" 0 1 first)
        string(SUBSTRING "${part}" 1 -1 rest)
        string(TOUPPER "${first}" first)
        string(APPEND name "${first}${rest}")
    endforeach()
    string(APPEND TEKITO_KEYMAP_PRESETS "constexpr std::string_view ${name} = R\"keymap(${text})keymap\";\n")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${file}")
endforeach()
# Written only when it changes, so nothing rebuilds for nothing.
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/KeymapPresets.inc.new" "${TEKITO_KEYMAP_PRESETS}")
configure_file("${CMAKE_CURRENT_BINARY_DIR}/KeymapPresets.inc.new" "${CMAKE_CURRENT_BINARY_DIR}/KeymapPresets.inc" COPYONLY)

tekito_module(tekito_keys
    SOURCES
        KeyChord.cpp
        Keymap.cpp
        Presets.cpp
    DEPENDS tekito_foundation
)
target_include_directories(tekito_keys PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
