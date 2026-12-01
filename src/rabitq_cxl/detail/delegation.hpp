#pragma once

#include <atomic>
#include <cstddef>
#include <memory>
#include <thread>
#include <vector>

#include "delegation_channel.hpp"
#include "ivf_data.hpp"
#include "rabitq_cxl/searcher.hpp"

namespace rabitq_cxl {

struct RefineService::Impl {
    // Channels in memory bound to channel_node; -1 leaves them to the process memory
    // policy, which places them where the constructing thread first touches them, and
    // kLocalChannels builds each when a thread connects, on that thread's node.
    Impl(
        const detail::IvfData& index,
        std::size_t max_searchers,
        std::size_t max_window,
        int channel_node = -1,
        WorkerPrefetch prefetch = WorkerPrefetch::kT0,
        bool progressive = false
    );

    Channel* connect();
    void serve(std::size_t worker, std::size_t workers);
    // Builds a channel in `memory`, which holds channel_bytes.
    Channel* build_channel(char* memory) const;

    std::shared_ptr<const NumaBuffer> ex_codes;
    ExIpFunc ip_func;
    std::size_t padded_dim;
    std::size_t ex_bits;
    std::size_t ex_bytes;  // read per request
    std::size_t ex_slot;   // from one point's extended code to the next
    std::size_t max_window;
    // A progressive service: its workers read the index's prefix lines, not its extended
    // codes. The rest is unset otherwise.
    bool progressive;
    std::shared_ptr<const NumaBuffer> prefix_lines;
    std::shared_ptr<const NumaBuffer> low_lines;
    std::size_t line_scatter_bits = 0;  // the lines' order, as the index has it
    std::size_t line_scatter_end = 0;
    std::size_t prefix_bits = 0;
    std::size_t low_bits = 0;
    ExIpFunc prefix_ip = nullptr;
    ExIpFunc low_ip = nullptr;
    WorkerPrefetch prefetch;  // kT0 or kNta: kAuto is resolved
    int channel_node;
    std::size_t channel_bytes;  // one channel, its requests and its results
    NumaBuffer channel_memory;  // every channel, unless channel_node is kLocalChannels
    std::vector<NumaBuffer> local_memory;  // channel i's with kLocalChannels
    // Null until a channel exists (with kLocalChannels, until a thread connects to it).
    std::vector<std::atomic<Channel*>> channels;
    std::atomic<std::size_t> connected{0};
    std::atomic<bool> stop{false};
    std::vector<std::thread> workers;
};

}  // namespace rabitq_cxl
