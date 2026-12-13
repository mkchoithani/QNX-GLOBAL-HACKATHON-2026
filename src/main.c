/*
 * rtprobe - real-time latency & determinism profiler for QNX 8.0
 *
 *   rtprobe -t all -n 100000 -p 50 -c 1 -l 4 -o run.json
 *
 * Results go to a JSON file that tools/rtprobe_report.py turns into an HTML
 * report or checks against a latency budget in CI.
 */
#if defined(__QNX__)
#define _POSIX_C_SOURCE 200809L
#define _QNX_SOURCE /* keep Neutrino extensions visible alongside POSIX */
#elif defined(__APPLE__)
#define _DARWIN_C_SOURCE
#else
#define _POSIX_C_SOURCE 200809L
#endif

#include <errno.h>
#include <inttypes.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

#include "rtp_hist.h"
#include "rtp_platform.h"
#include "rtp_tests.h"

#define RTPROBE_VERSION "0.1.0"

typedef int (*test_fn)(const rtp_cfg_t *, rtp_hist_t *);

typedef struct {
    const char *name;
    test_fn fn;
    const char *what;
} test_def_t;

static const test_def_t TESTS[] = {
    {"timer", rtp_run_timer, "periodic absolute-timer wakeup latency"},
    {"msg", rtp_run_msg, "QNX MsgSend/MsgReceive/MsgReply round trip"},
    {"pulse", rtp_run_pulse, "QNX pulse one-way delivery latency"},
    {"pipe", rtp_run_pipe, "POSIX pipe ping-pong round trip"},
};
#define NTESTS (sizeof TESTS / sizeof TESTS[0])

typedef struct {
    const char *tests;
    const char *out;
    const char *label;
    uint64_t samples;
    uint64_t warmup;
    uint64_t interval_us;
    int interval_set;
    int prio;
    int cpu;
    int load;
    uint64_t bucket_ns;
    uint64_t range_us;
    size_t msg_bytes;
    uint64_t tick_us;
    int quiet;
    int lock_mem;
} opts_t;

static void usage(FILE *f)
{
    fprintf(f,
            "rtprobe " RTPROBE_VERSION " - real-time latency profiler for QNX 8.0\n\n"
            "usage: rtprobe [options]\n"
            "  -t LIST   tests, comma separated: timer,msg,pulse,pipe or all (default all)\n"
            "  -n N      samples per test (default 10000)\n"
            "  -w N      warm-up iterations discarded first (default 100)\n"
            "  -i US     timer period / IPC pacing in us (timer default 1000,\n"
            "            IPC default 0 = back-to-back)\n"
            "  -p PRIO   run measuring thread SCHED_FIFO at PRIO (default: unchanged)\n"
            "  -c CPU    pin measuring thread to CPU (QNX runmask)\n"
            "  -l N      start N low-priority CPU/memory hog threads during the run\n"
            "  -m        lock memory with mlockall() so the run never page-faults\n"
            "            (recommended on the target; needs root or a large RLIMIT_MEMLOCK)\n"
            "  -s BYTES  IPC payload size (default 64)\n"
            "  -b NS     histogram bucket width in ns (default 1000)\n"
            "  -r US     histogram range in us; slower samples go to overflow (default 20000)\n"
            "  -k US     set the kernel tick with ClockPeriod() before running (QNX, root)\n"
            "  -L TEXT   label stored in the results (e.g. \"rpi5 idle\")\n"
            "  -o FILE   write JSON results to FILE (default: stdout)\n"
            "  -q        no human summary on stderr\n"
            "  -h        this help\n");
}

static int parse_u64(const char *s, uint64_t *v)
{
    char *end;
    errno = 0;
    unsigned long long x = strtoull(s, &end, 10);
    if (errno || *s == '\0' || *end != '\0' || *s == '-')
        return -1;
    *v = x;
    return 0;
}

static int parse_int(const char *s, int *v)
{
    char *end;
    errno = 0;
    long x = strtol(s, &end, 10);
    if (errno || *s == '\0' || *end != '\0' || x < -1000000 || x > 1000000)
        return -1;
    *v = (int)x;
    return 0;
}

