// Checks the command-line parsers of tiered_ivf_bench, whose numbers mem_bench parses too:
// a number beyond long long, or beyond the range of its option, such as a CPU that a thread
// cannot be pinned to or a node that does not fit in an int, is a UsageError rather than
// another value; the values at the ends of each range and the lists in use still parse.
#include "bench_options.hpp"

#include <sched.h>

#include <climits>
#include <cstddef>
#include <string>
#include <vector>

#include "catch2/catch.hpp"
#include "rabitq_cxl/searcher.hpp"
#include "rabitq_cxl/tiered_ivf.hpp"

namespace {

using Catch::Matchers::StartsWith;
using rabitq_cxl::bench::parse_cpus;
using rabitq_cxl::bench::parse_integer;
using rabitq_cxl::bench::UsageError;

// The options of a command line that every Linux machine accepts, CPU 0 and no node, with
// `extra` options after it.
rabitq_cxl::bench::Options parse(const std::vector<std::string>& extra) {
    std::vector<std::string> args{
        "tiered_ivf_bench",
        "--index",
        "index",
        "--queries",
        "queries",
        "--gt",
        "gt",
        "--cpus",
        "0"
    };
    args.insert(args.end(), extra.begin(), extra.end());
    std::vector<char*> argv;
    argv.reserve(args.size());
    for (auto& arg : args) {
        argv.push_back(arg.data());
    }
    return rabitq_cxl::bench::parse_options(static_cast<int>(argv.size()), argv.data());
}

std::string text(const std::vector<std::string>& words) {
    std::string joined;
    for (const auto& word : words) {
        joined += (joined.empty() ? "" : " ") + word;
    }
    return joined;
}

}  // namespace

TEST_CASE("parse_integer reads the ends of a range and of long long") {
    CHECK(parse_integer("0", 0, 1) == 0);
    CHECK(parse_integer("1", 0, 1) == 1);
    CHECK(parse_integer("-1", -1, 0) == -1);
    CHECK(parse_integer("9223372036854775807", 0, LLONG_MAX) == LLONG_MAX);
    CHECK(parse_integer("-9223372036854775808", LLONG_MIN, 0) == LLONG_MIN);
}

TEST_CASE("parse_integer rejects numbers beyond long long or the range") {
    // strtoll returns the end of the range with ERANGE for these.
    for (const auto& number : std::vector<std::string>{
             "9223372036854775808", "-9223372036854775809", "9999999999999999999999999"
         }) {
        INFO("'" << number << "' is beyond long long");
        CHECK_THROWS_AS(parse_integer(number, LLONG_MIN, LLONG_MAX), UsageError);
    }
    for (const auto& number :
         std::vector<std::string>{"2", "-1", " -1", "", "1x", "x", "-"}) {
        INFO("'" << number << "' is not 0 or 1");
        CHECK_THROWS_AS(parse_integer(number, 0, 1), UsageError);
    }
}

TEST_CASE("parse_cpus reads lists up to the last CPU a thread can be pinned to") {
    const int last = CPU_SETSIZE - 1;
    CHECK(parse_cpus("0-3,8") == std::vector<int>{0, 1, 2, 3, 8});
    CHECK(parse_cpus(std::to_string(last)) == std::vector<int>{last});
    CHECK(
        parse_cpus("0-" + std::to_string(last)).size() ==
        static_cast<std::size_t>(CPU_SETSIZE)
    );
}

TEST_CASE("parse_cpus rejects what is not a CPU list") {
    for (const auto& list : std::vector<std::string>{
             std::to_string(CPU_SETSIZE),
             "0-" + std::to_string(CPU_SETSIZE),
             "4294967296",
             "3-1",
             "1-2-3",
             "-1",
             ""
         }) {
        INFO("'" << list << "' is not a CPU list");
        CHECK_THROWS_AS(parse_cpus(list), UsageError);
    }
}

TEST_CASE("parse_options reads the defaults and the values at the ends of their ranges") {
    const auto defaults = parse({});
    CHECK(defaults.cpus == std::vector<int>{0});
    CHECK(defaults.rounds == 5);
    CHECK(
        parse({"--rounds", "9223372036854775807"}).rounds ==
        static_cast<std::size_t>(LLONG_MAX)
    );
    CHECK(parse({"--hot-node", "-1"}).hot_node == -1);  // left to the memory policy
    CHECK(parse({"--hot-node", "local"}).hot_node == rabitq_cxl::bench::kLocalNode);
    CHECK(parse({"--id-node", "0"}).id_node == 0);
    CHECK(parse({"--ex-node", "0,-1"}).ex_nodes == std::vector<int>{0, -1});
    CHECK(defaults.ex_align == 0);
    CHECK(parse({"--ex-align", "128"}).ex_align == 128);
    CHECK(defaults.channel_node == -1);
    CHECK(parse({"--channel-node", "0"}).channel_node == 0);
    CHECK(parse({"--channel-node", "local"}).channel_node == rabitq_cxl::kLocalChannels);
    CHECK(defaults.delegate_prefetch == "t0");
    CHECK(parse({"--delegate-prefetch", "nta"}).delegate_prefetch == "nta");
    CHECK(parse({"--delegate-prefetch", "auto"}).delegate_prefetch == "auto");
    CHECK_THROWS_AS(parse({"--delegate-prefetch", "t1"}), UsageError);
    CHECK(parse({"--ex-align", "auto"}).ex_align == rabitq_cxl::kExAlignAuto);
    CHECK(defaults.lookahead_prefetch == "t0");
    CHECK(parse({"--lookahead-prefetch", "auto"}).lookahead_prefetch == "auto");
    CHECK_THROWS_AS(parse({"--lookahead-prefetch", "t2"}), UsageError);
}

