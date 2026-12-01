// Terminal reports preserve units and counter meanings; redirected reports retain the
// exact result-line contract used by the experiment analysis.
#include "bench_report.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <stdexcept>
#include <string>

#include "catch2/catch.hpp"
#include "synthetic_index.hpp"

namespace {

using namespace rabitq_cxl::bench;

class Output {
   public:
    explicit Output(bool terminal = false) {
        if (terminal) {
            const int fd = posix_openpt(O_RDWR | O_NOCTTY);
            if (fd < 0) {
                throw std::runtime_error("cannot open report test terminal");
            }
            master_.reset(fdopen(fd, "r"));
            if (!master_) {
                close(fd);
                throw std::runtime_error("cannot read report test terminal");
            }
            if (grantpt(fd) != 0 || unlockpt(fd) != 0) {
                throw std::runtime_error("cannot prepare report test terminal");
            }
            const char* name = ptsname(fd);
            file_.reset(name == nullptr ? nullptr : std::fopen(name, "w"));
        } else {
            file_.reset(std::tmpfile());
        }
        if (!file_) {
            throw std::runtime_error("cannot open report test output");
        }
    }

    [[nodiscard]] std::FILE* file() const { return file_.get(); }

    [[nodiscard]] std::string text() {
        auto* reader = file();
        if (master_) {
            // Close the writer before reading so the terminal reaches EOF (EIO on Linux).
            file_.reset();
            reader = master_.get();
        } else {
            std::rewind(reader);
        }
        std::string text;
        char buffer[1024];
        while (const auto count = std::fread(buffer, 1, sizeof(buffer), reader)) {
            text.append(buffer, count);
            if (std::feof(reader) || std::ferror(reader)) {
                break;
            }
        }
        if (master_) {
            // Terminal output processing may expand newlines to CRLF.
            text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
        }
        return text;
    }

   private:
    std::unique_ptr<std::FILE, decltype(&std::fclose)> master_{nullptr, &std::fclose};
    std::unique_ptr<std::FILE, decltype(&std::fclose)> file_{nullptr, &std::fclose};
};

Options options() {
    Options options;
    options.cpu_list = "1-2";
    options.cpus = {1, 2};
    options.delegate_cpus = {33};
    options.modes = {"delegated"};
    options.channel_node = 1;
    options.rounds = 3;
    return options;
}

ArmResult result() {
    ArmResult result;
    result.qps = {30000.0, 31000.0, 29000.0};
    result.latencies = {900.0F, 1000.0F, 1200.0F, 1300.0F};
    result.stats.queries = 10;
    result.stats.scanned = 1000;
    result.stats.queued = 20;
    result.stats.refined = 15;
    result.stats.skipped = 2;
    result.delegating = 2;
    result.node_qps = {{0, result.qps}};
    return result;
}

const ArmLabel kLabel{32, "delegated", 16, 1};
constexpr std::uint64_t kChecksum = 0xa21aab0a35c76e00ULL;

}  // namespace

TEST_CASE("redirected output preserves the complete result line") {
    Output output;
    print_search(options(), 10, output.file());
    print_arm(options(), kLabel, result(), 10, 0.7755, kChecksum, output.file());
    CHECK(
        output.text() ==
        "nprobe=32 mode=delegated window=16 k=10 nq=10 threads=2 cpus=1-2 "
        "delegates=1 home_node=-1 delegating=2 qps=30000.0 qps_min=29000.0 "
        "qps_max=31000.0 rounds=3 qps_rounds=30000,31000,29000 recall=0.7755 "
        "scanned=100.00 queued=2.00 refined=1.50 skipped=0.20 "
        "lat_p50_us=1000.0 lat_p99_us=1300.0 checksum=a21aab0a35c76e00 "
        "qps_nodes=0:30000 changed=- "
        "lookahead_prefetch=t0 settled=0.00 second=0.00 window2=4 line_copy=0\n"
    );
}

TEST_CASE("the result line names the prefetch hint and the changed queries") {
    Output output;
    Options nta = options();
    nta.lookahead_prefetch = "nta";
    ArmResult changed = result();
    changed.changed = 3;
    print_arm(nta, kLabel, changed, 10, 0.7755, kChecksum, output.file());
    const std::string text = output.text();
    const std::string tail =
        " changed=3 lookahead_prefetch=nta "
        "settled=0.00 "
        "second=0.00 window2=4 line_copy=0\n";
    REQUIRE(text.size() > tail.size());
    CHECK(text.substr(text.size() - tail.size()) == tail);
}

TEST_CASE("wide-read output records when the second line is prefetched") {
    const ArmLabel label{16, "wide-read", 2, 0};
    Options config = options();
    Output admission;
    print_arm(config, label, result(), 10, 0.7755, kChecksum, admission.file());
    CHECK(
        admission.text().find(" wide_read_second_prefetch=admission\n") != std::string::npos
    );

    config.wide_read_defer_second_prefetch = true;
    Output recheck;
    print_arm(config, label, result(), 10, 0.7755, kChecksum, recheck.file());
    CHECK(recheck.text().find(" wide_read_second_prefetch=recheck\n") != std::string::npos);
}

