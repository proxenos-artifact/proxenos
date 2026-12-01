"""Run directories for the analysis scripts: reading run.txt, checking runs and writing results.

A run.txt holds, per process, a "## key=value ... rep=R start=T" header and
the program's lines of space-separated key=value pairs; the repetition and uptime lines between
them hold none. The scripts make a row of each line they keep: its fields and its header's, the
header's taking precedence, with "_labels" holding the header's fields other than RUN.

problems() lists what keeps runs from being published together: a
status.txt that does not report every expected process finished ok, a run not measured through
scripts/measure.sh, processes other than the arms of arms.txt times the repetitions, a process
without the lines its program must print (every nprobe and mode of a search), a buffer off its
nodes or out of the pages it asked for, a program that the arms run without a program line or
built from other sources than those of the tree that ran it, result lines that disagree, runs of
one subject with different data or programs, and repetitions of one arm with different
configurations (host and command). The scripts then write nothing; with --allow-invalid they
write their files under names marked .invalid, each starting with a line that lists the
problems.
"""

import csv
import re
import sys
from collections import Counter, defaultdict

RUN = ("rep", "start")  # header fields that are not labels
EVIDENCE = ("misplaced", "on_node")  # endings of placement keys: counts, else older fractions
WHOLE = ("0", "1.000")  # no sampled page off its node, or all of them on it
THP = 0.99  # least fraction in huge pages of a characterization line's buffer ("thp")
AGREE = ("nq", "checksum", "recall")  # one value each per dataset, k and nprobe
INVALID = "# INVALID: "  # starts the first line of a file written for invalid runs
MANAGED = ("tiered_ivf_bench", "mem_bench", "chase_probe", "cluster_vectors", "build_ivf_index")
SEARCH = {"--nprobe": "32,64,128", "--modes": "inline,lookahead"}  # tiered_ivf_bench's defaults
LINE = {"mem_bench": "gbps", "chase_probe": "ns"}  # a key of the line each program must print


def pairs(text):
    return dict(re.findall(r"(\w+)=(\S+)", text))


def pairs_text(fields):
    return " ".join(f"{k}={v}" for k, v in fields.items())


def read(path):
    """The file's text; "" if there is none."""
    return path.read_text() if path.exists() else ""


def processes(path):
    """(header, [fields of each line]) per process of one run.txt: the key=value pairs of its
    "## " header and of each line up to the next header that holds any."""
    found = []
    for line in read(path).splitlines():
        fields = pairs(line)
        if line.startswith("## "):
            found.append((fields, []))
        elif fields and found:
            found[-1][1].append(fields)
    return found


def parse_run(path):
    """(header, fields) for each line of one run.txt that holds key=value pairs, from the first
    "## " header on: the pairs of the line and of the last header before it."""
    return [(header, fields) for header, lines in processes(path) for fields in lines]


def placement(fields):
    """{key: value} of what a line reports on its buffers' placement, a key per buffer: the
    sampled pages off their nodes ("misplaced", "ex_misplaced", ...) or, on lines older than
    these counts, the fractions on them ("on_node", "ex_on_node", ...); "-" marks a buffer left
    to the memory policy, which is not checked."""
    for ending in EVIDENCE:
        found = {k: v for k, v in fields.items() if k.endswith(ending) and v != "-"}
        if found:
            return found
    return {}


def unplaced(fields):
    """{key: value} of a line's buffers not wholly on their nodes and, on a characterization
    line, of its buffer not in huge pages ("-": unknown, or below THP)."""
    bad = {k: v for k, v in placement(fields).items() if v not in WHOLE}
    thp = fields.get("thp")
    if thp is not None and (thp == "-" or float(thp) < THP):
        bad["thp"] = thp
    return bad


