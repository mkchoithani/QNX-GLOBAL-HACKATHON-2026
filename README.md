# rtprobe

**A latency and determinism profiler for QNX 8.0, with a host-side report and CI gate.**

QNX promises not just *that* your code runs but *when*. `rtprobe` measures that
promise on your own target and turns it into numbers you can put in a pull request:

```
rtprobe 0.1.0 on QNX 8.0.0 (aarch64le), 4 CPUs, clock ClockCycles, prio FIFO, load 4
  timer  n=100000   min=  ...   p50=  ...   p99=  ...   p99.9=  ...   max=  ... us
  msg    n=100000   ...
  pulse  n=100000   ...
  pipe   n=100000   ...
```

```
$ python3 tools/rtprobe_report.py results/*.json -o report.html --budget msg:p999=20
FAIL rpi5-loaded: msg:p999 = 27.00 us > 20 us        # exit status 1 -> CI fails
```

Hackathon category: **4. Developer Tooling & Host Tools** (target-side probe + host-side tool).

## What it measures

| test    | what                                                                 | QNX API used |
|---------|----------------------------------------------------------------------|--------------|
| `timer` | Wakeup latency of a periodic absolute timer (cyclictest-style)       | `clock_nanosleep(TIMER_ABSTIME)` |
| `msg`   | Round trip of native message passing, client → server → reply         | `ChannelCreate`, `ConnectAttach`, `MsgSend`, `MsgReceive`, `MsgReply` |
| `pulse` | One-way delivery of a pulse to a receive-blocked thread               | `MsgSendPulse`, `MsgReceivePulse` |
| `pipe`  | POSIX pipe ping-pong, as a baseline to compare `msg` against          | `pipe`, `read`, `write` |

Every test can run **idle or under load** (`-l N` starts N low-priority threads
that thrash the CPU and evict caches). With the measuring thread at `SCHED_FIFO`,
QNX should keep the tail flat under load. `rtprobe` shows whether it does on your
board, with your config.

### Why the numbers can be trusted

- **Native timestamps.** On QNX it reads `ClockCycles()` and scales by
  `SYSPAGE_ENTRY(qtime)->cycles_per_sec`. That's a free-running counter with
  nanosecond resolution and no syscall. Elsewhere it falls back to `CLOCK_MONOTONIC`.
- **No allocation in the hot path.** The histogram is allocated and touched before
  measuring begins, so recording a sample never allocates or takes a lock. With
  `-m`, memory is also locked with `mlockall`, so the run can't page-fault.
  Helper threads use small fixed stacks, which keeps locking cheap.
- **Full distribution, not just averages.** It records a histogram with fixed-width
  buckets (1 µs by default) and reports exact min/max, mean and stddev, plus
  p50/p90/p99/p99.9/p99.99. Samples beyond the range land in an overflow bucket
  and are flagged. A quantile that falls in the overflow bucket is judged by the
  worst sample, never guessed.
- **Warm-up discarded.** The first `-w` iterations are dropped, so cold caches and
  first-touch faults aren't counted.
- **Environment recorded.** Every result stores the OS release, CPU count, clock
  source, kernel tick (`ClockPeriod`), scheduling policy actually applied, pinning
  and load. You can always tell two runs apart.

## Quick start (no QNX needed)

The probe also builds on Linux and macOS (QNX-only tests are skipped there), so
you can try the workflow and run the tests before setting up a target:

```bash
make            # build/host/rtprobe
make test       # C unit tests + end-to-end tests of the probe and the report
make qnx-check  # type-check the __QNX__ code paths against stub SDP headers
./build/host/rtprobe -n 20000 -L "my laptop" -o laptop.json
python3 tools/rtprobe_report.py laptop.json -o report.html
```

### Baseline: general-purpose OSes (the "before" picture)

[docs/sample/report.html](docs/sample/report.html) compares Linux (x86_64, 8 vCPU cloud
container) and macOS (arm64) with a 1 ms periodic timer and a 100 µs p99.9 budget:

| run | timer p50 | timer p99.9 | timer max | 100 µs budget |
|---|---:|---:|---:|---|
| Linux, idle | 60 µs | 98 µs | 2.6 ms | pass (p99.9) |
| Linux, 8 CPU hog threads | 59 µs | **6.2 ms** | **20.4 ms** | **fail** |
| macOS, idle | 214 µs | 663 µs | 1.9 ms | **fail** |

The median barely moves under load, but the tail grows 60×. That tail is what
a hard real-time OS has to remove, and it's what rtprobe measures on QNX.

## Building for QNX 8.0

