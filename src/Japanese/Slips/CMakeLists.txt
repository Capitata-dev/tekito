# Slips in romaji typing: keys read again as meant.
tekito_module(tekito_japanese_slips
    SOURCES
        KanaSlips.cpp
        KeyConverter.cpp
        KeySlips.cpp
    DEPENDS tekito_japanese_conversion tekito_japanese_romaji
)