static int parse_opts(int argc, char **argv, opts_t *o)
{
    memset(o, 0, sizeof *o);
    o->tests = "all";
    o->samples = 10000;
    o->warmup = 100;
    o->cpu = -1;
    o->bucket_ns = 1000;
    o->range_us = 20000;
    o->msg_bytes = 64;

    int c;
    uint64_t u;
    while ((c = getopt(argc, argv, "t:n:w:i:p:c:l:ms:b:r:k:L:o:qh")) != -1) {
        switch (c) {
        case 't': o->tests = optarg; break;
        case 'n': if (parse_u64(optarg, &o->samples) || !o->samples) goto bad; break;
        case 'w': if (parse_u64(optarg, &o->warmup)) goto bad; break;
        case 'i': if (parse_u64(optarg, &o->interval_us)) goto bad; o->interval_set = 1; break;
        case 'p': if (parse_int(optarg, &o->prio) || o->prio < 1) goto bad; break;
        case 'c': if (parse_int(optarg, &o->cpu) || o->cpu < 0) goto bad; break;
        case 'l': if (parse_int(optarg, &o->load) || o->load < 0) goto bad; break;
        case 's': if (parse_u64(optarg, &u) || !u || u > 65536) goto bad; o->msg_bytes = (size_t)u; break;
        case 'b': if (parse_u64(optarg, &o->bucket_ns) || !o->bucket_ns) goto bad; break;
        case 'r': if (parse_u64(optarg, &o->range_us) || !o->range_us) goto bad; break;
        case 'k': if (parse_u64(optarg, &o->tick_us) || !o->tick_us) goto bad; break;
        case 'L': o->label = optarg; break;
        case 'o': o->out = optarg; break;
        case 'q': o->quiet = 1; break;
        case 'm': o->lock_mem = 1; break;
        case 'h': usage(stdout); exit(0);
        default: usage(stderr); return -1;
        }
        continue;
    bad:
        fprintf(stderr, "rtprobe: bad value for -%c: %s\n", c, optarg);
        return -1;
    }
    if (o->range_us * 1000 / o->bucket_ns > 50u * 1000 * 1000) {
        fprintf(stderr, "rtprobe: -r/-b gives too many buckets (max 50M)\n");
        return -1;
    }
    return 0;
}

static int test_selected(const char *list, const char *name)
{
    if (strcmp(list, "all") == 0)
        return 1;
    size_t n = strlen(name);
    for (const char *p = list; *p;) {
        const char *e = strchr(p, ',');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        if (len == n && strncmp(p, name, n) == 0)
            return 1;
        if (!e)
            break;
        p = e + 1;
    }
    return 0;
}

static int validate_tests(const char *list)
{
    if (strcmp(list, "all") == 0)
        return 0;
    for (const char *p = list; *p;) {
        const char *e = strchr(p, ',');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        int ok = 0;
        for (size_t i = 0; i < NTESTS; i++)
            if (strlen(TESTS[i].name) == len && strncmp(p, TESTS[i].name, len) == 0)
                ok = 1;
        if (!ok) {
            fprintf(stderr, "rtprobe: unknown test '%.*s'\n", (int)len, p);
            return -1;
        }
        if (!e)
            break;
        p = e + 1;
    }
    return 0;
}

static void json_str(FILE *f, const char *s)
{
    fputc('"', f);
    for (; s && *s; s++) {
        unsigned char ch = (unsigned char)*s;
        if (ch == '"' || ch == '\\')
            fprintf(f, "\\%c", ch);
        else if (ch < 0x20)
            fprintf(f, "\\u%04x", ch);
        else
            fputc(ch, f);
    }
    fputc('"', f);
}

static void on_sigint(int sig)
{
    (void)sig;
    rtp_stop = 1;
}

static void human_summary(const char *name, const rtp_hist_t *h)
{
    fprintf(stderr,
            "  %-6s n=%-8" PRIu64 " min=%8.2f  p50=%8.2f  p99=%8.2f  p99.9=%8.2f  max=%9.2f us%s\n",
            name, h->n, (h->n ? h->min_ns : 0) / 1e3, rtp_hist_quantile(h, 0.5) / 1e3,
            rtp_hist_quantile(h, 0.99) / 1e3, rtp_hist_quantile(h, 0.999) / 1e3,
            h->max_ns / 1e3, rtp_hist_overflow(h) ? "  (overflow!)" : "");
}

