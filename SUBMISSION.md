# rtprobe — prove your real-time guarantees, in CI

**Category:** 4. Developer Tooling & Host Tools
**Repository:** https://github.com/mkchoithani/QNX-GLOBAL-HACKATHON-2026

## Tagline

A latency and determinism profiler for QNX 8.0 that turns "it's real-time" into
numbers you can gate a pull request on.

## Inspiration

QNX's promise is about *when* your code runs, not just *that* it runs. Yet most
teams check timing by eye, once, on a bench. If a change adds 30 µs to a control
loop's worst case, nobody notices until it shows up in the field. We wanted a tool
that measures QNX's timing guarantees on your own target and your own
configuration, and fails the build when they regress.

## What it does

rtprobe has two halves.

**On the target (C, runs on QNX 8.0):** four microbenchmarks, each run idle or
under load (`-l N` starts low-priority threads that thrash the CPU and caches):

| test    | measures                                        | QNX APIs |
|---------|-------------------------------------------------|----------|
| `timer` | periodic absolute-timer wakeup latency          | `clock_nanosleep(TIMER_ABSTIME)`, `ClockPeriod` |
| `msg`   | native message-passing round trip               | `ChannelCreate`, `MsgSend`, `MsgReceive`, `MsgReply` |
| `pulse` | one-way pulse delivery to a blocked thread      | `MsgSendPulse`, `MsgReceivePulse` |
| `pipe`  | POSIX pipe round trip, as a baseline            | `pipe`, `read`, `write` |

Timestamps come from `ClockCycles()`, scaled by the syspage's `cycles_per_sec`.
Each run records a full latency histogram (p50 up to p99.99 and the worst case),
not an average. Nothing is allocated while measuring. Memory can be locked
(`-m`), and the measuring thread runs `SCHED_FIFO` and can be pinned to a core.
Every result also records its environment: kernel tick, CPU count, priority
actually applied, and load.

**On the host (Python, standard library only):**
- a self-contained HTML report comparing runs side by side (idle vs. load,
  QNX vs. Linux), with exceedance plots that make tail latency obvious
- a CI gate, e.g. `--budget msg:p999=50`, that exits non-zero when a budget is
  blown
- Markdown output for PR comments and job summaries
- `run-on-target.sh` to deploy and run over SSH, and `qnx-qemu-autorun.sh` to build
  a QNX QEMU image with rtprobe inside it, boot it and collect results over the
  serial console. The QEMU route needs no KVM and no bridged networking, so it
  runs in cloud containers and CI.

## Results on QNX 8.0

Built with the SDP 8.0 `qcc` for x86_64 and aarch64le (no warnings). Run on a
QNX 8.0 x86_64 image built with `mkqnximage` and booted under QEMU, 20,000
samples per test, `SCHED_FIFO` 50, memory locked.

| µs                 | idle p99.9 | 4 CPU hogs p99.9 | 4 hogs worst case |
|--------------------|-----------:|-----------------:|------------------:|
| `msg` round trip   | 74         | **49**           | 89                |
| `pulse` delivery   | 57         | **42**           | 108               |
| `pipe` round trip  | 358        | 549              | 719               |

- **QNX IPC stays bounded under load.** With 4 CPU hogs running, `msg` and `pulse`
  tails didn't grow. Their spread tightened (`msg` stddev went from 8.5 to 2.1 µs),
  because the FIFO client and the priority-inheriting server preempt the hogs.
- **Native messaging beats POSIX pipes by about 7×** at the median.
- **For contrast, Linux on the same cloud host:** timer p99.9 went from 98 µs idle
  to **6.2 ms** with 8 hogs, with a worst case of **20.4 ms**.
- **rtprobe surfaced a configuration effect:** with a 1 ms period on the default
  1 ms tick, timer wakeups land about one tick late. That's tick quantization, not
  jitter. rtprobe records `tick_ns`, so the cause is visible rather than mistaken
  for a scheduling problem.

These QNX runs are under QEMU software emulation, so absolute numbers are
indicative. The relative behaviour is the finding.

## How we built it

- **C11, one portable codebase.** `#ifdef __QNX__` selects the Neutrino kernel
  APIs, with POSIX fallbacks, so the tool and its tests also build on Linux and
  macOS.
- **Tests on every platform.** C unit tests for the histogram and quantile math,
  end-to-end tests of the probe and the report, and a `make qnx-check` target
  that type-checks the QNX code paths against stub headers on hosts without the
  SDP.
- **Cross-compiled with the real toolchain.** Built with QNX SDP 8.0 `qcc` on an
  Ubuntu cloud machine. The QNX image is made with `mkqnximage` snippets
  (`system_files.custom`, `post_start.custom`), and results come back over the
  serial console.

## Challenges

- **Thread creation failed with `EAGAIN` under locked memory.** With
  `mlockall(MCL_FUTURE)`, every default 8 MB thread stack must be locked, which
  breaks under a modest `RLIMIT_MEMLOCK`. That's common in containers, and on
  targets run as a non-root user. Helper threads now use fixed 128 KB stacks,
  load threads allocate before memory is locked, locking is opt-in, and a
  regression test covers it.
- **No KVM and no `/dev/net/tun` in the cloud container.** `mkqnximage --run`
  needs bridged networking, and `sshd` crashed under emulation. So we baked
  rtprobe into the image and read results from the serial console, which turned
  out to be a cleaner, CI-friendly pattern.
- **Honest statistics.** Quantiles that land in the overflow bucket are judged by
  the worst sample, never interpolated, so the CI gate can't pass on a guess.

## What we learned

- Priority inheritance in QNX message passing is visible in the data: server
  work runs at the client's priority, so background load barely touches the IPC
  tail.
- A clean median hides everything. The Linux timer's median barely moved under
  load while its p99.9 grew 60×.
- Kernel tick configuration dominates timer results. Any timer benchmark should
  report it.

## What's next

- Run on a Raspberry Pi 5 running QNX: the aarch64 build is ready.
- Add an interrupt-latency test using `InterruptAttachEvent`, and a
  `-k`/tick-size sweep.
- Package rtprobe as a GitHub Action against a self-hosted QNX runner.

## Built with

C11 · QNX SDP 8.0 (`qcc`, `mkqnximage`) · QNX Neutrino kernel APIs · QEMU ·
Python 3 (standard library) · GitHub Actions
