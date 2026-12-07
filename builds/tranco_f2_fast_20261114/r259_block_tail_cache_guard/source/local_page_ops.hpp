#pragma once
#include "local_page_core.hpp"
#include <array>
#include <cassert>
#include <type_traits>
namespace local_leaf {
struct EditError:std::exception{const char* what()const noexcept override{return "local Page transaction contract";}};
struct LocalEdit{
    static std::uintptr_t arena_address(const Page& p)noexcept{return reinterpret_cast<std::uintptr_t>(p.arena_.data());}
    static std::uintptr_t prefix_address(const Page& p)noexcept{return reinterpret_cast<std::uintptr_t>(p.bm_.borrowed_prefix().data());}
    static std::size_t prefix_length(const Page& p)noexcept{return p.bm_.borrowed_prefix().size();}
    template<class T>static void copy_vector(std::vector<T>& out,const std::vector<T>& in){out.reserve(in.capacity());out.insert(out.end(),in.begin(),in.end());}
    static std::size_t prefix_offset(const Page& p){
        const auto offset = p.arena_.offset_of(p.bm_.borrowed_prefix());
        if (offset == SIZE_MAX) throw EditError();
        return offset;
    }
    static std::unique_ptr<Page> clone(const Page& old){
        const auto offset=prefix_offset(old);auto out=std::unique_ptr<Page>(new Page(Page::DetachedTag{}));
        copy_vector(out->stable_fences_, old.stable_fences_);
        out->arena_.reserve(old.arena_.capacity());
        for (const auto part : old.arena_.segments()) out->arena_.append(part);
        copy_vector(out->directory_codes_,old.directory_codes_);copy_vector(out->block_order_,old.block_order_);
        copy_vector(out->blocks_,old.blocks_);
        copy_vector(out->tail_blocks_,old.tail_blocks_);
        out->region_=old.region_;out->size_=old.size_;
        out->live_suffix_bytes_=old.live_suffix_bytes_;
        out->bm_=old.bm_;const auto prefix=old.bm_.borrowed_prefix();
        out->bm_.rebind_prefix(prefix.empty()?std::string_view{}:std::string_view(out->arena_.at(offset),prefix.size()));
        return out;
    }
    static void grow(Page& p,std::size_t capacity){
        const auto offset=prefix_offset(p);const auto prefix_size=p.bm_.borrowed_prefix().size();
        SuffixArena next;
        next.reserve(std::max(capacity, p.arena_.size()));
        for (const auto part : p.arena_.segments()) next.append(part);
        p.arena_.swap(next);p.bm_.rebind_prefix(prefix_size?std::string_view(p.arena_.at(offset),prefix_size):std::string_view{});
    }
    struct InsertPosition {
        std::string_view suffix;
        std::uint8_t tag = 0;
        std::size_t logical = 0;
        unsigned slot = 0;
        bool fits_prefix = false;
        bool duplicate = false;
        bool split = false;
    };

    static unsigned first_vacant(const Block& block) noexcept {
        // The upper bits stay set in the complement, so a full block returns 16.
        return static_cast<unsigned>(__builtin_ctz(~std::uint32_t(block.occupied)));
    }

    static InsertPosition locate_insert(const Page& page, std::string_view key, std::uint64_t full_code) noexcept {
        InsertPosition pos;
        if (!page.region_.count) return pos;
        const auto& prefix = page.region_.prefix;
        if (!prefix.empty() && (key.size() < prefix.size() ||
            std::memcmp(key.data(), prefix.data(), prefix.size()) != 0)) return pos;
        pos.fits_prefix = true;
        pos.suffix = key.substr(prefix.size());
        const auto code = prefix.empty() ? full_code : directory_code(pos.suffix);
        pos.tag = Page::compact_tag(pos.suffix, code);
        pos.logical = page.compact_block(pos.suffix, code);
        const auto& block = page.block_at(pos.logical);
        pos.split = block.count == 16;
        const auto tags = _mm_load_si128(reinterpret_cast<const __m128i*>(block.tags));
        const auto needle = _mm_set1_epi8(static_cast<char>(pos.tag));
        auto mask = std::uint32_t(_mm_movemask_epi8(_mm_cmpeq_epi8(tags, needle)));
        mask &= block.occupied;
        while (mask) {
            const auto at = static_cast<unsigned>(__builtin_ctz(mask));
            const auto& entry = block.entries[at];
            if (entry.length == pos.suffix.size() && (pos.suffix.empty() ||
                Page::equal_bytes(page.arena_.at(entry.offset), pos.suffix))) {
                pos.slot = at;
                pos.duplicate = true;
                return pos;
            }
            mask &= mask - 1;
        }
        // The stable fences route both occupied and vacant slots in this block.
        pos.slot = first_vacant(block);
        return pos;
    }

