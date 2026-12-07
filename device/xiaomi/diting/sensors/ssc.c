/*
 * Minimal client for the Qualcomm Sensor Core (SSC, running on the SLPI) over
 * QMI/QRTR, without the stock libssc/protobuf: the requests are a handful of
 * hand-encoded protobuf messages, the events are decoded with a tiny reader.
 *
 * QMI service SNS_CLIENT (400): request 0x20 (TLV 0x01 = u16-length-prefixed
 * protobuf sns_client_request_msg), response 0x20 (TLV 0x10 client id),
 * indications 0x21 / 0x22 (TLV 0x01 client id, TLV 0x02 u16-prefixed
 * protobuf sns_client_event_msg). Message layouts follow Qualcomm's
 * sns_client.proto / sns_std.proto / sns_suid.proto / sns_std_sensor.proto
 * (as used by postmarketOS libssc).
 *
 * The SSC needs the sensors user PD on the SLPI and /vendor/bin/sscrpcd
 * (stock, in the stock tree) serving it; see native/kksensors.sh.
 */
#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "ssc.h"

#define AF_QIPCRTR 42
#define QRTR_PORT_CTRL 0xfffffffeu
#define QRTR_TYPE_NEW_SERVER 4
#define QRTR_TYPE_NEW_LOOKUP 10

#define SNS_CLIENT_SVC 400
#define SNS_CLIENT_REQ 0x20
#define SNS_CLIENT_REPORT_IND 0x21
#define SNS_CLIENT_JUMBO_REPORT_IND 0x22

#define SUID_SUID 0xababababababababULL

struct sockaddr_qrtr {
    unsigned short sq_family;
    uint32_t sq_node;
    uint32_t sq_port;
};

struct qrtr_ctrl_pkt {
    uint32_t cmd;
    struct { uint32_t service, instance, node, port; } server;
} __attribute__((packed));

/* ---- protobuf writer ---------------------------------------------------- */
struct pb { uint8_t *p, *end; };

static void pb_byte(struct pb *b, uint8_t v) { if (b->p < b->end) *b->p++ = v; }
static void pb_varint(struct pb *b, uint64_t v)
{
    do { uint8_t c = v & 0x7f; v >>= 7; pb_byte(b, c | (v ? 0x80 : 0)); } while (v);
}
static void pb_key(struct pb *b, unsigned field, unsigned wt) { pb_varint(b, field << 3 | wt); }
static void pb_fixed32(struct pb *b, unsigned field, uint32_t v)
{
    pb_key(b, field, 5);
    for (int i = 0; i < 4; i++) pb_byte(b, v >> (8 * i));
}
static void pb_fixed64(struct pb *b, unsigned field, uint64_t v)
{
    pb_key(b, field, 1);
    for (int i = 0; i < 8; i++) pb_byte(b, v >> (8 * i));
}
static void pb_float(struct pb *b, unsigned field, float f)
{
    uint32_t v;
    memcpy(&v, &f, 4);
    pb_fixed32(b, field, v);
}
static void pb_bytes(struct pb *b, unsigned field, const void *d, size_t n)
{
    pb_key(b, field, 2);
    pb_varint(b, n);
    for (size_t i = 0; i < n; i++) pb_byte(b, ((const uint8_t *)d)[i]);
}

/* ---- protobuf reader ---------------------------------------------------- */
struct pr { const uint8_t *p, *end; };

static int pr_varint(struct pr *r, uint64_t *v)
{
    *v = 0;
    for (int s = 0; s < 64 && r->p < r->end; s += 7) {
        uint8_t c = *r->p++;
        *v |= (uint64_t)(c & 0x7f) << s;
        if (!(c & 0x80)) return 0;
    }
    return -1;
}
/* next field: number, wire type, and for LEN fields the sub-buffer; for
 * scalar fields val holds the value (fixed32/64 little endian) */
