/* Minimal stand-in for <sys/syspage.h>; see neutrino.h in this folder. */
#ifndef RTP_STUB_SYSPAGE_H
#define RTP_STUB_SYSPAGE_H
#include <stdint.h>
struct qtime_entry { uint64_t cycles_per_sec; };
struct syspage_entry { uint16_t num_cpu; struct qtime_entry *qtime; };
extern struct syspage_entry *_syspage_ptr;
#define SYSPAGE_ENTRY(e) (_syspage_ptr->e)
#endif
