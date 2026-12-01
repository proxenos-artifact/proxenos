// Checks NumaBuffer's placement: chunk i of 2 MiB on nodes[i % nodes.size()], read back
// page by page with move_pages, and placement_check's and node_fraction's summary of it,
// also after pages were moved off their node; the sampling plan of placement_check for
// buffers of up to 1 TiB, without allocating them; huge_page_fraction against the
// process's own count of huge pages, and none in a buffer of small pages; and that only
// non-const access writes a buffer. A machine with one NUMA node, where no page moves, or
// without THP in madvise mode reports the check it cannot run as not run (not_run.hpp).
#include "rabitq_cxl/numa_buffer.hpp"

#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <set>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "catch2/catch.hpp"
#include "not_run.hpp"

namespace {

using rabitq_cxl::kChunkBytes;

constexpr int kMpolMfMove = 2;  // MPOL_MF_MOVE in <linux/mempolicy.h>
constexpr std::size_t kGiB = std::size_t{1} << 30;
constexpr std::size_t kPlanPage = 4096;  // the page size of most sampling plans checked
constexpr std::size_t kMaxSamples = rabitq_cxl::kMaxPlacementSamples;

// Const access cannot write a buffer, such as an index's after loading; filling one takes
// non-const access.
static_assert(std::is_same_v<
              decltype(std::declval<const rabitq_cxl::NumaBuffer&>().data()),
              const char*>);
static_assert(std::is_same_v<
              decltype(std::declval<rabitq_cxl::NumaBuffer&>().data()),
              char*>);

bool node_exists(int node) {
    const std::string path = "/sys/devices/system/node/node" + std::to_string(node);
    return access(path.c_str(), F_OK) == 0;
}

// The highest NUMA node.
int last_node() {
    int node = 0;
    while (node_exists(node + 1)) {
        ++node;
    }
    return node;
}

std::size_t page_bytes() { return static_cast<std::size_t>(sysconf(_SC_PAGESIZE)); }

// The node of the page at `address`, or a negative errno.
int node_of(char* address) {
    void* page = address;
    int status = -1;
    if (syscall(SYS_move_pages, 0, 1, &page, nullptr, &status, 0) != 0) {
        return -1;
    }
    return status;
}

std::string describe(const std::vector<int>& nodes) {
    std::string text = "nodes";
    for (const int node : nodes) {
        text += " " + std::to_string(node);
    }
    return text;
}

// The pages of a buffer of `bytes` bytes at each position of `nodes` in chunks bound to a
// node, counted chunk by chunk.
std::vector<std::size_t> bound_pages(
    std::size_t bytes, const std::vector<int>& nodes, std::size_t page
) {
    const std::size_t pages = (bytes + page - 1) / page;
    const std::size_t chunk_pages = kChunkBytes / page;
    std::vector<std::size_t> counts(nodes.size(), 0);
    for (std::size_t chunk = 0; chunk * chunk_pages < pages; ++chunk) {
        if (nodes[chunk % nodes.size()] >= 0) {
            counts[chunk % nodes.size()] +=
                std::min(chunk_pages, pages - chunk * chunk_pages);
        }
    }
    return counts;
}

std::size_t sum(const std::vector<std::size_t>& values) {
    std::size_t total = 0;
    for (const std::size_t value : values) {
        total += value;
    }
    return total;
}

// For each position of `nodes`, the samples of `plan` there, as the numbers of their pages
// among the position's pages, chunk by chunk; empty if a sample lies outside the buffer,
// off a page boundary, out of order or in a chunk bound to no node.
std::vector<std::vector<std::size_t>> samples_by_position(
    const std::vector<std::size_t>& plan,
    std::size_t bytes,
    const std::vector<int>& nodes,
    std::size_t page
) {
    std::vector<std::vector<std::size_t>> own(nodes.size());
    for (std::size_t s = 0; s < plan.size(); ++s) {
        const std::size_t chunk = plan[s] / kChunkBytes;
        const std::size_t p = chunk % nodes.size();
        if (plan[s] % page != 0 || plan[s] >= bytes || nodes[p] < 0 ||
            (s > 0 && plan[s - 1] >= plan[s])) {
            return {};
        }
        own[p].push_back(
            chunk / nodes.size() * (kChunkBytes / page) + plan[s] % kChunkBytes / page
        );
    }
    return own;
}

// Whether the n samples `own` of a position's `pages` pages lie one in each of n equal
// strata, in order.
bool stratified(const std::vector<std::size_t>& own, std::size_t pages) {
    const std::size_t n = own.size();
    for (std::size_t i = 0; i < n; ++i) {
        if (own[i] < i * pages / n || own[i] >= (i + 1) * pages / n) {
            return false;
        }
    }
    return true;
}

// placement_sample_offsets for a buffer that is never allocated: ascending page offsets
// inside the buffer and in node-bound chunks, min(max_samples, bound pages) of them, so the
// whole buffer when it fits; every position of the node list that has pages is sampled if
// max_samples allows, and a position short of its pages has at most one sample less than
// any other; a position's samples lie one in each of equal strata of its pages.
void check_plan(
    std::size_t bytes,
    const std::vector<int>& nodes,
    std::size_t page,
    std::size_t max_samples
) {
    INFO(describe(nodes) << ", " << bytes << " bytes, " << max_samples << " samples");
    const auto plan = rabitq_cxl::placement_sample_offsets(bytes, nodes, page, max_samples);
    const auto pages = bound_pages(bytes, nodes, page);
    const auto own = samples_by_position(plan, bytes, nodes, page);
    CHECK_FALSE(own.empty());  // ascending pages of node-bound chunks within the buffer
    CHECK(plan.size() == std::min(max_samples, sum(pages)));  // the samples it can take
    const auto positions = static_cast<std::size_t>(std::count_if(
        pages.begin(), pages.end(), [](std::size_t count) { return count > 0; }
    ));
    std::size_t fewest = plan.size();  // samples of a position short of its pages
    std::size_t most = 0;
    for (std::size_t p = 0; p < own.size(); ++p) {
        INFO("position " << p);
        fewest = own[p].size() < pages[p] ? std::min(fewest, own[p].size()) : fewest;
        most = std::max(most, own[p].size());
        CHECK(stratified(own[p], pages[p]));  // sampled in strata
        CHECK((pages[p] == 0 || !own[p].empty() || max_samples < positions));  // sampled
    }
    CHECK(most <= fewest + 1);  // positions share the samples equally
}

// The samples of `plan` in chunks bound to `node`.
std::size_t samples_on(
    const std::vector<std::size_t>& plan, const std::vector<int>& nodes, int node
) {
    return static_cast<std::size_t>(std::count_if(
        plan.begin(),
        plan.end(),
        [&](std::size_t offset) {
            return nodes[offset / kChunkBytes % nodes.size()] == node;
        }
    ));
}

// A touched buffer of five and a half chunks, checked at the first page of every chunk and
// by placement_check, which samples every page of its node-bound chunks.
void check_pattern(const std::vector<int>& nodes) {
    INFO(describe(nodes));
    const std::size_t bytes = 5 * kChunkBytes + kChunkBytes / 2;
    rabitq_cxl::NumaBuffer buffer(bytes, nodes);
    std::memset(buffer.data(), 1, buffer.size());
    for (std::size_t chunk = 0; chunk * kChunkBytes < bytes; ++chunk) {
        INFO("chunk " << chunk);
        const int node = nodes[chunk % nodes.size()];
        CHECK((node < 0 || node_of(buffer.data() + chunk * kChunkBytes) == node));
    }
    CHECK(rabitq_cxl::node_fraction(buffer) == 1.0);
    const auto placement = rabitq_cxl::placement_check(buffer);
    const std::size_t pages = sum(bound_pages(bytes, nodes, page_bytes()));
    CHECK(placement.probed == pages);  // every bound page is sampled, none misplaced
    CHECK(placement.sampled == pages);
    CHECK(placement.misplaced == 0);
}

// The first line of `path` that starts with `prefix`, or "".
std::string line_of(const std::string& path, const std::string& prefix) {
    std::ifstream file(path);
    std::string line;
    while (std::getline(file, line)) {
        if (line.rfind(prefix, 0) == 0) {
            return line;
        }
    }
    return "";
}

// The process's bytes in transparent huge pages, from /proc/self/smaps_rollup.
std::size_t huge_bytes_of_process() {
    std::size_t kib = 0;
    const std::string line = line_of("/proc/self/smaps_rollup", "AnonHugePages:");
    return std::sscanf(line.c_str(), "AnonHugePages: %zu kB", &kib) == 1 ? kib << 10 : 0;
}

// Moves the pages of the buffer's first chunk to node `to`, as memory tiering might do;
// returns how many of them are on `to` afterwards.
std::size_t move_first_chunk(rabitq_cxl::NumaBuffer& buffer, int to) {
    const std::size_t page = page_bytes();
    std::vector<void*> pages;
    for (std::size_t offset = 0; offset < kChunkBytes; offset += page) {
        pages.push_back(buffer.data() + offset);
    }
    std::vector<int> targets(pages.size(), to);
    std::vector<int> status(pages.size(), 0);
    // The pages that did move are counted below.
    static_cast<void>(syscall(
        SYS_move_pages,
        0,
        pages.size(),
        pages.data(),
        targets.data(),
        status.data(),
        kMpolMfMove
    ));
    std::size_t moved = 0;
    for (std::size_t offset = 0; offset < kChunkBytes; offset += page) {
        moved += static_cast<std::size_t>(node_of(buffer.data() + offset) == to);
    }
    return moved;
}

}  // namespace

