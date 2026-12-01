// remote_lines: how fast a set of CPUs reads random two-line records from one memory, by how
// each record's lines are requested, for the remote-socket characterization
// (scripts/run_remote_lines.sh, results/remote_lines.csv).
//
// Usage: remote_lines (--node N | --dax PATH) --cpus LIST [--gib 32] [--init-cpu CPU]
//                     [--lines 1|2] [--load-bytes 8|16|32|64] [--issue chain|queue]
//                     [--chains C] [--queue Q] [--prefetch none|nta|t0] [--work-ns W]
//                     [--seconds 2] [--warmup 1] [--rounds 3]
//                     [--counters NAME=CONFIG[:CONFIG1],...]
//        remote_lines --build-info
//
// The memory is GIB GiB of the NUMA node N (anonymous, 2 MiB chunks bound with mbind,
// transparent huge pages requested), into which a thread pinned to INIT-CPU (default: the first
// CPU of LIST) first writes a pseudo-random word to every 8 bytes; or the first GIB GiB of the
// device-DAX file PATH (the expander in devdax mode, which is not a NUMA node), mapped read-only
// and never written: devdax has no allocator and other users may keep data on the device, so
// the records hold whatever it holds (the reads do not depend on the values). A record is 128
// aligned bytes, two 64-byte lines, and the memory holds GIB * 2^30 / 128 of them.
//
// Each round pins one reader thread to each CPU of LIST; they start together and read for
// SECONDS seconds; the first WARMUP rounds are not reported. A reader visits random records
// and reads the first LINES lines of each with loads of LOAD-BYTES bytes in address order
// (64: one AVX-512 load a line), then spins for WORK-NS nanoseconds (rdtsc), the computation
// that a search does between two records. How the reads are issued:
//   chain  The reader follows CHAINS chains of records; a chain's next record is drawn from
//          its own random stream mixed with the words it read, so a chain has one record in
//          flight and the reader CHAINS (no software prefetch; --prefetch must be none).
//   queue  The reader draws records from its random stream, prefetches every line it will
//          read (PREFETCHNTA or PREFETCHT0, or nothing with none) when it admits a record to a
//          FIFO of QUEUE records, and reads the record at the head once the FIFO is full.
//
// Prints one line of key=value pairs per run: the memory, CPUs and threads, the access, the
// records per second of each reported round (round_mrps, millions) and their median (mrps),
// the requested lines per second (lines * mrps, millions) and GB/s (64-byte lines), and for
// chain, the mean time per record of one chain (chain_ns = threads * chains / rate). With
// --counters, every counter's count per record in each round and the median (NAME_per_rec);
// the counters are the process's own core events in user mode (perf_counters.hpp), opened
// before each round's readers and read after they have exited.
// Malformed arguments exit with status 2; failures with 1.
#include <fcntl.h>
#include <immintrin.h>
#include <pthread.h>
#include <sched.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <x86intrin.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "bench_options.hpp"
#include "build_info.hpp"
#include "perf_counters.hpp"