static int pr_next(struct pr *r, unsigned *field, unsigned *wt, uint64_t *val, struct pr *sub)
{
    uint64_t k;
    if (r->p >= r->end || pr_varint(r, &k)) return -1;
    *field = k >> 3;
    *wt = k & 7;
    switch (*wt) {
    case 0: return pr_varint(r, val);
    case 1:
        if (r->end - r->p < 8) return -1;
        *val = 0;
        for (int i = 0; i < 8; i++) *val |= (uint64_t)r->p[i] << (8 * i);
        r->p += 8;
        return 0;
    case 5:
        if (r->end - r->p < 4) return -1;
        *val = r->p[0] | r->p[1] << 8 | r->p[2] << 16 | (uint32_t)r->p[3] << 24;
        r->p += 4;
        return 0;
    case 2: {
        uint64_t n;
        if (pr_varint(r, &n) || (uint64_t)(r->end - r->p) < n) return -1;
        sub->p = r->p;
        sub->end = r->p + n;
        r->p += n;
        return 0;
    }
    }
    return -1;
}

/* ---- QMI over QRTR ------------------------------------------------------ */
static uint16_t g_txn = 1;

int ssc_open(struct ssc *s, int timeout_ms)
{
    memset(s, 0, sizeof(*s));
    s->fd = socket(AF_QIPCRTR, SOCK_DGRAM, 0);
    if (s->fd < 0) return -errno;
    struct sockaddr_qrtr me;
    socklen_t sl = sizeof(me);
    if (getsockname(s->fd, (struct sockaddr *)&me, &sl) < 0) goto fail;
    struct qrtr_ctrl_pkt pkt;
    memset(&pkt, 0, sizeof(pkt));
    pkt.cmd = QRTR_TYPE_NEW_LOOKUP;
    pkt.server.service = SNS_CLIENT_SVC;
    struct sockaddr_qrtr ctrl = { AF_QIPCRTR, me.sq_node, QRTR_PORT_CTRL };
    if (sendto(s->fd, &pkt, sizeof(pkt), 0, (struct sockaddr *)&ctrl, sizeof(ctrl)) < 0) goto fail;
    for (;;) {
        struct pollfd pf = { s->fd, POLLIN, 0 };
        if (poll(&pf, 1, timeout_ms) <= 0) { errno = ETIMEDOUT; goto fail; }
        struct qrtr_ctrl_pkt in;
        struct sockaddr_qrtr from;
        socklen_t fl = sizeof(from);
        ssize_t n = recvfrom(s->fd, &in, sizeof(in), 0, (struct sockaddr *)&from, &fl);
        if (n < (ssize_t)sizeof(in) || in.cmd != QRTR_TYPE_NEW_SERVER) continue;
        if (in.server.service == SNS_CLIENT_SVC && in.server.node) {
            s->node = in.server.node;
            s->port = in.server.port;
            return 0;
        }
    }
fail:;
    int e = -errno;
    close(s->fd);
    s->fd = -1;
    return e;
}

void ssc_close(struct ssc *s)
{
    if (s->fd >= 0) close(s->fd);
    s->fd = -1;
}

static int send_req(struct ssc *s, uint64_t suid_lo, uint64_t suid_hi, uint32_t msg_id,
                    const uint8_t *payload, size_t plen, int has_payload)
{
    uint8_t req[256], msg[512];
    struct pb r = { req, req + sizeof(req) };
    /* sns_std_request: payload = 2 */
    if (has_payload) pb_bytes(&r, 2, payload, plen);
    size_t rlen = r.p - req;

    uint8_t suid[18], susp[8];
    struct pb a = { suid, suid + sizeof(suid) };
    pb_fixed64(&a, 1, suid_lo);
    pb_fixed64(&a, 2, suid_hi);
    struct pb c = { susp, susp + sizeof(susp) };
    pb_key(&c, 1, 0); pb_varint(&c, 1);   /* client_proc_type = APSS */
    pb_key(&c, 2, 0); pb_varint(&c, 1);   /* delivery_type = NO_WAKEUP */

    uint8_t body[400];
    struct pb m = { body, body + sizeof(body) };
    pb_bytes(&m, 1, suid, a.p - suid);
    pb_fixed32(&m, 2, msg_id);
    pb_bytes(&m, 3, susp, c.p - susp);
    pb_bytes(&m, 4, req, rlen);
    size_t blen = m.p - body;

    /* QMI: type, txn, msg id, length; TLV 0x01 = u16 count + bytes */
    uint16_t txn = g_txn++;
    size_t tlen = 3 + 2 + blen;
    msg[0] = 0;
    memcpy(msg + 1, &txn, 2);
    uint16_t id = SNS_CLIENT_REQ, len = tlen;
    memcpy(msg + 3, &id, 2);
    memcpy(msg + 5, &len, 2);
    msg[7] = 0x01;
    uint16_t vl = 2 + blen, cnt = blen;
    memcpy(msg + 8, &vl, 2);
    memcpy(msg + 10, &cnt, 2);
    memcpy(msg + 12, body, blen);
    struct sockaddr_qrtr to = { AF_QIPCRTR, s->node, s->port };
    if (sendto(s->fd, msg, 7 + tlen, 0, (struct sockaddr *)&to, sizeof(to)) < 0) return -errno;
    return 0;
}