TEST_CASE("the sampling plan samples every position of a periodic node list") {
    // A fixed stride of pages / 4096 took every sample from the chunks at the first
    // position of these lists, here the node-1 chunks.
    check_plan(32 * kGiB, {1, 4, 4, 4}, kPlanPage, kMaxSamples);
    check_plan(1024 * kGiB, {1, 4, 4, 4}, kPlanPage, kMaxSamples);
    check_plan(32 * kGiB, {1, 3}, kPlanPage, kMaxSamples);
    check_plan(64 * kGiB, {1, 4, 4, 4, 4, 4, 4, 4}, kPlanPage, kMaxSamples);
    check_plan(32 * kGiB, {1, 4, 4, 4}, 65536, kMaxSamples);
}

TEST_CASE("the sampling plan of 32 GiB on 1,4,4,4 puts a quarter of it on node 1") {
    const std::vector<int> audit{1, 4, 4, 4};
    const auto plan =
        rabitq_cxl::placement_sample_offsets(32 * kGiB, audit, kPlanPage, kMaxSamples);
    CHECK(samples_on(plan, audit, 1) == kMaxSamples / 4);
    CHECK(samples_on(plan, audit, 4) == kMaxSamples / 4 * 3);
    std::set<std::size_t> places;  // of the samples within their chunks
    for (const std::size_t offset : plan) {
        places.insert(offset % kChunkBytes);
    }
    // The samples vary their page in the chunk.
    CHECK(places.size() > kChunkBytes / kPlanPage / 2);
}

