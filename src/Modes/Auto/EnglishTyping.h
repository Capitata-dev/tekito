#pragma once

#include "English/ConversionEngine.h"
#include "Keys/Keymap.h"
#include "Modes/Auto/InputStateMachine.h"
#include "Special/SpecialConversions.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tekito {

class UserLearningStore;
class SocialLearningStore;

// English typing, word by word, the same wherever it runs: the text service
// and the testbed each give it their document (EnglishDocument) and carry
// out what it asks for. English Auto types with it, and so does an English
// word typed with Shift in Japanese.

// One step of English typing: a key, or a click on the candidate list.
struct EnglishInput {
    enum class Kind {
        // `character` goes into the word (or starts one).
        Printable,
        // Space: the word ends, put right; again, the next candidate.
        Convert,
        NextCandidate,
        PreviousCandidate,
        // `candidateIndex` was clicked in the list.
        CandidateSelection,
        Backspace,
        // `character` ends the word (`punctuationRole`).
        Punctuation,
        // Esc: back to the word as typed, or out.
        Cancel,
        // Enter: the word as shown.
        Commit,
        // The word ends as it is shown; the key itself goes on.
        EndWord,
        // `character` may finish a symbol's spelling or a sum before the
        // caret ("->", "(c)", "1+2="), which then becomes the composition.
        SpecialEnd,
        // `character` (" ' or -) typed outside a word, as a curly quote or
        // a dash (EnglishTypingOptions::smartPunctuation).
        SmartPunctuation,
        // `character` opens a bracket that comes with its closing one
        // (EnglishTypingOptions::bracketPairs).
        BracketPair,
        // `character` ends any active word and is inserted directly in
        // full-width (EnglishTypingOptions::allFullWidth).
        FullWidthChar,
    };
    Kind kind{Kind::Printable};
    wchar_t character{0};
    PunctuationRole punctuationRole{PunctuationRole::ClauseSeparator};
    std::size_t candidateIndex{0};
    // True for number-key quick selection (immediately commits the picked item).
    bool commitCandidate{false};
};

// What became of an input.
enum class EnglishOutcome {
    Taken,
    // Nothing to do: the key is the application's.
    NotTaken,
    // The document refused an edit; the key stops there.
    Failed,
};

// The document English types into. Each edit says whether it worked.
class EnglishDocument {
public:
    virtual ~EnglishDocument() = default;
    // The text before the caret, the composition included.
    [[nodiscard]] virtual std::wstring TextBeforeCaret() = 0;
    // What was typed here lately, for when nothing before the caret can be
    // read (some applications show only the text since the last word).
    [[nodiscard]] virtual std::wstring RecentlyTyped() { return {}; }
    // The text before and after the composition; whether the text before
    // it was read (nothing read is the document's start only then).
    virtual bool ReadAroundComposition(std::wstring& before, std::wstring& after) = 0;
    [[nodiscard]] virtual bool HasComposition() = 0;
    // A composition at the caret (none when one is there).
    virtual bool StartComposition() = 0;
    // A composition over the `count` characters before the caret.
    virtual bool StartCompositionBefore(std::size_t count) = 0;
    virtual bool ReplaceComposition(const std::wstring& text) = 0;
    // The composition ends, its text staying as shown.
    virtual bool EndComposition() = 0;
    // The composition's underline off while it still has text: once the
    // text is gone, some browsers keep drawing it.
    virtual void ClearCompositionUnderline() {}
    virtual bool Insert(const std::wstring& text) = 0;
    // `open` and `close` with the caret between them.
    virtual bool InsertPair(const std::wstring& open, const std::wstring& close) = 0;
    // The `count` characters before the caret become `text`.
    virtual bool ReplaceBeforeCaret(std::size_t count, const std::wstring& text) = 0;
    // `shown` right before the caret goes back to `typed`; returns true when
    // `shown` was matched and replaced (leaving the caret collapsed at the end
    // of `typed`), false when nothing was changed.
    virtual bool RestoreBeforeCaret(const std::wstring& shown, const std::wstring& typed) = 0;
    // `shown` right before the composition becomes `text`; whether it was
    // there to change.
    virtual bool ReplaceBeforeComposition(const std::wstring& /*shown*/, const std::wstring& /*text*/) {
        return false;
    }
    // The candidate list, as the state machine has it; whether it is shown
    // (the user may have turned it off).
    virtual bool ShowCandidates() = 0;
    virtual void HideCandidates() = 0;
};

// The user's settings as English typing takes them
// (userdata::EnglishTypingOptionsFor).
struct EnglishTypingOptions {
    // Curly quotes and dashes, and ’ in words.
    bool smartPunctuation{false};
    // An opening bracket comes with its closing one.
    bool bracketPairs{false};
    // The word before, looked at again once this one is typed, offered put
    // right as a candidate (Candidate::wordBefore).
    bool wordBefore{true};
    // Letters, digits, symbols and spaces are all output in full-width.
    bool allFullWidth{false};
    // Number keys 1-9 quickly select a candidate while actively navigating the list.
    bool numberKeys{true};
    // How words are put right and offered; `conversion.special` also says
    // which symbols' spellings and sums are offered.
    ConversionOptions conversion;
};

class EnglishTyping final {
public:
    void SetOptions(const EnglishTypingOptions& options) { options_ = options; }
    [[nodiscard]] const EnglishTypingOptions& Options() const noexcept { return options_; }
    // The engine words are looked up in; none (still loading): no list.
    void SetEngine(const IConversionEngine* engine) noexcept { engine_ = engine; }
    // Where choices are learned, for the next input; none: nothing is
    // (learning off, secret mode, a private window).
    void SetLearning(UserLearningStore* words, SocialLearningStore* social) noexcept {
        words_ = words;
        social_ = social;
    }

