/*
 * QCA6490 ("HSP") bring-up over H4 on the UART, in userspace.
 *
 * The stock kernel's hci_uart QCA protocol only knows the ROME flow when
 * attached as a line discipline (no serdev node), and this chip answers
 * the version request with a command complete instead of a vendor event,
 * so the kernel cannot set it up. This follows the mainline btqca/hci_qca
 * flow for WCN6855 (same "hp" firmware family):
 *
 *   power on (/dev/btpower) -> 115200 -> EDL set baudrate 3M -> host 3M
 *   -> EDL version -> EDL board id -> rampatch hpbtfw<rom>.tlv
 *   -> NVM hpnv<rom>[g].<bid> (HCI tag: our baud rate, software in-band
 *      sleep off; deep sleep off: the host here does no IBS)
 *   -> HCI reset
 *
 * Firmware comes from the bluetooth_a partition (vfat, /bt_firmware/image).
 */
#include <errno.h>
#include <time.h>
#include <signal.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/stat.h>

#include "qca_hsp.h"

#ifdef QCA_USE_ALOG
#define LOG_TAG "bt_vendor_diting"
#include <cutils/log.h>
#define QCA_LOG(...) ALOGI(__VA_ARGS__)
#endif
#ifndef QCA_LOG
#define QCA_LOG(...) do { fprintf(stderr, "qca_hsp: " __VA_ARGS__); fputc('\n', stderr); } while (0)
#endif

#define BT_CMD_PWR_CTRL         0xbfad

#define EDL_OPCODE              0xfc00
#define EDL_PATCH_VER_REQ       0x19
#define EDL_PATCH_TLV_REQ       0x1e
#define EDL_GET_BID_REQ         0x23
#define EDL_CMD_REQ_RES_EVT     0x05
#define EDL_SET_BAUDRATE        0xfc48

#define TAG_HCI                 17
#define TAG_DEEP_SLEEP          27
#define TAG_BD_ADDR             2

#define SEG_MAX                 243
#define QCA_BAUD_3200000        17     /* what the stock NVM asks for */

int qca_hsp_power(int on)
{
    int fd = open("/dev/btpower", O_RDWR);
    if (fd < 0) {
        QCA_LOG("open /dev/btpower: %s", strerror(errno));
        return -1;
    }
    int r = ioctl(fd, BT_CMD_PWR_CTRL, (unsigned long) (on ? 1 : 0));
    if (r < 0)
        QCA_LOG("btpower %d: %s", on, strerror(errno));
    close(fd);
    return r;
}

static int set_speed(int fd, speed_t sp, int flow)
{
    struct termios t;
    if (tcgetattr(fd, &t) < 0)
        return -1;
    cfmakeraw(&t);
    t.c_cflag |= CLOCAL | CREAD;
    if (flow)
        t.c_cflag |= CRTSCTS;
    else
        t.c_cflag &= ~CRTSCTS;
    cfsetispeed(&t, sp);
    cfsetospeed(&t, sp);
    return tcsetattr(fd, TCSADRAIN, &t);
}

/* any baud rate (3.2M is not a Bxxx constant): termios2 + BOTHER */
struct kk_termios2 {
    tcflag_t c_iflag, c_oflag, c_cflag, c_lflag;
    cc_t c_line;
    cc_t c_cc[19];
    speed_t c_ispeed, c_ospeed;
};
#define KK_TCGETS2 _IOR('T', 0x2A, struct kk_termios2)
#define KK_TCSETS2 _IOW('T', 0x2B, struct kk_termios2)
#define KK_BOTHER  0010000
#define KK_CBAUD   0010017

static int set_baud(int fd, int baud)
{
    struct kk_termios2 t;
    if (ioctl(fd, KK_TCGETS2, &t) < 0)
        return -1;
    t.c_cflag &= ~KK_CBAUD;
    t.c_cflag |= KK_BOTHER | CRTSCTS | CLOCAL | CREAD;
    t.c_ispeed = t.c_ospeed = baud;
    return ioctl(fd, KK_TCSETS2, &t);
}

static int write_all(int fd, const uint8_t *p, size_t n)
{
    if (getenv("QCA_TRACE") && n < 16) {
        char hex[3 * 16 + 1] = "";
        for (size_t i = 0; i < n; i++)
            sprintf(hex + 3 * i, " %02x", p[i]);
        QCA_LOG("tx%s", hex);
    }
    while (n) {
        ssize_t w = write(fd, p, n);
        if (w < 0) {
            if (errno == EINTR || errno == EAGAIN)
                continue;
            return -1;
        }
        p += w;
        n -= w;
    }
    return 0;
}