namespace {

using rabitq_cxl::bench::CounterSpec;
using rabitq_cxl::bench::parse_cpus;
using rabitq_cxl::bench::parse_integer;
using rabitq_cxl::bench::PerfCounters;
using rabitq_cxl::bench::UsageError;

constexpr std::size_t kLine = 64;
constexpr std::size_t kRecord = 128;
constexpr std::size_t kChunk = std::size_t{2} << 20;

enum class Issue { kChain, kQueue };
enum class Prefetch { kNone, kNta, kT0 };

struct Options {
    int node = -1;
    std::string dax;
    std::vector<int> cpus;
    std::string cpu_text;
    std::size_t gib = 32;
    int init_cpu = -1;
    std::size_t lines = 2;
    std::size_t load_bytes = 64;
    Issue issue = Issue::kChain;
    std::size_t chains = 1;
    std::size_t queue = 2;
    Prefetch prefetch = Prefetch::kNone;
    std::size_t work_ns = 0;
    double seconds = 2.0;
    std::size_t warmup = 1;
    std::size_t rounds = 3;
    std::vector<CounterSpec> counters;
};

std::vector<std::string> split(const std::string& text, char sep) {
    std::vector<std::string> parts;
    std::size_t begin = 0;
    while (true) {
        const std::size_t end = text.find(sep, begin);
        parts.push_back(text.substr(begin, end - begin));
        if (end == std::string::npos) {
            return parts;
        }
        begin = end + 1;
    }
}

std::vector<CounterSpec> parse_counters(const std::string& text) {
    std::vector<CounterSpec> specs;
    for (const auto& part : split(text, ',')) {
        const std::size_t equals = part.find('=');
        const auto numbers = equals == std::string::npos
                                 ? std::vector<std::string>{}
                                 : split(part.substr(equals + 1), ':');
        if (equals == std::string::npos || equals == 0 || numbers.empty() ||
            numbers.size() > 2) {
            throw UsageError("--counters needs NAME=CONFIG[:CONFIG1] in hexadecimal: " + part);
        }
        CounterSpec spec;
        spec.name = part.substr(0, equals);
        try {
            std::size_t used = 0;
            spec.config = std::stoull(numbers[0], &used, 16);
            if (used != numbers[0].size()) {
                throw UsageError("");
            }
            if (numbers.size() == 2) {
                spec.config1 = std::stoull(numbers[1], &used, 16);
                if (used != numbers[1].size()) {
                    throw UsageError("");
                }
            }
        } catch (const std::exception&) {
            throw UsageError("--counters needs NAME=CONFIG[:CONFIG1] in hexadecimal: " + part);
        }
        specs.push_back(spec);
    }
    return specs;
}

Options parse(int argc, char** argv) {
    Options o;
    for (int i = 1; i < argc; i += 2) {
        const std::string key = argv[i];
        if (i + 1 >= argc) {
            throw UsageError("missing value for " + key);
        }
        const std::string value = argv[i + 1];
        if (key == "--node") {
            o.node = static_cast<int>(parse_integer(value, 0, 63));
        } else if (key == "--dax") {
            o.dax = value;
        } else if (key == "--cpus") {
            o.cpus = parse_cpus(value);
            o.cpu_text = value;
        } else if (key == "--gib") {
            o.gib = static_cast<std::size_t>(parse_integer(value, 1, 120));
        } else if (key == "--init-cpu") {
            o.init_cpu = static_cast<int>(parse_integer(value, 0, CPU_SETSIZE - 1));
        } else if (key == "--lines") {
            o.lines = static_cast<std::size_t>(parse_integer(value, 1, 2));
        } else if (key == "--load-bytes") {
            o.load_bytes = static_cast<std::size_t>(parse_integer(value, 8, 64));
            if (o.load_bytes != 8 && o.load_bytes != 16 && o.load_bytes != 32 &&
                o.load_bytes != 64) {
                throw UsageError("--load-bytes is 8, 16, 32 or 64");
            }
        } else if (key == "--issue") {
            if (value == "chain") {
                o.issue = Issue::kChain;
            } else if (value == "queue") {
                o.issue = Issue::kQueue;
            } else {
                throw UsageError("--issue is chain or queue");
            }
        } else if (key == "--chains") {
            o.chains = static_cast<std::size_t>(parse_integer(value, 1, 64));
        } else if (key == "--queue") {
            o.queue = static_cast<std::size_t>(parse_integer(value, 1, 64));
        } else if (key == "--prefetch") {
            if (value == "none") {
                o.prefetch = Prefetch::kNone;
            } else if (value == "nta") {
                o.prefetch = Prefetch::kNta;
            } else if (value == "t0") {
                o.prefetch = Prefetch::kT0;
            } else {
                throw UsageError("--prefetch is none, nta or t0");
            }
        } else if (key == "--work-ns") {
            o.work_ns = static_cast<std::size_t>(parse_integer(value, 0, 1000000));
        } else if (key == "--seconds") {
            o.seconds = static_cast<double>(parse_integer(value, 1, 60));
        } else if (key == "--warmup") {
            o.warmup = static_cast<std::size_t>(parse_integer(value, 0, 10));
        } else if (key == "--rounds") {
            o.rounds = static_cast<std::size_t>(parse_integer(value, 1, 20));
        } else if (key == "--counters") {
            o.counters = parse_counters(value);
        } else {
            throw UsageError("unknown option " + key);
        }
    }
    if ((o.node < 0) == o.dax.empty()) {
        throw UsageError("give exactly one of --node and --dax");
    }
    if (o.cpus.empty()) {
        throw UsageError("--cpus is required");
    }
    if (o.issue == Issue::kChain && o.prefetch != Prefetch::kNone) {
        throw UsageError("--issue chain takes no software prefetch");
    }
    if (o.init_cpu < 0) {
        o.init_cpu = o.cpus.front();
    }
    return o;
}

void pin(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    if (pthread_setaffinity_np(pthread_self(), sizeof(set), &set) != 0) {
        throw std::runtime_error("cannot pin to CPU " + std::to_string(cpu));
    }
}

// The memory: GIB GiB of a node or of a device-DAX file.
struct Memory {
    char* base = nullptr;
    std::size_t bytes = 0;
    int fd = -1;

