/*
 * libbt-vendor for diting (QCA6490 on /dev/ttyHS0), for KitKat's bluedroid.
 *
 * USERIAL_OPEN powers the controller, downloads the rampatch and NVM from
 * the bluetooth_a partition (/bt_firmware/image) and leaves it in H4 at
 * 3.2 Mbaud (qca_hsp.c), then programs the BD address bluedroid gave us
 * (it keeps one in bt_config.xml). So FW_CFG has nothing left to do.
 *
 * The firmware runs UART in-band sleep (IBS) whatever the NVM says: when
 * its transmit side has been idle it sends a wake indication (0xfd) before
 * the next packet and waits for our ack (0xfc). bluedroid's H4 parser drops
 * those bytes and the controller then stalls. So bluedroid does not get the
 * tty: it gets one end of a socketpair, and a relay thread here copies
 * packets both ways, answering wake indications and dropping IBS bytes
 * found between packets. We never send a sleep indication, so the
 * controller's receive side stays awake.
 */
#define LOG_TAG "bt_vendor_diting"
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/socket.h>
#include <cutils/log.h>

#include "bt_vendor_lib.h"
#include "qca_hsp.h"

#define BT_TTY      "/dev/ttyHS0"
#define BT_FW_DIR   "/bt_firmware/image"

#define IBS_WAKE_IND    0xfd
#define IBS_WAKE_ACK    0xfc
#define IBS_SLEEP_IND   0xfe

static const bt_vendor_callbacks_t *cb;
static unsigned char bdaddr[6];
static int tty = -1, app = -1, stack = -1;  /* app: our end, stack: bluedroid's */
static int stop_pipe[2] = { -1, -1 };
static pthread_t relay_thread;
static int relay_running;
static int got_wake_ack;
static unsigned ibs_count[3];       /* wake ind, sleep ind, wake ack received */

static int write_all(int fd, const unsigned char *p, size_t n)
{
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

/* H4 framing of the controller's stream, so IBS bytes are only taken
 * between packets */
static struct {
    int state;              /* 0: between packets, 1: header, 2: payload */
    unsigned char type, hdr[4];
    int hlen, got, left;
} rx;

static int hdr_len(unsigned char type)
{
    switch (type) {
    case 0x04: return 2;    /* event: code, len */
    case 0x02: return 4;    /* ACL: handle(2), len(2) */
    case 0x03: return 3;    /* SCO: handle(2), len */
    case 0x01: return 3;    /* command (never from the controller) */
    }
    return 0;
}

static int payload_len(void)
{
    switch (rx.type) {
    case 0x04: return rx.hdr[1];
    case 0x02: return rx.hdr[2] | rx.hdr[3] << 8;
    default:   return rx.hdr[2];
    }
}

/* filter n bytes from the controller into out; returns the bytes kept */
static int rx_filter(const unsigned char *in, int n, unsigned char *out)
{
    int k = 0;
    for (int i = 0; i < n; i++) {
        unsigned char b = in[i];
        switch (rx.state) {
        case 0:
            if (b == IBS_WAKE_IND) {
                unsigned char ack = IBS_WAKE_ACK;
                write_all(tty, &ack, 1);
                ibs_count[0]++;
                continue;
            }
            if (b == IBS_SLEEP_IND) {
                ibs_count[1]++;
                continue;
            }
            if (b == IBS_WAKE_ACK) {
                ibs_count[2]++;
                got_wake_ack = 1;
                continue;
            }
            if (!hdr_len(b)) {
                ALOGW("dropping stray byte 0x%02x", b);
                continue;
            }
            rx.type = b;
            rx.hlen = hdr_len(b);
            rx.got = 0;
            rx.state = 1;
            out[k++] = b;
            break;
        case 1:
            rx.hdr[rx.got++] = b;
            out[k++] = b;
            if (rx.got == rx.hlen) {
                rx.left = payload_len();
                rx.state = rx.left ? 2 : 0;
            }
            break;
        case 2:
            out[k++] = b;
            if (--rx.left == 0)
                rx.state = 0;
            break;
        }
    }
    return k;
}

static long long now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

/*
 * Like hci_qca: after our side has been idle, send a wake indication and
 * wait for the ack before the next packet (the controller may have put its
 * receiver to sleep). Bytes read meanwhile go through the filter to app.
 */
static void wake_controller(unsigned char *out)
{
    static unsigned char in[4096];
    for (int tries = 0; tries < 3; tries++) {
        unsigned char c = IBS_WAKE_IND;
        got_wake_ack = 0;
        write_all(tty, &c, 1);
        long long until = now_ms() + 30;
        while (!got_wake_ack) {
            int left = (int) (until - now_ms());
            struct pollfd pf = { tty, POLLIN, 0 };
            if (left <= 0 || poll(&pf, 1, left) <= 0)
                break;
            ssize_t n = read(tty, in, sizeof in);
            if (n <= 0)
                break;
            int k = rx_filter(in, n, out);
            if (k)
                write_all(app, out, k);
        }
        if (got_wake_ack)
            return;
    }
    ALOGW("no wake ack from the controller");
}

static void *relay(void *arg)
{
    (void) arg;
    unsigned char in[4096], out[4096];
    struct pollfd pf[3] = {
        { tty, POLLIN, 0 }, { app, POLLIN, 0 }, { stop_pipe[0], POLLIN, 0 },
    };
    memset(&rx, 0, sizeof rx);
    long long last_tx = 0, last_log = now_ms();
    for (;;) {
        if (poll(pf, 3, -1) < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (pf[2].revents)
            break;
        if (pf[0].revents & (POLLIN | POLLERR | POLLHUP)) {
            ssize_t n = read(tty, in, sizeof in);
            if (n <= 0) {
                if (n < 0 && (errno == EINTR || errno == EAGAIN))
                    continue;
                ALOGE("tty read: %s", n ? strerror(errno) : "EOF");
                break;
            }
            int k = rx_filter(in, n, out);
            if (k && write_all(app, out, k) < 0)
                break;
        }
        if (pf[1].revents & (POLLIN | POLLERR | POLLHUP)) {
            ssize_t n = read(app, in, sizeof in);
            if (n <= 0) {
                if (n < 0 && (errno == EINTR || errno == EAGAIN))
                    continue;
                break;      /* bluedroid closed its end */
            }
            long long t = now_ms();
            if (t - last_tx > 100)
                wake_controller(out);
            last_tx = now_ms();
            if (t - last_log > 10000) {
                ALOGI("ibs: %u wake ind, %u sleep ind, %u wake ack from the controller",
                      ibs_count[0], ibs_count[1], ibs_count[2]);
                last_log = t;
            }
            if (write_all(tty, in, n) < 0) {
                ALOGE("tty write: %s", strerror(errno));
                break;
            }
        }
    }
    ALOGI("relay stopped");
    return NULL;
}

static void close_all(void)
{
    if (relay_running) {
        unsigned char c = 0;
        write_all(stop_pipe[1], &c, 1);
        pthread_join(relay_thread, NULL);
        relay_running = 0;
    }
    int *fds[] = { &tty, &app, &stack, &stop_pipe[0], &stop_pipe[1] };
    for (unsigned i = 0; i < sizeof fds / sizeof fds[0]; i++) {
        if (*fds[i] >= 0)
            close(*fds[i]);
        *fds[i] = -1;
    }
}

static int open_all(void)
{
    static const unsigned char zero[6];
    int sv[2];

    tty = qca_hsp_open(BT_TTY, BT_FW_DIR, NULL);
    if (tty < 0) {
        ALOGE("controller bring-up failed");
        return -1;
    }
    if (memcmp(bdaddr, zero, 6))
        qca_hsp_set_bdaddr(tty, bdaddr);
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) < 0 || pipe(stop_pipe) < 0) {
        ALOGE("socketpair/pipe: %s", strerror(errno));
        return -1;
    }
    app = sv[0];
    stack = sv[1];
    if (pthread_create(&relay_thread, NULL, relay, NULL)) {
        ALOGE("relay thread failed");
        return -1;
    }
    relay_running = 1;
    return 0;
}

