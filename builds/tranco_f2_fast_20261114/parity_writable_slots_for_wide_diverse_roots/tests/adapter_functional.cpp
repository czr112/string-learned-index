#include "f2_adapter.hpp"
#include "joint_index.hpp"
#include <cassert>
#include <cstdio>
#include <functional>
#include <map>
#include <random>
namespace sib=string_index_bench::v1;using Diag=f2_integration::ArenaDiagnostics;
struct Less{bool operator()(std::string_view a,std::string_view b)const{return static_physical::compare(a,b)<0;}};
using Oracle=std::map<std::string,std::uint64_t,Less>;
std::string key(std::uint64_t n,std::size_t length=8){std::string s(length,'\0');for(unsigned i=0;i<std::min<std::size_t>(8,length);++i)s[i]=char(n>>(56-8*i));for(unsigned i=8;i<length;++i)s[i]=char((n*131+i*29)>>(i%7));return s;}
std::vector<sib::Row> fixture(unsigned n,std::size_t length=8){std::vector<sib::Row> r;for(unsigned i=0;i<n;++i)r.push_back({key(i*2,length),i});return r;}
Oracle oracle(const std::vector<sib::Row>& rows){Oracle o;for(const auto& r:rows)o.emplace(r.key,r.value);return o;}
std::vector<joint_tx::Row> core_rows(const Oracle& o){std::vector<joint_tx::Row> r;for(const auto& x:o)r.push_back({x.first,x.second});return r;}
Diag& diag(sib::Index& i){auto* p=dynamic_cast<Diag*>(&i);assert(p);return *p;}
void check(const sib::Index& i,const Oracle& o){auto rows=i.scan("",SIZE_MAX);assert(rows.size()==o.size());auto it=o.begin();for(const auto& r:rows){assert(r.key==it->first&&r.value==it->second&&i.find(r.key)==r.value);++it;}if(auto* p=dynamic_cast<const Diag*>(&i))p->verify();}
void check_ref(const joint_tx::Index& ref,const Oracle& o){ref.verify();auto rows=ref.scan("",SIZE_MAX);assert(rows.size()==o.size());auto it=o.begin();for(const auto& r:rows){assert(r.key==it->first&&r.value==it->second&&ref.find(r.key)==r.value);++it;}}
void both(sib::Index& a,sib::Index& b,joint_tx::Index& ref,const Oracle& o){check(a,o);check(b,o);ref.verify();auto rows=ref.scan("",SIZE_MAX);assert(rows.size()==o.size());auto it=o.begin();for(const auto& r:rows){assert(r.key==it->first&&r.value==it->second);++it;}}
template<class F>void invalid(F f){bool yes=false;try{f();}catch(const std::invalid_argument&){yes=true;}assert(yes);}
bool same(const sib::Descriptor& a,const sib::Descriptor& b){return a.implementation==b.implementation&&a.implementation_version==b.implementation_version&&a.adapter_version==b.adapter_version&&a.adaptation_notes==b.adaptation_notes&&a.capabilities.keys.max_bytes==b.capabilities.keys.max_bytes;}
void selection_contract(){
    auto off=make_bm_tx_experiment_index({}),explicit_off=make_bm_tx_experiment_index({{"arena_local","off"}}),on=make_bm_tx_experiment_index({{"arena_local","on"}}),package=make_f2_arena_local_index({});
    assert(!dynamic_cast<Diag*>(off.get())&&dynamic_cast<Diag*>(on.get()));assert(same(off->descriptor(),explicit_off->descriptor())&&same(on->descriptor(),package->descriptor()));
    for(const auto& p:std::vector<sib::Parameters>{{{"arena_local","bad"}},{{"arena_local","on"},{"arena_local","off"}},{{"page_arena_cap","64"}},{{"arena_local","on"},{"occupancy","1"}},{{"arena_local","on"},{"requested_peak_cap","-1"}},{{"arena_local","on"},{"requested_peak_cap","184467440737095516160"}},{{"arena_local","on"},{"page_arena_cap","0"}},{{"arena_local","on"},{"occupancy","15"},{"occupancy","16"}}})invalid([&]{make_bm_tx_experiment_index(p);});
    auto before=on->descriptor();auto& d=diag(*on);assert(on->memory_usage().index_owned_bytes==0&&on->memory_usage().retained_input_bytes==0);
    bool logic=false;try{on->find("");}catch(const std::logic_error&){logic=true;}assert(logic);
    invalid([&]{on->bulk_load({{"b",1},{"a",2}});});invalid([&]{on->bulk_load({{"a",1},{"a",2}});});assert(!d.loaded()&&d.budget().live==0);
    std::vector<sib::Row> rows{{"",0},{std::string("a\0",2),UINT64_MAX},{std::string(1,char(0x80)),7},{std::string(1,char(0xff)),8}};auto o=oracle(rows);on->bulk_load(rows);check(*on,o);assert(same(before,on->descriptor()));
    const auto snap=d.snapshot();logic=false;try{on->bulk_load({});}catch(const std::logic_error&){logic=true;}assert(logic&&d.snapshot()==snap);
    bool unsupported=false;try{on->range_sum("","z");}catch(const sib::UnsupportedOperation&){unsupported=true;}assert(unsupported&&d.snapshot()==snap);
    assert(on->memory_usage().index_owned_bytes==d.budget().live&&d.budget().live>0&&on->memory_usage().adapter_owned_bytes.value()>sizeof(joint_heap::Domain));
    std::puts("{\"suite\":\"factory_selection_contract\",\"default_off\":true,\"invalid_parameters\":8,\"descriptor_stable\":true}");
}
void ownership_long(){
    for(auto factory:{make_bm_tx_experiment_index,make_f2_arena_local_index}){
        std::vector<sib::Row> owned;
        {auto p=factory({});std::vector<sib::Row> rows{{"",0},{"a",1},{std::string("a\0",2),2},{std::string("a\0b",3),3},{std::string(131072,'p')+std::string("\0\xff",2),4},{std::string(1,char(0x7f)),5},{std::string(1,char(0x80)),6},{std::string(1,char(0xff)),UINT64_MAX}};
            std::sort(rows.begin(),rows.end(),[](const auto& a,const auto& b){return Less{}(a.key,b.key);});auto o=oracle(rows);p->bulk_load(rows);for(auto& x:rows)x.key.assign("changed");check(*p,o);owned=p->scan("",SIZE_MAX);assert(p->update("a",999)==sib::UpdateResult::updated);assert(owned[1].value==1);
        }
        assert(owned.size()==8&&owned[1].key=="a"&&owned[1].value==1);bool long_found=false;for(const auto& r:owned)long_found|=r.key.size()>131072;assert(long_found);
    }
    // Domain-tagged scan output can outlive Adapter, core, and their Owner references.
    const auto domains=joint_heap::live_domains;
    {std::vector<sib::Row> out;{auto p=make_f2_arena_local_index({});p->bulk_load({{"",0},{std::string(40,'q'),1}});auto& d=diag(*p);{joint_heap::Scope scope(&d.budget());out=p->scan("",2);}p.reset();assert(joint_heap::live_domains==domains+1&&out[1].key==std::string(40,'q'));}assert(out[1].value==1);}
    assert(joint_heap::live_domains==domains);
    std::puts("{\"suite\":\"adapter_ownership\",\"long_key_bytes\":131074,\"scan_survives_destroy\":true,\"shared_domain_lifetime\":true}");
}
using Setup=std::function<std::unique_ptr<sib::Index>()>;using Op=std::function<void(sib::Index&)>;using Apply=std::function<void(joint_tx::Index&,Oracle&)>;
std::size_t sweep(const char* label,const Setup& setup,const Op& op,const Apply& apply){
    auto p=setup();auto& d=diag(*p);auto rows=p->scan("",SIZE_MAX);auto o=oracle(rows);joint_tx::Index ref(core_rows(o));auto initial=d.snapshot();auto live=d.budget().live;std::size_t failures=0,calls=0;bool success=false;
    for(std::size_t n=1;n<20000;++n){assert(d.snapshot()==initial&&d.budget().live==live);d.arm(n);bool failed=false;try{op(*p);}catch(const std::bad_alloc&){failed=true;}d.disarm();
        if(failed){assert(d.budget().injected&&d.snapshot()==initial&&d.budget().live==live);check(*p,o);++failures;}
        else{success=true;calls=d.budget().attempts;apply(ref,o);check(*p,o);check_ref(ref,o);break;}
    }
    assert(success&&failures==calls);if(!o.empty()){auto first=*o.begin();assert(p->update(first.first,first.second)==sib::UpdateResult::updated);check(*p,o);}
    auto* domain=&d.budget();joint_heap::retain(domain);p.reset();assert(domain->live==0);joint_heap::drop(domain);
    std::printf("{\"suite\":\"%s\",\"allocation_failures\":%zu,\"success_allocations\":%zu}\n",label,failures,calls);return failures;
}
void bulk_fault(){
    auto rows=fixture(24,16);auto o=oracle(rows);const auto domains=joint_heap::live_domains;std::size_t failures=0,calls=0;bool success=false;
    for(std::size_t n=1;n<2000;++n){auto p=make_f2_arena_local_index({});auto& d=diag(*p);auto before=d.snapshot();d.arm(n);bool failed=false;try{p->bulk_load(rows);}catch(const std::bad_alloc&){failed=true;}d.disarm();
        if(failed){assert(d.budget().injected&&!d.loaded()&&d.snapshot()==before&&d.budget().live==0);++failures;}else{success=true;calls=d.budget().attempts;check(*p,o);}
        auto* domain=&d.budget();joint_heap::retain(domain);p.reset();assert(domain->live==0);joint_heap::drop(domain);assert(joint_heap::live_domains==domains);if(success)break;
    }assert(success&&calls==failures);
    auto invalid_rows = make_f2_arena_local_index({{"requested_peak_cap", "1"}});
    invalid([&] { invalid_rows->bulk_load({{"b", 1}, {"a", 2}}); });
    invalid([&] { invalid_rows->bulk_load({{"a", 1}, {"a", 2}}); });
    assert(!diag(*invalid_rows).loaded() && diag(*invalid_rows).budget().live == 0);
    auto limited=make_f2_arena_local_index({{"requested_peak_cap","1"}});auto& d=diag(*limited);bool failed=false;try{limited->bulk_load({});}catch(const std::bad_alloc&){failed=true;}assert(failed&&!d.loaded()&&d.budget().live==0&&d.budget().peak<=1);
    std::printf("{\"suite\":\"adapter_bulk_fault\",\"allocation_failures\":%zu,\"includes_core_object_and_page_build\":true}\n",failures);
}
std::unique_ptr<sib::Index> factory_fixture(){
    auto p=make_bm_tx_experiment_index({{"arena_local","on"},{"occupancy","16"},{"page_arena_cap","24"}});p->bulk_load(fixture(16));for(unsigned n=0;n<8;++n)assert(p->erase(key(n*2))==sib::EraseResult::erased);assert(diag(*p).factory_commits()==0);return p;
}
std::string pending_factory(){auto k=key(17);k.append(11,'q');return k;}
void fault_suites(){
    bulk_fault();std::size_t total=0;
    total+=sweep("adapter_real_f2_factory_fault",factory_fixture,[](sib::Index& p){auto& d=diag(p);auto before=d.factory_commits();auto root=d.root_identity();assert(p.insert(pending_factory(),777)==sib::InsertResult::inserted);assert(d.factory_commits()==before+1&&d.root_identity()==root);},[](joint_tx::Index& r,Oracle& o){assert(r.insert(pending_factory(),777));o.emplace(pending_factory(),777);});
    total+=sweep("adapter_grow_split_fault",[]{auto p=make_f2_arena_local_index({{"occupancy","16"}});p->bulk_load(fixture(16));return p;},[](sib::Index& p){assert(p.insert(key(17),77)==sib::InsertResult::inserted);},[](joint_tx::Index& r,Oracle& o){assert(r.insert(key(17),77));o.emplace(key(17),77);});
    total+=sweep("adapter_erase_fault",[]{auto p=make_f2_arena_local_index({});p->bulk_load(fixture(24));return p;},[](sib::Index& p){assert(p.erase(key(8))==sib::EraseResult::erased);},[](joint_tx::Index& r,Oracle& o){assert(r.erase(key(8)));o.erase(key(8));});
    total+=sweep("adapter_update_fault",[]{auto p=make_f2_arena_local_index({});p->bulk_load(fixture(24));return p;},[](sib::Index& p){assert(p.update(key(8),999)==sib::UpdateResult::updated);},[](joint_tx::Index& r,Oracle& o){assert(r.update(key(8),999));o[key(8)]=999;});
    total+=sweep("adapter_root_split_fault",[]{auto p=make_f2_arena_local_index({});p->bulk_load(fixture(2048));return p;},[](sib::Index& p){assert(p.insert(key(100000),1)==sib::InsertResult::inserted);},[](joint_tx::Index& r,Oracle& o){assert(r.insert(key(100000),1));o.emplace(key(100000),1);});
    auto aliases=[]{auto p=make_f2_arena_local_index({});p->bulk_load({{"",0},{std::string(40,'A'),2},{std::string(1,char(0xff)),3}});return p;};
    total+=sweep("adapter_alias_insert_fault",aliases,[](sib::Index& p){auto& d=diag(p);auto view=d.borrowed_key(std::string(40,'A'));const auto address=view.data();try{assert(p.insert(view.substr(1),8)==sib::InsertResult::inserted);}catch(...){assert(d.borrowed_key(std::string(40,'A')).data()==address&&view==std::string(40,'A'));throw;}},[](joint_tx::Index& r,Oracle& o){auto k=std::string(39,'A');assert(r.insert(k,8));o.emplace(k,8);});
    std::printf("{\"suite\":\"adapter_mutation_fault_total\",\"allocation_failures\":%zu}\n",total);
}
void mixed_and_churn(){
    auto off=make_bm_tx_experiment_index({}),on=make_bm_tx_experiment_index({{"arena_local","on"}});auto initial=fixture(128,16);auto o=oracle(initial);off->bulk_load(initial);on->bulk_load(initial);joint_tx::Index ref(core_rows(o));std::mt19937_64 random(132789);unsigned successes=0;
    for(unsigned n=0;n<1200;++n){auto id=random()%180;auto k=id?key(id*7,16):std::string{};if(id%23==0)k=std::string(4096,'p')+k;if(id%17==0)k.insert(k.begin(),char(0xff));auto value=random();auto kind=random()%3;bool expected;auto before=diag(*on).snapshot();
        if(kind==0){expected=o.emplace(k,value).second;assert((off->insert(k,value)==sib::InsertResult::inserted)==expected&&(on->insert(k,value)==sib::InsertResult::inserted)==expected&&ref.insert(k,value)==expected);}
        else if(kind==1){expected=o.erase(k)!=0;assert((off->erase(k)==sib::EraseResult::erased)==expected&&(on->erase(k)==sib::EraseResult::erased)==expected&&ref.erase(k)==expected);}
        else{auto it=o.find(k);expected=it!=o.end();if(expected)it->second=value;assert((off->update(k,value)==sib::UpdateResult::updated)==expected&&(on->update(k,value)==sib::UpdateResult::updated)==expected&&ref.update(k,value)==expected);}
        successes+=expected;if(!expected)assert(diag(*on).snapshot()==before);both(*off,*on,ref,o);
        auto lower=key(random()%1400,16);auto limit=random()%20;auto a=off->scan(lower,limit),b=on->scan(lower,limit);auto it=o.lower_bound(lower);assert(a.size()==b.size());std::size_t x=0;for(const auto& r:a){assert(it!=o.end()&&r.key==it->first&&r.value==it->second&&b[x].key==r.key&&b[x].value==r.value);++it;++x;}assert(x==limit||it==o.end());
    }
    std::printf("{\"suite\":\"real_factory_adapter_mixed\",\"operations\":1200,\"successful\":%u,\"finite_scans\":1200,\"frozen_local_reference_map\":true}\n",successes);
    auto c=make_f2_arena_local_index({});auto rows=fixture(256,16);o=oracle(rows);c->bulk_load(rows);joint_tx::Index canonical(core_rows(o));for(unsigned n=0;n<1024;++n){auto k=o.begin()->first;assert(c->erase(k)==sib::EraseResult::erased&&canonical.erase(k));o.erase(k);check(*c,o);check_ref(canonical,o);auto fresh=key(10000+n,16);assert(c->insert(fresh,n)==sib::InsertResult::inserted&&canonical.insert(fresh,n));o.emplace(fresh,n);check(*c,o);check_ref(canonical,o);}
    std::puts("{\"suite\":\"adapter_churn\",\"rounds\":1024,\"individual_operations\":2048}");
}
int main(){std::setvbuf(stdout,nullptr,_IONBF,0);selection_contract();ownership_long();fault_suites();mixed_and_churn();std::puts("{\"status\":\"passed\",\"timing\":false}");}

