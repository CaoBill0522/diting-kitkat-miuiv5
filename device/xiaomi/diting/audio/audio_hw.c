/*
 * Copyright (C) 2011 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

/*
 * audio.primary.diting: the KitKat primary audio HAL for the Xiaomi 12T Pro.
 *
 * The SM8475 audio path (AudioReach: AGM + GSL + ACDB on the ADSP) needs the
 * stock 64-bit vendor libraries, which cannot load into this 32-bit process.
 * The kkaudio service (native/kkaudio.sh) runs kkagmd (stock AGM libraries) in the stock
 * tree, reading a WAV stream from a FIFO; this HAL is the writer:
 *
 *   AudioFlinger -> out_write -> FIFO -> kkagmd (AGM) -> ADSP -> CS35L41 amps
 *
 * Each time the output leaves standby it opens the FIFO and sends a WAV header
 * (48 kHz, stereo, 16 bit, open-ended length); standby closes it, kkagmd sees
 * EOF and kkagmd waits for the next stream. Capture goes the other way:
 *
 *   main mic -> ADSP -> AGM -> kkagmd -> in.fifo -> in_read -> AudioFlinger
 *   calls: voice.fifo held open while IN_CALL (see adev_set_mode)
 *
 * (native/kkaudio.sh, shim/kkagmd.c: one process for both directions, as two
 * processes using AGM at once break the ADSP sessions.)
 *
 * Based on the default stub HAL (hardware/libhardware/modules/audio).
 */

#define LOG_TAG "audio_hw_diting"
//#define LOG_NDEBUG 0

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdbool.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>

#include <cutils/log.h>

#include <hardware/hardware.h>
#include <system/audio.h>
#include <hardware/audio.h>

#define KK_FIFO "/data/kksd/kkaudio/out.fifo"
#define KK_IN_FIFO "/data/kksd/kkaudio/in.fifo"
#define KK_VOICE_FIFO "/data/kksd/kkaudio/voice.fifo"
#define IN_RATE 48000            /* what kkagmd captures: mono, 16 bit */
#define IN_MAX_TAPS 6
#define OUT_RATE 48000
#define OUT_FRAME 4              /* stereo, 16 bit */
#define OUT_PERIOD 960           /* frames per write: 20 ms */
#define PIPE_BYTES 16384         /* about 85 ms in the FIFO */
#ifndef F_SETPIPE_SZ
#define F_SETPIPE_SZ 1031
#endif

struct stub_audio_device {
    struct audio_hw_device device;
    bool mic_mute;
};

/*
 * Calls: while the mode is IN_CALL the HAL holds KK_VOICE_FIFO open and
 * kkagmd runs the voice graph in the ADSP (modem <-> earpiece/speaker and
 * mic); the HAL only passes on the output device ("d handset|speaker") and
 * the mic mute ("m 0|1"). Closing the FIFO ends the call audio.
 */
static pthread_mutex_t voice_lock = PTHREAD_MUTEX_INITIALIZER;
static int voice_fd = -1;
static audio_devices_t out_device = AUDIO_DEVICE_OUT_SPEAKER;
static bool voice_mute;
static int voice_pct = 40;           /* last set_voice_volume, percent */

static void voice_cmd(const char *c)
{
    if (voice_fd >= 0 && write(voice_fd, c, strlen(c)) < 0)
        ALOGW("voice FIFO write: %s", strerror(errno));
}

static void voice_route(void)
{
    /* the earpiece wins: in a call the policy may add the speaker for
     * enforced-audible sounds (routing = earpiece|speaker) */
    voice_cmd(out_device & AUDIO_DEVICE_OUT_EARPIECE ? "d handset\n" :
              out_device & AUDIO_DEVICE_OUT_SPEAKER ? "d speaker\n" : "d handset\n");
}

struct stub_stream_out {
    struct audio_stream_out stream;
    pthread_mutex_t lock;
    int fd;                      /* FIFO, -1 in standby */
    int64_t retry_after_us;      /* no reader: do not retry open before this */
};

struct stub_stream_in {
    struct audio_stream_in stream;
    struct stub_audio_device *dev;
    pthread_mutex_t lock;
    int fd;                      /* capture FIFO, -1 in standby */
    int64_t retry_after_us;
    uint32_t rate;
    unsigned channels;
    /* resampler state (see in_read) */
    double pos;                  /* next output point, in input samples */
    int prev;                    /* last filtered input sample */
    unsigned taps;
    int hist[IN_MAX_TAPS], hsum;
    unsigned hidx;
    int16_t *raw;
    size_t rawcap;
};