TEST_CASE("the sampling plan handles odd sizes, short chunks and long node lists") {
    // Odd sizes and periods, short chunks, positions with fewer pages than their share and
    // node lists longer than the buffer.
    check_plan(1024 * kGiB + 12345, {1, 4, 4, 4, 4}, kPlanPage, kMaxSamples);
    check_plan(7 * kChunkBytes + 3 * kPlanPage + 1, {0, -1, 2}, kPlanPage, kMaxSamples);
    check_plan(5 * kChunkBytes + kChunkBytes / 2, {0, 1, 1}, kPlanPage, kMaxSamples);
    check_plan(9 * kChunkBytes, {0, 1, 2, 3, 4, 5, 6}, kPlanPage, kMaxSamples);
    check_plan(3 * kChunkBytes, {0, 1, 2, 3, 4, 5, 6, 7}, kPlanPage, kMaxSamples);
    check_plan(1, {0}, kPlanPage, kMaxSamples);
    check_plan(1024 * kGiB, {1, 4, 4, 4}, kPlanPage, 3);
}

TEST_CASE("a buffer left to the memory policy, or empty, has no samples") {
    for (const auto& nodes : std::vector<std::vector<int>>{{-1}, {}, {-1, -1}}) {
        INFO(describe(nodes));
        CHECK(rabitq_cxl::placement_sample_offsets(32 * kGiB, nodes, kPlanPage, kMaxSamples)
                  .empty());
    }
    CHECK(rabitq_cxl::placement_sample_offsets(0, {0}, kPlanPage, kMaxSamples).empty());
}