def status_problems(run, count):
    """Why the run's status.txt (scripts/lib/_runner.sh) does not report it finished ok with the count
    processes of its run.txt, and whether it was measured: a run without measure.log bypassed
    scripts/measure.sh (MEASURE_ENV=0), a diagnostic rather than a measurement."""
    status = pairs(read(run / "status.txt"))
    if not status:
        return [f"{run}: no status.txt, so whether the run finished is unknown"]
    found = []
    if status.get("outcome") != "ok":
        found.append(f"{run}: outcome {status.get('outcome')}, exit status {status.get('exit')}")
    if status.get("expected") != str(count):
        found.append(f"{run}: {count} processes in run.txt, {status.get('expected')} expected")
    if not (run / "measure.log").exists():
        found.append(f"{run}: no measure.log: not measured through scripts/measure.sh")
    return found


def process_problems(lines):
    """What is wrong with one process's lines: there are none, or a buffer is off its nodes or
    out of the pages it asked for."""
    if not lines:
        return ["no output"]
    bad = [unplaced(fields) for fields in lines]
    return [f"buffer off its nodes or its pages: {pairs_text(b)}" for b in bad if b]


def labels_text(labels):
    return " ".join(f"{k}={v}" for k, v in sorted(labels))


def header_labels(header):
    """A process header's labels, as a frozenset of (key, value) like those of arms()."""
    return frozenset((k, v) for k, v in header.items() if k not in RUN)


def arms(run):
    """(labels, words) per line of the run's arms.txt: its labels as a frozenset of (key, value)
    and its command's words."""
    found = []
    for line in read(run / "arms.txt").splitlines():
        labels, _, command = line.partition("|")
        found.append((frozenset(pairs(labels).items()), tuple(command.split())))
    return found


def invoked(words):
    """(name, path) of the first of our programs (MANAGED) that a command runs, or (None, None)."""
    for word in words:
        name = word.rsplit("/", 1)[-1]
        if name in MANAGED:
            return name, word
    return None, None


def option(words, name, default):
    """The word after the last option name in a command, else default."""
    found = [words[i + 1] for i, word in enumerate(words[:-1]) if word == name]
    return found[-1] if found else default


def needs(words, name):
    """The lines that one process of an arm must print, by name: "nprobe=N mode=M" for every
    nprobe and mode of a search (tiered_ivf_bench's options or defaults), and for mem_bench and
    chase_probe a line with LINE's key."""
    if name == "tiered_ivf_bench":
        nprobes = option(words, "--nprobe", SEARCH["--nprobe"]).split(",")
        modes = option(words, "--modes", SEARCH["--modes"]).split(",")
        return {f"nprobe={n} mode={m}" for n in nprobes for m in modes}
    return {LINE[name]} if name in LINE else set()


def printed(lines):
    """The names of needs() that a process's lines meet."""
    found = {key for fields in lines for key in LINE.values() if key in fields}
    found |= {f"nprobe={f['nprobe']} mode={f.get('mode', '-')}" for f in lines if "nprobe" in f}
    return found


def manifest_problems(run, procs):
    """How the processes of run.txt differ from the arms of arms.txt, each status.txt's reps
    times, and which lines each process lacks. An arm that runs none of our programs cannot be
    checked and is a problem itself."""
    listed = arms(run)
    if not listed:
        return [f"{run}: no arms in arms.txt, so what the run must hold is unknown"]
    reps = pairs(read(run / "status.txt")).get("reps", "")
    seen = Counter(header_labels(header) for header, _ in procs)
    expected = Counter()
    for labels, _ in listed:
        expected[labels] += int(reps) if reps.isdigit() else seen[labels]
    found = [
        f"{run}: {labels_text(labels)}: {seen[labels]} processes in run.txt, {expected[labels]} "
        "expected (arms.txt times reps)"
        for labels in sorted(expected.keys() | seen.keys(), key=labels_text)
        if seen[labels] != expected[labels]
    ]
    command = {}
    for labels, words in listed:
        name, _ = invoked(words)
        if name is None:
            first = words[0] if words else "no command"
            found.append(f"{run}: {labels_text(labels)}: runs none of our programs ({first})")
        command[labels] = (words, name)
    for header, lines in procs:
        words, name = command.get(header_labels(header), ((), None))
        if words and name is not None:
            missing = needs(words, name) - printed(lines)
            if missing:
                found.append(f"{run}: {pairs_text(header)}: no {', '.join(sorted(missing))}")
    return found


