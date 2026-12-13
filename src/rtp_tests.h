#ifndef RTP_TESTS_H
#define RTP_TESTS_H

#include <signal.h>
#include <stddef.h>
#include <stdint.h>

#include "rtp_hist.h"

typedef struct {
    uint64_t samples;     /* measured iterations */
    uint64_t warmup;      /* discarded iterations before measuring */
    uint64_t period_ns;   /* timer period; pacing for IPC tests (0 = back-to-back) */
    size_t msg_bytes;     /* IPC payload size */
} rtp_cfg_t;

/* Set by SIGINT handler: tests stop early and report what they have. */
extern volatile sig_atomic_t rtp_stop;

/* Wakeup latency of an absolute periodic timer (cyclictest-style). */
int rtp_run_timer(const rtp_cfg_t *cfg, rtp_hist_t *h);

/* Round trip of QNX native message passing: MsgSend -> MsgReceive -> MsgReply.
 * Returns ENOTSUP on non-QNX hosts. */
int rtp_run_msg(const rtp_cfg_t *cfg, rtp_hist_t *h);

/* One-way latency of a QNX pulse (MsgSendPulse -> MsgReceivePulse).
 * Returns ENOTSUP on non-QNX hosts. */
int rtp_run_pulse(const rtp_cfg_t *cfg, rtp_hist_t *h);

/* Round trip over a pair of POSIX pipes, for comparison with msg. */
int rtp_run_pipe(const rtp_cfg_t *cfg, rtp_hist_t *h);

/* Background CPU/memory hogs at the lowest normal priority. */
int  rtp_load_start(int nthreads);
void rtp_load_stop(void);

#endif
