# Mix: whether each chunk of keys is Japanese or English.
tekito_module(tekito_attribution
    SOURCES
        ChunkJudge.cpp
        LetterOdds.cpp
    DEPENDS tekito_english tekito_japanese_slips
)
