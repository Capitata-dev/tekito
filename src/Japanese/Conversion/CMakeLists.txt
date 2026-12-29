# Kana-kanji conversion: the converter, its language model and scorers.
tekito_module(tekito_japanese_conversion
    SOURCES
        Collocations.cpp
        Compounds.cpp
        Counters.cpp
        EdgeScorer.cpp
        EnglishTies.cpp
        Homophones.cpp
        JapaneseConverter.cpp
        LanguageModel.cpp
        SentenceReranker.cpp
        SpanReranker.cpp
        TopicVectors.cpp
    DEPENDS tekito_japanese_dictionary
)
