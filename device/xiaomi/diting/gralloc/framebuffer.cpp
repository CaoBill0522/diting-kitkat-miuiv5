/*
 * Framebuffer device for diting (SM8475, msm_drm/SDE, GKI 5.10).
 *
 * The kernel has no fbdev, so the classic gralloc framebuffer is emulated with
 * DRM/KMS:
 *   - the framebuffer targets SurfaceFlinger composes into (HW_FB) are
 *     ordinary gralloc dma-bufs (cached, Adreno row alignment), so the GPU can
 *     render them. Composing straight into the dumb buffers was slow anyway:
 *     they are write-combined, and blending reads the destination back;
 *   - NUM_BUFFERS dumb buffers are the scanout buffers. post() copies the
 *     finished frame into the one not on screen and queues a page flip
 *     without waiting for it; only the next post() waits, if that flip is
 *     still pending. So composing the next frame overlaps the wait for vsync,
 *     and the buffer being written is never the one being scanned out
 *     (falls back to a synchronous SETCRTC if flips are refused).
 *   - setprop debug.kk.fps 1: frame rate and post() timings to /dev/kmsg;
 *     2: also every late frame (20-300 ms after the previous one: longer
 *     gaps are idle screens, not dropped frames).
 *   - setprop debug.kk.dump N (a new value each time): the next frame, raw
 *     (finfo.line_length bytes a row, RGBX), to /data/system/kkfb.raw (for
 *     looking at the screen remotely; screencap does not work here).
 * This module must be the only DRM master in the system: the vendor composer
 * has to be stopped.
 *
 * Based on hardware/libhardware/modules/gralloc/framebuffer.cpp.
 */

#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/ioctl.h>
#include <fcntl.h>
#include <errno.h>
#include <poll.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>

#include <time.h>

#include <cutils/log.h>
#include <cutils/atomic.h>
#include <cutils/properties.h>
#include <hardware/hardware.h>
#include <hardware/gralloc.h>

#include <drm/drm.h>
#include <drm/drm_mode.h>
#include <drm/drm_fourcc.h>

#include "gralloc_priv.h"
#include "gr.h"

#define NUM_BUFFERS 2
#define DRM_DEVICE "/dev/dri/card0"
/* Panel is 6.67" 1220x2712 (~446 dpi); used when the connector has no size. */
#define FALLBACK_DPI 446.0f

#define U64P(p) ((__u64)(uintptr_t)(p))

enum {
    PAGE_FLIP = 0x00000001,
};

struct fb_context_t {
    framebuffer_device_t device;
};

static int drm_ioctl(int fd, unsigned long req, void* arg)
{
    int r;
    do {
        r = ioctl(fd, req, arg);
    } while (r < 0 && (errno == EINTR || errno == EAGAIN));
    return r < 0 ? -errno : 0;
}

/* 32-bit processes cannot pass the DRM fake offset (> 4 GiB) through mmap(),
 * so call mmap2 directly (offset in 4 KiB units). */
static void* drm_mmap(int fd, void* addr, size_t len, int flags, __u64 offset)
{
    return (void*)syscall(__NR_mmap2, addr, len, PROT_READ | PROT_WRITE,
                          flags, fd, (unsigned long)(offset >> 12));
}

/*****************************************************************************/

static int fb_setSwapInterval(struct framebuffer_device_t* dev, int interval)
{
    if (interval < dev->minSwapInterval || interval > dev->maxSwapInterval)
        return -EINVAL;
    return 0;
}

static int drm_wait_flip(int fd)
{
    struct pollfd pfd;
    pfd.fd = fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    /* A command-mode panel at 60 Hz flips well within 100 ms. */
    int r = poll(&pfd, 1, 100);
    if (r <= 0)
        return r == 0 ? -ETIMEDOUT : -errno;

    char buf[256];
    ssize_t len = read(fd, buf, sizeof(buf));
    ssize_t i = 0;
    while (len > 0 && i + (ssize_t)sizeof(struct drm_event) <= len) {
        struct drm_event* e = (struct drm_event*)(buf + i);
        if (e->type == DRM_EVENT_FLIP_COMPLETE)
            return 0;
        i += e->length;
    }
    return 0;
}

static int64_t now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

