/*
 * kkagmd: speaker playback and microphone capture through the stock AGM, in
 * one process.
 *
 * Runs in the read-only stock tree (native/kkaudio.sh) as a vendor binary
 * (/data/kk/kkagmd, see stock/ld.config.txt). The tinyalsa AGM plugins load
 * libagmclient.so, which here is our shim that runs agm_init() in-process
 * (shim/agmclient_shim.c). Two processes doing that fight over the same DSP
 * sessions (agmplay and agmcap together crash with -114), so playback and
 * capture have to live in one process: this one.
 *
 *   play thread: /data/kkaudio/out.fifo (WAV header + PCM from the HAL)
 *                -> AGM PCM 100 -> TDM-LPAIF-RX-TERTIARY-VIRT-0 (amps)
 *   cap thread:  main mic (WCD ADC1, mixer set by kkaudio.sh)
 *                -> CODEC_DMA-LPAIF_RXTX-TX-3 -> AGM PCM 101
 *                -> /data/kkaudio/in.fifo (raw 48 kHz mono s16 to the HAL)
 *   voice thread: while the HAL holds /data/kkaudio/voice.fifo open (a
 *                call), the modem's voice to the earpiece and the mic to
 *                the modem, all inside the ADSP (see "Voice calls")
 *
 * Each thread blocks in open() on its FIFO until the HAL opens the other
 * end, sets up the graph, streams until the HAL closes it (EOF / EPIPE),
 * tears the graph down and waits again. Graph setup and teardown are
 * serialized with a mutex.
 *
 * The sequences are those of the stock agmplay/agmcap (vendor/bin), against
 * the stock libagmmixer.so, whose API is older than the open-source
 * agmmixer.h (checked by disassembling the stock tools): no miid argument to
 * configure_mfc, no channels argument to set_agm_group_mux_config.
 *
 * Capture device key: /data/kk/mic_dkv (hex, read at every capture start,
 * so it can be tried without a restart), else $KK_MIC_DKV, else 0.
 *
 * Only one instance may run (flock on /data/kk/kkagmd.lock, taken before
 * anything touches AGM): a second agm_init in another process breaks the
 * ADSP sessions until a reboot. A second instance exits with status 2.
 *
 * Build: tools/build-native.sh (NDK, arm64, android31).
 */
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdbool.h>
#include <sys/file.h>
#include <poll.h>

/* --- tinyalsa (stock libtinyalsa.so) ----------------------------------- */
struct pcm;
struct mixer;
enum pcm_format { PCM_FORMAT_S16_LE = 0 };
struct pcm_config {
    unsigned int channels, rate, period_size, period_count;
    enum pcm_format format;
    unsigned int start_threshold, stop_threshold, silence_threshold;
    unsigned int silence_size, avail_min;
};
#define PCM_OUT 0x00000000
#define PCM_IN  0x10000000
struct pcm *pcm_open(unsigned int card, unsigned int device, unsigned int flags,
                     const struct pcm_config *config);
int pcm_is_ready(const struct pcm *pcm);
const char *pcm_get_error(const struct pcm *pcm);
int pcm_close(struct pcm *pcm);
int pcm_start(struct pcm *pcm);
int pcm_stop(struct pcm *pcm);
int pcm_write(struct pcm *pcm, const void *data, unsigned int count);
int pcm_read(struct pcm *pcm, void *data, unsigned int count);
struct mixer *mixer_open(unsigned int card);
void mixer_close(struct mixer *mixer);
struct mixer_ctl;
struct mixer_ctl *mixer_get_ctl_by_name(struct mixer *mixer, const char *name);
int mixer_ctl_set_value(struct mixer_ctl *ctl, unsigned int id, int value);
int mixer_ctl_set_array(struct mixer_ctl *ctl, const void *array, size_t count);
int mixer_ctl_set_enum_by_string(struct mixer_ctl *ctl, const char *string);

/* --- stock libagmmixer.so ---------------------------------------------- */
enum usecase_type { PLAYBACK, CAPTURE, LOOPBACK, HAPTICS };
enum stream_type { STREAM_PCM, STREAM_COMPRESS };
struct device_config {
    char name[80];
    unsigned int rate, ch, bits;
};
struct group_config {
    char name[80];
    unsigned int rate, ch, bits, slot_mask;
};
int get_device_media_config(char *filename, char *intf_name, struct device_config *config);
int get_group_device_info(char *filename, char *intf_name, struct group_config *config);
int set_agm_device_media_config(struct mixer *mixer, unsigned int channels,
                                unsigned int rate, unsigned int bits, char *intf_name);
int set_agm_audio_intf_metadata(struct mixer *mixer, char *intf_name, unsigned int dkv,
                                enum usecase_type, int rate, int bitwidth, uint32_t val);
int set_agm_stream_metadata(struct mixer *mixer, int device, uint32_t val,
                            enum usecase_type utype, enum stream_type stype, char *intf_name);
int set_agm_capture_stream_metadata(struct mixer *mixer, int device, uint32_t val,
                                    enum usecase_type utype, enum stream_type stype,
                                    unsigned int instance_kv);
