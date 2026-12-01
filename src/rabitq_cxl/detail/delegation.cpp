#include "delegation.hpp"

#include <sys/syscall.h>
#include <unistd.h>

#include <cerrno>
#include <new>
#include <stdexcept>
#include <string>
#include <system_error>
#include <type_traits>

#include "cpu.hpp"
#include "delegation_worker.hpp"
#include "ring.hpp"

namespace rabitq_cxl {
namespace {

static_assert(std::is_trivially_destructible_v<Channel>);
static_assert(std::is_trivially_destructible_v<std::atomic<std::uint64_t>>);

// Bytes rounded up to whole pairs of cache lines, which the hardware prefetches together:
// parts written by different threads never share a pair.
constexpr std::size_t kLinePair = 2 * kCacheLine;

std::size_t whole_pairs(std::size_t bytes) {
    return (bytes + kLinePair - 1) / kLinePair * kLinePair;
}

}  // namespace

// A channel takes whole pairs of cache lines: the Channel, then its requests, then its
// results.
RefineService::Impl::Impl(
    const detail::IvfData& index,
    std::size_t max_searchers,
    std::size_t max_window,
    int channel_node,
    WorkerPrefetch prefetch,
    bool progressive
)
    : ex_codes(index.ex_codes)
    , ip_func(index.ip_func)
    , padded_dim(index.padded_dim)
    , ex_bits(index.ex_bits)
    , ex_bytes(index.ex_bytes)
    , ex_slot(index.ex_slot)
    , max_window(max_window)
    , progressive(progressive)
    // kAuto: a prefix line is one line of its own, like a code in a one-pair slot.
    , prefetch(
          prefetch != WorkerPrefetch::kAuto                ? prefetch
          : progressive || index.ex_slot == kLinePairBytes ? WorkerPrefetch::kNta
                                                           : WorkerPrefetch::kT0
      )
    , channel_node(channel_node)
    , channel_bytes(
          whole_pairs(sizeof(Channel)) +
          whole_pairs(ring_capacity(max_window) * sizeof(Request)) +
          whole_pairs(ring_capacity(max_window) * sizeof(std::uint64_t))
      )
    , channels(max_searchers) {
    if (!ex_codes) {
        throw std::invalid_argument("RefineService requires original extended codes");
    }
    if (max_window > kMaxRefineWindow) {
        throw std::invalid_argument("RefineService: max_window exceeds kMaxRefineWindow");
    }
    if (progressive) {
        if (index.xy_factors) {
            throw std::invalid_argument(
                "RefineService: x+y records require searcher refinement"
            );
        }
        if (index.prefix_bits == 0) {
            throw std::invalid_argument(
                "RefineService: a progressive service needs an index with prefix lines"
            );
        }
        if (index.first_lines != 1 || index.low_line_count != 1 ||
            index.low_slot_bytes != kCacheLine) {
            throw std::invalid_argument(
                "RefineService: a progressive service reads one line per part"
            );
        }
        prefix_lines = index.prefix_lines;
        low_lines = index.low_lines;
        line_scatter_bits = index.line_scatter_bits;
        line_scatter_end = index.line_scatter_end;
        prefix_bits = index.prefix_bits;
        low_bits = index.low_bits;
        prefix_ip = index.prefix_ip;
        low_ip = index.low_ip;
    }
    if (channel_node == kLocalChannels) {
        local_memory.resize(max_searchers);
        return;
    }
    channel_memory = NumaBuffer(max_searchers * channel_bytes, {channel_node});
    for (std::size_t i = 0; i < max_searchers; ++i) {
        channels[i].store(
            build_channel(channel_memory.data() + i * channel_bytes),
            std::memory_order_relaxed
        );
    }
}

Channel* RefineService::Impl::build_channel(char* memory) const {
    const std::size_t capacity = ring_capacity(max_window);
    const std::size_t head = whole_pairs(sizeof(Channel));
    auto* requests = reinterpret_cast<Request*>(memory + head);
    auto* results = reinterpret_cast<std::atomic<std::uint64_t>*>(
        memory + head + whole_pairs(capacity * sizeof(Request))
    );
    for (std::size_t j = 0; j < capacity; ++j) {
        new (requests + j) Request{};
        new (results + j) std::atomic<std::uint64_t>(0);
    }
    return new (memory) Channel(requests, results, capacity);
}

// Hands out the next unused channel, for good: the workers number each channel's requests
// from the service's start, so a channel cannot pass to a new Searcher, whose requests
// would start again from 0.
Channel* RefineService::Impl::connect() {
    const std::size_t slot = connected.fetch_add(1);
    if (slot >= channels.size()) {
        throw std::runtime_error(
            "RefineService: more Searchers than max_searchers (" +
            std::to_string(channels.size()) +
            ") over the service's life; a destroyed Searcher's channel is not reused"
        );
    }
    if (channel_node == kLocalChannels) {
        // On the connecting thread's node, in base pages: a channel is about 1 KiB. Each
        // sits at its slot's offset in a buffer of its own, as in the shared buffer: at the
        // start of 2 MiB-aligned buffers, every channel's fields would fall in the same
        // cache sets.
        unsigned cpu = 0;
        unsigned node = 0;
        if (syscall(SYS_getcpu, &cpu, &node, nullptr) != 0) {
            throw std::system_error(errno, std::generic_category(), "getcpu");
        }
        local_memory[slot] =
            NumaBuffer((slot + 1) * channel_bytes, {static_cast<int>(node)}, Pages::kSmall);
        channels[slot].store(
            build_channel(local_memory[slot].data() + slot * channel_bytes),
            std::memory_order_release
        );
    }
    return channels[slot].load(std::memory_order_relaxed);
}

void RefineService::Impl::serve(std::size_t worker, std::size_t workers) {
    Worker(*this, worker, workers).run();
}

RefineService::RefineService(
    const TieredIvf& index,
    const std::vector<int>& cpus,
    std::size_t max_searchers,
    std::size_t max_window,
    int channel_node,
    WorkerPrefetch prefetch,
    bool progressive
)
    : impl_(std::make_unique<Impl>(
          index.data(), max_searchers, max_window, channel_node, prefetch, progressive
      )) {
    if (cpus.empty()) {
        throw std::invalid_argument("RefineService needs at least one CPU");
    }
    try {
        for (std::size_t w = 0; w < cpus.size(); ++w) {
            impl_->workers.emplace_back([this, w, count = cpus.size()] {
                impl_->serve(w, count);
            });
            pin_thread(impl_->workers.back(), cpus[w]);
        }
    } catch (...) {
        impl_->stop.store(true);
        for (auto& worker : impl_->workers) {
            worker.join();
        }
        throw;
    }
}

RefineService::~RefineService() {
    impl_->stop.store(true);
    for (auto& worker : impl_->workers) {
        worker.join();
    }
}

}  // namespace rabitq_cxl
