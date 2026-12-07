#include "joint_index.hpp"
#include "local_index.hpp"
#include <cassert>
#include <cstdio>
#include <functional>
#include <map>
#include <random>
using Row=local_tx::Row;using Index=local_tx::Index;using Config=local_tx::Config;
struct Less{bool operator()(std::string_view a,std::string_view b)const{return local_tx::compare(a,b)<0;}};
using Oracle=std::map<std::string,std::uint64_t,std::less<>>;
std::string key(std::uint64_t n,std::size_t length=16){std::string s(length,'\0');for(unsigned i=0;i<std::min<std::size_t>(8,length);++i)s[i]=char(n>>(56-8*i));for(unsigned i=8;i<length;++i)s[i]=char((n*131+i*29)>>(i%7));return s;}
std::vector<Row> fixture(std::size_t n,std::size_t length=16){std::vector<Row> r;for(std::size_t i=0;i<n;++i)r.push_back({key(i*2,length),i+1});return r;}
Oracle oracle(const std::vector<Row>& r){Oracle o;for(const auto& x:r)o.emplace(x.key,x.value);return o;}
std::vector<Row> materialize(const Oracle& o){std::vector<Row> r;for(const auto& x:o)r.push_back({x.first,x.second});return r;}
void check(const Index& i,const joint_tx::Index& ref,const Oracle& o){
    i.verify();ref.verify();assert(i.size()==o.size()&&ref.size()==o.size());auto a=i.scan("",SIZE_MAX),b=ref.scan("",SIZE_MAX);assert(a.size()==o.size()&&b.size()==o.size());auto it=o.begin();
    for(std::size_t n=0;n<a.size();++n,++it){assert(a[n].key==it->first&&a[n].value==it->second&&b[n].key==it->first&&b[n].value==it->second);assert(i.find(it->first)==it->second&&ref.find(it->first)==it->second);}
    assert(i.budget().live<=i.budget().limit);
}
using Setup=std::function<std::unique_ptr<Index>()>;
using Op=std::function<void(Index&)>;using RefOp=std::function<void(joint_tx::Index&,Oracle&)>;
std::size_t sweep(const char* name,const Setup& setup,const Op& op,const RefOp& apply){
    auto i=setup();auto rows=i->scan("",SIZE_MAX);auto o=oracle(rows);joint_tx::Index ref(rows);std::size_t failures=0,calls=0;bool success=false;
    auto* d=&i->budget();joint_heap::retain(d);const auto initial_structure=i->structure();const auto initial_live=d->live;
    for(std::size_t ordinal=1;ordinal<20000;++ordinal){
        assert(i->structure()==initial_structure&&d->live==initial_live);
        const auto before=i->structure();const auto live=d->live;const auto root=i->root_identity();i->arm(ordinal);bool failed=false;
        try{op(*i);}catch(const std::bad_alloc&){failed=true;}i->disarm();
        if(failed){assert(d->injected&&i->structure()==before&&d->live==live&&i->root_identity()==root);check(*i,ref,o);++failures;
            // All failures return to the exact same initial layout, versions, dirty flags and capacities.
        }else{success=true;calls=d->attempts;apply(ref,o);check(*i,ref,o);break;}
    }
    assert(success&&calls==failures);if(!o.empty()){const auto first=*o.begin();assert(i->update(first.first,first.second));assert(ref.update(first.first,first.second));check(*i,ref,o);}i.reset();assert(d->live==0);joint_heap::drop(d);
    std::printf("{\"suite\":\"%s\",\"allocation_failures\":%zu,\"success_allocations\":%zu,\"differential\":true}\n",name,failures,calls);return failures;
}
std::unique_ptr<Index> B_pressure(){
    auto i=std::make_unique<Index>(fixture(256));auto o=oracle(fixture(256));
    for(unsigned n=0;n<10000;++n){auto k=o.begin()->first;auto projected=i->erase_projection_for_testing(k);
        if(projected.B>2*(projected.n/15+(projected.n%15!=0))+2)return i;
        assert(i->erase(k));o.erase(k);auto fresh=key(10000+n);assert(i->insert(fresh,n));o.emplace(fresh,n);
    }assert(false&&"B pressure fixture not reached");return {};
}
void fault_suites(){
    auto simple=[](std::size_t n,std::size_t len=8){return [=]{return std::make_unique<Index>(fixture(n,len));};};
    std::size_t total=0;
    total+=sweep("grow_plus_block_split_fault",[]{Config c;c.occupancy=16;return std::make_unique<Index>(fixture(16,8),c);},
        [](Index& i){auto s=i.stats();const auto p=i.page_identity(key(0,8)),r=i.root_identity();assert(i.insert(key(17,8),777));assert(i.stats().grows==s.grows+1&&i.stats().block_splits==s.block_splits+1&&i.root_identity()==r&&i.page_identity(key(0,8))==p&&i.stats().root_publications==s.root_publications);},
        [](joint_tx::Index& r,Oracle& o){assert(r.insert(key(17,8),777));o.emplace(key(17,8),777);});
    total+=sweep("local_erase_fault",simple(24),[](Index& i){assert(i.erase(key(8,8)));},[](joint_tx::Index& r,Oracle& o){assert(r.erase(key(8,8)));o.erase(key(8,8));});
    total+=sweep("local_update_fault",simple(24),[](Index& i){assert(i.update(key(8,8),999));},[](joint_tx::Index& r,Oracle& o){assert(r.update(key(8,8),999));o[key(8,8)]=999;});
    total+=sweep("canonical_prefix_fault",simple(24),[](Index& i){assert(i.insert(std::string(1,char(0xff))+"outlier",7));},[](joint_tx::Index& r,Oracle& o){auto k=std::string(1,char(0xff))+"outlier";assert(r.insert(k,7));o.emplace(k,7);});
    total+=sweep("page_split_root_fault",simple(2048),[](Index& i){assert(i.insert(key(100000,8),1));assert(i.page_count()==2);},[](joint_tx::Index& r,Oracle& o){assert(r.insert(key(100000,8),1));o.emplace(key(100000,8),1);});
    total+=sweep("coalesce_root_fault",simple(2049),[](Index& i){assert(i.erase(key(4096,8)));assert(i.page_count()==1);},[](joint_tx::Index& r,Oracle& o){assert(r.erase(key(4096,8)));o.erase(key(4096,8));});
    total += sweep("erase_stable_separator", simple(4100), [](Index& i) {
        const auto separator = key(4096, 8);
        const auto root = i.root_identity();
        const auto page = i.page_identity(separator);
        const auto publications = i.stats().root_publications;
        assert(i.erase(separator) && !i.find_compact(separator));
        const auto next = i.scan(separator, 1);
        assert(next.size() == 1 && next.front().key == key(4098, 8));
        assert(i.root_identity() == root && i.page_identity(separator) == page &&
               i.stats().root_publications == publications);
    }, [](joint_tx::Index& ref, Oracle& oracle) {
        const auto separator = key(4096, 8);
        assert(ref.erase(separator));
        oracle.erase(separator);
    });
    {
        const auto rows = fixture(4100, 8);
        Index index(rows);
        const auto separator = key(4096, 8);
        assert(index.erase(separator));
        assert(index.insert(separator, 777) && index.find_compact(separator) == 777);
        index.verify();
    }
    total += sweep("erase_B_pressure_fault", B_pressure, [](Index& i) {
        const auto key = i.scan("", 1).front().key;
        const auto before = i.geometry().front();
        const auto next = i.erase_projection_for_testing(key);
        const auto root = i.root_identity();
        const auto stats = i.stats();
        assert(i.erase(key));
        assert(i.stats().canonical == stats.canonical + 1);
        if (next.H <= 2 * next.L + 4096 && next.C <= 4 * next.L + 8192) {
            const auto after = i.geometry().front();
            assert(i.root_identity() == root && after.H == before.H && after.C == before.C &&
                   after.B < before.B);
        }
    }, [](joint_tx::Index& ref, Oracle& oracle) {
        const auto key = oracle.begin()->first;
        assert(ref.erase(key));
        oracle.erase(key);
    });
    total+=sweep("erase_H_pressure_fault",[]{Config c;c.page_arena_cap=65536;std::vector<Row> rows{{"a",1},{std::string(12000,'z'),2}};return std::make_unique<Index>(rows,c);},
        [](Index& i){auto k=std::string(12000,'z');auto g=i.erase_projection_for_testing(k);assert(g.H>2*g.L+4096);auto s=i.stats();assert(i.erase(k));assert(i.stats().canonical==s.canonical+1);},
        [](joint_tx::Index& r,Oracle& o){auto k=std::string(12000,'z');assert(r.erase(k));o.erase(k);});
    total+=sweep("erase_C_pressure_fault",[]{auto i=std::make_unique<Index>(fixture(16,8));auto g=i->geometry()[0];local_tx::TestAccess::reserve(*i,key(0,8),4*g.L+8192);return i;},
        [](Index& i){auto g=i.erase_projection_for_testing(key(8,8));assert(g.H<=2*g.L+4096&&g.C>4*g.L+8192);auto s=i.stats();assert(i.erase(key(8,8)));assert(i.stats().canonical==s.canonical+1);},
        [](joint_tx::Index& r,Oracle& o){assert(r.erase(key(8,8)));o.erase(key(8,8));});
    total+=sweep("compact_all_fault",simple(48),[](Index& i){i.compact();},[](joint_tx::Index& r,Oracle&){r.compact();});
    total+=sweep("rejected_coalesce_fault",[]{Config c;c.page_arena_cap=16;return std::make_unique<Index>(fixture(40,8),c);},
        [](Index& i){auto first=i.page_identity(key(0,8));const auto pages=i.page_count(),merges=i.stats().coalesces;assert(i.erase(key(32,8)));assert(i.page_count()==pages&&i.stats().coalesces==merges&&i.page_identity(key(0,8))==first);},
        [](joint_tx::Index& r,Oracle& o){assert(r.erase(key(32,8)));o.erase(key(32,8));});
    total+=sweep("empty_first_page_fault",[]{Config c;c.page_arena_cap=8;std::vector<Row> r{{std::string(40,'a'),1},{std::string(40,'b'),2},{std::string(40,'c'),3}};return std::make_unique<Index>(r,c);},
        [](Index& i){assert(i.page_count()==3);assert(i.erase(std::string(40,'a')));assert(i.page_count()==2);},
        [](joint_tx::Index& r,Oracle& o){auto k=std::string(40,'a');assert(r.erase(k));o.erase(k);});
    auto alias_setup=[]{std::vector<Row> rows{{"",0},{std::string(40,'A'),2},{std::string(1,char(0xff)),3}};return std::make_unique<Index>(rows);};
    total+=sweep("borrowed_insert_fault",alias_setup,
        [](Index& i){auto view=i.borrowed_key(std::string(40,'A'));const auto address=view.data();const std::string copy(view);try{assert(i.insert(view.substr(1),8));}catch(...){assert(i.borrowed_key(std::string(40,'A')).data()==address&&view==copy);throw;}},
        [](joint_tx::Index& r,Oracle& o){auto k=std::string(39,'A');assert(r.insert(k,8));o.emplace(k,8);});
    total+=sweep("borrowed_erase_fault",alias_setup,
        [](Index& i){auto view=i.borrowed_key(std::string(40,'A'));const auto address=view.data();const std::string copy(view);try{assert(i.erase(view));}catch(...){assert(i.borrowed_key(std::string(40,'A')).data()==address&&view==copy);throw;}},
        [](joint_tx::Index& r,Oracle& o){auto k=std::string(40,'A');assert(r.erase(k));o.erase(k);});
    std::printf("{\"suite\":\"mutation_fault_total\",\"failure_ordinals\":%zu}\n",total);
}
void churn(){
    auto rows=fixture(256);Index i(rows);joint_tx::Index ref(rows);auto o=oracle(rows);std::size_t mutations=0,B=0,H=0,C=0,b_pressure=0;
    auto inspect=[&]{check(i,ref,o);for(const auto& g:i.geometry()){B=std::max(B,g.B);H=std::max(H,g.H);C=std::max(C,g.C);}++mutations;};
    for(unsigned n=0;n<4096;++n){auto k=o.begin()->first;auto g=i.erase_projection_for_testing(k);b_pressure+=g.B>2*(g.n/15+(g.n%15!=0))+2;assert(i.erase(k)&&ref.erase(k));o.erase(k);inspect();auto fresh=key(10000+n);assert(i.insert(fresh,n)&&ref.insert(fresh,n));o.emplace(fresh,n);inspect();}
    const auto s=i.stats();assert(s.grows&&s.block_splits&&s.canonical&&b_pressure);
    std::printf("{\"suite\":\"local_differential_churn\",\"rounds\":4096,\"mutations\":%zu,\"B_pressure_repairs\":%zu,\"max_B\":%zu,\"max_H\":%zu,\"max_C\":%zu,\"grows\":%llu,\"block_splits\":%llu,\"canonical\":%llu,\"root_publications\":%llu,\"requested_peak\":%zu,\"resident_requests\":%zu}\n",mutations,b_pressure,B,H,C,(unsigned long long)s.grows,(unsigned long long)s.block_splits,(unsigned long long)s.canonical,(unsigned long long)s.root_publications,i.budget().peak,i.budget().live);
}
void boundaries_queries(){
    auto rows=fixture(4100,8);Index i(rows);joint_tx::Index ref(rows);auto o=oracle(rows);std::size_t probes=0;
    auto range=[&](std::string_view lower,std::size_t limit){auto a=i.scan(lower,limit),b=ref.scan(lower,limit);auto it=o.lower_bound(std::string(lower));assert(a.size()==b.size());std::size_t n=0;for(const auto& r:a){assert(it!=o.end()&&n<limit&&r.key==it->first&&r.value==it->second&&b[n].key==r.key&&b[n].value==r.value);++it;++n;}assert(n==limit||it==o.end());++probes;};
    for(auto n:{0u,1u,4095u,4096u,4097u,8191u,8192u,8199u,9000u})for(auto limit:{0u,1u,2u,15u,16u,2048u,5000u})range(key(n,8),limit);
    std::mt19937_64 random(123987);for(unsigned n=0;n<100;++n)range(key(random()%9000,8),random()%3000);
    for(unsigned n=0;n<1000;++n){auto k=o.begin()->first;assert(i.erase(k)&&ref.erase(k));o.erase(k);check(i,ref,o);}
    for(auto occupancy:{15u,16u}){Config c;c.occupancy=occupancy;Index e({},c);joint_tx::Index er;Oracle empty;for(unsigned n=0;n<50;++n){assert(e.insert("",n)&&er.insert("",n));empty[""]=n;check(e,er,empty);assert(e.erase("")&&er.erase(""));empty.clear();check(e,er,empty);}assert(e.page_count()==1);}
    std::vector<Row> alias{{"",0},{std::string(40,'A'),2},{std::string(1,char(0xff)),3}};Index a(alias);joint_tx::Index ar(alias);auto ao=oracle(alias);auto view=a.borrowed_key(alias[1].key).substr(1);std::string owned(view);assert(a.insert(view,8)&&ar.insert(owned,8));ao.emplace(owned,8);check(a,ar,ao);view=a.borrowed_key(owned);assert(a.erase(view)&&ar.erase(owned));ao.erase(owned);check(a,ar,ao);
    Index spare(alias);
    local_tx::TestAccess::reserve(spare, alias[1].key, 128);
    const auto borrowed = spare.borrowed_key(alias[1].key);
    spare.arm(1);
    assert(spare.insert(borrowed.substr(1), 8));
    assert(spare.budget().attempts == 0 && !spare.budget().injected);
    spare.disarm();
    assert(spare.borrowed_key(alias[1].key).data() == borrowed.data());
    assert(spare.find_compact(owned) == 8);
    spare.verify();
    auto before=a.structure();auto live=a.budget().live;assert(!a.insert("",99)&&!a.erase("missing")&&!a.update("missing",4));assert(a.structure()==before&&a.budget().live==live);
    // A singleton empty suffix followed by a prefix extension exercises zero-byte old arena growth.
    Index z({Row{"abc",1}});joint_tx::Index zr({Row{"abc",1}});Oracle zo{{"abc",1}};auto root=z.root_identity();auto page=z.page_identity("abc");assert(z.insert(std::string("abc\0",4),2)&&zr.insert(std::string("abc\0",4),2));zo.emplace(std::string("abc\0",4),2);assert(z.root_identity()==root&&z.page_identity("abc")==page);check(z,zr,zo);
    std::printf("{\"suite\":\"boundaries_alias_queries\",\"finite_scan_probes\":%zu,\"individual_deletes\":1000,\"empty_cycles\":100}\n",probes);
}
void budget_stages(){
    auto rows=fixture(16,8);Config c;c.occupancy=16;Index measure(rows,c);assert(measure.insert(key(17,8),1));auto ceiling=measure.budget().peak-1;c.requested_peak_cap=ceiling;Index i(rows,c);auto before=i.structure();auto live=i.budget().live;bool failed=false;try{i.insert(key(17,8),1);}catch(const std::bad_alloc&){failed=true;}assert(failed&&i.structure()==before&&i.budget().live==live&&i.budget().peak<=ceiling);
    const auto rejected_peak=i.budget().peak;
    i.budget().limit=64*1024*1024;assert(i.insert(key(17,8),1));i.verify();
    for(auto stage:{joint_heap::Stage::rows,joint_heap::Stage::pages,joint_heap::Stage::directory,joint_heap::Stage::root,joint_heap::Stage::validate}){
        Index x(fixture(2048,8));auto old=x.structure();live=x.budget().live;x.fail_stage(stage);failed=false;try{x.insert(key(100000,8),1);}catch(const std::bad_alloc&){failed=true;}assert(failed&&x.structure()==old&&x.budget().live==live);x.verify();assert(x.insert(key(100000,8),1));x.verify();
    }
    const auto domains=joint_heap::live_domains;std::size_t failures=0;bool success=false;
    for(std::size_t ordinal=1;ordinal<1000;++ordinal){joint_heap::constructor_fail_ordinal=ordinal;try{Index x(fixture(16,8));x.disarm();x.verify();success=true;}catch(const std::bad_alloc&){++failures;}assert(joint_heap::live_domains==domains);if(success)break;}assert(success&&failures);
    std::printf("{\"suite\":\"budget_stage_constructor\",\"requested_limit\":%zu,\"peak_before_reject\":%zu,\"stage_rollbacks\":5,\"constructor_failures\":%zu}\n",ceiling,rejected_peak,failures);
}
void mixed_trace_and_generation(){
    Config c;c.page_arena_cap=64;Index i({},c);joint_tx::Config rc;rc.page_arena_cap=64;joint_tx::Index ref({},rc);Oracle o;std::mt19937_64 random(817263);std::size_t success=0;
    for(unsigned n=0;n<1500;++n){auto id=random()%100;std::string k=id==0?std::string{}:key(id*13);if(id%7==0)k.insert(k.begin(),char(0xff));auto value=random();auto kind=random()%3;auto old=i.structure();auto live=i.budget().live;bool a,b,expected;
        if(kind==0){expected=o.emplace(k,value).second;a=i.insert(k,value);b=ref.insert(k,value);}else if(kind==1){expected=o.erase(k)!=0;a=i.erase(k);b=ref.erase(k);}else{auto it=o.find(k);expected=it!=o.end();if(expected)it->second=value;a=i.update(k,value);b=ref.update(k,value);}
        assert(a==expected&&b==expected);if(!expected)assert(i.structure()==old&&i.budget().live==live);else ++success;check(i,ref,o);
    }
    Index edge(fixture(16,8));local_tx::TestAccess::near_generation_limit(edge);assert(edge.update(key(0,8),77));assert(edge.generation()==UINT64_MAX);edge.verify();auto old=edge.structure();bool rejected=false;try{edge.erase(key(0,8));}catch(const local_tx::Error&){rejected=true;}assert(rejected&&edge.structure()==old);
    std::printf("{\"suite\":\"mixed_binary_differential\",\"operations\":1500,\"successful\":%zu,\"generation_limit\":true}\n",success);
}
void compact_directory_and_allocation_free_insert() {
    std::vector<Row> blocks;
    for (std::uint64_t i = 1; i <= 248; ++i) blocks.push_back({key(i << 56, 32), i});
    Config tail_config;
    tail_config.occupancy = 16;
    tail_config.reserve_growth = true;
    Index extended(blocks, tail_config);
    assert(extended.page_count() == 1);
    const auto& anchor = blocks.back().key;
    const auto address = local_tx::TestAccess::value_address(extended, anchor);
    assert(address);
    for (std::uint64_t i = 1; i <= 120; ++i) {
        const auto pending = key((i << 56) | (UINT64_C(1) << 55), 32);
        if (!extended.stats().block_splits) {
            const auto before = extended.structure();
            const auto live = extended.budget().live;
            extended.fail_stage(joint_heap::Stage::validate);
            bool failed = false;
            try { extended.insert(pending, i + 248); }
            catch (const std::bad_alloc&) { failed = true; }
            assert(failed && extended.structure() == before && extended.budget().live == live);
        }
        assert(extended.insert(pending, i + 248));
        assert(extended.find_compact(pending) == i + 248);
    }
    assert(extended.stats().block_splits && extended.page_count() == 1);
    assert(local_tx::TestAccess::value_address(extended, anchor) == address);
    extended.verify();
    for (std::uint64_t i = 1; i <= 120; ++i) {
        assert(extended.erase(key((i << 56) | (UINT64_C(1) << 55), 32)));
        assert(extended.erase(key(i << 56, 32)));
    }
    extended.compact();
    extended.verify();
    assert(extended.find_compact(anchor) == blocks.back().value);
    {
        const std::string prefix(24, 'p');
        std::vector<Row> rows;
        for (std::uint64_t i = 0; i < 1024; ++i) rows.push_back({prefix + key(i << 54), i});
        Config scaled_config;
        scaled_config.reserve_growth = true;
        scaled_config.page_arena_cap = 512;
        Index scaled(rows, scaled_config);
        assert(local_tx::TestAccess::writable_buckets(scaled) == 192);
        for (std::uint64_t i = 1; i < 1024; i += 8) {
            const auto pending = prefix + key((i * 2 + 1) << 53);
            assert(!scaled.find_compact(pending));
            assert(scaled.insert(pending, i + 1024));
            assert(scaled.find_compact(pending) == i + 1024);
            assert(scaled.update(pending, i) && scaled.find_compact(pending) == i);
            assert(scaled.erase(pending) && !scaled.find_compact(pending));
            assert(scaled.insert(pending, i + 1024) && scaled.find_compact(pending) == i + 1024);
        }
        for (const auto& row : rows) assert(scaled.find_compact(row.key) == row.value);
        scaled.verify();
    }

    // Many separators share their first eight bytes. Include EOS, NUL and
    // high-bit keys, and exercise both root and Page collision resolution.
    std::vector<Row> rows{{"", 1}, {"abcdefgh", 2}, {std::string("abcdefgh\0", 9), 3}};
    for (std::size_t n = 1; n < 2100; ++n) {
        rows.push_back({"abcdefgh" + key(2 * n, 8), n + 3});
    }
    rows.push_back({std::string(1, char(0xff)), 4});
    auto expected = oracle(rows);
    Config config;
    config.page_arena_cap = 4096;
    Index index(rows, config);
    auto find = [&](std::string_view query) {
        const auto expected_entry = expected.find(query);
        const auto value = index.find_compact(query);
        assert(value.has_value() == (expected_entry != expected.end()));
        if (value) assert(*value == expected_entry->second);
    };
    for (const auto& row : rows) find(row.key);
    for (std::size_t n = 0; n < 2110; ++n) find("abcdefgh" + key(2 * n + 1, 8));
    for (std::size_t n = 1; n < 128; ++n) {
        const auto pending = "abcdefgh" + key(2 * n + 1, 8);
        assert(index.insert(pending, n));
        expected.emplace(pending, n);
        assert(!index.insert(pending, n + 1));
        find(pending);
    }
    index.verify();
    for (const auto& [key, value] : expected) find(key);

    // With a shared root prefix, keys may end before it or fall in an empty
    // byte bucket between separators. Exercise both sides and binary EOS.
    std::vector<Row> prefixed;
    const std::string prefix = "shared-separator-prefix";
    for (unsigned byte : {0u, 32u, 127u, 128u, 255u}) {
        for (unsigned n = 0; n < 64; ++n) {
            prefixed.push_back({prefix + char(byte) + key(n * 2), n});
        }
    }
    config.page_arena_cap = 256;
    Index bucketed(prefixed, config);
    assert(bucketed.page_count() > 2);
    for (const auto& row : prefixed) assert(bucketed.find_compact(row.key) == row.value);
    for (unsigned byte = 0; byte < 256; ++byte) {
        auto probe = prefix + char(byte);
        assert(!bucketed.find_compact(probe));
        probe += key(21);
        assert(!bucketed.find_compact(probe));
        assert(bucketed.insert(probe, byte) && bucketed.find_compact(probe) == byte);
    }
    assert(!bucketed.find_compact(prefix) && !bucketed.find_compact("shared") && !bucketed.find_compact("z"));
    bucketed.verify();

    std::vector<Row> grouped;
    for (unsigned byte : {0u, 32u, 63u, 96u, 127u, 128u, 191u, 255u}) {
        const auto stem = prefix + char(byte) + std::string(7, '\0');
        for (unsigned n = 0; n < 70; ++n) grouped.push_back({stem + char(2 * n), n});
    }
    Config writable;
    writable.reserve_growth = true;
    writable.page_arena_cap = 64;
    Index directory(grouped, writable);
    assert(!directory.has_initial_lookup_for_testing());
    std::size_t cached = 0;
    for (const auto& row : grouped) {
        assert(directory.find_compact(row.key) == row.value);
        const auto value = local_tx::TestAccess::find_writable_slot(directory, row.key);
        if (value) { assert(value == row.value); ++cached; }
    }
    assert(cached > grouped.size() / 2);

    const auto key_in_page = prefix + char(128) + std::string(7, '\0') + char(31);
    assert(!directory.find_compact(key_in_page));
    assert(directory.insert(key_in_page, 721));
    assert(directory.find_compact(key_in_page) == 721);
    assert(local_tx::TestAccess::find_writable_slot(directory, key_in_page) == 721);
    for (auto mutate : {false, true}) {
        const auto layout = directory.structure();
        directory.fail_stage(joint_heap::Stage::validate);
        bool rejected = false;
        try {
            if (mutate) directory.erase(key_in_page);
            else directory.update(key_in_page, 999);
        } catch (const std::bad_alloc&) { rejected = true; }
        assert(rejected && directory.structure() == layout);
        assert(local_tx::TestAccess::find_writable_slot(directory, key_in_page) == 721);
    }
    assert(directory.update(key_in_page, 722));
    assert(local_tx::TestAccess::find_writable_slot(directory, key_in_page) == 722);
    assert(directory.erase(key_in_page));
    assert(!local_tx::TestAccess::find_writable_slot(directory, key_in_page));
    assert(!directory.find_compact(key_in_page));

    const auto between_pages = prefix + char(77) + std::string(48, 'X');
    const auto old_root = directory.root_identity();
    const auto before_directory_change = directory.structure();
    const auto bytes = directory.budget().live;
    directory.fail_stage(joint_heap::Stage::validate);
    bool rejected_directory_change = false;
    try { directory.insert(between_pages, 881); }
    catch (const std::bad_alloc&) { rejected_directory_change = true; }
    assert(rejected_directory_change && directory.structure() == before_directory_change && directory.budget().live == bytes);
    assert(!directory.find_compact(between_pages));
    assert(directory.insert(between_pages, 882) && directory.root_identity() != old_root);
    assert(local_tx::TestAccess::find_writable_slot(directory, between_pages) == 882);
    directory.verify();
    directory.compact();
    directory.verify();
    for (const auto& row : grouped) assert(directory.find_compact(row.key) == row.value);
    assert(directory.find_compact(between_pages) == 882);

    std::vector<Row> merge_rows;
    for (unsigned group = 0; group < 8; ++group) {
        const auto stem = prefix + char(group) + std::string(7, '\0');
        for (unsigned n = 0; n < 240; ++n) merge_rows.push_back({stem + char(n), n});
    }
    auto merge_config = writable;
    merge_config.page_arena_cap = 512;
    Index merging(merge_rows, merge_config);
    bool local_merge = false;
    for (std::size_t i = 0; i < 140; ++i) {
        const auto canonical = merging.stats().canonical;
        merging.arm(SIZE_MAX);
        assert(merging.erase(merge_rows[i].key));
        local_merge |= merging.stats().canonical != canonical && merging.budget().attempts == 0;
        merging.disarm();
    }
    assert(local_merge);
    for (std::size_t i = 0; i < merge_rows.size(); ++i) {
        const auto& row = merge_rows[i];
        const auto wanted = i < 140 ? std::optional<std::uint64_t>{} : std::optional<std::uint64_t>{row.value};
        assert(merging.find_compact(row.key) == wanted && merging.find_base(row.key) == wanted);
    }
    merging.verify();

    // A full block on an uncompressed page can have equal numeric codes
    // spanning the partition. The upper fence must use exact byte order.
    const std::string zeros(8, '\0');
    std::vector<Row> tied_pivots;
    for (unsigned n = 0; n < 8; ++n) tied_pivots.push_back({zeros.substr(0, n), n});
    for (unsigned n = 0; n < 8; ++n)
        tied_pivots.push_back({zeros.substr(0, 7) + static_cast<char>(n) + key(2 * n), n + 8});
    tied_pivots.push_back({"z", 99});
    Config full_blocks;
    full_blocks.occupancy = 16;
    Index split_ties(tied_pivots, full_blocks);
    const auto middle = zeros.substr(0, 7) + char(3) + key(7);
    assert(split_ties.insert(middle, 17) && split_ties.stats().block_splits == 1);
    assert(split_ties.find_compact(middle) == 17);
    for (const auto& row : tied_pivots) assert(split_ties.find_compact(row.key) == row.value);
    split_ties.verify();

    auto spaced = fixture(19);
    spaced.push_back({std::string(1, char(0xff)), 20});
    Index stable(spaced);
    const auto present = key(0);
    local_tx::TestAccess::reserve(stable, present, 512);
    const auto root = stable.root_identity();
    const auto page = stable.page_identity(present);
    const auto arena = stable.borrowed_key(present).data();
    const auto pending = key(5);
    const auto before = stable.structure();
    stable.fail_stage(joint_heap::Stage::validate);
    bool rejected = false;
    try { stable.insert(pending, UINT64_MAX); } catch (const std::bad_alloc&) { rejected = true; }
    assert(rejected && stable.structure() == before);
    stable.arm(1);
    assert(stable.insert(pending, UINT64_MAX));
    assert(stable.budget().attempts == 0);
    stable.disarm();
    assert(stable.root_identity() == root && stable.page_identity(present) == page);
    assert(stable.borrowed_key(present).data() == arena && stable.find_compact(pending) == UINT64_MAX);
    stable.verify();
    std::puts("{\"suite\":\"compact_directory_and_allocation_free_insert\",\"collision_oracle\":true,\"failed_validation_rolled_back\":true,\"ordinary_allocations\":0}");
}

