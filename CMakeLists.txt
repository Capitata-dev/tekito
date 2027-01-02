cmake_minimum_required(VERSION 3.24)
project(TEKITO VERSION 1.3.4 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# The input method DLL is loaded into every app that takes text; link the
# C++ runtime statically so it never depends on the app's runtime.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

option(TEKITO_BUILD_TESTS "Build the unit tests" ON)
option(TEKITO_BUILD_BENCHMARKS "Build the engine latency benchmark" OFF)
option(TEKITO_BUILD_EVAL "Build the offline accuracy evaluation" OFF)
option(TEKITO_BUILD_AI "Build TekitoAI.exe, which runs the optional AI models (ONNX Runtime, Windows ML)" ON)

include(cmake/TekitoModule.cmake)

if(WIN32)
    set(TEKITO_WARNINGS /W4 /permissive- /EHsc /utf-8)
    set(TEKITO_WINDOWS_DEFINES UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
    # The candidate window renders with Windows.UI.Composition (C++/WinRT
    # from the Windows SDK) on Direct3D 11 / Direct2D surfaces.
    set(TEKITO_CANDIDATE_WINDOW_LIBS d2d1 dwrite dwmapi d3d11 runtimeobject CoreMessaging)
else()
    # NFKC comes from ICU here (libicu-dev); Windows has it built in.
    find_package(ICU REQUIRED COMPONENTS uc)
    set(TEKITO_WARNINGS -Wall -Wextra)
endif()

# The engine, and on Windows the user data, dictionary and input method:
# each directory under src is a module with its own CMakeLists.txt.
add_subdirectory(src)

# Without Windows only the engine, its tests and the evaluations build.
if(NOT WIN32)
    include(cmake/NonWindows.cmake)
    return()
endif()

# ---------------------------------------------------------------------------
# TEKITO.exe: the Settings window

add_executable(TEKITO WIN32
    apps/tekito/main.cpp
    apps/tekito-settings/main.cpp
    apps/tekito-settings/SettingsApp.cpp
    apps/tekito-settings/SettingsState.cpp
    apps/tekito-settings/SettingsRequests.cpp
    apps/tekito-settings/SettingsWords.cpp
    apps/tekito-settings/SettingsKeys.cpp
    apps/tekito-settings/SettingsKeyboardLayout.cpp
    apps/tekito-settings/SettingsDownloads.cpp
    apps/tekito-settings/SettingsFiles.cpp
    apps/tekito-settings/Companion.cpp
    apps/tekito-settings/CompanionBubble.cpp
    apps/tekito-settings/CompanionLookup.cpp
    apps/tekito-settings/QuickRegister.cpp
    assets/tekito_app.rc
)
target_include_directories(TEKITO PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} src third_party/webview2/include)
target_compile_definitions(TEKITO PRIVATE ${TEKITO_WINDOWS_DEFINES})
target_compile_options(TEKITO PRIVATE /utf-8)
target_compile_definitions(TEKITO PRIVATE TEKITO_VERSION_STRING="${PROJECT_VERSION}")
target_link_libraries(TEKITO PRIVATE
    tekito_userdata tekito_dictionary
    user32 gdi32 comctl32 comdlg32 shell32 advapi32 urlmon dxgi d2d1 dwrite ole32
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/webview2/lib/x64/WebView2LoaderStatic.lib"
)
# The page itself is built by `npm run build` in apps/tekito-settings/ui;
# the copy beside TEKITO.exe is made afresh, with no file left from before.
add_custom_command(TARGET TEKITO POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E remove_directory "$<TARGET_FILE_DIR:TEKITO>/settings-ui"
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/apps/tekito-settings/ui/dist"
        "$<TARGET_FILE_DIR:TEKITO>/settings-ui"
)

# ---------------------------------------------------------------------------
# TekitoAI.exe: runs the optional AI models for the input method
# (apps/tekito-ai) with ONNX Runtime as Windows ML ships it. The Windows ML
# NuGet package is fetched at a fixed version (only its C/C++ APIs are
# used: no Windows App SDK runtime); its DLLs go next to TekitoAI.exe.

if(TEKITO_BUILD_AI)
    include(FetchContent)
    set(TEKITO_WINML_VERSION "2.5.96")
    FetchContent_Declare(winml
        URL https://api.nuget.org/v3-flatcontainer/microsoft.windows.ai.machinelearning/${TEKITO_WINML_VERSION}/microsoft.windows.ai.machinelearning.${TEKITO_WINML_VERSION}.nupkg
        URL_HASH SHA256=35d6e84feb4142e8cecaf36704fa3ab0fc8251d892850fb80e8341f7d09653a3
        DOWNLOAD_NAME winml.zip
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    FetchContent_MakeAvailable(winml)
    find_package(microsoft.windows.ai.machinelearning CONFIG REQUIRED PATHS "${winml_SOURCE_DIR}/build/cmake" NO_DEFAULT_PATH)

    add_executable(TekitoAI apps/tekito-ai/main.cpp apps/tekito-ai/ByteBpe.cpp)
    target_compile_definitions(TekitoAI PRIVATE ${TEKITO_WINDOWS_DEFINES})
    target_compile_options(TekitoAI PRIVATE ${TEKITO_WARNINGS})
    target_link_libraries(TekitoAI PRIVATE tekito_ai_judge WindowsML::Api WindowsML::OnnxRuntime icu dxgi delayimp)
    # The processor's runtime pack has no Windows ML: its DLL is loaded only
    # when it is there, and DirectML is looked up in ONNX Runtime.
    target_link_options(TekitoAI PRIVATE /DELAYLOAD:Microsoft.Windows.AI.MachineLearning.dll)
    add_custom_command(TARGET TekitoAI POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_RUNTIME_DLLS:TekitoAI> "${WINML_DIRECTML_DLL}"
                "$<TARGET_FILE_DIR:TekitoAI>"
        COMMAND_EXPAND_LISTS
    )

    # The processor's runtime pack: TekitoAI.exe with ONNX Runtime's own
    # release (MIT, 1.28.3, the same version as Windows ML's), in
    # ai-runtime-cpu/. ONNX Runtime's GitHub releases are gone (November
    # 2026) and NuGet has no 1.28.3, so its DLL, LICENSE and
    # ThirdPartyNotices.txt come from TEKITO's published runtime pack, which
    # carries them unchanged (the DLL's SHA-256 is 4D2774A5...A6E2 in both).
    FetchContent_Declare(ort_cpu
        URL https://github.com/Capitata-dev/tekito/releases/download/ai-models-3/TEKITO-ai-runtime.zip
        URL_HASH SHA256=af216815e7b721890841a558d0f4f157dc67c6887f29817d72342482dc8ed6c5
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    FetchContent_MakeAvailable(ort_cpu)
    add_custom_command(TARGET TekitoAI POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:TekitoAI>/ai-runtime-cpu"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:TekitoAI>" "${ort_cpu_SOURCE_DIR}/onnxruntime.dll"
                "${ort_cpu_SOURCE_DIR}/LICENSE" "${ort_cpu_SOURCE_DIR}/ThirdPartyNotices.txt"
                "$<TARGET_FILE_DIR:TekitoAI>/ai-runtime-cpu"
    )
endif()

# ---------------------------------------------------------------------------
# Setup program. The package-release script appends the package to it.

set(TEKITO_SETUP_LIBS
    delayimp user32 ole32 oleaut32 shell32 shlwapi comdlg32 advapi32 bcrypt userenv gdi32 d2d1 dwrite dwmapi windowscodecs
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/webview2/lib/x64/WebView2LoaderStatic.lib"
)

add_executable(TekitoSetupStub WIN32 installer/TekitoSetup.cpp installer/TekitoSetup.rc)
target_include_directories(TekitoSetupStub PRIVATE third_party/webview2/include)
target_compile_definitions(TekitoSetupStub PRIVATE ${TEKITO_WINDOWS_DEFINES} TEKITO_VERSION_STRING=L"${PROJECT_VERSION}")
target_compile_options(TekitoSetupStub PRIVATE /utf-8)
target_link_libraries(TekitoSetupStub PRIVATE ${TEKITO_SETUP_LIBS})
# DLLs beside setup (Downloads) are never loaded: System32 only, and the
# ones not always loaded by Windows wait until setup has said so.
set_target_properties(TekitoSetupStub PROPERTIES LINK_FLAGS "/MANIFEST:NO /DEPENDENTLOADFLAG:0x800 /DELAYLOAD:d2d1.dll /DELAYLOAD:dwrite.dll /DELAYLOAD:dwmapi.dll /DELAYLOAD:bcrypt.dll /DELAYLOAD:userenv.dll /DELAYLOAD:shlwapi.dll")

# ---------------------------------------------------------------------------
# Tests and tools

if(TEKITO_BUILD_TESTS)
    enable_testing()
    add_executable(tekito_core_tests tests/CoreTests.cpp)
    target_compile_options(tekito_core_tests PRIVATE /utf-8)
    target_link_libraries(tekito_core_tests PRIVATE tekito_userdata tekito_dictionary)
    add_test(NAME tekito_core_tests COMMAND tekito_core_tests)
    set_tests_properties(tekito_core_tests PROPERTIES
        ENVIRONMENT "TEKITO_DATA_PACK_DIR=${CMAKE_CURRENT_SOURCE_DIR}/data")

    add_executable(tekito_japanese_tests tests/JapaneseTests.cpp)
    target_compile_options(tekito_japanese_tests PRIVATE ${TEKITO_WARNINGS})
    target_link_libraries(tekito_japanese_tests PRIVATE tekito_engine)
    # A small dictionary built from Mozc for the conversion tests.
    target_compile_definitions(tekito_japanese_tests PRIVATE
        TEKITO_TEST_DATA_DIR=L"${CMAKE_CURRENT_SOURCE_DIR}/tests/data/ja")
    add_test(NAME tekito_japanese_tests COMMAND tekito_japanese_tests)
    set_tests_properties(tekito_japanese_tests PROPERTIES
        ENVIRONMENT "TEKITO_DATA_PACK_DIR=${CMAKE_CURRENT_SOURCE_DIR}/data")

    # Renders the candidate window with sample candidates and screenshots it,
    # for reviewing its look without registering the input method.
    add_executable(tekito_candidate_window_preview
        tests/visual/CandidateWindowPreview.cpp
        src/Tsf/CandidateWindow.cpp
        assets/tekito_tsf.rc
    )
    target_include_directories(tekito_candidate_window_preview PRIVATE src ${CMAKE_SOURCE_DIR})
    target_compile_definitions(tekito_candidate_window_preview PRIVATE
        ${TEKITO_WINDOWS_DEFINES} TEKITO_CANDIDATE_WINDOW_PREVIEW)
    target_compile_options(tekito_candidate_window_preview PRIVATE ${TEKITO_WARNINGS})
    target_link_libraries(tekito_candidate_window_preview PRIVATE
        ole32 oleaut32 advapi32 user32 gdi32 ${TEKITO_CANDIDATE_WINDOW_LIBS})

    # Shows the taskbar mode button's menu over a backdrop and screenshots it.
    add_executable(tekito_mode_menu_preview
        tests/visual/ModeMenuPreview.cpp
        src/Tsf/ModeMenu.cpp
        assets/tekito_tsf.rc
    )
    target_include_directories(tekito_mode_menu_preview PRIVATE src ${CMAKE_SOURCE_DIR})
    target_compile_definitions(tekito_mode_menu_preview PRIVATE
        ${TEKITO_WINDOWS_DEFINES} TEKITO_CANDIDATE_WINDOW_PREVIEW)
    target_compile_options(tekito_mode_menu_preview PRIVATE ${TEKITO_WARNINGS})
    target_link_libraries(tekito_mode_menu_preview PRIVATE
        ole32 oleaut32 advapi32 user32 gdi32 ${TEKITO_CANDIDATE_WINDOW_LIBS})

    # Records the frames of the README typing demo with the real engine.
    add_executable(tekito_typing_demo
        tests/visual/TypingDemo.cpp
        src/Tsf/CandidateWindow.cpp
        assets/tekito_tsf.rc
    )
    target_include_directories(tekito_typing_demo PRIVATE src ${CMAKE_SOURCE_DIR})
    target_compile_definitions(tekito_typing_demo PRIVATE
        ${TEKITO_WINDOWS_DEFINES} TEKITO_CANDIDATE_WINDOW_PREVIEW)
    target_compile_options(tekito_typing_demo PRIVATE ${TEKITO_WARNINGS})
    target_link_libraries(tekito_typing_demo PRIVATE
        tekito_engine tekito_userdata ole32 oleaut32 advapi32 user32 gdi32 ${TEKITO_CANDIDATE_WINDOW_LIBS})

    # A window that draws the input method's candidate list itself, as
    # full-screen games do, and logs what the list UI element holds.
    add_executable(tekito_uiless_host WIN32 tests/visual/UilessHost.cpp)
    target_compile_definitions(tekito_uiless_host PRIVATE ${TEKITO_WINDOWS_DEFINES})
    target_link_libraries(tekito_uiless_host PRIVATE ole32 oleaut32 user32 uuid)

    # A window to try Japanese typing in without registering the input
    # method: the text service's key handling, the real candidate window.
    add_executable(tekito_testbed WIN32
        tests/visual/Testbed.cpp
        src/Tsf/CandidateWindow.cpp
        src/Tsf/JapaneseKeyPress.cpp
        assets/tekito_tsf.rc
    )
    target_include_directories(tekito_testbed PRIVATE src ${CMAKE_SOURCE_DIR})
    target_compile_definitions(tekito_testbed PRIVATE
        ${TEKITO_WINDOWS_DEFINES} TEKITO_CANDIDATE_WINDOW_PREVIEW)
    target_compile_options(tekito_testbed PRIVATE ${TEKITO_WARNINGS})
    target_link_libraries(tekito_testbed PRIVATE
        tekito_userdata tekito_engine imm32 ole32 oleaut32 advapi32 user32 gdi32 shell32 ${TEKITO_CANDIDATE_WINDOW_LIBS})

    # Renders one setup screen without elevation and saves a screenshot.
    add_executable(tekito_setup_preview WIN32 installer/TekitoSetup.cpp installer/TekitoSetup.rc)
    target_include_directories(tekito_setup_preview PRIVATE third_party/webview2/include)
    target_compile_definitions(tekito_setup_preview PRIVATE
        ${TEKITO_WINDOWS_DEFINES} TEKITO_SETUP_PREVIEW TEKITO_VERSION_STRING=L"${PROJECT_VERSION}")
    target_compile_options(tekito_setup_preview PRIVATE /utf-8)
    target_link_libraries(tekito_setup_preview PRIVATE ${TEKITO_SETUP_LIBS})
    # DLLs beside setup (Downloads) are never loaded: System32 only, and the
    # ones not always loaded by Windows wait until setup has said so.
    set_target_properties(tekito_setup_preview PROPERTIES LINK_FLAGS "/MANIFEST:NO /DEPENDENTLOADFLAG:0x800 /DELAYLOAD:d2d1.dll /DELAYLOAD:dwrite.dll /DELAYLOAD:dwmapi.dll /DELAYLOAD:bcrypt.dll /DELAYLOAD:userenv.dll /DELAYLOAD:shlwapi.dll")
endif()

if(TEKITO_BUILD_BENCHMARKS)
    add_executable(tekito_core_benchmark benchmarks/en/CoreBenchmark.cpp)
    target_compile_definitions(tekito_core_benchmark PRIVATE NOMINMAX)
    target_link_libraries(tekito_core_benchmark PRIVATE tekito_engine psapi)

    add_executable(tekito_ja_benchmark benchmarks/ja/JapaneseBenchmark.cpp)
    target_compile_definitions(tekito_ja_benchmark PRIVATE NOMINMAX UNICODE _UNICODE)
    target_compile_options(tekito_ja_benchmark PRIVATE ${TEKITO_WARNINGS})
    target_link_libraries(tekito_ja_benchmark PRIVATE tekito_engine psapi)
endif()

if(TEKITO_BUILD_EVAL)
    add_executable(tekito_core_eval eval/en/EvalHarness.cpp eval/en/EnglishTypingStudy.cpp)
    target_compile_definitions(tekito_core_eval PRIVATE NOMINMAX)
    target_link_libraries(tekito_core_eval PRIVATE tekito_engine)

    add_executable(tekito_ja_eval eval/ja/JapaneseEval.cpp eval/ja/JapaneseTypingStudy.cpp)
    target_compile_definitions(tekito_ja_eval PRIVATE NOMINMAX)
    target_compile_options(tekito_ja_eval PRIVATE ${TEKITO_WARNINGS})
    target_link_libraries(tekito_ja_eval PRIVATE tekito_settings)

    add_executable(tekito_ja_probe eval/ja/JapaneseProbe.cpp)
    target_compile_definitions(tekito_ja_probe PRIVATE NOMINMAX)
    target_compile_options(tekito_ja_probe PRIVATE ${TEKITO_WARNINGS})
    target_link_libraries(tekito_ja_probe PRIVATE tekito_settings)
endif()
