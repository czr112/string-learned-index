#pragma once
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <new>
#include <exception>

// Opt-in executable-wide allocator integration, not a drop-in library header.
// Header may be included by multiple translation units; link budget_heap.cpp exactly once.
// Single-thread confined Index domains.
namespace joint_heap {
void ensure_budget_hooks_linked() noexcept;
enum class Stage : unsigned { idle, rows, pages, directory, root, validate, count };
struct Domain {
    std::size_t refs=1,live=0,peak=0,limit=SIZE_MAX,attempts=0,fail=0;
    std::size_t calls[unsigned(Stage::count)]{};
    bool armed=false,injected=false;
    Stage stage=Stage::idle;
};
inline thread_local Domain* active=nullptr;
inline std::size_t live_domains=0;
inline thread_local std::size_t constructor_fail_ordinal=0; // isolated fault-test seam
inline void retain(Domain* d) noexcept { if(d)++d->refs; }
inline void drop(Domain* d) noexcept { if(d&&!--d->refs){ --live_domains;d->~Domain();std::free(d); } }
class Owner {
    Domain* d_;
public:
    explicit Owner(std::size_t limit,Domain* shared=nullptr){
        ensure_budget_hooks_linked();
        if(shared){d_=shared;retain(d_);return;}
        void* p=std::malloc(sizeof(Domain));if(!p)throw std::bad_alloc();
        d_=::new(p) Domain;++live_domains;d_->limit=limit;
        if(constructor_fail_ordinal){d_->armed=true;d_->fail=constructor_fail_ordinal;constructor_fail_ordinal=0;}
    }
    ~Owner(){drop(d_);}
    Owner(const Owner&)=delete;Owner& operator=(const Owner&)=delete;
    Domain* get()const noexcept{return d_;}
};
struct Scope {
    Domain* previous;
    explicit Scope(Domain* d)noexcept:previous(active){active=d;}
    ~Scope(){active=previous;}
};
struct Header {void* base;std::size_t bytes;Domain* domain;};
inline void* allocate(std::size_t requested,std::size_t alignment){
    Domain* d=active;
    if(d){
        ++d->calls[unsigned(d->stage)];
        if(d->armed&&++d->attempts==d->fail){d->injected=true;throw std::bad_alloc();}
        if(d->live>d->limit||requested>d->limit-d->live)throw std::bad_alloc();
    }
    const auto bytes=requested?requested:std::size_t(1);
    if(alignment<alignof(Header))alignment=alignof(Header);
    if(!alignment||(alignment&(alignment-1))||alignment-1>SIZE_MAX-sizeof(Header)||bytes>SIZE_MAX-sizeof(Header)-(alignment-1))throw std::bad_alloc();
    void* base=std::malloc(bytes+sizeof(Header)+alignment-1);if(!base)throw std::bad_alloc();
    const auto first=reinterpret_cast<std::uintptr_t>(base)+sizeof(Header);
    const auto address=(first+alignment-1)&~(std::uintptr_t(alignment)-1);
    ::new(reinterpret_cast<void*>(address-sizeof(Header)))Header{base,requested,d};
    retain(d);if(d){d->live+=requested;if(d->live>d->peak)d->peak=d->live;}
    return reinterpret_cast<void*>(address);
}
inline void release(void* p)noexcept{
    if(!p)return;
    auto* h=reinterpret_cast<Header*>(reinterpret_cast<std::uintptr_t>(p)-sizeof(Header));
    Domain* d=h->domain;void* b=h->base;
    if(d)d->live-=h->bytes;
    std::free(b);drop(d);
}
}


