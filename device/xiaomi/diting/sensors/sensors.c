/*
 * sensors.diting: KitKat sensors HAL for the Xiaomi 12T Pro.
 *
 * The sensors sit behind the Qualcomm Sensor Core on the SLPI. This HAL
 * talks to it directly over QMI/QRTR (ssc.c) - no stock HAL, protobuf or
 * HIDL. Needs the SLPI running and the stock sscrpcd serving its sensors PD
 * (native/kksensors.sh); until they are up the HAL keeps retrying in poll().
 *
 * Sensors (SSC data type):
 *  - accelerometer ("accel", LSM6DSO): streaming, sns_std_sensor_event
 *    (1025) data[0..2] in m/s^2, already in the Android axes
 *  - ambient light ("ambient_light_cal_strm", front STK3BCX under the
 *    panel): Xiaomi's calibrated stream, 1025, data[0] = lux (then raw
 *    channels), streamed at 5 Hz. The plain "ambient_light" sensor only
 *    reports when the display state changes (backlight), not when the room
 *    light does; it is the fallback if the stream is missing.
 *  - proximity ("proximity", Xiaomi's own algorithm, vendor "XiaoMi(V1.1)"):
 *    on-change; sns_proximity_event (769: near_far = 1, raw_adc = 2,
 *    status = 3; the stock HAL drops status 0 = unreliable) and a recurrent
 *    event (1031: near_far = 1, ..., debug count = 3). near_far follows
 *    sns_proximity_event_type: 0 = far, 1 = near. Reported as 0 cm (near) or
 *    5 cm (far); far until the SSC says otherwise.
 */
#define LOG_TAG "sensors.diting"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <cutils/log.h>
#include <hardware/hardware.h>
#include <hardware/sensors.h>

#include "ssc.h"

#ifndef CLOCK_BOOTTIME
#define CLOCK_BOOTTIME 7
#endif

enum { H_ACCEL = 1, H_LIGHT, H_PROX, NSENS = 3 };
#define PROX_FAR 5.0f

static const struct sensor_t sensor_list[NSENS] = {
    {
        .name = "LSM6DSO Accelerometer",
        .vendor = "STMicroelectronics",
        .version = 1,
        .handle = H_ACCEL,
        .type = SENSOR_TYPE_ACCELEROMETER,
        .maxRange = 156.9064f,      /* 16 g */
        .resolution = 0.0047884f,
        .power = 0.15f,
        .minDelay = 5000,           /* 200 Hz */
    },
    {
        .name = "STK3BCX Ambient Light Sensor",
        .vendor = "Sensortek",
        .version = 1,
        .handle = H_LIGHT,
        .type = SENSOR_TYPE_LIGHT,
        .maxRange = 60000.0f,
        .resolution = 1.0f,
        .power = 0.1f,
        .minDelay = 0,              /* on-change */
    },
    {
        .name = "Proximity Sensor",
        .vendor = "Xiaomi",
        .version = 1,
        .handle = H_PROX,
        .type = SENSOR_TYPE_PROXIMITY,
        .maxRange = PROX_FAR,
        .resolution = PROX_FAR,
        .power = 0.1f,
        .minDelay = 0,              /* on-change */
    },
};

struct sens {
    const char *ssc_type;
    const char *ssc_type_alt;       /* looked up if ssc_type is missing */
    int streaming;
    int fixed_hz;                   /* streaming at want_hz, setDelay ignored */
    int alt;                        /* this connection uses ssc_type_alt */
    uint64_t lo, hi;                /* SUID, 0 = not found */
    int want, on;                   /* enabled by the framework / at the SSC */
    float want_hz, on_hz;
    float last;                     /* proximity: last reported distance */
};

/* the alternative type is on-change */
static int streams(const struct sens *s) { return s->streaming && !s->alt; }

