# Which keys are Japanese and which English: Mix judges each chunk with it,
# and both Japanese mode and Mix split English run into romaji with it
# (kyounolunchha).
tekito_module(tekito_attribution
    SOURCES
        ChunkJudge.cpp
        LetterOdds.cpp
    DEPENDS tekito_english tekito_japanese_slips
)