    static std::uint64_t* locate_value(Page& page, std::string_view key, std::uint64_t code) noexcept {
        // The compact probe points into this mutable page. The commit check
        // does not move the page or its entries.
        return const_cast<std::uint64_t*>(page.compact_match(key, code));
    }
    using ErasePosition = Page::Slot;

    static ErasePosition locate_erase(const Page& page, std::string_view key, std::uint64_t code) noexcept {
        return page.compact_match<true>(key, code);
    }

    static void order_pair(std::uint64_t& a, std::uint64_t& b) noexcept {
        const auto lower = std::min(a, b);
        b = std::max(a, b);
        a = lower;
    }

    // Odd-even merge network for the sixteen fixed-width split codes.
    template<std::size_t Count, std::size_t Stride>
    static void merge_split_codes(std::uint64_t* first) noexcept {
        if constexpr (2 * Stride < Count) {
            merge_split_codes<Count, 2 * Stride>(first);
            merge_split_codes<Count, 2 * Stride>(first + Stride);
            for (auto i = Stride; i + Stride < Count; i += 2 * Stride)
                order_pair(first[i], first[i + Stride]);
        } else {
            order_pair(first[0], first[Stride]);
        }
    }

    template<std::size_t Count>
    static void order_split_codes(std::uint64_t* first) noexcept {
        if constexpr (Count > 1) {
            order_split_codes<Count / 2>(first);
            order_split_codes<Count / 2>(first + Count / 2);
            merge_split_codes<Count, 1>(first);
        }
    }

    class Insertion {
        SuffixArena arena_;
        SuffixArena::TailGrowth tail_;
        std::vector<Block> blocks_;
        std::vector<Page::Fence> fences_;
        std::vector<std::uint64_t> codes_;
        std::vector<std::uint16_t> order_;
        std::size_t model_prefix_offset_ = 0;
        std::uint8_t tag_ = 0;
        bool expand_tail_ = false;

        template<class T>
        static void prepare_capacity(std::vector<T>& next, const std::vector<T>& live, std::size_t count) {
            if (live.capacity() > live.size()) return;
            next.reserve(count);
            next.insert(next.end(), live.begin(), live.end());
        }

    public:
        void prepare(const Page& page, const InsertPosition& pos, const Page::Geometry& after,
                     std::size_t block_capacity, bool allow_arena_tail = false,
                     bool allow_block_tail = false, bool preserve_slot_cache = false) {
            prepare_arena(page, pos, after, allow_arena_tail);
            if (pos.split) {
                if (page.region_.count == page.block_capacity()) {
                    const bool small_unprefixed = page.region_.prefix.empty() && page.size_ <= 768 &&
                        page.region_.count >= 16 && page.region_.count <= 48;
                    // Keep a cached page contiguous when admitting wide-page growth.
                    const bool wide = page.region_.count >= 48 && !preserve_slot_cache;
                    expand_tail_ = page.region_.tail_start != Page::PageRegion::no_tail ||
                        (allow_block_tail && (wide || small_unprefixed));
                    // Keep the original array and physical IDs when the page
                    // has grown a tail. Only the tail is copied on later growth.
                    if (expand_tail_) {
                        prepare_capacity(blocks_, page.tail_blocks_, block_capacity - page.blocks_.capacity());
                    } else {
                        prepare_capacity(blocks_, page.blocks_, block_capacity);
                    }
                }
                prepare_capacity(fences_, page.stable_fences_, block_capacity);
                prepare_capacity(codes_, page.directory_codes_, block_capacity);
                prepare_capacity(order_, page.block_order_, block_capacity);
            }
        }

        void validate(const Page& page, const InsertPosition& pos, const Page::Geometry& after) {
            if ((arena_.capacity() && (arena_.size() != after.H || arena_.capacity() != after.C)) ||
                (tail_.bytes && (tail_.size != after.H || tail_.capacity != after.C))) {
                throw EditError();
            }
            tag_ = validate_slot(page, pos);
        }

