# Mix: Japanese and English typed together, chunk by chunk, on the
# Japanese composition.
tekito_module(tekito_mode_mix
    SOURCES
        MixChunks.cpp
        MixComposer.cpp
        MixLive.cpp
        MixSentence.cpp
    DEPENDS tekito_japanese_composition tekito_english
)