def programs(arms_text):
    """The last path component of every word of the arms' commands: the programs they run among
    them."""
    commands = [line.partition("|")[2] for line in arms_text.splitlines()]
    return {word.rsplit("/", 1)[-1] for command in commands for word in command.split()}


def program_lines(meta):
    """(name, hash and build info) of each program line of a meta.txt."""
    return re.findall(r"^program (\S+)=(.*)$", meta, re.MULTILINE)


def program_info(meta, name, path):
    """The hash and build info of the program line for the program that the arms run as path: the
    line recording that path, else one of that name recording none (lines from before paths were
    recorded); None if meta.txt has neither."""
    lines = [(pairs(info), info) for n, info in program_lines(meta) if n == name]
    exact = [info for fields, info in lines if fields.get("path") == path]
    unpathed = [info for fields, info in lines if "path" not in fields]
    return (exact + unpathed + [None])[0]


def identity_text(info):
    """A program line's hash and build info without its path: where it was is not what it is."""
    return re.sub(r"\s*\bpath=\S+", "", info)


def provenance_problems(run):
    """The programs that the run's arms run without a program line in meta.txt for them."""
    meta = read(run / "meta.txt")
    used = {invoked(words) for _, words in arms(run)} - {(None, None)}
    return [
        f"{run}: the arms run {path}, but meta.txt has no program line for it"
        for name, path in sorted(used)
        if program_info(meta, name, path) is None
    ]


def build_problems(run):
    """The programs of the run's arms that were built from other sources than those of the tree
    that ran them: the sources of their build info against meta.txt's commit line. Runs from
    before build info existed record neither and are not checked."""
    meta = read(run / "meta.txt")
    line = re.search(r"^commit=.*$", meta, re.MULTILINE)
    tree = pairs(line.group(0)) if line else {}
    if "sources" not in tree:
        return []
    used = programs(read(run / "arms.txt"))
    built = {name: pairs(info).get("sources", "unknown") for name, info in program_lines(meta)}
    return [
        f"{run}: {name} was built from sources {sources}, not from those of the tree that ran "
        f"it ({tree['sources']}, commit {tree.get('commit', '-')})"
        for name, sources in built.items()
        if name in used and sources != tree["sources"]
    ]


def run_problems(run):
    """The problems of one run directory."""
    procs = processes(run / "run.txt")
    found = status_problems(run, len(procs)) + manifest_problems(run, procs)
    found += provenance_problems(run) + build_problems(run)
    for header, lines in procs:
        found += [f"{run}: {pairs_text(header)}: {p}" for p in process_problems(lines)]
    return found


def disagreements(lines):
    """Result lines that disagree, for one dataset, k and nprobe, on a key of AGREE: every arm of
    every run must return the same results for the same queries. Lines of the progressive modes
    are left out: their results may differ by design."""
    values = defaultdict(set)
    results = [
        (header, fields)
        for header, fields in lines
        if "nprobe" in fields
        and fields.get("mode") not in ("progressive", "delegated-progressive")
    ]
    for header, fields in results:
        group = (header.get("dataset", "-"), fields.get("k"), fields["nprobe"])
        for key in AGREE:
            values[group, key].add(fields.get(key, "-"))
    return [
        f"dataset={dataset} k={k} nprobe={nprobe}: {key} differs: {' '.join(sorted(found))}"
        for ((dataset, k, nprobe), key), found in values.items()
        if len(found) > 1
    ]


