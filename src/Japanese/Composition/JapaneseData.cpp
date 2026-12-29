#include "Japanese/Composition/JapaneseData.h"

#include <cwctype>

#include "Foundation/DataPacks.h"
#include "Foundation/NeuralMath.h"
#include "English/CandidateEngine.h"
#include "English/ExternalRankingProviders.h"
#include "Ai/AiJudge.h"
#include "Attribution/ChunkJudge.h"
#include "Attribution/LetterOdds.h"
#include "Japanese/Text/WrittenForms.h"
#include "Japanese/Dictionary/UnusualReadings.h"
#include "Japanese/Composition/JapaneseComposer.h"
#include "Japanese/Conversion/JapaneseConverter.h"
#include "Japanese/Dictionary/JapaneseDictionary.h"
#include "Japanese/Dictionary/JapaneseUserDictionary.h"
#include "Japanese/Slips/KanaSlips.h"
#include "Japanese/Slips/KeyConverter.h"
#include "Japanese/Conversion/LanguageModel.h"
#include "Japanese/Text/Notation.h"
#include "Japanese/Dictionary/Loanwords.h"
#include "Japanese/Dictionary/Meanings.h"
#include "Japanese/Dictionary/PostalCodes.h"
#include "Japanese/Romaji/RomajiTable.h"
#include "Japanese/Conversion/SentenceReranker.h"
#include "Japanese/Conversion/SpanReranker.h"
#include "Japanese/Conversion/Collocations.h"
#include "Japanese/Conversion/EnglishTies.h"
#include "Japanese/Conversion/Homophones.h"
#include "Japanese/Conversion/TopicVectors.h"

#include <filesystem>
#include <map>
#include <mutex>
#include <thread>
#include <tuple>

