// mem_bench: sequential read throughput from a set of CPUs to the memory of one NUMA node
// (Table 1; scripts/run_memory.sh bandwidth).
//
// Usage: mem_bench --cpus LIST --node N [--mib 4096] [--seconds 1] [--warmup 1] [--rounds 3]
//        mem_bench --build-info
//
// Places MIB MiB on the node as a NumaBuffer (2 MiB chunks bound with mbind, transparent
// huge pages requested) and writes one word of every line from the main thread pinned to
// the first CPU of LIST, so that the readers' socket wrote what they read. Then each round
// pins one reader thread to each CPU of LIST and lets them all read for SECONDS seconds,
// each streaming through its own slice of the buffer, eight bytes per load, starting over at
// the slice's end and going on where it stopped in the round before; a reader finishes its
// 64 KiB batch after the stop request, and a round's GB/s divides the bytes completed by the
// time from the common start to the last reader's return. The first WARMUP rounds are not
// reported.
//
// Prints one line: the access (sequential), node, CPU list and thread count, size, the
// fraction of sampled pages on the node (on_node) and of the buffer in huge pages (thp), the
// GB/s (1e9 bytes per second) read in each round (round_gbps), their median (gbps), and of
// up to 4096 pages sampled from the buffer, the number resident (sampled) and the number of
// those not on the node (misplaced).
// Malformed arguments, including numbers out of range, exit with status 2; a CPU or node
// the machine lacks fails with 1. --build-info prints the build info instead.
#include <sched.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <numeric>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "bench_options.hpp"
#include "bench_round.hpp"
#include "build_info.hpp"
#include "rabitq_cxl/numa_buffer.hpp"

