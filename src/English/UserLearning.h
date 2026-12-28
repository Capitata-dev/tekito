#pragma once

#include "English/RankingData.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tekito {

struct UserLearningEntry {
    std::wstring word;
    std::uint64_t candidateSelections{0};
    std::uint64_t rawKeeps{0};
    std::uint64_t undoCount{0};
};

// When a preference last changed, in seconds since 1970 (0: not known).
// Choices count less as time passes, by half every kLearningHalfLife: one
// made long ago gives way to what the user does now (Article 7).
using LearningTime = std::int64_t;
inline constexpr LearningTime kLearningHalfLife = 90 * 24 * 60 * 60;
using LearningClock = LearningTime (*)();
[[nodiscard]] LearningTime SystemLearningTime() noexcept;

struct UserLearningPreference {
    std::wstring rawText;
    std::wstring candidate;
    double alpha{0.0};
    double beta{0.0};
    std::uint64_t exposure{0};
    double directEventMass{0.0};
    LearningTime changedAt{0};
};

class UserLearningStore final {
public:
    // Where the time comes from (tests set their own).
    void SetClock(LearningClock clock) noexcept { clock_ = clock; }
    [[nodiscard]] bool Add(UserLearningEntry entry);
    void RecordCandidateSelection(std::wstring_view word);
    void RecordRawKeep(std::wstring_view word);
    void RecordUndo(std::wstring_view word);
    [[nodiscard]] bool AddPreference(UserLearningPreference preference);
    void RecordExposure(std::wstring_view rawText, std::wstring_view candidate);
    void RecordSelection(std::wstring_view rawText, std::wstring_view candidate);
    void RecordNonSelection(std::wstring_view rawText, std::wstring_view candidate);
    void RecordUndo(std::wstring_view rawText, std::wstring_view candidate);
    [[nodiscard]] double Score(std::wstring_view word) const noexcept;
    [[nodiscard]] double Score(std::wstring_view rawText,
                               std::wstring_view candidate) const noexcept;
    // Undone at least once, and more than it was taken.
    [[nodiscard]] bool Undone(std::wstring_view rawText, std::wstring_view candidate) const noexcept;
    void Reset() noexcept;
    // One thing learned taken out (Settings lists them): a choice of
    // `candidate` for `rawText`, or what was learned about `word`.
    bool Forget(std::wstring_view rawText, std::wstring_view candidate);
    bool ForgetWord(std::wstring_view word);
    [[nodiscard]] std::span<const UserLearningEntry> Entries() const noexcept;
    [[nodiscard]] std::span<const UserLearningPreference> Preferences() const noexcept;
    [[nodiscard]] std::size_t PreferenceCount() const noexcept { return preferences_.size(); }
    [[nodiscard]] bool Dirty() const noexcept { return dirty_; }
    void ClearDirty() noexcept { dirty_ = false; }

private:
    UserLearningEntry& FindOrAdd(std::wstring_view word);
    UserLearningPreference& FindOrAddPreference(std::wstring_view rawText,
                                                std::wstring_view candidate);
    [[nodiscard]] const UserLearningPreference* FindPreference(
        std::wstring_view rawText, std::wstring_view candidate) const noexcept;
    // The preference's choices as they count now, before more are added.
    void Fold(UserLearningPreference& preference) const noexcept;
    std::vector<UserLearningEntry> entries_;
    std::vector<UserLearningPreference> preferences_;
    LearningClock clock_{&SystemLearningTime};
    bool dirty_{false};
};

class UserLearningProvider final : public IUserLearningProvider {
public:
    explicit UserLearningProvider(const UserLearningStore& store) noexcept : store_(store) {}
    void SetEnabled(bool enabled) noexcept { enabled_ = enabled; }
    [[nodiscard]] double Score(std::wstring_view word) const noexcept override {
        return enabled_ ? store_.Score(word) : 0.0;
    }
    [[nodiscard]] double Score(std::wstring_view rawText,
                               std::wstring_view candidate) const noexcept override {
        return enabled_ ? store_.Score(rawText, candidate) : 0.0;
    }
    [[nodiscard]] bool Undone(std::wstring_view rawText,
                              std::wstring_view candidate) const noexcept override {
        return enabled_ && store_.Undone(rawText, candidate);
    }

private:
    const UserLearningStore& store_;
    bool enabled_{true};
};

struct SocialLearningEntry {
    std::wstring trigger;
    std::wstring candidate;
    double alpha{0.0};
    double beta{0.0};
    std::uint64_t exposure{0};
    double directEventMass{0.0};
    LearningTime changedAt{0};
};

class SocialLearningStore final {
public:
    void SetClock(LearningClock clock) noexcept { clock_ = clock; }
    [[nodiscard]] bool Add(SocialLearningEntry entry);
    void RecordExposure(std::wstring_view trigger, std::wstring_view candidate);
    void RecordSelection(std::wstring_view trigger, std::wstring_view candidate);
    void RecordNonSelection(std::wstring_view trigger, std::wstring_view candidate);
    void RecordUndo(std::wstring_view trigger, std::wstring_view candidate);
    [[nodiscard]] double Score(std::wstring_view trigger,
                               std::wstring_view candidate) const noexcept;
    void Reset() noexcept;
    [[nodiscard]] std::span<const SocialLearningEntry> Entries() const noexcept;
    [[nodiscard]] bool Dirty() const noexcept { return dirty_; }
    void ClearDirty() noexcept { dirty_ = false; }

private:
    SocialLearningEntry& FindOrAdd(std::wstring_view trigger, std::wstring_view candidate);
    [[nodiscard]] const SocialLearningEntry* Find(std::wstring_view trigger,
                                                  std::wstring_view candidate) const noexcept;
    void Fold(SocialLearningEntry& entry) const noexcept;
    std::vector<SocialLearningEntry> entries_;
    LearningClock clock_{&SystemLearningTime};
    bool dirty_{false};
};

class SocialLearningProvider final {
public:
    explicit SocialLearningProvider(const SocialLearningStore& store) noexcept : store_(store) {}
    void SetLevel(int level) noexcept { level_ = level; }
    void SetProfile(int range, int personalization) noexcept {
        level_ = personalization <= 0 ? 0 : std::clamp(range, 0, 4);
    }
    [[nodiscard]] double Score(std::wstring_view trigger,
                               std::wstring_view candidate) const noexcept;

private:
    const SocialLearningStore& store_;
    int level_{1};
};

}  // namespace tekito
