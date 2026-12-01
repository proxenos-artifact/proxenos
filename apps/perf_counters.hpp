#pragma once

#include <linux/perf_event.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

namespace rabitq_cxl::bench {

// One raw core-PMU event to count in user mode: --counters NAME=CONFIG[:CONFIG1] with the
// numbers in hexadecimal, as `perf stat -vv -e EVENT` prints them for the event (config1 is
// the offcore response mask of an OCR event).
struct CounterSpec {
    std::string name;
    std::uint64_t config = 0;
    std::uint64_t config1 = 0;
};

// Counts the events on this thread and on every thread created after the counters were
// opened (inherit), which covers the search threads of every round and a RefineService's
// workers. Needs no privilege with kernel.perf_event_paranoid <= 2: the events are the
// process's own, in user mode. Open them on the thread that creates the others.
class PerfCounters {
   public:
    explicit PerfCounters(const std::vector<CounterSpec>& specs) {
        for (const CounterSpec& spec : specs) {
            perf_event_attr attr;
            std::memset(&attr, 0, sizeof(attr));
            attr.type = PERF_TYPE_RAW;
            attr.size = sizeof(attr);
            attr.config = spec.config;
            attr.config1 = spec.config1;
            attr.inherit = 1;
            attr.exclude_kernel = 1;
            attr.exclude_hv = 1;
            const long fd = syscall(SYS_perf_event_open, &attr, 0, -1, -1, 0);
            if (fd < 0) {
                close_all();
                throw std::runtime_error(
                    "cannot count " + spec.name + ": perf_event_open failed"
                );
            }
            fds_.push_back(static_cast<int>(fd));
        }
    }
    PerfCounters(const PerfCounters&) = delete;
    PerfCounters& operator=(const PerfCounters&) = delete;
    ~PerfCounters() { close_all(); }

    // The counts so far, in the order of the specs.
    [[nodiscard]] std::vector<std::uint64_t> read() const {
        std::vector<std::uint64_t> values(fds_.size(), 0);
        for (std::size_t i = 0; i < fds_.size(); ++i) {
            if (::read(fds_[i], &values[i], sizeof(values[i])) !=
                static_cast<ssize_t>(sizeof(values[i]))) {
                throw std::runtime_error("cannot read a counter");
            }
        }
        return values;
    }

   private:
    void close_all() {
        for (const int fd : fds_) {
            close(fd);
        }
        fds_.clear();
    }

    std::vector<int> fds_;
};

}  // namespace rabitq_cxl::bench
