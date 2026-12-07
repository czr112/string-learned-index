#pragma once
#include "f2_n1_index.hpp"
/* DETACHED_F1_BEGIN */
#include "f2_factory.hpp"
/* DETACHED_F1_END */

#include <map>
#include <memory>
#include <iterator>
#include <new>
#include <set>

namespace f2_tx {
using f2_page::Page;using f2_page::Row;using f2_page::compare;
using f2_page::string_heap;using f2_page::Binding;using f2_page::FlatRoot;

using f2_page::Row;using f2_page::Page;using f2_page::compare;using f2_page::string_heap;
using f2_page::FlatRoot;using f2_page::Binding;


struct ByteLess {
    using is_transparent=void;
    bool operator()(std::string_view a,std::string_view b)const noexcept{return compare(a,b)<0;}
};
struct Maintenance {
    std::uint64_t root_publications=0,root_prepare_attempts=0,root_prepared=0,root_entries_copied=0,root_key_bytes_copied=0;
    std::size_t largest_root_entries=0;
    std::uint64_t compact_calls=0,compact_targets=0,dirty_marks=0,dirty_clears=0;

    std::uint64_t inplace_updates=0,inplace_erases=0,inplace_inserts=0;
    std::uint64_t tx_splits=0,tx_fallbacks=0;
    std::uint64_t rebuilds=0,splits=0,coalesces=0,failed_rebuilds=0,rows_rebuilt=0,key_value_bytes_rebuilt=0;
    std::size_t max_source_pages=0,max_rebuild_rows=0,accounted_peak_bytes=0;
};
struct PageState {std::string lower;std::size_t rows;std::uint64_t version;};
class Index {
    struct Node {std::unique_ptr<Page> core;std::uint64_t version;};
    using Pages=std::map<std::string,Node,ByteLess>;
    Pages pages_;
    std::size_t size_=0,resident_=0,occupancy_=15;
    std::uint64_t generation_=0;
    Maintenance maintenance_;
    std::optional<std::size_t> fail_after_pages_;
    using Iterator=Pages::iterator;
    struct DirtyLess {
        bool operator()(const Iterator& a,const Iterator& b)const noexcept{return compare(a->first,b->first)<0;}
    };
    std::set<Iterator,DirtyLess> dirty_;
    bool fail_dirty_mark_=false;
    std::unique_ptr<FlatRoot> root_;
    std::optional<std::size_t> fail_root_stage_;
    void root_fault(std::size_t stage) {
        if(fail_root_stage_&&stage==*fail_root_stage_){fail_root_stage_.reset();throw std::bad_alloc();}
    }
    std::unique_ptr<FlatRoot> prepare_root(Iterator target,Iterator neighbor,const Pages& staged,std::size_t extra) {
        ++maintenance_.root_prepare_attempts;
        root_fault(0);
        std::vector<Binding> bindings;bindings.reserve(pages_.size()-(target!=pages_.end())-(neighbor!=pages_.end())+staged.size());
        auto old=pages_.begin();auto fresh=staged.begin();
        while(old!=pages_.end()||fresh!=staged.end()) {
            if(old!=pages_.end()&&(old==target||old==neighbor)){++old;continue;}
            if(fresh!=staged.end()&&(old==pages_.end()||compare(fresh->first,old->first)<0)) {
                bindings.push_back({fresh->first,fresh->second.core.get()});++fresh;
            }else{bindings.push_back({old->first,old->second.core.get()});++old;}
        }
        auto next=std::make_unique<FlatRoot>(std::move(bindings));
        ++maintenance_.root_prepared;
        maintenance_.root_entries_copied+=next->bindings().size();
        maintenance_.root_key_bytes_copied+=next->key_bytes();
        maintenance_.largest_root_entries=std::max(maintenance_.largest_root_entries,next->bindings().size());
        peak(extra+next->memory_bytes());
        root_fault(1);return next;
    }
    bool mark_dirty(Iterator it) {
        if(dirty_.find(it)!=dirty_.end())return false;
        if(fail_dirty_mark_){fail_dirty_mark_=false;throw std::bad_alloc();}
        dirty_.insert(it);resident_+=sizeof(Iterator);++maintenance_.dirty_marks;peak();return true;
    }
    void clear_dirty(Iterator it) noexcept {
        auto found=dirty_.find(it);
        if(found!=dirty_.end()){dirty_.erase(found);resident_-=sizeof(Iterator);++maintenance_.dirty_clears;}
    }
    static std::size_t payload(const Pages::value_type& item) {
        return sizeof(std::string)+string_heap(item.first)+sizeof(Node)+item.second.core->memory().total();
    }
    static std::size_t route_bytes(const Pages& pages) {
        std::size_t bytes=0;for(const auto& p:pages)bytes+=payload(p);return bytes;
    }
    static std::size_t row_bytes(const std::vector<Row>& rows) {
        std::size_t bytes=rows.capacity()*sizeof(Row);for(const auto& r:rows)bytes+=string_heap(r.key);return bytes;
    }
    template<class P> static auto route(P& pages,std::string_view key) {
        auto it=pages.upper_bound(key);return it==pages.begin()?it:std::prev(it);
    }
    void peak(std::size_t extra=0){maintenance_.accounted_peak_bytes=std::max(maintenance_.accounted_peak_bytes,resident_+extra);}
    void fault(std::size_t count) {
        if(fail_after_pages_&&count==*fail_after_pages_){fail_after_pages_.reset();throw std::bad_alloc();}
    }
    bool split_insert(Iterator target,std::string_view key,std::uint64_t value) {
        auto* source=target->second.core.get();
        if(source->size()<2048||source->block_count()<2||!source->matches_prefix(key))return false;
        const auto b=std::uint32_t(source->block_count()/2);
        auto split=Page::extract_split(*source,b,key.size(),occupancy_);
        auto& separator=split.separator;
        const auto neighbor=std::next(target);
        if(compare(target->first,separator)>=0||
           (neighbor!=pages_.end()&&compare(separator,neighbor->first)>=0)||
           pages_.find(separator)!=pages_.end())return false;
        const auto lo_rows=split.lower->size(),hi_rows=split.upper->size();
        if(lo_rows<512||hi_rows<512)return false;
        auto* dest=compare(key,separator)<0?split.lower.get():split.upper.get();
        if(dest->try_insert(key,value)!=Page::Insert::inserted)return false;
        if(split.lower->size()+split.upper->size()!=source->size()+1)
            throw std::logic_error("prepared split cardinality");
        Pages staged;
        staged.emplace(target->first,Node{std::move(split.lower),generation_+1});
        if(!staged.emplace(separator,Node{std::move(split.upper),generation_+2}).second)
            throw std::logic_error("duplicate split separator");
        const auto removed=payload(*target);
        // The old map key survives the Node swap; its string capacity need not equal
        // the staged copy's capacity. Do not charge storage that will be discarded.
        const auto added=route_bytes(staged)-string_heap(staged.begin()->first)+string_heap(target->first);
        auto next_root=prepare_root(target,pages_.end(),staged,added);
        if(next_root->bindings().size()!=pages_.size()+1)
            throw std::logic_error("prepared root cardinality");
        const auto old_root_bytes=root_->memory_bytes(),new_root_bytes=next_root->memory_bytes();
        // Commit is allocation-free: identical map allocators, noexcept comparator,
        // unique separator, trivial counters, and owning-pointer swaps only.
        clear_dirty(target);
        auto first=staged.begin();std::swap(target->second,first->second);staged.erase(first);
        auto node=staged.extract(staged.begin());
        if(!pages_.insert(std::move(node)).inserted)std::terminate();
        root_.swap(next_root);generation_+=2;
        resident_=resident_-removed+added-old_root_bytes+new_root_bytes;
        ++maintenance_.tx_splits;++maintenance_.rebuilds;++maintenance_.splits;
        ++maintenance_.root_publications;
        return true;
    }

/* DETACHED_F1_BEGIN */
    bool factory_insert(Iterator target,std::string_view key,std::uint64_t value) {
        ++f2_diag::attempts;
        try {
            f2_leaf::DetachedFactory::Request request;request.occupancy=occupancy_;
            request.fail_fit=f2_diag::fail_fit_once;f2_diag::fail_fit_once=false;
            auto prepared=f2_leaf::DetachedFactory::build(*target->second.core,key,value,request);
            if(!prepared.page){++f2_diag::rejections[std::size_t(prepared.rejection)];return false;}
            ++f2_diag::accepted;
            ++maintenance_.tx_fallbacks;
            const auto rows=prepared.stats.existing_rows+prepared.stats.pending_rows;
            const auto bytes=f2_leaf::DetachedFactory::key_bytes(prepared)+rows*sizeof(std::uint64_t);
            f2_diag::existing_rows+=prepared.stats.existing_rows;f2_diag::pending_rows+=prepared.stats.pending_rows;
            f2_diag::descriptor_bytes+=prepared.stats.descriptor_bytes;
            f2_diag::crc_bytes+=prepared.stats.crc_bytes;f2_diag::arena_bytes+=prepared.stats.suffix_bytes;
            // All borrowed descriptors and the owned pending copy have already died.
            fault(0);Pages staged;f2_leaf::DetachedFactory::stage="map_stage";
            staged.emplace(target->first,Node{std::move(prepared.page),generation_+1});
            fault(1);
            const auto removed=payload(*target);
            const auto added=route_bytes(staged)-string_heap(staged.begin()->first)+string_heap(target->first);
            f2_leaf::DetachedFactory::stage="root_prepare";
            auto next_root=prepare_root(target,pages_.end(),staged,added);
            const auto old_root_bytes=root_->memory_bytes(),new_root_bytes=next_root->memory_bytes();
            peak(added+new_root_bytes);
            // Same one-page commit as rebuild: no allocations after dirty clearing.
            clear_dirty(target);
            auto replacement=staged.begin();std::swap(target->second,replacement->second);staged.erase(replacement);
            root_.swap(next_root);
            resident_=resident_-removed+added-old_root_bytes+new_root_bytes;++generation_;
            ++maintenance_.root_publications;++maintenance_.rebuilds;
            maintenance_.rows_rebuilt+=rows;maintenance_.key_value_bytes_rebuilt+=bytes;
            maintenance_.max_source_pages=std::max(maintenance_.max_source_pages,std::size_t(1));
            maintenance_.max_rebuild_rows=std::max(maintenance_.max_rebuild_rows,rows);
            ++f2_diag::committed;f2_leaf::DetachedFactory::stage="committed";return true;
        }catch(...){++maintenance_.failed_rebuilds;throw;}
    }

/* DETACHED_F1_END */
    Pages::iterator rebuild(Pages::iterator target,std::vector<Row> rows,bool coalesce) {
        try {
            auto first=target,neighbor=pages_.end();
            if(coalesce&&rows.size()<512&&pages_.size()>1) {
                // Dirty work is consumed in key order. Prefer the earlier page
                // so zero-row results cannot leave separate clean empty islands.
                if(target!=pages_.begin()) {
                    auto prev=std::prev(target);
                    if(rows.size()+prev->second.core->size()<=2048){neighbor=prev;first=prev;}
                }
                if(neighbor==pages_.end()) {
                    auto next=std::next(target);
                    if(next!=pages_.end()&&rows.size()+next->second.core->size()<=2048)neighbor=next;
                }
            }
            if(neighbor!=pages_.end()) {
                auto other=neighbor->second.core->scan("",SIZE_MAX);
                std::vector<Row> joined;joined.reserve(rows.size()+other.size());
                peak(row_bytes(rows)+row_bytes(other)+joined.capacity()*sizeof(Row));
                auto append=[&](std::vector<Row>& from){for(auto& r:from)joined.push_back(std::move(r));};
                if(first==neighbor){append(other);append(rows);}else{append(rows);append(other);}
                rows=std::move(joined);
            }
            const auto pieces=rows.size()>2048?std::size_t(2):std::size_t(1);
            Pages staged;
            std::uint64_t bytes=0;for(const auto& r:rows)bytes+=r.key.size()+sizeof(r.value);
            for(std::size_t i=0;i<pieces;++i) {
                fault(i);
                const auto begin=i?rows.size()/2:0;
                const auto end=pieces==1||i?rows.size():rows.size()/2;
                if(pieces==1&&!coalesce) {
                    auto core=std::make_unique<Page>(rows,occupancy_);
                    staged.emplace(i?rows[begin].key:first->first,Node{std::move(core),generation_+i+1});
                    peak(row_bytes(rows)+route_bytes(staged));
                }else {
                    std::vector<Row> part(rows.begin()+begin,rows.begin()+end);
                    auto core=std::make_unique<Page>(part,occupancy_);
                    staged.emplace(i?rows[begin].key:first->first,Node{std::move(core),generation_+i+1});
                    peak(row_bytes(rows)+row_bytes(part)+route_bytes(staged));
                }
            }
            fault(pieces);
            const auto removed=payload(*target)+(neighbor==pages_.end()?0:payload(*neighbor));
            const auto added=route_bytes(staged)-string_heap(staged.begin()->first)+string_heap(first->first);
            const bool merging=neighbor!=pages_.end();
            auto next_root=prepare_root(target,neighbor,staged,row_bytes(rows)+added);
            const auto old_root_bytes=root_->memory_bytes(),new_root_bytes=next_root->memory_bytes();
            peak(row_bytes(rows)+added+new_root_bytes);
            clear_dirty(target);if(merging)clear_dirty(neighbor);
            auto replacement=staged.begin();std::swap(first->second,replacement->second);staged.erase(replacement);
            if(neighbor!=pages_.end())pages_.erase(first==target?neighbor:target);
            while(!staged.empty()) {
                auto node=staged.extract(staged.begin());
                if(!pages_.insert(std::move(node)).inserted)std::terminate();
            }
            // All allocations are complete; map node transfer and root swap cannot throw.
            root_.swap(next_root);
            resident_=resident_-removed+added-old_root_bytes+new_root_bytes;generation_+=pieces;
            ++maintenance_.root_publications;
            ++maintenance_.rebuilds;maintenance_.splits+=pieces-1;maintenance_.coalesces+=merging;
            maintenance_.rows_rebuilt+=rows.size();maintenance_.key_value_bytes_rebuilt+=bytes;
            maintenance_.max_source_pages=std::max(maintenance_.max_source_pages,merging?std::size_t(2):std::size_t(1));
            maintenance_.max_rebuild_rows=std::max(maintenance_.max_rebuild_rows,rows.size());
            return first;
        }catch(...){++maintenance_.failed_rebuilds;throw;}
    }
public:
    Index():Index(std::vector<Row>{}){}
    template<class InputRow>
    explicit Index(const std::vector<InputRow>& rows,std::size_t occupancy=15):occupancy_(occupancy) {
        if(occupancy!=15&&occupancy!=16)throw std::invalid_argument("occupancy");
        for(std::size_t i=1;i<rows.size();++i)
            if(compare(rows[i-1].key,rows[i].key)>=0)throw std::invalid_argument("sorted unique rows required");
        for(std::size_t begin=0;begin<rows.size()||pages_.empty();) {
            const auto end=std::min(begin+2048,rows.size());
            std::vector<Row> part;part.reserve(end-begin);
            for(std::size_t i=begin;i<end;++i)part.push_back({rows[i].key,rows[i].value});
            pages_.emplace(begin?rows[begin].key:std::string{},Node{std::make_unique<Page>(part,occupancy_),++generation_});
            if(end==rows.size())break;
            begin=end;
        }
        root_=prepare_root(pages_.end(),pages_.end(),Pages{},sizeof(*this)+route_bytes(pages_));++maintenance_.root_publications;
        size_=rows.size();resident_=memory_bytes();peak();
    }
    Index(const Index&)=delete;
    Index& operator=(const Index&)=delete;
    std::optional<std::uint64_t> find(std::string_view key)const{return root_->page(key)->find_single(key);}
    std::optional<std::uint64_t> find_base(std::string_view key,f2_leaf::Work* work=nullptr)const{return root_->page(key)->find_base(key,work);}
    std::optional<std::uint64_t> find_counted(std::string_view key,f2_leaf::Work& work)const{return root_->page(key)->find_counted(key,work);}
    std::optional<std::uint64_t> find_exact(std::string_view key)const{return root_->page(key)->find_exact(key);}
    std::size_t bm_segment_count()const {std::size_t n=0;for(const auto& p:pages_)n+=p.second.core->segment_count();return n;}
    std::size_t bm_certified_pages()const {std::size_t n=0;for(const auto& p:pages_)n+=p.second.core->training_certified();return n;}
    std::size_t arena_spare_for_testing(std::string_view key)const{return route(pages_,key)->second.core->arena_spare_for_testing();}
    std::string_view borrowed_key_for_testing(std::string_view key)const {
        const auto it=route(pages_,key);return it->second.core->borrowed_key_for_testing(key);
    }
    std::vector<std::uint64_t> encoded_layout_for_testing()const {
        std::vector<std::uint64_t> v;for(const auto& p:pages_){const auto part=p.second.core->encoded_layout_for_testing();v.push_back(part.size());v.insert(v.end(),part.begin(),part.end());}return v;
    }
    std::vector<std::string> root_keys_for_testing()const {
        std::vector<std::string> v;for(const auto& b:root_->bindings())v.push_back(b.lower);return v;
    }
    bool insert(std::string_view key,std::uint64_t value) {
        auto it=route(pages_,key);
        if(it->second.core->find(key))return false;
        const bool marked=mark_dirty(it);
        try {
            const auto before_bytes=it->second.core->memory().total();
            const auto result=it->second.core->try_insert(key,value);
            if(result==Page::Insert::duplicate){if(marked)clear_dirty(it);return false;}
            if(result==Page::Insert::inserted){
                ++maintenance_.inplace_inserts;
                // A block split grows the page directory; keep the resident ledger exact so that
                // verify()'s resident/memory equality keeps holding in this build too.
                const auto after_bytes=it->second.core->memory().total();
                resident_=resident_-before_bytes+after_bytes;
                it->second.version=++generation_;
            }
            else if(split_insert(it,key,value)) {}
/* DETACHED_F1_BEGIN */
            else if(factory_insert(it,key,value)) {}
/* DETACHED_F1_END */

            else {
                ++maintenance_.tx_fallbacks;

/* DETACHED_F1_BEGIN */
                ++f2_diag::fallbacks;
/* DETACHED_F1_END */
                auto rows=it->second.core->scan("",SIZE_MAX);
                const auto at=std::lower_bound(rows.begin(),rows.end(),key,[](const Row& r,std::string_view k){return compare(r.key,k)<0;});
                rows.insert(at,Row{std::string(key),value});rebuild(it,std::move(rows),false);
            }
            ++size_;return true;
        }catch(...){if(marked)clear_dirty(it);throw;}
    }
    bool update(std::string_view key,std::uint64_t value) {
        auto it=route(pages_,key);if(!it->second.core->update(key,value))return false;
        ++maintenance_.inplace_updates;it->second.version=++generation_;return true;
    }
    bool erase(std::string_view key) {
        auto it=route(pages_,key);if(!it->second.core->find(key))return false;
        const bool marked=mark_dirty(it);
        try {
            if(!it->second.core->erase(key))throw std::logic_error("erase changed between seek and commit");
            --size_;++maintenance_.inplace_erases;it->second.version=++generation_;return true;
        }catch(...){if(marked)clear_dirty(it);throw;}
    }
    std::vector<Row> scan(std::string_view lower,std::size_t limit)const {
        std::vector<Row> out;
        if(!limit)return out;
        for(auto it=route(pages_,lower);it!=pages_.end()&&out.size()<limit;++it) {
            auto part=it->second.core->scan(lower,limit-out.size());
            for(auto& row:part)out.push_back(std::move(row));
        }
        return out;
    }
    void compact() {
        ++maintenance_.compact_calls;
        while(!dirty_.empty()) {
            auto it=*dirty_.begin();++maintenance_.compact_targets;
            rebuild(it,it->second.core->scan("",SIZE_MAX),true);
        }
    }
    void fail_next_root_for_testing(std::size_t stage){if(stage>1)throw std::invalid_argument("root stage");fail_root_stage_=stage;}
    const FlatRoot* root_identity_for_testing()const{return root_.get();}
    std::size_t root_memory_bytes()const{return root_->memory_bytes();}
    void fail_next_dirty_mark_for_testing(){fail_dirty_mark_=true;}
    std::size_t dirty_page_count()const{return dirty_.size();}
    void fail_next_rebuild_for_testing(std::size_t count=0){fail_after_pages_=count;}
    std::uint64_t generation_for_testing()const{return generation_;}
    std::size_t size()const{return size_;}
    std::size_t page_count()const{return pages_.size();}
    std::size_t memory_bytes()const{return sizeof(*this)+route_bytes(pages_)+dirty_.size()*sizeof(Iterator)+root_->memory_bytes();}
    const Maintenance& maintenance()const{return maintenance_;}
    std::vector<PageState> page_states()const {
        std::vector<PageState> out;
        for(const auto& p:pages_)out.push_back({p.first,p.second.core->size(),p.second.version});
        return out;
    }
    std::vector<std::vector<std::string>> fence_keys()const {
        std::vector<std::vector<std::string>> out;
        for(const auto& p:pages_)out.push_back(p.second.core->fence_keys());
        return out;
    }
    void check_window(std::string_view key)const {
        const auto* selected=root_->page(key);
        if(selected!=route(pages_,key)->second.core.get())throw std::logic_error("root selection");
        selected->check_window(key);
    }
    std::size_t verify()const {
        if(pages_.empty()||!pages_.begin()->first.empty())throw std::logic_error("sentinel");
        // Establish pointer membership before any borrowed pointer is dereferenced.
        if(!root_||root_->bindings().size()!=pages_.size())throw std::logic_error("root count");
        std::size_t binding=0;
        for(const auto& p:pages_) {
            const auto& b=root_->bindings()[binding++];
            if(b.lower!=p.first||b.page!=p.second.core.get())throw std::logic_error("root membership");
        }
        std::size_t live=0,checks=binding;
        for(auto it=pages_.begin();it!=pages_.end();++it) {
            const auto next=std::next(it);checks+=it->second.core->verify();
            if(!it->second.version||it->second.core->size()>2048)throw std::logic_error("page limits");
            const auto rows=it->second.core->scan("",SIZE_MAX);
            for(const auto& r:rows) {
                if(compare(r.key,it->first)<0||(next!=pages_.end()&&compare(r.key,next->first)>=0))throw std::logic_error("page range");
                check_window(r.key);if(find(r.key)!=r.value)throw std::logic_error("top lookup");
                ++checks;
            }
            live+=rows.size();
        }
        for(const auto it:dirty_)if(pages_.find(it->first)!=it)throw std::logic_error("dirty membership");
        if(live!=size_||resident_!=memory_bytes())throw std::logic_error("size/memory: live="+std::to_string(live)+" size="+std::to_string(size_)+" resident="+std::to_string(resident_)+" memory="+std::to_string(memory_bytes()));
        return checks;
    }
};
} // namespace f2_tx