void deferred_arena_growth() {
    for (std::size_t length = 15; length <= 49; ++length) {
        local_leaf::SuffixArena arena;
        const auto original = key(UINT64_C(0xf17e893726a40000), length);
        arena.reserve(2 * length);
        arena.append(original);
        const auto source = arena.segments()[0];
        arena.append(source);
        const auto expected = original + original;
        assert(arena.segments()[0] == std::string_view(expected) && arena.capacity() == 2 * length);
    }

    const std::string prefix(64, 'p');
    std::vector<Row> small_suffixes, large_suffixes;
    for (unsigned i = 0; i < 8; ++i) {
        const auto key_start = prefix + char('a' + i);
        small_suffixes.push_back({key_start + std::string(7, 's'), i});
        large_suffixes.push_back({key_start + std::string(31, 's'), i});
    }
    const local_leaf::Page small(small_suffixes, 15, 1024);
    const local_leaf::Page large(large_suffixes, 15, 1024);
    const local_leaf::Page capped(large_suffixes, 15, 300);
    const local_leaf::Page off(large_suffixes);
    assert(small.geometry().H == 64 && small.geometry().C == 80);
    assert(large.geometry().H == 256 && large.geometry().C == 320);
    assert(capped.geometry().C == 300 && off.geometry().C == 256);
    small.verify();
    large.verify();
    capped.verify();
    off.verify();

    Config config;
    config.page_arena_cap = 640;
    config.reserve_growth = true;
    Index index(large_suffixes, config);
    assert(index.geometry().front().C == 320);
    const auto pending = [&](char digit) { return prefix + 'd' + std::string(30, 's') + digit; };
    assert(index.insert(pending('a'), 11) && index.insert(pending('b'), 12));
    assert(index.geometry().front().C == 320 && index.stats().grows == 0);
    const auto before = index.structure();
    const auto resident = index.budget().live;
    index.arm(1);
    bool failed = false;
    try { index.insert(pending('c'), 13); } catch (const std::bad_alloc&) { failed = true; }
    index.disarm();
    assert(failed && index.structure() == before && index.budget().live == resident);
    assert(index.insert(pending('c'), 13) && index.geometry().front().C == 640);
    assert(index.find_compact(pending('c')) == 13);
    index.verify();
    std::puts("{\"suite\":\"deferred_arena_growth\",\"geometric_and_capped\":true,\"allocation_rollback\":true}");
}

