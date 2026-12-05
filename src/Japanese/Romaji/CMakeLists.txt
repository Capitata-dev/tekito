# Romaji: the table and the one reading of typed keys into kana.
tekito_module(tekito_japanese_romaji
    SOURCES
        RomajiReader.cpp
        RomajiTable.cpp
    DEPENDS tekito_japanese_text
)
