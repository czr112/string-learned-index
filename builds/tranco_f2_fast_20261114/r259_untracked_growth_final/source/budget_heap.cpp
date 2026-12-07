#include "budget_heap.hpp"
namespace joint_heap {void ensure_budget_hooks_linked() noexcept {}}
void* operator new(std::size_t n){return joint_heap::allocate(n,alignof(std::max_align_t));}
void* operator new[](std::size_t n){return joint_heap::allocate(n,alignof(std::max_align_t));}
void operator delete(void* p)noexcept{joint_heap::release(p);}
void operator delete[](void* p)noexcept{joint_heap::release(p);}
void operator delete(void* p,std::size_t)noexcept{joint_heap::release(p);}
void operator delete[](void* p,std::size_t)noexcept{joint_heap::release(p);}
void* operator new(std::size_t n,std::align_val_t a){return joint_heap::allocate(n,static_cast<std::size_t>(a));}
void* operator new[](std::size_t n,std::align_val_t a){return joint_heap::allocate(n,static_cast<std::size_t>(a));}
void operator delete(void* p,std::align_val_t)noexcept{joint_heap::release(p);}
void operator delete[](void* p,std::align_val_t)noexcept{joint_heap::release(p);}
void operator delete(void* p,std::size_t,std::align_val_t)noexcept{joint_heap::release(p);}
void operator delete[](void* p,std::size_t,std::align_val_t)noexcept{joint_heap::release(p);}
void* operator new(std::size_t n,const std::nothrow_t&)noexcept{try{return ::operator new(n);}catch(...){return nullptr;}}
void* operator new[](std::size_t n,const std::nothrow_t&)noexcept{try{return ::operator new[](n);}catch(...){return nullptr;}}
void operator delete(void* p,const std::nothrow_t&)noexcept{joint_heap::release(p);}
void operator delete[](void* p,const std::nothrow_t&)noexcept{joint_heap::release(p);}
void* operator new(std::size_t n,std::align_val_t a,const std::nothrow_t&)noexcept{try{return ::operator new(n,a);}catch(...){return nullptr;}}
void* operator new[](std::size_t n,std::align_val_t a,const std::nothrow_t&)noexcept{try{return ::operator new[](n,a);}catch(...){return nullptr;}}
void operator delete(void* p,std::align_val_t,const std::nothrow_t&)noexcept{joint_heap::release(p);}
void operator delete[](void* p,std::align_val_t,const std::nothrow_t&)noexcept{joint_heap::release(p);}


