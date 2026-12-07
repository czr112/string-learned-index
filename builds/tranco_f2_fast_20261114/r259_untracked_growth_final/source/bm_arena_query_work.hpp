#pragma once
#include "bm_insert_work.hpp"
namespace bm_arena_query_work {
inline std::array<std::uint64_t, bm_insert_work::phase_count> fallbacks{};
inline void fallback() noexcept {
    if (bm_insert_work::collecting) ++fallbacks[bm_insert_work::active];
}
}

namespace bm_arena_edge { inline bm_insert_work::Phase last_phase=bm_insert_work::bulk; }
