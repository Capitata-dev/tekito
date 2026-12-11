# The engine, one static library per directory; each links only the
# modules below it (scripts/verify.ps1 checks the includes):
#
#   Foundation
#   Foundation <- Keys
#   Japanese/Text <- Japanese/Romaji, Japanese/Dictionary, Special
#   Japanese/Dictionary <- Japanese/Conversion <- Japanese/Slips,
# Japanese/Learning
#   Special <- English
#   English, Japanese/Slips <- Attribution
#   Attribution, Ai, Japanese/Learning <- Japanese/Composition
#   English <- Modes/Auto
#   Japanese/Composition, English <- Modes/Mix
#   the engine <- Settings
#
# Without Windows only these build.
add_subdirectory(Foundation)
add_subdirectory(Keys)
add_subdirectory(Japanese)
add_subdirectory(Special)
add_subdirectory(English)
add_subdirectory(Ai)
add_subdirectory(Attribution)
add_subdirectory(Modes)

# The engine as the input method, Settings and the tools use it.
add_library(tekito_engine INTERFACE)
target_link_libraries(tekito_engine INTERFACE tekito_japanese_composition tekito_mode_auto tekito_mode_mix)

# The user's settings and how each mode takes them.
add_subdirectory(Settings)

if(WIN32)
    add_subdirectory(UserData)
    add_subdirectory(Dictionary)
    add_subdirectory(Tsf)
endif()
