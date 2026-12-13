/* Minimal stand-in for <sys/neutrino.h>, matching QNX SDP 8.0 signatures.
 * Used only by `make qnx-check` to syntax-check the __QNX__ code paths on a
 * host without the SDP. The real header always wins when building with qcc. */
#ifndef RTP_STUB_NEUTRINO_H
#define RTP_STUB_NEUTRINO_H
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <time.h>

#define EOK 0
#define _NTO_SIDE_CHANNEL 0x40000000
#define _NTO_TCTL_RUNMASK 4
#define _PULSE_CODE_MINAVAIL 0

typedef int64_t rcvid_t;
struct _msg_info;
struct _pulse {
    uint16_t type;
    uint16_t subtype;
    int8_t code;
    uint8_t zero[3];
    union { int sival_int; void *sival_ptr; } value;
    int32_t scoid;
};
struct _clockperiod {
    unsigned long nsec;
    long fract;
};

extern int ChannelCreate(unsigned flags);
extern int ChannelDestroy(int chid);
extern int ConnectAttach(uint32_t nd, pid_t pid, int chid, unsigned index, int flags);
extern int ConnectDetach(int coid);
extern long MsgSend(int coid, const void *smsg, size_t sbytes, void *rmsg, size_t rbytes);
extern rcvid_t MsgReceive(int chid, void *msg, size_t bytes, struct _msg_info *info);
extern int MsgReceivePulse(int chid, void *pulse, size_t bytes, struct _msg_info *info);
extern int MsgReply(rcvid_t rcvid, long status, const void *msg, size_t bytes);
extern int MsgSendPulse(int coid, int priority, int code, int value);
extern uint64_t ClockCycles(void);
extern int ClockPeriod(clockid_t id, const struct _clockperiod *newval,
                       struct _clockperiod *old, int reserved);
extern int ThreadCtl(int cmd, void *data);
#endif
