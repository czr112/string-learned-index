#include "adapter_identity.hpp"
#include "frozen_f2_adapter.hpp"
std::unique_ptr<string_index_bench::v1::Index> make_frozen_f2_index(const string_index_bench::v1::Parameters& p){return make_frozen_f2_impl(p);}
