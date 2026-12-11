#pragma once

namespace tekito::japanese {

// How much each piece of evidence about a chunk, and each of the chunks
// around it, counts toward English (ChunkJudge::EnglishLogit): ln odds of
// English against Japanese, one weight each (Article 5's weight table).
struct AttributionWeights {
    double bias{0};
    // The chunk.
    double readable{0};  // romaji reads all of it
    double rareLetters{0};  // l, q, x, v, c without h
    double englishScore{0};  // per log10 of the frequency pack
    double commonWord{0};  // score 4 and more
    double knownWord{0};  // score 2.5 and more
    double name{0};  // a well-known name (with the score)
    double ownForm{0};  // a written form of its own (RAM)
    double acronym{0};  // ... all in capitals
    double writtenInJapanese{0};  // Japanese text writes it in Latin letters
    double inJapaneseText{0};  // per log10 of how often it does
    double letterOdds{0};  // per 5 ln odds of English letters (within +-15)
    double noJapanese{0};  // no Japanese conversion
    double japaneseCost{0};  // per 1000 of the conversion's cost per kana, three kana or more
    double japaneseCostShort{0};  // ... two kana or fewer
    double japaneseWord{0};  // one dictionary word
    double katakana{0};  // converts to katakana only
    double ownKatakana{0};  // ... as the romaji spells it
    double englishThenJapanese{0};
    double slipMakesJapanese{0};
    double spelledAsWord{0};  // English Auto puts it right to a word
    double runTogether{0};  // two known words or more make it up
    double shortKeys{0};  // two letters or fewer
    double longKeys{0};  // twelve letters or more (longer than most English words)
    double particle{0};  // a particle that follows English
    // The chunks before it.
    double englishBefore{0};  // the chunk right before is English
    double englishRun{0};  // ... and the one before that
    double japaneseInSentence{0};
    double sentenceStart{0};
    double grammarBefore{0};  // the English run before has a grammar word (is, the)
    double englishBeforeScore{0};  // English right before, per log10 / 4
    double japaneseInSentenceWritten{0};  // Japanese before, per log10 in Japanese text
    double spelledScore{0};  // English Auto's word for it, per log10
    double englishBeforeSpelled{0};  // ... with English right before, per log10 / 4
    // The chunks after it (the whole sentence only).
    double nextParticle{0};  // the chunk after starts with a particle other than wo
    double nextWo{0};  // ... with wo
    double nextJapanese{0};  // the chunk after is plainly Japanese
    double japaneseAfter{0};  // one after it is
    double particleThenJapanese{0};  // a particle with Japanese after it
    double particleBeforeParticle{0};  // a particle, the chunk after the next starts with one
};

// Fitted by scripts/ja/fit-attribution-weights.py on the evaluation kit's
// development Mix sets, English sentences typed in Mix, Mix sentences
// written for the purpose and Japanese typed in Space-separated chunks
// (16,998 chunks of letters; the held-out sets kept out). A logistic model;
// the chunks around as the answers have them.
//
// A chunk judged as Space is pressed, with only the chunks before it.
inline constexpr AttributionWeights kSpaceWeights{
    .bias = -3.089,
    .readable = -5.722,
    .rareLetters = 2.173,
    .englishScore = 1.331,
    .commonWord = -0.169,
    .knownWord = 2.820,
    .name = -1.766,
    .ownForm = 3.683,
    .acronym = 1.719,
    .writtenInJapanese = 0.065,
    .inJapaneseText = 0.567,
    .letterOdds = 1.328,
    .noJapanese = 5.182,
    .japaneseCost = 2.809,
    .japaneseCostShort = 2.135,
    .japaneseWord = -0.318,
    .katakana = 1.259,
    .ownKatakana = 1.259,
    .englishThenJapanese = -1.202,
    .slipMakesJapanese = -2.548,
    .spelledAsWord = -1.592,
    .runTogether = 1.137,
    .shortKeys = -1.053,
    .longKeys = -2.581,
    .particle = -6.113,
    .englishBefore = -8.518,
    .englishRun = 3.318,
    .japaneseInSentence = -2.816,
    .sentenceStart = -1.485,
    .grammarBefore = 6.480,
    .englishBeforeScore = 4.232,
    .japaneseInSentenceWritten = -0.035,
    .spelledScore = 0.793,
    .englishBeforeSpelled = 1.751,
    .nextParticle = 0.000,
    .nextWo = 0.000,
    .nextJapanese = 0.000,
    .japaneseAfter = 0.000,
    .particleThenJapanese = 0.000,
    .particleBeforeParticle = 0.000,
};
// A whole sentence judged at once, with the chunks after it too.
inline constexpr AttributionWeights kSentenceWeights{
    .bias = -4.238,
    .readable = -5.564,
    .rareLetters = 1.920,
    .englishScore = 1.428,
    .commonWord = -0.338,
    .knownWord = 2.133,
    .name = -2.051,
    .ownForm = 3.402,
    .acronym = 1.049,
    .writtenInJapanese = 0.169,
    .inJapaneseText = 0.351,
    .letterOdds = 1.168,
    .noJapanese = 4.249,
    .japaneseCost = 2.692,
    .japaneseCostShort = 2.086,
    .japaneseWord = -0.183,
    .katakana = 0.930,
    .ownKatakana = 0.930,
    .englishThenJapanese = -1.645,
    .slipMakesJapanese = -2.923,
    .spelledAsWord = -0.658,
    .runTogether = 0.681,
    .shortKeys = -0.614,
    .longKeys = -2.279,
    .particle = -3.398,
    .englishBefore = -5.933,
    .englishRun = 4.317,
    .japaneseInSentence = -3.057,
    .sentenceStart = -1.917,
    .grammarBefore = 6.142,
    .englishBeforeScore = 2.882,
    .japaneseInSentenceWritten = 0.264,
    .spelledScore = 0.669,
    .englishBeforeSpelled = 0.523,
    .nextParticle = 3.410,
    .nextWo = 2.495,
    .nextJapanese = -0.261,
    .japaneseAfter = 0.148,
    .particleThenJapanese = -1.293,
    .particleBeforeParticle = -5.521,
};

}  // namespace tekito::japanese
