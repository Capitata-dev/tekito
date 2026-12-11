# Japanese dictionaries: system and user words, unusual readings, loanwords,
# meanings and postal codes.
tekito_module(tekito_japanese_dictionary
    SOURCES
        JapaneseDictionary.cpp
        JapaneseUserDictionary.cpp
        Loanwords.cpp
        Meanings.cpp
        PostalCodes.cpp
        UnusualReadings.cpp
    DEPENDS tekito_japanese_text
)
