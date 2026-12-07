#include "bm_arena_query_work.hpp"
#pragma once
// BM integration: frozen physical slots and CRC; original upstream BlockModel, byte-fence correction.
#include "static_physical_index.hpp"
#include "block_model.h"
#include "compact_directory.hpp"
#include "suffix_arena.hpp"
#include <array>
#include <memory>
#include <numeric>
#include <type_traits>

namespace local_tx { class Index; }

namespace local_leaf {
struct RebuildReasons {
    std::uint64_t page_full=0,prefix_change=0,slot_full=0,arena_short=0,duplicates=0,inserted=0,block_splits=0;
};
inline RebuildReasons& reasons() { static RebuildReasons r; return r; }

using static_physical::Row;
using static_physical::Entry;
using static_physical::Block;
using static_physical::Run;
using static_physical::Segment;
using static_physical::Window;
using static_physical::Region;
struct Work:static_physical::Work {
    std::uint64_t bm_calls=0,bm_raw_blocks=0,bm_proposal_blocks=0,bm_boundary_compares=0,bm_outside=0,bm_local_searches=0;
};
using static_physical::Memory;
using static_physical::Lookup;
using static_physical::compare;
using static_physical::coordinate;
using static_physical::digest8;
using static_physical::common_prefix;
using static_physical::string_heap;
using static_physical::fingerprint;

enum class LocationState { empty, prefix_rejected, candidates, exact_predecessor };
struct Location {
    LocationState state=LocationState::empty;
    std::size_t region=SIZE_MAX;
    std::uint32_t begin=0, end=0; // region-local half-open block range
    bool prefix_verified=false;
};
struct BuildIdentity {
    std::string_view layout="s3-static16-v1", encoding="suffix-7x9-v1";
    std::string_view model="s3-collision-gap-segments-v1";
    std::size_t region_keys;
    std::uint32_t block_entries=16, coordinate_symbols=7, certificate_target=3;
};
class Page {
    friend class local_tx::Index;
    friend struct ArenaRelocation;
    friend struct LocalEdit;
/* DETACHED_F1_BEGIN */
    friend struct DetachedFactory;
    struct DetachedTag {};
    explicit Page(DetachedTag) {}

/* DETACHED_F1_END */

    struct Fence {std::uint32_t offset,length;};
    std::vector<Fence> stable_fences_;
    std::vector<std::uint64_t> directory_codes_;
    std::vector<std::uint16_t> block_order_;
    SuffixArena arena_;
    // Physical payload stays in insertion order. A split moves directory slots only.
    std::vector<Block> blocks_;
    struct PageRegion {
        static constexpr std::uint32_t first = 0;
        static constexpr std::uint32_t no_tail = UINT32_MAX;
        std::uint32_t count = 0;
        std::uint32_t tail_start = no_tail;
        std::string prefix;
    };
    // A Page is one region. Keep its prefix next to the block directory so a
    // lookup can read both directly after following the root's page pointer.
    PageRegion region_{};
    std::vector<Block> tail_blocks_;
    std::size_t size_=0, live_suffix_bytes_=0;
    // Its prefix view borrows immutable fence bytes in the reserved arena.
    blocklearn::BlockModel bm_;

    std::string_view suffix(const Entry& e) const {
        // Keep a valid address for a zero-byte arena, e.g. a singleton empty key.
        return std::string_view(arena_.empty()?"":arena_.at(e.offset),e.length);
    }
    std::string_view boundary(const PageRegion& r,std::size_t block) const {
        const auto& f=stable_fences_[r.first+block];
        return std::string_view(arena_.empty()?"":arena_.at(f.offset),f.length);
    }

    const Block& physical_block(std::size_t id) const noexcept {
        return id < region_.tail_start ? blocks_[id] : tail_blocks_[id - region_.tail_start];
    }
    Block& physical_block(std::size_t id) noexcept {
        return const_cast<Block&>(static_cast<const Page&>(*this).physical_block(id));
    }
    const Block& block_at(std::size_t logical) const noexcept {
        return physical_block(block_order_[logical]);
    }
    Block& block_at(std::size_t logical) noexcept {
        return physical_block(block_order_[logical]);
    }
    std::size_t block_capacity() const noexcept {
        return blocks_.capacity() + tail_blocks_.capacity();
    }
    Block& append_block() noexcept {
        if (blocks_.size() < blocks_.capacity()) return blocks_.emplace_back();
        return tail_blocks_.emplace_back();
    }
    void remove_last_block() noexcept {
        if (tail_blocks_.empty()) blocks_.pop_back();
        else tail_blocks_.pop_back();
    }
    static std::uint8_t compact_tag(std::string_view key, std::uint64_t code) noexcept {
        // Reuse the routing word. A middle and trailing word spread tags
        // across long common prefixes. A matching tag still compares the key.
        auto crc = _mm_crc32_u64(0x9e3779b9U ^ key.size(), code);
        if (key.size() > 23) {
            std::uint64_t middle;
            std::memcpy(&middle, key.data() + key.size() / 2 - 4, sizeof(middle));
            crc = _mm_crc32_u64(crc, middle);
        }
        if (key.size() > 8) {
            std::uint64_t tail;
            std::memcpy(&tail, key.data() + key.size() - sizeof(tail), sizeof(tail));
            crc = _mm_crc32_u64(crc, tail);
        }
        return static_cast<std::uint8_t>(crc);
    }

    static bool equal_bytes(const char* stored, std::string_view key) noexcept {
        // Two short fixed-width reads avoid the out-of-line memcmp for the
        // most common suffix lengths. Both windows stay inside the key.
        if (key.size() >= 8 && key.size() <= 16) {
            std::uint64_t a, b, tail_a, tail_b;
            const auto tail = key.size() - 8;
            std::memcpy(&a, stored, 8);
            std::memcpy(&b, key.data(), 8);
            std::memcpy(&tail_a, stored + tail, 8);
            std::memcpy(&tail_b, key.data() + tail, 8);
            return ((a ^ b) | (tail_a ^ tail_b)) == 0;
        }
        return std::memcmp(stored, key.data(), key.size()) == 0;
    }

