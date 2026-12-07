/*
 * kkqmi: QMI test tool (32-bit static, runs on the KitKat side).
 *   kkqmi ls                         QRTR servers (service ver inst node:port)
 *   kkqmi call SVC MSGID [T=HEX ...] send a request, dump the response TLVs
 *   kkqmi uim                        UIM card status, decoded
 *   kkqmi listen SVC SECS            dump indications for a while
 *   kkqmi callw SECS SVC MSGID [T=HEX ...]  call, then dump indications on
 *                                    the same client for SECS (async replies)
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "qmi.h"

static void ls_cb(void *ctx, uint32_t svc, uint32_t ver, uint32_t inst, uint32_t node,
                  uint32_t port)
{
    (void)ctx;
    printf("svc %4u (0x%02x) v%u i%u  %u:%u\n", svc, svc, ver, inst, node, port);
}

static void dump(const struct qmi_msg *m)
{
    printf("%s 0x%04x txn %u len %zu\n", m->type == QMI_IND ? "ind" : m->type == QMI_RESP ? "resp" : "msg",
           m->id, m->txn, m->len);
    size_t i = 0;
    while (i + 3 <= m->len) {
        uint16_t l = m->buf[i + 1] | m->buf[i + 2] << 8;
        printf("  0x%02x [%u]:", m->buf[i], l);
        for (uint16_t k = 0; k < l && i + 3 + k < m->len; k++) printf(" %02x", m->buf[i + 3 + k]);
        printf("\n");
        i += 3 + l;
    }
}

static int hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void ind_cb(void *ctx, struct qmi_svc *s, const struct qmi_msg *ind)
{
    (void)ctx; (void)s;
    dump(ind);
    fflush(stdout);
}

static const char *card_state(int v)
{
    return v == 0 ? "absent" : v == 1 ? "present" : v == 2 ? "error" : "?";
}
static const char *app_state(int v)
{
    static const char *n[] = { "unknown", "detected", "pin1/upin", "puk1/upuk", "perso",
                               "pin1 blocked", "illegal", "ready" };
    return v >= 0 && v < 8 ? n[v] : "?";
}
static const char *app_type(int v)
{
    static const char *n[] = { "unknown", "SIM", "USIM", "RUIM", "CSIM", "ISIM" };
    return v >= 0 && v < 6 ? n[v] : "?";
}

/* TLV 0x10 of QMI_UIM_GET_CARD_STATUS (legacy layout) */
static void card_status(const uint8_t *p, uint16_t l)
{
    const uint8_t *e = p + l;
    if (l < 9) return;
    printf("gw primary index 0x%04x, 1x 0x%04x\n", p[0] | p[1] << 8, p[2] | p[3] << 8);
    int slots = p[8];
    p += 9;
    for (int s = 0; s < slots && p + 6 <= e; s++) {
        printf("slot %d: card %s, upin state %u, error %u, apps %u\n", s + 1, card_state(p[0]),
               p[1], p[4], p[5]);
        int apps = p[5];
        p += 6;
        for (int a = 0; a < apps && p + 7 <= e; a++) {
            int aidl = p[6];
            if (p + 7 + aidl + 7 > e) return;
            printf("  app %d: %s, %s, perso %u, aid ", a, app_type(p[0]), app_state(p[1]), p[2]);
            for (int k = 0; k < aidl; k++) printf("%02x", p[7 + k]);
            const uint8_t *q = p + 7 + aidl;
            printf(", univ pin %u, pin1 state %u retries %u/%u\n", q[0], q[1], q[2], q[3]);
            p = q + 7;
        }
    }
}