static int64_t now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void put16(uint8_t *p, uint16_t v) { memcpy(p, &v, 2); }

/* Open the FIFO (only if kkagmd is waiting on it) and send the WAV header. */
static int out_open_fifo(struct stub_stream_out *out)
{
    int fd = open(KK_FIFO, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return -errno;
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) & ~O_NONBLOCK);
    fcntl(fd, F_SETPIPE_SZ, PIPE_BYTES);

    uint8_t h[44];
    memcpy(h, "RIFF", 4);
    put32(h + 4, 0x7fffffff);
    memcpy(h + 8, "WAVEfmt ", 8);
    put32(h + 16, 16);
    put16(h + 20, 1);                      /* PCM */
    put16(h + 22, 2);                      /* channels */
    put32(h + 24, OUT_RATE);
    put32(h + 28, OUT_RATE * OUT_FRAME);
    put16(h + 32, OUT_FRAME);
    put16(h + 34, 16);
    memcpy(h + 36, "data", 4);
    put32(h + 40, 0x7fffffd8);
    if (write(fd, h, sizeof(h)) != sizeof(h)) {
        int e = -errno;
        close(fd);
        return e ? e : -EIO;
    }
    ALOGV("FIFO open");
    return fd;
}

static uint32_t out_get_sample_rate(const struct audio_stream *stream)
{
    return OUT_RATE;
}

static int out_set_sample_rate(struct audio_stream *stream, uint32_t rate)
{
    return rate == OUT_RATE ? 0 : -ENOSYS;
}

static size_t out_get_buffer_size(const struct audio_stream *stream)
{
    return OUT_PERIOD * OUT_FRAME;
}

static audio_channel_mask_t out_get_channels(const struct audio_stream *stream)
{
    return AUDIO_CHANNEL_OUT_STEREO;
}

static audio_format_t out_get_format(const struct audio_stream *stream)
{
    return AUDIO_FORMAT_PCM_16_BIT;
}

static int out_set_format(struct audio_stream *stream, audio_format_t format)
{
    return 0;
}

static int out_standby(struct audio_stream *stream)
{
    struct stub_stream_out *out = (struct stub_stream_out *)stream;
    pthread_mutex_lock(&out->lock);
    if (out->fd >= 0) {
        close(out->fd);
        out->fd = -1;
        ALOGV("standby");
    }
    pthread_mutex_unlock(&out->lock);
    return 0;
}

static int out_dump(const struct audio_stream *stream, int fd)
{
    return 0;
}

static int out_set_parameters(struct audio_stream *stream, const char *kvpairs)
{
    const char *r = strstr(kvpairs, AUDIO_PARAMETER_STREAM_ROUTING "=");
    if (r) {
        int d = atoi(r + strlen(AUDIO_PARAMETER_STREAM_ROUTING "="));
        ALOGI("routing 0x%x%s", d, voice_fd >= 0 ? " (in call)" : "");
        pthread_mutex_lock(&voice_lock);
        if (d) {
            out_device = d;
            voice_route();
        }
        pthread_mutex_unlock(&voice_lock);
    }
    return 0;
}

static char * out_get_parameters(const struct audio_stream *stream, const char *keys)
{
    return strdup("");
}

static uint32_t out_get_latency(const struct audio_stream_out *stream)
{
    /* FIFO + kkagmd's ALSA buffer (4 x 1024 frames) */
    return (PIPE_BYTES / OUT_FRAME + 4 * 1024) * 1000 / OUT_RATE;
}

static int out_set_volume(struct audio_stream_out *stream, float left,
                          float right)
{
    return -ENOSYS;  /* AudioFlinger applies the volume */
}

static ssize_t out_write(struct audio_stream_out *stream, const void* buffer,
                         size_t bytes)
{
    struct stub_stream_out *out = (struct stub_stream_out *)stream;
    const uint8_t *p = buffer;
    size_t left = bytes;

    pthread_mutex_lock(&out->lock);
    if (out->fd < 0 && now_us() >= out->retry_after_us) {
        int fd = out_open_fifo(out);
        if (fd >= 0) {
            out->fd = fd;
        } else {
            /* the kkaudio service is not (yet) waiting: drop audio for a
             * while rather than calling open() on every write */
            out->retry_after_us = now_us() + 500000;
            ALOGW("no audio service on %s: %s", KK_FIFO, strerror(-fd));
        }
    }
    while (out->fd >= 0 && left > 0) {
        ssize_t n = write(out->fd, p, left);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            ALOGW("FIFO write: %s", strerror(errno));  /* kkagmd went away */
            close(out->fd);
            out->fd = -1;
            break;
        }
        p += n;
        left -= n;
    }
    pthread_mutex_unlock(&out->lock);

    if (left > 0)  /* not played: keep AudioFlinger's timing */
        usleep(left * 1000000LL / OUT_FRAME / OUT_RATE);
    return bytes;
}