int connect_agm_audio_intf_to_stream(struct mixer *mixer, unsigned int device,
                                     char *intf_name, enum stream_type, bool connect);
int configure_mfc(struct mixer *mixer, int device, char *intf_name, int tag,
                  enum stream_type stype, unsigned int rate, unsigned int channels,
                  unsigned int bits);
int set_agm_group_device_config(struct mixer *mixer, char *intf_name, struct group_config *config);
int set_agm_group_mux_config(struct mixer *mixer, unsigned int device,
                             struct group_config *config, char *intf_name);

/* kvh2xml.h */
#define PCM_LL_PLAYBACK           0xA100000E
#define PCM_RECORD                0xB1000001
#define SPEAKER                   0xA2000001
#define INSTANCE_1                1
#define TAG_STREAM_MFC            0xC000000B
#define PER_STREAM_PER_DEVICE_MFC 0xC0000019

#define BACKEND_CONF "/vendor/etc/backend_conf.xml"
#define CARD         100
#define PLAY_DEV     100
#define CAP_DEV      101
#define PLAY_INTF    "TDM-LPAIF-RX-TERTIARY-VIRT-0"
#define CAP_INTF     "CODEC_DMA-LPAIF_RXTX-TX-3"
#define OUT_FIFO     "/data/kkaudio/out.fifo"
#define IN_FIFO      "/data/kkaudio/in.fifo"
#define CAP_RATE     48000
#define CAP_PERIOD   1024         /* as the stock agmcap */

static pthread_mutex_t graph_lock = PTHREAD_MUTEX_INITIALIZER;
/* a call is up (voice thread): playback keeps reading the HAL's FIFO but
 * drops the data and keeps its graph closed, as both use the amps' backend */
static volatile int voice_active;
static volatile int play_graph_open;

static void klog(const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    int n = snprintf(buf, sizeof buf, "kkagmd: ");
    vsnprintf(buf + n, sizeof buf - n, fmt, ap);
    va_end(ap);
    int fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    if (fd >= 0) {
        write(fd, buf, strlen(buf));
        close(fd);
    }
}

static int read_full(int fd, void *buf, size_t n)
{
    size_t got = 0;
    while (got < n) {
        ssize_t r = read(fd, (char *) buf + got, n - got);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            break;
        got += r;
    }
    return got;
}

static int write_full(int fd, const void *buf, size_t n)
{
    size_t done = 0;
    while (done < n) {
        ssize_t w = write(fd, (const char *) buf + done, n - done);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0)
            return -1;
        done += w;
    }
    return 0;
}

static uint16_t le16(const uint8_t *p) { return p[0] | p[1] << 8; }
static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t) p[3] << 24; }

/* ------------------------------------------------------------------------ */
struct play {
    struct mixer *mixer;
    struct pcm *pcm;
    struct device_config dev;
    struct group_config grp;
    bool connected;
};

static void play_close(struct play *p)
{
    pthread_mutex_lock(&graph_lock);
    if (p->pcm) {
        pcm_stop(p->pcm);
    }
    if (p->connected)
        connect_agm_audio_intf_to_stream(p->mixer, PLAY_DEV, p->dev.name, STREAM_PCM, false);
    if (p->pcm)
        pcm_close(p->pcm);
    if (p->mixer)
        mixer_close(p->mixer);
    memset(p, 0, sizeof *p);
    pthread_mutex_unlock(&graph_lock);
}

static int play_open(struct play *p, unsigned ch, unsigned rate)
{
    struct pcm_config cfg = {
        .channels = ch, .rate = rate, .period_size = 1024, .period_count = 4,
        .format = PCM_FORMAT_S16_LE,
    };
    int ret = -1;

    memset(p, 0, sizeof *p);
    pthread_mutex_lock(&graph_lock);
    if (get_device_media_config(BACKEND_CONF, PLAY_INTF, &p->dev)) {
        klog("play: no backend config for %s\n", PLAY_INTF);
        goto out;
    }
    if (!(p->mixer = mixer_open(CARD))) {
        klog("play: mixer_open failed\n");
        goto out;
    }
    if (set_agm_device_media_config(p->mixer, p->dev.ch, p->dev.rate, p->dev.bits, p->dev.name) ||
        set_agm_audio_intf_metadata(p->mixer, p->dev.name, SPEAKER, PLAYBACK,
                                    p->dev.rate, p->dev.bits, PCM_LL_PLAYBACK) ||
        set_agm_stream_metadata(p->mixer, PLAY_DEV, PCM_LL_PLAYBACK, PLAYBACK, STREAM_PCM, NULL)) {
        klog("play: metadata failed\n");
        goto out;
    }
    if (connect_agm_audio_intf_to_stream(p->mixer, PLAY_DEV, p->dev.name, STREAM_PCM, true)) {
        klog("play: connect failed\n");
        goto out;
    }
    p->connected = true;
    if (configure_mfc(p->mixer, PLAY_DEV, p->dev.name, PER_STREAM_PER_DEVICE_MFC, STREAM_PCM,
                      p->dev.rate, p->dev.ch, p->dev.bits))
        klog("play: mfc failed\n");
    if (get_group_device_info(BACKEND_CONF, p->dev.name, &p->grp) ||
        set_agm_group_device_config(p->mixer, p->dev.name, &p->grp)) {
        klog("play: group device config failed\n");
        goto out;
    }
    p->pcm = pcm_open(CARD, PLAY_DEV, PCM_OUT, &cfg);
    if (!p->pcm || !pcm_is_ready(p->pcm)) {
        klog("play: pcm_open: %s\n", p->pcm ? pcm_get_error(p->pcm) : "NULL");
        p->pcm = NULL;
        goto out;
    }
    if (set_agm_group_mux_config(p->mixer, PLAY_DEV, &p->grp, p->dev.name))
        klog("play: group mux config failed\n");
    if (pcm_start(p->pcm) < 0) {
        klog("play: pcm_start failed\n");
        goto out;
    }
    ret = 0;
out:
    pthread_mutex_unlock(&graph_lock);
    if (ret)
        play_close(p);
    return ret;
}