static int read_full(int fd, uint8_t *p, size_t n, int ms)
{
    while (n) {
        struct pollfd pf = { fd, POLLIN, 0 };
        int r = poll(&pf, 1, ms);
        if (r <= 0)
            return -1;
        ssize_t got = read(fd, p, n);
        if (got <= 0) {
            if (got < 0 && (errno == EINTR || errno == EAGAIN))
                continue;
            return -1;
        }
        if (getenv("QCA_TRACE")) {
            char hex[3 * 16 + 1] = "";
            for (int i = 0; i < got && i < 16; i++)
                sprintf(hex + 3 * i, " %02x", p[i]);
            QCA_LOG("rx%s%s", hex, got > 16 ? " ..." : "");
        }
        p += got;
        n -= got;
    }
    return 0;
}

/*
 * In-band sleep: the ROM starts with it on, so the controller only listens
 * after a wake indication (0xfd, answered with 0xfc) and may announce sleep
 * (0xfe). Once the NVM is in with software IBS off it stays awake.
 */
#define IBS_WAKE_IND 0xfd
#define IBS_WAKE_ACK 0xfc
#define IBS_SLEEP_IND 0xfe
static int ibs_asleep = 1;

/* next HCI event: buf gets [evcode, plen, params...]; other packets skipped */
static int read_event(int fd, uint8_t *buf, int ms)
{
    for (;;) {
        uint8_t type;
        if (read_full(fd, &type, 1, ms) < 0)
            return -1;
        if (type == 0x04) {
            if (read_full(fd, buf, 2, ms) < 0 || read_full(fd, buf + 2, buf[1], ms) < 0)
                return -1;
            return buf[1] + 2;
        } else if (type == 0x02) {
            uint8_t h[4], junk[1024];
            if (read_full(fd, h, 4, ms) < 0)
                return -1;
            int l = h[2] | h[3] << 8;
            if (l > (int) sizeof junk || read_full(fd, junk, l, ms) < 0)
                return -1;
        } else {
            if (type == IBS_WAKE_IND) {     /* the controller wants to send: ack */
                uint8_t c = IBS_WAKE_ACK;
                write_all(fd, &c, 1);
            } else if (type == IBS_SLEEP_IND) {
                /* its tx side going idle; our side stays awake (we never
                 * send a sleep indication), so nothing to do */
            } else if (type != IBS_WAKE_ACK)
                QCA_LOG("unexpected byte 0x%02x", type);
        }
    }
}

static void ibs_wake(int fd)
{
    for (int i = 0; i < 3 && ibs_asleep; i++) {
        uint8_t c = IBS_WAKE_IND;
        write_all(fd, &c, 1);
        while (read_full(fd, &c, 1, 40) == 0) {
            if (c == IBS_WAKE_ACK) {
                ibs_asleep = 0;
                break;
            }
            if (c == IBS_WAKE_IND) {        /* it wants to talk: ack it */
                c = IBS_WAKE_ACK;
                write_all(fd, &c, 1);
            }
        }
    }
    ibs_asleep = 0;         /* the ROM and the controller after the NVM never ack */
}

static int send_cmd(int fd, uint16_t op, const uint8_t *p, uint8_t n)
{
    uint8_t b[4 + 255];
    if (ibs_asleep)
        ibs_wake(fd);
    b[0] = 0x01;
    b[1] = op & 0xff;
    b[2] = op >> 8;
    b[3] = n;
    memcpy(b + 4, p, n);
    return write_all(fd, b, 4 + n);
}

/*
 * Run an EDL request; returns the reply's payload. This chip answers with
 * a command complete: {ncmd, 0xfc00, status, rtype, len, payload}; older
 * ones (ROME) with a vendor event {EDL_CMD_REQ_RES_EVT, rtype, payload}.
 */
static const uint8_t *edl_req(int fd, uint8_t sub, uint8_t rtype, uint8_t *ev, int *left)
{
    if (send_cmd(fd, EDL_OPCODE, &sub, 1) < 0)
        return NULL;
    for (int tries = 0; tries < 4; tries++) {
        int n = read_event(fd, ev, 2000);
        if (n < 0)
            return NULL;
        if (ev[0] == 0x0e && n >= 8 && ev[3] == (EDL_OPCODE & 0xff) && ev[4] == EDL_OPCODE >> 8
                && ev[6] == rtype) {
            if (ev[5])
                QCA_LOG("edl 0x%02x: status %d", sub, ev[5]);
            *left = n - 8 < ev[7] ? n - 8 : ev[7];
            return ev + 8;
        }
        if (ev[0] == 0xff && n >= 4 && ev[2] == EDL_CMD_REQ_RES_EVT && ev[3] == rtype) {
            *left = n - 4;
            return ev + 4;
        }
        char hex[3 * 40 + 1] = "";
        for (int i = 0; i < n && i < 40; i++)
            sprintf(hex + 3 * i, " %02x", ev[i]);
        QCA_LOG("edl 0x%02x: skipping event%s", sub, hex);
    }
    return NULL;
}