/* Show scanout buffer idx. Page flips are queued, not waited for. */
static int drm_show(private_module_t* m, uint32_t idx)
{
    if (!m->drm_mode_set) {
        struct drm_mode_crtc crtc;
        memset(&crtc, 0, sizeof(crtc));
        crtc.crtc_id = m->drm_crtc;
        crtc.fb_id = m->drm_fb[idx];
        crtc.set_connectors_ptr = U64P(&m->drm_connector);
        crtc.count_connectors = 1;
        memcpy(&crtc.mode, m->drm_mode, sizeof(crtc.mode));
        crtc.mode_valid = 1;
        int err = drm_ioctl(m->drm_fd, DRM_IOCTL_MODE_SETCRTC, &crtc);
        if (err) {
            ALOGE("SETCRTC failed: %s", strerror(-err));
            return err;
        }
        m->drm_mode_set = 1;
        m->scan_cur = idx;
        return 0;
    }

    if (m->flags & PAGE_FLIP) {
        struct drm_mode_crtc_page_flip flip;
        memset(&flip, 0, sizeof(flip));
        flip.crtc_id = m->drm_crtc;
        flip.fb_id = m->drm_fb[idx];
        flip.flags = DRM_MODE_PAGE_FLIP_EVENT;
        int err = drm_ioctl(m->drm_fd, DRM_IOCTL_MODE_PAGE_FLIP, &flip);
        if (err == 0) {
            m->flip_pending = 1;
            m->scan_cur = idx;
            return 0;
        }
        ALOGW("PAGE_FLIP failed (%s), falling back to SETCRTC", strerror(-err));
        m->flags &= ~PAGE_FLIP;
    }

    m->drm_mode_set = 0;
    return drm_show(m, idx);
}

/* frame statistics for debug.kk.fps */
static struct {
    int64_t t0, last, wait_us, copy_us, max_gap;
    int frames;
} st;

static char dump_seen[PROPERTY_VALUE_MAX];
static int dump_next;
static int fps_mode;

static void dump_frame(private_module_t* m, const void* src)
{
    int fd = open("/data/system/kkfb.raw", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0)
        return;
    size_t len = (size_t)m->finfo.line_length * m->info.yres;
    const char* p = (const char*)src;
    while (len > 0) {
        ssize_t w = write(fd, p, len);
        if (w <= 0)
            break;
        p += w;
        len -= w;
    }
    close(fd);
}

static void kmsg_stats(int64_t now)
{
    char on[PROPERTY_VALUE_MAX];
    property_get("debug.kk.dump", on, "");
    if (on[0] && strcmp(on, dump_seen)) {
        strcpy(dump_seen, on);
        dump_next = 1;
    }
    property_get("debug.kk.fps", on, "0");
    fps_mode = on[0] - '0';
    if (fps_mode >= 1 && st.frames > 0) {
        int fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
        if (fd >= 0) {
            char line[160];
            int n = snprintf(line, sizeof(line),
                    "gralloc.diting: %.1f fps, max gap %lld ms, wait %lld us, copy %lld us\n",
                    st.frames * 1e6 / (now - st.t0), (long long)(st.max_gap / 1000),
                    (long long)(st.wait_us / st.frames), (long long)(st.copy_us / st.frames));
            write(fd, line, n);
            close(fd);
        }
    }
    memset(&st, 0, sizeof(st));
    st.t0 = st.last = now;
}

/* Put a finished frame (rows of src_stride bytes) on screen. */
static int fb_present(private_module_t* m, const void* src, size_t src_stride)
{
    int64_t t = now_us();
    if (m->flip_pending) {
        /* the other scanout buffer may still be on screen until this lands */
        int err = drm_wait_flip(m->drm_fd);
        if (err)
            ALOGW("page flip event: %s", strerror(-err));
        m->flip_pending = 0;
    }
    int64_t t1 = now_us();
    const uint32_t next = m->drm_mode_set ? (m->scan_cur + 1) % m->numBuffers : 0;
    const size_t pitch = m->finfo.line_length;
    if (src_stride == pitch) {
        memcpy(m->scanout[next], src, pitch * m->info.yres);
    } else {
        const size_t row = m->info.xres * (m->info.bits_per_pixel >> 3);
        const char* s = (const char*)src;
        char* d = (char*)m->scanout[next];
        for (uint32_t y = 0; y < m->info.yres; y++, s += src_stride, d += pitch)
            memcpy(d, s, row);
    }
    int64_t t2 = now_us();
    if (dump_next) {
        dump_next = 0;
        dump_frame(m, m->scanout[next]);
    }
    int err = drm_show(m, next);

    if (st.t0 == 0)
        st.t0 = st.last = t;
    if (t - st.last > st.max_gap)
        st.max_gap = t - st.last;
    if (fps_mode == 2 && t - st.last >= 20000 && t - st.last < 300000) {
        int fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
        if (fd >= 0) {
            char line[80];
            int n = snprintf(line, sizeof(line), "gralloc.diting: late frame, %lld ms\n",
                    (long long)((t - st.last) / 1000));
            write(fd, line, n);
            close(fd);
        }
    }
    st.last = t;
    st.wait_us += t1 - t;
    st.copy_us += t2 - t1;
    st.frames++;
    if (t2 - st.t0 >= 2000000)
        kmsg_stats(t2);
    return err;
}