void indexed_initial_load() {
    auto rows = fixture(128, 8);
    // Identical sampled hash bytes fill both buckets. Keys differ in an
    // unsampled middle byte and require a full comparison or ordered fallback.
    const auto colliding = [](unsigned n) {
        return std::string(8, 'a') + char(n) + std::string(22, 'z');
    };
    for (unsigned i = 0; i < 40; ++i) rows.push_back({colliding(i), i});
    Config c;
    c.indexed_initial_load = true;
    Index i(rows, c);
    assert(i.has_initial_lookup_for_testing());
    for (const auto& row : rows) assert(i.find_compact(row.key) == row.value);
    assert(!i.find_compact(colliding(40)));
    assert(!i.insert(rows.back().key, 777) && i.has_initial_lookup_for_testing());
    i.fail_stage(joint_heap::Stage::validate);
    bool rejected = false;
    try { i.update(rows.front().key, 777); } catch (const std::bad_alloc&) { rejected = true; }
    assert(rejected && i.has_initial_lookup_for_testing() && i.find_compact(rows.front().key) == rows.front().value);
    const auto borrowed = i.borrowed_key(rows.front().key);
    const auto root = i.root_identity();
    const auto generation = i.generation();
    assert(!i.update(colliding(40), 1) && i.has_initial_lookup_for_testing());
    i.arm(1);
    assert(i.update(borrowed, 777) && i.budget().attempts == 0);
    i.disarm();
    assert(!i.has_initial_lookup_for_testing() && i.find_compact(rows.front().key) == 777);
    assert(i.borrowed_key(rows.front().key).data() == borrowed.data() &&
           i.root_identity() == root && i.generation() == generation + 1);
    i.verify();

    Index deleted(rows, c);
    const auto erase_root = deleted.root_identity();
    const auto snapshot = deleted.structure();
    const auto erase_key = deleted.borrowed_key(rows.front().key);
    deleted.fail_stage(joint_heap::Stage::validate);
    rejected = false;
    try { deleted.erase(erase_key); } catch (const std::bad_alloc&) { rejected = true; }
    assert(rejected && deleted.structure() == snapshot && deleted.has_initial_lookup_for_testing());
    deleted.arm(1);
    assert(deleted.erase(erase_key) && deleted.budget().attempts == 0);
    deleted.disarm();
    assert(!deleted.find_compact(rows.front().key) && !deleted.has_initial_lookup_for_testing());
    assert(deleted.root_identity() == erase_root && deleted.size() + 1 == rows.size());
    assert(!deleted.erase(rows.front().key) && deleted.insert(rows.front().key, 0));
    assert(deleted.find_compact(rows.front().key) == 0);
    deleted.verify();
    std::puts("{\"suite\":\"indexed_initial_load\",\"overflow_oracle\":true,\"failed_mutation_keeps_directory\":true,\"ordinary_erase_allocations\":0}");
}

