#ifndef KK_SSC_H
#define KK_SSC_H
#include <stddef.h>
#include <stdint.h>

struct ssc {
    int fd;
    uint32_t node, port;
};

/* one event of an sns_client_event_msg: sensor suid, msg id, SSC timestamp
 * (QTimer ticks, 19.2 MHz), protobuf payload */
typedef void (*ssc_event_cb)(void *ctx, uint64_t suid_lo, uint64_t suid_hi, uint32_t msg_id,
                             uint64_t ts, const uint8_t *payload, size_t len);

int ssc_open(struct ssc *s, int timeout_ms);
void ssc_close(struct ssc *s);
/* SUIDs of data_type ("ambient_light", ...); returns count, 0 = none */
int ssc_lookup(struct ssc *s, const char *data_type, uint64_t *lo, uint64_t *hi, int max,
               int timeout_ms);
/* rate_hz <= 0: on-change config */
int ssc_enable(struct ssc *s, uint64_t lo, uint64_t hi, float rate_hz);
int ssc_disable(struct ssc *s, uint64_t lo, uint64_t hi);
int ssc_attr_req(struct ssc *s, uint64_t lo, uint64_t hi);
int ssc_poll(struct ssc *s, ssc_event_cb cb, void *ctx, int timeout_ms);
/* data[] of an sns_std_sensor_event (msg id 1025) */
int ssc_sensor_floats(const uint8_t *p, size_t n, float *out, int max);

/* first varint/fixed field number `field` of a protobuf message */
int ssc_pb_uint(const uint8_t *p, size_t n, unsigned field, uint64_t *out);

#define SSC_MSGID_SENSOR_EVENT 1025
#define SSC_MSGID_ATTR_EVENT 128
#endif