struct ctx {
    struct sensors_poll_device_t dev;
    pthread_mutex_t lock;
    int wake[2];
    struct ssc ssc;
    int connected;
    int attempts;                   /* connect_ssc calls so far */
    struct sens s[NSENS + 1];       /* by handle */
    int64_t ts_off;                 /* boottime - SSC time (ns), smallest seen */
    sensors_event_t *out;
    int nout, max;
};

static int64_t now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_BOOTTIME, &t);
    return (int64_t)t.tv_sec * 1000000000LL + t.tv_nsec;
}

/* SSC timestamps are QTimer ticks (19.2 MHz). The offset to boottime is
 * estimated as the smallest (arrival - sample time) seen. */
static int64_t event_time(struct ctx *x, uint64_t ticks)
{
    if (!ticks)
        return now_ns();
    int64_t t = (int64_t)(ticks / 12 * 625 + ticks % 12 * 625 / 12);
    int64_t now = now_ns(), off = now - t;
    if (!x->ts_off || off < x->ts_off)
        x->ts_off = off;
    t += x->ts_off;
    return t > now ? now : t;
}

static sensors_event_t *new_event(struct ctx *x, int h, int type, uint64_t ts)
{
    if (x->nout >= x->max)
        return NULL;
    sensors_event_t *e = &x->out[x->nout++];
    memset(e, 0, sizeof(*e));
    e->version = sizeof(*e);
    e->sensor = h;
    e->type = type;
    e->timestamp = event_time(x, ts);
    return e;
}

static void on_event(void *c, uint64_t lo, uint64_t hi, uint32_t mid, uint64_t ts,
                     const uint8_t *p, size_t n)
{
    struct ctx *x = c;
    int h;
    for (h = 1; h <= NSENS; h++)
        if (x->s[h].lo == lo && x->s[h].hi == hi && x->s[h].lo)
            break;
    if (h > NSENS || !x->s[h].on)
        return;
    float d[8];
    sensors_event_t *e;
    switch (h) {
    case H_ACCEL:
        if (mid != SSC_MSGID_SENSOR_EVENT || ssc_sensor_floats(p, n, d, 8) < 3)
            return;
        if (!(e = new_event(x, h, SENSOR_TYPE_ACCELEROMETER, ts)))
            return;
        e->acceleration.x = d[0];
        e->acceleration.y = d[1];
        e->acceleration.z = d[2];
        e->acceleration.status = SENSOR_STATUS_ACCURACY_HIGH;
        break;
    case H_LIGHT:
        if (mid != SSC_MSGID_SENSOR_EVENT || ssc_sensor_floats(p, n, d, 8) < 1)
            return;
        if (!(e = new_event(x, h, SENSOR_TYPE_LIGHT, ts)))
            return;
        e->light = d[0] < 0 ? 0 : d[0];
        break;
    case H_PROX: {
        uint64_t nf, st;
        if (mid != 769 && mid != 1031)
            return;
        if (ssc_pb_uint(p, n, 1, &nf))
            return;
        if (mid == 769 && !ssc_pb_uint(p, n, 3, &st) && st == 0)
            return;                 /* unreliable */
        float dist = nf == 1 ? 0.0f : PROX_FAR;
        if (dist == x->s[h].last)
            return;
        if (!(e = new_event(x, h, SENSOR_TYPE_PROXIMITY, ts)))
            return;
        e->distance = dist;
        x->s[h].last = dist;
        break;
    }
    }
}

