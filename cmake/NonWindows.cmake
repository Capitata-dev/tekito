# Without Windows (Linux, with GCC or Clang) the engine modules under src
# build from the same CMakeLists.txt as on Windows; this adds the Japanese
# unit tests and the offline evaluations, so they can be run
# and measured where there is no Windows. The input method, Settings, the
# setup program and the user data (which uses Windows' bcrypt) are Windows
# only and are not built here.
#
#   cmake -S . -B out/build/linux -DTEKITO_BUILD_EVAL=ON
#   cmake --build out/build/linux -j
#   ctest --test-dir out/build/linux

if(TEKITO_BUILD_TESTS)
    enable_testing()
    add_executable(tekito_japanese_tests tests/JapaneseTests.cpp)
    target_link_libraries(tekito_japanese_tests PRIVATE tekito_engine)
    target_compile_definitions(tekito_japanese_tests PRIVATE
        TEKITO_TEST_DATA_DIR=L"${CMAKE_CURRENT_SOURCE_DIR}/tests/data/ja")
    add_test(NAME tekito_japanese_tests COMMAND tekito_japanese_tests)
    set_tests_properties(tekito_japanese_tests PROPERTIES
        ENVIRONMENT "TEKITO_DATA_PACK_DIR=${CMAKE_CURRENT_SOURCE_DIR}/data")
endif()

if(TEKITO_BUILD_EVAL)
    add_executable(tekito_engine_eval eval/en/EvalHarness.cpp eval/en/EnglishTypingStudy.cpp)
    target_link_libraries(tekito_engine_eval PRIVATE tekito_engine)

    add_executable(tekito_ja_eval eval/ja/JapaneseEval.cpp eval/ja/JapaneseTypingStudy.cpp)
    target_link_libraries(tekito_ja_eval PRIVATE tekito_settings)
endif()