    [[gnu::noinline]] static bool equal_long_lookup_bytes(const char* stored, std::string_view key) noexcept {
        const auto load = [](const char* p) {
            return _mm_loadu_si128(reinterpret_cast<const __m128i*>(p));
        };
        const auto difference = [&](std::size_t at) {
            return _mm_xor_si128(load(stored + at), load(key.data() + at));
        };
        // Two overlapping 48-byte windows cover suffixes of 65 through 96 bytes.
        const auto tail = key.size() - 48;
        const auto head = _mm_or_si128(_mm_or_si128(difference(0), difference(16)), difference(32));
        const auto end = _mm_or_si128(_mm_or_si128(difference(tail), difference(tail + 16)), difference(tail + 32));
        const auto changed = _mm_or_si128(head, end);
        return _mm_testz_si128(changed, changed) != 0;
    }

    static bool equal_lookup_bytes(const char* stored, std::string_view key) noexcept {
        if (key.size() <= 16 || key.size() > 64) {
            if (key.size() > 64 && key.size() <= 96) return equal_long_lookup_bytes(stored, key);
            return equal_bytes(stored, key);
        }
        const auto load = [](const char* p) {
            return _mm_loadu_si128(reinterpret_cast<const __m128i*>(p));
        };
        const auto tail = key.size() - 16;
        const auto difference = [&](std::size_t at) {
            return _mm_xor_si128(load(stored + at), load(key.data() + at));
        };
        auto changed = _mm_or_si128(difference(0), difference(tail));
        if (key.size() > 32) {
            // Overlapping 32-byte windows cover every byte without reading
            // beyond either string.
            changed = _mm_or_si128(changed, _mm_or_si128(difference(16), difference(tail - 16)));
        }
        return _mm_testz_si128(changed, changed) != 0;
    }
    void add_initial_fence(Fence fence) {
        stable_fences_.push_back(fence);
        directory_codes_.push_back(directory_code(suffix(Entry{fence.offset, fence.length, 0})));
        block_order_.push_back(static_cast<std::uint16_t>(blocks_.size() - 1));
    }
    void reserve_blocks(std::size_t count) {
        blocks_.reserve(count);
        stable_fences_.reserve(count);
        directory_codes_.reserve(count);
        block_order_.reserve(count);
    }



    std::uint32_t directory_block(const PageRegion& r,std::string_view s,Work* work,
                                  Window range) const {
        std::uint32_t lo=range.lo,hi=range.hi+1;
        while(lo<hi) {
            if(work)++work->directory_steps;
            const auto mid=lo+(hi-lo)/2;
            if(compare(boundary(r,mid),s)<=0)lo=mid+1;else hi=mid;
        }
        return lo>range.lo?lo-1:range.lo;
    }
    std::uint32_t directory_block(const PageRegion& r,std::string_view s,Work* work) const {
        return directory_block(r,s,work,{0,r.count-1});
    }
    std::size_t compact_block(std::string_view s, std::uint64_t code) const noexcept {
        if (directory_codes_.size() <= 1) return 0;
        return compact_predecessor(directory_codes_, s, code, 1, directory_codes_.size(),
            [&](std::size_t at) { return boundary(region_, at); }, compare);
    }
    template<bool Correct,bool Directory> Location locate_bm(std::string_view key,Work* work)const {
        if (!region_.count) return {};
        const auto& r = region_;
        if(key.size()<r.prefix.size()||compare(key.substr(0,r.prefix.size()),r.prefix)!=0) {
            if(work)++work->rejected;
            return {LocationState::prefix_rejected,0,0,0,false};
        }
        const auto suffix=key.substr(r.prefix.size());
        if constexpr(Directory) {
            const auto b=directory_block(r,suffix,work);
            return {LocationState::exact_predecessor,0,b,b+1,true};
        }else {
            // An upstream training radius is a proposal, not an absent-key certificate.
            if(work)++work->bm_calls;
            const auto proposed=bm_.window(suffix);
            if (proposed.first >= proposed.last) throw std::logic_error("invalid upstream window");
            // Removing blocks can leave a training window beyond the live
            // directory. Clamp the proposal before the exact fence checks.
            const auto hi = static_cast<std::uint32_t>(std::min<std::size_t>(proposed.last, r.count));
            const auto first = static_cast<std::uint32_t>(std::min<std::size_t>(proposed.first, hi - 1));
            const auto lo = first ? first - 1 : 0;
            if(work){work->bm_raw_blocks+=proposed.last-proposed.first;work->bm_proposal_blocks+=hi-lo;}
            const auto boundary_compare=[&](std::uint32_t b) {
                if(work)++work->bm_boundary_compares;
                return compare(boundary(r,b),suffix);
            };
            const bool too_left=lo&&boundary_compare(lo)>0;
            const bool too_right=hi<r.count&&boundary_compare(hi)<=0;
            if(too_left||too_right) {
                bm_arena_query_work::fallback();
                if(work){++work->bm_outside;++work->fallback;}
                // Search only the proven complementary side; base remains a full-directory control.
                std::uint32_t b;
                if constexpr(Correct)b=directory_block(r,suffix,work,too_left?Window{0,lo-1}:Window{hi,r.count-1});
                else b=directory_block(r,suffix,work);
                return {LocationState::exact_predecessor,0,b,b+1,true};
            }
            if constexpr(Correct) {
                if(work)++work->bm_local_searches;
                const auto b=directory_block(r,suffix,work,{lo,hi-1});
                return {LocationState::exact_predecessor,0,b,b+1,true};
            }else {
                return {LocationState::candidates,0,lo,hi,true};
            }
        }
    }
    // Both strategies enter the same complete-key verifier. Locations are produced
    // and consumed in one query; callers cannot submit an arbitrary saved range.
    std::optional<std::uint64_t> verify_range(std::string_view key,const Location& range,Work* work) const {
        if(range.state==LocationState::empty||range.state==LocationState::prefix_rejected)return {};
        const auto& r=region_;
        if(!range.prefix_verified||range.begin>=range.end||range.end>r.count)
            throw std::logic_error("invalid physical range");
        const auto s=key.substr(r.prefix.size());
        const auto tag=compact_tag(s, directory_code(s));
        std::size_t visited=0;
        for(std::uint32_t b=range.begin;b<range.end;++b) {
            const auto& block=block_at(r.first+b);++visited;
            const auto bytes=_mm_load_si128(reinterpret_cast<const __m128i*>(block.tags));
            std::uint32_t mask=static_cast<std::uint32_t>(_mm_movemask_epi8(
                _mm_cmpeq_epi8(bytes,_mm_set1_epi8(static_cast<char>(tag)))));
            mask &= block.occupied;
            while(mask) {
                const auto& e=block.entries[__builtin_ctz(mask)];mask&=mask-1;
                if(e.length!=s.size())continue;
                if(work)++work->exact;
                if(compare(suffix(e),s)==0) {
                    if(work){work->blocks+=visited;work->entered.push_back(visited);}
                    return e.value;
                }
            }
        }
        if(work){work->blocks+=visited;work->entered.push_back(visited);}return {};
    }
    template<Lookup Policy>
    std::optional<std::uint64_t> find_impl(std::string_view key,Work* work) const {
        if(work)++work->queries;
        return verify_range(key,locate_blocks<Policy>(key,work),work);
    }
public:
    template<class InputRow> explicit Page(const std::vector<InputRow>& rows, std::size_t occupancy = 15,
                                           std::size_t initial_arena_cap = 0)
        : Page(rows.data(), rows.size(), occupancy, initial_arena_cap) {}

