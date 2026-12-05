# A module of the engine: one directory under src, one static library.
# Its includes are written from src (#include "Japanese/Text/KanaText.h"),
# and it links only the modules it stands on (DEPENDS) and system
# libraries (LIBS).
function(tekito_module name)
    cmake_parse_arguments(MODULE "" "" "SOURCES;DEPENDS;LIBS" ${ARGN})
    add_library(${name} STATIC ${MODULE_SOURCES})
    target_include_directories(${name} PUBLIC "${PROJECT_SOURCE_DIR}/src")
    target_compile_options(${name} PRIVATE ${TEKITO_WARNINGS})
    target_link_libraries(${name} PUBLIC ${MODULE_DEPENDS} ${MODULE_LIBS})
endfunction()