static int out_get_render_position(const struct audio_stream_out *stream,
                                   uint32_t *dsp_frames)
{
    return -EINVAL;
}

static int out_add_audio_effect(const struct audio_stream *stream, effect_handle_t effect)
{
    return 0;
}

static int out_remove_audio_effect(const struct audio_stream *stream, effect_handle_t effect)
{
    return 0;
}

static int out_get_next_write_timestamp(const struct audio_stream_out *stream,
                                        int64_t *timestamp)
{
    return -EINVAL;
}

/** audio_stream_in implementation **/
/*
 * kkagmd writes the main mic as raw 48 kHz mono s16 into KK_IN_FIFO while
 * the HAL holds the read end open (it starts the capture graph when we open
 * and stops it when we close). Other rates are made here: a boxcar low-pass
 * of 48000/rate taps, then linear interpolation; stereo duplicates mono.
 */
static ssize_t read_all(int fd, void *buf, size_t n)
{
    size_t got = 0;
    while (got < n) {
        ssize_t r = read(fd, (char *)buf + got, n - got);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return got ? (ssize_t)got : r;
        got += r;
    }
    return got;
}

static int in_open_fifo(struct stub_stream_in *in)
{
    int fd = open(KK_IN_FIFO, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return -errno;
    /* kkagmd opens its end once we are here, then needs a moment for the
     * capture graph; with no writer yet poll() just waits */
    struct pollfd pf = { fd, POLLIN, 0 };
    if (poll(&pf, 1, 1500) <= 0 || !(pf.revents & POLLIN)) {
        close(fd);
        return -ETIMEDOUT;
    }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) & ~O_NONBLOCK);
    in->pos = 0;
    in->prev = 0;
    in->hsum = 0;
    in->hidx = 0;
    memset(in->hist, 0, sizeof(in->hist));
    ALOGI("capture started (%u Hz, %u ch)", in->rate, in->channels);
    return fd;
}

static uint32_t in_get_sample_rate(const struct audio_stream *stream)
{
    return ((struct stub_stream_in *)stream)->rate;
}

static int in_set_sample_rate(struct audio_stream *stream, uint32_t rate)
{
    return rate == in_get_sample_rate(stream) ? 0 : -ENOSYS;
}

static size_t in_buffer_bytes(uint32_t rate, unsigned channels)
{
    return (rate / 50) * channels * 2;      /* 20 ms */
}

static size_t in_get_buffer_size(const struct audio_stream *stream)
{
    struct stub_stream_in *in = (struct stub_stream_in *)stream;
    return in_buffer_bytes(in->rate, in->channels);
}

static audio_channel_mask_t in_get_channels(const struct audio_stream *stream)
{
    struct stub_stream_in *in = (struct stub_stream_in *)stream;
    return in->channels == 2 ? AUDIO_CHANNEL_IN_STEREO : AUDIO_CHANNEL_IN_MONO;
}

static audio_format_t in_get_format(const struct audio_stream *stream)
{
    return AUDIO_FORMAT_PCM_16_BIT;
}

static int in_set_format(struct audio_stream *stream, audio_format_t format)
{
    return 0;
}

static int in_standby(struct audio_stream *stream)
{
    struct stub_stream_in *in = (struct stub_stream_in *)stream;
    pthread_mutex_lock(&in->lock);
    if (in->fd >= 0) {
        close(in->fd);          /* kkagmd gets EPIPE and stops the mic */
        in->fd = -1;
        ALOGI("capture standby");
    }
    pthread_mutex_unlock(&in->lock);
    return 0;
}

static int in_dump(const struct audio_stream *stream, int fd)
{
    return 0;
}

static int in_set_parameters(struct audio_stream *stream, const char *kvpairs)
{
    return 0;
}

static char * in_get_parameters(const struct audio_stream *stream,
                                const char *keys)
{
    return strdup("");
}

static int in_set_gain(struct audio_stream_in *stream, float gain)
{
    return 0;
}

