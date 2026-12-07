/*
 * kkssc: SSC test tool. kkssc [data_type [seconds [rate]]]
 * Looks the sensor type up, enables the first SUID and prints its events.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include "ssc.h"

static void cb(void *ctx, uint64_t lo, uint64_t hi, uint32_t mid, uint64_t ts,
               const uint8_t *p, size_t n)
{
    (void)ctx;
    printf("suid %016llx%016llx msg %u ts %llu len %zu", (unsigned long long)hi,
           (unsigned long long)lo, mid, (unsigned long long)ts, n);
    if (mid == SSC_MSGID_SENSOR_EVENT) {
        float d[16];
        int k = ssc_sensor_floats(p, n, d, 16);
        for (int i = 0; i < k; i++) printf(" %.3f", d[i]);
    } else {
        printf(" :");
        size_t lim = getenv("KKSSC_FULL") ? n : 48;
        for (size_t i = 0; i < n && i < lim; i++) printf(" %02x", p[i]);
        if (mid == SSC_MSGID_ATTR_EVENT) {
            printf("\n  text:");
            for (size_t i = 0; i < n; i++) putchar(p[i] >= 32 && p[i] < 127 ? p[i] : '.');
        }
    }
    printf("\n");
    fflush(stdout);
}

int main(int argc, char **argv)
{
    const char *type = argc > 1 ? argv[1] : "ambient_light";
    int secs = argc > 2 ? atoi(argv[2]) : 10;
    float rate = argc > 3 ? atof(argv[3]) : 0;
    struct ssc s;
    int e = ssc_open(&s, 3000);
    if (e) { printf("ssc_open: %s\n", strerror(-e)); return 1; }
    printf("SNS_CLIENT at node %u port %u\n", s.node, s.port);
    uint64_t lo[8], hi[8];
    int n = ssc_lookup(&s, type, lo, hi, 8, 3000);
    printf("lookup %s: %d\n", type, n);
    if (n <= 0) return 1;
    for (int i = 0; i < n; i++)
        printf("  suid %016llx%016llx\n", (unsigned long long)hi[i], (unsigned long long)lo[i]);
    ssc_attr_req(&s, lo[0], hi[0]);
    e = ssc_enable(&s, lo[0], hi[0], rate);
    printf("enable: %d\n", e);
    for (int t = 0; t < secs * 10; t++)
        ssc_poll(&s, cb, NULL, 100);
    ssc_disable(&s, lo[0], hi[0]);
    return 0;
}
