#include "Japanese/Learning/ReconstructLearner.h"

#include "Japanese/Text/KanaText.h"

#include <algorithm>
#include <cwctype>

namespace tekito::japanese {
namespace {

constexpr std::size_t kMinReadingChars = 2;
constexpr std::size_t kMaxReadingChars = 16;
constexpr std::size_t kMinSurfaceChars = 2;
constexpr std::size_t kMaxSurfaceChars = 16;
constexpr std::size_t kMaxDistinctPieces = 6;

bool IsPureHiraganaOrLong(std::wstring_view text) noexcept {
    if (text.empty()) return false;
    return std::all_of(text.begin(), text.end(), [](wchar_t c) {
        return (c >= 0x3041 && c <= 0x3096) || c == L'ー';
    });
}

bool IsStopPunctuation(wchar_t c) noexcept {
    return std::wstring_view(L"、。，．.,！？!?・…‥「」『』（）()[]【】 \t\r\n　").find(c) != std::wstring_view::npos;
}

// Normalizes rendaku / handakuon voicing so "はこ" matches "ばこ" and "か"
// matches "が" during reading-part overlap verification.
wchar_t BaseKana(wchar_t c) noexcept {
    // か行/さ行/た行 voiced (が->か, ざ->さ, だ->た)
    if ((c >= L'が' && c <= L'ぢ' && (c - L'か') % 2 == 1) ||
        (c >= L'づ' && c <= L'ど' && (c - L'つ') % 2 == 1)) {
        return static_cast<wchar_t>(c - 1);
    }
    // は行 voiced / semi-voiced (ば/ぱ -> は)
    if (c >= L'ば' && c <= L'ぽ') {
        const int offset = (c - L'は') % 3;
        if (offset != 0) return static_cast<wchar_t>(c - offset);
    }
    // ヴ -> う
    if (c == L'ゔ') return L'う';
    return c;
}

std::wstring NormalizeKana(std::wstring_view text) {
    std::wstring out = ToHiragana(text);
    for (wchar_t& c : out) c = BaseKana(c);
    return out;
}

// True when `slice` is a prefix or suffix of `pieceReading` (allowing sokuon
// assimilation like っ matching つ/く/ち/き at the end of a morpheme, e.g.
// じっこう <- じつ + こう).
bool SliceMatchesPiece(std::wstring_view slice, std::wstring_view pieceReading) noexcept {
    if (slice.empty() || pieceReading.empty() || slice.size() > pieceReading.size()) return false;
    const auto eqChar = [](wchar_t a, wchar_t b, bool atEnd) {
        if (a == b) return true;
        if (atEnd && a == L'っ' && (b == L'つ' || b == L'く' || b == L'ち' || b == L'き')) return true;
        return false;
    };
    // Prefix match
    bool prefix = true;
    for (std::size_t i = 0; i < slice.size(); ++i) {
        if (!eqChar(slice[i], pieceReading[i], i + 1 == slice.size())) {
            prefix = false;
            break;
        }
    }
    if (prefix) return true;
    // Suffix match (e.g. extracting "白" from "余白 / よはく" -> "はく")
    const std::size_t shift = pieceReading.size() - slice.size();
    bool suffix = true;
    for (std::size_t i = 0; i < slice.size(); ++i) {
        if (!eqChar(slice[i], pieceReading[shift + i], i + 1 == slice.size())) {
            suffix = false;
            break;
        }
    }
    return suffix;
}

bool MatchPartition(std::wstring_view target, std::size_t pos,
                    const std::vector<std::wstring>& pieces, std::size_t idx) noexcept {
    if (idx == pieces.size()) return pos == target.size();
    const std::size_t remainingPieces = pieces.size() - idx;
    if (pos + remainingPieces > target.size()) return false;
    const std::size_t maxLen = target.size() - pos - (remainingPieces - 1);
    for (std::size_t len = 1; len <= maxLen; ++len) {
        if (SliceMatchesPiece(target.substr(pos, len), pieces[idx])) {
            if (MatchPartition(target, pos + len, pieces, idx + 1)) return true;
        }
    }
    return false;
}

}  // namespace

void ReconstructLearner::Reset() noexcept {
    pendingReading_.clear();
    discardedSurface_.clear();
    assembled_.clear();
    hadBackspace_ = false;
    lastActivityMs_ = 0;
    lastCommitReading_.clear();
    lastCommitOriginalSurface_.clear();
    lastCommitRemaining_.clear();
    lastCommitEdited_ = false;
    lastCommitMs_ = 0;
}

bool ReconstructLearner::Expired(std::uint64_t nowMs) const noexcept {
    return lastActivityMs_ != 0 && nowMs > lastActivityMs_ && (nowMs - lastActivityMs_) > kTimeoutMs;
}

bool ReconstructLearner::IsValidTargetReading(std::wstring_view reading) noexcept {
    if (reading.size() < kMinReadingChars || reading.size() > kMaxReadingChars) return false;
    return IsPureHiraganaOrLong(reading);
}

bool ReconstructLearner::IsValidSurface(std::wstring_view surface, std::wstring_view reading) noexcept {
    if (surface.size() < kMinSurfaceChars || surface.size() > kMaxSurfaceChars) return false;
    if (surface == reading) return false;
    bool hasNonHiragana = false;
    for (wchar_t c : surface) {
        if (c < 0x20 || IsStopPunctuation(c)) return false;
        if (!(c >= 0x3041 && c <= 0x3096) && c != L'ー') hasNonHiragana = true;
    }
    return hasNonHiragana;
}

bool ReconstructLearner::ReadingsCoverTarget(std::wstring_view target,
                                             const std::vector<std::wstring>& pieceReadings) noexcept {
    if (pieceReadings.size() < 2 || pieceReadings.size() > kMaxDistinctPieces) return false;
    const std::wstring normTarget = NormalizeKana(target);
    std::vector<std::wstring> normPieces;
    normPieces.reserve(pieceReadings.size());
    for (const auto& r : pieceReadings) {
        auto n = NormalizeKana(r);
        if (n.empty()) return false;
        normPieces.push_back(std::move(n));
    }
    return MatchPartition(normTarget, 0, normPieces, 0);
}

std::optional<ReconstructLearner::LearnedWord> ReconstructLearner::TryExtract() const {
    if (pendingReading_.empty() || assembled_.empty()) return std::nullopt;
    std::wstring surface;
    surface.reserve(assembled_.size());
    std::vector<std::wstring> distinctReadings;
    std::size_t lastId = 0;
    for (const auto& item : assembled_) {
        surface.push_back(item.ch);
        if (item.pieceId != lastId) {
            distinctReadings.push_back(item.reading);
            lastId = item.pieceId;
        }
    }
    if (surface == discardedSurface_) return std::nullopt;
    if (!IsValidSurface(surface, pendingReading_)) return std::nullopt;
    if (distinctReadings.size() < 2) return std::nullopt;
    if (!ReadingsCoverTarget(pendingReading_, distinctReadings)) return std::nullopt;
    return LearnedWord{pendingReading_, std::move(surface)};
}

void ReconstructLearner::OnCancelComposition(std::wstring_view reading, std::uint64_t nowMs) {
    const std::wstring hira = ToHiragana(reading);
    if (!IsValidTargetReading(hira)) return;
    // If the user was already assembling pieces for an earlier target and
    // simply cancelled a mistyped intermediate piece, keep the outer target!
    if (!pendingReading_.empty() && !Expired(nowMs) && !assembled_.empty()) {
        lastActivityMs_ = nowMs;
        return;
    }
    pendingReading_ = hira;
    discardedSurface_.clear();
    assembled_.clear();
    hadBackspace_ = false;
    lastActivityMs_ = nowMs;
    lastCommitReading_.clear();
    lastCommitOriginalSurface_.clear();
    lastCommitRemaining_.clear();
    lastCommitEdited_ = false;
}

std::optional<ReconstructLearner::LearnedWord> ReconstructLearner::OnCommit(std::wstring_view reading,
                                                                            std::wstring_view surface,
                                                                            std::uint64_t nowMs) {
    if (surface.empty()) return std::nullopt;
    const std::wstring hira = ToHiragana(reading);

    // If the user committed a word, partially backspaced it, and now commits a
    // replacement tail (e.g. 最高 -> BS -> 最 + 校正), promote into active
    // reconstruction before processing this commit.
    if (pendingReading_.empty() && lastCommitEdited_ && !lastCommitReading_.empty() &&
        !lastCommitRemaining_.empty() && (nowMs <= lastCommitMs_ || (nowMs - lastCommitMs_) <= kTimeoutMs)) {
        pendingReading_ = lastCommitReading_;
        discardedSurface_ = lastCommitOriginalSurface_;
        assembled_.clear();
        const std::size_t pid = nextPieceId_++;
        for (wchar_t c : lastCommitRemaining_) {
            assembled_.push_back({c, pid, lastCommitReading_});
        }
        hadBackspace_ = true;
        lastActivityMs_ = nowMs;
        lastCommitEdited_ = false;
    }

    if (!pendingReading_.empty()) {
        if (Expired(nowMs)) {
            Reset();
        } else {
            // Check whether the already-assembled text completes the target
            // BEFORE this new commit (e.g. user built "再校" and now continues
            // typing "をする" or "、").
            const bool stopCommit = std::any_of(surface.begin(), surface.end(), IsStopPunctuation);
            if (auto ready = TryExtract()) {
                // If this commit is punctuation or does not further cover the
                // target, finalize immediately!
                std::vector<std::wstring> extendedReadings;
                std::size_t lastId = 0;
                for (const auto& item : assembled_) {
                    if (item.pieceId != lastId) {
                        extendedReadings.push_back(item.reading);
                        lastId = item.pieceId;
                    }
                }
                if (!hira.empty()) extendedReadings.push_back(hira);
                if (stopCommit || hira.empty() || !ReadingsCoverTarget(pendingReading_, extendedReadings)) {
                    Reset();
                    // Remember this new commit in case the user backspaces it too.
                    if (IsValidTargetReading(hira)) {
                        lastCommitReading_ = hira;
                        lastCommitOriginalSurface_ = std::wstring(surface);
                        lastCommitRemaining_ = std::wstring(surface);
                        lastCommitEdited_ = false;
                        lastCommitMs_ = nowMs;
                    }
                    return ready;
                }
            }
            if (stopCommit || hira.empty()) {
                Reset();
                return std::nullopt;
            }
            const std::size_t pid = nextPieceId_++;
            for (wchar_t c : surface) {
                assembled_.push_back({c, pid, hira});
            }
            lastActivityMs_ = nowMs;
            if (assembled_.size() > kMaxSurfaceChars + 8) {
                Reset();
            }
            return std::nullopt;
        }
    }

    // No active discard yet: record this commit so immediate backspaces can
    // start a reconstruction session automatically.
    if (IsValidTargetReading(hira) && surface.size() <= kMaxSurfaceChars) {
        lastCommitReading_ = hira;
        lastCommitOriginalSurface_ = std::wstring(surface);
        lastCommitRemaining_ = std::wstring(surface);
        lastCommitEdited_ = false;
        lastCommitMs_ = nowMs;
    } else {
        lastCommitReading_.clear();
        lastCommitOriginalSurface_.clear();
        lastCommitRemaining_.clear();
        lastCommitEdited_ = false;
    }
    return std::nullopt;
}

void ReconstructLearner::OnBackspace(std::uint64_t nowMs) {
    if (!pendingReading_.empty()) {
        if (Expired(nowMs)) {
            Reset();
            return;
        }
        if (!assembled_.empty()) {
            const wchar_t tail = assembled_.back().ch;
            assembled_.pop_back();
            // Backspace deletes a full UTF-16 surrogate pair (e.g. Ext-B kanji).
            if (tail >= 0xDC00 && tail <= 0xDFFF && !assembled_.empty() &&
                assembled_.back().ch >= 0xD800 && assembled_.back().ch <= 0xDBFF) {
                assembled_.pop_back();
            }
            hadBackspace_ = true;
            lastActivityMs_ = nowMs;
        }
        return;
    }
    if (!lastCommitReading_.empty() && !lastCommitRemaining_.empty()) {
        if (nowMs > lastCommitMs_ && (nowMs - lastCommitMs_) > kTimeoutMs) {
            Reset();
            return;
        }
        const wchar_t tail = lastCommitRemaining_.back();
        lastCommitRemaining_.pop_back();
        if (tail >= 0xDC00 && tail <= 0xDFFF && !lastCommitRemaining_.empty() &&
            lastCommitRemaining_.back() >= 0xD800 && lastCommitRemaining_.back() <= 0xDBFF) {
            lastCommitRemaining_.pop_back();
        }
        lastCommitEdited_ = true;
        lastCommitMs_ = nowMs;
        if (lastCommitRemaining_.empty()) {
            // User erased the entire just-committed word: treat its reading as
            // discarded and wait for the reconstructed replacement!
            pendingReading_ = lastCommitReading_;
            discardedSurface_ = lastCommitOriginalSurface_;
            assembled_.clear();
            hadBackspace_ = true;
            lastActivityMs_ = nowMs;
            lastCommitReading_.clear();
            lastCommitOriginalSurface_.clear();
            lastCommitEdited_ = false;
        }
    }
}

std::optional<ReconstructLearner::LearnedWord> ReconstructLearner::OnBoundary(std::uint64_t nowMs) {
    std::optional<LearnedWord> result;
    if (!pendingReading_.empty() && !Expired(nowMs)) {
        result = TryExtract();
    }
    Reset();
    return result;
}

}  // namespace tekito::japanese
