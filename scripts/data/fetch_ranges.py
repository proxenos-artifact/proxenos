#!/usr/bin/env python3
"""Download one large file with parallel HTTP range requests, written in place.

Some proxies throttle long-lived connections (one we used: ~0.2 MB/s per stream), while short
range requests on a few connections reached ~16-24 MB/s with curl (urllib only ~3.4 MB/s, so
each chunk is one curl call). Concurrent requests must also be far apart in the file:
adjacent 16 MiB ranges together got ~2.5 MB/s, ranges 1 GB apart ~20 MB/s. The file is
therefore cut into one stripe per worker, and chunks are taken round-robin across stripes;
with --first, the first that many bytes are striped and fetched before the rest. Data goes to
OUTPUT.part, created at full size and renamed to OUTPUT once every chunk is in place. Each
finished chunk number is appended to OUTPUT.done, so a rerun resumes; OUTPUT.prefix holds the
number of leading bytes already complete, so prefix subsets can be cut before the end.

OUTPUT.state ties OUTPUT.done to the download (URL, size and chunk size) and to the inode of
OUTPUT.part (not its device number, which a remount of the file system can change). A rerun
resumes only if they all match and OUTPUT.part is still that file at full size; otherwise it
removes OUTPUT.state, .done, .prefix and .part, says why and starts over. An existing OUTPUT of
another size than SIZE is an error.

Resuming assumes the remote file did not change between runs: nothing records an ETag or a
digest, so chunks fetched before a change and after it are put together without notice, and a
finished OUTPUT is checked by its size only. Compare it with a published checksum where the
source offers one.

Usage: fetch_ranges.py URL OUTPUT SIZE [--workers 8] [--chunk-mib 16] [--first BYTES]
                       [--proxy URL]
Needs curl; otherwise standard library only.
"""

import argparse
import json
import os
import subprocess
import sys
import threading
import time

ATTEMPTS = 15


def now():
    return time.strftime("%Y-%m-%dT%H:%M:%S%z")


def say(text):
    print(f"{now()} {text}", flush=True)


def striped(first, last, workers):
    """Chunks first..last-1, round-robin over one stripe per worker."""
    per = (last - first + workers - 1) // workers
    return [
        first + s * per + j
        for j in range(per)
        for s in range(workers)
        if s * per + j < last - first
    ]


