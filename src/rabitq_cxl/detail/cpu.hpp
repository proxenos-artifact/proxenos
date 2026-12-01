#pragma once

#include <immintrin.h>
#include <pthread.h>
#include <sched.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <system_error>
#include <thread>

namespace rabitq_cxl {

inline constexpr std::size_t kCacheLine = 64;

// Spin-wait hint.
inline void cpu_relax() {
#if defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#else
    std::this_thread::yield();
#endif
}

// Prefetches every cache line of [begin, begin + bytes) with __builtin_prefetch's temporal
// locality: 3 (x86 PREFETCHT0, every cache level) by default, 0 for PREFETCHNTA.
template <int Locality = 3>
inline void prefetch_range(const char* begin, std::size_t bytes) {
    const char* line = begin - reinterpret_cast<std::uintptr_t>(begin) % kCacheLine;
    for (const char* end = begin + bytes; line < end; line += kCacheLine) {
        __builtin_prefetch(line, 0, Locality);
    }
}

// One access to a whole cache line: its 64 bytes copied with a single load where AVX-512
// has one.
inline void copy_line(char* copy, const char* line) {
#if defined(__AVX512F__)
    _mm512_storeu_si512(copy, _mm512_loadu_si512(line));
#else
    std::memcpy(copy, line, kCacheLine);
#endif
}

// `lines` cache lines `stride` bytes apart, each with one access as copy_line does, into
// consecutive lines of `copy`.
inline void copy_lines(
    char* copy, const char* line, std::size_t lines, std::size_t stride = kCacheLine
) {
    for (std::size_t i = 0; i < lines; ++i) {
        copy_line(copy + (i * kCacheLine), line + (i * stride));
    }
}

inline void pin_thread(std::thread& thread, int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    const int error = pthread_setaffinity_np(thread.native_handle(), sizeof(set), &set);
    if (error != 0) {
        throw std::system_error(error, std::generic_category(), "pthread_setaffinity_np");
    }
}

}  // namespace rabitq_cxl
