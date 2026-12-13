/*
 * rtprobe - real-time latency & determinism profiler for QNX 8.0
 *
 * Platform abstraction. On QNX (__QNX__) we use the native kernel APIs:
 * ClockCycles() for timestamps, ClockPeriod() for the tick, ThreadCtl() for
 * CPU affinity and the syspage for CPU count. Elsewhere we fall back to
 * POSIX so the tool and its tests can be developed on Linux/macOS hosts.
 */
#ifndef RTP_PLATFORM_H
#define RTP_PLATFORM_H

#include <stdint.h>

/* Initialise timestamp source (must be called once before rtp_now_ns). */
void rtp_platform_init(void);

/* Monotonic timestamp in nanoseconds from the best source available. */
uint64_t rtp_now_ns(void);

/* CLOCK_MONOTONIC in ns: same clock domain as rtp_sleep_until_ns(). */
uint64_t rtp_mono_ns(void);

/* Sleep until an absolute CLOCK_MONOTONIC time in ns. */
int rtp_sleep_until_ns(uint64_t abs_ns);

/* Make the calling thread SCHED_FIFO at prio. Returns 0 or errno. */
int rtp_set_fifo(int prio);

/* Pin calling thread to one CPU. Returns 0, or ENOTSUP where unsupported. */
int rtp_pin_cpu(int cpu);

/* Lock all current and future memory (avoid page faults). 0 or errno. */
int rtp_lock_memory(void);

/* Kernel tick in ns (QNX ClockPeriod), 0 if unknown. */
uint64_t rtp_tick_ns(void);

/* Set kernel tick (QNX ClockPeriod, needs privileges). 0 or errno. */
int rtp_set_tick_ns(uint64_t ns);

/* Number of online CPUs. */
int rtp_num_cpus(void);

/* Human-readable timestamp source name. */
const char *rtp_clock_name(void);

/* Cycles per second of the timestamp source (0 when ns clock is used). */
uint64_t rtp_cycles_per_sec(void);

#endif
