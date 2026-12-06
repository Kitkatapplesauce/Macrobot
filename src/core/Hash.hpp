#pragma once
// FNV-1a 64-bit. Used for state hashes (desync detection) and file checksums.
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace mb {

class Hasher {
public:
    void add(const void* data, size_t n) {
        auto p = static_cast<const unsigned char*>(data);
        for (size_t i = 0; i < n; ++i) { h_ ^= p[i]; h_ *= 1099511628211ull; }
    }
    template <class T> void add(const T& v) {
        static_assert(std::is_trivially_copyable_v<T>);
        add(&v, sizeof(T));
    }
    uint64_t value() const { return h_; }
private:
    uint64_t h_ = 1469598103934665603ull;
};

inline uint64_t fnv1a(const void* d, size_t n) { Hasher h; h.add(d, n); return h.value(); }

} // namespace mb