static int fb_post(struct framebuffer_device_t* dev, buffer_handle_t buffer)
{
    if (private_handle_t::validate(buffer) < 0)
        return -EINVAL;

    private_handle_t const* hnd = reinterpret_cast<private_handle_t const*>(buffer);
    private_module_t* m = reinterpret_cast<private_module_t*>(dev->common.module);
    const int bpp = m->info.bits_per_pixel >> 3;
    if (hnd->width < (int)m->info.xres || hnd->height < (int)m->info.yres || !hnd->base)
        return -EINVAL;

    /* a gralloc buffer (hnd->width is its stride in pixels): the lock
     * invalidates the CPU cache over what the GPU wrote */
    void* vaddr;
    m->base.lock(&m->base, buffer, GRALLOC_USAGE_SW_READ_OFTEN,
                 0, 0, m->info.xres, m->info.yres, &vaddr);
    int err = fb_present(m, vaddr, (size_t)hnd->width * bpp);
    m->base.unlock(&m->base, buffer);
    if (err)
        return err;
    m->currentBuffer = buffer;
    return 0;
}

/* Nothing in KitKat drives the OLED backlight (no lights HAL yet), and the
 * stock Android leaves it at 0 when it stops. Turn it on after the first
 * modeset if it is off. */
#define BACKLIGHT "/sys/class/backlight/panel0-backlight"
static void write_sysfs(const char* path, const char* val)
{
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        return;
    write(fd, val, strlen(val));
    close(fd);
}

static void backlight_on(void)
{
    char buf[16] = {0};
    int fd = open(BACKLIGHT "/brightness", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        read(fd, buf, sizeof(buf) - 1);
        close(fd);
    }
    if (atoi(buf) == 0) {
        write_sysfs(BACKLIGHT "/bl_power", "0");
        write_sysfs(BACKLIGHT "/brightness", "2048");
        ALOGI("backlight was off, set to 2048/4095");
    }
}

/*****************************************************************************/

static int drm_pick_output(private_module_t* m, int fd, struct drm_mode_modeinfo* out_mode,
                           uint32_t* mm_w, uint32_t* mm_h)
{
    struct drm_mode_card_res res;
    memset(&res, 0, sizeof(res));
    int err = drm_ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res);
    if (err)
        return err;

    uint32_t crtcs[16], conns[16], encs[16];
    if (res.count_crtcs > 16 || res.count_connectors > 16 || res.count_encoders > 16)
        return -E2BIG;
    res.count_fbs = 0;
    res.fb_id_ptr = 0;
    res.crtc_id_ptr = U64P(crtcs);
    res.connector_id_ptr = U64P(conns);
    res.encoder_id_ptr = U64P(encs);
    err = drm_ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res);
    if (err)
        return err;

    for (uint32_t i = 0; i < res.count_connectors; i++) {
        struct drm_mode_get_connector conn;
        memset(&conn, 0, sizeof(conn));
        conn.connector_id = conns[i];
        if (drm_ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &conn))
            continue;
        if (conn.connector_type != DRM_MODE_CONNECTOR_DSI || conn.connection != 1 ||
            conn.count_modes == 0)
            continue;

        struct drm_mode_modeinfo* modes =
            (struct drm_mode_modeinfo*)calloc(conn.count_modes, sizeof(*modes));
        uint32_t* cencs = (uint32_t*)calloc(conn.count_encoders + 1, sizeof(uint32_t));
        conn.modes_ptr = U64P(modes);
        conn.encoders_ptr = U64P(cencs);
        conn.count_props = 0;
        conn.props_ptr = 0;
        conn.prop_values_ptr = 0;
        err = drm_ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &conn);
        if (err) {
            free(modes);
            free(cencs);
            continue;
        }

        /* Prefer the 60 Hz preferred mode; software GL cannot feed 120 Hz. */
        int pick = 0;
        for (uint32_t k = 0; k < conn.count_modes; k++) {
            if (modes[k].vrefresh == 60) { pick = k; break; }
            if (modes[k].type & DRM_MODE_TYPE_PREFERRED) pick = k;
        }
        *out_mode = modes[pick];
        *mm_w = conn.mm_width;
        *mm_h = conn.mm_height;

        struct drm_mode_get_encoder enc;
        memset(&enc, 0, sizeof(enc));
        enc.encoder_id = conn.encoder_id ? conn.encoder_id : cencs[0];
        err = drm_ioctl(fd, DRM_IOCTL_MODE_GETENCODER, &enc);
        uint32_t crtc = err ? 0 : enc.crtc_id;
        if (!crtc && !err) {
            for (uint32_t c = 0; c < res.count_crtcs; c++)
                if (enc.possible_crtcs & (1u << c)) { crtc = crtcs[c]; break; }
        }
        free(modes);
        free(cencs);
        if (!crtc)
            continue;

        m->drm_connector = conn.connector_id;
        m->drm_crtc = crtc;
        ALOGI("DRM output: connector %u crtc %u mode %ux%u@%u (%s)", conn.connector_id, crtc,
              out_mode->hdisplay, out_mode->vdisplay, out_mode->vrefresh, out_mode->name);
        return 0;
    }
    ALOGE("no connected DSI connector");
    return -ENODEV;
}

