#pragma once
#include "index_contract.h"
#include "budget_heap.hpp"
namespace f2_integration {
// Diagnostics are not part of string-index/v1 and are never required by a benchmark runner.
struct ArenaDiagnostics{
    virtual ~ArenaDiagnostics()=default;
    virtual joint_heap::Domain& budget()noexcept=0;
    virtual void arm(std::size_t ordinal)noexcept=0;
    virtual void disarm()noexcept=0;
    virtual bool loaded()const noexcept=0;
    virtual std::vector<std::uint64_t> snapshot()const=0;
    virtual void verify()const=0;
    virtual std::string_view borrowed_key(std::string_view key)const=0;
    virtual std::size_t factory_commits()const=0;
    virtual const void* root_identity()const=0;
};
}
// Actual project factory symbol: empty/default parameters preserve frozen F2.
std::unique_ptr<string_index_bench::v1::Index> make_bm_tx_experiment_index(const string_index_bench::v1::Parameters& parameters);
// Distinct opt-in package entry: selecting this symbol explicitly selects the candidate.
std::unique_ptr<string_index_bench::v1::Index> make_f2_arena_local_index(const string_index_bench::v1::Parameters& parameters);
