#pragma once
// Portable large buffer with Linux Transparent Huge Pages (MADV_HUGEPAGE) for >= 2 MiB allocations,
// avoiding thousands of 4 KiB minor page faults on cold CLI runs without requiring env vars.
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>
#include <vector>

#ifdef __linux__
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace pyr53 {

// std::allocator that default-initializes instead of value-initializing: vector<T, DefaultInitAlloc<T>>::resize(n)
// leaves trivial T (int16_t, uint8_t, ...) uninitialized, i.e. no zero-fill pass over scratch buffers the codec
// overwrites anyway. C++17 (allocator_traits picks up construct()); construct(p, args...) still forwards.
template <typename T, typename A = std::allocator<T>>
class DefaultInitAlloc : public A {
    using Traits = std::allocator_traits<A>;
public:
    template <typename U> struct rebind {
        using other = DefaultInitAlloc<U, typename Traits::template rebind_alloc<U>>;
    };
    using A::A;
    DefaultInitAlloc() = default;
    template <typename U, typename B> DefaultInitAlloc(const DefaultInitAlloc<U, B>& o) noexcept : A(o) {}

    template <typename U>
    void construct(U* p) noexcept(std::is_nothrow_default_constructible<U>::value) {
        ::new (static_cast<void*>(p)) U;
    }
    template <typename U, typename... Args>
    void construct(U* p, Args&&... args) {
        Traits::construct(static_cast<A&>(*this), p, std::forward<Args>(args)...);
    }
};

template <typename T> using UninitVector = std::vector<T, DefaultInitAlloc<T>>;

template <typename T>
class HugeBuf {
public:
    HugeBuf() = default;
    ~HugeBuf() { release(); }
    HugeBuf(const HugeBuf&) = delete;
    HugeBuf& operator=(const HugeBuf&) = delete;

    void resize(size_t n) {
        if (n <= cap_) { sz_ = n; return; }
        release();
        if (n == 0) return;
        const size_t bytes = n * sizeof(T);
#ifdef __linux__
        constexpr size_t kHuge = 2u * 1024u * 1024u;
        if (bytes >= kHuge) {
            const size_t alloc = bytes + kHuge;
            void* raw = mmap(nullptr, alloc, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (raw != MAP_FAILED) {
                const uintptr_t addr = (uintptr_t(raw) + (kHuge - 1u)) & ~uintptr_t(kHuge - 1u);
                const size_t adv_len = ((bytes + kHuge - 1u) & ~(kHuge - 1u));
                const size_t avail = alloc - size_t(addr - uintptr_t(raw));
                madvise(reinterpret_cast<void*>(addr), adv_len <= avail ? adv_len : avail, MADV_HUGEPAGE);
                raw_ = raw;
                raw_len_ = alloc;
                ptr_ = reinterpret_cast<T*>(addr);
                sz_ = cap_ = n;
                return;
            }
        }
#endif
        vec_.resize(n);
        ptr_ = vec_.data();
        sz_ = cap_ = n;
    }

    T* data() { return ptr_; }
    const T* data() const { return ptr_; }
    size_t size() const { return sz_; }
    T& operator[](size_t i) { return ptr_[i]; }
    const T& operator[](size_t i) const { return ptr_[i]; }

private:
    void release() {
#ifdef __linux__
        if (raw_) { munmap(raw_, raw_len_); raw_ = nullptr; raw_len_ = 0; }
#endif
        vec_.clear(); vec_.shrink_to_fit();
        ptr_ = nullptr; sz_ = cap_ = 0;
    }
    void* raw_ = nullptr;
    size_t raw_len_ = 0;
    UninitVector<T> vec_;   // fallback (< 2 MiB, non-Linux, mmap failure): no zero-fill
    T* ptr_ = nullptr;
    size_t sz_ = 0;
    size_t cap_ = 0;
};

#ifdef __linux__
class MmapFile {
public:
    MmapFile() = default;
    ~MmapFile() { close_map(); }
    MmapFile(const MmapFile&) = delete;
    MmapFile& operator=(const MmapFile&) = delete;

    bool open_ro(const char* path) {
        close_map();
        int fd = ::open(path, O_RDONLY);
        if (fd < 0) return false;
        struct stat st;
        if (fstat(fd, &st) != 0 || st.st_size <= 0) { ::close(fd); return false; }
        size_t len = size_t(st.st_size);
        void* p = mmap(nullptr, len, PROT_READ, MAP_PRIVATE, fd, 0);
        ::close(fd);
        if (p == MAP_FAILED) return false;
        madvise(p, len, MADV_SEQUENTIAL);
        data_ = static_cast<const uint8_t*>(p);
        size_ = len;
        return true;
    }

    const uint8_t* data() const { return data_; }
    size_t size() const { return size_; }

private:
    void close_map() {
        if (data_) { munmap(const_cast<uint8_t*>(data_), size_); data_ = nullptr; size_ = 0; }
    }
    const uint8_t* data_ = nullptr;
    size_t size_ = 0;
};
#endif

} // namespace pyr53
