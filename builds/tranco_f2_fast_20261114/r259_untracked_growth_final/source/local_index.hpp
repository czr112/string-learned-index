#pragma once
#include "budget_heap.hpp"
#include "local_page_ops.hpp"
#include "local_f2_factory.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <memory>
namespace f2_integration { class ArenaAdapter; }
namespace local_tx {
using Row=local_leaf::Row;using Page=local_leaf::Page;using Edit=local_leaf::LocalEdit;
inline int compare(std::string_view a,std::string_view b)noexcept{return static_physical::compare(a,b);}
struct Error:std::exception{const char* what()const noexcept override{return "local Index transaction contract";}};
struct Config{std::size_t occupancy=15,page_arena_cap=16384,requested_peak_cap=64*1024*1024;joint_heap::Domain* shared_budget=nullptr;bool reserve_growth=false;bool indexed_initial_load=false;};
struct Stats{std::uint64_t local=0,grows=0,block_splits=0,canonical=0,root_publications=0,page_splits=0,coalesces=0,f2_factory=0;};
enum class ErasePath { missing, slot, empty_page, space_bound, count };
struct TestAccess;
class Index{
    friend struct TestAccess;
    friend class f2_integration::ArenaAdapter;
    // The owned separator is a routing boundary and may outlive its record.
    static constexpr std::uint32_t untracked_page = UINT32_MAX;
    struct Node {
        std::string lower;
        std::unique_ptr<Page> page;
        std::uint64_t version;
        bool dirty;
        std::uint32_t lookup_page = untracked_page;
    };
    using Nodes=std::vector<std::shared_ptr<Node>>;
    struct Piece{std::string lower;std::unique_ptr<Page> page;};
    struct Root {
        std::vector<Page*> pages;
        std::vector<std::uint64_t> codes;
        std::array<std::uint32_t, 257> by_first_byte{};
        // The narrow routing bounds leave room for a length mask per first byte.
        std::array<std::uint32_t, 256> long_key_lengths{};
        bool track_long_key_lengths = false;
        // The root's non-sentinel nodes own the separator bytes.
        std::string_view prefix;

        static constexpr std::size_t first_filtered_length = 32;
        static constexpr std::size_t length_filter_limit = first_filtered_length + 32;

        static std::uint32_t length_bit(std::size_t bytes) noexcept {
            return UINT32_C(1) << (bytes - first_filtered_length);
        }

        void remember_long_key(std::size_t bytes, std::size_t first) noexcept {
            if (bytes >= first_filtered_length && bytes < length_filter_limit &&
                track_long_key_lengths)
                long_key_lengths[first] |= length_bit(bytes);
        }

        bool excludes_long_key(std::string_view key) const noexcept {
            if (key.size() < first_filtered_length || key.size() >= length_filter_limit ||
                !track_long_key_lengths)
                return false;
            const auto first = static_cast<unsigned char>(key.front());
            return !(long_key_lengths[first] & length_bit(key.size()));
        }
    };
    struct SlotDirectory {
        static constexpr std::size_t width = 8;
        static constexpr std::uint32_t flag = UINT32_C(1) << 31;
        static constexpr std::uint32_t empty = flag - 1;
        static constexpr std::uint32_t tag_mask = 0x1ff;
        struct alignas(32) Bucket {
            std::array<std::uint32_t, width> cells;

            Bucket() noexcept { cells.fill(empty); }
            bool add(std::uint32_t location) noexcept {
                for (auto& cell : cells) {
                    if ((cell & empty) != empty) continue;
                    cell = location | (cell & flag);
                    return true;
                }
                return false;
            }
            bool add_initial(std::uint32_t location) noexcept {
                const auto vacancies = [](const std::uint32_t* first) {
                    const auto payload = _mm_slli_epi32(_mm_load_si128(
                        reinterpret_cast<const __m128i*>(first)), 1);
                    const auto vacant = _mm_cmpeq_epi32(payload, _mm_set1_epi32(-2));
                    return static_cast<unsigned>(_mm_movemask_ps(_mm_castsi128_ps(vacant)));
                };
                const auto mask = vacancies(cells.data()) | (vacancies(cells.data() + 4) << 4);
                if (!mask) return false;
                auto& cell = cells[__builtin_ctz(mask)];
                cell = location | (cell & flag);
                return true;
            }
            // The high bits in the first two slots describe spill from this bucket.
            bool has_alternate() const noexcept { return cells[0] & flag; }
            bool needs_ordered_lookup() const noexcept { return cells[1] & flag; }
        };
        std::vector<Bucket> slots;
        static constexpr unsigned location_bits = 22;
        static constexpr std::uint32_t encoded_tag_mask = tag_mask << location_bits;
        static constexpr std::uint32_t location_mask = (UINT32_C(1) << location_bits) - 1;
        static constexpr unsigned entry_bits = 4;
        static constexpr std::size_t record_header = sizeof(std::uint8_t) + sizeof(std::uint64_t);
        static constexpr std::size_t record_bytes_limit = 768 * 1024;
        struct LivePage {
            Node* owner = nullptr;
            // A zero block count selects the ordinary Page view.
            union {
                const Page* page = nullptr;
                const static_physical::Block* blocks;
            };
            const char* arena = nullptr;
            std::size_t block_count = 0;

            void bind(Node& node, bool cache) noexcept {
                owner = &node;
                const auto& source = *node.page;
                const bool contiguous = source.tail_blocks_.empty() && !source.arena_.segmented();
                block_count = cache && contiguous && source.region_.prefix.empty() ? source.blocks_.size() : 0;
                if (block_count) {
                    blocks = source.blocks_.data();
                    arena = source.arena_.data();
                } else {
                    page = &source;
                    arena = nullptr;
                }
            }
            const std::uint64_t* match(std::string_view key, std::uint32_t slot) const noexcept {
                if (!block_count) return page->match_physical_slot(key, slot);
                const auto block = slot >> entry_bits;
                if (block >= block_count ||
                    !(blocks[block].occupied & (1u << (slot & ((1u << entry_bits) - 1)))))
                    return nullptr;
                return Page::SlotView{{}, blocks, arena}.match(key, slot);
            }
            bool matches(const Node& node) const noexcept {
                if (owner != &node) return false;
                const auto& source = *node.page;
                if (!block_count) return page == &source;
                return source.region_.prefix.empty() && source.tail_blocks_.empty() &&
                    !source.arena_.segmented() && block_count == source.blocks_.size() &&
                    blocks == source.blocks_.data() && arena == source.arena_.data();
            }
        };
        static_assert(sizeof(LivePage) <= sizeof(Page::SlotView));
        struct CachedSlot {
            Node* owner = nullptr;
            const std::uint64_t* value = nullptr;
            std::uint32_t identifier = 0;
            explicit operator bool() const noexcept { return value != nullptr; }
        };
        template<bool Writable, bool ReturnSlot>
        using Match = std::conditional_t<ReturnSlot, CachedSlot,
            std::conditional_t<Writable, const std::uint64_t*, std::optional<std::uint64_t>>>;
        union LookupPage {
            Page::SlotView frozen;
            LivePage live;
            explicit LookupPage(Page::SlotView view) noexcept : frozen(view) {}
            explicit LookupPage(LivePage page) noexcept : live(page) {}
        };
        std::vector<LookupPage> pages;
        // Frozen lookups use packed records. Writable lookups can use this
        // storage for one monotone membership word per bucket.
        std::vector<char> records;
        static constexpr std::uint8_t initial_write_limit = 8;
        std::uint8_t slot_bits = entry_bits;
        enum class BucketPlacement : std::uint8_t {
            masked, scaled_filter, scaled_dense_filter, scaled_flags, scaled_dense_flags, scaled_medium_prefixed_flags
        };
        BucketPlacement placement = BucketPlacement::masked;
        mutable std::atomic<bool> queried{false};
        std::uint8_t initial_writes = 0;
        std::uint32_t slot_mask = (UINT32_C(1) << entry_bits) - 1;

        bool scaled_buckets() const noexcept { return placement != BucketPlacement::masked; }
        bool uses_coverage_flags() const noexcept {
            return placement >= BucketPlacement::scaled_flags;
        }
        bool uses_dense_coverage() const noexcept {
            return placement >= BucketPlacement::scaled_dense_flags;
        }

        static std::uint64_t word(const char* bytes) noexcept {
            std::uint64_t value;
            std::memcpy(&value, bytes, sizeof(value));
            return value;
        }
        static std::uint32_t hash(std::string_view key) noexcept {
            auto crc = _mm_crc32_u64(key.size(), local_leaf::directory_code(key));
            if (key.size() > 16) crc = _mm_crc32_u64(crc, word(key.data() + key.size() / 2 - 4));
            if (key.size() > 8) crc = _mm_crc32_u64(crc, word(key.data() + key.size() - 8));
            return static_cast<std::uint32_t>(crc);
        }
        static std::uint32_t tail_hash(std::string_view key) noexcept {
            const auto sample = key.size() >= 8 ? word(key.data() + key.size() - 8) : local_leaf::directory_code(key);
            return static_cast<std::uint32_t>(_mm_crc32_u64(key.size(), sample));
        }
        static std::uint32_t whole_key_hash(std::string_view key) noexcept {
            // Bound directory work on very long keys. The normal probe still
            // verifies the full key in every mode.
            constexpr std::size_t width = 2 * sizeof(std::uint64_t);
            if (key.size() < width || key.size() > 256) return hash(key);
            const auto paired_bytes = key.size() - key.size() % width;
            auto left = static_cast<std::uint64_t>(key.size());
            std::uint64_t right = UINT64_C(0x9e3779b9);
            for (std::size_t at = 0; at < paired_bytes; at += width) {
                left = _mm_crc32_u64(left, word(key.data() + at));
                right = _mm_crc32_u64(right, word(key.data() + at + sizeof(std::uint64_t)));
            }
            if (paired_bytes != key.size()) {
                left = _mm_crc32_u64(left, word(key.data() + key.size() - width));
                right = _mm_crc32_u64(right, word(key.data() + key.size() - sizeof(std::uint64_t)));
            }
            return static_cast<std::uint32_t>(left ^ ((right << 13) | (right >> 19)));
        }
        enum class HashMode : std::uint8_t { full, tail, head, whole };

