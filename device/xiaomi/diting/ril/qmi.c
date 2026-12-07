/* QMI over QRTR, see qmi.h */
#include <errno.h>
#include <poll.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "qmi.h"

#define AF_QIPCRTR 42
#define QRTR_PORT_CTRL 0xfffffffeu
#define QRTR_TYPE_NEW_SERVER 4
#define QRTR_TYPE_NEW_LOOKUP 10

struct sockaddr_qrtr {
    unsigned short sq_family;
    uint32_t sq_node;
    uint32_t sq_port;
};

struct qrtr_ctrl_pkt {
    uint32_t cmd;
    struct { uint32_t service, instance, node, port; } server;
} __attribute__((packed));

static int lookup(int fd, uint32_t service)
{
    struct sockaddr_qrtr me;
    socklen_t sl = sizeof(me);
    if (getsockname(fd, (struct sockaddr *)&me, &sl) < 0) return -errno;
    struct qrtr_ctrl_pkt pkt;
    memset(&pkt, 0, sizeof(pkt));
    pkt.cmd = QRTR_TYPE_NEW_LOOKUP;
    pkt.server.service = service;
    struct sockaddr_qrtr ctrl = { AF_QIPCRTR, me.sq_node, QRTR_PORT_CTRL };
    if (sendto(fd, &pkt, sizeof(pkt), 0, (struct sockaddr *)&ctrl, sizeof(ctrl)) < 0)
        return -errno;
    return 0;
}

int qrtr_list(void (*cb)(void *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t), void *ctx,
              int timeout_ms)
{
    int fd = socket(AF_QIPCRTR, SOCK_DGRAM, 0);
    if (fd < 0) return -errno;
    int e = lookup(fd, 0), n = 0;
    while (!e) {
        struct pollfd pf = { fd, POLLIN, 0 };
        if (poll(&pf, 1, timeout_ms) <= 0) break;
        struct qrtr_ctrl_pkt in;
        if (recv(fd, &in, sizeof(in), 0) < (ssize_t)sizeof(in)) continue;
        if (in.cmd != QRTR_TYPE_NEW_SERVER) continue;
        if (!in.server.service && !in.server.node && !in.server.port) break;   /* end */
        cb(ctx, in.server.service, in.server.instance & 0xff, in.server.instance >> 8,
           in.server.node, in.server.port);
        n++;
    }
    close(fd);
    return e ? e : n;
}

int qmi_open(struct qmi_svc *s, uint32_t service, int timeout_ms)
{
    memset(s, 0, sizeof(*s));
    s->service = service;
    s->fd = socket(AF_QIPCRTR, SOCK_DGRAM, 0);
    if (s->fd < 0) return -errno;
    int e = lookup(s->fd, service);
    while (!e) {
        struct pollfd pf = { s->fd, POLLIN, 0 };
        if (poll(&pf, 1, timeout_ms) <= 0) { e = -ETIMEDOUT; break; }
        struct qrtr_ctrl_pkt in;
        if (recv(s->fd, &in, sizeof(in), 0) < (ssize_t)sizeof(in)) continue;
        if (in.cmd != QRTR_TYPE_NEW_SERVER) continue;
        /* end of the list: all zero (the modem itself is node 0) */
        if (!in.server.service && !in.server.node && !in.server.port) { e = -ENOENT; break; }
        if (in.server.service == service) {
            s->node = in.server.node;
            s->port = in.server.port;
            return 0;
        }
    }
    close(s->fd);
    s->fd = -1;
    return e;
}

void qmi_close(struct qmi_svc *s)
{
    if (s->fd >= 0) close(s->fd);
    s->fd = -1;
}

void qmi_init(struct qmi_msg *m, uint16_t id)
{
    m->type = QMI_REQ;
    m->txn = 0;
    m->id = id;
    m->len = 0;
}

