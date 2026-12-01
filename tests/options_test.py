#!/usr/bin/env python3
"""Tests that the entry points (scripts/run_*.sh) run the paper's batches with options the
programs take: every entry point's dry run (DRY_RUN_ENV=1) on synthetic datasets and the
four-socket machine of scripts/machine.example.sh, then every --option of every command
checked against the options that the program's sources name. The checks also pin the batches
and arms that each figure needs. Standard library and bash only.

Usage: python3 tests/options_test.py (CTest runs it)
"""

import collections
import os
import pathlib
import re
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parent.parent
SCRIPTS = ROOT / "scripts"
APPS = pathlib.Path(os.environ.get("OPTIONS_TEST_APPS", ROOT / "apps"))
# The sources whose string literals name each program's options.
SOURCES = {
    "tiered_ivf_bench": ["bench_options.cpp"],
    "prefix_probe": ["prefix_probe.cpp"],
    "remote_lines": ["remote_lines.cpp"],
    "mem_bench": ["mem_bench.cpp"],
    "chase_probe": ["chase_probe.cpp"],
}
DATASETS = ("deep100M", "bigann100M", "spacev100M", "bigann1B", "dino100M", "dino10M", "wiki88M")
ENTRY_POINTS = (
    ("run_main.sh",), ("run_long_records.sh",), ("run_tuning.sh",), ("run_ladder.sh",),
    ("run_readpath.sh",), ("run_perquery.sh",), ("run_prefetchers_off.sh",),
    ("run_dram_budget.sh",), ("run_xy.sh",), ("run_prefix_probe.sh",), ("run_remote_lines.sh",),
    ("run_kinds.sh", "main"), ("run_kinds.sh", "off"), ("run_memory.sh", "latency"),
    ("run_memory.sh", "bandwidth"), ("run_packing.sh",), ("run_line_check.sh",),
)


def program_options(program):
    text = "".join((APPS / name).read_text() for name in SOURCES[program])
    return set(re.findall(r'"(--[a-z0-9-]+)"', text))


class EntryPoints(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        root = pathlib.Path(cls.tmp.name)
        row = b"\x01\x00\x00\x00\x00\x00\x80\x3f"  # one .fvecs row of dimension 1
        for dataset in DATASETS:
            (root / "data" / dataset).mkdir(parents=True)
            for name in ("base.fvecs", "query.fvecs", "gt.ivecs"):
                (root / "data" / dataset / name).write_bytes(row)
        machine = root / "machine.sh"
        machine.write_text((SCRIPTS / "machine.example.sh").read_text())
        env = dict(os.environ, DATA_ROOT=str(root / "data"), INDEX_ROOT=str(root / "index"),
                   RESULT_ROOT=str(root / "results"), MACHINE=str(machine), BIN_DIR="/opt/bin",
                   DRY_RUN_ENV="1")
        for key in list(env):
            if key.endswith("_ENV") and key != "DRY_RUN_ENV":
                del env[key]
        cls.arms = {}  # entry point -> [(batch, labels, command)]
        for entry in ENTRY_POINTS:
            result = subprocess.run(["bash", str(SCRIPTS / entry[0]), *entry[1:]], env=env,
                                    capture_output=True, text=True, check=False)
            assert result.returncode == 0, f"{entry}: {result.stderr}"
            batch, arms = "-", []
            for line in result.stdout.splitlines():
                if line.startswith("# batch "):
                    batch = line[len("# batch "):]
                elif " | " in line:
                    labels, command = line.split(" | ", 1)
                    arms.append((batch, labels, command))
            cls.arms[" ".join(entry)] = arms

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def test_every_option_exists(self):
        known = {program: program_options(program) for program in SOURCES}
        unknown = collections.defaultdict(set)
        for entry, arms in self.arms.items():
            for _, _, command in arms:
                words = command.split()
                programs = [w for w in words if os.path.basename(w) in SOURCES]
                self.assertEqual(len(programs), 1, command)
                program = os.path.basename(programs[0])
                start = words.index(programs[0])
                for word in words[start + 1:]:
                    if word.startswith("--") and word not in known[program]:
                        unknown[program].add(f"{word} ({entry})")
        self.assertEqual(dict(unknown), {})

    def test_batches_of_the_figures(self):
        batches = {b for arms in self.arms.values() for b, _, _ in arms}
        for name in ("main-four-bigann1B-100", "deleg-four-spacev100M-10",
                     "piece-four-wiki88M-100-progressive", "lt-four-dino100M-10",
                     "tune3-four-deep100M-10", "dp-four-bigann100M-100",
                     "ladder-far-deep100M-100", "tune-four-bigann100M-100",
                     "q2-home-deep100M-100", "wide-far-deep100M-100", "ctrl-four-bigann100M-100",
                     "wide-four-extended-bigann100M", "pq-four-bigann1B-10",
                     "pq-four-deep100M-100-off", "pfoff-far-deep100M-100",
                     "resid-four-bigann1B-100", "budget-four-deep100M-10",
                     "xy-far-deep100M", "xy16-four-bigann100M-b3", "packing-far-deep100M"):
            self.assertIn(name, batches)

    def test_one_command_per_arm(self):
        for entry, arms in self.arms.items():
            seen = collections.Counter((batch, labels) for batch, labels, _ in arms)
            self.assertEqual([k for k, n in seen.items() if n > 1], [], entry)

    def test_settings(self):
        main = [c for b, l, c in self.arms["run_main.sh"] if b == "main-four-spacev100M-100"]
        self.assertEqual(len(main), 6)
        for command in main:
            self.assertIn("--nprobe 8,16,24,32,48,64,96,128,192,256,384,512 --k 100 --nq 5000 "
                          "--rounds 3 --warmup 3 --ex-align auto --channel-node 1 "
                          "--delegate-prefetch auto", command)
        proxenos = [c for b, l, c in self.arms["run_main.sh"]
                    if b == "main-four-deep100M-10" and "design=progressive " in l + " "]
        self.assertEqual(len(proxenos), 1)
        self.assertIn("--cpus 0-31,33-127 --ex-node 1 --prefix ", proxenos[0])
        self.assertIn("--window 2 --window2 2 --lookahead-prefetch nta --line-copy 1 "
                      "--prefix-scatter 0 --prefix-node 4 --low-node 4", proxenos[0])
        long_records = self.arms["run_long_records.sh"]
        self.assertTrue(all(c.endswith("--prefix-split-lines 1") for _, _, c in long_records))
        off = self.arms["run_prefetchers_off.sh"]
        self.assertTrue(all("/scripts/lib/with_hwpf.sh 0xf numactl " in c for _, _, c in off))
        delegated = [c for b, l, c in self.arms["run_tuning.sh"]
                     if b == "tune3-four-deep100M-100" and "workers=31" in l]
        self.assertIn("--cpus 0-31,64-127 --ex-node 4 --modes delegated --delegate-cpus 33-63",
                      delegated[0])
        self.assertEqual(len(self.arms["run_remote_lines.sh"]), 280)
        self.assertEqual(len(self.arms["run_memory.sh latency"]), 20)


if __name__ == "__main__":
    unittest.main()
