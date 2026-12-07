#include "f2_adapter.hpp"
#include "adapter_identity.hpp"
#include "local_index.hpp"
#include <limits>
namespace sib=string_index_bench::v1;
std::unique_ptr<sib::Index> make_frozen_f2_index(const sib::Parameters&);
namespace f2_integration {
std::size_t positive(const std::string& text){
    if(text.empty())throw std::invalid_argument("positive decimal required");std::size_t n=0;
    for(unsigned char c:text){if(c<'0'||c>'9'||n>(SIZE_MAX-(c-'0'))/10)throw std::invalid_argument("positive decimal overflow or syntax");n=n*10+c-'0';}
    if(!n)throw std::invalid_argument("positive decimal required");return n;
}
local_tx::Config config(const sib::Parameters& p){
    local_tx::Config c;bool occupancy=false,page=false,peak=false,indexed=false;
    for(const auto& x:p){
        if(x.first=="occupancy"&&!occupancy){occupancy=true;c.occupancy=positive(x.second);if(c.occupancy!=15&&c.occupancy!=16)throw std::invalid_argument("occupancy must be 15 or 16");}
        else if(x.first=="page_arena_cap"&&!page){page=true;c.page_arena_cap=positive(x.second);if(c.page_arena_cap>UINT32_MAX)throw std::invalid_argument("page_arena_cap exceeds 32-bit offsets");}
        else if(x.first=="requested_peak_cap"&&!peak){peak=true;c.requested_peak_cap=positive(x.second);}
        else if(x.first=="indexed_initial_load"&&!indexed){
            indexed=true;
            if(x.second!="on"&&x.second!="off")throw std::invalid_argument("indexed_initial_load must be on or off");
            c.indexed_initial_load=x.second=="on";
        }
        else throw std::invalid_argument("unknown or duplicate parameter");
    }return c;
}
class ArenaAdapter final:public sib::Index,public ArenaDiagnostics{
    local_tx::Config config_;
    joint_heap::Owner domain_; // Outlives core and its allocation header.
    std::unique_ptr<local_tx::Index> core_;
    bool compact_lookup_;
    const local_tx::Index& built()const{if(!core_)throw std::logic_error("bulk_load required before data operations");return *core_;}
    local_tx::Index& mut(){if(!core_)throw std::logic_error("bulk_load required before data operations");return *core_;}
public:
    explicit ArenaAdapter(local_tx::Config c, bool compact):config_(c),domain_(c.requested_peak_cap),compact_lookup_(compact){config_.shared_budget=domain_.get();}
    sib::Descriptor descriptor()const override{
        sib::Descriptor d;d.implementation="F2 bounded arena block insertion (opt-in)";d.implementation_version=F2_INTEGRATION_SOURCE_LOCK;d.adapter_version=F2_INTEGRATION_ADAPTER_SHA;
        auto& c=d.capabilities;c.bulk_load=sib::Support::adapted;c.find=c.insert=c.update=c.erase=c.scan=sib::Support::native;c.keys.max_bytes=UINT32_MAX;
        d.adaptation_notes="origin=frozen F2; arena_local=on; lookup_mode=";
        d.adaptation_notes+=compact_lookup_ ? "compact" : "base";
        d.adaptation_notes+="; single-threaded; local insert edits the affected block; arena and block pool relocation is amortized; canonical fallback can use F2 DetachedFactory; bulk_load encodes input directly into owned pages under the shared requested-new budget; scan collects owning keys directly; range_sum unsupported; page_arena_cap=";
        d.adaptation_notes+=std::to_string(config_.page_arena_cap)+"; requested_peak_cap="+std::to_string(config_.requested_peak_cap)+"; occupancy="+std::to_string(config_.occupancy)+"; reserve_growth="+(config_.reserve_growth ? "on (larger byte-heavy arenas grow on demand)" : "off");
        d.adaptation_notes += config_.indexed_initial_load ? "; indexed_initial_load=on" : "; indexed_initial_load=off";
        return d;
    }
    void bulk_load(const std::vector<sib::Row>& rows)override{
        if(core_)throw std::logic_error("second bulk_load is not allowed");
        const auto checked = local_tx::Index::validate_initial_rows(rows,
            [](const char* reason) { throw std::invalid_argument(reason); });
        joint_heap::Scope scope(domain_.get());
        auto next = std::unique_ptr<local_tx::Index>(new local_tx::Index(rows, config_, checked));
        core_.swap(next);
    }
    std::optional<sib::Value> find(std::string_view key)const override{
        const auto& index = built();
        return compact_lookup_ ? index.find_compact(key) : index.find_base(key);
    }
    sib::InsertResult insert(std::string_view key,sib::Value value)override{return mut().insert(key,value)?sib::InsertResult::inserted:sib::InsertResult::already_exists;}
    sib::UpdateResult update(std::string_view key,sib::Value value)override{return mut().update(key,value)?sib::UpdateResult::updated:sib::UpdateResult::not_found;}
    sib::EraseResult erase(std::string_view key)override{return mut().erase(key)?sib::EraseResult::erased:sib::EraseResult::not_found;}
    sib::Value range_sum(std::string_view,std::string_view)const override{throw sib::UnsupportedOperation("range_sum unsupported");}
    std::vector<sib::Row> scan(std::string_view lower, std::size_t limit) const override {
        return built().scan_rows<sib::Row>(lower, limit);
    }
    sib::MemoryUsage memory_usage()const override{
        sib::MemoryUsage m;m.index_owned_bytes=domain_.get()->live;m.adapter_owned_bytes=sizeof(*this)+sizeof(joint_heap::Domain);m.retained_input_bytes=0;
        m.accounting_notes="core object and all retained core operator-new requests share the Index domain; adapter object plus Domain bookkeeping reported separately; no retained caller input; excludes allocation headers/alignment/malloc overhead and returned scan rows; requested-new peak is construction/mutation-only, not RSS or a query-output cap";return m;
    }
    joint_heap::Domain& budget()noexcept override{return *domain_.get();}
    void arm(std::size_t ordinal)noexcept override{auto& b=budget();b.fail=ordinal;b.attempts=0;b.injected=false;b.armed=true;for(auto& c:b.calls)c=0;}
    void disarm()noexcept override{budget().armed=false;}
    bool loaded()const noexcept override{return bool(core_);}
    std::vector<std::uint64_t> snapshot()const override{std::vector<std::uint64_t> out{bool(core_),reinterpret_cast<std::uintptr_t>(core_.get()),domain_.get()->live};if(core_){auto data=core_->structure();out.insert(out.end(),data.begin(),data.end());out.push_back(reinterpret_cast<std::uintptr_t>(core_->root_identity()));}return out;}
    void verify()const override{built().verify();}
    std::string_view borrowed_key(std::string_view key)const override{return built().borrowed_key(key);}
    std::size_t factory_commits()const override{return built().stats().f2_factory;}
    const void* root_identity()const override{return built().root_identity();}
};
}
std::unique_ptr<sib::Index> make_f2_arena_local_index(const sib::Parameters& p){
    sib::Parameters settings;
    bool compact = true;
    bool have_lookup = false;
    bool reserve_growth = false;
    bool have_reserve_growth = false;
    for (const auto& parameter : p) {
        if (parameter.first == "reserve_growth") {
            if (have_reserve_growth || (parameter.second != "on" && parameter.second != "off"))
                throw std::invalid_argument("reserve_growth must be on or off");
            have_reserve_growth = true;
            reserve_growth = parameter.second == "on";
            continue;
        }
        if (parameter.first != "lookup") {
            settings.push_back(parameter);
            continue;
        }
        if (have_lookup || (parameter.second != "base" && parameter.second != "compact")) {
            throw std::invalid_argument("lookup must be base or compact");
        }
        have_lookup = true;
        compact = parameter.second == "compact";
    }
    auto config = f2_integration::config(settings);
    config.reserve_growth = reserve_growth;
    return std::make_unique<f2_integration::ArenaAdapter>(config, compact);
}
std::unique_ptr<sib::Index> make_bm_tx_experiment_index(const sib::Parameters& p){
    bool seen=false,on=false;sib::Parameters rest;
    for(const auto& x:p){if(x.first=="arena_local"){if(seen)throw std::invalid_argument("duplicate arena_local");seen=true;if(x.second=="on")on=true;else if(x.second!="off")throw std::invalid_argument("arena_local must be on or off");}else rest.push_back(x);}
    if(on)return make_f2_arena_local_index(rest);
    if(!rest.empty())throw std::invalid_argument("local parameters require arena_local=on");return make_frozen_f2_index({});
}