    template<class InputRow> Page(const InputRow* rows, std::size_t count, std::size_t occupancy,
                                  std::size_t initial_arena_cap, bool dense_initial_load = false)
        : Page(rows, count, occupancy, initial_arena_cap, dense_initial_load, Order::verify) {}

private:
    enum class Order { verify, checked };
    template<class InputRow> Page(const InputRow* rows, std::size_t count, std::size_t occupancy,
                                  std::size_t initial_arena_cap, bool dense_initial_load, Order order) {
        if (count > 2048 || (occupancy != 15 && occupancy != 16)) {
            throw std::invalid_argument("page size/occupancy");
        }
        if (order == Order::verify) {
            for (std::size_t i = 0; i < count; ++i) {
                if (rows[i].key.size() > UINT32_MAX) throw std::length_error("key exceeds 32-bit implementation limit");
                if (i && compare(rows[i - 1].key, rows[i].key) >= 0)
                    throw std::invalid_argument("sorted unique rows required");
            }
        }
        auto fill = initial_arena_cap && !dense_initial_load ? std::size_t(12) : occupancy;
        size_ = count;
        if (!count) {
            bm_ = blocklearn::BlockModel::fit({}, 1, 7, 8, 1);
            return;
        }
        const auto prefix_bytes = common_prefix(rows[0].key, rows[count - 1].key);
        region_.prefix = rows[0].key.substr(0, prefix_bytes);
        std::size_t bytes = 0;
        for (std::size_t i = 0; i < count; ++i) {
            const auto n = rows[i].key.size() - prefix_bytes;
            if (n > UINT32_MAX - bytes) throw std::length_error("32-bit suffix arena limit");
            bytes += n;
        }
        const auto capacity_limit = std::min<std::size_t>(initial_arena_cap, UINT32_MAX);
        auto reserve = !dense_initial_load && bytes < capacity_limit
            ? bytes + std::min(bytes / 4, capacity_limit - bytes) : bytes;
        if (initial_arena_cap && !dense_initial_load) {
            constexpr std::size_t lower_fill = 10;
            constexpr auto bytes_per_block = sizeof(Block) + sizeof(Fence) +
                sizeof(std::uint64_t) + sizeof(std::uint16_t);
            const auto normal_blocks = (count + fill - 1) / fill;
            const auto spread_blocks = (count + lower_fill - 1) / lower_fill;
            const auto headroom = reserve - bytes;
            auto extra_bytes = (spread_blocks - normal_blocks) * bytes_per_block;
            // Spread the rows within the existing reserve. Keep enough
            // suffix space for early appends where a slightly denser page fits.
            if (extra_bytes && extra_bytes + bytes / 16 <= headroom) {
                fill = lower_fill;
                if (prefix_bytes == 0 && headroom - extra_bytes < bytes / 8) {
                    constexpr std::size_t middle_fill = 11;
                    const auto middle_blocks = (count + middle_fill - 1) / middle_fill;
                    const auto middle_bytes = (middle_blocks - normal_blocks) * bytes_per_block;
                    if (middle_bytes + bytes / 8 <= headroom) {
                        fill = middle_fill;
                        extra_bytes = middle_bytes;
                    }
                }
                reserve -= extra_bytes;
            }
        }
        arena_.reserve(reserve);
        reserve_blocks((count + fill - 1) / fill);
        live_suffix_bytes_ = bytes;
        for (std::size_t i = 0; i < count;) {
            auto& block = blocks_.emplace_back();
            while (i < count && block.count < fill) {
                const auto suffix = std::string_view(rows[i].key).substr(prefix_bytes);
                block.entries[block.count] = {static_cast<std::uint32_t>(arena_.size()),
                    static_cast<std::uint32_t>(suffix.size()), rows[i].value};
                block.tags[block.count] = compact_tag(suffix, directory_code(suffix));
                arena_.append(suffix);
                ++block.count;
                ++i;
            }
            block.occupied = static_cast<std::uint16_t>((1u << block.count) - 1);
            add_initial_fence({block.entries[0].offset, block.entries[0].length});
        }
        region_.count = static_cast<std::uint32_t>(blocks_.size());
        std::vector<std::string_view> training;
        training.reserve(region_.count);
        for (std::uint32_t b = 0; b < region_.count; ++b) training.push_back(boundary(region_, b));
        bm_ = blocklearn::BlockModel::fit(training, 1, 7, 8, 1);
    }
public:
    Page(const Page&)=delete;Page& operator=(const Page&)=delete;
    Page(Page&&)=delete;Page& operator=(Page&&)=delete;
    BuildIdentity build_identity()const {return {"s3-static16-v1","upstream-BM-7x9-v1","BlockModel-fence-1-7-8-1",2048};}
    // Shape validation is also exposed for diagnostics; it is not a proof that an
    // arbitrary caller-created range belongs to a query. No lookup accepts one.
    void validate_location(const Location& p)const {
        if(p.state==LocationState::empty) {
            if(region_.count||p.region!=SIZE_MAX||p.begin||p.end||p.prefix_verified)
                throw std::logic_error("invalid empty location");
            return;
        }
        if (p.region || !region_.count) throw std::logic_error("invalid region identity");
        const auto& r = region_;
        if(r.first>block_count()||r.count>block_count()-r.first)
            throw std::logic_error("invalid global block bounds");
        if(p.state==LocationState::prefix_rejected) {
            if(p.begin||p.end||p.prefix_verified)throw std::logic_error("invalid rejection");
            return;
        }
        if(p.state!=LocationState::candidates&&p.state!=LocationState::exact_predecessor)
            throw std::logic_error("unknown location state");
        if(!p.prefix_verified||p.begin>=p.end||p.end>r.count)
            throw std::logic_error("invalid physical range");
        if(p.state==LocationState::exact_predecessor&&p.end-p.begin!=1)
            throw std::logic_error("non-singleton exact location");
    }
    template<Lookup Policy> Location locate_blocks(std::string_view key,Work* work=nullptr)const {
        if constexpr(Policy==Lookup::directory)return locate_bm<true,true>(key,work);
        return locate_bm<true,false>(key,work);
    }
    // Independent byte-fence reference checks every prediction, not just successful hits.
    void check_window(std::string_view key)const {
        if (!region_.count) return;
        const auto exact=locate_bm<true,true>(key,nullptr);
        for(const bool corrected:{false,true}) {
            const auto found=corrected?locate_bm<true,false>(key,nullptr):locate_bm<false,false>(key,nullptr);
            validate_location(found);
            if(found.state==LocationState::prefix_rejected)continue;
            if(found.begin>exact.begin||found.end<=exact.begin)throw std::logic_error("BM correction excludes byte predecessor");
        }
    }
    std::optional<std::uint64_t> find_model(std::string_view k,Work* w=nullptr)const{return find_impl<Lookup::learned>(k,w);}
    std::optional<std::uint64_t> find_directory(std::string_view k,Work* w=nullptr)const{return find_impl<Lookup::directory>(k,w);}
    std::optional<std::uint64_t> find_hybrid(std::string_view k,Work* w=nullptr)const{return find_impl<Lookup::wide_directory>(k,w);}
private:
    struct ScanStart {
        std::uint32_t block;
        unsigned slot;
    };