void wide_initial_lookup() {
    std::vector<Row> rows;
    for (unsigned i = 0; i < 2200; ++i) {
        std::string bytes(4000, 'x');
        bytes[0] = static_cast<char>(i >> 8);
        bytes[1] = static_cast<char>(i);
        rows.push_back({std::move(bytes), i});
    }
    Config config;
    config.reserve_growth = true;
    config.indexed_initial_load = true;
    Index index(rows, config);
    assert(index.page_count() > 1024 && index.has_initial_lookup_for_testing());
    for (const auto& row : rows) assert(index.find_compact(row.key) == row.value);
    auto missing = rows.back().key;
    missing[200] = 'y';
    assert(!index.find_compact(missing));
    assert(index.update(rows.back().key, 0));
    assert(!index.has_initial_lookup_for_testing() && index.find_compact(rows.back().key) == 0);
    std::puts("{\"suite\":\"wide_initial_lookup\",\"more_than_1024_pages\":true}");
}

void segmented_suffix_growth() {
    std::vector<Row> rows;
    for (unsigned i = 0; i < 8; ++i) {
        std::string key(64, 'q');
        key.front() = static_cast<char>('a' + i);
        rows.push_back({std::move(key), i});
    }
    Config config;
    config.reserve_growth = true;
    config.page_arena_cap = 2048;
    Index index(rows, config);
    const auto resident = index.borrowed_key(rows.front().key);
    const auto pending = [](unsigned n) {
        std::string key(64, 'q');
        key.front() = 'm';
        key.back() = static_cast<char>(n);
        return key;
    };
    unsigned next = 0;
    while (index.geometry().front().C - index.geometry().front().H >= 64) {
        assert(index.insert(pending(next), next));
        ++next;
    }
    const auto rollback = index.structure();
    const auto live = index.budget().live;
    index.fail_stage(joint_heap::Stage::validate);
    try {
        index.insert(pending(next), next);
        assert(false);
    } catch (const std::bad_alloc&) {
        assert(index.structure() == rollback && index.budget().live == live);
    }
    assert(index.insert(pending(next), next));
    ++next;
    assert(index.stats().grows == 1 && index.borrowed_key(rows.front().key).data() == resident.data());
    assert(index.scan(rows.front().key, 64).size() == rows.size() + next);
    index.verify();

    while (index.stats().grows < 2 && next < 24) {
        assert(index.insert(pending(next), next));
        ++next;
    }
    assert(index.stats().grows == 2 && index.page_count() == 1);
    for (unsigned n = 0; n < next; ++n) assert(index.find_compact(pending(n)) == n);
    assert(index.erase(pending(0)) && index.insert(pending(0), 999));
    assert(index.find_compact(pending(0)) == 999);
    index.verify();
}