int main(int argc, char **argv)
{
    opts_t o;
    if (parse_opts(argc, argv, &o) || validate_tests(o.tests))
        return 2;

    rtp_platform_init();
    signal(SIGINT, on_sigint);

    FILE *out = stdout;
    if (o.out && !(out = fopen(o.out, "w"))) {
        fprintf(stderr, "rtprobe: cannot open %s: %s\n", o.out, strerror(errno));
        return 2;
    }

    /* --- environment setup; each failure is reported, not fatal ---- */
    int rc;
    if (o.tick_us && (rc = rtp_set_tick_ns(o.tick_us * 1000)))
        fprintf(stderr, "rtprobe: warning: ClockPeriod(%" PRIu64 "us): %s\n", o.tick_us,
                strerror(rc));
    /* load threads first, so their buffers exist before memory is locked */
    if ((rc = rtp_load_start(o.load))) {
        fprintf(stderr, "rtprobe: cannot start load threads: %s\n", strerror(rc));
        return 1;
    }
    int mem_locked = 0;
    if (o.lock_mem) {
        if ((rc = rtp_lock_memory()))
            fprintf(stderr, "rtprobe: warning: mlockall: %s (run as root?)\n", strerror(rc));
        else
            mem_locked = 1;
    }
    int prio_ok = 0, pinned = 0;
    if (o.prio) {
        if ((rc = rtp_set_fifo(o.prio)))
            fprintf(stderr, "rtprobe: warning: SCHED_FIFO %d refused: %s (run as root?)\n",
                    o.prio, strerror(rc));
        else
            prio_ok = 1;
    }
    if (o.cpu >= 0) {
        if ((rc = rtp_pin_cpu(o.cpu)))
            fprintf(stderr, "rtprobe: warning: pin to CPU %d: %s\n", o.cpu, strerror(rc));
        else
            pinned = 1;
    }

    struct utsname un;
    memset(&un, 0, sizeof un);
    uname(&un);

    /* --- header ---------------------------------------------------- */
    fprintf(out, "{\"tool\":\"rtprobe\",\"version\":\"" RTPROBE_VERSION "\",\"label\":");
    json_str(out, o.label ? o.label : "");
    fprintf(out, ",\"timestamp\":%lld,\"platform\":{\"os\":", (long long)time(NULL));
    json_str(out, un.sysname);
    fprintf(out, ",\"release\":");
    json_str(out, un.release);
    fprintf(out, ",\"machine\":");
    json_str(out, un.machine);
    fprintf(out, ",\"cpus\":%d,\"clock\":", rtp_num_cpus());
    json_str(out, rtp_clock_name());
    fprintf(out,
            ",\"cycles_per_sec\":%" PRIu64 ",\"tick_ns\":%" PRIu64
            "},\"setup\":{\"priority\":%d,\"priority_applied\":%s,\"cpu\":%d,\"pinned\":%s,"
            "\"memory_locked\":%s,\"load_threads\":%d},\"runs\":[",
            rtp_cycles_per_sec(), rtp_tick_ns(), o.prio, prio_ok ? "true" : "false", o.cpu,
            pinned ? "true" : "false", mem_locked ? "true" : "false", o.load);

    if (!o.quiet)
        fprintf(stderr, "rtprobe %s on %s %s (%s), %d CPUs, clock %s, prio %s, load %d\n",
                RTPROBE_VERSION, un.sysname, un.release, un.machine, rtp_num_cpus(),
                rtp_clock_name(), prio_ok ? "FIFO" : "default", o.load);

    int first = 1, failures = 0;
    for (size_t i = 0; i < NTESTS && !rtp_stop; i++) {
        const test_def_t *t = &TESTS[i];
        if (!test_selected(o.tests, t->name))
            continue;

        rtp_cfg_t cfg = {o.samples, o.warmup, 0, o.msg_bytes};
        if (strcmp(t->name, "timer") == 0)
            cfg.period_ns = (o.interval_set ? o.interval_us : 1000) * 1000;
        else
            cfg.period_ns = o.interval_us * 1000;

        rtp_hist_t h;
        if (rtp_hist_init(&h, o.bucket_ns, o.range_us * 1000)) {
            fprintf(stderr, "rtprobe: out of memory for histogram\n");
            return 1;
        }
        rc = t->fn(&cfg, &h);
        if (rc == ENOTSUP) {
            if (strcmp(o.tests, "all") != 0) {
                fprintf(stderr, "rtprobe: test '%s' needs QNX; skipped\n", t->name);
                failures++;
            }
            rtp_hist_free(&h);
            continue;
        }
        if (rc) {
            fprintf(stderr, "rtprobe: test '%s' failed: %s\n", t->name, strerror(rc));
            failures++;
            rtp_hist_free(&h);
            continue;
        }
        if (!o.quiet)
            human_summary(t->name, &h);

        fprintf(out, "%s{\"test\":\"%s\",\"description\":", first ? "" : ",", t->name);
        json_str(out, t->what);
        fprintf(out,
                ",\"config\":{\"samples\":%" PRIu64 ",\"warmup\":%" PRIu64
                ",\"period_ns\":%" PRIu64 ",\"msg_bytes\":%zu},\"stats\":",
                cfg.samples, cfg.warmup, cfg.period_ns, cfg.msg_bytes);
        rtp_hist_write_stats_json(&h, out);
        fprintf(out, ",\"histogram\":");
        rtp_hist_write_buckets_json(&h, out);
        fprintf(out, "}");
        first = 0;
        rtp_hist_free(&h);
    }
    fprintf(out, "],\"interrupted\":%s}\n", rtp_stop ? "true" : "false");

    rtp_load_stop();
    if (out != stdout)
        fclose(out);
    return failures ? 1 : 0;
}