TEST_CASE("changed_queries counts the queries whose IDs differ in any position") {
    const std::vector<std::uint32_t> reference{1, 2, 3, 4, 5, 6};
    CHECK(changed_queries(reference, reference, 2) == 0);
    CHECK(changed_queries({1, 2, 4, 3, 5, 7}, reference, 2) == 2);  // an order, an ID
    CHECK(changed_queries({1, 2, 4, 3, 5, 7}, reference, 3) == 2);
    CHECK(changed_queries({}, {}, 2) == 0);
}

TEST_CASE("per-query results retain integer hits and hash each ordered ID row") {
    Options config = options();
    config.k = 2;
    const std::vector<std::uint32_t> ids{9, 4, UINT32_MAX, 3, 6, 8};
    const std::vector<std::int32_t> gt{4, 7, 9, -1, 3, 9, 8, 6, 7};
    const std::size_t gt_dim = 3;
    const ArmLabel label{16, "progressive", 2, 0};
    Output off;
    print_query_results(config, label, ids, gt, gt_dim, off.file());
    CHECK(off.text().empty());

    config.report_per_query = true;
    Output on;
    print_query_results(config, label, ids, gt, gt_dim, on.file());
    const auto line = [](std::size_t query, std::size_t hits, const auto& row) {
        char text[128];
        std::snprintf(
            text,
            sizeof(text),
            "query=%zu query_nprobe=16 mode=progressive k=2 hits=%zu id_hash=%016llx\n",
            query,
            hits,
            static_cast<unsigned long long>(checksum(row, {}))
        );
        return std::string(text);
    };
    const auto first = line(0, 1, std::vector<std::uint32_t>{9, 4});
    const auto last = line(1, 1, std::vector<std::uint32_t>{UINT32_MAX, 3}) +
                      line(2, 2, std::vector<std::uint32_t>{6, 8});
    CHECK(on.text() == first + last);
    CHECK(recall(ids, gt, 3, config.k, gt_dim) == Approx(4.0 / 6));

    auto reordered = ids;
    std::swap(reordered[0], reordered[1]);
    Output swapped;
    print_query_results(config, label, reordered, gt, gt_dim, swapped.file());
    const auto swapped_first = line(0, 1, std::vector<std::uint32_t>{4, 9});
    CHECK(swapped_first != first);
    CHECK(swapped.text() == swapped_first + last);
}

TEST_CASE("terminal output labels units and separates performance from refinement work") {
    Output output(true);
    print_search(options(), 10, output.file());
    print_arm(options(), kLabel, result(), 10, 0.7755, kChecksum, output.file());
    const auto text = output.text();
    for (const auto* expected :
         {"Search",
          "CPUs: 1-2",
          "Worker CPUs: 33",
          "Queries/round: 10",
          "Top-k: 10",
          "Nprobe",
          "Mode",
          "QPS",
          "Recall@10",
          "p50 (us)",
          "p99 (us)",
          "77.55%",
          "30000.0",
          "1000.0",
          "1300.0",
          "QPS rounds: 30000,31000,29000",
          "Points/query (last round)",
          "Scanned",
          "Queued",
          "Used",
          "Skipped",
          "Checksum: a21aab0a35c76e00",
          "Search-node QPS: 0:30000"}) {
        INFO(expected);
        CHECK(text.find(expected) != std::string::npos);
    }
    CHECK(text.find("nprobe=") == std::string::npos);
    CHECK(text.find("home_node=-1") == std::string::npos);
}

TEST_CASE("index reports retain kv fields and distinguish unchecked placement in tables") {
    const synthetic::Index source(synthetic::make_data(64, 1, 64, 2), 8);
    const auto index = rabitq_cxl::TieredIvf::load(source.path(), {-1, {-1}, -1});
    auto config = options();
    config.index = source.path();
    Output kv;
    print_index(config, index, 1.5, kv.file());
    CHECK(
        kv.text() ==
        "index=" + source.path() +
            " points=64 dim=64 clusters=2 bits=8 ex_bytes=64 ex_slot=64 "
            "load_seconds=1.5 hot_node=-1 centroids_on_node=- batches_on_node=- "
            "ex_node=-1 ex_on_node=- id_node=-1 ids_on_node=- centroids_sampled=- "
            "centroids_misplaced=- batches_sampled=- batches_misplaced=- ex_sampled=- "
            "ex_misplaced=- ids_sampled=- ids_misplaced=-\n"
    );
    Output table(true);
    print_index(config, index, 1.5, table.file());
    const auto text = table.text();
    for (const auto* expected :
         {"Index",
          "Vectors: 64",
          "Dimension: 64",
          "Extended record: 64 B",
          "Load: 1.5 s",
          "NUMA nodes",
          "Sampled",
          "Misplaced",
          "Centroids",
          "Hot codes",
          "Extended codes",
          "IDs",
          "process policy",
          "not checked"}) {
        INFO(expected);
        CHECK(text.find(expected) != std::string::npos);
    }
    CHECK(text.find("index=") == std::string::npos);
}
