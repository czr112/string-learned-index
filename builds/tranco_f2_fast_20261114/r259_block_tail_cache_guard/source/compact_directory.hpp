#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <vector>

namespace local_leaf {

// Zero padding preserves unsigned byte order for unequal codes. Equal codes
// can hide an EOS, a zero byte, or characters past byte eight.
inline std::uint64_t directory_code(std::string_view key) noexcept {
    std::uint64_t word;
    if (key.size() >= sizeof(word)) {
        std::memcpy(&word, key.data(), sizeof(word));
        return __builtin_bswap64(word);
    }
    if (key.size() >= 4) {
        std::uint32_t first, last;
        std::memcpy(&first, key.data(), sizeof(first));
        std::memcpy(&last, key.data() + key.size() - sizeof(last), sizeof(last));
        // The first and last four-byte windows overlap with identical bytes.
        return (std::uint64_t(__builtin_bswap32(first)) << 32) |
            (std::uint64_t(__builtin_bswap32(last)) << (8 * (8 - key.size())));
    }
    if (key.empty()) return 0;
    word = std::uint64_t(static_cast<unsigned char>(key[0])) << 56;
    if (key.size() > 1) word |= std::uint64_t(static_cast<unsigned char>(key[1])) << 48;
    if (key.size() > 2) word |= std::uint64_t(static_cast<unsigned char>(key[2])) << 40;
    return word;
}

template<class FenceAt, class Compare>
std::size_t compact_predecessor(const std::vector<std::uint64_t>& codes,
                                std::string_view key, std::uint64_t code,
                                std::size_t first, std::size_t end,
                                FenceAt fence_at, Compare compare) noexcept {
    // Only fences in [first, end) can match the query code. The preceding
    // block/page (including the sentinel at index 0) covers smaller keys.
    if (first == end) return first - 1;
    const auto begin = first;
    auto count = end - first;
    while (count > 1) {
        const auto half = count / 2;
        first = codes[first + half - 1] <= code ? first + half : first;
        count -= half;
    }
    auto pred = codes[first] <= code ? first : first - 1;
    // Usually the numeric predecessor is already strictly below the query.
    // Resolve the rare equal-prefix run by byte order, including binary keys.
    if (pred >= begin && codes[pred] == code && compare(fence_at(pred), key) > 0) {
        auto lo = begin;
        auto hi = pred;
        while (lo < hi) {
            const auto mid = lo + (hi - lo) / 2;
            if (codes[mid] < code || compare(fence_at(mid), key) <= 0) lo = mid + 1;
            else hi = mid;
        }
        pred = lo - 1;
    }
    return pred;
}

} // namespace local_leaf
