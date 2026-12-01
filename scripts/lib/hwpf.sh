#!/bin/bash
# Switch the core's hardware prefetchers through MSR 0x1A4 on every CPU (run as root).
# Install once as root, so that a measurement can call it through sudo inside its lock:
#   install -o root -g root -m 0755 scripts/lib/hwpf.sh /usr/local/sbin/hwpf
#   echo 'USER ALL=(root) NOPASSWD: /usr/local/sbin/hwpf' > /etc/sudoers.d/hwpf  # USER: the account
#   chmod 0440 /etc/sudoers.d/hwpf && visudo -c
#
# Usage: hwpf status | off [MASK] | restore
#   status        each value of MSR 0x1A4 and on how many CPUs
#   off [MASK]    save every CPU's value to /run/hwpf.saved, then set the bits of MASK (default
#                 0xf): bit 0 L2 streamer, bit 1 L2 adjacent line, bit 2 L1D next line (DCU),
#                 bit 3 L1D IP stride (DCU IP); a set bit disables that prefetcher on the core.
#                 Refuses while a saved state exists.
#   restore       write the saved values back and remove the file
# The bits are those of Intel's disclosure of hardware prefetcher control; this script touches
# no other bit. Every write taints the kernel (TAINT_CPU_OUT_OF_SPEC) and logs a warning; a
# reboot resets the register.
set -euo pipefail
saved=/run/hwpf.saved
modprobe msr
cpus() { ls -d /dev/cpu/[0-9]* | sed 's#.*/##' | sort -n; }
case "${1:-}" in
    status)
        rdmsr -a -c 0x1a4 | sort | uniq -c
        if [ -e "$saved" ]; then echo "saved state: $saved"; fi
        ;;
    off)
        # Checked as text before any arithmetic: bash evaluates $((...)) on a string, and the
        # argument comes from a caller of sudo.
        arg=${2:-0xf}
        if [[ ! $arg =~ ^(0x[0-9a-fA-F]|[1-9]|1[0-5])$ ]]; then
            echo "hwpf: MASK must be 0x1-0xf or 1-15" >&2
            exit 2
        fi
        mask=$((arg))
        if ((mask == 0 || (mask & ~0xf) != 0)); then
            echo "hwpf: MASK must set bits 0-3 only" >&2
            exit 2
        fi
        if [ -e "$saved" ]; then
            echo "hwpf: $saved exists; run 'hwpf restore' first" >&2
            exit 1
        fi
        for c in $(cpus); do echo "$c $(rdmsr -p "$c" -c 0x1a4)"; done >"$saved.tmp"
        mv "$saved.tmp" "$saved"
        while read -r c v; do wrmsr -p "$c" 0x1a4 $((v | mask)); done <"$saved"
        ;;
    restore)
        if [ ! -e "$saved" ]; then
            echo "hwpf: nothing saved" >&2
            exit 1
        fi
        while read -r c v; do wrmsr -p "$c" 0x1a4 "$v"; done <"$saved"
        rm -f "$saved"
        ;;
    *)
        echo "usage: hwpf status | off [MASK] | restore" >&2
        exit 2
        ;;
esac
