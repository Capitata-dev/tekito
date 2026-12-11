# The input method: the TSF text service, the candidate window and the
# taskbar mode menu.

set(TEKITO_TSF_OUTPUT_NAME "Tekito.Tsf" CACHE STRING "File name of the input method DLL")

add_library(Tekito.Tsf SHARED
    CandidateListElement.cpp
    CandidateWindow.cpp
    CatSounds.cpp
    ClassFactory.cpp
    DisplayAttributes.cpp
    DllMain.cpp
    EditSession.cpp
    JapaneseKeyPress.cpp
    ModeLangBarItem.cpp
    ModeMenu.cpp
    Registration.cpp
    TekitoGuids.cpp
    TextService.cpp
    TextServiceCandidates.cpp
    TextServiceComposition.cpp
    TextServiceEnglish.cpp
    TextServiceJapanese.cpp
    TextServiceKeys.cpp
    TextServiceModes.cpp
    Tekito.Tsf.def
    "${PROJECT_SOURCE_DIR}/assets/tekito_tsf.rc"
)
target_include_directories(Tekito.Tsf PRIVATE "${PROJECT_SOURCE_DIR}/src" "${PROJECT_SOURCE_DIR}")
target_compile_definitions(Tekito.Tsf PRIVATE ${TEKITO_WINDOWS_DEFINES})
# A DLL named like Tekito.Tsf.Trace writes its diagnostic log without the
# TEKITO_TSF_TRACE environment variable, which hosts rarely pass through.
if(TEKITO_TSF_OUTPUT_NAME MATCHES "(^|\.)Trace[0-9]*$")
    target_compile_definitions(Tekito.Tsf PRIVATE TEKITO_TSF_TRACE_DEFAULT=1)
endif()
target_compile_options(Tekito.Tsf PRIVATE ${TEKITO_WARNINGS})
target_link_libraries(Tekito.Tsf PRIVATE
    tekito_engine tekito_userdata
    ole32 oleaut32 advapi32 user32 gdi32 uuid winmm
    ${TEKITO_CANDIDATE_WINDOW_LIBS} delayimp
)
# Beside TEKITO.exe, where the scripts and the installer take it from.
set_target_properties(Tekito.Tsf PROPERTIES
    OUTPUT_NAME "${TEKITO_TSF_OUTPUT_NAME}"
    RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}")
# Load the rendering stack only once a candidate list is first shown, and
# the
# sound library only once Cat plays.
target_link_options(Tekito.Tsf PRIVATE /DELAYLOAD:d3d11.dll /DELAYLOAD:CoreMessaging.dll /DELAYLOAD:winmm.dll)
