#!/usr/bin/env python3
"""Tests of the analysis scripts on synthetic run directories: invalid runs get no tables or
CSV, valid ones keep their tables, and --allow-invalid marks what it writes. Standard library
only.

Usage: python3 tests/analysis_test.py (CTest runs it)
"""

import pathlib
import subprocess
import sys
import tempfile
import unittest

ANALYSIS = pathlib.Path(__file__).resolve().parent.parent / "scripts"

# A search run of two designs, two repetitions in the runner's alternating order; per process
# its design, repetition, load_seconds and QPS at nprobe 16 and 64, which tell its lines apart.
PROCESSES = (
    ("control", 1, "0.1", 1000, 800),
    ("direct", 1, "0.2", 500, 400),
    ("direct", 2, "0.3", 600, 300),
    ("control", 2, "0.4", 1100, 900),
)
NPROBES = ((16, "0.8000", "aaaaaaaaaaaaaaaa"), (64, "0.9500", "bbbbbbbbbbbbbbbb"))
INDEX = (
    "index=/data/synthetic.index points=32 dim=4 clusters=2 bits=8 load_seconds={} hot_node=0 "
    "centroids_on_node=1.000 batches_on_node=1.000 ex_node=4 ex_on_node=1.000 id_node=0 "
    "ids_on_node=1.000\n"
)
RESULT = (
    "nprobe={} mode=inline window=0 k=10 nq=40 threads=2 qps={}.0 recall={} "
    "lat_p50_us=10.0 lat_p99_us=20.0 checksum={}\n"
)
# The counts that newer index lines add after the fractions; "-": left to the memory policy.
COUNTS = (
    " centroids_sampled=- centroids_misplaced=- batches_sampled=- batches_misplaced=-"
    " ex_sampled=4096 ex_misplaced=0 ids_sampled=8 ids_misplaced=0"
)
META = """\
subject=synthetic experiment=main_exp start=2026-10-23T00:00:00+08:00 host=test
commit=0000000
program mem_bench=2222222222222222
program tiered_ivf_bench=1111111111111111
machine file /dev/null:
REPS_ENV=2
index=/data/synthetic.index query=/data/query.fvecs gt=/data/gt.ivecs N=32 C=2 B=8
"""
ARMS = """\
dataset=synthetic sockets=far k=10 design=control | numactl /bin/tiered_ivf_bench --nprobe 16,64 \
--modes inline --cpus 0-1 --ex-node 1
dataset=synthetic sockets=far k=10 design=direct | numactl /bin/tiered_ivf_bench --nprobe 16,64 \
--modes inline --cpus 0-1 --ex-node 4
"""
OK = "outcome=ok exit=0 reps=2 expected=4 recorded=4\n"
MEASURED = "measure: command exited with status 0\n"  # a measure.log: measured through measure.sh
# META as the runner writes it since build info exists: the sources of the tree on the commit
# line and tiered_ivf_bench's build info after its hash (built_meta() below); mem_bench, which
# the arms do not run, has none.
TREE = "aaaaaaaaaaaaaaaa"
BUILD = (
    "version=0.1.0 sources={} rabitqlib=9da015e0a9310639 compiler=GNU-12.3.0 "
    "build_type=Release flags=-O3,-DNDEBUG native=ON march=sapphirerapids"
)

# The tables of the run above as summarize_runs.py wrote them before runs were checked.
TABLES = """\
## dataset=synthetic, sockets=far, k=10

QPS (thousands): median [min-max] over repetitions, % of control

| arm | nprobe 16 (recall 0.8000) | nprobe 64 (recall 0.9500) |
| --- | --- | --- |
| design=control | 1.1 [1.0-1.1] 100% | 0.8 [0.8-0.9] 100% |
| design=direct | 0.6 [0.5-0.6] 52% | 0.3 [0.3-0.4] 41% |

p50/p99 latency at nprobe 64 (us): design=control 10/20, design=direct 10/20

Checksums: 2 (dataset, k, nprobe, nq) groups, 0 disagree
Placement: 16 buffers checked, 0 not wholly on their nodes
"""