        static std::uint32_t writable_hash(std::string_view key, HashMode mode) noexcept {
            if (mode == HashMode::whole) return whole_key_hash(key);
            if (mode == HashMode::head)
                return static_cast<std::uint32_t>(_mm_crc32_u64(key.size(), local_leaf::directory_code(key)));
            return mode == HashMode::tail ? tail_hash(key) : hash(key);
        }
        std::size_t bucket(std::uint32_t code) const noexcept {
            const auto count = slots.size();
            // Use the low half of the hash so bucket selection leaves the
            // high tag bits available to distinguish keys in that bucket.
            return scaled_buckets() ? ((code & UINT32_C(0xffff)) * count) >> 16 : code & (count - 1);
        }
        std::size_t scaled_alternate(std::size_t first, std::uint32_t tag) const noexcept {
            const auto count = slots.size();
            // Reflection modulo an even bucket count can be reversed using
            // only the stored tag. Odd offsets ensure two distinct buckets.
            const auto offset = 1 + 2 * ((tag * (count / 2)) >> (32 - location_bits - 1));
            const auto second = offset + count - first;
            return second < count ? second : second - count;
        }
        std::size_t alternate(std::size_t first, std::uint32_t code) const noexcept {
            return scaled_buckets() ? scaled_alternate(first, (code >> location_bits) & tag_mask)
                                  : first ^ bucket((code >> 16) | 1);
        }
        bool relocate_hint(std::size_t from, std::uint32_t location) noexcept {
            auto& source = slots[from];
            for (auto& cell : source.cells) {
                const auto resident = cell & empty;
                const auto to = scaled_alternate(from, resident >> location_bits);
                if (!slots[to].add(resident)) continue;
                // A resident formerly placed in its alternate already has
                // the probe flag at home. Mark this bucket for home residents.
                source.cells[0] |= flag;
                cell = location | (cell & flag);
                return true;
            }
            return false;
        }
        static std::uint64_t membership_bits(std::uint32_t code) noexcept {
            const auto spread = (code >> 16) * UINT32_C(0x9e3779b1);
            return (UINT64_C(1) << (spread & 63)) |
                   (UINT64_C(1) << ((spread >> 11) & 63)) |
                   (UINT64_C(1) << (spread >> 26));
        }
        void note_live_key(std::uint32_t code) noexcept {
            if (records.empty()) return;
            auto* at = records.data() + bucket(code) * sizeof(std::uint64_t);
            const auto seen = word(at) | membership_bits(code);
            std::memcpy(at, &seen, sizeof(seen));
        }
        bool without_queries() const noexcept {
            return scaled_buckets() && !queried.load(std::memory_order_relaxed);
        }
        void record_initial_write() noexcept {
            // An unrecorded key makes this bitmap unable to prove absence.
            if (initial_writes <= initial_write_limit) ++initial_writes;
        }
        bool may_contain(std::uint32_t code, std::size_t first) const noexcept {
            if (records.empty() || initial_writes > initial_write_limit) return true;
            const auto bits = membership_bits(code);
            return (word(records.data() + first * sizeof(std::uint64_t)) & bits) == bits;
        }
        template<bool Initial = false>
        void add_code(std::uint32_t code, std::uint32_t identifier, bool replace) noexcept {
            const auto first = bucket(code);
            auto& primary = slots[first];
            const auto location = (code & encoded_tag_mask) | identifier;
            const auto add = [&](Bucket& bucket) {
                if constexpr (Initial) return bucket.add_initial(location);
                else return bucket.add(location);
            };
            if (add(primary)) return;
            const auto second = alternate(first, code);
            if (add(slots[second])) {
                primary.cells[0] |= flag;
                return;
            }
            if (scaled_buckets()) {
                if (relocate_hint(first, location)) return;
                if (relocate_hint(second, location)) {
                    primary.cells[0] |= flag;
                    return;
                }
            }
            if (replace && !uses_coverage_flags()) {
                auto& victim = primary.cells[(code >> 26) & (width - 1)];
                victim = location | (victim & flag);
            } else primary.cells[1] |= flag;
        }
        void add(std::string_view key, std::uint32_t identifier) noexcept {
            add_code(hash(key), identifier, false);
        }
        bool remap_code(std::uint32_t code, std::uint32_t previous, std::uint32_t next) noexcept {
            const auto tag = code & encoded_tag_mask;
            const auto wanted = _mm_set1_epi32(static_cast<int>(tag | previous));
            const auto keep = _mm_set1_epi32(static_cast<int>(empty));
            const auto replace = [&](Bucket& bucket) {
                const auto matches = [&](const std::uint32_t* begin) {
                    const auto group = _mm_load_si128(reinterpret_cast<const __m128i*>(begin));
                    const auto payload = _mm_and_si128(group, keep);
                    return static_cast<unsigned>(_mm_movemask_ps(
                        _mm_castsi128_ps(_mm_cmpeq_epi32(payload, wanted))));
                };
                const auto mask = matches(bucket.cells.data()) | (matches(bucket.cells.data() + 4) << 4);
                if (!mask) return false;
                auto& cell = bucket.cells[__builtin_ctz(mask)];
                cell = tag | next | (cell & flag);
                return true;
            };
            const auto first = bucket(code);
            auto& primary = slots[first];
            if (replace(primary)) return true;
            return primary.has_alternate() && replace(slots[alternate(first, code)]);
        }
        void mark_untracked(std::uint32_t code) noexcept {
            if (uses_coverage_flags()) slots[bucket(code)].cells[1] |= flag;
        }
        void remember(std::uint32_t code, std::uint32_t page, std::uint32_t slot, bool replace,
                      std::size_t live_rows = 0) noexcept {
            // A bucket can prove absence only while every live key has a tag
            // present. If a write cannot register its slot, retain the fallback.
            constexpr std::size_t normal_limit = width - 2;
            constexpr std::size_t dense_limit = width - 1;
            const bool dense = uses_dense_coverage() || placement == BucketPlacement::scaled_dense_filter;
            // A full bucket still marks its own ordered fallback. The
            // medium table can register a write whenever it has a spare slot.
            const auto limit = placement == BucketPlacement::scaled_medium_prefixed_flags
                ? width : dense ? dense_limit : normal_limit;
            if (page == untracked_page || slot > slot_mask ||
                (replace && scaled_buckets() && live_rows > slots.size() * limit)) {
                mark_untracked(code);
                return;
            }
            add_code(code, (page << slot_bits) | slot, replace);
        }
        template<class InputRow>
        bool build_records(const std::vector<InputRow>& rows, std::size_t limit) {
            if (rows.size() > 16384) return false;
            std::size_t bytes = rows.size() * record_header;
            for (const auto& row : rows) {
                if (row.key.size() > UINT8_MAX || row.key.size() > record_bytes_limit - bytes) return false;
                bytes += row.key.size();
            }
            if (bytes > limit) return false;
            records.reserve(bytes);
            for (const auto& row : rows) {
                const auto offset = records.size();
                records.resize(offset + record_header + row.key.size());
                auto* record = records.data() + offset;
                record[0] = static_cast<char>(row.key.size());
                std::memcpy(record + 1, &row.value, sizeof(row.value));
                if (!row.key.empty()) std::memcpy(record + record_header, row.key.data(), row.key.size());
                add(row.key, static_cast<std::uint32_t>(offset));
            }
            return true;
        }
        std::optional<std::uint64_t> match_record(std::string_view key, std::uint32_t offset) const noexcept {
            const auto* record = records.data() + offset;
            if (key.size() != static_cast<unsigned char>(record[0])) return {};
            if (!key.empty() && !Page::SlotView::equal(record + record_header, key)) return {};
            return word(record + 1);
        }
        template<bool Writable, bool ReturnSlot>
        Match<Writable, ReturnSlot> probe(const Bucket& bucket, std::string_view key, std::uint32_t tag,
                                bool& unverified_slot) const noexcept {
            const auto wanted = _mm_set1_epi32(static_cast<int>(tag));
            const auto keep = _mm_set1_epi32(static_cast<int>(encoded_tag_mask));
            const auto matches = [&](const std::uint32_t* begin) {
                const auto group = _mm_load_si128(reinterpret_cast<const __m128i*>(begin));
                const auto tags = _mm_and_si128(group, keep);
                return static_cast<unsigned>(_mm_movemask_ps(_mm_castsi128_ps(_mm_cmpeq_epi32(tags, wanted))));
            };
            const auto* cells = bucket.cells.data();
            auto mask = matches(cells) | (matches(cells + 4) << 4);
            while (mask) {
                const auto loc = cells[__builtin_ctz(mask)] & empty;
                mask &= mask - 1;
                if (loc == empty) continue;
                const auto id = loc & location_mask;
                if constexpr (Writable) {
                    const auto& live = pages[id >> slot_bits].live;
                    if (live.owner) {
                        const auto identifier = id & slot_mask;
                        if (const auto* value = live.match(key, identifier)) {
                            if constexpr (ReturnSlot) return {live.owner, value, identifier};
                            else return value;
                        }
                    }
                    if constexpr (!ReturnSlot) {
                        // A slot on its original page can rule out a tag
                        // collision. An unbound or changed page may contain
                        // the sought key at a different physical slot.
                        if (uses_coverage_flags() && (!live.owner || live.owner->version != 1))
                            unverified_slot = true;
                    }
                } else if (!records.empty()) {
                    if (const auto value = match_record(key, id)) return value;
                } else {
                    if (const auto value = pages[id >> slot_bits].frozen.find(key, id & slot_mask)) return value;
                }
            }
            return {};
        }
        template<bool Writable = false, bool ReturnSlot = false>
        Match<Writable, ReturnSlot> find(std::string_view key, bool& use_ordered_lookup, HashMode mode = HashMode::full) const noexcept {
            if constexpr (Writable && !ReturnSlot) {
                if (without_queries()) queried.store(true, std::memory_order_relaxed);
            }
            const auto code = Writable ? writable_hash(key, mode) : hash(key);
            const auto first = bucket(code);
            const auto tag = code & encoded_tag_mask;
            const auto& primary = slots[first];
            bool unverified_slot = false;
            if (const auto value = probe<Writable, ReturnSlot>(primary, key, tag, unverified_slot)) return value;
            if (primary.has_alternate()) {
                if (const auto value = probe<Writable, ReturnSlot>(slots[alternate(first, code)], key, tag, unverified_slot))
                    return value;
            }
            if constexpr (Writable) {
                use_ordered_lookup = ReturnSlot || (uses_coverage_flags()
                    ? unverified_slot || primary.needs_ordered_lookup() || initial_writes > initial_write_limit
                    : may_contain(code, first));
            } else use_ordered_lookup = primary.needs_ordered_lookup();
            return {};
        }
        void clear() noexcept {
            std::vector<Bucket>().swap(slots);
            std::vector<LookupPage>().swap(pages);
            std::vector<char>().swap(records);
            placement = BucketPlacement::masked;
            queried.store(false, std::memory_order_relaxed);
            initial_writes = 0;
        }
    };
    static_assert(sizeof(SlotDirectory::Bucket) == 32, "buckets must not straddle cache lines");
    Config config_;joint_heap::Owner domain_;Nodes nodes_;Root root_;
    SlotDirectory lookup_;
    std::size_t size_=0;std::uint64_t generation_=1;Stats stats_;
    bool dense_initial_load_ = false;
    SlotDirectory::HashMode writable_hash_mode_ = SlotDirectory::HashMode::full;
    // Saturation disables the length check for indexes containing long keys.
    std::uint16_t maximum_key_bytes_ = 0;
    joint_heap::Stage fail_stage_=joint_heap::Stage::count;
    void remember_key_length(std::size_t bytes, std::size_t first) noexcept {
        root_.remember_long_key(bytes, first);
        if (bytes > maximum_key_bytes_) {
            maximum_key_bytes_ = static_cast<std::uint16_t>(std::min<std::size_t>(bytes, UINT16_MAX));
        }
    }
    void stage(joint_heap::Stage s){domain_.get()->stage=s;if(fail_stage_==s){fail_stage_=joint_heap::Stage::count;throw std::bad_alloc();}}
    std::size_t route(std::string_view k) const noexcept {
        std::size_t lo = 0, hi = nodes_.size();
        while (lo < hi) {
            const auto mid = lo + (hi - lo) / 2;
            if (compare(nodes_[mid]->lower, k) <= 0) lo = mid + 1;
            else hi = mid;
        }
        return lo ? lo - 1 : 0;
    }
    std::size_t route_compact(std::string_view key, std::uint64_t code) const noexcept {
        const auto prefix = root_.prefix;
        if (!prefix.empty()) {
            const auto relation = compare(key.substr(0, prefix.size()), prefix);
            if (relation < 0) return 0;
            if (relation > 0) return root_.pages.size() - 1;
            code = local_leaf::directory_code(key.substr(prefix.size()));
        }
        const auto first = std::size_t(code >> 56);
        const auto end = root_.by_first_byte[first + 1];
        if (__builtin_expect(end == UINT32_MAX, false)) return route(key);
        return local_leaf::compact_predecessor(root_.codes, key, code,
            root_.by_first_byte[first], end,
            [&](std::size_t at) { return std::string_view(nodes_[at]->lower); }, compare);
    }
    std::size_t block_limit(std::size_t rows) const noexcept {
        return 2 * (rows / config_.occupancy + (rows % config_.occupancy != 0)) + 2;
    }
    bool bounded(const Page::Geometry& g)const noexcept{
        return g.n<=2048&&g.L<=g.H&&g.H<=g.C&&g.C<=UINT32_MAX&&g.C<=config_.page_arena_cap&&
        std::uint64_t(g.H)<=2*std::uint64_t(g.L)+4096&&std::uint64_t(g.C)<=4*std::uint64_t(g.L)+8192&&
        g.B<=block_limit(g.n);
    }
    bool can_remove_slot(const Page::Geometry& after) const noexcept {
        // Erasing a slot only reduces n and L. H, C and B keep their
        // admitted values, so check the bounds that depend on live rows.
        const auto byte_limit = 4 * std::uint64_t(after.L) + 8192;
        return after.n && 2 * std::uint64_t(after.H) <= byte_limit && after.C <= byte_limit &&
            (after.B <= 2 || ((after.B - 3) / 2) * config_.occupancy < after.n);
    }
    void validate_page(const Page& page, bool probe_model = true, bool initial = false) const {
        if (!bounded(page.geometry()) || !page.prefix_owned()) throw Error();
        if (initial) page.verify_loaded_layout();
        else page.verify(probe_model);
    }
    struct SlotEncoding {
        std::size_t scratch;
        unsigned slot_bits;
    };
    SlotEncoding slot_encoding() const noexcept {
        // Bound a temporary full key and use only the block bits required by the pages.
        std::size_t scratch = 0, max_blocks = 0;
        for (const auto& node : nodes_) {
            scratch = std::max(scratch, node->page->lookup_scratch_bound());
            max_blocks = std::max(max_blocks, node->page->block_count());
        }
        unsigned block_bits = 0;
        while ((std::size_t{1} << block_bits) < max_blocks) ++block_bits;
        return {scratch, block_bits + SlotDirectory::entry_bits};
    }
    template<class InputRow>
    void build_lookup(const std::vector<InputRow>& rows) {
        if (size_ < 64) return;
        std::size_t buckets = 1;
        while (buckets * 4 < size_) buckets *= 2;
        const auto current = budget().live;
        const auto buckets_bytes = buckets * sizeof(SlotDirectory::Bucket);
        if (current > config_.requested_peak_cap || buckets_bytes > config_.requested_peak_cap - current) return;
        const auto remaining = config_.requested_peak_cap - current - buckets_bytes;
        const auto view_bytes = nodes_.size() * sizeof(SlotDirectory::LookupPage);
        const auto encoding = slot_encoding();
        const auto slot_bits = encoding.slot_bits;
        if (view_bytes > remaining || encoding.scratch > remaining - view_bytes) return;
        // Reserve the all-ones location so it can never be an empty cell.
        if (slot_bits > SlotDirectory::location_bits ||
            nodes_.size() >= (std::size_t{1} << (SlotDirectory::location_bits - slot_bits))) return;
        lookup_.slots.resize(buckets);
        if (lookup_.build_records(rows, remaining)) return;
        lookup_.slot_bits = static_cast<std::uint8_t>(slot_bits);
        lookup_.slot_mask = (UINT32_C(1) << slot_bits) - 1;
        lookup_.pages.reserve(nodes_.size());
        for (std::uint32_t page = 0; page < nodes_.size(); ++page) {
            const auto& source = *nodes_[page]->page;
            lookup_.pages.emplace_back(source.slot_view());
            source.visit_slots([&](std::string_view key, std::uint32_t identifier) {
                lookup_.add(key, (page << slot_bits) | identifier);
            });
        }
    }