static uint8_t *load(const char *path, size_t *len)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return NULL;
    struct stat st;
    uint8_t *b = NULL;
    if (fstat(fd, &st) == 0 && st.st_size > 0 && (b = malloc(st.st_size))) {
        size_t got = 0;
        while (got < (size_t) st.st_size) {
            ssize_t r = read(fd, b + got, st.st_size - got);
            if (r <= 0)
                break;
            got += r;
        }
        if (got != (size_t) st.st_size) {
            free(b);
            b = NULL;
        }
        *len = got;
    }
    close(fd);
    return b;
}

/* mode: the patch header's download mode; 0 = an event for every segment */
static int download(int fd, const uint8_t *data, size_t len, int mode)
{
    uint8_t cmd[2 + SEG_MAX], ev[260];
    size_t off = 0;
    int segs = 0;
    while (off < len) {
        size_t n = len - off > SEG_MAX ? SEG_MAX : len - off;
        int last = off + n == len || n < SEG_MAX;
        cmd[0] = EDL_PATCH_TLV_REQ;
        cmd[1] = n;
        memcpy(cmd + 2, data + off, n);
        if (send_cmd(fd, EDL_OPCODE, cmd, n + 2) < 0)
            return -1;
        if (!mode || last) {
            int r = read_event(fd, ev, 3000);
            if (r < 0 && segs == 0) {       /* asleep after the patch? */
                QCA_LOG("no reply for the first segment: waking it");
                ibs_asleep = 1;
                if (send_cmd(fd, EDL_OPCODE, cmd, n + 2) < 0)
                    return -1;
                r = read_event(fd, ev, 3000);
            }
            if (r < 0) {
                QCA_LOG("no reply for segment %d (offset %zu)", segs, off);
                return -1;
            }
        }
        off += n;
        segs++;
    }
    /* the chip may send a vendor event and a command complete for the last one */
    int n;
    while ((n = read_event(fd, ev, 100)) >= 0)
        QCA_LOG("after download: event %02x %02x %02x %02x %02x %02x", ev[0], ev[1], ev[2],
                ev[3], ev[4], n > 5 ? ev[5] : 0);
    QCA_LOG("downloaded %zu bytes in %d segments (mode %d)", len, segs, mode);
    return 0;
}

static void patch_nvm(uint8_t *f, size_t len, uint8_t baud, uint8_t *bdaddr_out)
{
    if (len < 4)
        return;
    uint32_t tl = f[0] | f[1] << 8 | f[2] << 16 | (uint32_t) f[3] << 24;
    size_t length = tl >> 8, idx = 0;
    uint8_t *d = f + 4;
    if (length + 4 > len)
        length = len - 4;
    while (idx + 12 <= length) {
        uint8_t *t = d + idx;
        int tag = t[0] | t[1] << 8, tl2 = t[2] | t[3] << 8;
        uint8_t *v = t + 12;
        if (idx + 12 + tl2 > length)
            break;
        if (tag == TAG_HCI && tl2 >= 3) {
            QCA_LOG("nvm HCI tag %02x %02x %02x -> ibs off, baud %d", v[0], v[1], v[2], baud);
            v[0] &= ~0x80;
            v[1] = baud;
        } else if (tag == TAG_DEEP_SLEEP && tl2 >= 1) {
            QCA_LOG("nvm deep sleep %02x -> off", v[0]);
            v[0] &= ~0x01;
        } else if (tag == TAG_BD_ADDR && tl2 == 6 && bdaddr_out) {
            memcpy(bdaddr_out, v, 6);
        }
        idx += 12 + tl2;
    }
}