static int connect_ssc(struct ctx *x)
{
    if (ssc_open(&x->ssc, 1000))
        return -1;
    int found = 0, missing = 0;
    for (int h = 1; h <= NSENS; h++) {
        struct sens *s = &x->s[h];
        uint64_t lo[4], hi[4];
        int n = ssc_lookup(&x->ssc, s->ssc_type, lo, hi, 4, 2000);
        s->on = 0;
        s->on_hz = 0;
        s->lo = s->hi = 0;
        s->alt = 0;
        /* The SSC registers its sensors over several seconds after boot: a
         * missing type only counts as missing (and the alternative is used)
         * after ~20 s of attempts. */
        if (n <= 0 && s->ssc_type_alt && x->attempts >= 10) {
            ALOGW("no %s sensor at the SSC, using %s", s->ssc_type, s->ssc_type_alt);
            n = ssc_lookup(&x->ssc, s->ssc_type_alt, lo, hi, 4, 2000);
            s->alt = n > 0;
        }
        const char *type = s->alt ? s->ssc_type_alt : s->ssc_type;
        if (n <= 0) {
            ALOGE("no %s sensor at the SSC (%d)", type, n);
            missing++;
            continue;
        }
        s->lo = lo[0];
        s->hi = hi[0];
        found++;
        ALOGI("%s: %016llx%016llx", type, (unsigned long long)s->hi,
              (unsigned long long)s->lo);
    }
    x->attempts++;
    if (!found || (missing && x->attempts < 12)) {
        ssc_close(&x->ssc);
        return -1;
    }
    x->connected = 1;
    return 0;
}

static void kick(struct ctx *x)
{
    char c = 1;
    write(x->wake[1], &c, 1);       /* poll() applies the change */
}

static int dev_activate(struct sensors_poll_device_t *d, int handle, int enabled)
{
    struct ctx *x = (struct ctx *)d;
    if (handle < 1 || handle > NSENS)
        return -EINVAL;
    pthread_mutex_lock(&x->lock);
    x->s[handle].want = !!enabled;
    pthread_mutex_unlock(&x->lock);
    kick(x);
    return 0;
}

static int dev_set_delay(struct sensors_poll_device_t *d, int handle, int64_t ns)
{
    struct ctx *x = (struct ctx *)d;
    if (handle < 1 || handle > NSENS)
        return -EINVAL;
    if (!streams(&x->s[handle]) || x->s[handle].fixed_hz)
        return 0;
    float hz = ns > 0 ? 1e9f / ns : 50.0f;
    if (hz > 200) hz = 200;
    if (hz < 5) hz = 5;
    pthread_mutex_lock(&x->lock);
    x->s[handle].want_hz = hz;
    pthread_mutex_unlock(&x->lock);
    kick(x);
    return 0;
}

/* bring the SSC requests in line with what the framework wants */
static int apply(struct ctx *x)
{
    for (int h = 1; h <= NSENS; h++) {
        struct sens *s = &x->s[h];
        pthread_mutex_lock(&x->lock);
        int want = s->want;
        float hz = s->want_hz;
        pthread_mutex_unlock(&x->lock);
        if (!s->lo || (want == s->on && (!want || !streams(s) || hz == s->on_hz)))
            continue;
        int e;
        if (want) {
            e = ssc_enable(&x->ssc, s->lo, s->hi, streams(s) ? hz : 0);
            if (h == H_PROX && !s->on)
                s->last = -1;       /* report the first state again */
        } else {
            e = ssc_disable(&x->ssc, s->lo, s->hi);
        }
        if (e) {
            ALOGE("%s %s: %d", want ? "enable" : "disable", s->ssc_type, e);
            return e;
        }
        s->on = want;
        s->on_hz = want ? hz : 0;
    }
    return 0;
}