def identity(run):
    """A run's subject (dataset= before the generic runner) and what runs of one subject share:
    meta.txt's dataset line (index, query, gt, N, C, B) and the hash and build info of each
    program its arms run, without the path it was run from."""
    meta = read(run / "meta.txt")
    used = programs(read(run / "arms.txt"))
    shared = {
        f"program {name}": identity_text(value)
        for name, value in program_lines(meta)
        if name in used
    }
    for name, path in {invoked(words) for _, words in arms(run)} - {(None, None)}:
        info = program_info(meta, name, path)
        if info is not None:
            shared[f"program {name}"] = identity_text(info)
    shared["dataset"] = " ".join(re.findall(r"^index=.*$", meta, re.MULTILINE))
    first = pairs(meta.partition("\n")[0])
    return first.get("subject", first.get("dataset")), shared


def incompatible(runs):
    """Runs of one subject that differ in what identity() says they share."""
    seen = defaultdict(lambda: defaultdict(list))  # (subject, key): {value: [run]}
    for run in runs:
        subject, shared = identity(run)
        for key, value in shared.items():
            seen[subject, key][value].append(str(run))
    return [
        f"runs of {subject} differ in {key}: "
        + "; ".join(f"{' '.join(where)}: {value}" for value, where in values.items())
        for (subject, key), values in seen.items()
        if len(values) > 1
    ]


def configuration(run, words):
    """What every repetition of one arm must share: the host that ran it and its command, each
    path reduced to its last component (identity() compares the programs and the data)."""
    host = pairs(read(run / "meta.txt").partition("\n")[0]).get("host", "-")
    return " ".join([f"host={host}", *(word.rsplit("/", 1)[-1] for word in words)])


def unlike(runs):
    """Arms, by their labels, whose repetitions in the runs (or lines in one arms.txt) differ in
    configuration(): they are not repetitions of one experiment. Arms that differ on purpose carry
    different labels (a design's design=, an ablation's workers=)."""
    seen = defaultdict(lambda: defaultdict(list))  # labels: {configuration: [run]}
    for run in runs:
        for labels, words in arms(run):
            seen[labels][configuration(run, words)].append(str(run))
    return [
        f"repetitions of {labels_text(labels)} differ in configuration: "
        + "; ".join(f"{' '.join(where)}: {value}" for value, where in values.items())
        for labels, values in seen.items()
        if len(values) > 1
    ]


def problems(runs):
    """Every reason not to publish the results of the run directories together."""
    lines = [line for run in runs for line in parse_run(run / "run.txt")]
    found = [problem for run in runs for problem in run_problems(run)]
    return found + disagreements(lines) + incompatible(runs) + unlike(runs)


def check(runs, allow_invalid):
    """The problems of the runs, printed to stderr; exits with status 1 if there are problems,
    unless allow_invalid."""
    found = problems(runs)
    for problem in found:
        print(f"invalid: {problem}", file=sys.stderr)
    if found and not allow_invalid:
        sys.exit("nothing written for invalid runs; --allow-invalid writes files marked .invalid")
    return found


def marked(path, invalid):
    """The path to write: for invalid runs, the name gains .invalid (tables.invalid.md)."""
    return path.with_name(f"{path.stem}.invalid{path.suffix}") if invalid else path


def banner(invalid):
    """The first line of a file for invalid runs, listing their problems."""
    return INVALID + "; ".join(invalid) + "\n" if invalid else ""


def write_text(path, text, invalid=()):
    marked(path, invalid).write_text(banner(invalid) + text)


def write_csv(path, rows, first, invalid=()):
    """The labels, those in first leading and the others in alphabetical order, then RUN and
    the other fields in alphabetical order; a column that a row lacks is empty in it."""
    labels = {k for row in rows for k in row["_labels"]}
    fields = [k for k in first if k in labels] + sorted(labels - set(first))
    fields += list(RUN) + sorted({k for row in rows for k in row} - labels - set(RUN) - {"_labels"})
    with open(marked(path, invalid), "w", newline="") as f:
        f.write(banner(invalid))
        writer = csv.DictWriter(f, fieldnames=fields, extrasaction="ignore")
        writer.writeheader()
        writer.writerows(rows)