static ssize_t in_read(struct audio_stream_in *stream, void* buffer,
                       size_t bytes)
{
    struct stub_stream_in *in = (struct stub_stream_in *)stream;
    struct stub_audio_device *adev = in->dev;
    int16_t *out = buffer;
    size_t frames = bytes / (2 * in->channels), i;
    double step = (double)IN_RATE / in->rate;
    int ok = 0;

    pthread_mutex_lock(&in->lock);
    if (in->fd < 0 && now_us() >= in->retry_after_us) {
        int fd = in_open_fifo(in);
        if (fd >= 0) {
            in->fd = fd;
        } else {
            in->retry_after_us = now_us() + 2000000;
            ALOGW("no capture from %s: %s", KK_IN_FIFO, strerror(-fd));
        }
    }
    if (in->fd >= 0 && frames > 0) {
        /* input samples needed so the last output point has a right neighbour */
        size_t n = (size_t)(in->pos + (frames - 1) * step) + 2;
        if (n > in->rawcap) {
            free(in->raw);
            in->raw = malloc(n * sizeof(int16_t));
            in->rawcap = in->raw ? n : 0;
        }
        if (in->raw && read_all(in->fd, in->raw, n * 2) == (ssize_t)(n * 2)) {
            int16_t *f = in->raw;
            unsigned taps = in->taps;
            if (taps > 1) {             /* in place: boxcar over the last taps samples */
                for (i = 0; i < n; i++) {
                    in->hsum += f[i] - in->hist[in->hidx];
                    in->hist[in->hidx] = f[i];
                    in->hidx = (in->hidx + 1) % taps;
                    f[i] = in->hsum / (int)taps;
                }
            }
            for (i = 0; i < frames; i++) {
                double x = in->pos + i * step;
                long k = (long)x;
                if (x < 0)
                    k = -1;
                double fr = x - k;
                int a = k < 0 ? in->prev : f[k];
                int b = f[k + 1];
                int16_t v = (int16_t)(a + (b - a) * fr);
                if (adev->mic_mute)
                    v = 0;
                out[i * in->channels] = v;
                if (in->channels == 2)
                    out[i * 2 + 1] = v;
            }
            in->pos = in->pos + frames * step - n;
            in->prev = f[n - 1];
            ok = 1;
        } else {
            ALOGW("capture FIFO closed");
            close(in->fd);
            in->fd = -1;
            in->retry_after_us = now_us() + 1000000;
        }
    }
    pthread_mutex_unlock(&in->lock);

    if (!ok) {                  /* silence at the right pace */
        memset(buffer, 0, bytes);
        usleep(frames * 1000000LL / in->rate);
    }
    return bytes;
}

static uint32_t in_get_input_frames_lost(struct audio_stream_in *stream)
{
    return 0;
}

static int in_add_audio_effect(const struct audio_stream *stream, effect_handle_t effect)
{
    return 0;
}

static int in_remove_audio_effect(const struct audio_stream *stream, effect_handle_t effect)
{
    return 0;
}

static int adev_open_output_stream(struct audio_hw_device *dev,
                                   audio_io_handle_t handle,
                                   audio_devices_t devices,
                                   audio_output_flags_t flags,
                                   struct audio_config *config,
                                   struct audio_stream_out **stream_out)
{
    struct stub_audio_device *ladev = (struct stub_audio_device *)dev;
    struct stub_stream_out *out;
    int ret;

    out = (struct stub_stream_out *)calloc(1, sizeof(struct stub_stream_out));
    if (!out)
        return -ENOMEM;

    out->stream.common.get_sample_rate = out_get_sample_rate;
    out->stream.common.set_sample_rate = out_set_sample_rate;
    out->stream.common.get_buffer_size = out_get_buffer_size;
    out->stream.common.get_channels = out_get_channels;
    out->stream.common.get_format = out_get_format;
    out->stream.common.set_format = out_set_format;
    out->stream.common.standby = out_standby;
    out->stream.common.dump = out_dump;
    out->stream.common.set_parameters = out_set_parameters;
    out->stream.common.get_parameters = out_get_parameters;
    out->stream.common.add_audio_effect = out_add_audio_effect;
    out->stream.common.remove_audio_effect = out_remove_audio_effect;
    out->stream.get_latency = out_get_latency;
    out->stream.set_volume = out_set_volume;
    out->stream.write = out_write;
    out->stream.get_render_position = out_get_render_position;
    out->stream.get_next_write_timestamp = out_get_next_write_timestamp;
    pthread_mutex_init(&out->lock, NULL);
    out->fd = -1;
    config->sample_rate = OUT_RATE;
    config->channel_mask = AUDIO_CHANNEL_OUT_STEREO;
    config->format = AUDIO_FORMAT_PCM_16_BIT;

