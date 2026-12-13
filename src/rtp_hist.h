/*
 * Fixed-memory latency histogram. All storage is allocated up front so
 * recording a sample never allocates, faults or takes a lock: safe to call
 * from a SCHED_FIFO measurement loop.
 */
#ifndef RTP_HIST_H
#define RTP_HIST_H

#include <stdint.h>
#include <stdio.h>

typedef struct {
    uint64_t bucket_ns;   /* width of one bucket */
    uint32_t nbuckets;    /* buckets [0, nbuckets) plus one overflow */
    uint64_t *counts;     /* nbuckets + 1 entries; last is overflow */
    uint64_t n;
    uint64_t min_ns, max_ns;
    double sum, sumsq;    /* for mean / stddev */
} rtp_hist_t;

int  rtp_hist_init(rtp_hist_t *h, uint64_t bucket_ns, uint64_t range_ns);
void rtp_hist_free(rtp_hist_t *h);
void rtp_hist_add(rtp_hist_t *h, uint64_t ns);

/* Upper edge of the bucket holding quantile q (0..1). Returns max_ns for
 * samples that landed in the overflow bucket. */
uint64_t rtp_hist_quantile(const rtp_hist_t *h, double q);
double   rtp_hist_mean(const rtp_hist_t *h);
double   rtp_hist_stddev(const rtp_hist_t *h);
uint64_t rtp_hist_overflow(const rtp_hist_t *h);

/* Write {"samples":..,"min_ns":..,...} stats object. */
void rtp_hist_write_stats_json(const rtp_hist_t *h, FILE *f);
/* Write sparse histogram object {"bucket_ns":..,"buckets":[[i,c],..]}. */
void rtp_hist_write_buckets_json(const rtp_hist_t *h, FILE *f);

#endif