TEST_CASE("a page size that does not divide 2 MiB is rejected") {
    for (const std::size_t bad_page :
         {std::size_t{0}, std::size_t{3000}, 2 * kChunkBytes}) {
        INFO("page size " << bad_page);
        CHECK_THROWS_AS(
            rabitq_cxl::placement_sample_offsets(kGiB, {0}, bad_page, kMaxSamples),
            std::invalid_argument
        );
    }
}

TEST_CASE("every chunk lies on its node, and placement_check samples every bound page") {
    const int last = last_node();
    check_pattern({0});
    check_pattern({last});
    check_pattern({0, last, last});
    check_pattern({last, -1});
}

// An untouched buffer holds no huge pages. A touched one holds them all only if the kernel
// grants them, but with THP in madvise mode it is the process's only mapping that can hold
// any, so its fraction must account for every huge page the process has. No other buffer
// is alive here: each test case's buffers end with it.
TEST_CASE("huge_page_fraction counts the process's huge pages") {
    const std::size_t bytes = 4 * kChunkBytes;
    rabitq_cxl::NumaBuffer buffer(bytes, {0});
    CHECK(rabitq_cxl::huge_page_fraction(buffer) == 0.0);  // untouched
    std::memset(buffer.data(), 1, buffer.size());
    const auto fraction = rabitq_cxl::huge_page_fraction(buffer);
    REQUIRE(fraction.has_value());
    CHECK(*fraction >= 0.0);
    CHECK(*fraction <= 1.0);
    const std::string mode = line_of("/sys/kernel/mm/transparent_hugepage/enabled", "");
    if (mode.find("[madvise]") == std::string::npos) {
        test_support::not_run(
            "huge_page_fraction against the process: THP not in madvise mode"
        );
        return;
    }
    CHECK(
        *fraction * static_cast<double>(bytes) ==
        static_cast<double>(huge_bytes_of_process())
    );
}

// Advised against huge pages, a touched buffer holds none, whatever the THP mode.
TEST_CASE("a buffer of small pages holds no huge pages") {
    rabitq_cxl::NumaBuffer buffer(4 * kChunkBytes, {0}, rabitq_cxl::Pages::kSmall);
    std::memset(buffer.data(), 1, buffer.size());
    CHECK(rabitq_cxl::huge_page_fraction(buffer) == 0.0);
    CHECK(rabitq_cxl::placement_check(buffer).misplaced == 0);
}

TEST_CASE("an untouched buffer has pages probed but none sampled") {
    const rabitq_cxl::NumaBuffer buffer(2 * kChunkBytes, {0});
    const auto placement = rabitq_cxl::placement_check(buffer);
    CHECK(placement.probed == buffer.size() / page_bytes());
    CHECK(placement.sampled == 0);
    CHECK(placement.misplaced == 0);
    CHECK_FALSE(placement.fraction().has_value());
}

// A buffer on node 0 whose first chunk was then moved to the last node: placement_check
// samples every page and counts each moved one as misplaced.
TEST_CASE("placement_check counts the pages moved off their node as misplaced") {
    const int last = last_node();
    if (last == 0) {
        test_support::not_run("misplaced pages: one NUMA node, no node to move pages to");
        return;
    }
    rabitq_cxl::NumaBuffer buffer(2 * kChunkBytes, {0});
    std::memset(buffer.data(), 1, buffer.size());
    const std::size_t moved = move_first_chunk(buffer, last);
    const auto placement = rabitq_cxl::placement_check(buffer);
    CHECK(placement.sampled == buffer.size() / page_bytes());
    CHECK(placement.misplaced == moved);
    if (moved == 0) {
        test_support::not_run(
            "misplaced pages: no page moved to node " + std::to_string(last)
        );
    }
}

TEST_CASE("an unbound buffer has no node to check, and an empty one no fractions") {
    rabitq_cxl::NumaBuffer unbound(kChunkBytes, {});
    std::memset(unbound.data(), 1, unbound.size());
    CHECK(unbound.nodes() == std::vector<int>{-1});  // an empty node list is {-1}
    CHECK_FALSE(rabitq_cxl::node_fraction(unbound).has_value());
    CHECK(rabitq_cxl::placement_check(unbound).probed == 0);
    CHECK_FALSE(rabitq_cxl::node_fraction(rabitq_cxl::NumaBuffer(0, {0})).has_value());
    CHECK_FALSE(rabitq_cxl::huge_page_fraction(rabitq_cxl::NumaBuffer(0, {0})).has_value());
}
