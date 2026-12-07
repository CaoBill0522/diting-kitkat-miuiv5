// drmprobe: raw-ioctl KMS test. Finds the connected connector, creates a dumb
// buffer, draws a test pattern and sets it on a CRTC. Built 32-bit and 64-bit
// to check that the downstream msm_drm (SDE) driver accepts legacy modeset and
// dumb buffers, including through the 32-bit compat ioctl path KitKat will use.
#include <drm/drm.h>
#include <drm/drm_mode.h>
#include <drm/drm_fourcc.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <sys/syscall.h>

#define U64P(p) ((uint64_t)(uintptr_t)(p))
static int fd;
static int xioctl(unsigned long req, void *arg, const char *name) {
    int r;
    do { r = ioctl(fd, req, arg); } while (r < 0 && (errno == EINTR || errno == EAGAIN));
    if (r < 0) fprintf(stderr, "%s: %s\n", name, strerror(errno));
    return r;
}

int main(int argc, char **argv) {
    int hold = argc > 1 ? atoi(argv[1]) : 5;
    printf("drmprobe %zu-bit\n", sizeof(void *) * 8);
    fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (fd < 0) { perror("open card0"); return 1; }

    struct drm_version ver = {0};
    char vname[64] = {0};
    ver.name = vname; ver.name_len = sizeof(vname) - 1;
    if (xioctl(DRM_IOCTL_VERSION, &ver, "VERSION") == 0)
        printf("driver %s %d.%d.%d\n", vname, ver.version_major, ver.version_minor, ver.version_patchlevel);

    struct drm_get_cap cap = { .capability = DRM_CAP_DUMB_BUFFER };
    xioctl(DRM_IOCTL_GET_CAP, &cap, "GET_CAP dumb");
    printf("dumb buffer cap %llu\n", (unsigned long long)cap.value);

    if (xioctl(DRM_IOCTL_SET_MASTER, NULL, "SET_MASTER") < 0)
        printf("not master (is a compositor still running?)\n");

    struct drm_mode_card_res res = {0};
    if (xioctl(DRM_IOCTL_MODE_GETRESOURCES, &res, "GETRESOURCES") < 0) return 1;
    uint32_t *crtcs = calloc(res.count_crtcs, 4), *conns = calloc(res.count_connectors, 4);
    uint32_t *encs = calloc(res.count_encoders, 4), *fbs = calloc(res.count_fbs + 1, 4);
    res.crtc_id_ptr = U64P(crtcs); res.connector_id_ptr = U64P(conns);
    res.encoder_id_ptr = U64P(encs); res.fb_id_ptr = U64P(fbs);
    if (xioctl(DRM_IOCTL_MODE_GETRESOURCES, &res, "GETRESOURCES 2") < 0) return 1;
    printf("crtcs %u connectors %u encoders %u\n", res.count_crtcs, res.count_connectors, res.count_encoders);

    struct drm_mode_get_connector conn;
    struct drm_mode_modeinfo mode;
    uint32_t conn_id = 0, enc_id = 0;
    for (uint32_t i = 0; i < res.count_connectors && !conn_id; i++) {
        memset(&conn, 0, sizeof(conn));
        conn.connector_id = conns[i];
        if (xioctl(DRM_IOCTL_MODE_GETCONNECTOR, &conn, "GETCONNECTOR") < 0) continue;
        struct drm_mode_modeinfo *modes = calloc(conn.count_modes + 1, sizeof(*modes));
        uint32_t *cencs = calloc(conn.count_encoders + 1, 4);
        uint32_t *props = calloc(conn.count_props + 1, 4);
        uint64_t *pvals = calloc(conn.count_props + 1, 8);
        conn.modes_ptr = U64P(modes); conn.encoders_ptr = U64P(cencs);
        conn.props_ptr = U64P(props); conn.prop_values_ptr = U64P(pvals);
        if (xioctl(DRM_IOCTL_MODE_GETCONNECTOR, &conn, "GETCONNECTOR 2") < 0) continue;
        printf("connector %u type %u status %u modes %u enc %u\n", conn.connector_id,
               conn.connector_type, conn.connection, conn.count_modes, conn.encoder_id);
        for (uint32_t m = 0; m < conn.count_modes; m++)
            printf("  mode %ux%u@%u %s flags 0x%x type 0x%x\n", modes[m].hdisplay, modes[m].vdisplay,
                   modes[m].vrefresh, modes[m].name, modes[m].flags, modes[m].type);
        if (conn.connection == 1 && conn.count_modes && conn.connector_type == DRM_MODE_CONNECTOR_DSI) {
            conn_id = conn.connector_id;
            mode = modes[0];
            for (uint32_t m = 0; m < conn.count_modes; m++)
                if (modes[m].type & DRM_MODE_TYPE_PREFERRED) { mode = modes[m]; break; }
            enc_id = conn.encoder_id ? conn.encoder_id : cencs[0];
        }
    }
    if (!conn_id) { fprintf(stderr, "no connected DSI connector\n"); return 1; }

    struct drm_mode_get_encoder enc = { .encoder_id = enc_id };
    xioctl(DRM_IOCTL_MODE_GETENCODER, &enc, "GETENCODER");
    uint32_t crtc_id = enc.crtc_id;
    if (!crtc_id)
        for (uint32_t i = 0; i < res.count_crtcs; i++)
            if (enc.possible_crtcs & (1u << i)) { crtc_id = crtcs[i]; break; }
    printf("using connector %u encoder %u crtc %u mode %ux%u@%u\n", conn_id, enc_id, crtc_id,
           mode.hdisplay, mode.vdisplay, mode.vrefresh);

    struct drm_mode_create_dumb cd = { .width = mode.hdisplay, .height = mode.vdisplay, .bpp = 32 };
    if (xioctl(DRM_IOCTL_MODE_CREATE_DUMB, &cd, "CREATE_DUMB") < 0) return 1;
    printf("dumb handle %u pitch %u size %llu\n", cd.handle, cd.pitch, (unsigned long long)cd.size);

    struct drm_mode_fb_cmd2 fb = { .width = cd.width, .height = cd.height,
                                   .pixel_format = DRM_FORMAT_XRGB8888 };
    fb.handles[0] = cd.handle; fb.pitches[0] = cd.pitch;
    if (xioctl(DRM_IOCTL_MODE_ADDFB2, &fb, "ADDFB2") < 0) {
        struct drm_mode_fb_cmd fb1 = { .width = cd.width, .height = cd.height, .pitch = cd.pitch,
                                       .bpp = 32, .depth = 24, .handle = cd.handle };
        if (xioctl(DRM_IOCTL_MODE_ADDFB, &fb1, "ADDFB") < 0) return 1;
        fb.fb_id = fb1.fb_id;
    }
    printf("fb %u\n", fb.fb_id);

    struct drm_mode_map_dumb md = { .handle = cd.handle };
    if (xioctl(DRM_IOCTL_MODE_MAP_DUMB, &md, "MAP_DUMB") < 0) return 1;
    printf("map offset 0x%llx\n", (unsigned long long)md.offset);
#if defined(__arm__)
    // 32-bit: the fake offset does not fit off_t; use mmap2 (offset in 4K pages).
    uint8_t *px = (uint8_t *)syscall(__NR_mmap2, NULL, (size_t)cd.size, PROT_READ | PROT_WRITE,
                                     MAP_SHARED, fd, (unsigned long)(md.offset >> 12));
#else
    uint8_t *px = mmap(NULL, cd.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, md.offset);
#endif
    if (px == MAP_FAILED) { perror("mmap"); return 1; }
    for (uint32_t y = 0; y < cd.height; y++) {
        uint32_t *row = (uint32_t *)(px + y * cd.pitch);
        for (uint32_t x = 0; x < cd.width; x++) {
            uint32_t band = y * 4 / cd.height;  // red, green, blue, gradient
            uint32_t c = band == 0 ? 0xffff0000 : band == 1 ? 0xff00ff00 : band == 2 ? 0xff0000ff
                       : 0xff000000 | ((x * 255 / cd.width) * 0x010101);
            row[x] = c;
        }
    }

    struct drm_mode_crtc sc = { .crtc_id = crtc_id, .fb_id = fb.fb_id, .set_connectors_ptr = U64P(&conn_id),
                                .count_connectors = 1, .mode = mode, .mode_valid = 1 };
    if (xioctl(DRM_IOCTL_MODE_SETCRTC, &sc, "SETCRTC") < 0) return 1;
    printf("SETCRTC ok\n");
    struct drm_mode_fb_dirty_cmd dirty = { .fb_id = fb.fb_id };
    xioctl(DRM_IOCTL_MODE_DIRTYFB, &dirty, "DIRTYFB (ok to fail)");
    struct drm_mode_crtc_page_flip pf = { .crtc_id = crtc_id, .fb_id = fb.fb_id };
    xioctl(DRM_IOCTL_MODE_PAGE_FLIP, &pf, "PAGE_FLIP (ok to fail)");
    sleep(hold);
    printf("done\n");
    return 0;
}
