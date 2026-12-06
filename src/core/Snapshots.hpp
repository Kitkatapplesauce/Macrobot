#pragma once
// Keyframe store for rewinding: sorted by tick, bounded, thins the OLD half when full.
#include <algorithm>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace mb {

template <class Handle>
class SnapshotStore {
public:
    struct Entry { uint64_t tick; Handle handle; };
    explicit SnapshotStore(size_t maxEntries = 1024) : max_(std::max<size_t>(maxEntries, 4)) {}

    void setMaxEntries(size_t n) { max_ = std::max<size_t>(n, 4); while (e_.size() > max_) thin(); }

    void put(uint64_t tick, Handle h) {
        auto it = std::lower_bound(e_.begin(), e_.end(), tick, [](const Entry& a, uint64_t t) { return a.tick < t; });
        if (it != e_.end() && it->tick == tick) it->handle = std::move(h);
        else e_.insert(it, Entry{tick, std::move(h)});
        while (e_.size() > max_) thin();
    }
    const Entry* nearestAtOrBefore(uint64_t tick) const {
        auto it = std::upper_bound(e_.begin(), e_.end(), tick, [](uint64_t t, const Entry& a) { return t < a.tick; });
        if (it == e_.begin()) return nullptr;
        return &*(it - 1);
    }
    void truncateAfter(uint64_t tick) {
        e_.erase(std::remove_if(e_.begin(), e_.end(), [&](const Entry& a) { return a.tick > tick; }), e_.end());
    }
    void clear() { e_.clear(); }
    size_t size() const { return e_.size(); }
    const std::vector<Entry>& entries() const { return e_; }
private:
    void thin() {
        const size_t half = e_.size() / 2;
        std::vector<Entry> out; out.reserve(e_.size());
        for (size_t i = 0; i < e_.size(); ++i)
            if (i >= half || i % 2 == 0) out.push_back(std::move(e_[i]));
        e_ = std::move(out);
    }
    std::vector<Entry> e_;
    size_t max_;
};

} // namespace mb
