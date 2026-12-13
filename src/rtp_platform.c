#if defined(__QNX__)
#define _POSIX_C_SOURCE 200809L
#define _QNX_SOURCE /* keep Neutrino extensions visible alongside POSIX */
#elif defined(__APPLE__)
#define _DARWIN_C_SOURCE
#else
#define _POSIX_C_SOURCE 200809L
#endif
#include "rtp_platform.h"

#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#if defined(__QNX__)
#include <sys/neutrino.h>
#include <sys/syspage.h>
#endif

#define NSEC_PER_SEC 1000000000ULL

static uint64_t g_cps; /* cycles per second, QNX only */

void rtp_platform_init(void)
{
#if defined(__QNX__)
    g_cps = SYSPAGE_ENTRY(qtime)->cycles_per_sec;
#else
    g_cps = 0;
#endif
}

uint64_t rtp_mono_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * NSEC_PER_SEC + (uint64_t)ts.tv_nsec;
}

uint64_t rtp_now_ns(void)
{
#if defined(__QNX__)
    if (g_cps) {
        uint64_t c = ClockCycles();
        /* split to avoid 64-bit overflow of c * 1e9 */
        return (c / g_cps) * NSEC_PER_SEC + ((c % g_cps) * NSEC_PER_SEC) / g_cps;
    }
#endif
    return rtp_mono_ns();
}

int rtp_sleep_until_ns(uint64_t abs_ns)
{
    struct timespec ts;
#if defined(__APPLE__)
    /* macOS has no clock_nanosleep: emulate with relative nanosleep. */
    for (;;) {
        uint64_t now = rtp_mono_ns();
        if (now >= abs_ns)
            return 0;
        uint64_t d = abs_ns - now;
        ts.tv_sec = (time_t)(d / NSEC_PER_SEC);
        ts.tv_nsec = (long)(d % NSEC_PER_SEC);
        if (nanosleep(&ts, NULL) == 0)
            return 0;
        if (errno != EINTR)
            return errno;
    }
#else
    ts.tv_sec = (time_t)(abs_ns / NSEC_PER_SEC);
    ts.tv_nsec = (long)(abs_ns % NSEC_PER_SEC);
    int rc;
    while ((rc = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL)) == EINTR)
        ;
    return rc;
#endif
}

int rtp_set_fifo(int prio)
{
    struct sched_param sp;
    memset(&sp, 0, sizeof sp);
    sp.sched_priority = prio;
    return pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
}

int rtp_pin_cpu(int cpu)
{
#if defined(__QNX__)
    if (cpu < 0 || cpu >= 32)
        return EINVAL;
    unsigned mask = 1u << cpu;
    if (ThreadCtl(_NTO_TCTL_RUNMASK, (void *)(uintptr_t)mask) == -1)
        return errno;
    return 0;
#else
    (void)cpu;
    return ENOTSUP;
#endif
}

int rtp_lock_memory(void)
{
#if defined(__APPLE__)
    return ENOTSUP;
#else
    if (mlockall(MCL_CURRENT | MCL_FUTURE) == -1)
        return errno;
    return 0;
#endif
}

uint64_t rtp_tick_ns(void)
{
#if defined(__QNX__)
    struct _clockperiod cp;
    if (ClockPeriod(CLOCK_REALTIME, NULL, &cp, 0) == 0)
        return cp.nsec;
#endif
    return 0;
}

int rtp_set_tick_ns(uint64_t ns)
{
#if defined(__QNX__)
    struct _clockperiod cp;
    memset(&cp, 0, sizeof cp);
    cp.nsec = (unsigned long)ns;
    cp.fract = 0;
    if (ClockPeriod(CLOCK_REALTIME, &cp, NULL, 0) == -1)
        return errno;
    return 0;
#else
    (void)ns;
    return ENOTSUP;
#endif
}

int rtp_num_cpus(void)
{
#if defined(__QNX__)
    return _syspage_ptr->num_cpu;
#else
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (int)n : 1;
#endif
}

const char *rtp_clock_name(void)
{
#if defined(__QNX__)
    return g_cps ? "ClockCycles" : "CLOCK_MONOTONIC";
#else
    return "CLOCK_MONOTONIC";
#endif
}

uint64_t rtp_cycles_per_sec(void)
{
    return g_cps;
}