int mapFrameBufferLocked(struct private_module_t* module)
{
    if (module->framebuffer)
        return 0;

    int fd = open(DRM_DEVICE, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        ALOGE("open %s: %s", DRM_DEVICE, strerror(errno));
        return -errno;
    }
    int err = drm_ioctl(fd, DRM_IOCTL_SET_MASTER, NULL);
    if (err)
        ALOGW("SET_MASTER: %s (is the vendor composer still running?)", strerror(-err));

    struct drm_mode_modeinfo mode;
    uint32_t mm_w = 0, mm_h = 0;
    err = drm_pick_output(module, fd, &mode, &mm_w, &mm_h);
    if (err) {
        close(fd);
        return err;
    }

    /* Create the dumb buffers and their DRM framebuffers. */
    uint32_t pitch = 0;
    __u64 offsets[NUM_BUFFERS];
    for (int i = 0; i < NUM_BUFFERS; i++) {
        struct drm_mode_create_dumb cd;
        memset(&cd, 0, sizeof(cd));
        cd.width = mode.hdisplay;
        cd.height = mode.vdisplay;
        cd.bpp = 32;
        err = drm_ioctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &cd);
        if (err) {
            ALOGE("CREATE_DUMB: %s", strerror(-err));
            close(fd);
            return err;
        }
        if (pitch && cd.pitch != pitch) {
            ALOGE("dumb buffers have different pitches (%u, %u)", pitch, cd.pitch);
            close(fd);
            return -EINVAL;
        }
        pitch = cd.pitch;
        module->drm_handle[i] = cd.handle;

        /* HAL_PIXEL_FORMAT_RGBX_8888 is R,G,B,X in memory: DRM XBGR8888. */
        struct drm_mode_fb_cmd2 fb;
        memset(&fb, 0, sizeof(fb));
        fb.width = cd.width;
        fb.height = cd.height;
        fb.pixel_format = DRM_FORMAT_XBGR8888;
        fb.handles[0] = cd.handle;
        fb.pitches[0] = cd.pitch;
        err = drm_ioctl(fd, DRM_IOCTL_MODE_ADDFB2, &fb);
        if (err) {
            ALOGE("ADDFB2 XBGR8888: %s", strerror(-err));
            close(fd);
            return err;
        }
        module->drm_fb[i] = fb.fb_id;

        struct drm_mode_map_dumb md;
        memset(&md, 0, sizeof(md));
        md.handle = cd.handle;
        err = drm_ioctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &md);
        if (err) {
            ALOGE("MAP_DUMB: %s", strerror(-err));
            close(fd);
            return err;
        }
        offsets[i] = md.offset;
    }

    /* The scanout buffers, each mapped on its own (write-combined). */
    const size_t scanSize = roundUpToPageSize((size_t)pitch * mode.vdisplay);
    for (int i = 0; i < NUM_BUFFERS; i++) {
        void* got = drm_mmap(fd, NULL, scanSize, MAP_SHARED, offsets[i]);
        if (got == MAP_FAILED) {
            ALOGE("mmap of dumb buffer %d failed: %s", i, strerror(errno));
            close(fd);
            return -ENOMEM;
        }
        memset(got, 0, scanSize);
        module->scanout[i] = got;
    }

    const size_t fbSize = scanSize * NUM_BUFFERS;

    /* Describe the result in fbdev terms for the rest of gralloc. */
    struct fb_var_screeninfo info;
    struct fb_fix_screeninfo finfo;
    memset(&info, 0, sizeof(info));
    memset(&finfo, 0, sizeof(finfo));
    info.xres = info.xres_virtual = mode.hdisplay;
    info.yres = mode.vdisplay;
    info.yres_virtual = mode.vdisplay * NUM_BUFFERS;
    info.bits_per_pixel = 32;
    info.red.offset = 0;     info.red.length = 8;
    info.green.offset = 8;   info.green.length = 8;
    info.blue.offset = 16;   info.blue.length = 8;
    info.transp.offset = 24; info.transp.length = 0;
    info.width = mm_w;
    info.height = mm_h;
    strncpy(finfo.id, "msm_drm", sizeof(finfo.id));
    finfo.line_length = pitch;
    finfo.smem_len = fbSize;

    float xdpi = mm_w ? (mode.hdisplay * 25.4f) / mm_w : FALLBACK_DPI;
    float ydpi = mm_h ? (mode.vdisplay * 25.4f) / mm_h : FALLBACK_DPI;
    /* SDE reports the panel size in 0.1 mm units (694 x 1543 for this panel). */
    if (xdpi < 100.0f && ydpi < 100.0f) {
        xdpi *= 10.0f;
        ydpi *= 10.0f;
    }
    if (xdpi < 100.0f || xdpi > 1000.0f || ydpi < 100.0f || ydpi > 1000.0f)
        xdpi = ydpi = FALLBACK_DPI;

    module->drm_fd = fd;
    memcpy(module->drm_mode, &mode, sizeof(mode));
    module->drm_mode_set = 0;
    module->flags = PAGE_FLIP;
    module->scan_cur = 0;
    module->flip_pending = 0;
    module->info = info;
    module->finfo = finfo;
    module->xdpi = xdpi;
    module->ydpi = ydpi;
    module->fps = mode.vrefresh ? (float)mode.vrefresh : 60.0f;
    /* only marks the display as set up: the targets are gralloc buffers */
    module->framebuffer = new private_handle_t(dup(fd), fbSize, 0);
    module->numBuffers = NUM_BUFFERS;
    module->bufferMask = 0;

    ALOGI("framebuffer %ux%u pitch %u, %d buffers, %.1f x %.1f dpi, %.0f Hz", info.xres,
          info.yres, pitch, NUM_BUFFERS, xdpi, ydpi, module->fps);

    /* Light the panel with a black frame right away (SETCRTC, synchronous). */
    drm_show(module, 0);
    backlight_on();
    return 0;
}