    bool needs_writable_lookup() const noexcept {
        if (!config_.reserve_growth || size_ < 512 || nodes_.size() < 8) return false;
        if (root_.prefix.size() >= 16) return true;
        unsigned run = 1;
        for (std::size_t i = 2; i < root_.codes.size(); ++i) {
            run = root_.codes[i] == root_.codes[i - 1] ? run + 1 : 1;
            if (run == 16) return true;
        }
        return false;
    }

    template<class InputRow>
    bool diverse_key_tails(const std::vector<InputRow>& rows) const noexcept {
        if (root_.prefix.size() < 16) return false;
        std::array<std::uint32_t, 16> sample;
        const auto stride = rows.size() / sample.size();
        for (std::size_t i = 0; i < sample.size(); ++i) {
            sample[i] = SlotDirectory::tail_hash(rows[i * stride].key);
        }
        std::sort(sample.begin(), sample.end());
        return std::unique(sample.begin(), sample.end()) - sample.begin() >= 12;
    }

    template<class InputRow>
    static bool wide_diverse_keys(const std::vector<InputRow>& rows) noexcept {
        constexpr std::size_t samples = 32;
        const auto stride = rows.size() / samples;
        std::size_t long_keys = 0, distinct_heads = 0;
        std::uint64_t last_head = 0;
        for (std::size_t i = 0; i < samples; ++i) {
            const std::string_view key = rows[i * stride].key;
            long_keys += key.size() >= 32;
            const auto head = local_leaf::directory_code(key);
            distinct_heads += i == 0 || head != last_head;
            last_head = head;
        }
        return long_keys >= samples / 2 && distinct_heads >= 3 * samples / 4;
    }

