# shellcheck shell=bash
# The measurement machine, for scripts/lib/_params.sh: copy to local/machine.sh (or point MACHINE at
# a copy) and adjust. These values describe the paper's four-socket CXL server (Table 1); check
# `ps -eo user,psr,pcpu,etime,comm` for CPUs that other users keep busy before choosing them.
# shellcheck disable=SC2034  # the scripts that source this file read the variables

FAR_CPUS=0-31,64-95      # searchers on two sockets that do not host the expander (0 and 2)
FOUR_CPUS=0-31,41-127    # with WORKER_CPUS, the 127 cores of the four-socket set (CPU 32 left out)
WORKER_CPUS=33-40        # Delegated's 8 workers for the remote sockets, on the expander's home socket
HOME_NODE=1              # the NUMA node of the expander's home socket
CXL_NODE=4               # the expander
DRAM_NODE=1              # DRAM-only's records and Proxenos in DRAM: the home socket's DDR5
MEMBIND=0-3              # memory policy for what the bench does not place itself

# The physical cores of sockets 0, 1, ... (socket s's DRAM is node s), the sockets of FAR_CPUS,
# and the nodes that scripts/run_memory.sh reads from.
SOCKET_CORES="0-31 32-63 64-95 96-127"
FAR_SOCKETS="0 2"
MEMORY_NODES="0 1 2 3 4"

# scripts/measure.sh reads its own variables from the environment; set them here too:
export MEASURE_PROBE="$BIN_DIR/chase_probe"  # follow the selected build, including offline builds
# export MEASURE_LOCK_DIR=... MEASURE_LOCK_NAME=...
# export MEASURE_CALIBRATE="36:4=201 36:1=102 1:4=353"   # home and far paths to the expander
# export MEASURE_OTHER_LOCKS=...   # locks of other accounts on the machine, to wait for
