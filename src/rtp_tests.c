#if defined(__QNX__)
#define _POSIX_C_SOURCE 200809L
#define _QNX_SOURCE /* keep Neutrino extensions visible alongside POSIX */
#elif defined(__APPLE__)
#define _DARWIN_C_SOURCE
#else
#define _POSIX_C_SOURCE 200809L
#endif
#include "rtp_tests.h"

#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "rtp_platform.h"

#if defined(__QNX__)
#include <semaphore.h>
#include <sys/neutrino.h>
#endif

volatile sig_atomic_t rtp_stop = 0;

#define RTP_MAX_MSG 65536
#define RTP_STACK (128u * 1024) /* small fixed stacks: cheap to lock with mlockall */

/* Create a helper thread with a small explicit stack. Default stacks are
 * often 8 MB; under mlockall(MCL_FUTURE) each must be locked, which fails
 * with EAGAIN against a modest RLIMIT_MEMLOCK. */
static int spawn(pthread_t *tid, void *(*fn)(void *), void *arg)
{
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, RTP_STACK);
    int rc = pthread_create(tid, &attr, fn, arg);
    pthread_attr_destroy(&attr);
    return rc;
}

/* Sleep until the next pacing slot, if pacing is enabled. */
static void pace(uint64_t period_ns, uint64_t *next)
{
    if (!period_ns)
        return;
    *next += period_ns;
    uint64_t now = rtp_mono_ns();
    if (*next < now) /* fell behind: resynchronise instead of bursting */
        *next = now + period_ns;
    rtp_sleep_until_ns(*next);
}

/* ------------------------------------------------------------------ timer */

int rtp_run_timer(const rtp_cfg_t *cfg, rtp_hist_t *h)
{
    if (!cfg->period_ns)
        return EINVAL;
    uint64_t next = rtp_mono_ns() + cfg->period_ns;
    uint64_t total = cfg->warmup + cfg->samples;

    for (uint64_t i = 0; i < total && !rtp_stop; i++) {
        int rc = rtp_sleep_until_ns(next);
        uint64_t now = rtp_mono_ns();
        if (rc)
            return rc;
        if (i >= cfg->warmup)
            rtp_hist_add(h, now > next ? now - next : 0);
        next += cfg->period_ns;
        if (next <= now) /* overrun: skip missed slots, keep the phase */
            next += ((now - next) / cfg->period_ns + 1) * cfg->period_ns;
    }
    return 0;
}

/* ------------------------------------------------------------------- pipe */

typedef struct {
    int rfd, wfd;
    size_t bytes;
} pipe_srv_t;

static int read_full(int fd, void *buf, size_t n)
{
    char *p = buf;
    while (n) {
        ssize_t r = read(fd, p, n);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return -1;
        p += r;
        n -= (size_t)r;
    }
    return 0;
}

static int write_full(int fd, const void *buf, size_t n)
{
    const char *p = buf;
    while (n) {
        ssize_t r = write(fd, p, n);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return -1;
        p += r;
        n -= (size_t)r;
    }
    return 0;
}

static void *pipe_server(void *arg)
{
    pipe_srv_t *s = arg;
    char *buf = malloc(s->bytes);
    if (!buf)
        return NULL;
    while (read_full(s->rfd, buf, s->bytes) == 0)
        if (write_full(s->wfd, buf, s->bytes) != 0)
            break;
    free(buf);
    return NULL;
}

int rtp_run_pipe(const rtp_cfg_t *cfg, rtp_hist_t *h)
{
    if (cfg->msg_bytes == 0 || cfg->msg_bytes > RTP_MAX_MSG)
        return EINVAL;
    int to_srv[2], to_cli[2];
    if (pipe(to_srv) || pipe(to_cli))
        return errno;

    pipe_srv_t srv = {to_srv[0], to_cli[1], cfg->msg_bytes};
    pthread_t tid;
    int rc = spawn(&tid, pipe_server, &srv);
    if (rc)
        return rc;

    char *buf = calloc(1, cfg->msg_bytes);
    uint64_t next = rtp_mono_ns();
    uint64_t total = cfg->warmup + cfg->samples;
    rc = buf ? 0 : ENOMEM;

    for (uint64_t i = 0; i < total && !rtp_stop && !rc; i++) {
        pace(cfg->period_ns, &next);
        uint64_t t0 = rtp_now_ns();
        if (write_full(to_srv[1], buf, cfg->msg_bytes) ||
            read_full(to_cli[0], buf, cfg->msg_bytes)) {
            rc = EIO;
            break;
        }
        uint64_t t1 = rtp_now_ns();
        if (i >= cfg->warmup)
            rtp_hist_add(h, t1 - t0);
    }

    close(to_srv[1]); /* server sees EOF and exits */
    pthread_join(tid, NULL);
    close(to_srv[0]);
    close(to_cli[0]);
    close(to_cli[1]);
    free(buf);
    return rc;
}