    template<class InputRow>
    void build_writable_lookup(const std::vector<InputRow>& rows) {
        const bool existing = needs_writable_lookup();
        // A bounded slot table also avoids the numeric block search in a
        // small root whose pages contain many short keys.
        const bool dispersed = !existing && config_.reserve_growth && size_ >= 512 && size_ <= 16384 &&
            root_.prefix.empty() && nodes_.size() >= 8;
        // Medium-size roots with varied long keys can have hundreds of pages
        // even without long runs of equal separators.
        const bool wide_diverse = !existing && config_.reserve_growth && size_ > 16384 && size_ <= 65536 &&
            root_.prefix.empty() && nodes_.size() > size_ / 256 && wide_diverse_keys(rows);
        // Wide keys can leave many small pages under one root prefix.
        // Keep a bounded slot directory when it avoids traversing that root.
        const bool wide_prefixed = config_.reserve_growth && root_.prefix.size() >= sizeof(std::uint32_t) &&
            nodes_.size() > size_ / 256;
        const bool large_prefixed = wide_prefixed && nodes_.size() >= 128;
        const bool medium_prefixed = wide_prefixed && !large_prefixed && !existing &&
            nodes_.size() >= 64 && size_ <= 16384;
        if (!existing && !dispersed && !large_prefixed && !medium_prefixed && !wide_diverse) return;
        auto slot_bits = slot_encoding().slot_bits;
        if (slot_bits >= SlotDirectory::location_bits) return;
        const auto pages_limit = [](unsigned bits) { return std::size_t{1} << (SlotDirectory::location_bits - bits); };
        if (nodes_.size() < pages_limit(slot_bits + 1)) ++slot_bits;
        if (nodes_.size() >= pages_limit(slot_bits)) return;
        const auto pages = std::min(pages_limit(slot_bits) - 1, nodes_.size() + std::min(nodes_.size(), std::size_t{128}));
        const auto live = budget().live;
        if (live > config_.requested_peak_cap) return;
        auto available = config_.requested_peak_cap - live;
        if (pages > available / sizeof(SlotDirectory::LookupPage)) return;
        available -= pages * sizeof(SlotDirectory::LookupPage);
        const auto minimum = (size_ - 1) / SlotDirectory::width + 1;
        std::size_t buckets = 1;
        while (buckets < minimum) buckets *= 2;
        constexpr std::size_t extra_limit = 32 * 1024;
        constexpr std::size_t filter_limit = 32 * 1024;
        const bool use_membership = dispersed || root_.prefix.size() >= 16;
        const auto extra = buckets / 2;
        const auto expanded = buckets + extra;
        const bool fits_small = use_membership && size_ > buckets * (SlotDirectory::width - 2) &&
            extra <= extra_limit / sizeof(SlotDirectory::Bucket) &&
            expanded <= filter_limit / sizeof(std::uint64_t) &&
            expanded <= available / (sizeof(SlotDirectory::Bucket) + sizeof(std::uint64_t));
        constexpr std::size_t large_directory_bytes = 512 * 1024;
        const bool fits_large = large_prefixed &&
            expanded <= std::min(available, large_directory_bytes) / sizeof(SlotDirectory::Bucket);
        // A wide root with equal numeric fences has a costly ordered fallback.
        // Give a saturated existing table room to retain the initial keys.
        constexpr std::size_t dense_directory_bytes = 768 * 1024;
        const auto dense_buckets = buckets + buckets / 4;
        const auto dense_page_floor = root_.prefix.empty() ? 64u : 128u;
        const bool fits_dense = existing && !fits_small && !fits_large && nodes_.size() >= dense_page_floor &&
            size_ > buckets * (SlotDirectory::width - 1) &&
            dense_buckets <= std::min(available, dense_directory_bytes) / sizeof(SlotDirectory::Bucket);
        const bool fits_diverse = wide_diverse &&
            dense_buckets <= std::min(available, dense_directory_bytes) / sizeof(SlotDirectory::Bucket);
        // Moderate roots can skip the ordered lookup under a smaller budget.
        constexpr std::size_t medium_directory_bytes = 64 * 1024;
        const bool fits_medium = medium_prefixed &&
            dense_buckets <= std::min(available, medium_directory_bytes) / sizeof(SlotDirectory::Bucket);
        if (fits_dense || fits_medium || fits_diverse) {
            buckets = dense_buckets;
            lookup_.placement = fits_medium ? SlotDirectory::BucketPlacement::scaled_medium_prefixed_flags
                                            : SlotDirectory::BucketPlacement::scaled_dense_flags;
        } else if (fits_small || fits_large) {
            buckets = expanded;
            lookup_.placement = fits_large ? SlotDirectory::BucketPlacement::scaled_flags
                : dispersed ? SlotDirectory::BucketPlacement::scaled_dense_filter
                            : SlotDirectory::BucketPlacement::scaled_filter;
        } else if (!existing && !dispersed) {
            return;
        }
        if (buckets > available / sizeof(SlotDirectory::Bucket)) return;

        lookup_.slots.resize(buckets);
        lookup_.pages.resize(pages, SlotDirectory::LookupPage(SlotDirectory::LivePage{}));
        const auto index_bytes = buckets * sizeof(SlotDirectory::Bucket);
        if (use_membership && !lookup_.uses_coverage_flags() &&
            buckets <= std::min(filter_limit, available - index_bytes) / sizeof(std::uint64_t)) {
            lookup_.records.resize(buckets * sizeof(std::uint64_t));
        }
        // The lookup hash remains fixed as pages and separators change.
        if (dispersed) writable_hash_mode_ = SlotDirectory::HashMode::head;
        else if (fits_large) writable_hash_mode_ = SlotDirectory::HashMode::whole;
        else if (root_.prefix.size() >= 16 && diverse_key_tails(rows))
            writable_hash_mode_ = SlotDirectory::HashMode::tail;
        lookup_.slot_bits = static_cast<std::uint8_t>(slot_bits);
        lookup_.slot_mask = (UINT32_C(1) << slot_bits) - 1;
        // The pages and their physical slots are emitted in input order during
        // canonical load. Hash those keys before the caller releases the rows.
        auto row = rows.cbegin();
        for (std::uint32_t id = 0; id < nodes_.size(); ++id) {
            auto& node = *nodes_[id];
            node.lookup_page = id;
            lookup_.pages[id].live.bind(node, writable_hash_mode_ == SlotDirectory::HashMode::head);
            node.page->visit_slots<true>([&](std::uint32_t slot) {
                const auto hash = SlotDirectory::writable_hash(row->key, writable_hash_mode_);
                lookup_.note_live_key(hash);
                if (slot <= lookup_.slot_mask)
                    lookup_.add_code<true>(hash, (id << slot_bits) | slot, false);
                else lookup_.mark_untracked(hash);
                ++row;
            });
        }
    }