# The run.txt of the audit's reproduction: different checksums and recalls, a buffer half off
# its node, one arm at 1000% of the control; its measure.log reported a failed calibration.
AUDIT = """\
## dataset=synthetic sockets=far k=10 design=control rep=1 start=00:00:00
index=synthetic points=32 dim=4 clusters=2 bits=8 ex_on_node=1.000
nprobe=1 mode=inline k=10 nq=40 qps=1000 recall=0.9000 checksum=aaaaaaaaaaaaaaaa
## dataset=synthetic sockets=far k=10 design=direct rep=1 start=00:00:01
index=synthetic points=32 dim=4 clusters=2 bits=8 ex_on_node=0.500
nprobe=1 mode=inline k=10 nq=40 qps=10000 recall=0.1000 checksum=bbbbbbbbbbbbbbbb
"""

LATENCY = """\
###### repetition 1 2026-10-23T00:00:00+08:00
## socket=0 node=0 rep=1 start=00:00:01
probe cpu=1 node=0 mib=1024 on_node=1.000 round_ns=100.4,100.5 ns=100.5 thp=1.000
## socket=0 node=4 rep=1 start=00:00:02
probe cpu=1 node=4 mib=1024 on_node=1.000 round_ns=200.4,200.5 ns=200.5 thp=1.000
"""
LATENCY_FILES = {
    "run.txt": LATENCY,
    "meta.txt": "subject=characterization experiment=latency\nprogram chase_probe=4444\n"
    "program mem_bench=5555\n",
    "arms.txt": "socket=0 node=0 | /bin/chase_probe --node 0\nsocket=0 node=4 | /bin/chase_probe\n",
    "status.txt": "outcome=ok exit=0 reps=1 expected=2 recorded=2\n",
    "measure.log": MEASURED,
}
# Sequential reads (run_memory.sh bandwidth) of two sockets from node 4.
BANDWIDTH = """\
## socket=0 node=4 threads=8 rep=1 start=00:00:01
mem access=sequential node=4 cpus=1-8 threads=8 mib=4096 on_node=1.000 thp=1.000 \
round_gbps=16.20,16.20 gbps=16.20 sampled=4096 misplaced=0
## socket=1 node=4 threads=8 rep=1 start=00:00:02
mem access=sequential node=4 cpus=33-40 threads=8 mib=4096 on_node=1.000 thp=1.000 \
round_gbps=23.80,23.80 gbps=23.80 sampled=4096 misplaced=0
"""
BANDWIDTH_FILES = {
    **LATENCY_FILES,
    "run.txt": BANDWIDTH,
    "arms.txt": "socket=0 node=4 threads=8 | /bin/mem_bench --cpus 1-8 --node 4\n"
    "socket=1 node=4 threads=8 | /bin/mem_bench --cpus 33-40 --node 4\n",
}


def search_text():
    """The run.txt of PROCESSES."""
    text = "###### repetition 1 2026-10-23T00:00:00+08:00\n 00:00:00 up 1 day, load 0.00\n"
    for design, rep, load, *qps in PROCESSES:
        text += f"## dataset=synthetic sockets=far k=10 design={design} rep={rep} "
        text += f"start=00:00:0{rep}\n" + INDEX.format(load)
        for (nprobe, recall, checksum), value in zip(NPROBES, qps):
            text += RESULT.format(nprobe, value, recall, checksum)
    return text


def search_files():
    return {
        "run.txt": search_text(),
        "meta.txt": META,
        "arms.txt": ARMS,
        "status.txt": OK,
        "measure.log": MEASURED,
    }


def counted_text():
    """search_text() with COUNTS on its index lines, hot data left to the memory policy."""
    text = search_text().replace(
        "hot_node=0 centroids_on_node=1.000 batches_on_node=1.000",
        "hot_node=-1 centroids_on_node=- batches_on_node=-",
    )
    return text.replace("ids_on_node=1.000", "ids_on_node=1.000" + COUNTS)


def built_meta(sources=TREE, build=BUILD):
    """META with the tree's sources and tiered_ivf_bench's build info naming the given ones."""
    meta = META.replace("commit=0000000", f"commit=0000000 sources={TREE}")
    return meta.replace("=1111111111111111", "=1111111111111111 " + build.format(sources))


def edit(text, marker, old, new):
    """text with old replaced by new in the one line that holds marker."""
    lines = text.splitlines(keepends=True)
    [index] = [i for i, line in enumerate(lines) if marker in line]
    lines[index] = lines[index].replace(old, new)
    return "".join(lines)


def analysis(script, *args):
    """Runs scripts/<script>, writing no bytecode into the source tree."""
    where = ANALYSIS if (ANALYSIS / script).exists() else ANALYSIS / "lib"
    command = [sys.executable, "-B", str(where / script), *map(str, args)]
    return subprocess.run(command, check=False, capture_output=True, text=True)