        std::uint32_t commit(Page& page, const InsertPosition& pos, std::uint64_t value,
                             std::array<std::uint8_t, 8>* moved_sources = nullptr) noexcept {
            const auto offset = static_cast<std::uint32_t>(page.arena_.size());
            const auto length = static_cast<std::uint32_t>(pos.suffix.size());
            if (tail_.bytes) {
                page.arena_.install_tail(tail_);
            } else if (arena_.capacity()) {
                const auto prefix_size = page.bm_.borrowed_prefix().size();
                page.arena_.swap(arena_);
                page.bm_.rebind_prefix(prefix_size
                    ? std::string_view(page.arena_.at(model_prefix_offset_), prefix_size)
                    : std::string_view{});
            } else {
                page.arena_.append(pos.suffix);
            }

            auto logical = pos.logical;
            if (pos.split) {
                if (blocks_.capacity()) {
                    if (expand_tail_) {
                        page.region_.tail_start = static_cast<std::uint32_t>(page.blocks_.capacity());
                        page.tail_blocks_.swap(blocks_);
                    } else {
                        page.blocks_.swap(blocks_);
                    }
                }
                if (fences_.capacity()) page.stable_fences_.swap(fences_);
                if (codes_.capacity()) page.directory_codes_.swap(codes_);
                if (order_.capacity()) page.block_order_.swap(order_);

                auto& lower = page.block_at(logical);
                const auto upper_slot = static_cast<std::uint16_t>(page.region_.count);
                auto& upper = page.append_block();
                constexpr std::uint64_t slot_mask = 15;
                std::array<std::uint64_t, 16> order;
                for (unsigned i = 0; i < order.size(); ++i) {
                    order[i] = (directory_code(page.suffix(lower.entries[i])) & ~slot_mask) | i;
                }
                const auto middle = order.begin() + 8;
                order_split_codes<16>(order.data());
                const auto pivot_prefix = *middle & ~slot_mask;
                const auto matches_pivot = [&](std::uint64_t code) {
                    return (code & ~slot_mask) == pivot_prefix;
                };
                if (matches_pivot(order[7]) || matches_pivot(order[9])) {
                    // Other codes are already on the correct side. Partition
                    // the equal-code group using another eight bytes of each key.
                    auto first = middle;
                    while (first != order.begin() && matches_pivot(first[-1])) --first;
                    auto last = middle + 1;
                    while (last != order.end() && matches_pivot(*last)) ++last;
                    constexpr std::size_t known = 7 + sizeof(std::uint64_t);
                    struct Tie {
                        std::uint64_t code;
                        std::string_view rest;
                    };
                    std::array<Tie, 16> tails;
                    for (auto it = first; it != last; ++it) {
                        const auto slot = *it & slot_mask;
                        auto suffix = page.suffix(lower.entries[slot]);
                        suffix.remove_prefix(std::min<std::size_t>(suffix.size(), 7));
                        const auto code = directory_code(suffix);
                        suffix.remove_prefix(std::min(suffix.size(), sizeof(code)));
                        tails[slot] = {code, suffix};
                    }
                    std::nth_element(first, middle, last, [&](std::uint64_t a, std::uint64_t b) {
                        const auto left = a & slot_mask;
                        const auto right = b & slot_mask;
                        if (tails[left].code != tails[right].code) return tails[left].code < tails[right].code;
                        const auto ln = lower.entries[left].length;
                        const auto rn = lower.entries[right].length;
                        if (std::min(ln, rn) <= known) return ln < rn;
                        return compare(tails[left].rest, tails[right].rest) < 0;
                    });
                }
                unsigned moved = 0;
                for (unsigned i = 0; i < 8; ++i) {
                    const auto source = order[8 + i] & slot_mask;
                    upper.entries[i] = lower.entries[source];
                    upper.tags[i] = lower.tags[source];
                    moved |= 1u << source;
                    if (moved_sources) (*moved_sources)[i] = static_cast<std::uint8_t>(source);
                }
                const auto pivot = upper.entries[0];
                const auto pivot_key = page.suffix(pivot);
                const auto pivot_code = directory_code(pivot_key);
                // Inserts below a page's original first fence still route to
                // block zero. Keep that fence below the new split boundary.
                if (logical == 0 && pivot_code <= page.directory_codes_.front() &&
                    compare(pivot_key, page.boundary(page.region_, 0)) <= 0) {
                    page.stable_fences_.front() = {0, 0};
                    page.directory_codes_.front() = 0;
                }
                lower.count = upper.count = 8;
                // Clear the moved slots without renumbering the lower survivors.
                lower.occupied = static_cast<std::uint16_t>(~moved);
                upper.occupied = 0xff;
                lower.needs_scan_sort = upper.needs_scan_sort = true;
                const auto split = std::ptrdiff_t(logical + 1);
                page.stable_fences_.insert(page.stable_fences_.begin() + split, {pivot.offset, pivot.length});
                page.directory_codes_.insert(page.directory_codes_.begin() + split, pivot_code);
                page.block_order_.insert(page.block_order_.begin() + split, upper_slot);
                ++page.region_.count;
                const auto pending_code = directory_code(pos.suffix);
                if (pending_code > pivot_code ||
                    (pending_code == pivot_code && compare(pos.suffix, pivot_key) >= 0)) ++logical;
            }
            auto& block = page.block_at(logical);
            const auto slot = append(block, {offset, length, value}, tag_);
            const auto identifier = page.physical_slot(logical, slot);
            ++page.size_;
            page.live_suffix_bytes_ += length;
            return identifier;
        }