    bool has_writable_lookup() const noexcept {
        return !config_.indexed_initial_load && !lookup_.slots.empty();
    }
    void discard_initial_lookup() noexcept {
        if (config_.indexed_initial_load && !lookup_.slots.empty()) lookup_.clear();
    }
    void track_page(Node& node) noexcept {
        const auto hole = std::find_if(lookup_.pages.begin(), lookup_.pages.end(),
                                      [](const SlotDirectory::LookupPage& page) { return page.live.owner == nullptr; });
        if (hole == lookup_.pages.end()) return;
        node.lookup_page = static_cast<std::uint32_t>(hole - lookup_.pages.begin());
        hole->live.bind(node, writable_hash_mode_ == SlotDirectory::HashMode::head);
    }
    void refresh_cached_slots(Node& node) noexcept {
        if (writable_hash_mode_ == SlotDirectory::HashMode::head && node.lookup_page != untracked_page)
            lookup_.pages[node.lookup_page].live.bind(node, true);
    }
    template<class InputRow>
    bool one_page(const std::vector<InputRow>& rows, std::size_t begin, std::size_t end) const {
        if (end - begin > 2048) return false;
        if (begin == end) return true;
        const auto prefix = static_physical::common_prefix(rows[begin].key, rows[end - 1].key);
        const auto cap = std::min<std::size_t>(config_.page_arena_cap, UINT32_MAX);
        std::size_t bytes = 0;
        for (auto i = begin; i < end; ++i) {
            if (rows[i].key.size() > UINT32_MAX) return false;
            const auto suffix_bytes = rows[i].key.size() - prefix;
            if (suffix_bytes > cap - bytes) return false;
            bytes += suffix_bytes;
        }
        return true;
    }
    template<class InputRow>
    std::vector<Piece> canonical(const std::vector<InputRow>& rows, bool sentinel,
        bool for_insert = false, bool initial = false, bool probe_model = true) {
        // Keep page size bounded while leaving enough room for online growth.
        const auto target_bytes = initial ? config_.page_arena_cap / 2 : config_.page_arena_cap;
        const auto target_rows = initial ? std::size_t(1024) : std::size_t(2048);
        // A greedy full left page can split again on the next random insert.
        // Divide the affected page near the middle when both halves fit the existing bounds.
        auto split = rows.size();
        if (for_insert && !one_page(rows, 0, rows.size())) {
            const auto middle = rows.size() / 2;
            if (middle && one_page(rows, 0, middle) && one_page(rows, middle, rows.size())) {
                split = middle;
            }
        }
        std::vector<Piece> out;std::size_t begin=0;
        do{std::size_t end=begin,sum=0;
            const auto end_of_partition = begin < split ? split : rows.size();
            if (split != rows.size()) {
                // The whole half already fits, including when its common prefix grows.
                end = end_of_partition;
            }
            while(end<end_of_partition&&end-begin<target_rows){
                if(rows[end].key.size()>UINT32_MAX||rows[end].key.size()>SIZE_MAX-sum)throw Error();
                auto total=sum+rows[end].key.size();auto prefix=static_physical::common_prefix(rows[begin].key,rows[end].key);
                const auto bytes = std::uint64_t(total) - std::uint64_t(end - begin + 1) * prefix;
                if (bytes > config_.page_arena_cap || (bytes > target_bytes && end > begin)) break;
                sum=total;++end;
            }
            if(end==begin&&!rows.empty())throw Error();
            stage(joint_heap::Stage::pages);
            const auto* part = rows.empty() ? nullptr : rows.data() + begin;
            // Initial rows were checked as a whole by the Index constructor.
            const auto order = initial ? Page::Order::checked : Page::Order::verify;
            auto p = std::unique_ptr<Page>(new Page(part, end - begin, config_.occupancy,
                initial ? config_.page_arena_cap : 0, initial && dense_initial_load_, order));
            stage(joint_heap::Stage::validate);
            // Fresh pages already validate sorted input and encode it once.
            // Check their physical ranges here. The exhaustive model/lookup
            // oracle remains available to the verifier and acceptance tests.
            validate_page(*p, probe_model, initial);
            stage(joint_heap::Stage::directory);out.push_back({begin==0&&sentinel?std::string{}:rows[begin].key,std::move(p)});begin=end;
        }while(begin<rows.size());return out;
    }
    Root root_for(const Nodes& nodes) {
        stage(joint_heap::Stage::root);
        Root result;
        result.pages.reserve(nodes.size());
        result.codes.reserve(nodes.size());
        if (nodes.size() > 2) {
            const std::string_view first = nodes[1]->lower;
            result.prefix = first.substr(0, static_physical::common_prefix(first, nodes.back()->lower));
        }
        for (std::size_t i = 0; i < nodes.size(); ++i) {
            result.pages.push_back(nodes[i]->page.get());
            const auto key = std::string_view(nodes[i]->lower);
            result.codes.push_back(i == 0 ? 0 : local_leaf::directory_code(key.substr(result.prefix.size())));
        }
        std::size_t at = 1;
        for (std::size_t byte = 0; byte < result.by_first_byte.size(); ++byte) {
            while (at < result.codes.size() && (result.codes[at] >> 56) < byte) ++at;
            result.by_first_byte[byte] = static_cast<std::uint32_t>(std::min<std::size_t>(at, UINT32_MAX));
        }
        if (root_.track_long_key_lengths) {
            result.long_key_lengths = root_.long_key_lengths;
            result.track_long_key_lengths = true;
        }
        return result;
    }
    void validate_directory(const Nodes& nodes,const Root& root,std::size_t expected,std::uint64_t max_version,
                            std::size_t borrowed_position = SIZE_MAX, const Page* borrowed = nullptr)const{
        if(nodes.empty()||nodes.size()!=root.pages.size()||nodes.size()!=root.codes.size()||!nodes.front()->lower.empty())throw Error();std::size_t n=0;
        if (root.codes.front() != 0 || root.by_first_byte.front() != 1 ||
            root.by_first_byte.back() != std::min<std::size_t>(nodes.size(), UINT32_MAX) ||
            !std::is_sorted(root.by_first_byte.begin(), root.by_first_byte.end())) throw Error();
        for(std::size_t i=0;i<nodes.size();++i){const auto& x=*nodes[i];
            const auto* page = i == borrowed_position ? borrowed : x.page.get();
            if (!page) throw Error();
            const auto g=page->geometry();
            if(root.pages[i]!=page||!x.version||x.version>max_version||!bounded(g)||!page->prefix_owned())throw Error();
            const std::string_view lower = x.lower;
            if (i) {
                if (lower.substr(0, root.prefix.size()) != root.prefix) throw Error();
                const auto code = local_leaf::directory_code(lower.substr(root.prefix.size()));
                const auto byte = std::size_t(code >> 56);
                const auto end = root.by_first_byte[byte + 1];
                if (root.codes[i] != code || i < root.by_first_byte[byte] ||
                    (end != UINT32_MAX && i >= end)) throw Error();
            }
            if(!g.n&&(nodes.size()!=1||g.L||g.H||g.C||g.B))throw Error();
            if(i&&compare(nodes[i-1]->lower,x.lower)>=0)throw Error();n+=g.n;
        }if(n!=expected||nodes.size()>expected+1)throw Error();
    }
    void publish_local(std::size_t at,std::unique_ptr<Page>& prepared,bool dirty,bool grew,bool split,bool canon,std::size_t next_size)noexcept{
        discard_initial_lookup();
        Edit::publish(*nodes_[at]->page,*prepared);nodes_[at]->version=++generation_;nodes_[at]->dirty=dirty;size_=next_size;
        refresh_cached_slots(*nodes_[at]);
        ++stats_.local;stats_.grows+=grew;stats_.block_splits+=split;stats_.canonical+=canon;
    }
    void publish_structural(std::size_t first,std::size_t end,std::vector<Piece> pieces,std::size_t next_size,bool coalesce){
        stage(joint_heap::Stage::directory);Nodes next;next.reserve(nodes_.size()-(end-first)+pieces.size());
        for(std::size_t i=0;i<first;++i)next.push_back(nodes_[i]);
        for(auto& p:pieces)next.push_back(std::make_shared<Node>(Node{std::move(p.lower),std::move(p.page),generation_+1,false}));
        for(std::size_t i=end;i<nodes_.size();++i)next.push_back(nodes_[i]);
        auto root=root_for(next);stage(joint_heap::Stage::validate);validate_directory(next,root,next_size,generation_+1);
        // Old nodes/root remain live and charged through validation and publication.
        discard_initial_lookup();
        if (has_writable_lookup()) {
            for (std::size_t i = first; i < end; ++i) {
                const auto id = nodes_[i]->lookup_page;
                if (id != untracked_page) lookup_.pages[id].live = {};
            }
            for (std::size_t i = 0; i < pieces.size(); ++i) track_page(*next[first + i]);
        }
        nodes_.swap(next);root_=std::move(root);size_=next_size;++generation_;++stats_.canonical;++stats_.root_publications;
        stats_.page_splits+=pieces.size()>end-first?pieces.size()-(end-first):0;stats_.coalesces+=coalesce;
    }
    // All keys in a page lie under its common prefix. When a new key falls
    // outside that prefix, add a small neighboring page and reuse the encoded
    // page. Very small pages still absorb outliers through the canonical path.
    bool insert_outside_prefix(std::size_t at, const Page& source, const std::string& pending,
                               std::uint64_t value, std::size_t next_size) {
        if (!config_.reserve_growth || source.size() < 64) return false;
        const auto prefix = source.page_prefix();
        const auto key = std::string_view(pending);
        if (prefix.empty() || key.substr(0, prefix.size()) == prefix) return false;
        const bool goes_before = compare(key, prefix) < 0;
        const auto insertion = at + !goes_before;
        auto& live = nodes_[at];
        const auto lower = goes_before ? std::string_view(live->lower) : key;
        stage(joint_heap::Stage::pages);
        const Row row{pending, value};
        auto page = std::make_unique<Page>(&row, 1, config_.occupancy, 0);
        if (!bounded(page->geometry())) return false;
        stage(joint_heap::Stage::directory);
        auto added = std::make_shared<Node>(Node{std::string(lower), std::move(page), generation_ + 1, false});
        Nodes next;
        next.reserve(nodes_.size() + 1);
        next.insert(next.end(), nodes_.begin(), nodes_.begin() + insertion);
        next.push_back(std::move(added));
        next.insert(next.end(), nodes_.begin() + insertion, nodes_.end());
        if (goes_before) {
            auto& moved = next[at + 1];
            // Temporary binding for validation; publish ownership only after
            // all throwing work, including the injected validation fault.
            moved = std::make_shared<Node>(Node{std::string(prefix), {}, live->version, live->dirty});
        }
        auto root = root_for(next);
        if (goes_before) root.pages[at + 1] = live->page.get();
        stage(joint_heap::Stage::validate);
        validate_directory(next, root, next_size, generation_ + 1,
            goes_before ? at + 1 : SIZE_MAX, live->page.get());
        if (goes_before) {
            auto& moved = *next[at + 1];
            moved.page = std::move(live->page);
            moved.lookup_page = live->lookup_page;
            if (moved.lookup_page != untracked_page) lookup_.pages[moved.lookup_page].live.owner = &moved;
        }
        discard_initial_lookup();
        if (has_writable_lookup()) track_page(*next[insertion]);
        nodes_.swap(next);
        root_ = std::move(root);
        size_ = next_size;
        ++generation_;
        ++stats_.canonical;
        ++stats_.root_publications;
        ++stats_.page_splits;
        return true;
    }
    enum class Mutation{insert,erase};
    void record_local(Node& node) noexcept {
        node.version = ++generation_;
        node.dirty = true;
        ++stats_.local;
        discard_initial_lookup();
    }

    void record_insert(Node& node) noexcept {
        ++size_;
        record_local(node);
    }

    void check_local_commit() {
        if (fail_stage_ == joint_heap::Stage::count) {
            domain_.get()->stage = joint_heap::Stage::validate;
        } else {
            stage(joint_heap::Stage::rows);
            stage(joint_heap::Stage::pages);
            stage(joint_heap::Stage::validate);
        }
    }

