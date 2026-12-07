/*
 * kkpdmapper: a minimal protection-domain mapper (service registry locator)
 * for the diting KitKat port.
 *
 * The kernel's PDR client (pdr_interface, used by the audio notifier, the
 * battery manager and others) asks the "service locator" (QMI service 0x40,
 * version 1, instance 1 over QRTR) which protection domains provide a service
 * such as "avs/audio". Stock Android runs /vendor/bin/pd-mapper for this,
 * built from the *.jsn files on the modem partition. This is the same service
 * with the table from those files (modem_a, /firmware/image/<name>.jsn) built in.
 *
 * Build: aarch64-linux-android24-clang -O2 -static -o kkpdmapper kkpdmapper.c
 */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define AF_QIPCRTR 42
#define QRTR_PORT_CTRL 0xfffffffeu
#define QRTR_TYPE_NEW_SERVER 4

struct sockaddr_qrtr {
    unsigned short sq_family;
    uint32_t sq_node;
    uint32_t sq_port;
};

struct qrtr_ctrl_pkt {
    uint32_t cmd;
    struct { uint32_t service, instance, node, port; } server;
} __attribute__((packed));

#define SERVREG_LOC_SERVICE 0x40
#define SERVREG_LOC_VERSION 1
#define SERVREG_LOC_INSTANCE 1
#define GET_DOMAIN_LIST 0x21

struct domain {
    const char *name;
    uint32_t instance;
    const char *services[3];
};

/* From modem_a:/image/<name>.jsn (adspr, adspua, battmgr, cdspr, modemr, slpir,
 * slpius). service_data_valid is 0 for all of them. */
static const struct domain domains[] = {
    { "msm/adsp/root_pd",    74,  { "tms/servreg" } },
    { "msm/adsp/audio_pd",   74,  { "tms/servreg", "avs/audio" } },
    { "msm/adsp/charger_pd", 74,  { "tms/servreg" } },
    { "msm/cdsp/root_pd",    76,  { "tms/servreg" } },
    { "msm/modem/root_pd",   180, { "tms/servreg", "gps/gps_service" } },
    { "msm/slpi/root_pd",    90,  { "tms/servreg" } },
    { "msm/slpi/sensor_pd",  90,  { "tms/servreg" } },
};
#define NDOMAINS (sizeof(domains) / sizeof(domains[0]))

static void klog(const char *fmt, const char *a)
{
    FILE *f = fopen("/dev/kmsg", "w");
    if (f) {
        fprintf(f, "kkpdmapper: ");
        fprintf(f, fmt, a);
        fclose(f);
    }
}

static int provides(const struct domain *d, const char *svc)
{
    for (int i = 0; i < 3 && d->services[i]; i++)
        if (!strcmp(d->services[i], svc))
            return 1;
    return 0;
}

static uint8_t *put8(uint8_t *p, uint8_t v) { *p++ = v; return p; }
static uint8_t *put16(uint8_t *p, uint16_t v) { memcpy(p, &v, 2); return p + 2; }
static uint8_t *put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); return p + 4; }

/* Build the GET_DOMAIN_LIST response for svc starting at offset. */
static size_t domain_list_resp(uint8_t *out, uint16_t txn, const char *svc, uint32_t offset)
{
    const struct domain *match[NDOMAINS];
    unsigned n = 0;
    for (unsigned i = 0; i < NDOMAINS; i++)
        if (provides(&domains[i], svc))
            match[n++] = &domains[i];

    uint8_t *p = out + 7; /* QMI header filled in below */
    /* 0x02: result (u16 result, u16 error) */
    p = put8(p, 0x02); p = put16(p, 4); p = put16(p, 0); p = put16(p, 0);
    /* 0x10: total_domains */
    p = put8(p, 0x10); p = put16(p, 2); p = put16(p, n);
    /* 0x11: db_rev_count */
    p = put8(p, 0x11); p = put16(p, 2); p = put16(p, 1);
    /* 0x12: domain_list: u8 count, then {u8 len, name, u32 instance,
     * u8 service_data_valid, u32 service_data} */
    uint8_t *tlv = p;
    p = put8(p, 0x12); p += 2;
    uint8_t *body = p;
    unsigned cnt = offset < n ? n - offset : 0;
    p = put8(p, cnt);
    for (unsigned i = offset; i < n; i++) {
        size_t l = strlen(match[i]->name);
        p = put8(p, l);
        memcpy(p, match[i]->name, l); p += l;
        p = put32(p, match[i]->instance);
        p = put8(p, 0);
        p = put32(p, 0);
    }
    put16(tlv + 1, p - body);

    size_t len = p - out;
    out[0] = 2; /* response */
    put16(out + 1, txn);
    put16(out + 3, GET_DOMAIN_LIST);
    put16(out + 5, len - 7);
    return len;
}

int main(void)
{
    int fd = socket(AF_QIPCRTR, SOCK_DGRAM, 0);
    if (fd < 0) {
        klog("socket: %s\n", strerror(errno));
        return 1;
    }
    struct sockaddr_qrtr me;
    socklen_t sl = sizeof(me);
    if (getsockname(fd, (struct sockaddr *)&me, &sl) < 0) {
        klog("getsockname: %s\n", strerror(errno));
        return 1;
    }

    /* Announce the service to the local QRTR name service. */
    struct qrtr_ctrl_pkt pkt = { 0 };
    pkt.cmd = QRTR_TYPE_NEW_SERVER;
    pkt.server.service = SERVREG_LOC_SERVICE;
    pkt.server.instance = SERVREG_LOC_VERSION | (SERVREG_LOC_INSTANCE << 8);
    pkt.server.node = me.sq_node;
    pkt.server.port = me.sq_port;
    struct sockaddr_qrtr ctrl = { AF_QIPCRTR, me.sq_node, QRTR_PORT_CTRL };
    if (sendto(fd, &pkt, sizeof(pkt), 0, (struct sockaddr *)&ctrl, sizeof(ctrl)) < 0) {
        klog("publish: %s\n", strerror(errno));
        return 1;
    }
    klog("serving the service locator (%s)\n", "0x40 v1 i1");

    for (;;) {
        uint8_t in[512], out[2048];
        struct sockaddr_qrtr from;
        socklen_t fl = sizeof(from);
        ssize_t r = recvfrom(fd, in, sizeof(in), 0, (struct sockaddr *)&from, &fl);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            klog("recv: %s\n", strerror(errno));
            return 1;
        }
        if (r < 7 || in[0] != 0) /* requests only */
            continue;
        uint16_t txn, id, mlen;
        memcpy(&txn, in + 1, 2);
        memcpy(&id, in + 3, 2);
        memcpy(&mlen, in + 5, 2);
        if (id != GET_DOMAIN_LIST)
            continue;

        char svc[66] = "";
        uint32_t offset = 0;
        for (size_t i = 7; i + 3 <= (size_t)r;) {
            uint8_t t = in[i];
            uint16_t l;
            memcpy(&l, in + i + 1, 2);
            if (i + 3 + l > (size_t)r)
                break;
            if (t == 0x01 && l < sizeof(svc)) {
                memcpy(svc, in + i + 3, l);
                svc[l] = 0;
            } else if (t == 0x10 && l == 4) {
                memcpy(&offset, in + i + 3, 4);
            }
            i += 3 + l;
        }
        size_t n = domain_list_resp(out, txn, svc, offset);
        sendto(fd, out, n, 0, (struct sockaddr *)&from, fl);
        klog("domain list for %s\n", svc);
    }
}