static int mapFrameBuffer(struct private_module_t* module)
{
    pthread_mutex_lock(&module->lock);
    int err = mapFrameBufferLocked(module);
    pthread_mutex_unlock(&module->lock);
    return err;
}

/*****************************************************************************/

static int fb_close(struct hw_device_t* dev)
{
    fb_context_t* ctx = (fb_context_t*)dev;
    if (ctx)
        free(ctx);
    return 0;
}

int fb_device_open(hw_module_t const* module, const char* name, hw_device_t** device)
{
    int status = -EINVAL;
    if (!strcmp(name, GRALLOC_HARDWARE_FB0)) {
        fb_context_t* dev = (fb_context_t*)malloc(sizeof(*dev));
        memset(dev, 0, sizeof(*dev));

        dev->device.common.tag = HARDWARE_DEVICE_TAG;
        dev->device.common.version = 0;
        dev->device.common.module = const_cast<hw_module_t*>(module);
        dev->device.common.close = fb_close;
        dev->device.setSwapInterval = fb_setSwapInterval;
        dev->device.post = fb_post;
        dev->device.setUpdateRect = 0;

        private_module_t* m = (private_module_t*)module;
        status = mapFrameBuffer(m);
        if (status >= 0) {
            int stride = m->finfo.line_length / (m->info.bits_per_pixel >> 3);
            const_cast<uint32_t&>(dev->device.flags) = 0;
            const_cast<uint32_t&>(dev->device.width) = m->info.xres;
            const_cast<uint32_t&>(dev->device.height) = m->info.yres;
            const_cast<int&>(dev->device.stride) = stride;
            const_cast<int&>(dev->device.format) = HAL_PIXEL_FORMAT_RGBX_8888;
            const_cast<float&>(dev->device.xdpi) = m->xdpi;
            const_cast<float&>(dev->device.ydpi) = m->ydpi;
            const_cast<float&>(dev->device.fps) = m->fps;
            const_cast<int&>(dev->device.minSwapInterval) = 1;
            const_cast<int&>(dev->device.maxSwapInterval) = 1;
            *device = &dev->device.common;
        } else {
            free(dev);
        }
    }
    return status;
}