class Download:
    def __init__(self, args):
        self.args = args
        self.chunk = args.chunk_mib << 20
        self.count = (args.size + self.chunk - 1) // self.chunk
        self.part = args.output + ".part"
        self.done_path = args.output + ".done"
        self.prefix_path = args.output + ".prefix"
        self.state_path = args.output + ".state"
        self.fd = self.open()
        self.done = self.read_done()
        self.failed = []
        self.fetched = 0
        self.lock = threading.Lock()
        split = min(self.count, (args.first + self.chunk - 1) // self.chunk)
        order = striped(0, split, args.workers) + striped(split, self.count, args.workers)
        self.todo = iter([i for i in order if i not in self.done])

    def state(self, info):
        """OUTPUT.state's record: the download, and the part file (os.stat) that OUTPUT.done
        describes."""
        return {
            "url": self.args.url,
            "size": self.args.size,
            "chunk": self.chunk,
            "inode": info.st_ino,
        }

    def read_state(self):
        try:
            with open(self.state_path) as f:
                return json.load(f)
        except (OSError, ValueError):
            return None

    def open(self):
        """A descriptor of the part file: the existing one if it has the full size and
        OUTPUT.state records it and this download, else a new one."""
        try:
            fd = os.open(self.part, os.O_RDWR)
        except FileNotFoundError:
            return self.start_over(f"no {self.part}")
        info = os.fstat(fd)
        if info.st_size == self.args.size and self.read_state() == self.state(info):
            return fd
        os.close(fd)
        return self.start_over(f"{self.state_path} does not record this download and {self.part}")

    def start_over(self, reason):
        """A new part file of the full size, sparse, recorded in OUTPUT.state, after removing
        the partial state of another download."""
        paths = (self.state_path, self.done_path, self.prefix_path, self.part)
        stale = [path for path in paths if os.path.exists(path)]
        if stale:
            say(f"starting over: {reason}; removing {' '.join(stale)}")
        for path in stale:
            os.remove(path)
        fd = os.open(self.part, os.O_RDWR | os.O_CREAT | os.O_EXCL, 0o644)
        os.ftruncate(fd, self.args.size)
        with open(self.state_path + ".tmp", "w") as f:
            f.write(json.dumps(self.state(os.fstat(fd))) + "\n")
        os.replace(self.state_path + ".tmp", self.state_path)
        return fd

    def read_done(self):
        if not os.path.exists(self.done_path):
            return set()
        with open(self.done_path) as f:
            return {int(line) for line in f if line.strip()}

    def curl_range(self, start, end):
        proxy = ["-x", self.args.proxy] if self.args.proxy else []
        command = ["curl", "-sS", "--fail", *proxy, "--max-time", "300", "--speed-limit"]
        command += ["100000", "--speed-time", "60", "-r", f"{start}-{end}", "-o", "-"]
        result = subprocess.run(
            [*command, self.args.url], check=False, capture_output=True, timeout=360
        )
        if result.returncode != 0:
            error = result.stderr.decode(errors="replace").strip()
            raise OSError(f"curl exit {result.returncode}: {error}")
        if len(result.stdout) != end - start + 1:
            raise OSError(f"{len(result.stdout)} bytes, expected {end - start + 1}")
        return result.stdout

    def write(self, fd, data, offset):
        view = memoryview(data)
        while view:
            written = os.pwrite(fd, view, offset)
            view = view[written:]
            offset += written

    def fetch(self, fd, i):
        """Writes chunk i into the part file; returns its size, or None after ATTEMPTS."""
        start = i * self.chunk
        end = min(start + self.chunk, self.args.size) - 1
        for attempt in range(1, ATTEMPTS + 1):
            try:
                data = self.curl_range(start, end)
            except (OSError, subprocess.SubprocessError) as error:
                say(f"chunk {i} attempt {attempt}: {error}")
                time.sleep(min(60, 2**attempt))
                continue
            self.write(fd, data, start)
            return len(data)
        return None

    def next_chunk(self):
        with self.lock:
            return next(self.todo, None)

    def worker(self, fd, log):
        while (i := self.next_chunk()) is not None:
            size = self.fetch(fd, i)
            with self.lock:
                if size is None:
                    say(f"chunk {i}: giving up")
                    self.failed.append(i)
                    continue
                log.write(f"{i}\n")
                log.flush()
                self.done.add(i)
                self.fetched += size

    def contiguous(self):
        i = 0
        while i in self.done:
            i += 1
        return min(i * self.chunk, self.args.size)

    def report_prefix(self):
        prefix = self.contiguous()
        with open(self.prefix_path + ".tmp", "w") as f:
            f.write(f"{prefix}\n")
        os.replace(self.prefix_path + ".tmp", self.prefix_path)
        return prefix

    def watch(self, threads):
        """Reports progress every minute and when the last thread ends."""
        last_time, last_bytes = time.time(), 0
        while any(t.is_alive() for t in threads):
            deadline = time.time() + 60
            for t in threads:
                t.join(max(0, deadline - time.time()))
            with self.lock:
                prefix = self.report_prefix()
                total, ndone = self.fetched, len(self.done)
            rate = (total - last_bytes) / (time.time() - last_time) / 1e6
            last_time, last_bytes = time.time(), total
            say(f"{ndone}/{self.count} chunks, contiguous {prefix} bytes, {rate:.1f} MB/s")

    def run(self):
        say(
            f"{self.count} chunks of {self.args.chunk_mib} MiB, {len(self.done)} already done, "
            f"{self.args.workers} workers"
        )
        with open(self.done_path, "a") as log:
            threads = [
                threading.Thread(target=self.worker, args=(self.fd, log), daemon=True)
                for _ in range(self.args.workers)
            ]
            for t in threads:
                t.start()
            self.watch(threads)
            for t in threads:
                t.join()
        if self.failed or len(self.done) != self.count:
            say(f"incomplete: {len(self.failed)} chunks failed; rerun to resume")
            return 1
        os.fsync(self.fd)
        size = os.fstat(self.fd).st_size
        if size != self.args.size:
            say(f"{self.part}: {size} bytes, expected {self.args.size}")
            return 1
        return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("url")
    parser.add_argument("output")
    parser.add_argument("size", type=int, help="expected file size in bytes")
    parser.add_argument("--workers", type=int, default=8)
    parser.add_argument("--chunk-mib", type=int, default=16)
    parser.add_argument("--first", type=int, default=0, help="bytes to fetch before the rest")
    parser.add_argument("--proxy", default="", help="HTTP proxy URL; empty for none")
    args = parser.parse_args()
    if os.path.exists(args.output):
        size = os.path.getsize(args.output)
        if size != args.size:
            say(f"error: {args.output} has {size} bytes, not {args.size}; remove it to fetch it")
            return 1
        say(f"{args.output} already complete")
        return 0
    download = Download(args)
    try:
        status = download.run()
    finally:
        os.close(download.fd)
    if status == 0:
        os.rename(download.part, args.output)
        download.report_prefix()
        say(f"done {args.output}")
    return status


if __name__ == "__main__":
    sys.exit(main())
