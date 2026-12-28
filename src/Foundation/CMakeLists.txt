# The ground every module stands on: UTF-8, Data Pack lookup, mapped files,
# sorted TSV tables, neural math, keyboard geometry and the input modes.
tekito_module(tekito_foundation
    SOURCES
        DataPacks.cpp
        KeyboardGeometry.cpp
        KeyboardLayoutParser.cpp
        MappedFile.cpp
        NeuralMath.cpp
        SortedTsv.cpp
)
if(WIN32)
    target_link_libraries(tekito_foundation PUBLIC advapi32 user32 userenv)
else()
    # NFKC comes from ICU here; Windows has it built in.
    target_link_libraries(tekito_foundation PUBLIC ICU::uc)
endif()