    explicit Memory(const Options& o) : bytes(o.gib << 30) {
        if (!o.dax.empty()) {
            fd = open(o.dax.c_str(), O_RDONLY);
            if (fd < 0) {
                throw std::runtime_error("cannot open " + o.dax + ": " + std::strerror(errno));
            }
            void* p = mmap(nullptr, bytes, PROT_READ, MAP_SHARED, fd, 0);
            if (p == MAP_FAILED) {
                throw std::runtime_error("cannot map " + o.dax + ": " + std::strerror(errno));
            }
            base = static_cast<char*>(p);
            return;
        }
        void* p = mmap(nullptr, bytes + kChunk, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (p == MAP_FAILED) {
            throw std::runtime_error(std::string("cannot map memory: ") + std::strerror(errno));
        }
        const auto aligned = (reinterpret_cast<std::uintptr_t>(p) + kChunk - 1) & ~(kChunk - 1);
        base = reinterpret_cast<char*>(aligned);
        madvise(base, bytes, MADV_HUGEPAGE);
        unsigned long mask[16] = {};
        mask[o.node / 64] = 1UL << (o.node % 64);
        constexpr int kMpolBind = 2;  // MPOL_BIND, as the repository's NumaBuffer calls mbind
        if (syscall(SYS_mbind, base, bytes, kMpolBind, mask, 1024UL, 0U) != 0) {
            throw std::runtime_error(std::string("mbind failed: ") + std::strerror(errno));
        }
    }
    Memory(const Memory&) = delete;
    Memory& operator=(const Memory&) = delete;
};

inline std::uint64_t xorshift(std::uint64_t& s) {
    s ^= s << 13;
    s ^= s >> 7;
    s ^= s << 17;
    return s;
}

// Writes a pseudo-random word to every 8 bytes, from a thread pinned to CPU.
void initialize(const Memory& m, int cpu) {
    std::thread writer([&] {
        pin(cpu);
        auto* words = reinterpret_cast<std::uint64_t*>(m.base);
        std::uint64_t s = 0x9E3779B97F4A7C15ULL;
        for (std::size_t i = 0; i < m.bytes / 8; ++i) {
            words[i] = xorshift(s);
        }
    });
    writer.join();
}

// Reads the first LINES lines of the record at P with LOAD-BYTES loads; returns a word that
// depends on every load.
template <std::size_t kLoad>
inline std::uint64_t read_record(const char* p, std::size_t lines) {
    if constexpr (kLoad == 64) {
        __m512i acc = _mm512_load_si512(reinterpret_cast<const void*>(p));
        if (lines == 2) {
            acc = _mm512_xor_si512(acc, _mm512_load_si512(reinterpret_cast<const void*>(p + kLine)));
        }
        return static_cast<std::uint64_t>(_mm_cvtsi128_si64(_mm512_castsi512_si128(acc)));
    } else if constexpr (kLoad == 32) {
        __m256i acc = _mm256_setzero_si256();
        for (std::size_t off = 0; off < lines * kLine; off += 32) {
            acc = _mm256_xor_si256(acc, _mm256_load_si256(reinterpret_cast<const __m256i*>(p + off)));
        }
        return static_cast<std::uint64_t>(_mm_cvtsi128_si64(_mm256_castsi256_si128(acc)));
    } else if constexpr (kLoad == 16) {
        __m128i acc = _mm_setzero_si128();
        for (std::size_t off = 0; off < lines * kLine; off += 16) {
            acc = _mm_xor_si128(acc, _mm_load_si128(reinterpret_cast<const __m128i*>(p + off)));
        }
        return static_cast<std::uint64_t>(_mm_cvtsi128_si64(acc));
    } else {
        std::uint64_t acc = 0;
        for (std::size_t off = 0; off < lines * kLine; off += 8) {
            acc ^= __atomic_load_n(reinterpret_cast<const std::uint64_t*>(p + off), __ATOMIC_RELAXED);
        }
        return acc;
    }
}

inline void spin(std::uint64_t cycles) {
    if (cycles == 0) {
        return;
    }
    const std::uint64_t start = __rdtsc();
    while (__rdtsc() - start < cycles) {
    }
}

inline void prefetch_record(const char* p, std::size_t lines, Prefetch kind) {
    for (std::size_t l = 0; l < lines; ++l) {
        if (kind == Prefetch::kNta) {
            _mm_prefetch(p + l * kLine, _MM_HINT_NTA);
        } else if (kind == Prefetch::kT0) {
            _mm_prefetch(p + l * kLine, _MM_HINT_T0);
        }
    }
}

struct Reader {
    std::uint64_t records = 0;
    std::uint64_t sink = 0;
};

template <std::size_t kLoad>
void read_loop(const Options& o, const Memory& m, std::size_t id, std::uint64_t work_cycles,
               const std::atomic<bool>& go, const std::atomic<bool>& stop, Reader& out) {
    const std::size_t records = m.bytes / kRecord;
    std::uint64_t seed = 0xD1B54A32D192ED03ULL * (id + 1) + 0x632BE59BD9B4E019ULL;
    std::uint64_t sink = 0;
    std::uint64_t done = 0;
    while (!go.load(std::memory_order_acquire)) {
    }
    if (o.issue == Issue::kChain) {
        std::vector<std::uint64_t> state(o.chains), index(o.chains);
        for (std::size_t c = 0; c < o.chains; ++c) {
            state[c] = seed + 0x9E3779B97F4A7C15ULL * (c + 1);
            index[c] = xorshift(state[c]) % records;
        }
        while (!stop.load(std::memory_order_relaxed)) {
            for (std::size_t c = 0; c < o.chains; ++c) {
                const std::uint64_t word = read_record<kLoad>(m.base + index[c] * kRecord, o.lines);
                // the next record depends on the word read, so a chain has one record in flight
                state[c] ^= word & 1;
                index[c] = xorshift(state[c]) % records;
            }
            done += o.chains;
            spin(work_cycles * o.chains);
        }
    } else {
        std::vector<std::uint64_t> fifo(o.queue);
        std::size_t head = 0;
        for (std::size_t q = 0; q < o.queue; ++q) {
            fifo[q] = xorshift(seed) % records;
            prefetch_record(m.base + fifo[q] * kRecord, o.lines, o.prefetch);
        }
        while (!stop.load(std::memory_order_relaxed)) {
            sink ^= read_record<kLoad>(m.base + fifo[head] * kRecord, o.lines);
            ++done;
            fifo[head] = xorshift(seed) % records;
            prefetch_record(m.base + fifo[head] * kRecord, o.lines, o.prefetch);
            head = head + 1 == o.queue ? 0 : head + 1;
            spin(work_cycles);
        }
    }
    out.records = done;
    out.sink = sink;
}

double tsc_ghz() {
    const auto t0 = std::chrono::steady_clock::now();
    const std::uint64_t c0 = __rdtsc();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    const std::uint64_t c1 = __rdtsc();
    const auto t1 = std::chrono::steady_clock::now();
    return static_cast<double>(c1 - c0) / std::chrono::duration<double, std::nano>(t1 - t0).count();
}

struct Round {
    double mrps = 0;
    std::vector<double> per_record;
};

Round run_round(const Options& o, const Memory& m, std::uint64_t work_cycles) {
    std::atomic<bool> go{false};
    std::atomic<bool> stop{false};
    std::atomic<std::size_t> ready{0};
    std::vector<Reader> readers(o.cpus.size());
    std::vector<std::thread> threads;
    std::vector<std::uint64_t> before;
    std::unique_ptr<PerfCounters> counters;
    if (!o.counters.empty()) {
        counters = std::make_unique<PerfCounters>(o.counters);
        before = counters->read();
    }
    for (std::size_t t = 0; t < o.cpus.size(); ++t) {
        threads.emplace_back([&, t] {
            pin(o.cpus[t]);
            ready.fetch_add(1);
            switch (o.load_bytes) {
                case 8:
                    read_loop<8>(o, m, t, work_cycles, go, stop, readers[t]);
                    break;
                case 16:
                    read_loop<16>(o, m, t, work_cycles, go, stop, readers[t]);
                    break;
                case 32:
                    read_loop<32>(o, m, t, work_cycles, go, stop, readers[t]);
                    break;
                default:
                    read_loop<64>(o, m, t, work_cycles, go, stop, readers[t]);
                    break;
            }
        });
    }
    while (ready.load() < o.cpus.size()) {
    }
    const auto start = std::chrono::steady_clock::now();
    go.store(true, std::memory_order_release);
    std::this_thread::sleep_for(std::chrono::duration<double>(o.seconds));
    stop.store(true);
    for (auto& thread : threads) {
        thread.join();
    }
    const double secs =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    std::uint64_t total = 0;
    for (const Reader& r : readers) {
        total += r.records;
    }
    Round round;
    round.mrps = static_cast<double>(total) / secs / 1e6;
    if (counters) {
        const auto after = counters->read();
        for (std::size_t i = 0; i < after.size(); ++i) {
            round.per_record.push_back(static_cast<double>(after[i] - before[i]) /
                                       static_cast<double>(std::max<std::uint64_t>(total, 1)));
        }
    }
    return round;
}

double median(std::vector<double> v) {
    std::sort(v.begin(), v.end());
    const std::size_t n = v.size();
    return n % 2 == 1 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2;
}

std::string join(const std::vector<double>& values, const char* format) {
    std::string out;
    char buffer[64];
    for (std::size_t i = 0; i < values.size(); ++i) {
        std::snprintf(buffer, sizeof(buffer), format, values[i]);
        out += (i == 0 ? "" : ",") + std::string(buffer);
    }
    return out;
}

const char* name(Prefetch p) {
    return p == Prefetch::kNta ? "nta" : p == Prefetch::kT0 ? "t0" : "none";
}

}  // namespace

int main(int argc, char** argv) {
    if (rabitq_cxl::bench::print_build_info(argc, argv)) {
        return 0;
    }
    Options o;
    try {
        o = parse(argc, argv);
    } catch (const UsageError& e) {
        std::fprintf(stderr, "remote_lines: %s\n", e.what());
        return 2;
    }
    try {
        Memory memory(o);
        if (o.dax.empty()) {
            initialize(memory, o.init_cpu);
        }
        const double ghz = tsc_ghz();
        const auto work_cycles = static_cast<std::uint64_t>(static_cast<double>(o.work_ns) * ghz);
        std::vector<double> mrps;
        std::vector<std::vector<double>> per_record(o.counters.size());
        for (std::size_t r = 0; r < o.warmup + o.rounds; ++r) {
            const Round round = run_round(o, memory, work_cycles);
            if (r < o.warmup) {
                continue;
            }
            mrps.push_back(round.mrps);
            for (std::size_t i = 0; i < round.per_record.size(); ++i) {
                per_record[i].push_back(round.per_record[i]);
            }
        }
        const double rate = median(mrps);
        std::printf(
            "memory=%s cpus=%s threads=%zu gib=%zu init_cpu=%d lines=%zu load_bytes=%zu "
            "issue=%s chains=%zu queue=%zu prefetch=%s work_ns=%zu tsc_ghz=%.3f seconds=%.0f "
            "round_mrps=%s mrps=%.4f req_mlines=%.4f req_gbps=%.3f",
            o.dax.empty() ? ("node" + std::to_string(o.node)).c_str() : o.dax.c_str(),
            o.cpu_text.c_str(), o.cpus.size(), o.gib, o.dax.empty() ? o.init_cpu : -1, o.lines, o.load_bytes,
            o.issue == Issue::kChain ? "chain" : "queue", o.issue == Issue::kChain ? o.chains : 0,
            o.issue == Issue::kQueue ? o.queue : 0, name(o.prefetch), o.work_ns, ghz, o.seconds,
            join(mrps, "%.4f").c_str(), rate, rate * static_cast<double>(o.lines),
            rate * static_cast<double>(o.lines) * kLine / 1e3
        );
        if (o.issue == Issue::kChain) {
            std::printf(" chain_ns=%.1f",
                        static_cast<double>(o.cpus.size() * o.chains) / (rate * 1e6) * 1e9);
        }
        for (std::size_t i = 0; i < o.counters.size(); ++i) {
            std::printf(" %s_round_per_rec=%s %s_per_rec=%.4f", o.counters[i].name.c_str(),
                        join(per_record[i], "%.4f").c_str(), o.counters[i].name.c_str(),
                        median(per_record[i]));
        }
        std::printf("\n");
    } catch (const std::exception& e) {
        std::fprintf(stderr, "remote_lines: %s\n", e.what());
        return 1;
    }
    return 0;
}