    std::optional<ScanStart> scan_start_for_slot(std::uint32_t identifier) const noexcept {
        const auto physical = identifier >> 4;
        // The physical ID identifies the logical block only when this
        // position still maps to itself. Edits can reorder the directory.
        if (physical >= block_order_.size() || block_order_[physical] != physical ||
            physical_block(physical).needs_scan_sort) return {};
        return ScanStart{physical, identifier & 15u};
    }

    template<class OutputRow>
    void append_scan_from(std::string_view lower, std::size_t limit,
                          std::vector<OutputRow>& out, std::optional<ScanStart> start) const {
        const auto& r = region_;
        if (out.size() >= limit || !r.count) return;
        const auto full_compare = [&](const Entry& entry) {
            const auto length = std::min(lower.size(), r.prefix.size());
            const auto order = length ? std::memcmp(r.prefix.data(), lower.data(), length) : 0;
            if (order) return order;
            if (lower.size() < r.prefix.size()) return 1;
            return compare(suffix(entry), lower.substr(r.prefix.size()));
        };
        std::uint32_t first = 0;
        unsigned skip_slots = 0;
        bool seek = !lower.empty() && !start;
        if (start) {
            first = start->block;
            skip_slots = (1u << start->slot) - 1;
        } else if (seek) {
            std::uint32_t lo = 0, hi = r.count;
            while (lo < hi) {
                const auto mid = lo + (hi - lo) / 2;
                if (compare_boundary(r, mid, lower) <= 0) lo = mid + 1;
                else hi = mid;
            }
            first = lo ? lo - 1 : 0;
        }
        for (auto b = first; b < r.count; ++b) {
            const auto& block = block_at(r.first + b);
            std::array<unsigned, 16> order;
            const bool sort_slots = block.needs_scan_sort;
            if (sort_slots) {
                auto next = order.begin();
                for (unsigned slots = block.occupied; slots; slots &= slots - 1)
                    *next++ = static_cast<unsigned>(__builtin_ctz(slots));
                std::sort(order.begin(), order.begin() + block.count, [&](unsigned a, unsigned b) {
                    return compare(suffix(block.entries[a]), suffix(block.entries[b])) < 0;
                });
            }
            unsigned occupied = block.occupied & ~skip_slots;
            skip_slots = 0;
            for (std::uint32_t i = 0; occupied; ++i) {
                const auto slot = sort_slots ? order[i] : static_cast<unsigned>(__builtin_ctz(occupied));
                occupied &= occupied - 1;
                const auto& entry = block.entries[slot];
                if (seek && full_compare(entry) < 0) continue;
                seek = false;

                const auto tail = suffix(entry);
                auto& row = out.emplace_back();
                if (r.prefix.empty()) {
                    row.key.assign(tail);
                } else {
                    row.key.reserve(r.prefix.size() + tail.size());
                    row.key.append(r.prefix);
                    row.key.append(tail);
                }
                row.value = entry.value;
                if (out.size() == limit) return;
            }
        }
    }
public:
    template<class OutputRow>
    void append_scan(std::string_view lower, std::size_t limit,
                     std::vector<OutputRow>& out) const {
        append_scan_from(lower, limit, out, {});
    }
    std::vector<Row> scan(std::string_view lower, std::size_t limit) const {
        std::vector<Row> out;
        out.reserve(std::min(size_, limit));
        append_scan(lower, limit, out);
        return out;
    }
    struct Geometry { std::size_t n,L,H,C,B; };
    bool fits_append(std::size_t suffix_bytes) const noexcept {
        return size_ < 2048 && suffix_bytes <= arena_.spare();
    }
    Geometry geometry() const noexcept {
        return {size_, live_suffix_bytes_, arena_.size(), arena_.capacity(), region_.count};
    }
    bool prefix_owned() const noexcept {
        const auto p=bm_.borrowed_prefix();
        if(p.empty())return true;
        return arena_.offset_of(p) != SIZE_MAX;
    }
    std::size_t size()const{return size_;}
    std::string_view page_prefix() const noexcept { return region_.prefix; }
    std::size_t lookup_scratch_bound() const noexcept {
        if (region_.prefix.empty()) return 0;
        return 2 * (region_.prefix.size() + arena_.size()) + 1;
    }
    template<bool PositionsOnly = false, class Visitor>
    void visit_slots(Visitor visitor) const {
        std::string key;
        for (std::uint32_t b = 0; b < region_.count; ++b) {
            const auto& block = physical_block(b);
            for (unsigned slots = block.occupied; slots; slots &= slots - 1) {
                const auto slot = static_cast<unsigned>(__builtin_ctz(slots));
                const auto identifier = (b << 4) | slot;
                if constexpr (PositionsOnly) {
                    visitor(identifier);
                } else if (region_.prefix.empty()) {
                    visitor(suffix(block.entries[slot]), identifier);
                } else {
                    key.assign(region_.prefix);
                    key.append(suffix(block.entries[slot]));
                    visitor(std::string_view(key), identifier);
                }
            }
        }
    }
    struct SlotView {
        std::string_view prefix;
        const Block* blocks;
        const char* arena;