class Runs(unittest.TestCase):
    """A temporary directory for run directories and their analysis's output."""

    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = pathlib.Path(temporary.name)
        self.out = self.root / "out"
        self.out.mkdir()

    def run_dir(self, name="run", changes=None, files=None):
        """A run directory of files (by default the valid search run) with changes; a None text
        leaves the file out."""
        path = self.root / name
        path.mkdir()
        for file, text in {**(files or search_files()), **(changes or {})}.items():
            if text is not None:
                (path / file).write_text(text)
        return path

    def analyze(self, script, *runs, allow=False):
        args = [*runs, "--out", self.out] + (["--allow-invalid"] if allow else [])
        return analysis(script, *args)

    def written(self):
        return sorted(path.name for path in self.out.iterdir())

    def assertRefused(self, script, runs, *problems):
        """The script exits with status 1, names every problem on stderr and writes nothing."""
        result = self.analyze(script, *runs)
        self.assertEqual(result.returncode, 1, result.stderr)
        for problem in problems:
            self.assertIn(problem, result.stderr)
        self.assertEqual(self.written(), [])


class Summarize(Runs):
    def test_valid_run_keeps_its_tables(self):
        result = self.analyze("summarize_runs.py", self.run_dir())
        self.assertEqual((result.returncode, result.stderr), (0, ""))
        self.assertEqual(self.written(), ["results.csv", "tables.md"])
        self.assertEqual((self.out / "tables.md").read_text(), TABLES)

    def test_new_output_directory(self):
        self.out = self.root / "new" / "out"  # does not exist yet
        result = self.analyze("summarize_runs.py", self.run_dir())
        self.assertEqual((result.returncode, result.stderr), (0, ""))
        self.assertEqual(self.written(), ["results.csv", "tables.md"])

    def test_calibration_failure(self):
        status = "outcome=calibration exit=4 reps=2 expected=4 recorded=4\n"
        run = self.run_dir(changes={"status.txt": status})
        self.assertRefused("summarize_runs.py", [run], "outcome calibration, exit status 4")

    def test_partial_run(self):
        # Killed in its fifth process: the status written before the run, a header alone.
        text = search_text() + "## dataset=synthetic sockets=far k=10 design=control rep=3\n"
        status = "outcome=running exit=- reps=3 expected=6 recorded=0\n"
        run = self.run_dir(changes={"run.txt": text, "status.txt": status})
        self.assertRefused(
            "summarize_runs.py",
            [run],
            "outcome running, exit status -",
            "5 processes in run.txt, 6 expected",
            "design=control rep=3: no output",
        )

    def test_missing_repetitions(self):
        status = "outcome=ok exit=0 reps=3 expected=6 recorded=6\n"
        run = self.run_dir(changes={"status.txt": status})
        self.assertRefused("summarize_runs.py", [run], "4 processes in run.txt, 6 expected")

    def test_no_status(self):
        run = self.run_dir(changes={"status.txt": None})
        self.assertRefused("summarize_runs.py", [run], "no status.txt")

    def test_checksum_disagreement(self):
        text = edit(search_text(), "qps=400.0", "=bbbbbbbbbbbbbbbb", "=cccccccccccccccc")
        self.assertRefused(
            "summarize_runs.py",
            [self.run_dir(changes={"run.txt": text})],
            "dataset=synthetic k=10 nprobe=64: checksum differs: bbbbbbbbbbbbbbbb cccccccccccccccc",
        )

    def test_recall_disagreement(self):
        text = edit(search_text(), "qps=400.0", "recall=0.9500", "recall=0.1000")
        run = self.run_dir(changes={"run.txt": text})
        self.assertRefused("summarize_runs.py", [run], "nprobe=64: recall differs: 0.1000 0.9500")

    def test_query_count_disagreement(self):
        text = edit(search_text(), "qps=400.0", "nq=40", "nq=20")
        run = self.run_dir(changes={"run.txt": text})
        self.assertRefused("summarize_runs.py", [run], "nprobe=64: nq differs: 20 40")

    def test_placement_fraction(self):
        text = edit(search_text(), "load_seconds=0.2", "ex_on_node=1.000", "ex_on_node=0.500")
        run = self.run_dir(changes={"run.txt": text})
        self.assertRefused("summarize_runs.py", [run], "design=direct rep=1", "ex_on_node=0.500")

    def test_placement_counts(self):
        # Where a line has counts they decide; "-" is a buffer left to the memory policy.
        result = self.analyze("summarize_runs.py", self.run_dir(changes={"run.txt": counted_text()}))
        self.assertEqual((result.returncode, result.stderr), (0, ""))
        self.assertIn("Placement: 8 buffers checked, 0 not", (self.out / "tables.md").read_text())

    def test_misplaced_count(self):
        # Pages off the node count even where the fraction rounds to 1.000.
        text = edit(counted_text(), "load_seconds=0.3", "ex_misplaced=0", "ex_misplaced=3")
        run = self.run_dir(changes={"run.txt": text})
        self.assertRefused("summarize_runs.py", [run], "design=direct rep=2", "ex_misplaced=3")

    def test_incompatible_programs(self):
        meta = META.replace("1111111111111111", "3333333333333333")
        runs = [self.run_dir("a"), self.run_dir("b", changes={"meta.txt": meta})]
        self.assertRefused("summarize_runs.py", runs, "runs of synthetic differ in program tiered_ivf")

    def test_incompatible_datasets(self):
        meta = META.replace("N=32", "N=64")
        runs = [self.run_dir("a"), self.run_dir("b", changes={"meta.txt": meta})]
        self.assertRefused("summarize_runs.py", runs, "runs of synthetic differ in dataset")

    def test_programs_built_from_the_tree(self):
        result = self.analyze("summarize_runs.py", self.run_dir(changes={"meta.txt": built_meta()}))
        self.assertEqual((result.returncode, result.stderr), (0, ""))

    def test_program_built_from_other_sources(self):
        run = self.run_dir(changes={"meta.txt": built_meta(sources="bbbbbbbbbbbbbbbb")})
        self.assertRefused(
            "summarize_runs.py",
            [run],
            "tiered_ivf_bench was built from sources bbbbbbbbbbbbbbbb, not from those of the "
            "tree that ran it (aaaaaaaaaaaaaaaa, commit 0000000)",
        )

    def test_program_without_build_info(self):
        # A program from before build info, run by a runner that records the tree's sources.
        meta = META.replace("commit=0000000", f"commit=0000000 sources={TREE}")
        run = self.run_dir(changes={"meta.txt": meta})
        self.assertRefused("summarize_runs.py", [run], "tiered_ivf_bench was built from sources unknown")

    def test_incompatible_builds(self):
        # The same sources built for another CPU: the problem shows both builds.
        other = built_meta(build=BUILD.replace("sapphirerapids", "icelake-server"))
        other = other.replace("1111111111111111", "3333333333333333")
        runs = [
            self.run_dir("a", changes={"meta.txt": built_meta()}),
            self.run_dir("b", changes={"meta.txt": other}),
        ]
        self.assertRefused(
            "summarize_runs.py",
            runs,
            "runs of synthetic differ in program tiered_ivf_bench",
            "1111111111111111 version=0.1.0 sources=aaaaaaaaaaaaaaaa",
            "march=sapphirerapids",
            "march=icelake-server",
        )

    def test_compatible_runs_merge(self):
        # Only the programs that the arms run must agree.
        meta = META.replace("2222222222222222", "3333333333333333")
        runs = [self.run_dir("a"), self.run_dir("b", changes={"meta.txt": meta})]
        result = self.analyze("summarize_runs.py", *runs)
        self.assertEqual((result.returncode, result.stderr), (0, ""))
        self.assertIn("| design=control | 1.1 [1.0-1.1] 100%", (self.out / "tables.md").read_text())

    def test_unmeasured_run(self):
        # MEASURE_ENV=0: no measure.log, a diagnostic run.
        run = self.run_dir(changes={"measure.log": None})
        self.assertRefused("summarize_runs.py", [run], "no measure.log: not measured")

    def test_repetitions_on_other_cpus(self):
        # R1: same data, programs and labels, but other searchers.
        arms = ARMS.replace("--cpus 0-1", "--cpus 10-25")
        text = search_text().replace("threads=2", "threads=16")
        runs = [self.run_dir("a"), self.run_dir("b", changes={"arms.txt": arms, "run.txt": text})]
        self.assertRefused(
            "summarize_runs.py",
            runs,
            "repetitions of dataset=synthetic design=control k=10 sockets=far differ in "
            "configuration",
            "--cpus 0-1",
            "--cpus 10-25",
        )

    def test_repetitions_on_other_hosts(self):
        meta = META.replace("host=test", "host=other")
        runs = [self.run_dir("a"), self.run_dir("b", changes={"meta.txt": meta})]
        self.assertRefused("summarize_runs.py", runs, "host=test", "host=other")

    def test_labelled_configurations_merge(self):
        # Arms that differ on purpose carry their own labels: another socket set here.
        arms = ARMS.replace("--cpus 0-1", "--cpus 10-25").replace("sockets=far", "sockets=four")
        text = search_text().replace("sockets=far", "sockets=four")
        runs = [self.run_dir("a"), self.run_dir("b", changes={"arms.txt": arms, "run.txt": text})]
        result = self.analyze("summarize_runs.py", *runs)
        self.assertEqual((result.returncode, result.stderr), (0, ""))
        tables = (self.out / "tables.md").read_text()
        self.assertIn("## dataset=synthetic, sockets=four, k=10", tables)

    def test_substituted_arm(self):
        # R2: four processes as expected, but the direct arm's are control's.
        text = search_text().replace("design=direct", "design=control")
        self.assertRefused(
            "summarize_runs.py",
            [self.run_dir(changes={"run.txt": text})],
            "dataset=synthetic design=control k=10 sockets=far: 4 processes in run.txt, 2 expected",
            "dataset=synthetic design=direct k=10 sockets=far: 0 processes in run.txt, 2 expected",
        )

    def test_missing_sweep_point(self):
        text = "".join(line for line in search_text().splitlines(True) if "nprobe=64" not in line)
        self.assertRefused(
            "summarize_runs.py",
            [self.run_dir(changes={"run.txt": text})],
            "design=control rep=1 start=00:00:01: no nprobe=64 mode=inline",
        )

    def test_index_lines_only(self):
        text = "".join(line for line in search_text().splitlines(True) if "nprobe=" not in line)
        self.assertRefused(
            "summarize_runs.py",
            [self.run_dir(changes={"run.txt": text})],
            "design=direct rep=2 start=00:00:02: no nprobe=16 mode=inline, nprobe=64 mode=inline",
        )

    def test_truncated_last_process(self):
        # The last process (control, repetition 2) printed its index line only.
        lines = search_text().splitlines(True)
        text = "".join(lines[:-2])
        self.assertRefused(
            "summarize_runs.py",
            [self.run_dir(changes={"run.txt": text})],
            "design=control rep=2 start=00:00:02: no nprobe=16 mode=inline, nprobe=64 mode=inline",
        )

    def test_missing_program_line(self):
        # R7: the arms run tiered_ivf_bench, but meta.txt does not record it.
        meta = "".join(line for line in META.splitlines(True) if "tiered_ivf" not in line)
        self.assertRefused(
            "summarize_runs.py",
            [self.run_dir(changes={"meta.txt": meta})],
            "the arms run /bin/tiered_ivf_bench, but meta.txt has no program line for it",
        )

    def test_program_at_another_path(self):
        meta = META.replace("=1111111111111111", "=1111111111111111 path=/other/tiered_ivf_bench")
        self.assertRefused(
            "summarize_runs.py",
            [self.run_dir(changes={"meta.txt": meta})],
            "the arms run /bin/tiered_ivf_bench, but meta.txt has no program line for it",
        )

    def test_program_paths_recorded(self):
        # One binary run from two places: the paths differ, the program does not.
        meta = META.replace("=1111111111111111", "=1111111111111111 path=/bin/tiered_ivf_bench")
        other = META.replace("=1111111111111111", "=1111111111111111 path=/opt/tiered_ivf_bench")
        runs = [
            self.run_dir("a", changes={"meta.txt": meta}),
            self.run_dir(
                "b",
                changes={"meta.txt": other, "arms.txt": ARMS.replace("/bin/", "/opt/")},
            ),
        ]
        result = self.analyze("summarize_runs.py", *runs)
        self.assertEqual((result.returncode, result.stderr), (0, ""))

    def test_allow_invalid_marks_its_files(self):
        text = edit(search_text(), "qps=400.0", "recall=0.9500", "recall=0.1000")
        result = self.analyze("summarize_runs.py", self.run_dir(changes={"run.txt": text}), allow=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("recall differs", result.stderr)
        self.assertEqual(self.written(), ["results.invalid.csv", "tables.invalid.md"])
        tables = (self.out / "tables.invalid.md").read_text()
        self.assertTrue(tables.startswith("# INVALID: "), tables)
        self.assertIn("recall differs", tables.splitlines()[0])
        self.assertIn("nprobe 16 (recall 0.8000) | nprobe 64 (recall mixed)", tables)
        csv = (self.out / "results.invalid.csv").read_text()
        self.assertTrue(csv.startswith("# INVALID: "), csv)

    def test_audit_reproduction(self):
        status = "outcome=calibration exit=4 reps=1 expected=2 recorded=2\n"
        run = self.run_dir(changes={"run.txt": AUDIT, "status.txt": status, "arms.txt": ""})
        self.assertRefused(
            "summarize_runs.py",
            [run],
            "outcome calibration, exit status 4",
            "design=direct rep=1 start=00:00:01: buffer off its nodes",
            "or its pages: ex_on_node=0.500",
            "nprobe=1: checksum differs",
            "nprobe=1: recall differs: 0.1000 0.9000",
        )
        result = self.analyze("summarize_runs.py", run, allow=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        tables = (self.out / "tables.invalid.md").read_text()
        self.assertIn("| arm | nprobe 1 (recall mixed) |", tables)


class Characterize(Runs):
    def test_new_output_directory(self):
        self.out = self.root / "new" / "out"  # does not exist yet
        result = self.analyze("summarize_characterization.py", self.run_dir(files=LATENCY_FILES))
        self.assertEqual((result.returncode, result.stderr), (0, ""))
        self.assertIn("table1.md", self.written())

    def test_valid_run(self):
        result = self.analyze("summarize_characterization.py", self.run_dir(files=LATENCY_FILES))
        self.assertEqual((result.returncode, result.stderr), (0, ""))
        self.assertEqual(self.written(), ["characterization.csv", "table1.md"])
        table = (self.out / "table1.md").read_text()
        self.assertIn("| socket 0 | 100.5 [100.5-100.5] | 200.5 [200.5-200.5] |", table)
        self.assertIn("THP check: 2 buffers, 0 not wholly on their node in huge pages", table)

    def test_huge_pages_below_floor(self):
        text = edit(LATENCY, "node=4 mib", "thp=1.000", "thp=0.950")
        run = self.run_dir(files=LATENCY_FILES, changes={"run.txt": text})
        self.assertRefused("summarize_characterization.py", [run], "socket=0 node=4 rep=1", "thp=0.950")

    def test_placement_counts(self):
        text = LATENCY.replace("thp=1.000", "thp=1.000 sampled=4096 misplaced=0")
        run = self.run_dir(files=LATENCY_FILES, changes={"run.txt": text})
        result = self.analyze("summarize_characterization.py", run)
        self.assertEqual((result.returncode, result.stderr), (0, ""))

    def test_misplaced_count(self):
        text = LATENCY.replace("thp=1.000", "thp=1.000 sampled=4096 misplaced=0")
        text = edit(text, "node=4 mib", "misplaced=0", "misplaced=2")
        run = self.run_dir(files=LATENCY_FILES, changes={"run.txt": text})
        self.assertRefused("summarize_characterization.py", [run], "socket=0 node=4 rep=1", "misplaced=2")

    def test_allow_invalid_marks_its_files(self):
        run = self.run_dir(files=LATENCY_FILES, changes={"status.txt": None})
        result = self.analyze("summarize_characterization.py", run, allow=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(self.written(), ["characterization.invalid.csv", "table1.invalid.md"])
        for name in self.written():
            self.assertTrue((self.out / name).read_text().startswith("# INVALID: "), name)

    def test_bandwidth_table(self):
        result = self.analyze("summarize_characterization.py", self.run_dir(files=BANDWIDTH_FILES))
        self.assertEqual((result.returncode, result.stderr), (0, ""))
        table = (self.out / "table1.md").read_text()
        self.assertIn("| socket 0 | 16.2 [16.2-16.2] |", table)
        self.assertIn("| socket 1 | 23.8 [23.8-23.8] |", table)

    def test_process_without_its_line(self):
        # A mem_bench process must print its mem line, a chase_probe process its probe line.
        text = edit(BANDWIDTH, "cpus=33-40", "gbps=23.80 ", "seconds=23.80 ")
        run = self.run_dir(files=BANDWIDTH_FILES, changes={"run.txt": text})
        self.assertRefused("summarize_characterization.py", [run], "socket=1 node=4 threads=8 rep=1", "no gbps")
        probe = self.run_dir(
            "probe",
            files=LATENCY_FILES,
            changes={
                "run.txt": edit(LATENCY, "node=4 mib", "ns=200.5", "us=0.2"),
            },
        )
        self.assertRefused("summarize_characterization.py", [probe], "socket=0 node=4 rep=1", "no ns")



if __name__ == "__main__":
    unittest.main()