/* -------------------------------------------------- QNX message passing */

#if defined(__QNX__)

#define RTP_MSG_DATA 1
#define RTP_MSG_QUIT 2

typedef struct {
    uint16_t type;
    uint16_t pad;
} rtp_hdr_t;

typedef struct {
    int chid;
    size_t bytes;
} msg_srv_t;

static void *msg_server(void *arg)
{
    msg_srv_t *s = arg;
    char *buf = malloc(s->bytes);
    if (!buf)
        return NULL;
    for (;;) {
        long rcvid = MsgReceive(s->chid, buf, s->bytes, NULL);
        if (rcvid == -1)
            break;
        if (rcvid == 0) /* pulse: not expected here */
            continue;
        const rtp_hdr_t *hdr = (const rtp_hdr_t *)buf;
        if (hdr->type == RTP_MSG_QUIT) {
            MsgReply(rcvid, EOK, NULL, 0);
            break;
        }
        /* echo the payload back, like a resource manager returning data */
        MsgReply(rcvid, EOK, buf, s->bytes);
    }
    free(buf);
    return NULL;
}

int rtp_run_msg(const rtp_cfg_t *cfg, rtp_hist_t *h)
{
    size_t bytes = cfg->msg_bytes < sizeof(rtp_hdr_t) ? sizeof(rtp_hdr_t) : cfg->msg_bytes;
    if (bytes > RTP_MAX_MSG)
        return EINVAL;

    int chid = ChannelCreate(0);
    if (chid == -1)
        return errno;
    msg_srv_t srv = {chid, bytes};
    pthread_t tid;
    int rc = spawn(&tid, msg_server, &srv);
    if (rc) {
        ChannelDestroy(chid);
        return rc;
    }
    int coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
    if (coid == -1) {
        rc = errno;
        ChannelDestroy(chid);
        pthread_join(tid, NULL);
        return rc;
    }

    char *sbuf = calloc(1, bytes), *rbuf = calloc(1, bytes);
    rc = (sbuf && rbuf) ? 0 : ENOMEM;
    if (!rc)
        ((rtp_hdr_t *)sbuf)->type = RTP_MSG_DATA;

    uint64_t next = rtp_mono_ns();
    uint64_t total = cfg->warmup + cfg->samples;
    for (uint64_t i = 0; i < total && !rtp_stop && !rc; i++) {
        pace(cfg->period_ns, &next);
        uint64_t t0 = rtp_now_ns();
        long r = MsgSend(coid, sbuf, bytes, rbuf, bytes);
        uint64_t t1 = rtp_now_ns();
        if (r == -1) {
            rc = errno;
            break;
        }
        if (i >= cfg->warmup)
            rtp_hist_add(h, t1 - t0);
    }

    rtp_hdr_t quit = {RTP_MSG_QUIT, 0};
    MsgSend(coid, &quit, sizeof quit, NULL, 0);
    pthread_join(tid, NULL);
    ConnectDetach(coid);
    ChannelDestroy(chid);
    free(sbuf);
    free(rbuf);
    return rc;
}

typedef struct {
    int chid;
    sem_t ack;
    _Atomic uint64_t t_send;
    rtp_hist_t *h;
    uint64_t warmup;
} pulse_srv_t;

#define RTP_PULSE_DATA (_PULSE_CODE_MINAVAIL + 1)
#define RTP_PULSE_QUIT (_PULSE_CODE_MINAVAIL + 2)

static void *pulse_server(void *arg)
{
    pulse_srv_t *s = arg;
    struct _pulse p;
    uint64_t seen = 0;
    for (;;) {
        if (MsgReceivePulse(s->chid, &p, sizeof p, NULL) == -1)
            break;
        uint64_t t1 = rtp_now_ns();
        if (p.code == RTP_PULSE_QUIT)
            break;
        if (p.code == RTP_PULSE_DATA) {
            uint64_t t0 = atomic_load(&s->t_send);
            if (seen++ >= s->warmup)
                rtp_hist_add(s->h, t1 > t0 ? t1 - t0 : 0);
            sem_post(&s->ack);
        }
    }
    return NULL;
}