void relocate_writable_hint() {
    using Directory = local_tx::TestAccess::WritableSlots;
    constexpr std::uint32_t movable_tag = 257;
    constexpr auto tagged = movable_tag << Directory::location_bits;
    constexpr std::uint32_t second_bucket_code = 6000;
    for (const auto source : {0u, 1u}) {
        Directory slots;
        slots.slots.resize(12);
        slots.placement = Directory::BucketPlacement::scaled_filter;
        const auto resident = tagged | (source ? second_bucket_code : 0);
        const auto destination = slots.alternate(source, resident);
        assert(destination != 0 && destination != 1 && slots.alternate(destination, resident) == source);
        for (unsigned i = 0; i < Directory::width; ++i) {
            slots.add_code(source ? 0 : tagged, 16 + i, false);
            slots.add_code(source ? tagged | second_bucket_code : second_bucket_code, 32 + i, false);
        }
        slots.slots[source].cells[1] |= Directory::flag;
        slots.add_code(0, 88, false);
        assert((slots.slots[destination].cells[0] & Directory::empty) == (tagged | (source ? 32 : 16)));
        assert((slots.slots[source].cells[0] & Directory::empty) == 88);
        assert(slots.slots[source].needs_ordered_lookup());
        assert(slots.slots[source].has_alternate() && slots.slots[0].has_alternate());

        const auto primary = slots.slots[0].cells;
        const auto alternate = slots.slots[destination].cells;
        slots.remember(0, 5, 7, true, 12 * (Directory::width - 2) + 1);
        assert(slots.slots[0].cells == primary);
        assert(slots.slots[destination].cells == alternate);
    }
}

void remap_existing_slot_hint() {
    using Directory = local_tx::TestAccess::WritableSlots;
    using Placement = Directory::BucketPlacement;
    constexpr std::uint32_t code = (257u << Directory::location_bits) | 1234u;
    constexpr std::uint32_t previous = 31;
    constexpr std::uint32_t next = 63;
    for (const auto placement : {Placement::masked, Placement::scaled_filter,
                                 Placement::scaled_flags, Placement::scaled_dense_flags,
                                 Placement::scaled_dense_filter}) {
        for (const bool alternate : {false, true}) {
            Directory directory;
            directory.slots.resize(placement == Placement::masked ? 16 : 12);
            directory.placement = placement;
            const auto first = directory.bucket(code);
            const auto second = directory.alternate(first, code);
            const auto target = alternate ? second : first;
            if (alternate) directory.slots[first].cells[0] |= Directory::flag;
            auto& cell = directory.slots[target].cells[1];
            cell = (code & Directory::encoded_tag_mask) | previous | Directory::flag;
            assert(directory.remap_code(code, previous, next));
            assert(cell == ((code & Directory::encoded_tag_mask) | next | Directory::flag));
            const auto primary = directory.slots[first].cells;
            const auto secondary = directory.slots[second].cells;
            assert(!directory.remap_code(code, previous, next + 1));
            assert(directory.slots[first].cells == primary && directory.slots[second].cells == secondary);
        }
    }
}

void dense_filtered_hint_limit() {
    using Directory = local_tx::TestAccess::WritableSlots;
    constexpr std::uint32_t code = 1234;
    Directory directory;
    directory.slots.resize(12);
    directory.placement = Directory::BucketPlacement::scaled_dense_filter;
    assert(!directory.uses_coverage_flags());
    directory.remember(code, 0, 3, true, 12 * 6 + 1);
    const auto first = directory.bucket(code);
    assert((directory.slots[first].cells[0] & Directory::empty) == 3);
    const auto retained = directory.slots[first].cells;
    directory.remember(code, 0, 4, true, 12 * 7 + 1);
    assert(directory.slots[first].cells == retained);
}

