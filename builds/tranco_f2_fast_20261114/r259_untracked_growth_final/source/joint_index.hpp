#pragma once
// Correctness-first canonical rebuild prototype. No F2 scheduling/performance claim.
#include "budget_heap.hpp"
#include "joint_page_core.hpp"
#include <algorithm>
#include <memory>
#include <utility>
namespace joint_tx {
using Row=joint_leaf::Row;
using Page=joint_leaf::Page;
inline int compare(std::string_view a,std::string_view b)noexcept{return static_physical::compare(a,b);}
struct ContractError:std::exception{const char* what()const noexcept override{return "joint transaction contract";}};
struct Config{std::size_t occupancy=15,page_arena_cap=16384,requested_peak_cap=64*1024*1024;};
class Index {
    struct Node {std::string lower;std::unique_ptr<Page> page;std::uint64_t version;bool dirty=false;};
    struct Binding{std::string lower;const Page* page;};
    struct State{
        std::vector<Node> nodes;
        std::vector<Binding> root;
        std::size_t size=0;
        std::uint64_t generation=0,commits=0;
    };
    Config config_;
    joint_heap::Owner budget_;
    std::unique_ptr<State> state_;
    joint_heap::Stage stage_fail_=joint_heap::Stage::count;
    void stage(joint_heap::Stage s){
        budget_.get()->stage=s;
        if(stage_fail_==s){stage_fail_=joint_heap::Stage::count;throw std::bad_alloc();}
    }
    std::size_t route(std::string_view key)const noexcept{
        const auto& root=state_->root;
        std::size_t lo=0,hi=root.size();
        while(lo<hi){const auto m=lo+(hi-lo)/2;if(compare(root[m].lower,key)<=0)lo=m+1;else hi=m;}
        return lo?lo-1:0;
    }
    void validate(const State& s)const{
        if(s.nodes.empty()||s.nodes.size()!=s.root.size()||!s.nodes[0].lower.empty())throw ContractError();
        std::size_t total=0;
        for(std::size_t i=0;i<s.nodes.size();++i){
            const auto& n=s.nodes[i];const auto g=n.page->geometry();
            if(g.n>2048||g.L>g.H||g.H>g.C||g.C>UINT32_MAX||g.C>config_.page_arena_cap||
               std::uint64_t(g.H)>2*std::uint64_t(g.L)+4096||std::uint64_t(g.C)>4*std::uint64_t(g.L)+8192||
               g.B>2*(g.n/config_.occupancy+(g.n%config_.occupancy!=0))+2||n.dirty||n.version!=s.generation||
               !n.page->prefix_owned()||s.root[i].page!=n.page.get()||s.root[i].lower!=n.lower)throw ContractError();
            if(i&&(!g.n||compare(s.nodes[i-1].lower,n.lower)>=0))throw ContractError();
            if(!g.n&&(s.nodes.size()!=1||g.L||g.H||g.C||g.B))throw ContractError();
            n.page->verify();total+=g.n;
        }
        if(total!=s.size||s.nodes.size()>s.size+1)throw ContractError();
    }
    std::unique_ptr<State> prepare(const std::vector<Row>& rows,std::uint64_t generation,std::uint64_t commits){
        stage(joint_heap::Stage::directory);
        auto next=std::make_unique<State>();next->size=rows.size();next->generation=generation;next->commits=commits;
        for(std::size_t i=0;i<rows.size();++i){
            if(rows[i].key.size()>UINT32_MAX||(i&&compare(rows[i-1].key,rows[i].key)>=0))throw ContractError();
        }
        std::size_t begin=0;
        do{
            // Largest occupancy/byte-admissible prefix. A singleton has suffix L=0.
            std::size_t end=begin,sum=0;
            while(end<rows.size()&&end-begin<2048){
                if(rows[end].key.size()>SIZE_MAX-sum)throw ContractError();
                const auto next_sum=sum+rows[end].key.size();
                const auto prefix=static_physical::common_prefix(rows[begin].key,rows[end].key);
                const auto suffix=std::uint64_t(next_sum)-std::uint64_t(end-begin+1)*prefix;
                if(suffix>std::min<std::size_t>(config_.page_arena_cap,UINT32_MAX))break;
                sum=next_sum;++end;
            }
            if(end==begin&&begin<rows.size())throw ContractError();
            stage(joint_heap::Stage::pages);
            std::vector<Row> part;part.reserve(end-begin);
            for(auto i=begin;i<end;++i)part.push_back(rows[i]);
            auto page=std::make_unique<Page>(part,config_.occupancy);
            std::string lower=begin?rows[begin].key:std::string{};
            stage(joint_heap::Stage::directory);
            next->nodes.push_back({std::move(lower),std::move(page),generation,false});
            begin=end;
        }while(begin<rows.size());
        stage(joint_heap::Stage::root);
        next->root.reserve(next->nodes.size());
        for(const auto& n:next->nodes)next->root.push_back({n.lower,n.page.get()});
        stage(joint_heap::Stage::validate);validate(*next);
        return next;
    }
    enum class Mutation{insert,erase,update};
    bool mutate(Mutation kind,std::string_view key,std::uint64_t value){
        const auto previous=find(key);
        if(kind==Mutation::insert?bool(previous):!previous)return false;
        if(state_->generation==UINT64_MAX||state_->commits==UINT64_MAX)throw ContractError();
        joint_heap::Scope scope(budget_.get());
        stage(joint_heap::Stage::rows);
        // Materialize aliases before any old owner can retire. Scope includes all scratch.
        const std::string owned_key(key);
        auto rows=scan("",SIZE_MAX);
        const auto it=std::lower_bound(rows.begin(),rows.end(),std::string_view(owned_key),
            [](const Row& r,std::string_view k){return compare(r.key,k)<0;});
        if(kind==Mutation::insert)rows.insert(it,Row{owned_key,value});
        else if(kind==Mutation::erase)rows.erase(it);
        else it->value=value;
        auto next=prepare(rows,state_->generation+1,state_->commits+1);
        // Every observable field lives in State. No allocation, callback or validation after swap.
        static_assert(noexcept(state_.swap(next)),"nonthrowing publication");
        state_.swap(next);
        return true; // next destroys retired State before scope exits; scratch remains charged until freed.
    }
public:
    explicit Index(const std::vector<Row>& rows={},Config config={}):config_(config),budget_(config.requested_peak_cap){
        if(config.occupancy!=15&&config.occupancy!=16)throw ContractError();
        joint_heap::Scope scope(budget_.get());
        state_=prepare(rows,1,0);
    }
    Index(const Index&)=delete;Index& operator=(const Index&)=delete;
    bool insert(std::string_view k,std::uint64_t v){return mutate(Mutation::insert,k,v);}
    bool erase(std::string_view k){return mutate(Mutation::erase,k,0);}
    bool update(std::string_view k,std::uint64_t v){return mutate(Mutation::update,k,v);}
    void compact(){
        joint_heap::Scope scope(budget_.get());stage(joint_heap::Stage::rows);auto rows=scan("",SIZE_MAX);
        if(state_->generation==UINT64_MAX||state_->commits==UINT64_MAX)throw ContractError();
        auto next=prepare(rows,state_->generation+1,state_->commits+1);state_.swap(next);
    }
    std::optional<std::uint64_t> find(std::string_view k)const{return state_->root[route(k)].page->find(k);}
    std::vector<Row> scan(std::string_view lower,std::size_t limit)const{
        std::vector<Row> rows;if(!limit)return rows;rows.reserve(std::min(limit,state_->size));
        for(std::size_t i=route(lower);i<state_->nodes.size()&&rows.size()<limit;++i){
            auto part=state_->nodes[i].page->scan(lower,limit-rows.size());
            for(auto& r:part)rows.push_back(std::move(r));
        }return rows;
    }
    void verify()const{validate(*state_);}
    std::size_t size()const noexcept{return state_->size;}
    std::size_t page_count()const noexcept{return state_->nodes.size();}
    std::uint64_t generation()const noexcept{return state_->generation;}
    const void* state_identity()const noexcept{return state_.get();}
    joint_heap::Domain& budget()noexcept{return *budget_.get();}
    const joint_heap::Domain& budget()const noexcept{return *budget_.get();}
    void arm(std::size_t ordinal)noexcept{auto& b=budget();b.fail=ordinal;b.attempts=0;b.injected=false;b.armed=true;for(auto& c:b.calls)c=0;}
    void disarm()noexcept{budget().armed=false;}
    void fail_stage(joint_heap::Stage s)noexcept{stage_fail_=s;}
    std::vector<std::uint64_t> structure()const{
        std::vector<std::uint64_t> out{state_->generation,state_->commits,state_->size,state_->nodes.size()};
        for(const auto& n:state_->nodes){
            out.push_back(n.version);out.push_back(n.dirty);out.push_back(n.lower.size());
            for(unsigned char c:n.lower)out.push_back(c);
            auto v=n.page->encoded_layout_for_testing();out.push_back(v.size());out.insert(out.end(),v.begin(),v.end());
        }
        for(const auto& r:state_->root){out.push_back(reinterpret_cast<std::uintptr_t>(r.page));out.push_back(r.lower.size());for(unsigned char c:r.lower)out.push_back(c);}
        return out;
    }
    std::string_view borrowed_key(std::string_view k)const{return state_->nodes[route(k)].page->borrowed_key_for_testing(k);}
    std::vector<Page::Geometry> geometry()const{std::vector<Page::Geometry> out;for(const auto& n:state_->nodes)out.push_back(n.page->geometry());return out;}
};
}