        static bool equal(const char* stored, std::string_view key) noexcept {
            return equal_lookup_bytes(stored, key);
        }
        static bool equal_prefix(const char* query, std::string_view prefix) noexcept {
            if (prefix.size() >= 4 && prefix.size() <= 8) {
                // These windows cover the prefix without reading its terminator.
                const auto tail = prefix.size() - sizeof(std::uint32_t);
                std::uint32_t first, last, query_first, query_last;
                std::memcpy(&first, prefix.data(), sizeof(first));
                std::memcpy(&last, prefix.data() + tail, sizeof(last));
                std::memcpy(&query_first, query, sizeof(query_first));
                std::memcpy(&query_last, query + tail, sizeof(query_last));
                return ((first ^ query_first) | (last ^ query_last)) == 0;
            }
            return equal_lookup_bytes(query, prefix);
        }
        template<class SuffixAt>
        static const std::uint64_t* match_entry(std::string_view prefix, const Entry& entry,
                                                std::string_view key, SuffixAt suffix_at) noexcept {
            if (key.size() != prefix.size() + entry.length) return nullptr;
            if (!prefix.empty() && !equal_prefix(key.data(), prefix)) return nullptr;
            key.remove_prefix(prefix.size());
            if (key.empty() || equal_lookup_bytes(suffix_at(entry.offset), key)) return &entry.value;
            return nullptr;
        }
        const std::uint64_t* match(std::string_view key, std::uint32_t identifier) const noexcept {
            return match_entry(prefix, blocks[identifier >> 4].entries[identifier & 15], key,
                               [&](std::uint32_t offset) { return arena + offset; });
        }
        std::optional<std::uint64_t> find(std::string_view key, std::uint32_t identifier) const noexcept {
            if (const auto* value = match(key, identifier)) return *value;
            return {};
        }
    };
    SlotView slot_view() const noexcept { return {region_.prefix, blocks_.data(), arena_.data()}; }
    const std::uint64_t* match_physical_slot(std::string_view key, std::uint32_t identifier) const noexcept {
        const auto block = identifier >> 4;
        if (block >= region_.count) return nullptr;
        const auto& physical = physical_block(block);
        if (!(physical.occupied & (1u << (identifier & 15)))) return nullptr;
        return SlotView::match_entry(region_.prefix, physical.entries[identifier & 15], key,
                                     [&](std::uint32_t offset) { return arena_.at(offset); });
    }
    std::uint32_t physical_slot(std::size_t logical, unsigned entry) const noexcept {
        return (std::uint32_t(block_order_[logical]) << 4) | entry;
    }
    std::size_t segment_count()const{return bm_.segment_count();}
    std::size_t block_count() const noexcept { return blocks_.size() + tail_blocks_.size(); }
    bool training_certified()const{return bm_.certified();}
    Memory memory()const {
        Memory m;m.object=sizeof(*this);m.routing=stable_fences_.capacity()*sizeof(Fence);m.arena=arena_.allocation_bytes();m.blocks=block_capacity()*sizeof(Block);
        m.routing+=directory_codes_.capacity()*sizeof(std::uint64_t)+block_order_.capacity()*sizeof(std::uint16_t);
        m.prefixes = string_heap(region_.prefix);
        m.model+=bm_.owned_bytes();return m;
    }
    std::size_t verify_model_probes()const {
        std::size_t checks=0;
        const auto& r = region_;
        for (std::uint32_t b = 0; b < r.count; ++b) {
            const auto k=r.prefix+std::string(boundary(r,b));
            check_window(k);check_window(k+std::string(1,'\0'));check_window(k+"~");checks+=3;
            if(!k.empty()){check_window(std::string_view(k).substr(0,k.size()-1));++checks;}
        }
        return checks;
    }
private:

    int compare_boundary(const PageRegion& r,std::uint32_t b,std::string_view key)const {
        const auto n=std::min(key.size(),r.prefix.size());
        const int c=n?std::memcmp(r.prefix.data(),key.data(),n):0;
        if(c)return c;
        if(key.size()<r.prefix.size())return 1;
        return compare(boundary(r,b),key.substr(r.prefix.size()));
    }
    struct Slot {std::uint32_t block=0,entry=0;bool found=false;};
    Slot seek(std::string_view key)const {
        const auto location=locate_blocks<Lookup::learned>(key);
        if(!location.prefix_verified)return {};
        const auto s=key.substr(region_.prefix.size());const auto tag=compact_tag(s, directory_code(s));
        for(auto b=location.begin;b<location.end;++b) {
            const auto& block=block_at(b);
            const auto tags=_mm_load_si128(reinterpret_cast<const __m128i*>(block.tags));
            auto mask=std::uint32_t(_mm_movemask_epi8(_mm_cmpeq_epi8(tags,_mm_set1_epi8(static_cast<char>(tag)))));
            mask &= block.occupied;
            while(mask) {
                const auto i=std::uint32_t(__builtin_ctz(mask));mask&=mask-1;
                if(block.entries[i].length==s.size()&&compare(suffix(block.entries[i]),s)==0)return {b,i,true};
            }
        }
        return {};
    }
    void erase_entry(Block& block, unsigned slot) noexcept {
        live_suffix_bytes_ -= block.entries[slot].length;
        block.occupied &= static_cast<std::uint16_t>(~(1u << slot));
        --block.count;
        --size_;
    }
    void erase_slot(std::size_t logical, unsigned slot) noexcept {
        erase_entry(block_at(logical), slot);
    }
public:
    // Read-only validation overlay: no fields, no calls from product operations.
    std::size_t arena_spare_for_testing()const{return arena_.spare();}
    std::string_view borrowed_key_for_testing(std::string_view key)const {
        if(!region_.count||!region_.prefix.empty())throw std::logic_error("alias fixture requires empty region prefix");
        const auto slot=seek(key);if(!slot.found)throw std::logic_error("alias fixture requires live key");
        return suffix(block_at(slot.block).entries[slot.entry]);
    }
    std::vector<std::uint64_t> encoded_layout_for_testing()const {
        std::vector<std::uint64_t> v{arena_.size(),arena_.capacity(),block_count(),block_capacity(),stable_fences_.size(),stable_fences_.capacity(),size_,bm_.segments().capacity(),directory_codes_.capacity(),block_order_.capacity(),live_suffix_bytes_};
        std::uint64_t word = 0;
        unsigned shift = 0;
        for (const auto part : arena_.segments()) {
            for (const unsigned char byte : part) {
                word |= std::uint64_t(byte) << shift;
                shift += 8;
                if (shift == 64) {
                    v.push_back(word);
                    word = 0;
                    shift = 0;
                }
            }
        }
        if (shift) v.push_back(word);
        for(const auto& f:stable_fences_){v.push_back(f.offset);v.push_back(f.length);}
        for (std::size_t i = 0; i < block_count(); ++i) {
            v.push_back(block_order_[i]);
            v.push_back(directory_codes_[i]);
            const auto& block = block_at(i);
            v.push_back(block.count);
            v.push_back(block.needs_scan_sort);
            v.push_back(block.occupied);
            for (unsigned slots = block.occupied; slots; slots &= slots - 1) {
                const auto j = static_cast<unsigned>(__builtin_ctz(slots));
                const auto& entry = block.entries[j];
                v.insert(v.end(), {entry.offset, entry.length, entry.value, block.tags[j]});
            }
        }
        v.insert(v.end(), {region_.count, region_.prefix.size(), region_.prefix.capacity()});
        for (unsigned char c : region_.prefix) v.push_back(c);
        v.push_back(bm_.prefix_size());v.push_back(bm_.block_size());v.push_back(bm_.encoding_bytes());v.push_back(bm_.certified());v.push_back(bm_.segment_count());
        for(const auto& s:bm_.segments()){v.push_back(s.x_min);v.push_back(s.x_max);std::uint64_t bits=0;static_assert(sizeof(bits)==sizeof(s.slope),"double geometry");std::memcpy(&bits,&s.slope,sizeof(bits));v.push_back(bits);std::memcpy(&bits,&s.intercept,sizeof(bits));v.push_back(bits);v.push_back(s.y_min);v.push_back(s.y_max);v.push_back(s.radius);}
        return v;
    }
    std::optional<std::uint64_t> find(std::string_view key)const{return find_model(key);}
    bool update(std::string_view key,std::uint64_t value) {
        const auto slot=seek(key);if(!slot.found)return false;
        block_at(slot.block).entries[slot.entry].value=value;return true;
    }
    bool erase(std::string_view key) {
        const auto slot=seek(key);if(!slot.found)return false;
        erase_slot(slot.block, slot.entry);
        return true;
    }
public:
    // Move blocks [b_split, count) out of this page into a new page that shares the region prefix.
    // The upper half gets a compacted arena with rewritten entry offsets; nothing is re-encoded
    // from keys, so no per-row std::string is materialised.
    // Block that would hold this key (the caller guarantees the region prefix matches).
    std::uint32_t block_for(std::string_view key)const {
        if(!region_.count)throw std::logic_error("empty page");
        const auto& r=region_;
        return directory_block(r,key.substr(r.prefix.size()),nullptr);
    }
    bool matches_prefix(std::string_view key)const {
        if(!region_.count)return false;
        const auto& prefix=region_.prefix;
        return key.size()>=prefix.size()&&compare(key.substr(0,prefix.size()),prefix)==0;
    }
    struct SplitResult {
        std::unique_ptr<Page> lower;
        std::unique_ptr<Page> upper;
        std::string separator;
    };
    // Preserve encoded records AND stable routing boundaries, including deleted fence keys.
    // All allocations, model fitting and arena relocation occur on detached pages.
    static SplitResult extract_split(const Page& src, std::uint32_t b_split,
                                     std::size_t cap, std::string_view pending) {
        if(!src.region_.count)throw std::logic_error("split on an empty page");
        const auto& r=src.region_;
        if (b_split == 0 || b_split >= r.count) throw std::invalid_argument("split point");
        const auto pending_suffix = pending.substr(r.prefix.size());
        const auto goes_lower = compare(pending_suffix, src.boundary(r, b_split)) < 0;
        const auto pending_block = src.compact_block(pending_suffix, directory_code(pending_suffix));
        const auto needs_block = src.block_at(pending_block).count == 16;
        auto build = [&](std::uint32_t lo, std::uint32_t hi, bool takes_pending) -> std::unique_ptr<Page> {
            const auto need = takes_pending ? pending_suffix.size() : 0;
            if (need > cap) return {};
            std::size_t bytes=0;
            for(auto i=lo;i<hi;++i) {
                const auto& block=src.block_at(std::size_t(r.first)+i);
                const auto& fence = src.stable_fences_[r.first + i];
                bool fence_in_block = false;
                for (unsigned slots = block.occupied; slots; slots &= slots - 1) {
                    const auto e = static_cast<unsigned>(__builtin_ctz(slots));
                    const auto& entry = block.entries[e];
                    bytes += entry.length;
                    fence_in_block |= entry.offset == fence.offset && entry.length == fence.length;
                }
                if (!fence_in_block) bytes += fence.length;
            }
            if (bytes > cap - need) return {};
            const auto required = bytes + need;
            // Avoid exact-fit (and a second relocation) on the very next insert.
            // Live-byte-dependent bounds are checked from the detached result.
            const auto reserve = std::min(cap, required + required / 2);
            std::unique_ptr<Page> out(new Page(DetachedTag{}));
            out->arena_.reserve(reserve);
            out->reserve_blocks(hi - lo + (takes_pending && needs_block));
            std::size_t rows=0;
            for(auto i=lo;i<hi;++i) {
                const auto logical = std::size_t(r.first) + i;
                const auto& source_fence = src.stable_fences_[logical];
                auto& block = out->blocks_.emplace_back(src.block_at(logical));
                Fence fence{0, source_fence.length};
                bool fence_in_block = false;
                for (unsigned slots = block.occupied; slots; slots &= slots - 1) {
                    const auto e = static_cast<unsigned>(__builtin_ctz(slots));
                    auto& entry = block.entries[e];
                    const auto offset = static_cast<std::uint32_t>(out->arena_.size());
                    if (entry.offset == source_fence.offset && entry.length == source_fence.length) {
                        fence.offset = offset;
                        fence_in_block = true;
                    }
                    out->arena_.append(src.suffix(entry));
                    entry.offset = offset;
                    out->live_suffix_bytes_ += entry.length;
                }
                if (!fence_in_block) {
                    fence.offset = static_cast<std::uint32_t>(out->arena_.size());
                    out->arena_.append(src.boundary(r, i));
                }
                rows += block.count;
                out->stable_fences_.push_back(fence);
                out->directory_codes_.push_back(src.directory_codes_[logical]);
                out->block_order_.push_back(static_cast<std::uint16_t>(out->blocks_.size() - 1));
            }
            out->region_.count = hi - lo;
            out->region_.prefix = r.prefix;
            out->size_ = rows;
            std::vector<std::string_view> train;train.reserve(hi-lo);
            for(std::uint32_t i=0;i<hi-lo;++i)train.push_back(out->boundary(out->region_,i));
            // Each training item denotes ONE physical block, exactly as in the constructor.
            out->bm_=blocklearn::BlockModel::fit(train,1,7,8,1);
            return out;
        };
        SplitResult result;
        result.separator=r.prefix+std::string(src.boundary(r,b_split));
        result.lower = build(0, b_split, goes_lower);
        if (result.lower) result.upper = build(b_split, r.count, !goes_lower);
        if ((result.lower && !result.lower->size_) || (result.upper && !result.upper->size_)) return {};
        return result;
    }
    std::vector<std::string> fence_keys()const {
        std::vector<std::string> out;
        for(std::uint32_t b=0;b<region_.count;++b)out.push_back(region_.prefix+std::string(boundary(region_,b)));
        return out;
    }
private:
    template<bool CanonicalLoad>
    std::size_t verify_layout(bool probe_model) const {
        std::size_t live=0,live_bytes=0;
        const auto count = block_count();
        if (count != stable_fences_.size() || count != block_order_.size() ||
            count != directory_codes_.size() || region_.count != count) {
            throw std::logic_error("block directory size");
        }
        if (region_.tail_start != (tail_blocks_.capacity() ? blocks_.capacity() : PageRegion::no_tail) ||
            (!tail_blocks_.empty() && blocks_.size() != region_.tail_start)) {
            throw std::logic_error("block tail layout");
        }
        std::vector<bool> seen;
        if constexpr (!CanonicalLoad) seen.resize(count);
        for (std::size_t b = 0; b < count; ++b) {
            const auto& fence = stable_fences_[b];
            if (fence.offset > arena_.size() || fence.length > arena_.size() - fence.offset)
                throw std::logic_error("block directory entry");
            const auto physical = block_order_[b];
            if constexpr (CanonicalLoad) {
                const auto& block = blocks_[b];
                if (physical != b || !block.count || block.needs_scan_sort ||
                    fence.offset != block.entries[0].offset || fence.length != block.entries[0].length) {
                    throw std::logic_error("canonical block layout");
                }
            } else {
                if (physical >= count || seen[physical])
                    throw std::logic_error("block directory order");
                seen[physical] = true;
            }
            const auto& region = region_;
            const auto key = boundary(region, b);
            if (directory_codes_[b] != directory_code(key) || (b && compare(boundary(region, b - 1), key) >= 0)) {
                throw std::logic_error("block directory fence");
            }
        }
        auto checks=probe_model ? verify_model_probes() : 0;
        for(std::size_t b=0;b<count;++b) {
            const auto& block=block_at(b);const auto& r=region_;
            if (block.count > 16 || block.count != static_cast<unsigned>(__builtin_popcount(block.occupied)))
                throw std::logic_error("slot count");
            if constexpr (CanonicalLoad) {
                if (block.occupied != (1u << block.count) - 1) throw std::logic_error("canonical slot mask");
            }
            unsigned remaining = block.occupied;
            const Entry* previous = nullptr;
            for (unsigned ordinal = 0; ordinal < block.count; ++ordinal) {
                const auto i = CanonicalLoad ? ordinal : static_cast<unsigned>(__builtin_ctz(remaining));
                if constexpr (!CanonicalLoad) remaining &= remaining - 1;
                const auto& e=block.entries[i];
                if(e.offset>arena_.size()||e.length>arena_.size()-e.offset)throw std::logic_error("slot arena");
                const auto s=suffix(e);
                if constexpr (CanonicalLoad) {
                    // The constructor checked the order of the source keys. In
                    // a fresh page their encoded suffixes occupy consecutive bytes.
                    if (e.offset != live_bytes) throw std::logic_error("canonical slot offset");
                } else {
                    if ((b && compare(s, boundary(r, b)) < 0) ||
                        (b + 1 < count && compare(s, boundary(r, b + 1)) >= 0)) {
                        throw std::logic_error("slot range");
                    }
                    for (unsigned earlier = block.occupied & ((1u << i) - 1); earlier; earlier &= earlier - 1) {
                        const auto j = static_cast<unsigned>(__builtin_ctz(earlier));
                        if (block.tags[j] == block.tags[i] && compare(suffix(block.entries[j]), s) == 0)
                            throw std::logic_error("duplicate slot");
                    }
                }
                if(block.tags[i]!=compact_tag(s, directory_code(s)))throw std::logic_error("slot fingerprint");
                if (probe_model) {
                    if (!block.needs_scan_sort && previous && compare(suffix(*previous), s) >= 0) {
                        throw std::logic_error("slot scan order");
                    }
                    const auto key = r.prefix + std::string(s);
                    check_window(key);
                    if (find(key) != e.value || find_compact(key, directory_code(key)) != e.value) {
                        throw std::logic_error("slot find");
                    }
                }
                previous = &e;
                live_bytes += e.length;
                ++checks;++live;
            }
        }
        if(live!=size_ || live_bytes!=live_suffix_bytes_)throw std::logic_error("slot cardinality or live bytes");
        if constexpr (CanonicalLoad) {
            if (live_bytes != arena_.size()) throw std::logic_error("canonical arena size");
        }
        return checks;
    }

public:
    std::size_t verify(bool probe_model = true) const { return verify_layout<false>(probe_model); }
    void verify_loaded_layout() const { verify_layout<true>(false); }