void retain_hints_across_block_split() {
    std::vector<Row> rows;
    for (std::uint64_t i = 0; i < 8192; ++i) rows.push_back({key((i * 8) << 43, 12), i});
    Config config;
    config.reserve_growth = true;
    config.occupancy = 16;
    Index index(rows, config);
    assert(local_tx::TestAccess::writable_buckets(index) != 0);
    assert(index.find_compact(rows.front().key) == rows.front().value);
    const auto page = index.page_identity(rows[1200].key);
    const auto block = local_tx::TestAccess::slot_identifier(index, rows[1200].key).value() >> 4;
    unsigned occupied = 0;
    for (unsigned i = 1150; i < 1250; ++i) {
        occupied += index.page_identity(rows[i].key) == page &&
            (local_tx::TestAccess::slot_identifier(index, rows[i].key).value() >> 4) == block;
    }
    assert(occupied >= 10 && occupied <= 16);
    for (unsigned i = 1; i <= 16 - occupied; ++i)
        assert(index.insert(key((1200u * UINT64_C(8) + i) << 43, 12), 9100 + i));
    struct Previous {
        std::uint32_t slot;
        bool hinted;
    };
    std::vector<Previous> previous;
    for (unsigned i = 1150; i < 1250; ++i) {
        previous.push_back({local_tx::TestAccess::slot_identifier(index, rows[i].key).value(),
                            local_tx::TestAccess::find_writable_slot(index, rows[i].key).has_value()});
    }
    const auto pending = key((1200u * UINT64_C(8) + 17 - occupied) << 43, 12);
    const auto before = index.structure();
    const auto stats = index.stats();
    index.fail_stage(joint_heap::Stage::validate);
    try {
        index.insert(pending, 9000);
        assert(false);
    } catch (const std::bad_alloc&) {
        assert(index.structure() == before && !index.find_compact(pending));
    }
    assert(index.insert(pending, 9000));
    assert(index.stats().block_splits == stats.block_splits + 1 && index.stats().canonical == stats.canonical);
    std::vector<unsigned> moved;
    for (unsigned i = 1150; i < 1250; ++i) {
        assert(index.find_compact(rows[i].key) == rows[i].value);
        if (previous[i - 1150].hinted &&
            local_tx::TestAccess::slot_identifier(index, rows[i].key) != previous[i - 1150].slot) {
            assert(local_tx::TestAccess::find_writable_slot(index, rows[i].key) == rows[i].value);
            moved.push_back(i);
        }
    }
    assert(!moved.empty());
    const auto& relocated = rows[moved.front()].key;
    assert(index.update(relocated, 9001) && index.find_compact(relocated) == 9001);
    assert(local_tx::TestAccess::find_writable_slot(index, relocated) == 9001);
    assert(index.erase(relocated) && !index.find_compact(relocated));
    assert(index.insert(relocated, 9002) && index.find_compact(relocated) == 9002);
    index.verify();
}

void writable_dispersed_slots() {
    std::vector<Row> rows;
    for (unsigned i = 0; i < 2048; ++i) {
        std::string key(64, 'q');
        key[0] = static_cast<char>(i >> 3);
        key[1] = static_cast<char>(i & 7);
        rows.push_back({std::move(key), i});
    }
    Config config;
    config.reserve_growth = true;
    config.page_arena_cap = 2048;
    Index index(rows, config);
    assert(local_tx::TestAccess::writable_buckets(index) > 256);
    assert(local_tx::TestAccess::cached_uncompressed_pages(index) != 0);

    Index initially_written(rows, config);
    const auto new_key = [&](unsigned i) {
        auto result = rows[i + 100].key;
        result.back() = '\0';
        return result;
    };
    for (unsigned i = 0; i < 40; ++i) assert(initially_written.insert(new_key(i), i));
    for (unsigned i = 0; i < 40; ++i) assert(initially_written.find_compact(new_key(i)) == i);
    assert(initially_written.insert(new_key(40), 40));
    assert(initially_written.find_compact(new_key(40)) == 40);
    initially_written.verify();

    for (const auto& row : rows) assert(index.find_compact(row.key) == row.value);
    auto probe = rows[530].key;
    probe.back() = '\0';
    assert(!index.find_compact(probe));
    index.fail_stage(joint_heap::Stage::validate);
    try {
        index.insert(probe, 312);
        assert(false);
    } catch (const std::bad_alloc&) {
        assert(!index.find_compact(probe));
    }
    assert(index.insert(probe, 312) && index.find_compact(probe) == 312);
    assert(index.erase(probe) && !index.find_compact(probe));
    assert(index.insert(probe, 314) && index.find_compact(probe) == 314);
    for (unsigned i = 800; i < 1100; ++i) {
        auto extra = rows[i].key;
        extra.back() = '\0';
        assert(index.insert(extra, i) && index.find_compact(extra) == i);
    }
    for (const auto& row : rows) assert(index.find_compact(row.key) == row.value);
    index.verify();
}

void stable_slot_after_erase() {
    const auto rows = fixture(16);
    auto expected = oracle(rows);
    Config config;
    config.occupancy = 16;
    config.reserve_growth = true;
    Index index(rows, config);
    const auto& removed = rows[1].key;
    const auto& survivor = rows.back().key;
    const auto vacancy = local_tx::TestAccess::value_address(index, removed);
    const auto address = local_tx::TestAccess::value_address(index, survivor);
    assert(vacancy && address);
    assert(index.erase(removed) && !index.find_compact(removed));
    expected.erase(removed);
    assert(local_tx::TestAccess::value_address(index, survivor) == address);
    joint_tx::Index reference(materialize(expected));
    check(index, reference, expected);

    const auto before = index.structure();
    index.fail_stage(joint_heap::Stage::validate);
    try {
        index.insert(removed, 777);
        assert(false);
    } catch (const std::bad_alloc&) {
        assert(index.structure() == before);
    }
    assert(index.insert(removed, 777));
    assert(local_tx::TestAccess::value_address(index, removed) == vacancy);
    assert(local_tx::TestAccess::value_address(index, survivor) == address);
    reference.insert(removed, 777);
    expected.emplace(removed, 777);
    check(index, reference, expected);
}

void writable_hints_with_common_tails() {
    std::vector<Row> rows;
    for (unsigned i = 0; i < 2048; ++i) {
        std::string key(112, 'q');
        key[20] = static_cast<char>(i >> 8);
        key[21] = static_cast<char>(i & 255);
        rows.push_back({std::move(key), i});
    }
    Config config;
    config.reserve_growth = true;
    config.page_arena_cap = 768;
    Index index(rows, config);
    assert(index.page_count() >= 128);
    assert(local_tx::TestAccess::writable_buckets(index) != 0);
    std::size_t hinted = 0;
    for (const auto& row : rows) {
        hinted += local_tx::TestAccess::find_writable_slot(index, row.key) == row.value;
        assert(index.find_compact(row.key) == row.value);
    }
    assert(hinted >= rows.size() * 99 / 100);
    const auto check_scan = [&](std::string_view lower, const std::vector<Row>& expected) {
        constexpr std::size_t limit = 17;
        const auto first = std::lower_bound(expected.begin(), expected.end(), lower,
            [](const Row& row, std::string_view key) { return local_tx::compare(row.key, key) < 0; });
        const auto found = index.scan(lower, limit);
        assert(found.size() == std::min(limit, static_cast<std::size_t>(expected.end() - first)));
        for (std::size_t i = 0; i < found.size(); ++i)
            assert(found[i].key == first[i].key && found[i].value == first[i].value);
    };
    for (const unsigned i : {0u, 15u, 16u, 520u, 2041u}) check_scan(rows[i].key, rows);

    auto inserted = rows[521].key;
    inserted[37] = '\0';
    assert(!index.find_compact(inserted));
    assert(index.insert(inserted, 77) && index.find_compact(inserted) == 77);
    assert(index.update(inserted, 79) && index.find_compact(inserted) == 79);
    auto changed = rows;
    changed.insert(changed.begin() + 521, {inserted, 79});
    check_scan(inserted, changed);
    check_scan(rows[520].key, changed);
    assert(index.erase(inserted) && !index.find_compact(inserted));
    check_scan(inserted, rows);
    index.compact();
    check_scan(rows[520].key, rows);
    for (const auto& row : rows) {
        assert(index.find_compact(row.key) == row.value);
        auto missing = row.key;
        missing[37] = '\0';
        assert(!index.find_compact(missing));
    }
    index.verify();
}