/* Read one QMI packet; for indications call cb for each event. Returns 1 for
 * an indication, 2 for a response, 0 for anything else, <0 on error. */
static int read_one(struct ssc *s, ssc_event_cb cb, void *ctx, int timeout_ms)
{
    struct pollfd pf = { s->fd, POLLIN, 0 };
    int pr = poll(&pf, 1, timeout_ms);
    if (pr < 0) return -errno;
    if (pr == 0) return -ETIMEDOUT;
    uint8_t buf[8192];
    ssize_t n = recv(s->fd, buf, sizeof(buf), 0);
    if (n < 7) return n < 0 ? -errno : 0;
    uint16_t id;
    memcpy(&id, buf + 3, 2);
    if (buf[0] == 2) return 2;
    if (buf[0] != 4 || (id != SNS_CLIENT_REPORT_IND && id != SNS_CLIENT_JUMBO_REPORT_IND))
        return 0;
    for (ssize_t i = 7; i + 3 <= n;) {
        uint8_t t = buf[i];
        uint16_t l;
        memcpy(&l, buf + i + 1, 2);
        if (i + 3 + l > n) break;
        if (t == 0x02 && l >= 2) {
            uint16_t plen;
            memcpy(&plen, buf + i + 3, 2);
            if (plen > l - 2) plen = l - 2;
            /* sns_client_event_msg: suid = 1, events = 2 {msg_id 1, ts 2, payload 3} */
            struct pr r = { buf + i + 5, buf + i + 5 + plen }, sub, ev, x;
            unsigned f, wt;
            uint64_t v, lo = 0, hi = 0;
            while (!pr_next(&r, &f, &wt, &v, &sub)) {
                if (f == 1 && wt == 2) {
                    while (!pr_next(&sub, &f, &wt, &v, &x)) {
                        if (f == 1) lo = v;
                        if (f == 2) hi = v;
                    }
                } else if (f == 2 && wt == 2) {
                    uint32_t mid = 0;
                    uint64_t ts = 0;
                    const uint8_t *pl = NULL;
                    size_t pll = 0;
                    while (!pr_next(&sub, &f, &wt, &v, &ev)) {
                        if (f == 1) mid = v;
                        if (f == 2) ts = v;
                        if (f == 3 && wt == 2) { pl = ev.p; pll = ev.end - ev.p; }
                    }
                    if (cb) cb(ctx, lo, hi, mid, ts, pl, pll);
                }
            }
        }
        i += 3 + l;
    }
    return 1;
}

int ssc_poll(struct ssc *s, ssc_event_cb cb, void *ctx, int timeout_ms)
{
    return read_one(s, cb, ctx, timeout_ms);
}

struct suid_ctx { const char *type; uint64_t lo[8], hi[8]; int n; };

