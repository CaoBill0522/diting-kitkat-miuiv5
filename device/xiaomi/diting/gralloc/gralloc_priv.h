/*
 * Copyright (C) 2008 The Android Open Source Project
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

#ifndef GRALLOC_PRIV_H_
#define GRALLOC_PRIV_H_

#include <stdint.h>
#include <limits.h>
#include <sys/cdefs.h>
#include <hardware/gralloc.h>
#include <pthread.h>
#include <errno.h>
#include <unistd.h>

#include <cutils/native_handle.h>

#include <linux/fb.h>

/*****************************************************************************/

struct private_module_t;
struct private_handle_t;

struct private_module_t {
    gralloc_module_t base;

    private_handle_t* framebuffer;
    uint32_t flags;
    uint32_t numBuffers;
    uint32_t bufferMask;
    pthread_mutex_t lock;
    buffer_handle_t currentBuffer;
    int pmem_master;
    void* pmem_master_base;

    struct fb_var_screeninfo info;
    struct fb_fix_screeninfo finfo;
    float xdpi;
    float ydpi;
    float fps;

    /* diting: DRM/KMS state; the framebuffer is a set of dumb buffers
     * mapped back to back so the default "one big framebuffer" model works. */
    int drm_fd;
    uint32_t drm_crtc;
    uint32_t drm_connector;
    uint32_t drm_fb[4];
    uint32_t drm_handle[4];
    int drm_mode_set;
    unsigned char drm_mode[68];   /* struct drm_mode_modeinfo */
    /* scanout: the dumb buffers (write-combined); SurfaceFlinger draws into
     * cached shadow slices and post() copies a finished frame over */
    void* scanout[4];
    int scan_cur;                 /* buffer shown or about to be shown */
    int flip_pending;
};

/* diting: framebuffer slices are page aligned (pitch * yres is not). */
static inline size_t fbSliceSize(const struct private_module_t* m) {
    size_t x = (size_t)m->finfo.line_length * m->info.yres;
    return (x + (PAGE_SIZE - 1)) & ~(size_t)(PAGE_SIZE - 1);
}

/*****************************************************************************/

/* diting: the stock qti handle layout (qti_handle.h), so the Adreno driver
 * can be told about our buffers through the IQtiMapperExtensions emulation
 * in gpu/hidlstub.c. Buffers are dma-bufs from the qcom,system heap. */
#include "qti_handle.h"

struct private_handle_t : public native_handle {
    enum {
        PRIV_FLAGS_FRAMEBUFFER = QTI_PRIV_FLAGS_FRAMEBUFFER
    };

    int      fd;
    int      fd_metadata;
    int      magic;
    int      flags;
    int      width;
    int      height;
    int      unaligned_width;
    int      unaligned_height;
    int      format;
    int      buffer_type;
    unsigned int layer_count;
    uint64_t id;
    uint64_t usage;
    unsigned int size;
    unsigned int offset;
    unsigned int offset_metadata;
    uint64_t base;
    uint64_t base_metadata;
    uint64_t gpuaddr;

    static const int sNumInts = QTI_HANDLE_NUM_INTS;
    static const int sNumFds = QTI_HANDLE_NUM_FDS;
    static const int sMagic = QTI_HANDLE_MAGIC;

    private_handle_t(int fd, int size, int flags) :
        fd(fd), fd_metadata(fd >= 0 ? dup(fd) : -1), magic(sMagic), flags(flags),
        width(0), height(0), unaligned_width(0), unaligned_height(0),
        format(0), buffer_type(0), layer_count(1), id(0), usage(0),
        size(size), offset(0), offset_metadata(0), base(0), base_metadata(0),
        gpuaddr(0)
    {
        version = sizeof(native_handle);
        numInts = sNumInts;
        numFds = sNumFds;
    }
    ~private_handle_t() {
        magic = 0;
    }

    static int validate(const native_handle* h) {
        if (!qti_handle_get(h)) {
            ALOGE("invalid gralloc handle (at %p)", h);
            return -EINVAL;
        }
        return 0;
    }
};

typedef char private_handle_size_check[sizeof(private_handle_t) == sizeof(struct qti_handle) ? 1 : -1];

#endif /* GRALLOC_PRIV_H_ */