int qca_hsp_setup(int fd, const char *fwdir, uint8_t *bdaddr_out)
{
    /* the ROM does not ack a wake indication, but needs one before it listens */
    ibs_asleep = 1;
    uint8_t ev[260], b;
    const uint8_t *p;
    int left;
    char path[256];

    /* 1. version, at the ROM's 115200 */
    set_speed(fd, B115200, 1);
    tcflush(fd, TCIOFLUSH);
    usleep(50000);
    while (read_event(fd, ev, 100) >= 0)  /* anything the chip says at power on */
        QCA_LOG("at power on: event 0x%02x len %d", ev[0], ev[1]);
    p = edl_req(fd, EDL_PATCH_VER_REQ, EDL_PATCH_VER_REQ, ev, &left);
    if (!p || left < 12) {
        QCA_LOG("no version reply");
        return -1;
    }

    /* 2. 3 Mbaud: the request has no reply; check with a second version read */
    uint8_t baud = 0;
    if (!getenv("QCA_SLOW")) {
        const char *d = getenv("QCA_BAUD_DELAY");
        b = QCA_BAUD_3200000;
        set_speed(fd, B115200, 0);
        if (send_cmd(fd, EDL_SET_BAUDRATE, &b, 1) < 0)
            return -1;
        tcdrain(fd);
        usleep(d ? atoi(d) * 1000 : 300000);
        set_baud(fd, 3200000);
        while (read_event(fd, ev, 100) >= 0)  /* a baud rate vendor event, maybe */
            QCA_LOG("after baud change: event %02x %02x %02x %02x", ev[0], ev[1], ev[2], ev[3]);
        p = edl_req(fd, EDL_PATCH_VER_REQ, EDL_PATCH_VER_REQ, ev, &left);
        if (p && left >= 12) {
            baud = QCA_BAUD_3200000;
        } else {
            QCA_LOG("no reply at 3.2M: staying at 115200");
            set_speed(fd, B115200, 1);
            tcflush(fd, TCIOFLUSH);
            p = edl_req(fd, EDL_PATCH_VER_REQ, EDL_PATCH_VER_REQ, ev, &left);
            if (!p || left < 12)
                return -1;
        }
    }
    uint32_t product = p[0] | p[1] << 8 | p[2] << 16 | (uint32_t) p[3] << 24;
    uint16_t patch = p[4] | p[5] << 8, rom = p[6] | p[7] << 8;
    uint32_t soc_id = p[8] | p[9] << 8 | p[10] << 16 | (uint32_t) p[11] << 24;
    uint8_t romv = ((rom & 0x0f00) >> 4) | (rom & 0x000f);
    QCA_LOG("product 0x%08x patch 0x%04x rom 0x%04x soc 0x%08x -> rom_ver %02x",
            product, patch, rom, soc_id, romv);

    /* 3. board id */
    uint16_t bid = 0;
    p = edl_req(fd, EDL_GET_BID_REQ, EDL_GET_BID_REQ, ev, &left);
    if (p)
        QCA_LOG("bid reply: %d bytes %02x %02x %02x", left, p[-1], p[0], p[1]);
    if (p && left >= 2)
        bid = p[0] << 8 | p[1];
    QCA_LOG("board id 0x%x", bid);

    /* 4. rampatch */
    size_t len;
    snprintf(path, sizeof path, "%s/hpbtfw%02x.tlv", fwdir, romv);
    uint8_t *fw = load(path, &len);
    if (!fw || len < 20) {
        QCA_LOG("cannot read %s", path);
        return -1;
    }
    int mode = fw[14];
    QCA_LOG("%s: %zu bytes, type %d, download mode %d", path, len, fw[0], mode);
    int r = download(fd, fw, len, mode);
    free(fw);
    if (r < 0)
        return -1;
    /* the patched firmware runs in-band sleep and starts with our side asleep */
    usleep(10000);
    ibs_asleep = 1;

    /* 5. NVM */
    const char *gf = (soc_id & 0xff00) == 0x1200 ? "g" : "";
    fw = NULL;
    if (bid && bid != 0xffff) {
        snprintf(path, sizeof path, "%s/hpnv%02x%s.%x", fwdir, romv, gf, bid);
        fw = load(path, &len);
    }
    if (!fw) {
        snprintf(path, sizeof path, "%s/hpnv%02x%s.bin", fwdir, romv, gf);
        fw = load(path, &len);
    }
    if (!fw) {
        QCA_LOG("cannot read %s", path);
        return -1;
    }
    QCA_LOG("%s: %zu bytes", path, len);
    if (!getenv("QCA_NVM_RAW"))
        patch_nvm(fw, len, baud, bdaddr_out);
    r = download(fd, fw, len, 0);
    free(fw);
    if (r < 0)
        return -1;

    /* 6. HCI reset proves the controller is up; after the NVM it restarts
     * its UART and, like the ROM, wants a wake byte first */
    usleep(10000);
    ibs_asleep = 1;
    if (send_cmd(fd, 0x0c03, NULL, 0) < 0)
        return -1;
    for (int i = 0; i < 4; i++) {
        int n = read_event(fd, ev, 2000);
        if (n < 0)
            break;
        if (ev[0] == 0x0e && n >= 6 && ev[3] == 0x03 && ev[4] == 0x0c) {
            QCA_LOG("HCI reset status %d", ev[5]);
            return ev[5] ? -1 : 0;
        }
        QCA_LOG("waiting for reset: event 0x%02x", ev[0]);
    }
    QCA_LOG("no HCI reset reply");
    if (getenv("QCA_PROBE")) {
        static const int rates[] = { 3000000, 3200000, 115200, 2000000, 4000000 };
        for (unsigned k = 0; k < sizeof rates / sizeof rates[0]; k++) {
            set_baud(fd, rates[k]);
            tcflush(fd, TCIOFLUSH);
            ibs_asleep = 1;
            send_cmd(fd, 0x0c03, NULL, 0);
            int n = read_event(fd, ev, 500);
            QCA_LOG("probe %d: %s", rates[k], n > 0 ? "event" : "nothing");
            if (n > 0 && ev[0] == 0x0e) {
                QCA_LOG("controller is at %d", rates[k]);
                return 0;
            }
        }
    }
    return -1;
}