namespace rabitq_cxl::bench {
namespace {

constexpr std::size_t kLine = 64;
constexpr std::size_t kWordsPerCheck = 8192;  // read between a reader's checks of stop

std::atomic<std::uint64_t> g_sink{0};  // keeps the reads from being optimized away

struct MemOptions {
    std::string cpu_list;
    std::vector<int> cpus;
    int node = -1;
    std::size_t mib = 4096;
    std::size_t seconds = 1;
    std::size_t warmup = 1;
    std::size_t rounds = 3;
};

// A whole number of at least `least`.
std::size_t parse_number(const std::string& text, std::size_t least) {
    return static_cast<std::size_t>(parse_integer(
        text, static_cast<long long>(least), std::numeric_limits<long long>::max()
    ));
}

using Setter = std::function<void(MemOptions&, const std::string&)>;

// One entry per option: how its value is parsed into MemOptions.
const std::map<std::string, Setter>& setters() {
    static const std::map<std::string, Setter> kTable{
        {"--cpus",
         [](MemOptions& o, const std::string& v) {
             o.cpu_list = v;
             o.cpus = parse_cpus(v);
         }},
        {"--node",
         [](MemOptions& o, const std::string& v) {
             o.node = static_cast<int>(parse_integer(v, 0, CPU_SETSIZE - 1));
         }},
        {"--mib", [](MemOptions& o, const std::string& v) { o.mib = parse_number(v, 1); }},
        {"--seconds",
         [](MemOptions& o, const std::string& v) { o.seconds = parse_number(v, 1); }},
        {"--warmup",
         [](MemOptions& o, const std::string& v) { o.warmup = parse_number(v, 0); }},
        {"--rounds",
         [](MemOptions& o, const std::string& v) { o.rounds = parse_number(v, 1); }},
    };
    return kTable;
}

MemOptions parse_mem_options(int argc, char** argv) {
    MemOptions options;
    for (int i = 1; i < argc; i += 2) {
        const auto setter = setters().find(argv[i]);
        if (setter == setters().end() || i + 1 == argc) {
            throw UsageError(std::string("unknown option or missing value: ") + argv[i]);
        }
        setter->second(options, argv[i + 1]);
    }
    if (options.cpus.empty() || options.node < 0) {
        throw UsageError("--cpus and --node are required");
    }
    if (options.mib > (~std::size_t{0} >> 21)) {
        throw UsageError("--mib too large");
    }
    if ((options.mib << 20) / options.cpus.size() < kLine) {
        throw UsageError("--mib leaves less than one line per reader");
    }
    return options;
}

std::uint64_t xorshift(std::uint64_t& state) {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return state;
}

// Reads `words` on from `at`, starting over at their end, until stop; returns the bytes
// read.
std::size_t read_slice(
    const std::uint64_t* words,
    std::size_t count,
    std::size_t& at,
    const std::atomic<bool>& stop
) {
    std::uint64_t sum = 0;
    std::size_t bytes = 0;
    while (!stop.load(std::memory_order_relaxed)) {
        const std::size_t end = std::min(at + kWordsPerCheck, count);
        sum = std::accumulate(words + at, words + end, sum);
        bytes += (end - at) * sizeof(std::uint64_t);
        at = end == count ? 0 : end;
    }
    g_sink.fetch_xor(sum, std::memory_order_relaxed);
    return bytes;
}

// The reader of thread t: its own slice of the buffer, from where it stopped in the round
// before, so that no round re-reads, from the caches, what the round before it read.
Reader reader(const MemOptions& options, const NumaBuffer& buffer) {
    const std::size_t threads = options.cpus.size();
    const std::size_t words = buffer.size() / sizeof(std::uint64_t) / threads;
    const auto* base = reinterpret_cast<const std::uint64_t*>(buffer.data());
    auto at = std::make_shared<std::vector<std::size_t>>(threads, 0);
    return [=](std::size_t t, const std::atomic<bool>& stop) {
        return read_slice(base + t * words, words, (*at)[t], stop);
    };
}

// Writes one random word to every line, faulting every page in from the calling thread.
void fill(NumaBuffer& buffer) {
    std::uint64_t state = 0x9E3779B97F4A7C15ULL;
    for (std::size_t offset = 0; offset < buffer.size(); offset += kLine) {
        *reinterpret_cast<std::uint64_t*>(buffer.data() + offset) = xorshift(state);
    }
}

int run(const MemOptions& options) {
    cpu_set_t all;
    if (sched_getaffinity(0, sizeof(all), &all) != 0) {
        throw std::system_error(errno, std::generic_category(), "sched_getaffinity");
    }
    pin_current_thread(options.cpus.front());
    NumaBuffer buffer(options.mib << 20, {options.node}, Pages::kHuge);
    fill(buffer);
    // Free the main thread's CPU for its reader while it only waits.
    if (sched_setaffinity(0, sizeof(all), &all) != 0) {
        throw std::system_error(errno, std::generic_category(), "sched_setaffinity");
    }
    const auto read = reader(options, buffer);
    for (std::size_t r = 0; r < options.warmup; ++r) {
        timed_round(options.cpus, std::chrono::seconds(options.seconds), read);
    }
    std::vector<double> round_gbps;
    round_gbps.reserve(options.rounds);
    for (std::size_t r = 0; r < options.rounds; ++r) {
        round_gbps.push_back(
            timed_round(options.cpus, std::chrono::seconds(options.seconds), read)
        );
    }

    std::string rounds_text;
    for (const double gbps : round_gbps) {
        char text[32];
        std::snprintf(text, sizeof(text), "%s%.2f", rounds_text.empty() ? "" : ",", gbps);
        rounds_text += text;
    }
    const PlacementText placement = placement_text(placement_check(buffer));
    std::printf(
        "mem access=sequential node=%d cpus=%s threads=%zu mib=%zu on_node=%s thp=%s "
        "round_gbps=%s gbps=%.2f sampled=%s misplaced=%s\n",
        options.node,
        options.cpu_list.c_str(),
        options.cpus.size(),
        options.mib,
        placement.on_node.c_str(),
        fraction_text(huge_page_fraction(buffer)).c_str(),
        rounds_text.c_str(),
        median(round_gbps),
        placement.sampled.c_str(),
        placement.misplaced.c_str()
    );
    return 0;
}

}  // namespace
}  // namespace rabitq_cxl::bench

int main(int argc, char** argv) {
    using rabitq_cxl::bench::UsageError;
    if (rabitq_cxl::bench::print_build_info(argc, argv)) {
        return 0;
    }
    try {
        return rabitq_cxl::bench::run(rabitq_cxl::bench::parse_mem_options(argc, argv));
    } catch (const UsageError& error) {
        std::fprintf(
            stderr, "error: %s\nsee the header of mem_bench.cpp for usage\n", error.what()
        );
        return 2;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "error: %s\n", error.what());
        return 1;
    }
}