int main(int argc, char **argv)
{
    const char *cmd = argc > 1 ? argv[1] : "ls";
    if (!strcmp(cmd, "ls")) {
        int n = qrtr_list(ls_cb, NULL, 2000);
        printf("%d servers\n", n);
        return n < 0;
    }
    struct qmi_svc s;
    struct qmi_msg req, resp;
    int wait = 0;
    if (!strcmp(cmd, "callw") && argc >= 5) {
        wait = atoi(argv[2]);
        argv[2] = argv[1];
        argv++; argc--;
        cmd = "call";
    }
    if (!strcmp(cmd, "call") && argc >= 4) {
        int e = qmi_open(&s, strtoul(argv[2], 0, 0), 3000);
        if (e) { printf("open: %s\n", strerror(-e)); return 1; }
        /* KKQMI_BIND=N: bind this client to subscription N first
         * (NAS 0x45 / DMS 0x54 style: TLV 0x01 u8 for NAS, u32 for DMS) */
        if (getenv("KKQMI_BIND")) {
            unsigned svc = strtoul(argv[2], 0, 0), sub = strtoul(getenv("KKQMI_BIND"), 0, 0);
            if (svc == 3) { qmi_init(&req, 0x45); qmi_add_u8(&req, 0x01, sub); }
            else if (svc == 2) { qmi_init(&req, 0x54); qmi_add_u32(&req, 0x01, sub); }
            else if (svc == 11 || svc == 1) { qmi_init(&req, svc == 1 ? 0xa2 : 0x00); }
            if (svc == 3 || svc == 2) {
                e = qmi_call(&s, &req, &resp, 3000, NULL, NULL);
                printf("bind %u: %s result %d\n", sub, e ? strerror(-e) : "ok", e ? -1 : qmi_result(&resp));
            }
        }
        /* several requests on the same client: MSG [T=HEX..] + MSG [T=HEX..] ...
         * (a WDS call lives as long as the client that started it) */
        int i = 3;
        for (;;) {
            qmi_init(&req, strtoul(argv[i], 0, 0));
            for (i++; i < argc && strcmp(argv[i], "+"); i++) {
                char *eq = strchr(argv[i], '=');
                if (!eq) continue;
                uint8_t v[2048];
                int n = 0;
                for (char *c = eq + 1; c[0] && c[1] && n < 2048; c += 2)
                    v[n++] = hexval(c[0]) << 4 | hexval(c[1]);
                qmi_add(&req, strtoul(argv[i], 0, 0), v, n);
            }
            int last = i + 1 >= argc;
            e = qmi_call(&s, &req, &resp, last && wait ? wait * 1000 : 5000, ind_cb, NULL);
            if (e) { printf("call: %s\n", strerror(-e)); return 1; }
            dump(&resp);
            printf("result %d\n", qmi_result(&resp));
            fflush(stdout);
            if (last) break;
            i++;
        }
        for (int t = 0; t < wait * 10; t++)
            if (!qmi_recv(&s, &resp, 100)) dump(&resp);
        return 0;
    }
    if (!strcmp(cmd, "uim")) {
        int e = qmi_open(&s, QMI_SVC_UIM, 3000);
        if (e) { printf("open UIM: %s\n", strerror(-e)); return 1; }
        qmi_init(&req, 0x002f);
        e = qmi_call(&s, &req, &resp, 5000, ind_cb, NULL);
        if (e) { printf("call: %s\n", strerror(-e)); return 1; }
        dump(&resp);
        printf("result %d\n", qmi_result(&resp));
        uint16_t l;
        const uint8_t *p = qmi_tlv(&resp, 0x10, &l);
        if (p) card_status(p, l);
        return 0;
    }
    if (!strcmp(cmd, "listen") && argc >= 4) {
        int e = qmi_open(&s, strtoul(argv[2], 0, 0), 3000);
        if (e) { printf("open: %s\n", strerror(-e)); return 1; }
        int secs = atoi(argv[3]);
        for (int t = 0; t < secs * 10; t++)
            if (!qmi_recv(&s, &resp, 100)) dump(&resp);
        return 0;
    }
    fprintf(stderr, "usage: kkqmi ls | call SVC MSGID [T=HEX..] [+ MSGID [T=HEX..]].. | uim | listen SVC SECS\n");
    return 2;
}