TEST_CASE("parse_options rejects an extended-code alignment that is no power of two") {
    for (const char* align : {"32", "96", "192", "-64", "4194304"}) {
        INFO("--ex-align " << align);
        CHECK_THROWS_AS(parse({"--ex-align", align}), UsageError);
    }
    CHECK(parse({"--ex-align", "2097152"}).ex_align == 2097152);
}

TEST_CASE("prefix pruning controls apply to the progressive mode") {
    CHECK(parse({}).prefix_pruning == "on");
    for (const char* value : {"on", "off"}) {
        CHECK(
            parse({"--modes", "progressive", "--prefix", "p", "--prefix-pruning", value})
                .prefix_pruning == value
        );
    }
    CHECK_THROWS_AS(parse({"--prefix-pruning", "off"}), UsageError);
    CHECK_THROWS_AS(
        parse({"--modes", "progressive", "--prefix", "p", "--prefix-pruning", "2"}),
        UsageError
    );
}

TEST_CASE("parse_options rejects an unknown option") {
    CHECK_THROWS_WITH(parse({"--no-such-option", "1"}), "unknown option: --no-such-option");
}

TEST_CASE("parse_options accepts wide-read with its two queues") {
    const auto options = parse({"--modes", "wide-read", "--window", "2", "--window2", "2"});
    CHECK(options.modes == std::vector<std::string>{"wide-read"});
    CHECK(options.window == 2);
    CHECK(options.window2 == 2);
}

TEST_CASE("parse_options accepts a deferred second prefetch in wide-read") {
    CHECK(!parse({"--modes", "wide-read"}).wide_read_defer_second_prefetch);
    CHECK(!parse({"--modes", "wide-read", "--wide-read-defer-second-prefetch", "0"})
               .wide_read_defer_second_prefetch);
    CHECK(parse({"--modes", "wide-read", "--wide-read-defer-second-prefetch", "1"})
              .wide_read_defer_second_prefetch);
    CHECK_THROWS_AS(parse({"--wide-read-defer-second-prefetch", "1"}), UsageError);
    CHECK_THROWS_AS(
        parse({"--modes", "wide-read", "--wide-read-defer-second-prefetch", "2"}),
        UsageError
    );
}

TEST_CASE("parse_options rejects a number beyond its option's range") {
    // The audit's examples: these became -2 (the local sentinel), CPU 0 and INT64_MAX.
    const std::vector<std::vector<std::string>> rejected{
        {"--hot-node", "4294967294"},
        {"--cpus", "4294967296"},
        {"--rounds", "9999999999999999999999999"},
        {"--rounds", "9223372036854775808"},
        {"--rounds", "0"},
        {"--id-node", "4294967295"},
        {"--home-node", "2147483648"},
        {"--hot-node", "-2"},
        {"--ex-node", "0,4294967296"},
        {"--delegate-cpus", "4294967297"},
        {"--nq", "18446744073709551616"},
    };
    for (const auto& extra : rejected) {
        INFO(text(extra) << " is rejected");
        CHECK_THROWS_AS(parse(extra), UsageError);
        CHECK_THROWS_WITH(parse(extra), StartsWith("invalid number"));
    }
    // The largest int parses as the number of a node, which no machine has; one more does
    // not parse (above).
    const std::vector<std::string> largest{"--home-node", std::to_string(INT_MAX)};
    INFO("the largest int is a node number");
    CHECK_THROWS_AS(parse(largest), UsageError);
    CHECK_THROWS_WITH(parse(largest), StartsWith("no NUMA node"));
}

TEST_CASE("per-query reporting is opt-in") {
    CHECK_FALSE(parse({}).report_per_query);
    CHECK_FALSE(parse({"--report-per-query", "0"}).report_per_query);
    CHECK(parse({"--report-per-query", "1"}).report_per_query);
    CHECK_THROWS_AS(parse({"--report-per-query", "2"}), UsageError);
}