    template<Lookup Policy> Location locate_blocks_single(std::string_view key,Work* work=nullptr)const {
        return locate_blocks<Policy>(key,work);
    }
    std::optional<std::uint64_t> find_single(std::string_view key)const{return find_model(key);}
    std::optional<std::uint64_t> find_base(std::string_view key,Work* work=nullptr)const {
        if(work)++work->queries;
        return verify_range(key,locate_bm<false,false>(key,work),work);
    }
    std::optional<std::uint64_t> find_counted(std::string_view key,Work& work)const{return find_model(key,&work);}
    std::optional<std::uint64_t> find_exact(std::string_view key)const{return find_directory(key);}
private:
    template<bool ReturnSlot = false>
    auto compact_match(std::string_view key, std::uint64_t full_code) const noexcept {
        using Match = std::conditional_t<ReturnSlot, Slot, const std::uint64_t*>;
        if (!region_.count) return Match{};
        const auto& prefix = region_.prefix;
        if (!prefix.empty() && (key.size() < prefix.size() ||
            std::memcmp(key.data(), prefix.data(), prefix.size()) != 0)) return Match{};
        if (!prefix.empty()) key.remove_prefix(prefix.size());
        const auto code = prefix.empty() ? full_code : directory_code(key);
        const auto tag = _mm_set1_epi8(static_cast<char>(compact_tag(key, code)));
        const auto logical = compact_block(key, code);
        const auto& block = block_at(logical);
        const auto tags = _mm_load_si128(reinterpret_cast<const __m128i*>(block.tags));
        auto mask = std::uint32_t(_mm_movemask_epi8(_mm_cmpeq_epi8(tags, tag)));
        mask &= block.occupied;
        while (mask) {
            const auto at = static_cast<std::uint32_t>(__builtin_ctz(mask));
            const auto& entry = block.entries[at];
            if (entry.length == key.size() && (key.empty() ||
                equal_lookup_bytes(arena_.at(entry.offset), key))) {
                if constexpr (ReturnSlot) return Slot{static_cast<std::uint32_t>(logical), at, true};
                else return &entry.value;
            }
            mask &= mask - 1;
        }
        return Match{};
    }
public:
    std::optional<std::uint64_t> find_compact(std::string_view key, std::uint64_t full_code) const noexcept {
        if (const auto* value = compact_match(key, full_code)) return *value;
        return {};
    }
    // Physical payload identity excludes model metadata, for same-layout controls.
    std::uint64_t payload_identity()const {
        std::uint64_t h=0;
        const auto& r = region_;
        for(std::uint32_t b=0;b<r.count;++b) {
            const auto& block = block_at(r.first + b);
            for(const unsigned char c:boundary(r,b))h=h*131+c;h=h*131+block.count;
            for (unsigned slots = block.occupied; slots; slots &= slots - 1) {
                const auto i = static_cast<unsigned>(__builtin_ctz(slots));
                const auto& e=block.entries[i];for(const unsigned char c:suffix(e))h=h*131+c;
                h=h*131+e.value;h=h*131+block.tags[i];
            }
        }
        return h;
    }

};
} // namespace reloc_leaf