    // What a key does, from what it is (`chord`) and the character it types
    // (`typed`, 0 for none); nothing: the key is the application's.
    // `specialEnds`: a symbol's spelling or a sum may end at the caret (not
    // in an English word typed inside Japanese, which ends on its own keys).
    [[nodiscard]] std::optional<EnglishInput> TranslateKey(keys::KeyChord chord, wchar_t typed,
                                                           const keys::Keymap& keymap, bool specialEnds,
                                                           bool vertical = false) const;
    // A character key: part of a word, punctuation, or anything else.
    [[nodiscard]] std::optional<EnglishInput> TranslateCharacter(wchar_t character) const;
    // A SpecialEnd looked at against the text before the caret: kept when a
    // spelling or a sum ends there, else the key as any character.
    [[nodiscard]] std::optional<EnglishInput> ResolveSpecial(const EnglishInput& input,
                                                             std::wstring_view preceding) const;
    // Keys that end the word and still reach the application: anything not
    // part of a word, and Enter unless it picks a candidate from the list.
    [[nodiscard]] bool LetsKeyThrough(const EnglishInput& input) const noexcept;

    EnglishOutcome Handle(EnglishDocument& document, const EnglishInput& input);

    // Forgets the word (the document's composition went or was ended).
    void Reset() noexcept;
    // The document's composition ended from outside.
    void CompositionEnded() noexcept { symbol_ = false; }

    [[nodiscard]] InputStateMachine& Machine() noexcept { return machine_; }
    [[nodiscard]] const InputStateMachine& Machine() const noexcept { return machine_; }
    // The word as typed.
    [[nodiscard]] const std::wstring& RawText() const noexcept { return raw_; }
    // The candidate list as shown: a candidate that puts the word before
    // right shows it too (run the).
    [[nodiscard]] std::vector<Candidate> Rows() const;

private:
    [[nodiscard]] std::optional<SpecialConversions::Ending> SpecialEnding(std::wstring_view preceding,
                                                                         wchar_t character) const;
    // The word ends as shown and is forgotten.
    bool FinishWord(EnglishDocument& document);
    bool EndComposition(EnglishDocument& document);
    bool Show(EnglishDocument& document, const std::wstring& text);
    void Refresh(EnglishDocument& document);
    void ShowCandidates(EnglishDocument& document);
    // The word before, looked at again now this one is typed: the candidate
    // that puts it right, added to the list.
    void OfferWordBefore(const std::wstring& preceding, std::vector<Candidate>& candidates) const;
    // The word before as the candidate shown (`shown`, none for no
    // candidate) has it: put right, or back as it was.
    void MatchWordBefore(EnglishDocument& document, const Candidate* shown);
    // The candidate the composition shows, once one was taken (Space or the
    // list); none for the word as typed.
    [[nodiscard]] const Candidate* ShownCandidate() const noexcept;
    // The word this one ends (`shown`, with any space after it), as typed.
    void LeaveWord(const std::wstring& typed, const std::wstring& shown);
    EnglishOutcome SpecialEnd(EnglishDocument& document, wchar_t character);
    EnglishOutcome SmartPunctuation(EnglishDocument& document, wchar_t character);
    EnglishOutcome Printable(EnglishDocument& document, wchar_t character, const std::wstring& markFixShown,
                             const std::wstring& markFixTyped);
    // What is learned from the candidate the user chose, and from the
    // others shown. A candidate Space or a mark put in by itself teaches
    // nothing (Article 7).
    void LearnDecision(std::size_t selected);
    // LearnDecision for the candidate shown, when the user chose it.
    void LearnChoice();
    // The word ends as `committed`: kept as typed, or a candidate the user
    // chose (`chose`) taken instead.
    void LearnKept(const std::wstring& raw, const std::wstring& committed, bool chose);
    // The word as the composition shows it: the candidate taken, or as typed.
    [[nodiscard]] std::wstring ShownWord() const;
    void LearnSocialSelection(const Candidate& candidate);
    [[nodiscard]] bool Learns() const noexcept { return words_ && !symbol_; }
    [[nodiscard]] std::wstring_view SocialTrigger() const noexcept;

    EnglishTypingOptions options_;
    const IConversionEngine* engine_{nullptr};
    UserLearningStore* words_{nullptr};
    SocialLearningStore* social_{nullptr};
    InputStateMachine machine_;
    std::wstring raw_;
    // The composition is a symbol's spelling or a sum, not a word: typing
    // on keeps it as it is, and nothing is learned.
    bool symbol_{false};
    // A word a period or colon put right, with the mark, as shown and as
    // typed (haruka. for hanuka.): a letter or digit typed right after it
    // makes it part of an address or a name (haruka.sato@), and it goes
    // back as typed.
    std::wstring markFixShown_;
    std::wstring markFixTyped_;
    // What the composition shows, as Show last put it.
    std::wstring shown_;
    bool sentenceStart_{false};
    // The word last left with a space after it, as typed and as shown (no
    // space): the one the next word looks at again.
    std::wstring leftTyped_;
    std::wstring leftShown_;
    // The word before as a candidate put it right (with its space), while
    // that candidate is shown.
    std::wstring beforeShown_;
    std::wstring beforeMeant_;
    CapitalizationOrigin capitalization_{CapitalizationOrigin::Unknown};
};

}  // namespace tekito