static void suid_cb(void *c, uint64_t lo, uint64_t hi, uint32_t mid, uint64_t ts,
                    const uint8_t *p, size_t n)
{
    struct suid_ctx *x = c;
    (void)ts;
    if (lo != SUID_SUID || hi != SUID_SUID || mid != 768) return;
    /* sns_suid_event: data_type = 1, suid = 2 (repeated) */
    struct pr r = { p, p + n }, sub, y;
    unsigned f, wt;
    uint64_t v;
    char dt[64] = "";
    struct { uint64_t lo, hi; } got[8];
    int g = 0;
    while (!pr_next(&r, &f, &wt, &v, &sub)) {
        if (f == 1 && wt == 2) {
            size_t l = sub.end - sub.p < 63 ? sub.end - sub.p : 63;
            memcpy(dt, sub.p, l);
            dt[l] = 0;
        } else if (f == 2 && wt == 2 && g < 8) {
            got[g].lo = got[g].hi = 0;
            while (!pr_next(&sub, &f, &wt, &v, &y)) {
                if (f == 1) got[g].lo = v;
                if (f == 2) got[g].hi = v;
            }
            g++;
        }
    }
    if (strcmp(dt, x->type)) return;
    for (int i = 0; i < g && x->n < 8; i++) {
        x->lo[x->n] = got[i].lo;
        x->hi[x->n] = got[i].hi;
        x->n++;
    }
    if (!g) x->n = -1;   /* answered: no such sensor */
}

int ssc_lookup(struct ssc *s, const char *data_type, uint64_t *lo, uint64_t *hi, int max,
               int timeout_ms)
{
    uint8_t req[80];
    struct pb b = { req, req + sizeof(req) };
    pb_bytes(&b, 1, data_type, strlen(data_type));   /* data_type */
    pb_key(&b, 2, 0); pb_varint(&b, 0);              /* register_updates = false */
    pb_key(&b, 3, 0); pb_varint(&b, 0);              /* default_only = false */
    int e = send_req(s, SUID_SUID, SUID_SUID, 512, req, b.p - req, 1);
    if (e) return e;
    struct suid_ctx x;
    memset(&x, 0, sizeof(x));
    x.type = data_type;
    for (int waited = 0; !x.n && waited < timeout_ms; waited += 100) {
        e = read_one(s, suid_cb, &x, 100);
        if (e < 0 && e != -ETIMEDOUT) return e;
    }
    if (x.n <= 0) return x.n < 0 ? 0 : -ETIMEDOUT;
    int n = x.n < max ? x.n : max;
    for (int i = 0; i < n; i++) { lo[i] = x.lo[i]; hi[i] = x.hi[i]; }
    return n;
}

int ssc_enable(struct ssc *s, uint64_t lo, uint64_t hi, float rate_hz)
{
    if (rate_hz <= 0)   /* on-change sensor: SNS_STD_SENSOR_MSGID_SNS_STD_ON_CHANGE_CONFIG */
        return send_req(s, lo, hi, 514, NULL, 0, 0);
    uint8_t cfg[8];
    struct pb b = { cfg, cfg + sizeof(cfg) };
    pb_float(&b, 1, rate_hz);                        /* sns_std_sensor_config.sample_rate */
    return send_req(s, lo, hi, 513, cfg, b.p - cfg, 1);
}

int ssc_disable(struct ssc *s, uint64_t lo, uint64_t hi)
{
    return send_req(s, lo, hi, 10, NULL, 0, 0);      /* SNS_CLIENT_MSGID_SNS_CLIENT_DISABLE_REQ */
}

int ssc_attr_req(struct ssc *s, uint64_t lo, uint64_t hi)
{
    return send_req(s, lo, hi, 1, NULL, 0, 0);       /* SNS_STD_MSGID_SNS_STD_ATTR_REQ */
}

int ssc_sensor_floats(const uint8_t *p, size_t n, float *out, int max)
{
    /* sns_std_sensor_event: repeated float data = 1 (packed or not), status = 2 */
    struct pr r = { p, p + n }, sub;
    unsigned f, wt;
    uint64_t v;
    int k = 0;
    while (!pr_next(&r, &f, &wt, &v, &sub)) {
        if (f != 1) continue;
        if (wt == 5 && k < max) {
            uint32_t u = v;
            memcpy(&out[k++], &u, 4);
        } else if (wt == 2) {
            while (sub.end - sub.p >= 4 && k < max) {
                memcpy(&out[k++], sub.p, 4);
                sub.p += 4;
            }
        }
    }
    return k;
}

int ssc_pb_uint(const uint8_t *p, size_t n, unsigned field, uint64_t *out)
{
    struct pr r = { p, p + n }, sub;
    unsigned f, wt;
    uint64_t v;
    while (!pr_next(&r, &f, &wt, &v, &sub))
        if (f == field && wt != 2) { *out = v; return 0; }
    return -1;
}
