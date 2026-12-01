#pragma once
// Portable aligned large-memory allocator with zero user-space memset:
//   - Linux:   mmap + 2 MiB alignment + madvise(MADV_HUGEPAGE) for >= 2 MiB
//   - macOS:   mmap(MAP_ANON) (lazy demand-zero, no memset)
//   - Windows: VirtualAlloc(MEM_COMMIT | MEM_RESERVE) (lazy demand-zero, no memset)
//   - Other:   C++17 aligned operator new (64-byte aligned, uninitialized)
#include <cstddef>
#include <cstdint>
#include <new>

#if defined(__linux__) || defined(__APPLE__)
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#elif defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace pyr53 {

class RawArena {
public:
    RawArena() = default;
    ~RawArena() { release(); }
    RawArena(const RawArena&) = delete;
    RawArena& operator=(const RawArena&) = delete;

    uint8_t* reserve(size_t bytes) {
        if (bytes <= cap_) return base_;
        release();
        if (bytes == 0) return nullptr;

#if defined(__linux__) || defined(__APPLE__)
        constexpr size_t kHuge = 2u * 1024u * 1024u;
        const bool use_huge_align = bytes >= kHuge;
        const size_t alloc = use_huge_align ? (bytes + kHuge) : ((bytes + 4095u) & ~size_t(4095u));
        void* raw = mmap(nullptr, alloc, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (raw != MAP_FAILED) {
            uintptr_t addr = uintptr_t(raw);
            if (use_huge_align) {
                addr = (addr + (kHuge - 1u)) & ~uintptr_t(kHuge - 1u);
#ifdef __linux__
                const size_t adv_len = (bytes + kHuge - 1u) & ~size_t(kHuge - 1u);
                const size_t avail = alloc - size_t(addr - uintptr_t(raw));
                madvise(reinterpret_cast<void*>(addr), adv_len <= avail ? adv_len : avail, MADV_HUGEPAGE);
#endif
            }
            raw_ = raw;
            raw_len_ = alloc;
            base_ = reinterpret_cast<uint8_t*>(addr);
            cap_ = bytes;
            kind_ = Kind::Mmap;
            return base_;
        }
#elif defined(_WIN32)
        void* raw = VirtualAlloc(nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (raw) {
            raw_ = raw;
            raw_len_ = bytes;
            base_ = static_cast<uint8_t*>(raw);
            cap_ = bytes;
            kind_ = Kind::WinVirtual;
            return base_;
        }
#endif
        const size_t aligned_bytes = (bytes + 63u) & ~size_t(63u);
        raw_ = ::operator new(aligned_bytes, std::align_val_t(64));
        raw_len_ = aligned_bytes;
        base_ = static_cast<uint8_t*>(raw_);
        cap_ = aligned_bytes;
        kind_ = Kind::CppAligned;
        return base_;
    }

    uint8_t* data() { return base_; }
    size_t capacity() const { return cap_; }

    void release() noexcept {
        if (!raw_) return;
        if (kind_ == Kind::Mmap) {
#if defined(__linux__) || defined(__APPLE__)
            munmap(raw_, raw_len_);
#endif
        } else if (kind_ == Kind::WinVirtual) {
#if defined(_WIN32)
            VirtualFree(raw_, 0, MEM_RELEASE);
#endif
        } else if (kind_ == Kind::CppAligned) {
            ::operator delete(raw_, std::align_val_t(64));
        }
        raw_ = nullptr;
        raw_len_ = 0;
        base_ = nullptr;
        cap_ = 0;
        kind_ = Kind::None;
    }

private:
    enum class Kind { None, Mmap, WinVirtual, CppAligned };

    void* raw_ = nullptr;
    size_t raw_len_ = 0;
    uint8_t* base_ = nullptr;
    size_t cap_ = 0;
    Kind kind_ = Kind::None;
};

template <typename T>
class HugeBuf {
public:
    HugeBuf() = default;
    HugeBuf(const HugeBuf&) = delete;
    HugeBuf& operator=(const HugeBuf&) = delete;

    void resize(size_t n) {
        ptr_ = reinterpret_cast<T*>(arena_.reserve(n * sizeof(T)));
        sz_ = n;
    }

    T* data() { return ptr_; }
    const T* data() const { return ptr_; }
    size_t size() const { return sz_; }
    T& operator[](size_t i) { return ptr_[i]; }
    const T& operator[](size_t i) const { return ptr_[i]; }

private:
    RawArena arena_;
    T* ptr_ = nullptr;
    size_t sz_ = 0;
};

#if defined(__linux__) || defined(__APPLE__)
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
        if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0) { ::close(fd); return false; }
        size_t len = size_t(st.st_size);
        void* p = mmap(nullptr, len, PROT_READ, MAP_PRIVATE, fd, 0);
        ::close(fd);
        if (p == MAP_FAILED) return false;
#ifdef __linux__
        madvise(p, len, MADV_SEQUENTIAL);
#endif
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