1. Get QNX SDP 8.0 free for non-commercial use through
   [QNX Everywhere](https://qnx.software/en/developers/get-started/qnx-everywhere),
   and install it on a Linux or Windows host. The SDP has no macOS host
   build, so on a Mac use a Linux VM.
2. Source the SDP environment and cross-compile:

   ```bash
   source ~/qnx800/qnxsdp-env.sh
   make qnx                    # aarch64le: Raspberry Pi 5, QEMU aarch64
   make qnx QNX_ARCH=x86_64    # x86_64: QEMU x86_64
   ```

   This uses the SDP's `qcc` driver (`qcc -Vgcc_ntoaarch64le ...`) and produces
   `build/qnx-<arch>/rtprobe`.

3. Bring up a target. For a QEMU VM, use the `mkqnximage` tool from the SDP; see the
   [QNX SDP 8.0 Quick Start Guide](https://www.qnx.com/developers/docs/8.0/com.qnx.doc.qnxsdp.quickstart/topic/about.html).
   For a Raspberry Pi 5, use the QNX Everywhere Pi image. Either way, you need
   SSH access as root (or as a user allowed to use `SCHED_FIFO`).

4. Run it and fetch the results:

   ```bash
   scripts/run-on-target.sh root@<target-ip> idle   -n 100000 -p 50 -c 1 -m
   scripts/run-on-target.sh root@<target-ip> loaded -n 100000 -p 50 -c 1 -m -l 4
   python3 tools/rtprobe_report.py results/*.json -o report.html
   ```

## Options

```
-t LIST   tests, comma separated: timer,msg,pulse,pipe or all (default all)
-n N      samples per test (default 10000)
-w N      warm-up iterations discarded first (default 100)
-i US     timer period / IPC pacing in us (timer default 1000, IPC default 0 = back-to-back)
-p PRIO   run measuring thread SCHED_FIFO at PRIO (default: unchanged)
-c CPU    pin measuring thread to CPU (QNX runmask)
-l N      start N low-priority CPU/memory hog threads during the run
-m        lock memory with mlockall() (recommended on the target; needs root
          or a large RLIMIT_MEMLOCK)
-s BYTES  IPC payload size (default 64)
-b NS     histogram bucket width in ns (default 1000)
-r US     histogram range in us; slower samples go to overflow (default 20000)
-k US     set the kernel tick with ClockPeriod() before running (QNX, root)
-L TEXT   label stored in the results (e.g. "rpi5 idle")
-o FILE   write JSON results to FILE (default: stdout)
-q        no human summary on stderr
```

Exit status: 0 = all requested tests ran, 1 = a test failed or was unsupported,
2 = bad arguments.

### Reading timer results on QNX

Timer expirations on QNX are serviced on kernel clock ticks. The tick length is
recorded in each result as `tick_ns`. If your period isn't a multiple of the
tick, or the tick is coarse, timer latency includes up to one tick of
quantization. This is configuration, not jitter. Compare runs at the same tick,
or set one explicitly with `-k` (it calls `ClockPeriod()`, which needs privileges).
The `msg` and `pulse` tests don't depend on the tick.

## Report and CI gate

`tools/rtprobe_report.py` needs only the Python 3.8+ standard library.

```bash
# compare runs side by side (one line per file on each chart)
python3 tools/rtprobe_report.py idle.json loaded.json -o report.html

# latency budgets: TEST:METRIC=MICROSECONDS, metric = min|p50|p90|p99|p999|p9999|max|mean
python3 tools/rtprobe_report.py loaded.json --budget timer:p999=50 --budget msg:max=25

# markdown table, e.g. for a GitHub job summary or a PR comment
python3 tools/rtprobe_report.py loaded.json --markdown >> "$GITHUB_STEP_SUMMARY"
```

The HTML report is one self-contained file with no external assets. It includes:
- an environment table
- budget results
- per-test statistics
- an **exceedance plot**: the fraction of samples slower than x, on log/log axes.
  A deterministic system drops off a cliff; a best-effort one trails off to
  the right.
- per-run histograms

Exit status: 0 = all budgets met, 1 = a budget was exceeded (or its test is
missing), 2 = bad input.

A typical regression gate on real hardware: a lab runner with SSH access to a
QNX target runs `make qnx`, then `scripts/run-on-target.sh`, then the report with
`--budget`. A change that adds latency then fails the build.

## Layout

```
src/main.c            CLI, JSON output
src/rtp_tests.c       timer / msg / pulse / pipe tests, load generator
src/rtp_hist.c        fixed-memory histogram + quantiles
src/rtp_platform.c    QNX kernel APIs with POSIX fallbacks
tools/rtprobe_report.py  host report + budget gate
scripts/run-on-target.sh deploy, run, fetch over SSH
tests/                C + Python tests; qnx_stub/ headers for `make qnx-check`
```

## Status and limitations

- Built and tested with the POSIX fallbacks on macOS (arm64) and Ubuntu 24.04 (x86_64). The `__QNX__` code
  paths type-check against stub headers that mirror the SDP 8.0 prototypes
  (`make qnx-check`). **They have not yet been compiled with `qcc` or run on a
  QNX target.** That's the next step, and it needs the SDP.
- `pulse` measures delivery at the sender's priority. On a single CPU, the
  receiver runs once the sender blocks, so the number includes that hand-off.
- `-c` CPU pinning is implemented for QNX only.

## License

Apache-2.0
