#pragma once

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace local_leaf {

class SuffixArena {
    struct TailHeader {
        std::uint32_t split;
        std::uint32_t base_capacity;
    };

    std::unique_ptr<char[]> base_;
    std::unique_ptr<char[]> tail_;
    std::uint32_t size_ = 0;
    std::uint32_t capacity_ = 0;

    TailHeader tail_header() const noexcept {
        TailHeader header;
        std::memcpy(&header, tail_.get(), sizeof(header));
        return header;
    }

public:
    struct TailGrowth {
        std::unique_ptr<char[]> bytes;
        std::uint32_t size = 0;
        std::uint32_t capacity = 0;
    };

    SuffixArena() = default;
    SuffixArena(SuffixArena&&) = delete;
    SuffixArena& operator=(SuffixArena&&) = delete;
    std::size_t size() const noexcept { return size_; }
    std::size_t capacity() const noexcept { return capacity_; }
    bool empty() const noexcept { return !size_; }
    bool segmented() const noexcept { return bool(tail_); }
    const char* data() const noexcept { return base_.get(); }
    std::size_t allocation_bytes() const noexcept {
        return std::size_t(capacity_) + (tail_ ? sizeof(TailHeader) : 0);
    }
    std::size_t spare() const noexcept {
        if (!tail_) return capacity_ - size_;
        const auto header = tail_header();
        return (capacity_ - header.base_capacity) - (size_ - header.split);
    }

    const char* at(std::size_t offset) const noexcept {
        if (tail_) {
            const auto split = tail_header().split;
            if (offset >= split) return tail_.get() + sizeof(TailHeader) + (offset - split);
        }
        return base_.get() + offset;
    }

    std::array<std::string_view, 2> segments() const noexcept {
        if (tail_) {
            const auto split = tail_header().split;
            return {std::string_view(base_.get(), split),
                    std::string_view(tail_.get() + sizeof(TailHeader), size_ - split)};
        }
        return {empty() ? std::string_view{} : std::string_view(base_.get(), size_), std::string_view{}};
    }

    std::size_t offset_of(std::string_view view) const noexcept {
        if (view.empty()) return 0;
        const auto start = reinterpret_cast<std::uintptr_t>(view.data());
        std::size_t logical = 0;
        for (const auto segment : segments()) {
            const auto begin = reinterpret_cast<std::uintptr_t>(segment.data());
            if (start >= begin && start - begin <= segment.size() &&
                view.size() <= segment.size() - (start - begin)) return logical + (start - begin);
            logical += segment.size();
        }
        return SIZE_MAX;
    }

    void reserve(std::size_t capacity) {
        if (capacity <= capacity_) return;
        if (capacity > UINT32_MAX) throw std::length_error("suffix arena capacity");
        std::unique_ptr<char[]> next(new char[capacity]);
        auto* destination = next.get();
        for (const auto part : segments()) {
            if (!part.empty()) std::memcpy(destination, part.data(), part.size());
            destination += part.size();
        }
        base_.swap(next);
        tail_.reset();
        capacity_ = static_cast<std::uint32_t>(capacity);
    }

    void append(std::string_view suffix) noexcept {
        assert(suffix.size() <= spare());
        if (suffix.empty()) return;
        auto* destination = tail_ ? tail_.get() + sizeof(TailHeader) + (size_ - tail_header().split)
                                  : base_.get() + size_;
        std::memcpy(destination, suffix.data(), suffix.size());
        size_ += static_cast<std::uint32_t>(suffix.size());
    }

    bool prepare_tail(TailGrowth& growth, std::size_t capacity, std::string_view suffix) const {
        // Preserve the occupied base bytes and account for its unused end.
        // A subsequent growth can consolidate it into a fresh allocation.
        if (tail_ || empty() || suffix.empty() || capacity <= capacity_ ||
            capacity - capacity_ < suffix.size()) return false;
        if (capacity > UINT32_MAX) throw std::length_error("suffix arena capacity");
        const auto length = capacity - capacity_;
        std::unique_ptr<char[]> tail(new char[sizeof(TailHeader) + length]);
        const TailHeader header{size_, capacity_};
        std::memcpy(tail.get(), &header, sizeof(header));
        std::memcpy(tail.get() + sizeof(header), suffix.data(), suffix.size());
        growth = {std::move(tail), static_cast<std::uint32_t>(size_ + suffix.size()),
                  static_cast<std::uint32_t>(capacity)};
        return true;
    }

    void install_tail(TailGrowth& growth) noexcept {
        assert(!tail_ && growth.bytes);
        tail_.swap(growth.bytes);
        size_ = growth.size;
        capacity_ = growth.capacity;
    }

    void swap(SuffixArena& other) noexcept {
        base_.swap(other.base_);
        tail_.swap(other.tail_);
        std::swap(size_, other.size_);
        std::swap(capacity_, other.capacity_);
    }
};

static_assert(sizeof(SuffixArena) == 3 * sizeof(void*));

} // namespace local_leaf