static int dev_poll(struct sensors_poll_device_t *d, sensors_event_t *data, int count)
{
    struct ctx *x = (struct ctx *)d;
    for (;;) {
        if (!x->connected && connect_ssc(x)) {
            /* SSC not up yet (SLPI / sscrpcd start after system_server) */
            struct pollfd w = { x->wake[0], POLLIN, 0 };
            poll(&w, 1, 2000);
            char buf[16];
            if (w.revents & POLLIN) read(x->wake[0], buf, sizeof(buf));
            continue;
        }
        if (apply(x)) {
            ssc_close(&x->ssc);
            x->connected = 0;
            continue;
        }
        x->out = data;
        x->nout = 0;
        x->max = count;
        /* the first proximity state after enabling: far until told otherwise */
        struct sens *pr = &x->s[H_PROX];
        if (pr->on && pr->last < 0) {
            sensors_event_t *e = new_event(x, H_PROX, SENSOR_TYPE_PROXIMITY, 0);
            e->distance = PROX_FAR;
            pr->last = PROX_FAR;
            return x->nout;
        }
        struct pollfd pf[2] = { { x->ssc.fd, POLLIN, 0 }, { x->wake[0], POLLIN, 0 } };
        if (poll(pf, 2, -1) < 0) {
            if (errno == EINTR) continue;
            return -errno;
        }
        if (pf[1].revents & POLLIN) {
            char buf[16];
            read(x->wake[0], buf, sizeof(buf));
        }
        if (pf[0].revents & (POLLERR | POLLHUP)) {
            ALOGE("SSC socket error, reconnecting");
            ssc_close(&x->ssc);
            x->connected = 0;
            continue;
        }
        if (pf[0].revents & POLLIN) {
            int r = ssc_poll(&x->ssc, on_event, x, 0);
            if (r < 0 && r != -ETIMEDOUT) {
                ALOGE("SSC read: %d, reconnecting", r);
                ssc_close(&x->ssc);
                x->connected = 0;
                continue;
            }
            if (x->nout)
                return x->nout;
        }
    }
}

static int dev_close(struct hw_device_t *d)
{
    struct ctx *x = (struct ctx *)d;
    if (x->connected) ssc_close(&x->ssc);
    close(x->wake[0]);
    close(x->wake[1]);
    free(x);
    return 0;
}

static int open_sensors(const struct hw_module_t *m, const char *id, struct hw_device_t **out)
{
    if (strcmp(id, SENSORS_HARDWARE_POLL))
        return -EINVAL;
    struct ctx *x = calloc(1, sizeof(*x));
    if (!x) return -ENOMEM;
    if (pipe(x->wake)) { free(x); return -errno; }
    fcntl(x->wake[0], F_SETFL, O_NONBLOCK);
    fcntl(x->wake[1], F_SETFL, O_NONBLOCK);
    pthread_mutex_init(&x->lock, NULL);
    x->ssc.fd = -1;
    x->s[H_ACCEL] = (struct sens){ .ssc_type = "accel", .streaming = 1, .want_hz = 50 };
    x->s[H_LIGHT] = (struct sens){ .ssc_type = "ambient_light_cal_strm",
                                   .ssc_type_alt = "ambient_light",
                                   .streaming = 1, .fixed_hz = 1, .want_hz = 5 };
    x->s[H_PROX] = (struct sens){ .ssc_type = "proximity", .last = -1 };
    x->dev.common.tag = HARDWARE_DEVICE_TAG;
    x->dev.common.version = SENSORS_DEVICE_API_VERSION_0_1;
    x->dev.common.module = (struct hw_module_t *)m;
    x->dev.common.close = dev_close;
    x->dev.activate = dev_activate;
    x->dev.setDelay = dev_set_delay;
    x->dev.poll = dev_poll;
    *out = &x->dev.common;
    return 0;
}

static int get_sensors_list(struct sensors_module_t *m, struct sensor_t const **list)
{
    (void)m;
    *list = sensor_list;
    return NSENS;
}

static struct hw_module_methods_t methods = { .open = open_sensors };

struct sensors_module_t HAL_MODULE_INFO_SYM = {
    .common = {
        .tag = HARDWARE_MODULE_TAG,
        .version_major = 1,
        .version_minor = 0,
        .id = SENSORS_HARDWARE_MODULE_ID,
        .name = "diting SSC sensors",
        .author = "kk port",
        .methods = &methods,
    },
    .get_sensors_list = get_sensors_list,
};
