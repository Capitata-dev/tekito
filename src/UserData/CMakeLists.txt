# SQLite with page encryption (SQLite3 Multiple Ciphers, the same SQLite).
set(TEKITO_SQLITE_DIR "${PROJECT_SOURCE_DIR}/third_party/sqlite3mc")
add_library(tekito_sqlite STATIC "${TEKITO_SQLITE_DIR}/sqlite3mc_amalgamation.c")
target_include_directories(tekito_sqlite PUBLIC "${TEKITO_SQLITE_DIR}")
target_compile_definitions(tekito_sqlite PRIVATE SQLITE_THREADSAFE=1 SQLITE_OMIT_LOAD_EXTENSION)
target_compile_options(tekito_sqlite PRIVATE /W0)

# The user's data: settings, the user dictionary and learning in SQLite,
# encryption, imports, model install and Data Pack checks.
tekito_module(tekito_userdata
    SOURCES
        AiModelInstall.cpp
        DataPackValidation.cpp
        ImeDictionaryImport.cpp
        LiveWords.cpp
        PostalCodeImport.cpp
        RuntimeModeState.cpp
        SqliteUserDictionaryRepository.cpp
        UserDataEncryption.cpp
        UserDictionaryFile.cpp
        "${PROJECT_SOURCE_DIR}/third_party/monocypher/monocypher.c"
    DEPENDS tekito_settings
    LIBS tekito_sqlite bcrypt crypt32
)
# Monocypher (CC0 / BSD-2-Clause): Argon2id and XChaCha20-Poly1305 for the
# recovery code of the user's encrypted database.
target_include_directories(tekito_userdata PRIVATE "${PROJECT_SOURCE_DIR}/third_party/monocypher")