int rtp_run_pulse(const rtp_cfg_t *cfg, rtp_hist_t *h)
{
    pulse_srv_t srv;
    memset(&srv, 0, sizeof srv);
    srv.h = h;
    srv.warmup = cfg->warmup;
    if (sem_init(&srv.ack, 0, 0) == -1)
        return errno;
    srv.chid = ChannelCreate(0);
    if (srv.chid == -1) {
        int e = errno;
        sem_destroy(&srv.ack);
        return e;
    }
    pthread_t tid;
    int rc = spawn(&tid, pulse_server, &srv);
    if (rc) {
        ChannelDestroy(srv.chid);
        sem_destroy(&srv.ack);
        return rc;
    }
    int coid = ConnectAttach(0, 0, srv.chid, _NTO_SIDE_CHANNEL, 0);
    if (coid == -1) {
        rc = errno;
        ChannelDestroy(srv.chid);
        pthread_join(tid, NULL);
        sem_destroy(&srv.ack);
        return rc;
    }

    uint64_t next = rtp_mono_ns();
    uint64_t total = cfg->warmup + cfg->samples;
    for (uint64_t i = 0; i < total && !rtp_stop; i++) {
        pace(cfg->period_ns, &next);
        atomic_store(&srv.t_send, rtp_now_ns());
        /* priority -1: deliver at the sender's priority */
        if (MsgSendPulse(coid, -1, RTP_PULSE_DATA, (int)i) == -1) {
            rc = errno;
            break;
        }
        while (sem_wait(&srv.ack) == -1 && errno == EINTR)
            ;
    }

    MsgSendPulse(coid, -1, RTP_PULSE_QUIT, 0);
    pthread_join(tid, NULL);
    ConnectDetach(coid);
    ChannelDestroy(srv.chid);
    sem_destroy(&srv.ack);
    return rc;
}

#else /* !__QNX__ */

int rtp_run_msg(const rtp_cfg_t *cfg, rtp_hist_t *h)
{
    (void)cfg;
    (void)h;
    return ENOTSUP;
}

int rtp_run_pulse(const rtp_cfg_t *cfg, rtp_hist_t *h)
{
    (void)cfg;
    (void)h;
    return ENOTSUP;
}

#endif

/* ------------------------------------------------------------------- load */

#define RTP_MAX_LOAD 64
#define RTP_LOAD_BYTES (4u << 20) /* larger than most L2s: evicts caches */

static pthread_t g_load[RTP_MAX_LOAD];
static int g_nload;
static atomic_int g_load_run;
static atomic_int g_load_ready; /* threads that finished allocating */

static void *load_thread(void *arg)
{
    (void)arg;
    volatile unsigned char *mem = malloc(RTP_LOAD_BYTES);
    atomic_fetch_add(&g_load_ready, 1);
    if (!mem)
        return NULL;
    unsigned x = 1;
    while (atomic_load_explicit(&g_load_run, memory_order_relaxed)) {
        for (size_t i = 0; i < RTP_LOAD_BYTES; i += 64) {
            x = x * 1103515245u + 12345u;
            mem[i] = (unsigned char)x;
        }
    }
    free((void *)mem);
    return NULL;
}

int rtp_load_start(int n)
{
    if (n <= 0)
        return 0;
    if (n > RTP_MAX_LOAD)
        n = RTP_MAX_LOAD;
    atomic_store(&g_load_run, 1);
    atomic_store(&g_load_ready, 0);

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, RTP_STACK);
    struct sched_param sp;
    memset(&sp, 0, sizeof sp);
    sp.sched_priority = sched_get_priority_min(SCHED_OTHER);
    int explicit_ok = pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED) == 0 &&
                      pthread_attr_setschedpolicy(&attr, SCHED_OTHER) == 0 &&
                      pthread_attr_setschedparam(&attr, &sp) == 0;

    for (g_nload = 0; g_nload < n; g_nload++) {
        int rc = pthread_create(&g_load[g_nload], explicit_ok ? &attr : NULL, load_thread, NULL);
        if (rc && explicit_ok) /* fall back to defaults if refused */
            rc = spawn(&g_load[g_nload], load_thread, NULL);
        if (rc) {
            pthread_attr_destroy(&attr);
            rtp_load_stop();
            return rc;
        }
    }
    pthread_attr_destroy(&attr);
    /* wait until every hog has its buffer, so a later mlockall sees them */
    while (atomic_load(&g_load_ready) < g_nload)
        sched_yield();
    return 0;
}

void rtp_load_stop(void)
{
    atomic_store(&g_load_run, 0);
    for (int i = 0; i < g_nload; i++)
        pthread_join(g_load[i], NULL);
    g_nload = 0;
}