static void *play_thread(void *arg)
{
    (void) arg;
    static uint8_t buf[1024 * 4 * 2];
    for (;;) {
        int fd = open(OUT_FIFO, O_RDONLY | O_CLOEXEC);   /* waits for the HAL */
        if (fd < 0) {
            klog("play: open %s: %s\n", OUT_FIFO, strerror(errno));
            sleep(1);
            continue;
        }
        uint8_t h[44];
        if (read_full(fd, h, sizeof h) != sizeof h || memcmp(h, "RIFF", 4) ||
            memcmp(h + 8, "WAVEfmt ", 8) || le16(h + 34) != 16) {
            close(fd);
            continue;
        }
        unsigned ch = le16(h + 22), rate = le32(h + 24), frame = ch * 2;
        struct play p;
        memset(&p, 0, sizeof p);
        if (!voice_active && play_open(&p, ch, rate)) {
            /* drain so the HAL does not block, then retry on its next open */
            while (read(fd, buf, sizeof buf) > 0)
                ;
            close(fd);
            sleep(1);
            continue;
        }
        play_graph_open = 1;
        size_t chunk = 1024 * frame, fill = 0;
        for (;;) {
            ssize_t r = read(fd, buf + fill, chunk - fill);
            if (r < 0 && errno == EINTR)
                continue;
            if (r <= 0) {
                fill -= fill % frame;
                if (fill && p.pcm)
                    pcm_write(p.pcm, buf, fill);
                break;
            }
            fill += r;
            if (fill < chunk)
                continue;
            fill = 0;
            if (voice_active) {             /* a call: drop, at the HAL's pace */
                if (p.pcm) {
                    play_close(&p);
                    play_graph_open = 0;
                    klog("play: paused for a call\n");
                }
                usleep(1024 * 1000000ull / rate);
                continue;
            }
            if (!p.pcm) {
                if (play_open(&p, ch, rate))
                    continue;
                play_graph_open = 1;
                klog("play: resumed\n");
            }
            if (pcm_write(p.pcm, buf, chunk))
                klog("play: pcm_write: %s\n", pcm_get_error(p.pcm));
        }
        close(fd);
        if (p.pcm)
            play_close(&p);
        play_graph_open = 0;
    }
    return NULL;
}

/* ------------------------------------------------------------------------ */
struct cap {
    struct mixer *mixer;
    struct pcm *pcm;
    struct device_config dev;
    bool connected;
};

static void cap_close(struct cap *c)
{
    pthread_mutex_lock(&graph_lock);
    if (c->pcm)
        pcm_stop(c->pcm);
    if (c->connected)
        connect_agm_audio_intf_to_stream(c->mixer, CAP_DEV, c->dev.name, STREAM_PCM, false);
    if (c->pcm)
        pcm_close(c->pcm);
    if (c->mixer)
        mixer_close(c->mixer);
    memset(c, 0, sizeof *c);
    pthread_mutex_unlock(&graph_lock);
}

