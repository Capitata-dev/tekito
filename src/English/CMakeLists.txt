# The English language: candidates, lexicons, ranking, spelling, typos and
# the user's words.
tekito_module(tekito_english
    SOURCES
        AutoApplyPolicy.cpp
        BuiltinLexicon.cpp
        CandidateEngine.cpp
        CandidateGenerator.cpp
        CandidateRanker.cpp
        ConversionEngine.cpp
        EnglishSpelling.cpp
        ExternalLexiconProvider.cpp
        ExternalRankingProviders.cpp
        ExternalSlangProvider.cpp
        HomophoneIndex.cpp
        LexiconProvider.cpp
        MisspellingProvider.cpp
        PairContext.cpp
        PhraseModel.cpp
        PolicyEngine.cpp
        RunTogether.cpp
        SpaceBoundaryPolicy.cpp
        SpellingVariants.cpp
        SymSpellIndex.cpp
        TypoChannel.cpp
        TypoModel.cpp
        UserDictionary.cpp
        UserLearning.cpp
        UserLexiconProvider.cpp
    DEPENDS tekito_special
)