    *stream_out = &out->stream;
    return 0;

err_open:
    free(out);
    *stream_out = NULL;
    return ret;
}

static void adev_close_output_stream(struct audio_hw_device *dev,
                                     struct audio_stream_out *stream)
{
    out_standby(&stream->common);
    free(stream);
}

static int adev_set_parameters(struct audio_hw_device *dev, const char *kvpairs)
{
    return -ENOSYS;
}

static char * adev_get_parameters(const struct audio_hw_device *dev,
                                  const char *keys)
{
    return NULL;
}

static int adev_init_check(const struct audio_hw_device *dev)
{
    return 0;
}

static int adev_set_voice_volume(struct audio_hw_device *dev, float volume)
{
    char c[16];
    pthread_mutex_lock(&voice_lock);
    voice_pct = (int)(volume * 100 + 0.5);
    snprintf(c, sizeof(c), "v %d\n", voice_pct);
    voice_cmd(c);
    pthread_mutex_unlock(&voice_lock);
    return 0;
}

static int adev_set_master_volume(struct audio_hw_device *dev, float volume)
{
    return -ENOSYS;
}

static int adev_get_master_volume(struct audio_hw_device *dev, float *volume)
{
    return -ENOSYS;
}

static int adev_set_master_mute(struct audio_hw_device *dev, bool muted)
{
    return -ENOSYS;
}

static int adev_get_master_mute(struct audio_hw_device *dev, bool *muted)
{
    return -ENOSYS;
}