static int cap_open(struct cap *c, unsigned dkv)
{
    struct pcm_config cfg = {
        .channels = 1, .rate = CAP_RATE, .period_size = CAP_PERIOD, .period_count = 4,
        .format = PCM_FORMAT_S16_LE,
    };
    int ret = -1;

    memset(c, 0, sizeof *c);
    pthread_mutex_lock(&graph_lock);
    if (get_device_media_config(BACKEND_CONF, CAP_INTF, &c->dev)) {
        klog("cap: no backend config for %s\n", CAP_INTF);
        goto out;
    }
    if (!(c->mixer = mixer_open(CARD))) {
        klog("cap: mixer_open failed\n");
        goto out;
    }
    if (set_agm_device_media_config(c->mixer, c->dev.ch, c->dev.rate, c->dev.bits, c->dev.name) ||
        set_agm_audio_intf_metadata(c->mixer, c->dev.name, dkv, CAPTURE,
                                    c->dev.rate, c->dev.bits, PCM_RECORD) ||
        set_agm_capture_stream_metadata(c->mixer, CAP_DEV, PCM_RECORD, CAPTURE, STREAM_PCM,
                                        INSTANCE_1)) {
        klog("cap: metadata failed\n");
        goto out;
    }
    if (configure_mfc(c->mixer, CAP_DEV, c->dev.name, TAG_STREAM_MFC, STREAM_PCM,
                      CAP_RATE, 1, 16))
        klog("cap: mfc failed\n");
    if (connect_agm_audio_intf_to_stream(c->mixer, CAP_DEV, c->dev.name, STREAM_PCM, true)) {
        klog("cap: connect failed\n");
        goto out;
    }
    c->connected = true;
    c->pcm = pcm_open(CARD, CAP_DEV, PCM_IN, &cfg);
    if (!c->pcm || !pcm_is_ready(c->pcm)) {
        klog("cap: pcm_open: %s\n", c->pcm ? pcm_get_error(c->pcm) : "NULL");
        c->pcm = NULL;
        goto out;
    }
    if (pcm_start(c->pcm) < 0) {
        klog("cap: pcm_start failed\n");
        goto out;
    }
    ret = 0;
out:
    pthread_mutex_unlock(&graph_lock);
    if (ret)
        cap_close(c);
    return ret;
}