    private:
        void prepare_arena(const Page& page, const InsertPosition& pos, const Page::Geometry& after,
                           bool allow_tail) {
            if (pos.suffix.size() <= page.arena_.spare()) return;
            if (allow_tail && page.arena_.prepare_tail(tail_, after.C, pos.suffix)) return;
            model_prefix_offset_ = prefix_offset(page);
            arena_.reserve(after.C);
            for (const auto part : page.arena_.segments()) arena_.append(part);
            arena_.append(pos.suffix);
        }
    };

    static std::uint8_t validate_slot(const Page& page, const InsertPosition& pos) {
        const auto& block = page.block_at(pos.logical);
        // The stable fence search establishes the block bracket. The SIMD
        // probe verifies duplicates before any allocation or slot edit.
        if (pos.duplicate || pos.split != (block.count == 16)) throw EditError();
        if (pos.split ? pos.slot != 16 : pos.slot >= 16 || (block.occupied & (1u << pos.slot))) {
            throw EditError();
        }
        return pos.tag;
    }

    static void commit_single(Page& page, const InsertPosition& pos, std::uint64_t value, std::uint8_t tag) noexcept {
        const auto offset = static_cast<std::uint32_t>(page.arena_.size());
        const auto length = static_cast<std::uint32_t>(pos.suffix.size());
        page.arena_.append(pos.suffix);
        append_at(page.block_at(pos.logical), pos.slot, {offset, length, value}, tag);
        ++page.size_;
        page.live_suffix_bytes_ += length;
    }

    static void append_at(Block& block, unsigned slot, Entry entry, std::uint8_t tag) noexcept {
        block.entries[slot] = entry;
        block.tags[slot] = tag;
        block.occupied |= static_cast<std::uint16_t>(1u << slot);
        block.needs_scan_sort = true;
        ++block.count;
    }

    static unsigned append(Block& block, Entry entry, std::uint8_t tag) noexcept {
        const auto slot = first_vacant(block);
        append_at(block, slot, entry, tag);
        return slot;
    }

    static Page::Geometry erase_projection(const Page& page, std::size_t length) noexcept {
        auto projected = page.geometry();
        --projected.n;
        projected.L -= length;
        return projected;
    }
    static Page::Geometry erase_projection(const Page& page, const ErasePosition& pos) noexcept {
        return erase_projection(page, page.block_at(pos.block).entries[pos.entry].length);
    }
    static void remove_slot(Page& page, const ErasePosition& pos) noexcept {
        page.erase_slot(pos.block, pos.entry);
    }

    struct AdjacentMerges {
        std::array<std::size_t, 2> left{};
        std::size_t count = 0;
    };
    static AdjacentMerges plan_adjacent_merges(const Page& page, const ErasePosition& erased,
                                               std::size_t limit) noexcept {
        // Retain additional neighboring blocks only on prefix-compressed
        // pages. Other pages keep the previous limit on unused capacity.
        const auto count_before = page.region_.count;
        const auto retained_block_slack = page.region_.prefix.size() >= sizeof(std::uint64_t) ? 4u : 2u;
        if (count_before <= limit || count_before - limit > 2 ||
            page.block_capacity() > limit + retained_block_slack) return {};
        const auto needed = count_before - limit;
        const auto count = [&](std::size_t logical) {
            return page.block_at(logical).count - (logical == erased.block);
        };
        AdjacentMerges result;
        for (std::size_t left = 0; left + 1 < count_before; ++left) {
            if (count(left) + count(left + 1) > 16) continue;
            result.left[result.count++] = left;
            if (result.count == needed) return result;
            ++left;
        }
        return {};
    }
    static void erase_with_merges(Page& page, const ErasePosition& erased, AdjacentMerges plan) noexcept {
        remove_slot(page, erased);
        while (plan.count) {
            const auto left = plan.left[--plan.count];
            const auto right = left + 1;
            auto& destination = page.block_at(left);
            const auto& source = page.block_at(right);
            for (unsigned slots = source.occupied; slots; slots &= slots - 1) {
                const auto i = static_cast<unsigned>(__builtin_ctz(slots));
                append(destination, source.entries[i], source.tags[i]);
            }

            const auto removed = page.block_order_[right];
            page.stable_fences_.erase(page.stable_fences_.begin() + right);
            page.directory_codes_.erase(page.directory_codes_.begin() + right);
            page.block_order_.erase(page.block_order_.begin() + right);
            const auto last = static_cast<std::uint16_t>(page.region_.count - 1);
            if (removed != last) {
                page.physical_block(removed) = page.physical_block(last);
                const auto moved = std::find(page.block_order_.begin(), page.block_order_.end(), last);
                assert(moved != page.block_order_.end());
                *moved = removed;
            }
            page.remove_last_block();
            --page.region_.count;
        }
    }