int qmi_add(struct qmi_msg *m, uint8_t t, const void *v, uint16_t len)
{
    if (m->len + 3 + len > sizeof(m->buf)) return -ENOSPC;
    uint8_t *p = m->buf + m->len;
    p[0] = t;
    p[1] = len & 0xff;
    p[2] = len >> 8;
    memcpy(p + 3, v, len);
    m->len += 3 + len;
    return 0;
}
int qmi_add_u8(struct qmi_msg *m, uint8_t t, uint8_t v) { return qmi_add(m, t, &v, 1); }
int qmi_add_u16(struct qmi_msg *m, uint8_t t, uint16_t v)
{
    uint8_t b[2] = { v & 0xff, v >> 8 };
    return qmi_add(m, t, b, 2);
}
int qmi_add_u32(struct qmi_msg *m, uint8_t t, uint32_t v)
{
    uint8_t b[4] = { v & 0xff, v >> 8, v >> 16, v >> 24 };
    return qmi_add(m, t, b, 4);
}

int qmi_recv(struct qmi_svc *s, struct qmi_msg *m, int timeout_ms)
{
    uint8_t raw[7 + sizeof(m->buf)];
    for (;;) {
        struct pollfd pf = { s->fd, POLLIN, 0 };
        int r = poll(&pf, 1, timeout_ms);
        if (r < 0) return -errno;
        if (!r) return -ETIMEDOUT;
        struct sockaddr_qrtr from;
        socklen_t fl = sizeof(from);
        ssize_t n = recvfrom(s->fd, raw, sizeof(raw), 0, (struct sockaddr *)&from, &fl);
        if (n < 0) return -errno;
        if (from.sq_port == QRTR_PORT_CTRL || n < 7) continue;   /* control packets */
        if (from.sq_node != s->node || from.sq_port != s->port) continue;
        size_t len = raw[5] | raw[6] << 8;
        if (len > (size_t)n - 7) len = n - 7;
        m->type = raw[0];
        m->txn = raw[1] | raw[2] << 8;
        m->id = raw[3] | raw[4] << 8;
        m->len = len;
        memcpy(m->buf, raw + 7, len);
        return 0;
    }
}

int qmi_call(struct qmi_svc *s, struct qmi_msg *req, struct qmi_msg *resp, int timeout_ms,
             qmi_ind_cb cb, void *ctx)
{
    uint8_t raw[7 + sizeof(req->buf)];
    if (++s->txn == 0) s->txn = 1;
    req->type = QMI_REQ;
    req->txn = s->txn;
    raw[0] = QMI_REQ;
    raw[1] = req->txn & 0xff;
    raw[2] = req->txn >> 8;
    raw[3] = req->id & 0xff;
    raw[4] = req->id >> 8;
    raw[5] = req->len & 0xff;
    raw[6] = req->len >> 8;
    memcpy(raw + 7, req->buf, req->len);
    struct sockaddr_qrtr to = { AF_QIPCRTR, s->node, s->port };
    if (sendto(s->fd, raw, 7 + req->len, 0, (struct sockaddr *)&to, sizeof(to)) < 0)
        return -errno;
    for (;;) {
        int e = qmi_recv(s, resp, timeout_ms);
        if (e) return e;
        if (resp->type == QMI_RESP && resp->txn == req->txn && resp->id == req->id)
            return 0;
        if (resp->type == QMI_IND && cb)
            cb(ctx, s, resp);
    }
}

const uint8_t *qmi_tlv(const struct qmi_msg *m, uint8_t t, uint16_t *len)
{
    size_t i = 0;
    while (i + 3 <= m->len) {
        uint16_t l = m->buf[i + 1] | m->buf[i + 2] << 8;
        if (i + 3 + l > m->len) break;
        if (m->buf[i] == t) {
            if (len) *len = l;
            return m->buf + i + 3;
        }
        i += 3 + l;
    }
    return NULL;
}

int qmi_result(const struct qmi_msg *m)
{
    uint16_t l;
    const uint8_t *v = qmi_tlv(m, 0x02, &l);
    if (!v || l < 4) return -1;
    uint16_t res = v[0] | v[1] << 8, err = v[2] | v[3] << 8;
    return res ? (err ? err : 0xffff) : 0;
}
