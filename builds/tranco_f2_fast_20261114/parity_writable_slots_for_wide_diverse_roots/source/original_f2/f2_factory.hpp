#pragma once
// Experimental detached-only builder. No caller may publish its result in F1.
#include "f2_page_core.hpp"
#include <cstring>
#include <stdexcept>
namespace f2_leaf {
struct DetachedFactory {
    enum class Mode {single,coalesce,two_piece};
    enum class Cause {arena_short,other};
    enum class Reject {none,mode,cause,occupancy,empty,too_many_rows,prefix_mismatch,duplicate,not_arena_short,prefix_changed};
    struct Request {Mode mode=Mode::single;Cause cause=Cause::arena_short;std::size_t occupancy=15;bool fail_fit=false;};
    struct Stats {std::size_t existing_rows=0,pending_rows=0,descriptor_size=0,descriptor_capacity=0,descriptor_bytes=0,
        pending_heap=0,suffix_bytes=0,crc_bytes=0,new_page_bytes=0;};
    struct Result {Reject rejection=Reject::none;std::unique_ptr<Page> page;Stats stats;};
    struct View {std::string_view suffix;std::uint64_t value;};
    inline static const char* stage="inactive";
    static const char* name(Reject r){switch(r){
        case Reject::none:return "accepted";case Reject::mode:return "mode";case Reject::cause:return "cause";
        case Reject::occupancy:return "occupancy";case Reject::empty:return "empty";case Reject::too_many_rows:return "too_many_rows";
        case Reject::prefix_mismatch:return "prefix_mismatch";case Reject::duplicate:return "duplicate";
        case Reject::not_arena_short:return "not_arena_short";case Reject::prefix_changed:return "prefix_changed";}return "invalid";}
    static Result build(const Page& source,std::string_view key,std::uint64_t value,Request request){
        Result result;auto reject=[&](Reject r){result.rejection=r;return std::move(result);};
        if(request.mode!=Mode::single)return reject(Reject::mode);
        if(request.cause!=Cause::arena_short)return reject(Reject::cause);
        if(request.occupancy!=15&&request.occupancy!=16)return reject(Reject::occupancy);
        if(!source.size_)return reject(Reject::empty);
        if(source.size_>=2048)return reject(Reject::too_many_rows); // no N+1 overflow
        if(source.regions_.size()!=1)throw std::logic_error("F1 requires one source region");
        if(key.size()>UINT32_MAX)throw std::length_error("key exceeds page limit");
        // Own pending before taking any source-derived descriptor. Includes old-arena alias.
        stage="pending_copy";std::string pending(key);
        const auto& region=source.regions_[0];const auto prefix=std::string_view(region.prefix);
        if(pending.size()<prefix.size()||compare(std::string_view(pending).substr(0,prefix.size()),prefix))return reject(Reject::prefix_mismatch);
        const auto pending_suffix=std::string_view(pending).substr(prefix.size());
        stage="descriptors";std::vector<View> rows;rows.reserve(source.size_+1);
        for(std::uint32_t b=0;b<region.count;++b){const auto& block=source.blocks_[region.first+b];
            for(std::uint32_t i=0;i<block.count;++i){const auto& entry=block.entries[i];rows.push_back({source.suffix(entry),entry.value});}}
        if(rows.size()!=source.size_)throw std::logic_error("source live rows mismatch");
        for(std::size_t i=1;i<rows.size();++i)if(compare(rows[i-1].suffix,rows[i].suffix)>=0)throw std::logic_error("source order");
        const auto at=std::lower_bound(rows.begin(),rows.end(),pending_suffix,[](const View& a,std::string_view b){return compare(a.suffix,b)<0;});
        if(at!=rows.end()&&!compare(at->suffix,pending_suffix))return reject(Reject::duplicate);
        if(pending_suffix.size()<=source.arena_.capacity()-source.arena_.size())return reject(Reject::not_arena_short);
        rows.insert(at,{pending_suffix,value});
        // Full keys all share prefix. Any suffix LCP would lengthen canonical rebuild prefix.
        if(common_prefix(rows.front().suffix,rows.back().suffix)!=0)return reject(Reject::prefix_changed);
        result.stats.existing_rows=source.size_;result.stats.pending_rows=1;
        result.stats.descriptor_size=sizeof(View);result.stats.descriptor_capacity=rows.capacity();
        result.stats.descriptor_bytes=rows.capacity()*sizeof(View);result.stats.pending_heap=string_heap(pending);
        stage="page_object";auto page=std::unique_ptr<Page>(new Page(Page::DetachedTag{}));
        page->size_=rows.size();page->region_keys_=2048;
        page->regions_.reserve(1);page->fences_.reserve(1);page->digests_.reserve(1);
        std::size_t bytes=0;
        for(const auto& row:rows){if(row.suffix.size()>UINT32_MAX-prefix.size())throw std::length_error("key limit");
            if(row.suffix.size()>UINT32_MAX-bytes)throw std::length_error("arena limit");bytes+=row.suffix.size();}
        const auto nb=(rows.size()+request.occupancy-1)/request.occupancy;
        const auto extra=request.occupancy==15?bytes/32+(bytes%32!=0):0;
        if(extra>UINT32_MAX-bytes)throw std::length_error("reserve limit");
        stage="page_reserve";page->arena_.reserve(bytes+extra);page->blocks_.reserve(nb);page->stable_fences_.reserve(nb);
        stage="prefix_fence";Region rebuilt;rebuilt.first=0;rebuilt.prefix=std::string(region.prefix);
        // Exactly-sized owned fence, matching copy construction of the canonical first Row key.
        std::string first(prefix.size()+rows.front().suffix.size(),'\0');
        if(!prefix.empty())std::memcpy(first.data(),prefix.data(),prefix.size());
        if(!rows.front().suffix.empty())std::memcpy(first.data()+prefix.size(),rows.front().suffix.data(),rows.front().suffix.size());
        page->fences_.push_back(std::move(first));
        stage="encode";
        for(std::size_t i=0;i<rows.size();){page->blocks_.emplace_back();auto& block=page->blocks_.back();
            while(i<rows.size()&&block.count<request.occupancy){const auto& row=rows[i];auto& entry=block.entries[block.count];
                entry.offset=static_cast<std::uint32_t>(page->arena_.size());entry.length=static_cast<std::uint32_t>(row.suffix.size());entry.value=row.value;
                block.tags[block.count]=fingerprint(row.suffix);result.stats.crc_bytes+=row.suffix.size();
                page->arena_.insert(page->arena_.end(),row.suffix.begin(),row.suffix.end());++block.count;++i;}
            page->stable_fences_.push_back({block.entries[0].offset,block.entries[0].length});}
        rebuilt.count=static_cast<std::uint32_t>(page->blocks_.size());page->regions_.push_back(std::move(rebuilt));
        page->fence_prefix_=common_prefix(page->fences_.front(),page->fences_.back());
        for(const auto& f:page->fences_)page->digests_.push_back(digest8(std::string_view(f).substr(page->fence_prefix_)));
        stage="training_views";std::vector<std::string_view> training;
        for(std::uint32_t b=0;b<page->regions_[0].count;++b)training.push_back(page->boundary(page->regions_[0],b));
        stage="model_fit";if(request.fail_fit)throw std::bad_alloc();
        page->bm_=blocklearn::BlockModel::fit(training,1,7,8,1);
        result.stats.suffix_bytes=bytes;result.stats.new_page_bytes=page->memory().total();
        result.page=std::move(page);stage="done";return result;
    }
    static std::size_t key_bytes(const Result& r){return r.stats.suffix_bytes+(r.stats.existing_rows+r.stats.pending_rows)*r.page->regions_[0].prefix.size();}
    static std::size_t spare(const Page& p){return p.arena_.capacity()-p.arena_.size();}
    static std::string_view borrowed(const Page& p,std::string_view key){
        if(p.regions_.size()!=1||!p.regions_[0].prefix.empty())throw std::logic_error("alias needs empty prefix");
        for(const auto& b:p.blocks_)for(std::size_t i=0;i<b.count;++i)if(compare(p.suffix(b.entries[i]),key)==0)return p.suffix(b.entries[i]);
        throw std::logic_error("missing alias key");}
    static std::vector<std::uint64_t> encoded(const Page& p){
        std::vector<std::uint64_t> v{p.arena_.size(),p.arena_.capacity(),p.blocks_.size(),p.blocks_.capacity(),p.stable_fences_.size(),p.stable_fences_.capacity(),p.size_,p.region_keys_,p.fence_prefix_,p.regions_.capacity(),p.fences_.capacity(),p.digests_.capacity(),p.bm_.segments().capacity()};
        for(unsigned char c:p.arena_)v.push_back(c);
        for(const auto& f:p.stable_fences_){v.push_back(f.offset);v.push_back(f.length);}
        for(const auto& b:p.blocks_){v.push_back(b.count);for(std::size_t i=0;i<b.count;++i){const auto&e=b.entries[i];v.push_back(e.offset);v.push_back(e.length);v.push_back(e.value);v.push_back(b.tags[i]);}}
        for(const auto&r:p.regions_){v.push_back(r.first);v.push_back(r.count);v.push_back(r.prefix.size());v.push_back(r.prefix.capacity());for(unsigned char c:r.prefix)v.push_back(c);v.push_back(r.segments.size());v.push_back(r.segments.capacity());}
        for(const auto&f:p.fences_){v.push_back(f.size());v.push_back(f.capacity());for(unsigned char c:f)v.push_back(c);}for(auto d:p.digests_)v.push_back(d);
        v.push_back(p.bm_.prefix_size());v.push_back(p.bm_.block_size());v.push_back(p.bm_.encoding_bytes());v.push_back(p.bm_.certified());v.push_back(p.bm_.segment_count());
        for(const auto&s:p.bm_.segments()){v.push_back(s.x_min);v.push_back(s.x_max);std::uint64_t bits;std::memcpy(&bits,&s.slope,8);v.push_back(bits);std::memcpy(&bits,&s.intercept,8);v.push_back(bits);v.push_back(s.y_min);v.push_back(s.y_max);v.push_back(s.radius);}return v;
    }
};
} // namespace f2_leaf
namespace detached_observer {
inline void (*callback)(const f2_leaf::Page&,std::string_view,std::uint64_t)=nullptr;
inline void observe(const f2_leaf::Page& p,std::string_view k,std::uint64_t v){if(callback)callback(p,k,v);}
}

namespace f2_diag {
inline std::size_t attempts=0,accepted=0,committed=0,fallbacks=0,existing_rows=0,pending_rows=0,descriptor_bytes=0,crc_bytes=0,arena_bytes=0;
inline std::size_t rejections[10]{};inline bool fail_fit_once=false;
inline void reset(){attempts=accepted=committed=fallbacks=existing_rows=pending_rows=descriptor_bytes=crc_bytes=arena_bytes=0;for(auto&v:rejections)v=0;fail_fit_once=false;}
}