/* EDL write BD address (mainline qca_set_bdaddr): bytes in display order */
int qca_hsp_set_bdaddr(int fd, const uint8_t *addr)
{
    uint8_t ev[260];
    if (send_cmd(fd, 0xfc14, addr, 6) < 0)
        return -1;
    for (int i = 0; i < 3; i++) {
        int n = read_event(fd, ev, 1000);
        if (n < 0)
            break;
        if (ev[0] == 0xff || (ev[0] == 0x0e && ev[3] == 0x14 && ev[4] == 0xfc))
            return 0;
    }
    QCA_LOG("no reply to write BD address");
    return -1;
}

int qca_hsp_open(const char *tty, const char *fwdir, uint8_t *bdaddr_out)
{
    int fd = -1;
    for (int attempt = 0; attempt < 2; attempt++) {
        qca_hsp_power(0);
        usleep(500000);
        if (qca_hsp_power(1) < 0)
            return -1;
        usleep(200000);
        fd = open(tty, O_RDWR | O_NOCTTY);
        if (fd < 0) {
            QCA_LOG("open %s: %s", tty, strerror(errno));
            return -1;
        }
        if (qca_hsp_setup(fd, fwdir, bdaddr_out) == 0)
            return fd;
        close(fd);
        fd = -1;
        QCA_LOG("setup failed (attempt %d)", attempt + 1);
    }
    qca_hsp_power(0);
    return -1;
}

#ifdef QCA_HSP_MAIN
int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "-d")) {   /* detach: adb shell sessions get cut */
        argv++; argc--;
        if (fork())
            return 0;
        setsid();
        int l = open("/data/local/tmp/fw.log", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        dup2(l, 1); dup2(l, 2);
        signal(SIGHUP, SIG_IGN);
    }
    const char *dir = argc > 1 ? argv[1] : "/bt_firmware/image";
    uint8_t a[6] = { 0 }, ev[260];
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    int fd = qca_hsp_open("/dev/ttyHS0", dir, a);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    printf("bring-up took %.2f s\n", (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9);
    if (fd < 0)
        return 1;
    if (argc > 3) {                         /* aa:bb:cc:dd:ee:ff */
        unsigned v[6];
        if (sscanf(argv[3], "%x:%x:%x:%x:%x:%x", v, v + 1, v + 2, v + 3, v + 4, v + 5) == 6) {
            uint8_t w[6];
            for (int i = 0; i < 6; i++) w[i] = v[i];
            printf("set bdaddr: %d\n", qca_hsp_set_bdaddr(fd, w));
        }
    }
    send_cmd(fd, 0x1009, NULL, 0);          /* read BD_ADDR */
    if (read_event(fd, ev, 2000) >= 12 && ev[0] == 0x0e)
        printf("BD_ADDR %02x:%02x:%02x:%02x:%02x:%02x (nvm %02x:%02x:%02x:%02x:%02x:%02x)\n",
               ev[11], ev[10], ev[9], ev[8], ev[7], ev[6], a[5], a[4], a[3], a[2], a[1], a[0]);
    send_cmd(fd, 0x1001, NULL, 0);          /* read local version */
    if (read_event(fd, ev, 2000) >= 14 && ev[0] == 0x0e)
        printf("HCI ver %d rev 0x%04x LMP ver %d manufacturer %d subver 0x%04x\n", ev[6],
               ev[7] | ev[8] << 8, ev[9], ev[10] | ev[11] << 8, ev[12] | ev[13] << 8);
    if (argc > 2)
        sleep(atoi(argv[2]));
    close(fd);
    qca_hsp_power(0);
    return 0;
}
#endif