static unsigned mic_dkv(unsigned dflt)
{
    char b[32];
    int fd = open("/data/kk/mic_dkv", O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return dflt;
    ssize_t n = read(fd, b, sizeof b - 1);
    close(fd);
    if (n <= 0)
        return dflt;
    b[n] = 0;
    return strtoul(b, NULL, 16);
}

static void *cap_thread(void *arg)
{
    unsigned dflt = (unsigned) (uintptr_t) arg;
    static int16_t buf[CAP_PERIOD];
    for (;;) {
        int fd = open(IN_FIFO, O_WRONLY | O_CLOEXEC);    /* waits for the HAL */
        if (fd < 0) {
            klog("cap: open %s: %s\n", IN_FIFO, strerror(errno));
            sleep(1);
            continue;
        }
        struct cap c;
        unsigned dkv = mic_dkv(dflt);
        if (cap_open(&c, dkv)) {
            close(fd);          /* the HAL sees EOF and falls back to silence */
            sleep(1);
            continue;
        }
        klog("cap: start (dkv 0x%x)\n", dkv);
        unsigned long frames = 0;
        for (;;) {
            if (pcm_read(c.pcm, buf, sizeof buf)) {
                klog("cap: pcm_read: %s\n", pcm_get_error(c.pcm));
                break;
            }
            if (write_full(fd, buf, sizeof buf))
                break;          /* the HAL closed its end */
            frames += CAP_PERIOD;
        }
        close(fd);
        cap_close(&c);
        klog("cap: stop after %lu ms\n", frames / (CAP_RATE / 1000));
    }
    return NULL;
}


/* ------------------------------------------------------------------------
 * Voice calls. The modem's voice session runs in the ADSP (VCPM); here the
 * graph is set up as the stock PAL does (SessionAlsaVoice): two hostless
 * PCMs, VOICEMMODE1p (106, RX: modem -> amps) and VOICEMMODE1c (108, TX:
 * mic -> modem), stream KV VOICE_CALL_RX/TX + VSID, the device KVs of the
 * handset (or speaker) and handset mic with the voice device PP chains, then
 * the VSID (VCPM param 0x080011BC, module instance 4) on RX and the mic
 * channel count (0x08001310) on TX. Constants from the stock libar-pal.so and
 * usecaseKvManager.xml. The AGM controls of these PCMs are named after the
 * card-defs names ("VOICEMMODE1p metadata"), so the libagmmixer helpers that
 * build "PCM%d ..." names cannot be used for them.
 *
 * The HAL opens /data/kkaudio/voice.fifo while the audio mode is IN_CALL
 * and writes one-line commands: "d handset|speaker", "m 0|1" (mic mute),
 * "v PERCENT" (voice volume).
 * EOF ends the call audio. The mic is also muted while RIL_MUTE_FILE says
 * "1" (RIL_REQUEST_SET_MUTE, which is how the phone app mutes).
 */
#define VOICE_FIFO    "/data/kkaudio/voice.fifo"
#define RIL_MUTE_FILE "/data/kkaudio/ril_mute"   /* "1"/"0", written by libkkril */
#define VOICE_RX_DEV  106
#define VOICE_TX_DEV  108
#define VOICE_RX_NAME "VOICEMMODE1p"
#define VOICE_TX_NAME "VOICEMMODE1c"
#define VSID_MODE1    0x11C05000
#define HANDSET       0xA2000004
#define HANDSETMIC    0xA3000004

struct kv { uint32_t key, value; };

static int ctl_enum(struct mixer *m, const char *pcm, const char *suffix, const char *val)
{
    char name[96];
    snprintf(name, sizeof name, "%s %s", pcm, suffix);
    struct mixer_ctl *c = mixer_get_ctl_by_name(m, name);
    if (!c || mixer_ctl_set_enum_by_string(c, val)) {
        klog("voice: %s = %s failed\n", name, val);
        return -1;
    }
    return 0;
}

static int ctl_array(struct mixer *m, const char *pcm, const char *suffix, const void *a, size_t n)
{
    char name[96];
    snprintf(name, sizeof name, "%s %s", pcm, suffix);
    struct mixer_ctl *c = mixer_get_ctl_by_name(m, name);
    if (!c || mixer_ctl_set_array(c, a, n)) {
        klog("voice: %s (%zu bytes) failed\n", name, n);
        return -1;
    }
    return 0;
}

/* stream metadata (control ZERO): gkv, empty ckv, empty property */
static int stream_meta(struct mixer *m, const char *pcm, const struct kv *g, unsigned n)
{
    uint32_t b[32], i = 0;
    b[i++] = n;
    for (unsigned k = 0; k < n; k++) { b[i++] = g[k].key; b[i++] = g[k].value; }
    b[i++] = 0;                     /* ckv */
    b[i++] = 0; b[i++] = 0;         /* prop id, values */
    if (ctl_enum(m, pcm, "control", "ZERO"))
        return -1;
    return ctl_array(m, pcm, "metadata", b, i * 4);
}

/* stream-device metadata: the same full layout (the stock AGM reads the
 * ckv count and property even here: a gkv-only blob, as the open-source
 * libagmmixer writes it, makes it read past the buffer) */
static int streamdev_meta(struct mixer *m, const char *pcm, const char *intf,
                          const struct kv *g, unsigned n)
{
    uint32_t b[32], i = 0;
    b[i++] = n;
    for (unsigned k = 0; k < n; k++) { b[i++] = g[k].key; b[i++] = g[k].value; }
    b[i++] = 0;
    b[i++] = 0; b[i++] = 0;
    if (ctl_enum(m, pcm, "control", intf))
        return -1;
    return ctl_array(m, pcm, "metadata", b, i * 4);
}

/* apm_module_param_data_t + payload, to "<pcm> setParam" */
static int vcpm_param(struct mixer *m, const char *pcm, uint32_t pid, const uint32_t *v, unsigned n)
{
    uint32_t b[16] = { 4, pid, n * 4, 0 };
    memcpy(b + 4, v, n * 4);
    unsigned len = 16 + n * 4;
    len = (len + 7) & ~7u;
    return ctl_array(m, pcm, "setParam", b, len);
}

/* Voice volume, as PAL's payloadCalKeys: VCPM_PARAM_ID_CAL_KEYS with the
 * volume level (index 0 = loudest .. 11), volume boost and BWE off. pct is
 * the framework's voice volume in percent (PAL's default 40 -> index 7). */
static int voice_volume(struct mixer *m, int pct)
{
    if (pct < 0)
        pct = 0;
    if (pct > 100)
        pct = 100;
    uint32_t idx = (uint32_t) ((100 - pct) * 11 * 0.01 + 0.5);
    const uint32_t v[] = { VSID_MODE1, 3, 0x08001166, idx, 0x080011B6, 0, 0x08001167, 0 };
    klog("voice: volume %d%% (index %u)\n", pct, idx);
    return vcpm_param(m, VOICE_RX_NAME, 0x0800116B, v, 8);
}

/* real card 0: the amps (and the mic mute) */
static void mix0(const char *name, int v)
{
    struct mixer *m = mixer_open(0);
    if (!m)
        return;
    struct mixer_ctl *c = mixer_get_ctl_by_name(m, name);
    if (!c || mixer_ctl_set_value(c, 0, v))
        klog("voice: card 0 %s = %d failed\n", name, v);
    mixer_close(m);
}

static int env_int(const char *n, int d);
static void mix0e(const char *name, const char *v)
{
    struct mixer *m = mixer_open(0);
    if (!m)
        return;
    struct mixer_ctl *c = mixer_get_ctl_by_name(m, name);
    if (!c || mixer_ctl_set_enum_by_string(c, v))
        klog("voice: card 0 %s = %s failed\n", name, v);
    mixer_close(m);
}

/* the two call mics (stock mixer path "handset-dmic-endfire": main mic
 * amic1 on DEC1, top mic amic5 on DEC3) instead of kkaudio.sh's single
 * amic1 on DEC2, and back */
static void call_mics(int on)
{
    if (on) {
        mix0("TX_AIF1_CAP Mixer DEC2", 0);
        mix0e("TX DEC1 MUX", "SWR_MIC");
        mix0e("TX SMIC MUX1", "SWR_MIC4");
        mix0e("TX0 MODE", "ADC_LP");
        mix0("TX_AIF1_CAP Mixer DEC1", 1);
        mix0e("TX DEC3 MUX", "SWR_MIC");
        mix0e("TX SMIC MUX3", "SWR_MIC9");
        mix0e("ADC4 MUX", "INP5");
        mix0e("ADC4 ChMap", "SWRM_TX3_CH2");
        mix0e("TX3 MODE", "ADC_LP");
        mix0("ADC4_MIXER Switch", 1);
        mix0("AMIC5_MIXER Switch", 1);
        mix0("TX_AIF1_CAP Mixer DEC3", 1);
        mix0("ADC1 Volume", env_int("KK_CALL_MIC_GAIN", 8));   /* stock; the voice graph has its own gain */
        mix0("ADC4 Volume", env_int("KK_CALL_MIC_GAIN", 8));
        mix0("TX_DEC1 Volume", 84);
        mix0("TX_DEC3 Volume", 84);
    } else {
        mix0("TX_AIF1_CAP Mixer DEC1", 0);
        mix0("TX_AIF1_CAP Mixer DEC3", 0);
        mix0("AMIC5_MIXER Switch", 0);
        mix0("ADC4_MIXER Switch", 0);
        mix0("ADC1 Volume", env_int("KK_MIC_GAIN", 20));       /* kkaudio.sh */
        mix0("TX_AIF1_CAP Mixer DEC2", 1);
    }
}

static int file_flag(const char *path)
{
    char c = '0';
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        if (read(fd, &c, 1) != 1)
            c = '0';
        close(fd);
    }
    return c == '1';
}