void verify_incomplete_hint_bucket() {
    using Directory = local_tx::TestAccess::WritableSlots;
    Directory directory;
    directory.placement = Directory::BucketPlacement::scaled_flags;
    directory.slots.resize(4);
    directory.pages.emplace_back(Directory::LivePage{});
    const std::string_view key = "a writable key";
    const auto mode = Directory::HashMode::full;
    const auto code = Directory::writable_hash(key, mode);
    bool fallback = true;
    assert(!directory.find<true>(key, fallback, mode) && !fallback);
    directory.add_code(code, 0, false);  // The referenced page view is unbound.
    assert(!directory.find<true>(key, fallback, mode) && fallback);
    directory.slots.assign(4, Directory::Bucket{});
    directory.remember(code, 0, directory.slot_mask + 1, true);
    assert(!directory.find<true>(key, fallback, mode) && fallback);
    directory.slots.assign(4, Directory::Bucket{});
    directory.initial_writes = Directory::initial_write_limit + 1;
    assert(!directory.find<true>(key, fallback, mode) && fallback);

    directory.slots.assign(4, Directory::Bucket{});
    directory.placement = Directory::BucketPlacement::scaled_medium_prefixed_flags;
    const auto home = directory.bucket(code);
    directory.remember(code, 0, 3, true, 29);
    assert(!directory.slots[home].needs_ordered_lookup());
    assert((directory.slots[home].cells.front() & Directory::location_mask) == 3);
    directory.remember(code, 0, 4, true, 33);
    assert(directory.slots[home].needs_ordered_lookup());
    assert((directory.slots[home].cells.front() & Directory::location_mask) == 3);
}

void numeric_split_network() {
    // The zero-one principle covers every ordering for a comparison network.
    std::array<std::uint64_t, 16> codes;
    for (unsigned pattern = 0; pattern < (1u << codes.size()); ++pattern) {
        for (unsigned i = 0; i < codes.size(); ++i)
            codes[i] = (pattern & (1u << i)) ? UINT64_MAX : 0;
        local_leaf::LocalEdit::order_split_codes<16>(codes.data());
        assert(std::is_sorted(codes.begin(), codes.end()));
        assert(std::count(codes.begin(), codes.end(), UINT64_MAX) == __builtin_popcount(pattern));
    }
}

void split_before_first_block_fence() {
    const auto key = [](unsigned byte) { return std::string(1, static_cast<char>(byte)); };
    for (const auto initial : {7u, 8u}) {
        std::vector<Row> rows;
        for (unsigned i = 0; i < initial; ++i) rows.push_back({key(128 + i), 128 + i});
        Config config;
        config.occupancy = 16;
        config.reserve_growth = true;
        Index index(rows, config);
        for (unsigned i = 1; i <= 16 - initial; ++i) assert(index.insert(key(i), i));
        std::array<std::uint32_t, 8> lower_slots;
        for (unsigned i = 0; i < lower_slots.size(); ++i)
            lower_slots[i] = local_tx::TestAccess::slot_identifier(index, key(i + 1)).value();

        const auto before = index.structure();
        index.fail_stage(joint_heap::Stage::validate);
        try {
            index.insert(key(64), 64);
            assert(false);
        } catch (const std::bad_alloc&) {
            assert(index.structure() == before);
        }
        assert(index.insert(key(64), 64) && index.stats().block_splits == 1);
        assert(index.page_count() == 1 && index.find_compact(key(64)) == 64);
        for (unsigned i = 0; i < lower_slots.size(); ++i)
            assert(local_tx::TestAccess::slot_identifier(index, key(i + 1)) == lower_slots[i]);
        for (unsigned i = 1; i <= 16 - initial; ++i) assert(index.find_compact(key(i)) == i);
        for (const auto& row : rows) assert(index.find_compact(row.key) == row.value);
        index.verify();
    }
}

void compact_key_comparison() {
    for (std::size_t length : {16, 17, 31, 32, 33, 49, 63, 64, 65, 79, 80, 81, 95, 96, 97}) {
        std::string stored(length, 'a');
        stored.front() = static_cast<char>(0xff);
        stored[length / 2] = '\0';
        auto key = stored;
        assert(local_tx::Page::SlotView::equal(stored.data(), key));
        for (std::size_t at = 0; at < length; ++at) {
            key[at] = 'b';
            assert(!local_tx::Page::SlotView::equal(stored.data(), key));
            key[at] = stored[at];
        }
    }
    for (std::size_t length = 4; length <= 8; ++length) {
        std::string prefix(length, 'a');
        prefix.front() = static_cast<char>(0xff);
        prefix[length / 2] = '\0';
        const std::string suffix("t\0ail", 5);
        const local_leaf::Entry entry{0, static_cast<std::uint32_t>(suffix.size()), 42};
        const auto check = [&](std::string_view key) {
            return local_tx::Page::SlotView::match_entry(prefix, entry, key,
                [&](std::uint32_t offset) { return suffix.data() + offset; });
        };
        auto key = prefix + suffix;
        assert(check(key) == &entry.value);
        for (std::size_t i = 0; i < key.size(); ++i) {
            const auto saved = key[i];
            key[i] = 'b';
            assert(!check(key));
            key[i] = saved;
        }
        assert(!check(std::string_view(key).substr(1)));
    }
}

void retain_page_on_prefix_change() {
    for (const std::string outlier : {"a", "z"}) {
        const auto setup = [] {
            std::vector<Row> rows;
            for (unsigned i = 0; i < 128; ++i) rows.push_back({"middle" + key(i, 8), i});
            Config config;
            config.reserve_growth = true;
            return std::make_unique<Index>(rows, config);
        };
        sweep("retain_encoded_page_fault", setup, [&](Index& i) {
            const auto present = "middle" + key(0, 8);
            const auto* page = i.page_identity(present);
            assert(i.insert(outlier, 777));
            assert(i.page_count() == 2 && i.page_identity(present) == page);
            assert(i.find_compact(outlier) == 777 && i.find_compact(present) == 0);
        }, [&](joint_tx::Index& ref, Oracle& rows) {
            assert(ref.insert(outlier, 777));
            rows.emplace(outlier, 777);
        });
    }
}

void hint_headroom_for_wide_roots(unsigned count = 16384, bool prefixed = false) {
    std::vector<Row> rows;
    rows.reserve(count);
    for (unsigned i = 0; i < count; ++i) {
        std::string key(prefixed ? 128 : 96, 'q');
        if (prefixed) {
            key[40] = static_cast<char>(i >> 16);
            key[41] = static_cast<char>(i >> 8);
            key[42] = static_cast<char>(i);
        } else {
            key[0] = i < count / 2 ? 'A' : 'B';
            key[8] = static_cast<char>(i >> 8);
            key[9] = static_cast<char>(i & 255);
        }
        rows.push_back({std::move(key), i});
    }
    Config config;
    config.reserve_growth = true;
    config.page_arena_cap = count == 8192 ? 16384 : 4096;
    Index index(rows, config);
    assert(local_tx::TestAccess::has_dense_slot_directory(index));
    assert(local_tx::TestAccess::writable_buckets(index) == (count / 8) * 5 / 4);

    const auto extra = [&](std::size_t row) {
        auto key = rows[row].key;
        key.back() = '\0';
        return key;
    };
    // The late initial inserts must still be visible on the first read.
    for (unsigned i = 0; i < 40; ++i) assert(index.insert(extra(i), i + count));
    for (unsigned i = 0; i < 40; ++i) assert(index.find_compact(extra(i)) == i + count);
    for (const auto& row : rows) assert(index.find_compact(row.key) == row.value);
    assert(!index.find_compact(extra(count - 1)));
    const auto edited = extra(count / 2);
    index.fail_stage(joint_heap::Stage::validate);
    try {
        index.insert(edited, 48);
        assert(false);
    } catch (const std::bad_alloc&) {
        assert(!index.find_compact(edited));
    }
    assert(index.insert(edited, 48) && index.find_compact(edited) == 48);
    assert(index.update(edited, 49) && index.find_compact(edited) == 49);
    assert(index.erase(edited) && !index.find_compact(edited));
    assert(index.insert(edited, 50));
    index.compact();
    assert(index.find_compact(edited) == 50);
    for (const auto& row : rows) assert(index.find_compact(row.key) == row.value);
    index.verify();
}

