#include "rtp_hist.h"

#include <inttypes.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

int rtp_hist_init(rtp_hist_t *h, uint64_t bucket_ns, uint64_t range_ns)
{
    memset(h, 0, sizeof *h);
    if (bucket_ns == 0 || range_ns < bucket_ns)
        return -1;
    h->bucket_ns = bucket_ns;
    h->nbuckets = (uint32_t)(range_ns / bucket_ns);
    h->counts = calloc((size_t)h->nbuckets + 1, sizeof *h->counts);
    if (!h->counts)
        return -1;
    /* touch every page now so the hot path never page-faults */
    memset(h->counts, 0, ((size_t)h->nbuckets + 1) * sizeof *h->counts);
    h->min_ns = UINT64_MAX;
    return 0;
}

void rtp_hist_free(rtp_hist_t *h)
{
    free(h->counts);
    h->counts = NULL;
}

void rtp_hist_add(rtp_hist_t *h, uint64_t ns)
{
    uint64_t b = ns / h->bucket_ns;
    if (b >= h->nbuckets)
        b = h->nbuckets; /* overflow bucket */
    h->counts[b]++;
    h->n++;
    if (ns < h->min_ns)
        h->min_ns = ns;
    if (ns > h->max_ns)
        h->max_ns = ns;
    double d = (double)ns;
    h->sum += d;
    h->sumsq += d * d;
}

uint64_t rtp_hist_quantile(const rtp_hist_t *h, double q)
{
    if (h->n == 0)
        return 0;
    if (q <= 0)
        return h->min_ns;
    if (q >= 1)
        return h->max_ns;
    /* smallest bucket whose cumulative count reaches ceil(q * n) */
    uint64_t target = (uint64_t)ceil(q * (double)h->n);
    if (target == 0)
        target = 1;
    uint64_t cum = 0;
    for (uint32_t i = 0; i < h->nbuckets; i++) {
        cum += h->counts[i];
        if (cum >= target) {
            uint64_t edge = (uint64_t)(i + 1) * h->bucket_ns;
            return edge < h->max_ns ? edge : h->max_ns;
        }
    }
    return h->max_ns;
}

double rtp_hist_mean(const rtp_hist_t *h)
{
    return h->n ? h->sum / (double)h->n : 0.0;
}

double rtp_hist_stddev(const rtp_hist_t *h)
{
    if (h->n < 2)
        return 0.0;
    double m = rtp_hist_mean(h);
    double v = h->sumsq / (double)h->n - m * m;
    return v > 0 ? sqrt(v) : 0.0;
}

uint64_t rtp_hist_overflow(const rtp_hist_t *h)
{
    return h->counts[h->nbuckets];
}

void rtp_hist_write_stats_json(const rtp_hist_t *h, FILE *f)
{
    fprintf(f,
            "{\"samples\":%" PRIu64 ",\"min_ns\":%" PRIu64 ",\"max_ns\":%" PRIu64
            ",\"mean_ns\":%.1f,\"stddev_ns\":%.1f,\"p50_ns\":%" PRIu64
            ",\"p90_ns\":%" PRIu64 ",\"p99_ns\":%" PRIu64 ",\"p999_ns\":%" PRIu64
            ",\"p9999_ns\":%" PRIu64 ",\"overflow\":%" PRIu64 "}",
            h->n, h->n ? h->min_ns : 0, h->max_ns, rtp_hist_mean(h), rtp_hist_stddev(h),
            rtp_hist_quantile(h, 0.50), rtp_hist_quantile(h, 0.90),
            rtp_hist_quantile(h, 0.99), rtp_hist_quantile(h, 0.999),
            rtp_hist_quantile(h, 0.9999), rtp_hist_overflow(h));
}

void rtp_hist_write_buckets_json(const rtp_hist_t *h, FILE *f)
{
    fprintf(f, "{\"bucket_ns\":%" PRIu64 ",\"nbuckets\":%u,\"buckets\":[", h->bucket_ns,
            h->nbuckets);
    int first = 1;
    for (uint32_t i = 0; i <= h->nbuckets; i++) {
        if (!h->counts[i])
            continue;
        fprintf(f, "%s[%u,%" PRIu64 "]", first ? "" : ",", i, h->counts[i]);
        first = 0;
    }
    fprintf(f, "]}");
}
