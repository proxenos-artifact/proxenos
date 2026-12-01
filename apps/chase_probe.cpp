// chase_probe: latency of dependent loads from one CPU to the memory of one NUMA node, to
// calibrate a machine before and after a measurement (scripts/measure.sh).
//
// Usage: chase_probe --cpu N --node N [--mib 1024] [--steps 20000000] [--rounds 5]
//        chase_probe --build-info
//
// Pins itself to the CPU and places MIB MiB on the node as a NumaBuffer (2 MiB chunks bound
// with mbind, transparent huge pages requested). Every 64-byte line holds the address of
// the next line of one random cycle through all lines (Sattolo's algorithm), so every load
// depends on the previous one and hardware prefetchers cannot follow. One lap of the cycle
// touches every line and checks that the cycle covers them all; then each round times STEPS
// loads.
//
// Prints one line: the CPU, node and size, the fraction of sampled pages on the node
// (on_node), the nanoseconds per load of each round (round_ns), their median (ns), the
// fraction of the buffer in huge pages (thp), and of up to 4096 pages sampled from the
// buffer, the number resident (sampled) and the number of those not on the node
// (misplaced). Malformed arguments exit with status 2; a CPU or node the machine lacks
// fails with 1. --build-info prints the build info instead.
#include <sched.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <exception>
#include <map>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "bench_options.hpp"
#include "bench_round.hpp"
#include "build_info.hpp"
#include "rabitq_cxl/numa_buffer.hpp"

namespace rabitq_cxl::bench {
namespace {

constexpr std::size_t kLine = 64;
constexpr std::size_t kUnset = ~std::size_t{0};

struct ProbeOptions {
    std::size_t cpu = kUnset;
    std::size_t node = kUnset;
    std::size_t mib = 1024;
    std::size_t steps = 20'000'000;
    std::size_t rounds = 5;
};

std::size_t parse_count(const std::string& option, const std::string& text) {
    std::size_t used = 0;
    std::size_t value = 0;
    if (!text.empty() && std::isdigit(static_cast<unsigned char>(text.front())) != 0) {
        try {
            value = std::stoull(text, &used);
        } catch (const std::exception&) { used = 0; }
    }
    if (used == 0 || used != text.size()) {
        throw UsageError(option + ": invalid number: " + text);
    }
    return value;
}

ProbeOptions parse_probe_options(int argc, char** argv) {
    ProbeOptions options;
    const std::map<std::string, std::size_t*> fields{
        {"--cpu", &options.cpu},
        {"--node", &options.node},
        {"--mib", &options.mib},
        {"--steps", &options.steps},
        {"--rounds", &options.rounds},
    };
    for (int i = 1; i < argc; i += 2) {
        const auto field = fields.find(argv[i]);
        if (field == fields.end() || i + 1 == argc) {
            throw UsageError(std::string("unknown option or missing value: ") + argv[i]);
        }
        *field->second = parse_count(argv[i], argv[i + 1]);
    }
    if (options.cpu >= CPU_SETSIZE || options.node >= CPU_SETSIZE) {
        throw UsageError(
            "--cpu and --node are required, each below " + std::to_string(CPU_SETSIZE)
        );
    }
    if (options.mib == 0 || options.steps == 0 || options.rounds == 0) {
        throw UsageError("--mib, --steps and --rounds must be positive");
    }
    if (options.mib > (kUnset >> 20)) {
        throw UsageError("--mib too large");
    }
    return options;
}

// Makes line i point to line next[i], where next is a random permutation with one cycle.
void link_cycle(char* data, std::size_t lines) {
    std::vector<std::size_t> next(lines);
    for (std::size_t i = 0; i < lines; ++i) {
        next[i] = i;
    }
    std::mt19937_64 rng(1);
    for (std::size_t i = lines - 1; i > 0; --i) {
        std::uniform_int_distribution<std::size_t> pick(0, i - 1);
        std::swap(next[i], next[pick(rng)]);
    }
    for (std::size_t i = 0; i < lines; ++i) {
        const char* target = data + next[i] * kLine;
        std::memcpy(data + i * kLine, &target, sizeof(target));
    }
}

const char* chase(const char* line, std::size_t steps) {
    for (std::size_t s = 0; s < steps; ++s) {
        const char* next = nullptr;
        std::memcpy(&next, line, sizeof(next));
        line = next;
    }
    return line;
}

// The number of loads that lead from start back to start.
std::size_t cycle_length(const char* start, std::size_t limit) {
    const char* line = start;
    std::size_t length = 0;
    do {
        line = chase(line, 1);
        ++length;
    } while (line != start && length <= limit);
    return length;
}

int run(const ProbeOptions& options) {
    pin_current_thread(static_cast<int>(options.cpu));
    const std::size_t bytes = options.mib << 20;
    const std::size_t lines = bytes / kLine;
    NumaBuffer buffer(bytes, {static_cast<int>(options.node)});
    link_cycle(buffer.data(), lines);
    if (cycle_length(buffer.data(), lines) != lines) {
        throw std::logic_error("the cycle does not cover every line");
    }

    const char* line = buffer.data();
    std::vector<double> round_ns;
    for (std::size_t r = 0; r < options.rounds; ++r) {
        const auto begin = Clock::now();
        line = chase(line, options.steps);
        const std::chrono::duration<double, std::nano> elapsed = Clock::now() - begin;
        round_ns.push_back(elapsed.count() / static_cast<double>(options.steps));
    }
    if (line < buffer.data() || line >= buffer.data() + bytes) {
        throw std::logic_error("the chase left the buffer");
    }

    std::string rounds_text;
    for (const double ns : round_ns) {
        char text[32];
        std::snprintf(text, sizeof(text), "%s%.1f", rounds_text.empty() ? "" : ",", ns);
        rounds_text += text;
    }
    const PlacementText placement = placement_text(placement_check(buffer));
    std::printf(
        "probe cpu=%zu node=%zu mib=%zu on_node=%s round_ns=%s ns=%.1f thp=%s sampled=%s "
        "misplaced=%s\n",
        options.cpu,
        options.node,
        options.mib,
        placement.on_node.c_str(),
        rounds_text.c_str(),
        median(round_ns),
        fraction_text(huge_page_fraction(buffer)).c_str(),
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
        return rabitq_cxl::bench::run(rabitq_cxl::bench::parse_probe_options(argc, argv));
    } catch (const UsageError& error) {
        std::fprintf(
            stderr, "error: %s\nsee the header of chase_probe.cpp for usage\n", error.what()
        );
        return 2;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "error: %s\n", error.what());
        return 1;
    }
}