static int env_int(const char *n, int d)
{
    const char *e = getenv(n);
    return e ? atoi(e) : d;
}

/* As the stock mixer paths (sku_cape mixer_paths_overlay_static.xml):
 * earpiece ("handset") = the top amp in receiver mode, straight from the
 * TDM port, bottom amp off; speakerphone ("speaker-mono-2") = both amps
 * through their DSP (speaker protection) with the hands-free tunings;
 * otherwise ("speaker", kkaudio.sh) both through the DSP with the music
 * tunings. */
enum { AMPS_MUSIC, AMPS_EARPIECE, AMPS_SPEAKERPHONE };

static int file_flag(const char *path);
static void amps(int mode)
{
    if (mode == AMPS_EARPIECE) {
        mix0("B AMP Enable Switch", 0);
        mix0e("T PCM Source", "ASP");
        mix0("T Enable RCV Pin Control", 1);
        mix0("T AMP PCM Gain", env_int("KK_RCV_GAIN", 13));
        mix0e("T Fast Use Case Delta File", "T-handset.txt");
        mix0("T AMP Enable Switch", 1);
        return;
    }
    int sp = mode == AMPS_SPEAKERPHONE;
    mix0("T Enable RCV Pin Control", 0);
    if (!file_flag("/data/kk/amp_dsp")) {      /* kkaudio.sh: no protection loaded */
        mix0e("T PCM Source", "ASP");
        mix0("T AMP PCM Gain", 14);
        mix0("T AMP Enable Switch", 1);
        mix0("B AMP Enable Switch", 1);
        return;
    }
    mix0e("T PCM Source", "DSP");
    mix0e("B PCM Source", "DSP");
    mix0("T AMP PCM Gain", sp ? 14 : env_int("KK_AMP_GAIN", 17));
    mix0("B AMP PCM Gain", env_int("KK_AMP_GAIN", 17));
    mix0e("T Fast Use Case Delta File", sp ? "T-handfree.txt" : "T-music.txt");
    mix0e("B Fast Use Case Delta File", sp ? "B-handfree.txt" : "B-music.txt");
    mix0("T AMP Enable Switch", 1);
    mix0("B AMP Enable Switch", 1);
}

static void mic_mute(int on)
{
    mix0("TX_DEC1 Volume", on ? 0 : 84);
    mix0("TX_DEC3 Volume", on ? 0 : 84);
}

struct voice {
    struct mixer *mixer;
    struct pcm *rx, *tx;
    struct device_config rdev, tdev;
    struct group_config grp;
    bool rx_conn, tx_conn;
};

static void voice_close(struct voice *v)
{
    pthread_mutex_lock(&graph_lock);
    if (v->tx)
        pcm_stop(v->tx);
    if (v->rx)
        pcm_stop(v->rx);
    if (v->tx_conn)
        ctl_enum(v->mixer, VOICE_TX_NAME, "disconnect", v->tdev.name);
    if (v->rx_conn)
        ctl_enum(v->mixer, VOICE_RX_NAME, "disconnect", v->rdev.name);
    if (v->tx)
        pcm_close(v->tx);
    if (v->rx)
        pcm_close(v->rx);
    if (v->mixer)
        mixer_close(v->mixer);
    memset(v, 0, sizeof *v);
    pthread_mutex_unlock(&graph_lock);
}

/* /data/kk/voice_cfg (testing): "TXPP_HEX TXCH" overrides the TX device
 * PP chain and mic channel count */