void writable_hints_for_medium_prefixed_roots() {
    std::vector<Row> rows;
    for (unsigned i = 0; i < 8192; ++i) {
        std::string key(64, 'q');
        key[7] = static_cast<char>(i >> 8);
        key[8] = static_cast<char>(i & 255);
        key[32] = key[7];
        key[33] = key[8];
        rows.push_back({std::move(key), i});
    }
    Config config;
    config.reserve_growth = true;
    config.page_arena_cap = 8192;
    Index index(rows, config);
    assert(index.page_count() >= 64 && index.page_count() < 128);
    assert(local_tx::TestAccess::has_dense_slot_directory(index));
    assert(local_tx::TestAccess::writable_buckets(index) == 1280);
    std::size_t hinted = 0;
    for (const auto& row : rows) {
        assert(index.find_compact(row.key) == row.value);
        hinted += local_tx::TestAccess::find_writable_slot(index, row.key) == row.value;
    }
    assert(hinted >= rows.size() * 99 / 100);
    auto next = rows[872].key;
    next.back() = '\0';
    assert(!index.find_compact(next));
    index.fail_stage(joint_heap::Stage::validate);
    try {
        index.insert(next, 7);
        assert(false);
    } catch (const std::bad_alloc&) {
        assert(!index.find_compact(next));
    }
    assert(index.insert(next, 7) && index.find_compact(next) == 7);
    assert(index.update(next, 8) && index.find_compact(next) == 8);
    assert(index.erase(next) && !index.find_compact(next));
    assert(index.insert(next, 9) && index.find_compact(next) == 9);
    index.verify();
}

void filter_key_lengths_by_first_byte() {
    auto rows = fixture(768, 8);
    const std::string present(63, char(0xfe));
    rows.push_back({present, 100});
    rows.push_back({std::string(66, char(0xfe)), 99});
    Config config;
    config.reserve_growth = true;
    Index index(rows, config);
    assert(index.find_compact(present) == 100);
    assert(!local_tx::TestAccess::excludes_long_key(index, present));

    std::string missing(32, char(0xff));
    missing[1] = '\0';
    assert(local_tx::TestAccess::excludes_long_key(index, missing));
    assert(!index.find_compact(missing));
    const auto layout = index.structure();
    index.fail_stage(joint_heap::Stage::validate);
    try {
        index.insert(missing, 101);
        assert(false);
    } catch (const std::bad_alloc&) {
        assert(!index.find_compact(missing) && index.structure() == layout);
    }

    assert(local_tx::TestAccess::excludes_long_key(index, missing));
    assert(index.insert(missing, 101) && index.find_compact(missing) == 101);
    assert(!local_tx::TestAccess::excludes_long_key(index, missing));
    assert(index.insert("", 102) && index.find_compact("") == 102);
    const std::string long_key(64, char(0xff));
    assert(index.insert(long_key, 103) && index.find_compact(long_key) == 103);
    assert(index.erase(missing) && !index.find_compact(missing));
    assert(index.insert(missing, 104) && index.find_compact(missing) == 104);
    const std::string never_seen(33, char(0xff));
    assert(local_tx::TestAccess::excludes_long_key(index, never_seen));
    index.compact();
    assert(local_tx::TestAccess::excludes_long_key(index, never_seen));
    for (const auto& row : rows) assert(index.find_compact(row.key) == row.value);
    assert(index.find_compact(missing) == 104 && index.find_compact(long_key) == 103);
    index.verify();
}

void dense_small_root_slot_lookup() {
    std::vector<Row> rows;
    for (unsigned i = 0; i < 16384; ++i) {
        std::string key(12, 'd');
        key[0] = static_cast<char>(i >> 6);
        key[1] = static_cast<char>(i & 63);
        rows.push_back({std::move(key), i});
    }
    Config config;
    config.reserve_growth = true;
    Index index(rows, config);
    assert(index.page_count() >= 8 && index.page_count() <= rows.size() / 512);
    assert(local_tx::TestAccess::writable_buckets(index) != 0);
    for (const auto& row : rows) assert(index.find_compact(row.key) == row.value);

    std::string missing(32, char(0xff));
    missing[1] = '\0';
    assert(local_tx::TestAccess::excludes_long_key(index, missing));
    const auto before = index.structure();
    index.fail_stage(joint_heap::Stage::validate);
    try {
        index.insert(missing, 101);
        assert(false);
    } catch (const std::bad_alloc&) {
        assert(index.structure() == before && !index.find_compact(missing));
        assert(local_tx::TestAccess::excludes_long_key(index, missing));
    }
    assert(index.insert(missing, 101) && index.find_compact(missing) == 101);
    assert(!local_tx::TestAccess::excludes_long_key(index, missing));
    assert(index.update(missing, 102) && index.find_compact(missing) == 102);
    assert(index.erase(missing) && !index.find_compact(missing));
    assert(index.insert(missing, 103) && index.find_compact(missing) == 103);
    index.compact();
    for (const auto& row : rows) assert(index.find_compact(row.key) == row.value);
    assert(index.find_compact(missing) == 103);
    index.verify();
}

void track_key_lengths() {
    Index index(std::vector<Row>{{"a", 1}, {"b", 2}});
    const std::string longer(80, 'c');
    assert(!index.find_compact(longer) && index.find_compact("b") == 2);
    const auto before = index.structure();
    index.fail_stage(joint_heap::Stage::validate);
    bool failed = false;
    try { index.insert(longer, 3); } catch (const std::bad_alloc&) { failed = true; }
    assert(failed && index.structure() == before && !index.find_compact(longer));
    assert(index.insert(longer, 3) && index.find_compact(longer) == 3);
    assert(index.erase(longer) && !index.find_compact(longer));
    const std::string long_key(131072, 'd');
    Index empty;
    assert(empty.insert(long_key, 4) && empty.find_compact(long_key) == 4);
    empty.verify();
    index.verify();
    std::puts("{\"suite\":\"mutable_key_length_bound\",\"rollback\":true,\"long_key\":true}");
}

void writable_slots_for_wide_diverse_roots() {
    const auto make_key = [](std::uint64_t ordinal, std::size_t bytes = 48) {
        return key(ordinal << 48, bytes);
    };
    std::vector<Row> rows;
    rows.reserve(32768);
    for (std::uint64_t n = 0; n < 32768; ++n) rows.push_back({make_key(n * 2), n});
    Config config;
    config.reserve_growth = true;
    config.page_arena_cap = 8192;
    Index index(rows, config);
    assert(local_tx::TestAccess::has_dense_slot_directory(index));
    assert(local_tx::TestAccess::writable_buckets(index) == 5120);
    std::size_t hints = 0;
    for (const auto& row : rows) {
        hints += local_tx::TestAccess::find_writable_slot(index, row.key) == row.value;
        assert(index.find_compact(row.key) == row.value);
    }
    assert(hints > rows.size() * 9 / 10);
    const auto fresh = make_key(129);
    assert(!index.find_compact(fresh));
    index.fail_stage(joint_heap::Stage::validate);
    try {
        index.insert(fresh, 18);
        assert(false);
    } catch (const std::bad_alloc&) {
        assert(!index.find_compact(fresh));
    }
    assert(index.insert(fresh, 18));
    assert(index.update(fresh, UINT64_MAX) && index.find_compact(fresh) == UINT64_MAX);
    assert(index.erase(fresh) && !index.find_compact(fresh));
    assert(index.insert(fresh, 20));
    index.compact();
    index.verify();
    assert(index.find_compact(fresh) == 20);
    for (const auto& row : rows) assert(index.find_compact(row.key) == row.value);

    // A large shallow root of short binary keys keeps its original layout.
    for (auto& row : rows) row.key.resize(12);
    Index short_keys(rows, config);
    assert(local_tx::TestAccess::writable_buckets(short_keys) == 0);
    for (const auto& row : rows) assert(short_keys.find_compact(row.key) == row.value);
}

int main(){std::setvbuf(stdout,nullptr,_IONBF,0);writable_slots_for_wide_diverse_roots();fault_suites();budget_stages();boundaries_queries();mixed_trace_and_generation();churn();compact_directory_and_allocation_free_insert();deferred_arena_growth();indexed_initial_load();wide_initial_lookup();split_before_first_block_fence();compact_key_comparison();numeric_split_network();writable_hints_with_common_tails();verify_incomplete_hint_bucket();stable_slot_after_erase();segmented_suffix_growth();relocate_writable_hint();remap_existing_slot_hint();dense_filtered_hint_limit();retain_hints_across_block_split();writable_dispersed_slots();retain_page_on_prefix_change();hint_headroom_for_wide_roots();hint_headroom_for_wide_roots(8192);hint_headroom_for_wide_roots(131072, true);writable_hints_for_medium_prefixed_roots();filter_key_lengths_by_first_byte();dense_small_root_slot_lookup();track_key_lengths();std::puts("{\"status\":\"passed\",\"timing\":false}");}