static int adev_set_mode(struct audio_hw_device *dev, audio_mode_t mode)
{
    int i;
    pthread_mutex_lock(&voice_lock);
    if (mode == AUDIO_MODE_IN_CALL && voice_fd < 0) {
        /* kkagmd's voice thread waits in open() on the other end */
        for (i = 0; i < 20 && voice_fd < 0; i++) {
            voice_fd = open(KK_VOICE_FIFO, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
            if (voice_fd < 0)
                usleep(50000);
        }
        if (voice_fd < 0) {
            ALOGE("no voice service on %s: %s", KK_VOICE_FIFO, strerror(errno));
        } else {
            char c[16];
            ALOGI("call audio on");
            snprintf(c, sizeof(c), "v %d\n", voice_pct);
            voice_cmd(c);
            voice_route();
            if (voice_mute)
                voice_cmd("m 1\n");
        }
    } else if (mode != AUDIO_MODE_IN_CALL && voice_fd >= 0) {
        close(voice_fd);
        voice_fd = -1;
        ALOGI("call audio off");
    }
    pthread_mutex_unlock(&voice_lock);
    return 0;
}

static int adev_set_mic_mute(struct audio_hw_device *dev, bool state)
{
    ((struct stub_audio_device *)dev)->mic_mute = state;
    pthread_mutex_lock(&voice_lock);
    voice_mute = state;
    voice_cmd(state ? "m 1\n" : "m 0\n");
    pthread_mutex_unlock(&voice_lock);
    return 0;
}

static int adev_get_mic_mute(const struct audio_hw_device *dev, bool *state)
{
    *state = ((const struct stub_audio_device *)dev)->mic_mute;
    return 0;
}

static int in_config_ok(const struct audio_config *config)
{
    unsigned ch = popcount(config->channel_mask);
    return config->format == AUDIO_FORMAT_PCM_16_BIT &&
           config->sample_rate >= 8000 && config->sample_rate <= IN_RATE &&
           (ch == 1 || ch == 2);
}

static size_t adev_get_input_buffer_size(const struct audio_hw_device *dev,
                                         const struct audio_config *config)
{
    if (!in_config_ok(config))
        return 0;
    return in_buffer_bytes(config->sample_rate, popcount(config->channel_mask));
}

static int adev_open_input_stream(struct audio_hw_device *dev,
                                  audio_io_handle_t handle,
                                  audio_devices_t devices,
                                  struct audio_config *config,
                                  struct audio_stream_in **stream_in)
{
    struct stub_audio_device *ladev = (struct stub_audio_device *)dev;
    struct stub_stream_in *in;

    *stream_in = NULL;
    if (!in_config_ok(config)) {
        /* AudioFlinger retries with what we propose */
        config->format = AUDIO_FORMAT_PCM_16_BIT;
        if (config->sample_rate < 8000 || config->sample_rate > IN_RATE)
            config->sample_rate = IN_RATE;
        if (popcount(config->channel_mask) != 2)
            config->channel_mask = AUDIO_CHANNEL_IN_MONO;
        return -EINVAL;
    }

    in = (struct stub_stream_in *)calloc(1, sizeof(struct stub_stream_in));
    if (!in)
        return -ENOMEM;

    in->stream.common.get_sample_rate = in_get_sample_rate;
    in->stream.common.set_sample_rate = in_set_sample_rate;
    in->stream.common.get_buffer_size = in_get_buffer_size;
    in->stream.common.get_channels = in_get_channels;
    in->stream.common.get_format = in_get_format;
    in->stream.common.set_format = in_set_format;
    in->stream.common.standby = in_standby;
    in->stream.common.dump = in_dump;
    in->stream.common.set_parameters = in_set_parameters;
    in->stream.common.get_parameters = in_get_parameters;
    in->stream.common.add_audio_effect = in_add_audio_effect;
    in->stream.common.remove_audio_effect = in_remove_audio_effect;
    in->stream.set_gain = in_set_gain;
    in->stream.read = in_read;
    in->stream.get_input_frames_lost = in_get_input_frames_lost;
    pthread_mutex_init(&in->lock, NULL);
    in->dev = ladev;
    in->fd = -1;
    in->rate = config->sample_rate;
    in->channels = popcount(config->channel_mask);
    in->taps = IN_RATE / in->rate;
    if (in->taps > IN_MAX_TAPS)
        in->taps = IN_MAX_TAPS;

    *stream_in = &in->stream;
    return 0;
}

static void adev_close_input_stream(struct audio_hw_device *dev,
                                   struct audio_stream_in *stream)
{
    struct stub_stream_in *in = (struct stub_stream_in *)stream;
    in_standby(&stream->common);
    free(in->raw);
    free(in);
}

static int adev_dump(const audio_hw_device_t *device, int fd)
{
    return 0;
}

static int adev_close(hw_device_t *device)
{
    free(device);
    return 0;
}

static int adev_open(const hw_module_t* module, const char* name,
                     hw_device_t** device)
{
    struct stub_audio_device *adev;
    int ret;

    if (strcmp(name, AUDIO_HARDWARE_INTERFACE) != 0)
        return -EINVAL;

    /* writing to the FIFO after kkagmd exits must not kill mediaserver */
    signal(SIGPIPE, SIG_IGN);

    adev = calloc(1, sizeof(struct stub_audio_device));
    if (!adev)
        return -ENOMEM;

    adev->device.common.tag = HARDWARE_DEVICE_TAG;
    adev->device.common.version = AUDIO_DEVICE_API_VERSION_2_0;
    adev->device.common.module = (struct hw_module_t *) module;
    adev->device.common.close = adev_close;

    adev->device.init_check = adev_init_check;
    adev->device.set_voice_volume = adev_set_voice_volume;
    adev->device.set_master_volume = adev_set_master_volume;
    adev->device.get_master_volume = adev_get_master_volume;
    adev->device.set_master_mute = adev_set_master_mute;
    adev->device.get_master_mute = adev_get_master_mute;
    adev->device.set_mode = adev_set_mode;
    adev->device.set_mic_mute = adev_set_mic_mute;
    adev->device.get_mic_mute = adev_get_mic_mute;
    adev->device.set_parameters = adev_set_parameters;
    adev->device.get_parameters = adev_get_parameters;
    adev->device.get_input_buffer_size = adev_get_input_buffer_size;
    adev->device.open_output_stream = adev_open_output_stream;
    adev->device.close_output_stream = adev_close_output_stream;
    adev->device.open_input_stream = adev_open_input_stream;
    adev->device.close_input_stream = adev_close_input_stream;
    adev->device.dump = adev_dump;

    *device = &adev->device.common;

    return 0;
}

static struct hw_module_methods_t hal_module_methods = {
    .open = adev_open,
};

struct audio_module HAL_MODULE_INFO_SYM = {
    .common = {
        .tag = HARDWARE_MODULE_TAG,
        .module_api_version = AUDIO_MODULE_API_VERSION_0_1,
        .hal_api_version = HARDWARE_HAL_API_VERSION,
        .id = AUDIO_HARDWARE_MODULE_ID,
        .name = "diting audio HAL (stock AGM bridge)",
        .author = "kkditing",
        .methods = &hal_module_methods,
    },
};