static void voice_cfg(uint32_t *txpp, unsigned *txch)
{
    char b[64];
    int fd = open("/data/kk/voice_cfg", O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return;
    ssize_t n = read(fd, b, sizeof b - 1);
    close(fd);
    if (n <= 0)
        return;
    b[n] = 0;
    char *e;
    uint32_t pp = strtoul(b, &e, 16);
    unsigned ch = strtoul(e, NULL, 10);
    if (pp)
        *txpp = pp;
    if (ch)
        *txch = ch;
    klog("voice: test config tx pp 0x%x, %u ch\n", *txpp, *txch);
}

static int voice_pct = 40;          /* last "v" from the HAL */

static int voice_open(struct voice *v, int handset)
{
    uint32_t txpp = 0xAD000009;         /* DEVICEPP_TX: VOICE_FLUENCE_ENDFIRE (2 mics) */
    unsigned txch = 2;
    voice_cfg(&txpp, &txch);
    struct pcm_config cfg = {
        .channels = 1, .rate = 48000, .period_size = 960, .period_count = 2,
        .format = PCM_FORMAT_S16_LE,
    };
    const uint32_t dkv = handset ? HANDSET : SPEAKER;
    const struct kv rx_stream[] = {
        { 0xA1000000, 0xA1000010 },     /* STREAMRX: VOICE_CALL_RX */
        { 0xB3000000, 0xB3000001 },     /* VSID: VSID_DEFAULT */
        { 0xAF000000, 0xAF000001 },     /* STREAMPP_RX: DEFAULT */
    };
    const struct kv rx_dev[] = {
        { 0xA2000000, dkv },            /* DEVICERX */
        { 0xAC000000, 0xAC000005 },     /* DEVICEPP_RX: VOICE_DEFAULT */
    };
    const struct kv tx_stream[] = {
        { 0xB1000000, 0xB1000007 },     /* STREAMTX: VOICE_CALL_TX */
        { 0xB3000000, 0xB3000001 },
    };
    const struct kv tx_dev[] = {
        { 0xA3000000, HANDSETMIC },     /* DEVICETX */
        { 0xAD000000, txpp },
    };
    int ret = -1;

    memset(v, 0, sizeof *v);
    pthread_mutex_lock(&graph_lock);
    if (get_device_media_config(BACKEND_CONF, PLAY_INTF, &v->rdev) ||
        get_device_media_config(BACKEND_CONF, CAP_INTF, &v->tdev) ||
        get_group_device_info(BACKEND_CONF, PLAY_INTF, &v->grp)) {
        klog("voice: no backend config\n");
        goto out;
    }
    v->tdev.ch = txch;
    if (!(v->mixer = mixer_open(CARD))) {
        klog("voice: mixer_open failed\n");
        goto out;
    }
    struct mixer *m = v->mixer;
    /* RX: modem -> amps */
    if (set_agm_device_media_config(m, v->rdev.ch, v->rdev.rate, v->rdev.bits, v->rdev.name) ||
        set_agm_audio_intf_metadata(m, v->rdev.name, dkv, PLAYBACK, v->rdev.rate, v->rdev.bits,
                                    0xA1000010) ||
        stream_meta(m, VOICE_RX_NAME, rx_stream, 3) ||
        streamdev_meta(m, VOICE_RX_NAME, v->rdev.name, rx_dev, 2) ||
        ctl_enum(m, VOICE_RX_NAME, "connect", v->rdev.name))
        goto out;
    v->rx_conn = true;
    if (set_agm_group_device_config(m, v->rdev.name, &v->grp))
        klog("voice: group device config failed\n");
    /* TX: mic -> modem */
    if (set_agm_device_media_config(m, v->tdev.ch, v->tdev.rate, v->tdev.bits, v->tdev.name) ||
        set_agm_audio_intf_metadata(m, v->tdev.name, HANDSETMIC, CAPTURE, v->tdev.rate,
                                    v->tdev.bits, 0xB1000007) ||
        stream_meta(m, VOICE_TX_NAME, tx_stream, 2) ||
        streamdev_meta(m, VOICE_TX_NAME, v->tdev.name, tx_dev, 2) ||
        ctl_enum(m, VOICE_TX_NAME, "connect", v->tdev.name))
        goto out;
    v->tx_conn = true;

    v->rx = pcm_open(CARD, VOICE_RX_DEV, PCM_OUT, &cfg);
    if (!v->rx || !pcm_is_ready(v->rx)) {
        klog("voice: rx pcm_open: %s\n", v->rx ? pcm_get_error(v->rx) : "NULL");
        v->rx = NULL;
        goto out;
    }
    v->tx = pcm_open(CARD, VOICE_TX_DEV, PCM_IN, &cfg);
    if (!v->tx || !pcm_is_ready(v->tx)) {
        klog("voice: tx pcm_open: %s\n", v->tx ? pcm_get_error(v->tx) : "NULL");
        v->tx = NULL;
        goto out;
    }
    const uint32_t vsid[] = { VSID_MODE1 };
    const uint32_t chinfo[] = { VSID_MODE1, v->tdev.ch };
    if (vcpm_param(m, VOICE_RX_NAME, 0x080011BC, vsid, 1))
        goto out;
    vcpm_param(m, VOICE_TX_NAME, 0x08001310, chinfo, 2);
    voice_volume(m, voice_pct);
    /* TDM slots of the amps (TAG_DEVICE_MUX, TAG_KEY_SLOT_MASK) */
    const uint32_t mux[] = { 0xC0000040, 1, 0xE0000000, v->grp.slot_mask };
    if (ctl_enum(m, VOICE_RX_NAME, "control", v->rdev.name) == 0)
        ctl_array(m, VOICE_RX_NAME, "setParamTag", mux, sizeof mux);
    if (pcm_start(v->rx) < 0) {
        klog("voice: rx pcm_start failed\n");
        goto out;
    }
    if (pcm_start(v->tx) < 0) {
        klog("voice: tx pcm_start failed\n");
        goto out;
    }
    ret = 0;
out:
    pthread_mutex_unlock(&graph_lock);
    if (ret)
        voice_close(v);
    return ret;
}

static void *voice_thread(void *arg)
{
    (void) arg;
    for (;;) {
        int fd = open(VOICE_FIFO, O_RDONLY | O_CLOEXEC);   /* waits for the HAL */
        if (fd < 0) {
            klog("voice: open %s: %s\n", VOICE_FIFO, strerror(errno));
            sleep(5);
            continue;
        }
        voice_active = 1;
        for (int i = 0; i < 30 && play_graph_open; i++)   /* playback lets go */
            usleep(50000);
        int handset = 1;
        struct voice v;
        memset(&v, 0, sizeof v);
        amps(handset ? AMPS_EARPIECE : AMPS_SPEAKERPHONE);
        call_mics(1);
        if (voice_open(&v, handset))
            klog("voice: graph setup failed\n");
        else
            klog("voice: call audio on (%s)\n", handset ? "earpiece" : "speaker");
        char line[64];
        size_t n = 0;
        int hal_mute = 0, ril_mute = -1;
        for (;;) {
            /* the RIL's mute (MIUI's phone app mutes through the RIL) */
            int rm = file_flag(RIL_MUTE_FILE);
            if (rm != ril_mute) {
                ril_mute = rm;
                mic_mute(hal_mute || ril_mute);
            }
            struct pollfd pfd = { .fd = fd, .events = POLLIN };
            int pr = poll(&pfd, 1, 300);
            if (pr < 0 && errno == EINTR)
                continue;
            if (pr == 0)
                continue;
            char c;
            ssize_t r = read(fd, &c, 1);
            if (r < 0 && errno == EINTR)
                continue;
            if (r <= 0)
                break;
            if (c != '\n') {
                if (n < sizeof line - 1)
                    line[n++] = c;
                continue;
            }
            line[n] = 0;
            n = 0;
            if (line[0] == 'v') {
                voice_pct = atoi(line + 2);
                if (v.mixer) {
                    pthread_mutex_lock(&graph_lock);
                    voice_volume(v.mixer, voice_pct);
                    pthread_mutex_unlock(&graph_lock);
                }
            } else if (line[0] == 'm') {
                hal_mute = atoi(line + 2);
                mic_mute(hal_mute || ril_mute);
            } else if (line[0] == 'd') {
                int h = strcmp(line + 2, "speaker") != 0;
                if (h != handset) {
                    handset = h;
                    voice_close(&v);
                    amps(handset ? AMPS_EARPIECE : AMPS_SPEAKERPHONE);
                    if (voice_open(&v, handset))
                        klog("voice: graph setup failed\n");
                    klog("voice: now on %s\n", handset ? "earpiece" : "speaker");
                }
            }
        }
        close(fd);
        if (v.mixer)
            voice_close(&v);
        call_mics(0);
        amps(AMPS_MUSIC);
        voice_active = 0;
        klog("voice: call audio off\n");
    }
    return NULL;
}

int main(int argc, char **argv)
{
    (void) argc;
    (void) argv;
    const char *e = getenv("KK_MIC_DKV");
    unsigned dkv = e ? strtoul(e, NULL, 16) : 0;
    pthread_t t;

    int lock = open("/data/kk/kkagmd.lock", O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB)) {
        klog("another kkagmd is running, not starting\n");
        return 2;
    }
    signal(SIGPIPE, SIG_IGN);
    klog("start\n");
    /*
     * tinyalsa dlopens the AGM plugins on every pcm_open/mixer_open and
     * dlcloses them on close, but the plugins leave threads behind: unloading
     * them crashes the process (as the stock agmplay does when it exits).
     * Hold a reference so they stay loaded.
     */
    static const char *pin[] = {
        "libagm_pcm_plugin.so", "libagm_mixer_plugin.so", "libagm.so",
    };
    for (unsigned i = 0; i < sizeof pin / sizeof pin[0]; i++)
        if (!dlopen(pin[i], RTLD_NOW | RTLD_NODELETE))
            klog("dlopen %s: %s\n", pin[i], dlerror());
    if (pthread_create(&t, NULL, cap_thread, (void *) (uintptr_t) dkv))
        klog("cap thread failed\n");
    if (pthread_create(&t, NULL, voice_thread, NULL))
        klog("voice thread failed\n");
    play_thread(NULL);
    return 0;
}
