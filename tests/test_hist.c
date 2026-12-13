/* Unit test for the fixed-memory histogram. Exits non-zero on failure. */
#include <stdio.h>
#include <stdlib.h>

#include "../src/rtp_hist.h"

static int fails;
#define CHECK(c)                                                              \
    do {                                                                      \
        if (!(c)) {                                                           \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); \
            fails++;                                                          \
        }                                                                     \
    } while (0)

int main(void)
{
    rtp_hist_t h;
    CHECK(rtp_hist_init(&h, 1000, 0) == -1);   /* range smaller than bucket */
    CHECK(rtp_hist_init(&h, 0, 1000) == -1);   /* zero bucket */

    /* 1..1000 us, one sample each, 1 us buckets, 2 ms range */
    CHECK(rtp_hist_init(&h, 1000, 2000000) == 0);
    for (unsigned i = 1; i <= 1000; i++)
        rtp_hist_add(&h, (uint64_t)i * 1000 + 500); /* mid-bucket */
    CHECK(h.n == 1000);
    CHECK(h.min_ns == 1500);
    CHECK(h.max_ns == 1000500);
    CHECK(rtp_hist_quantile(&h, 0.5) == 501000);  /* 500th sample in bucket 500 */
    CHECK(rtp_hist_quantile(&h, 0.99) == 991000);
    CHECK(rtp_hist_quantile(&h, 0.0) == 1500);
    CHECK(rtp_hist_quantile(&h, 1.0) == 1000500);
    CHECK(rtp_hist_overflow(&h) == 0);
    double m = rtp_hist_mean(&h);
    CHECK(m > 500999.0 && m < 501001.0); /* mean of i*1000+500, i=1..1000 */
    rtp_hist_free(&h);

    /* overflow: quantiles in the overflow bucket report the max */
    CHECK(rtp_hist_init(&h, 1000, 10000) == 0);
    for (int i = 0; i < 98; i++)
        rtp_hist_add(&h, 2000);
    rtp_hist_add(&h, 50000);
    rtp_hist_add(&h, 90000);
    CHECK(rtp_hist_overflow(&h) == 2);
    CHECK(rtp_hist_quantile(&h, 0.5) == 3000);
    CHECK(rtp_hist_quantile(&h, 0.999) == 90000);
    rtp_hist_free(&h);

    /* empty histogram */
    CHECK(rtp_hist_init(&h, 1000, 10000) == 0);
    CHECK(rtp_hist_quantile(&h, 0.99) == 0);
    CHECK(rtp_hist_stddev(&h) == 0.0);
    rtp_hist_free(&h);

    if (fails)
        return 1;
    puts("test_hist: ok");
    return 0;
}