static int vnd_init(const bt_vendor_callbacks_t *p_cb, unsigned char *local_bdaddr)
{
    cb = p_cb;
    if (local_bdaddr)
        memcpy(bdaddr, local_bdaddr, sizeof bdaddr);
    ALOGI("init");
    return 0;
}

static int vnd_op(bt_vendor_opcode_t opcode, void *param)
{
    switch (opcode) {
    case BT_VND_OP_POWER_CTRL: {
        int state = *(int *) param;
        ALOGI("power %s", state == BT_VND_PWR_ON ? "on" : "off");
        if (state != BT_VND_PWR_ON) {   /* on: done in USERIAL_OPEN */
            close_all();
            qca_hsp_power(0);
        }
        return 0;
    }
    case BT_VND_OP_USERIAL_OPEN: {
        int *fds = (int *) param, i;
        close_all();
        if (open_all() < 0) {
            close_all();
            qca_hsp_power(0);
            return 0;
        }
        for (i = 0; i < CH_MAX; i++)
            fds[i] = stack;
        return 1;
    }
    case BT_VND_OP_USERIAL_CLOSE:
        close_all();
        return 0;
    case BT_VND_OP_FW_CFG:
        cb->fwcfg_cb(BT_VND_OP_RESULT_SUCCESS);
        return 0;
    case BT_VND_OP_SCO_CFG:
        cb->scocfg_cb(BT_VND_OP_RESULT_SUCCESS);
        return 0;
    case BT_VND_OP_GET_LPM_IDLE_TIMEOUT:
        *(uint32_t *) param = 3000;
        return 0;
    case BT_VND_OP_LPM_SET_MODE:
        cb->lpm_cb(BT_VND_OP_RESULT_SUCCESS);
        return 0;
    case BT_VND_OP_LPM_WAKE_SET_STATE:
        return 0;
    case BT_VND_OP_EPILOG:
        cb->epilog_cb(BT_VND_OP_RESULT_SUCCESS);
        return 0;
    }
    return -1;
}

static void vnd_cleanup(void)
{
    close_all();
    qca_hsp_power(0);
    cb = NULL;
}

const bt_vendor_interface_t BLUETOOTH_VENDOR_LIB_INTERFACE = {
    sizeof(bt_vendor_interface_t),
    vnd_init,
    vnd_op,
    vnd_cleanup,
};