namespace tekito::japanese {
namespace {

// Letters read by their names (ぴーしー: PC, じぇいてぃーびー: JTB) cost this
// much over a proper noun: below it, since Japanese writes such names in
// letters, not as ピーシー (2000 over left them behind the katakana).
constexpr std::int32_t kLetterWordCost = -1500;
// What a word that joins the word before it (a particle) costs more when it
// would come first at the start of a sentence: enough for 平気 over へ行き;
// 2000 changed more sentences for the worse.
constexpr std::int64_t kJoinedStartCost = 1000;
// What each phrase after the first costs; and, when what is typed reads as a
// word alone, for each character typed (JapaneseConverter::SetPhraseCost).
constexpr std::int64_t kPhraseCost = 0;
constexpr std::int64_t kWordPhraseCost = 1000;

// Whether `letters` (USJ) are written so by the written-forms pack or, three
// letters or more, a name in english-names (which has AQ and EG too), or
// are often written in letters in Japanese text (EV, ES; not KA, which is
// 経営 too).
bool KnownLetters(std::wstring_view letters, const WrittenForms& forms, const WrittenForms& names,
                  const Loanwords& loanwords) {
    constexpr std::size_t kNameLetters = 3;
    // log10 per million sentences (Loanwords::InJapaneseText): ev 1.80, ka 1.49.
    constexpr double kOftenInJapanese = 1.6;
    std::wstring lower(letters);
    for (auto& c : lower) c = static_cast<wchar_t>(std::towlower(c));
    if (const auto seen = loanwords.InJapaneseText(lower); seen && *seen >= kOftenInJapanese) return true;
    for (const WrittenForms* table : {&forms, &names}) {
        if (!table->IsOpen() || (table == &names && letters.size() < kNameLetters)) continue;
        if (const auto form = table->Find(lower); form && !form->offered && form->written == letters) return true;
    }
    return false;
}

struct JapaneseData {
    JapaneseDictionary dictionary;
    ConnectionMatrix matrix;
    LanguageModel model;
    TopicVectors topics;
    EnglishTies englishTies;
    Collocations collocations;
    Homophones homophones;
    SentenceReranker reranker;
    SpanReranker spanReranker;
    KanaSlips slips;
    Loanwords loanwords;
    KanjiSets kanjiSets;
    Notation notation;
    UserPartsOfSpeech userParts;
    std::unique_ptr<JapaneseConverter> converter;
    std::unique_ptr<KeyConverter> keys;
    // Mixed typing: English word scores, the judge, and the part of speech
    // Japanese after an English word reads on from.
    std::unique_ptr<ExternalFrequencyProvider> english;
    std::unique_ptr<ChunkJudge> chunks;
    WrittenForms writtenForms;
    WrittenForms englishNames;
    WrittenForms productNames;
    UnusualReadings unusualReadings;
    LetterOdds letterOdds;
    std::uint16_t nounContext{0};
};

const JapaneseData* ProcessJapaneseData() {
    static const std::unique_ptr<JapaneseData> data = [] {
        auto loaded = std::make_unique<JapaneseData>();
        const auto core = PackDirectory(L"japanese-core");
        if (!loaded->dictionary.Open(core / L"dictionary.bin") || !loaded->matrix.Open(core / L"connection.bin")) {
            return std::unique_ptr<JapaneseData>{};
        }
        // Words of Wikipedia article titles, a pack of their own (CC BY-SA).
        (void)loaded->dictionary.AddWords(PackDirectory(L"japanese-wikimedia") / L"dictionary.bin");
        // Proper nouns from Wikidata (CC0), set phrases and names from
        // JMdict and JMnedict (CC BY-SA), SudachiDict's nouns (Apache-2.0)
        // and Japan Post's place names: packs of their own too.
        for (const wchar_t* pack : {L"japanese-names", L"japanese-jmdict", L"japanese-sudachi", L"japanese-places"}) {
            (void)loaded->dictionary.AddWords(PackDirectory(pack) / L"dictionary.bin");
        }
        loaded->converter = std::make_unique<JapaneseConverter>(loaded->dictionary, loaded->matrix);
        (void)loaded->converter->LoadDependentParts(core / L"dependent-ids.txt");
        (void)loaded->converter->LoadCounterParts(core);
        if (loaded->unusualReadings.Open(PackDirectory(L"japanese-jmdict") / L"unusual-readings.tsv")) {
            loaded->converter->SetUnusualReadings(&loaded->unusualReadings);
        }
        // Kana typed as said (とうり: 通り, わ: は), at their own costs.
        loaded->converter->SetReadingAlternations(ReadingAlternationCosts{});
        if (loaded->model.Open(PackDirectory(L"japanese-lm"))) {
            loaded->converter->SetLanguageModel(&loaded->model);
        }
        if (loaded->topics.Open(PackDirectory(L"japanese-topics"))) {
            loaded->converter->SetTopicVectors(&loaded->topics);
        }
        if (loaded->homophones.Open(PackDirectory(L"japanese-homophones"))) {
            loaded->converter->SetHomophones(&loaded->homophones);
        }
        if (loaded->collocations.Open(PackDirectory(L"japanese-collocations"))) {
            loaded->converter->SetCollocations(&loaded->collocations);
        }
        if (loaded->englishTies.Open(PackDirectory(L"english-pairs"),
                                     PackDirectory(L"japanese-english-senses"))) {
            loaded->converter->SetEnglishTies(&loaded->englishTies);
        }
        if (const auto* table = ProcessRomajiTable()) {
            loaded->keys = std::make_unique<KeyConverter>(loaded->dictionary, loaded->matrix, *loaded->converter,
                                                          *table);
        }
        (void)loaded->reranker.Open(PackDirectory(L"japanese-reranker"));
        // Tier-1 span reranker (70M standard pack), adapted to host CPU:
        // - Non-AVX2 (SSSE3/scalar): keep Tier-0 only to avoid 600ms+ stalls.
        // - Low-core AVX2 laptops (<= 8 logical cores): R2L + maxQueries=14.
        // - AVX-VNNI / high-core CPUs: Symmetric + maxQueries=16.
        const Simd hostSimd = CurrentSimd();
        if (hostSimd >= Simd::Avx2 && loaded->spanReranker.Open(PackDirectory(L"japanese-span"))) {
            const unsigned hwThreads = std::thread::hardware_concurrency();
            if (hostSimd == Simd::Avx2 && hwThreads <= 8) {
                loaded->spanReranker.SetScoringMode(SpanScoringMode::R2L);
                loaded->spanReranker.SetMaxQueries(14);
            }
        }
        (void)loaded->slips.Open(PackDirectory(L"japanese-slips"));
        (void)loaded->loanwords.Open(PackDirectory(L"japanese-loanwords"));
        (void)loaded->loanwords.OpenEnglish(PackDirectory(L"japanese-english"));
        (void)loaded->kanjiSets.Load(PackDirectory(L"kanji-sets") / L"kanji.tsv");
        (void)loaded->kanjiSets.LoadVariants(PackDirectory(L"japanese-variants") / L"variants.tsv");
        (void)loaded->kanjiSets.LoadOldForms(PackDirectory(L"japanese-variants") / L"old-forms.tsv");
        if (loaded->notation.Open(PackDirectory(L"japanese-notation"))) {
            loaded->converter->SetNotation(&loaded->notation);
        }
        loaded->userParts = UserPartsOfSpeech::Load(core / L"pos.tsv");
        if (const auto number = loaded->userParts.Number()) {
            loaded->converter->SetNumberWord(JapaneseConverter::NumberWord{number->left, number->right, number->cost});
        }
        // Names the sentence check leaves (東武, not 頭部): organizations and
        // proper nouns; people and places as well did worse.
        {
            std::vector<std::uint16_t> names;
            for (const auto kind : {UserWordKind::Organization, UserWordKind::ProperNoun}) {
                if (const auto part = loaded->userParts.For(kind)) names.push_back(part->left);
            }
            const auto organization = loaded->userParts.For(UserWordKind::Organization);
            loaded->converter->SetNameParts(std::move(names), organization ? organization->left : 0);
        }
        // A particle first at the start of a sentence (へいき: 平気, not へ行き).
        if (const auto noun = loaded->userParts.For(UserWordKind::Noun)) {
            loaded->converter->SetJoinedStart(noun->right, kJoinedStartCost);
        }
        // A word typed alone: fewer phrases first (すずきいちろう: 鈴木一郎).
        loaded->converter->SetPhraseCost(kPhraseCost, kWordPhraseCost);
        if (const auto noun = loaded->userParts.For(UserWordKind::ProperNoun)) {
            loaded->nounContext = noun->right;
            loaded->converter->SetLetterWord(JapaneseConverter::NumberWord{noun->left, noun->right, noun->cost + kLetterWordCost});
        }
        (void)loaded->writtenForms.Open(PackDirectory(L"written-forms"));
        (void)loaded->englishNames.Open(PackDirectory(L"english-names"));
        // Letters known as an abbreviation (USJ, PC): written so by its own
        // name or a name from Wikidata.
        loaded->converter->SetKnownLetters([data = loaded.get()](std::wstring_view letters) {
            return KnownLetters(letters, data->writtenForms, data->englishNames, data->loanwords);
        });
        loaded->english = std::make_unique<ExternalFrequencyProvider>(ExternalFrequencyProvider::DefaultPath());
        if (const auto* table = ProcessRomajiTable(); table && loaded->english->IsLoaded()) {
            loaded->chunks = std::make_unique<ChunkJudge>(*table, *loaded->converter, loaded->keys.get(),
                                                          *loaded->english,
                                                          loaded->loanwords.IsOpen() ? &loaded->loanwords : nullptr);
            if (loaded->writtenForms.IsOpen()) loaded->chunks->SetWrittenForms(&loaded->writtenForms);
            if (loaded->englishNames.IsOpen()) loaded->chunks->SetEnglishNames(&loaded->englishNames);
            if (loaded->productNames.Open(PackDirectory(L"product-names"))) {
                loaded->chunks->SetProductNames(&loaded->productNames);
            }
            if (loaded->letterOdds.Open(PackDirectory(L"japanese-letter-odds"))) {
                loaded->chunks->SetLetterOdds(&loaded->letterOdds);
            }
            loaded->chunks->SetEnglishPhrases([] { return &SharedPhraseContext(); });
        }
        return loaded;
    }();
    return data.get();
}

}  // namespace

namespace {

RomajiTable* SharedRomajiTable() {
    // A few kilobytes.
    static const std::unique_ptr<RomajiTable> table = [] {
        auto loaded = RomajiTable::Load(PackDirectory(L"japanese-romaji"));
        if (loaded) loaded->ApplyChanges(RomajiTable::ReadChanges(UserRomajiFile()));
        return loaded;
    }();
    return table.get();
}

}  // namespace

const RomajiTable* ProcessRomajiTable() {
    return SharedRomajiTable();
}

std::filesystem::path UserRomajiFile() {
    return PackDirectory(L"user-romaji") / L"romaji.tsv";
}

void ReloadUserRomaji() {
    if (auto* table = SharedRomajiTable()) table->ApplyChanges(RomajiTable::ReadChanges(UserRomajiFile()));
}

const UserPartsOfSpeech* ProcessUserParts() {
    const auto* data = ProcessJapaneseData();
    return data ? &data->userParts : nullptr;
}

std::shared_ptr<const PostalCodes> ProcessPostalCodes() {
    static std::mutex mutex;
    static std::shared_ptr<const PostalCodes> cached;
    static std::filesystem::file_time_type stamp;
    std::lock_guard lock(mutex);
    const auto directory = PackDirectory(L"japanese-zipcode");
    std::error_code error;
    const auto written = std::filesystem::last_write_time(directory / L"zipcodes.tsv", error);
    if (error || !std::filesystem::exists(directory / L"manifest.json", error)) {
        cached.reset();
        return cached;
    }
    if (!cached || written != stamp) {
        auto opened = std::make_shared<PostalCodes>();
        cached = opened->Open(directory) ? std::move(opened) : nullptr;
        stamp = written;
    }
    return cached;
}

const JapaneseConverter* ProcessConverter() {
    const auto* data = ProcessJapaneseData();
    return data ? data->converter.get() : nullptr;
}

const MeaningDictionary& ProcessMeanings() {
    static const std::unique_ptr<MeaningDictionary> meanings = [] {
        auto opened = std::make_unique<MeaningDictionary>();
        (void)opened->Open(DataPackRoot());
        return opened;
    }();
    return *meanings;
}

const AiJudge* ProcessAiJudge(AiModel model, AiDevice device, std::uint32_t gpu) {
    if (model != AiModel::Light && model != AiModel::Strong) return nullptr;
    std::error_code error;
    const auto directory = PackDirectory(AiModelPack(model));
    if (directory.empty() || !std::filesystem::is_regular_file(directory / L"model.onnx", error)) return nullptr;
    // One client per model, device and GPU, made once its pack is there (it
    // reads how to use the model from the pack), kept while the process
    // lives (composers hold it). How long a conversion waits for it: the
    // light model reads ten sentences and writes five in about 0.2 s to
    // 0.4 s wherever it runs (the GPU or the NPU take over only once ready);
    // the strong one about four times that.
    static std::mutex lock;
    static std::map<std::tuple<int, int, std::uint32_t>, std::unique_ptr<AiHelperClient>> clients;
    const int d = std::clamp(static_cast<int>(device), 0, 3);
    if (static_cast<AiDevice>(d) != AiDevice::Gpu) gpu = 0;
    std::lock_guard<std::mutex> hold(lock);
    auto& client = clients[{static_cast<int>(model), d, gpu}];
    if (!client) {
        using std::chrono::milliseconds;
        const auto wait = model == AiModel::Light ? milliseconds(1500) : milliseconds(4000);
        client = std::make_unique<AiHelperClient>(model, static_cast<AiDevice>(d), gpu, wait, 10);
    }
    return client.get();
}

void AttachJapaneseData(JapaneseComposer& composer) {
    const auto* data = ProcessJapaneseData();
    composer.SetConverter(data ? data->converter.get() : nullptr);
    composer.SetKeyConverter(data ? data->keys.get() : nullptr);
    composer.SetLoanwords(data && data->loanwords.IsOpen() ? &data->loanwords : nullptr);
    composer.SetRunTogether(data ? data->chunks.get() : nullptr);
    composer.SetSentenceReranker(data && data->reranker.IsOpen() ? &data->reranker : nullptr);
    composer.SetSpanReranker(data && data->spanReranker.IsOpen() ? &data->spanReranker : nullptr);
    composer.SetKanaSlips(data && data->slips.IsOpen() ? &data->slips : nullptr);
    composer.SetKanjiSets(data && (!data->kanjiSets.Empty() || data->kanjiSets.HasVariants()) ? &data->kanjiSets : nullptr);
    // By its own name (macOS), as a product is (iCloud), or as English
    // writes it (iPhone, eBay).
    if (data) {
        composer.SetLetterContext(data->nounContext);
        composer.SetLetterNames([data](std::wstring_view lower) {
            std::vector<std::wstring> names;
            const auto add = [&](std::wstring name) {
                if (std::find(names.begin(), names.end(), name) == names.end()) names.push_back(std::move(name));
            };
            if (const auto form = data->writtenForms.Find(lower)) add(form->written);
            if (const auto product = data->productNames.Find(lower)) add(product->written);
            return names;
        });
        composer.SetWrittenAs([data](std::wstring_view lower) -> std::optional<std::wstring> {
            if (const auto form = data->writtenForms.Find(lower); form && !form->japaneseOnly && !form->offered) {
                return form->written;
            }
            if (const auto product = data->productNames.Find(lower)) return product->written;
            return data->loanwords.IsOpen() ? data->loanwords.WrittenAs(lower) : std::nullopt;
        });
    }
}

MixData ProcessMixData() {
    const auto* data = ProcessJapaneseData();
    if (!data || !data->chunks) return {};
    return {data->chunks.get(), data->nounContext};
}

std::vector<std::wstring_view> MissingJapaneseData() {
    std::vector<std::wstring_view> missing;
    if (!ProcessRomajiTable()) missing.emplace_back(L"romaji table");
    const auto* data = ProcessJapaneseData();
    if (!data) {
        missing.emplace_back(L"dictionary");
        return missing;
    }
    if (!data->model.IsOpen()) missing.emplace_back(L"language model");
    if (!data->loanwords.IsOpen()) missing.emplace_back(L"loanwords");
    if (!data->reranker.IsOpen()) missing.emplace_back(L"sentence check");
    if (!data->slips.IsOpen()) missing.emplace_back(L"slip finder");
    if (data->userParts.Empty()) missing.emplace_back(L"user word parts of speech");
    return missing;
}

}  // namespace tekito::japanese
