# The composition engine: typing, conversion and candidates, and the
# process-wide data it uses.
tekito_module(tekito_japanese_composition
    SOURCES
        ComposerCandidates.cpp
        ComposerConversion.cpp
        ComposerEnglish.cpp
        ComposerLive.cpp
        ComposerPredictions.cpp
        ComposerSentenceCheck.cpp
        ComposerSlips.cpp
        ComposerTyping.cpp
        JapaneseComposer.cpp
        JapaneseData.cpp
        JapaneseKeys.cpp
    DEPENDS tekito_attribution tekito_ai_judge tekito_japanese_learning tekito_keys
)
