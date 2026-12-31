// Requirements: UR-SEG-11, UR-SEG-18
#pragma once

#include <algorithm>
#include <cstdint>
#include <vector>

namespace slideio::processor::detail {

/// The provenance tags of one emitted object: packed level-0 anchors of the
/// objects it derives from, ascending, without duplicates and without -1 (which
/// means none). One tag allocates nothing.
/// Requirements: UR-SEG-11, UR-SEG-18.
class ProvenanceTags {
public:
    /// No tags.
    ProvenanceTags() = default;

    /// The one tag @p tag; none when it is -1.
    explicit ProvenanceTags(int64_t tag) : single_(tag) {}

    /// The @p count entries of @p tags, sorted, duplicates and -1 dropped; none
    /// when @p count is not positive, and @p tags is then not read.
    ProvenanceTags(const int64_t* tags, int32_t count) {
        if (count == 1) {
            single_ = tags[0];
            return;
        }
        if (count <= 0) {
            return;
        }
        many_.assign(tags, tags + count);
        many_.erase(std::remove(many_.begin(), many_.end(), int64_t{-1}), many_.end());
        std::sort(many_.begin(), many_.end());
        many_.erase(std::unique(many_.begin(), many_.end()), many_.end());
        if (many_.size() == 1) {
            single_ = many_.front();
        }
        if (many_.size() < 2) {
            many_.clear();
        }
    }

    /// The number of tags.
    int32_t count() const noexcept {
        return many_.empty() ? (single_ == -1 ? 0 : 1) : static_cast<int32_t>(many_.size());
    }

    /// count() entries, ascending; null when there are none. Valid while this
    /// value lives and is not assigned to.
    const int64_t* data() const noexcept {
        if (!many_.empty()) {
            return many_.data();
        }
        return single_ == -1 ? nullptr : &single_;
    }

    /// The smallest tag; -1 when there are none.
    int64_t first() const noexcept { return many_.empty() ? single_ : many_.front(); }

    /// Whether there are no tags.
    bool empty() const noexcept { return count() == 0; }

    /// Equality by value: the same tags.
    bool operator==(const ProvenanceTags& other) const noexcept {
        return single_ == other.single_ && many_ == other.many_;
    }
    /// The negation of operator==.
    bool operator!=(const ProvenanceTags& other) const noexcept { return !(*this == other); }

private:
    int64_t single_ = -1;        ///< The one tag when count() == 1, else -1.
    std::vector<int64_t> many_;  ///< Used when count() >= 2.
};

} // namespace slideio::processor::detail