    class BlockCompaction {
        std::vector<Block> blocks_;
        std::vector<Page::Fence> fences_;
        std::vector<std::uint64_t> codes_;
        std::vector<std::uint16_t> order_;
        blocklearn::BlockModel model_;

    public:
        BlockCompaction(const Page& page, const ErasePosition& erased) {
            const auto count = [&](std::size_t logical) {
                return page.block_at(logical).count - (logical == erased.block);
            };
            // Count groups first so the new block pool reserves only live groups.
            std::size_t groups = 1, used = 0;
            for (std::size_t logical = 0; logical < page.region_.count; ++logical) {
                const auto remaining = count(logical);
                if (used + remaining > 16) {
                    ++groups;
                    used = 0;
                }
                used += remaining;
            }
            blocks_.reserve(groups);
            fences_.reserve(groups);
            codes_.reserve(groups);
            order_.reserve(groups);
            std::vector<std::string_view> training;
            training.reserve(groups);
            for (std::size_t logical = 0; logical < page.region_.count; ++logical) {
                const auto& from = page.block_at(logical);
                if (blocks_.empty() || blocks_.back().count + count(logical) > 16) {
                    order_.push_back(static_cast<std::uint16_t>(blocks_.size()));
                    blocks_.emplace_back();
                    fences_.push_back(page.stable_fences_[logical]);
                    codes_.push_back(page.directory_codes_[logical]);
                    training.push_back(page.boundary(page.region_, logical));
                }
                auto& to = blocks_.back();
                for (unsigned slots = from.occupied; slots; slots &= slots - 1) {
                    const auto slot = static_cast<unsigned>(__builtin_ctz(slots));
                    if (logical != erased.block || slot != erased.entry) {
                        append(to, from.entries[slot], from.tags[slot]);
                    }
                }
            }
            // Training views still refer to the unchanged live suffix arena.
            model_ = blocklearn::BlockModel::fit(training, 1, 7, 8, 1);
        }

        std::size_t block_count() const noexcept { return blocks_.size(); }

        void commit(Page& page, const Page::Geometry& projected) noexcept {
            static_assert(std::is_nothrow_move_assignable<blocklearn::BlockModel>::value,
                          "block model publication must not throw");
            page.blocks_.swap(blocks_);
            std::vector<Block>().swap(page.tail_blocks_);
            page.region_.tail_start = Page::PageRegion::no_tail;
            page.stable_fences_.swap(fences_);
            page.directory_codes_.swap(codes_);
            page.block_order_.swap(order_);
            page.bm_ = std::move(model_);
            page.region_.count = static_cast<std::uint32_t>(projected.B);
            page.size_ = projected.n;
            page.live_suffix_bytes_ = projected.L;
        }
    };

    static void publish(Page& live,Page& detached)noexcept{
        static_assert(std::is_nothrow_move_constructible<blocklearn::BlockModel>::value&&std::is_nothrow_move_assignable<blocklearn::BlockModel>::value,"model swap must not throw");
        live.stable_fences_.swap(detached.stable_fences_);live.arena_.swap(detached.arena_);live.blocks_.swap(detached.blocks_);
        live.tail_blocks_.swap(detached.tail_blocks_);
        live.directory_codes_.swap(detached.directory_codes_);live.block_order_.swap(detached.block_order_);
        std::swap(live.region_,detached.region_);std::swap(live.size_,detached.size_);
        std::swap(live.live_suffix_bytes_,detached.live_suffix_bytes_);
        std::swap(live.bm_,detached.bm_); // Each borrowed view moves with its arena owner.
    }
};
}