    void refresh_split_hints(Node& node, const Edit::InsertPosition& position,
                             const std::array<std::uint8_t, 8>& moved_sources) noexcept {
        const auto& page = *node.page;
        const auto lower = page.physical_slot(position.logical, 0);
        const auto upper = static_cast<std::uint32_t>((page.block_count() - 1) << SlotDirectory::entry_bits);
        const auto& block = page.physical_block(page.block_count() - 1);
        const auto prefix = page.page_prefix();
        std::array<char, sizeof(std::uint64_t)> head;
        const auto prefix_bytes = std::min(prefix.size(), head.size());
        if (prefix_bytes) std::memcpy(head.data(), prefix.data(), prefix_bytes);
        const auto page_id = node.lookup_page << lookup_.slot_bits;
        for (unsigned slot = 0; slot < moved_sources.size(); ++slot) {
            const auto suffix = page.suffix(block.entries[slot]);
            const auto suffix_bytes = std::min(suffix.size(), head.size() - prefix_bytes);
            if (suffix_bytes) std::memcpy(head.data() + prefix_bytes, suffix.data(), suffix_bytes);
            const auto length = prefix.size() + suffix.size();
            const auto code = local_leaf::directory_code({head.data(), std::min(length, head.size())});
            const auto hash = static_cast<std::uint32_t>(_mm_crc32_u64(length, code));
            const auto next = upper | slot;
            if (next <= lookup_.slot_mask)
                lookup_.remap_code(hash, page_id | lower | moved_sources[slot], page_id | next);
            else lookup_.mark_untracked(hash);
        }
    }

    std::optional<std::uint32_t> insert_local(Node& node, const Edit::InsertPosition& position,
                                            std::uint64_t value, bool track_split_slots) {
        auto& page = *node.page;
        if (!position.fits_prefix) return {};
        // Increasing the live bytes and row count preserves every other bound
        // when arena capacity and the number of blocks stay fixed.
        if (!position.split && page.fits_append(position.suffix.size())) {
            check_local_commit();
            Edit::commit_single(page, position, value, Edit::validate_slot(page, position));
            record_insert(node);
            return page.physical_slot(position.logical, position.slot);
        }

        auto next = page.geometry();
        if (next.n >= 2048 || position.suffix.size() > UINT32_MAX - next.H) return {};
        ++next.n;
        next.L += position.suffix.size();
        next.H += position.suffix.size();
        next.B += position.split;

        const bool grows = !page.fits_append(position.suffix.size());
        if (grows) {
            const auto limit = std::min<std::uint64_t>({config_.page_arena_cap, UINT32_MAX, 4 * std::uint64_t(next.L) + 8192});
            // A large arena already due to relocate can absorb the rest of its
            // bounded growth at once. Initial and lightly written pages stay small.
            const auto near_limit = std::uint64_t(next.C) * 2 >= limit;
            const auto byte_heavy = next.L >= next.n * (2 * sizeof(local_leaf::Entry));
            const bool wide_untracked = !config_.indexed_initial_load &&
                                        node.lookup_page == untracked_page && page.block_count() >= 48;
            const auto geometric = config_.reserve_growth && near_limit && (byte_heavy || wide_untracked)
                ? limit : std::uint64_t(next.C) + next.C / 2 + 64;
            next.C = std::size_t(std::min(limit, std::max<std::uint64_t>(next.H, geometric)));
        }
        if (!bounded(next)) return {};

        joint_heap::Scope scope(domain_.get());
        stage(joint_heap::Stage::rows);
        stage(joint_heap::Stage::pages);
        const auto maximum = std::size_t(2 * ((2048 + config_.occupancy - 1) / config_.occupancy) + 2);
        const auto capacity = std::min(maximum, next.B + next.B / 2 + 4);
        Edit::Insertion change;
        const bool allow_tail = config_.reserve_growth && page.page_prefix().empty() &&
                                next.n <= 640 && next.L / next.n >= 24;
        const bool preserve_slot_cache = node.lookup_page != untracked_page &&
            lookup_.pages[node.lookup_page].live.block_count != 0;
        change.prepare(page, position, next, capacity, allow_tail,
                       config_.reserve_growth && !config_.indexed_initial_load, preserve_slot_cache);
        stage(joint_heap::Stage::validate);
        change.validate(page, position, next);
        const bool refresh_hints = position.split && track_split_slots &&
            writable_hash_mode_ == SlotDirectory::HashMode::head && node.lookup_page != untracked_page;
        std::array<std::uint8_t, 8> moved_sources;
        const auto identifier = change.commit(page, position, value, refresh_hints ? &moved_sources : nullptr);
        refresh_cached_slots(node);
        if (refresh_hints) refresh_split_hints(node, position, moved_sources);
        record_insert(node);
        stats_.grows += grows;
        stats_.block_splits += position.split;
        return identifier;
    }

    void remember_rebuilt_slot(std::string_view key) noexcept {
        const auto code = local_leaf::directory_code(key);
        auto& node = *nodes_[route_compact(key, code)];
        if (node.lookup_page == untracked_page && !lookup_.uses_coverage_flags()) return;
        const auto hash = SlotDirectory::writable_hash(key, writable_hash_mode_);
        if (node.lookup_page == untracked_page) {
            lookup_.mark_untracked(hash);
            return;
        }
        const auto slot = Edit::locate_erase(*node.page, key, code);
        if (slot.found) {
            const auto id = node.page->physical_slot(slot.block, slot.entry);
            lookup_.remember(hash, node.lookup_page, id, true, size_);
        } else lookup_.mark_untracked(hash);
    }

    SlotDirectory::CachedSlot writable_slot(std::string_view key) const noexcept {
        if (!has_writable_lookup()) return {};
        bool use_ordered_lookup = false;
        return lookup_.find<true, true>(key, use_ordered_lookup, writable_hash_mode_);
    }

    template<class Remove>
    void commit_erase(Node& node, Remove remove) {
        check_local_commit();
        remove();
        --size_;
        record_local(node);
    }

    template<bool Profile = false>
    bool erase_existing(std::string_view key, ErasePath* path = nullptr) {
        if (const auto slot = writable_slot(key)) {
            auto& page = *slot.owner->page;
            auto& block = page.physical_block(slot.identifier >> 4);
            const auto position = slot.identifier & 15u;
            const auto projection = Edit::erase_projection(page, block.entries[position].length);
            if (can_remove_slot(projection)) {
                if (generation_ == UINT64_MAX) throw Error();
                if constexpr (Profile) *path = ErasePath::slot;
                commit_erase(*slot.owner, [&] { page.erase_entry(block, position); });
                return true;
            }
        }
        const auto code = local_leaf::directory_code(key);
        const auto at = route_compact(key, code);
        auto& node = *nodes_[at];
        auto& source = *node.page;
        const auto position = Edit::locate_erase(source, key, code);
        if (!position.found) {
            if constexpr (Profile) *path = ErasePath::missing;
            return false;
        }
        if (generation_ == UINT64_MAX) throw Error();
        auto projection = Edit::erase_projection(source, position);
        if (can_remove_slot(projection)) {
            if constexpr (Profile) *path = ErasePath::slot;
            commit_erase(node, [&] { Edit::remove_slot(source, position); });
            return true;
        }
        if constexpr (Profile) {
            *path = projection.n ? ErasePath::space_bound : ErasePath::empty_page;
        }
        if (projection.n) {
            auto other_bounds = projection;
            other_bounds.B = 0;
            if (bounded(other_bounds)) {
                // This smaller table provides lookup hints while preserving the
                // previous pool-compaction policy for its compressed pages.
                if (node.lookup_page != untracked_page &&
                    lookup_.placement != SlotDirectory::BucketPlacement::scaled_medium_prefixed_flags) {
                    const auto plan = Edit::plan_adjacent_merges(source, position, block_limit(projection.n));
                    if (plan.count) {
                        commit_erase(node, [&] { Edit::erase_with_merges(source, position, plan); });
                        refresh_cached_slots(node);
                        ++stats_.canonical;
                        return true;
                    }
                }
                joint_heap::Scope scope(domain_.get());
                stage(joint_heap::Stage::rows);
                stage(joint_heap::Stage::pages);
                Edit::BlockCompaction packed(source, position);
                auto next = projection;
                next.B = packed.block_count();
                if (bounded(next)) {
                    stage(joint_heap::Stage::validate);
                    packed.commit(source, next);
                    refresh_cached_slots(node);
                    --size_;
                    record_local(node);
                    ++stats_.canonical;
                    return true;
                }
            }
        }
        // The caller's key may alias the old arena. Own it before replacing a page.
        joint_heap::Scope scope(domain_.get());
        stage(joint_heap::Stage::rows);
        const std::string owned(key);
        return rebuild_mutation(Mutation::erase, at, source, owned, 0, size_ - 1);
    }

