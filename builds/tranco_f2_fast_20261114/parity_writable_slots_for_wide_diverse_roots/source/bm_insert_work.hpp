#pragma once
// Diagnostic-only, single-threaded, allocation-free counters. No clocks or Page fields.
#include <array>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace bm_insert_work {
enum Phase : unsigned { bulk, read, insert, outer_check, page_insert, page_check,
    block_split, tx_extract, rebuild, page_build, model_fit, root_prepare, phase_count };
inline constexpr const char* phase_names[] = {"bulk", "read", "insert", "outer_check",
    "page_insert", "page_check", "block_split", "tx_extract", "rebuild", "page_build",
    "model_fit", "root_prepare"};
#define BM_INSERT_FIELDS(X) \
    X(requests) X(successful_adds) X(duplicates) X(exceptions) \
    X(outer_checks) X(page_checks) X(page_try_calls) X(page_rebuild_returns) \
    X(reason_full_or_empty) X(reason_prefix) X(reason_arena) \
    X(model_calls) X(directory_comparisons) X(boundary_comparisons) X(payload_blocks) X(exact_comparisons) \
    X(block_split_attempts) X(block_split_commits) X(block_target_objects) X(fence_target_objects) \
    X(block_target_bytes) X(fence_target_bytes) X(entry_shifts) X(tag_shifts) X(split_tail_entries) \
    X(tx_attempts) X(tx_extract_calls) X(tx_commits) X(tx_fallbacks) \
    X(extracted_blocks) X(extracted_rows) X(extracted_suffix_bytes) X(preserved_fence_bytes) \
    X(rebuild_calls) X(rebuild_input_rows) X(rebuild_part_rows) X(scan_materialized_rows) \
    X(page_constructors) X(page_constructor_rows) X(fit_calls) X(empty_fit_calls) X(fit_items) X(fit_key_bytes) \
    X(root_prepare_calls) X(root_binding_objects) X(root_binding_key_bytes) \
    X(cpp_allocation_attempts) X(cpp_allocation_successes) X(cpp_requested_bytes)
#define BM_FIELD_ENUM(n) n,
enum Field : unsigned { BM_INSERT_FIELDS(BM_FIELD_ENUM) field_count };
#undef BM_FIELD_ENUM
#define BM_FIELD_NAME(n) #n,
inline constexpr const char* field_names[] = {BM_INSERT_FIELDS(BM_FIELD_NAME)};
#undef BM_FIELD_NAME
#undef BM_INSERT_FIELDS
struct Counts { std::array<std::uint64_t, field_count> values{}; };
static_assert(std::is_trivially_copyable<Counts>::value, "fixed scalar accounting");
inline bool collecting = false;
inline Phase active = bulk;
inline Counts total;
inline std::array<Counts, phase_count> by_phase{};
inline void add(Field field, std::uint64_t n = 1) noexcept {
    if (!collecting) return;
    total.values[field] += n;
    by_phase[active].values[field] += n; // exclusive innermost phase; totals counted once
}
struct Scope {
    Phase previous;
    explicit Scope(Phase phase) noexcept : previous(active) { active = phase; }
    ~Scope() noexcept { active = previous; }
    Scope(const Scope&) = delete;
};
inline void allocation_attempt() noexcept { add(cpp_allocation_attempts); }
inline void allocation_success(std::size_t n) noexcept {
    add(cpp_allocation_successes); add(cpp_requested_bytes, n);
}
template<class Keys> inline void fitting(const Keys& keys) noexcept {
    add(fit_calls); add(empty_fit_calls, keys.empty()); add(fit_items, keys.size());
    for (const auto key : keys) add(fit_key_bytes, key.size());
}
inline Counts difference(const Counts& after, const Counts& before) noexcept {
    Counts out;
    for (unsigned i = 0; i < field_count; ++i) out.values[i] = after.values[i] - before.values[i];
    return out;
}
inline void accumulate(Counts& to, const Counts& from) noexcept {
    for (unsigned i = 0; i < field_count; ++i) to.values[i] += from.values[i];
}
} // namespace bm_insert_work
