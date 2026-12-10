#include "AllocationCounter.hpp"

#include <atomic>
#include <cstdlib>
#include <new>

namespace {
thread_local bool t_tracking = false;
thread_local std::uint64_t t_allocs = 0;
thread_local std::uint64_t t_frees = 0;
std::atomic<bool> g_watchOthers{false};
std::atomic<std::thread::id> g_except{};
std::atomic<std::uint64_t> g_otherAllocs{0};

void note() noexcept {
    if (t_tracking) {
        ++t_allocs;
    }
    if (g_watchOthers.load(std::memory_order_relaxed) && std::this_thread::get_id() != g_except.load()) {
        g_otherAllocs.fetch_add(1, std::memory_order_relaxed);
    }
}

void* allocate(std::size_t n) {
    note();
    void* p = std::malloc(n == 0 ? 1 : n);
    if (p == nullptr) {
        throw std::bad_alloc();
    }
    return p;
}

void* allocateAligned(std::size_t n, std::align_val_t a) {
    note();
#if defined(_MSC_VER)
    void* p = _aligned_malloc(n == 0 ? 1 : n, static_cast<std::size_t>(a));
#else
    void* p = std::aligned_alloc(static_cast<std::size_t>(a),
                                 ((n == 0 ? 1 : n) + static_cast<std::size_t>(a) - 1) & ~(static_cast<std::size_t>(a) - 1));
#endif
    if (p == nullptr) {
        throw std::bad_alloc();
    }
    return p;
}

void release(void* p) noexcept {
    if (p != nullptr && t_tracking) {
        ++t_frees;
    }
    std::free(p);
}

void releaseAligned(void* p) noexcept {
    if (p != nullptr && t_tracking) {
        ++t_frees;
    }
#if defined(_MSC_VER)
    _aligned_free(p);
#else
    std::free(p);
#endif
}
} // namespace

void* operator new(std::size_t n) {
    return allocate(n);
}
void* operator new[](std::size_t n) {
    return allocate(n);
}
void* operator new(std::size_t n, const std::nothrow_t&) noexcept {
    try {
        return allocate(n);
    } catch (...) {
        return nullptr;
    }
}
void* operator new[](std::size_t n, const std::nothrow_t&) noexcept {
    try {
        return allocate(n);
    } catch (...) {
        return nullptr;
    }
}
void* operator new(std::size_t n, std::align_val_t a) {
    return allocateAligned(n, a);
}
void* operator new[](std::size_t n, std::align_val_t a) {
    return allocateAligned(n, a);
}
void operator delete(void* p) noexcept {
    release(p);
}
void operator delete[](void* p) noexcept {
    release(p);
}
void operator delete(void* p, std::size_t) noexcept {
    release(p);
}
void operator delete[](void* p, std::size_t) noexcept {
    release(p);
}
void operator delete(void* p, std::align_val_t) noexcept {
    releaseAligned(p);
}
void operator delete[](void* p, std::align_val_t) noexcept {
    releaseAligned(p);
}
void operator delete(void* p, std::size_t, std::align_val_t) noexcept {
    releaseAligned(p);
}
void operator delete[](void* p, std::size_t, std::align_val_t) noexcept {
    releaseAligned(p);
}

namespace alloccount {

Scope::Scope() {
    t_allocs = 0;
    t_frees = 0;
    t_tracking = true;
}
Scope::~Scope() {
    t_tracking = false;
}
std::uint64_t Scope::allocations() const {
    return t_allocs;
}
std::uint64_t Scope::deallocations() const {
    return t_frees;
}

void watchOtherThreads(std::thread::id except) {
    g_except.store(except);
    g_otherAllocs.store(0);
    g_watchOthers.store(true);
}
void stopWatchingOtherThreads() {
    g_watchOthers.store(false);
}
std::uint64_t otherThreadAllocations() {
    return g_otherAllocs.load();
}

} // namespace alloccount