    bool split_encoded(std::size_t at, const Page& source, std::string_view key,
                       std::uint64_t value, std::size_t next_size) {
        const auto geometry = source.geometry();
        if (geometry.B < 2 || !source.matches_prefix(key)) return false;
        // These paths would otherwise materialize and re-encode an entire Page.
        // Preserve ghost fences and live encoded slots when both halves fit.
        const auto middle = static_cast<std::uint32_t>(geometry.B / 2);
        if (geometry.n < 32) return false;
        stage(joint_heap::Stage::pages);
        auto split = Page::extract_split(source, middle, config_.page_arena_cap, key);
        if (!split.lower || !split.upper) return false;
        auto& page = compare(key, split.separator) < 0 ? *split.lower : *split.upper;
        const auto position = Edit::locate_insert(page, key, local_leaf::directory_code(key));
        if (!position.fits_prefix || position.duplicate) throw Error();
        auto next = page.geometry();
        if (position.suffix.size() > next.C - next.H) return false;
        ++next.n;
        next.H += position.suffix.size();
        next.L += position.suffix.size();
        next.B += position.split;
        if (!bounded(next) || !bounded(split.lower->geometry()) || !bounded(split.upper->geometry())) return false;
        if (position.split) {
            Edit::Insertion change;
            change.prepare(page, position, next, next.B);
            change.validate(page, position, next);
            change.commit(page, position, value);
        } else {
            Edit::commit_single(page, position, value, Edit::validate_slot(page, position));
        }
        std::vector<Piece> pages;
        stage(joint_heap::Stage::directory);
        pages.reserve(2);
        pages.push_back({nodes_[at]->lower, std::move(split.lower)});
        pages.push_back({std::move(split.separator), std::move(split.upper)});
        publish_structural(at, at + 1, std::move(pages), next_size, false);
        return true;
    }

    bool rebuild_mutation(Mutation kind, std::size_t at, const Page& source,
                          const std::string& owned, std::uint64_t value, std::size_t next_size) {
        if (kind == Mutation::insert && (split_encoded(at, source, owned, value, next_size) ||
            insert_outside_prefix(at, source, owned, value, next_size))) return true;
        if(kind==Mutation::insert){
            stage(joint_heap::Stage::pages);local_leaf::DetachedFactory::Request request;request.occupancy=config_.occupancy;
            auto built=local_leaf::DetachedFactory::build(source,owned,value,request);
            if(built.page&&bounded(built.page->geometry())){
                stage(joint_heap::Stage::validate);validate_page(*built.page);
                publish_local(at,built.page,false,false,false,true,next_size);++stats_.f2_factory;return true;
            }
            // A rejected/unbounded factory result is detached and dies before canonical fallback.
        }
        stage(joint_heap::Stage::rows);auto rows=source.scan("",SIZE_MAX);
        auto it=std::lower_bound(rows.begin(),rows.end(),std::string_view(owned),[](const Row& r,std::string_view k){return compare(r.key,k)<0;});
        if(kind==Mutation::insert)rows.insert(it,{owned,value});else rows.erase(it);
        auto first=at,end=at+1;bool coalesce=false;
        if(kind==Mutation::erase&&rows.size()<512&&nodes_.size()>1){
            const auto neighbor = at ? at - 1 : at + 1;
            const auto& neighbor_page = *nodes_[neighbor]->page;
            if (rows.size() + neighbor_page.size() <= 2048) {
                auto other = neighbor_page.scan("", SIZE_MAX);
                std::vector<Row> joined;
                joined.reserve(rows.size() + other.size());
                const auto append = [&](std::vector<Row>& from) {
                    for (auto& row : from) joined.push_back(std::move(row));
                };
                const auto target_offset = neighbor < at ? other.size() : 0;
                if (neighbor < at) {
                    append(other);
                    append(rows);
                } else {
                    append(rows);
                    append(other);
                }
                if (one_page(joined, 0, joined.size())) {
                    rows = std::move(joined);
                    first = std::min(at, neighbor);
                    end = std::max(at, neighbor) + 1;
                    coalesce = true;
                } else {
                    // The target subrange is already decoded and excludes the erased key.
                    const auto target = joined.begin() + target_offset;
                    std::move(target, target + rows.size(), rows.begin());
                }
            }
        }
        if(rows.empty()&&nodes_.size()>1&&!coalesce){
            if(at==0)throw Error();publish_structural(at,at+1,{},next_size,false);return true;
        }
        const auto inserting = kind == Mutation::insert;
        // The constructor checks sorted unique rows and fits a fresh model.
        // Erase maintenance validates the new geometry and encoded slots.
        auto pieces = canonical(rows, first == 0, inserting, false, inserting);
        // Replacing a single page after erasing leaves a subset of its old keys.
        // Retain the old routing range; a split or coalesce still publishes a root.
        if (first == at && end == at + 1 && pieces.size() == 1 &&
            (kind == Mutation::erase || pieces[0].lower == nodes_[at]->lower)) {
            publish_local(at,pieces[0].page,false,false,false,true,next_size);return true;
        }
        publish_structural(first,end,std::move(pieces),next_size,coalesce);return true;
    }
    struct ValidatedRows {
        std::uint16_t maximum_key_bytes;
    };

    template<class InputRow, class Reject>
    static ValidatedRows validate_initial_rows(const std::vector<InputRow>& rows, Reject reject) {
        std::size_t maximum = 0;
        for (std::size_t i = 0; i < rows.size(); ++i) {
            const auto bytes = rows[i].key.size();
            if (bytes > UINT32_MAX) reject("key exceeds 32-bit domain");
            if (i && compare(rows[i - 1].key, rows[i].key) >= 0) reject("sorted unique rows required");
            maximum = std::max(maximum, bytes);
        }
        return {static_cast<std::uint16_t>(std::min<std::size_t>(maximum, UINT16_MAX))};
    }

    void validate_configuration() const {
        if (config_.shared_budget && config_.shared_budget->limit != config_.requested_peak_cap) throw Error();
        if (config_.occupancy != 15 && config_.occupancy != 16) throw Error();
    }

    template<class InputRow>
    Index(const std::vector<InputRow>& rows, Config config, ValidatedRows checked)
        : config_(config), domain_(config.requested_peak_cap, config.shared_budget) {
        validate_configuration();
        initialize(rows, checked);
    }

    template<class InputRow>
    void initialize(const std::vector<InputRow>& rows, ValidatedRows checked) {
        maximum_key_bytes_ = checked.maximum_key_bytes;
        dense_initial_load_ = config_.indexed_initial_load && rows.size() >= 64;
        joint_heap::Scope scope(domain_.get());
        auto pieces=canonical(rows,true,false,config_.reserve_growth);stage(joint_heap::Stage::directory);
        for(auto& p:pieces)nodes_.push_back(std::make_shared<Node>(Node{std::move(p.lower),std::move(p.page),1,false}));
        root_=root_for(nodes_);size_=rows.size();stage(joint_heap::Stage::validate);validate_directory(nodes_,root_,size_,generation_);stats_.root_publications=1;
        if (config_.indexed_initial_load) build_lookup(rows);
        else {
            build_writable_lookup(rows);
            if (config_.reserve_growth && root_.prefix.empty() && size_ >= 512 && maximum_key_bytes_ < 128) {
                root_.track_long_key_lengths = true;
                std::size_t long_keys = 0;
                for (const auto& row : rows) {
                    if (row.key.size() < Root::first_filtered_length) continue;
                    if (++long_keys > rows.size() / 64) {
                        root_.track_long_key_lengths = false;
                        break;
                    }
                    root_.remember_long_key(row.key.size(), static_cast<unsigned char>(row.key.front()));
                }
            }
        }
    }

public:
    template<class InputRow = Row>
    explicit Index(const std::vector<InputRow>& rows = {}, Config config = {})
        : config_(config), domain_(config.requested_peak_cap, config.shared_budget) {
        validate_configuration();
        initialize(rows, validate_initial_rows(rows, [](const char*) { throw Error(); }));
    }
    Index(const Index&)=delete;Index& operator=(const Index&)=delete;
    bool insert(std::string_view key, std::uint64_t value) {
        if (key.size() > UINT32_MAX) throw std::length_error("key exceeds page limit");
        const auto code = local_leaf::directory_code(key);
        const auto at = route_compact(key, code);
        auto& node = *nodes_[at];
        const auto position = Edit::locate_insert(*node.page, key, code);
        if (position.duplicate) return false;
        if (generation_ == UINT64_MAX || size_ == SIZE_MAX) throw Error();
        // A local relocation may free an arena from which the caller borrowed the key.
        const bool tracked_slot = node.lookup_page != untracked_page || lookup_.uses_coverage_flags();
        const bool have_membership = !config_.indexed_initial_load && !lookup_.records.empty();
        const bool without_queries = (tracked_slot || have_membership) && lookup_.without_queries();
        const bool record_hints = !without_queries || lookup_.initial_writes < SlotDirectory::initial_write_limit;
        const bool track_slot = record_hints && tracked_slot;
        const bool track_membership = record_hints && have_membership;
        const auto hash = track_slot || track_membership ? SlotDirectory::writable_hash(key, writable_hash_mode_) : 0;
        if (const auto slot = insert_local(node, position, value, track_slot)) {
            if (without_queries) lookup_.record_initial_write();
            if (track_membership) lookup_.note_live_key(hash);
            if (track_slot) lookup_.remember(hash, node.lookup_page, *slot, true, size_);
            remember_key_length(key.size(), code >> 56);
            return true;
        }
        joint_heap::Scope scope(domain_.get());
        stage(joint_heap::Stage::rows);
        const std::string owned(key);
        const auto inserted = rebuild_mutation(Mutation::insert, at, *node.page, owned, value, size_ + 1);
        if (inserted) {
            if (without_queries) lookup_.record_initial_write();
            if (track_membership) lookup_.note_live_key(hash);
            remember_key_length(owned.size(), code >> 56);
            if (record_hints && has_writable_lookup()) remember_rebuilt_slot(owned);
        }
        return inserted;
    }
    bool erase(std::string_view key) { return erase_existing(key); }
private:
    void update_slot(Node& node, std::uint64_t& slot, std::uint64_t value) {
        if (generation_ == UINT64_MAX) throw Error();
        check_local_commit();
        slot = value;
        record_local(node);
    }
public:
    bool update(std::string_view key, std::uint64_t value) {
        if (const auto slot = writable_slot(key)) {
            update_slot(*slot.owner, *const_cast<std::uint64_t*>(slot.value), value);
            return true;
        }
        const auto code = local_leaf::directory_code(key);
        const auto at = route_compact(key, code);
        auto* slot = Edit::locate_value(*root_.pages[at], key, code);
        if (!slot) return false;
        update_slot(*nodes_[at], *slot, value);
        return true;
    }
    std::optional<std::uint64_t> find_base(std::string_view k)const{return nodes_[route(k)]->page->find_base(k);}
    std::optional<std::uint64_t> find_compact(std::string_view key) const noexcept {
        if (key.size() > maximum_key_bytes_ && maximum_key_bytes_ != UINT16_MAX) return {};
        if (!lookup_.slots.empty()) {
            bool use_ordered_lookup = false;
            if (config_.indexed_initial_load) {
                const auto value = lookup_.find(key, use_ordered_lookup);
                if (value || !use_ordered_lookup) return value;
            } else {
                const auto* value = lookup_.find<true>(key, use_ordered_lookup, writable_hash_mode_);
                if (value) return *value;
                if (!use_ordered_lookup) return {};
            }
        } else if (root_.excludes_long_key(key)) return {};
        const auto code = local_leaf::directory_code(key);
        return root_.pages[route_compact(key, code)]->find_compact(key, code);
    }
    std::optional<std::uint64_t> find(std::string_view k)const{return nodes_[route(k)]->page->find(k);}
    template<class OutputRow>
    std::vector<OutputRow> scan_rows(std::string_view lower, std::size_t limit) const {
        std::vector<OutputRow> out;
        if (!limit) return out;
        out.reserve(std::min(size_, limit));
        std::optional<Page::ScanStart> start;
        auto first = root_.pages.size();
        if (!lower.empty() && (lookup_.uses_coverage_flags() || !root_.prefix.empty())) {
            if (const auto slot = writable_slot(lower)) {
                const auto id = slot.owner->lookup_page;
                if (id < nodes_.size() && nodes_[id].get() == slot.owner) {
                    start = slot.owner->page->scan_start_for_slot(slot.identifier);
                    if (start) first = id;
                }
            }
        }
        if (!start) first = lower.empty() ? 0 : route(lower);
        for (auto page = first; page < root_.pages.size() && out.size() < limit; ++page) {
            root_.pages[page]->append_scan_from(lower, limit, out, start);
            // Every later page starts beyond the original lower bound.
            lower = {};
            start.reset();
        }
        return out;
    }
    std::vector<Row> scan(std::string_view lower, std::size_t limit) const {
        return scan_rows<Row>(lower, limit);
    }
    void compact(){if(generation_==UINT64_MAX)throw Error();joint_heap::Scope scope(domain_.get());stage(joint_heap::Stage::rows);auto rows=scan("",SIZE_MAX);auto pieces=canonical(rows,true);publish_structural(0,nodes_.size(),std::move(pieces),size_,false);}
    void verify() const {
        validate_directory(nodes_, root_, size_, generation_);
        std::size_t tracked = 0;
        for (const auto& node : nodes_) {
            validate_page(*node->page);
            if (node->lookup_page != untracked_page) {
                if (!has_writable_lookup() || node->lookup_page >= lookup_.pages.size() ||
                    !lookup_.pages[node->lookup_page].live.matches(*node)) throw Error();
                ++tracked;
            }
        }
        if (has_writable_lookup() && tracked != static_cast<std::size_t>(std::count_if(
                lookup_.pages.begin(), lookup_.pages.end(),
                [](const SlotDirectory::LookupPage& page) { return page.live.owner != nullptr; }))) throw Error();
    }
    bool has_initial_lookup_for_testing() const noexcept { return config_.indexed_initial_load && !lookup_.slots.empty(); }
    std::size_t size()const noexcept{return size_;}std::size_t page_count()const noexcept{return nodes_.size();}
    std::uint64_t generation()const noexcept{return generation_;}const Stats& stats()const noexcept{return stats_;}
    const void* root_identity()const noexcept{return root_.pages.data();}const void* page_identity(std::string_view key)const noexcept{return nodes_[route(key)]->page.get();}
    joint_heap::Domain& budget()noexcept{return *domain_.get();}const joint_heap::Domain& budget()const noexcept{return *domain_.get();}
    void arm(std::size_t ordinal)noexcept{auto& b=budget();b.fail=ordinal;b.attempts=0;b.injected=false;b.armed=true;for(auto& c:b.calls)c=0;}
    void disarm()noexcept{budget().armed=false;}void fail_stage(joint_heap::Stage s)noexcept{fail_stage_=s;}
    std::vector<Page::Geometry> geometry()const{std::vector<Page::Geometry> out;for(const auto& n:nodes_)out.push_back(n->page->geometry());return out;}
    Page::Geometry erase_projection_for_testing(std::string_view key) const {
        const auto code = local_leaf::directory_code(key);
        const auto& page = *nodes_[route_compact(key, code)]->page;
        const auto position = Edit::locate_erase(page, key, code);
        if (!position.found) throw Error();
        return Edit::erase_projection(page, position);
    }
    std::string_view borrowed_key(std::string_view key)const{return nodes_[route(key)]->page->borrowed_key_for_testing(key);}
    std::vector<std::uint64_t> structure()const{
        std::vector<std::uint64_t> out{size_,generation_,stats_.local,stats_.grows,stats_.block_splits,stats_.canonical,stats_.root_publications,stats_.page_splits,stats_.coalesces,stats_.f2_factory,nodes_.size()};
        for(const auto& n:nodes_){out.push_back(reinterpret_cast<std::uintptr_t>(n.get()));out.push_back(reinterpret_cast<std::uintptr_t>(n->page.get()));out.push_back(Edit::arena_address(*n->page));out.push_back(Edit::prefix_address(*n->page));out.push_back(Edit::prefix_length(*n->page));out.push_back(n->version);out.push_back(n->dirty);out.push_back(n->lower.size());for(unsigned char c:n->lower)out.push_back(c);auto p=n->page->encoded_layout_for_testing();out.push_back(p.size());out.insert(out.end(),p.begin(),p.end());}
        for(std::size_t i=0;i<nodes_.size();++i){const auto& r=*nodes_[i];out.push_back(root_.codes[i]);out.push_back(reinterpret_cast<std::uintptr_t>(root_.pages[i]));out.push_back(r.lower.size());for(unsigned char c:r.lower)out.push_back(c);}
        out.push_back(maximum_key_bytes_);
        if (has_writable_lookup()) {
            for (const auto& page : lookup_.pages) {
                out.push_back(reinterpret_cast<std::uintptr_t>(page.live.owner ? page.live.owner->page.get() : nullptr));
                out.push_back(reinterpret_cast<std::uintptr_t>(page.live.owner));
            }
            for (const auto& bucket : lookup_.slots) out.insert(out.end(), bucket.cells.begin(), bucket.cells.end());
        }
        return out;
    }
};
struct TestAccess{
    using WritableSlots = Index::SlotDirectory;
    static std::size_t cached_uncompressed_pages(const Index& index) noexcept {
        return static_cast<std::size_t>(std::count_if(index.lookup_.pages.begin(), index.lookup_.pages.end(),
            [](const Index::SlotDirectory::LookupPage& page) { return page.live.block_count != 0; }));
    }
    static bool has_dense_slot_directory(const Index& index) noexcept {
        return index.lookup_.uses_dense_coverage();
    }
    static bool excludes_long_key(const Index& index, std::string_view key) noexcept {
        return index.root_.excludes_long_key(key);
    }
    static void near_generation_limit(Index& x)noexcept{x.generation_=UINT64_MAX-1;}
    static std::optional<std::uint32_t> slot_identifier(const Index& index, std::string_view key) noexcept {
        const auto code = local_leaf::directory_code(key);
        const auto& page = *index.root_.pages[index.route_compact(key, code)];
        const auto location = Edit::locate_erase(page, key, code);
        if (!location.found) return {};
        return page.physical_slot(location.block, location.entry);
    }
    static std::uintptr_t value_address(const Index& index, std::string_view key) noexcept {
        const auto code = local_leaf::directory_code(key);
        const auto at = index.route_compact(key, code);
        return reinterpret_cast<std::uintptr_t>(Edit::locate_value(*index.root_.pages[at], key, code));
    }
    static std::size_t writable_buckets(const Index& index) noexcept {
        return index.has_writable_lookup() ? index.lookup_.slots.size() : 0;
    }
    static std::optional<std::uint64_t> find_writable_slot(const Index& index, std::string_view key) noexcept {
        if (!index.has_writable_lookup()) return {};
        bool use_ordered_lookup = false;
        if (const auto* value = index.lookup_.find<true>(key, use_ordered_lookup, index.writable_hash_mode_))
            return *value;
        return {};
    }
    static bool erase_profiled(Index& index, std::string_view key, ErasePath& path) {
        return index.erase_existing<true>(key, &path);
    }
    // Fixture-only preparation: create an admitted high-capacity state to isolate C-deletion pressure.
    static void reserve(Index& x,std::string_view key,std::size_t capacity){
        joint_heap::Scope scope(x.domain_.get());const auto at=x.route(key);auto p=Edit::clone(*x.nodes_[at]->page);Edit::grow(*p,capacity);x.validate_page(*p);x.publish_local(at,p,true,true,false,false,x.size_);
    }
};
}




