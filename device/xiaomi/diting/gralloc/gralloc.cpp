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

#include <limits.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/ioctl.h>
#include <dlfcn.h>

#include <cutils/ashmem.h>
#include <cutils/log.h>
#include <cutils/atomic.h>

#include <hardware/hardware.h>
#include <hardware/gralloc.h>

#include "gralloc_priv.h"
#include "gr.h"

/*****************************************************************************/

struct gralloc_context_t {
    alloc_device_t  device;
    /* our private data here */
};

static int gralloc_alloc_buffer(alloc_device_t* dev,
        size_t size, int usage, buffer_handle_t* pHandle);

/*****************************************************************************/

int fb_device_open(const hw_module_t* module, const char* name,
        hw_device_t** device);

static int gralloc_device_open(const hw_module_t* module, const char* name,
        hw_device_t** device);

extern int gralloc_lock(gralloc_module_t const* module,
        buffer_handle_t handle, int usage,
        int l, int t, int w, int h,
        void** vaddr);

extern int gralloc_unlock(gralloc_module_t const* module, 
        buffer_handle_t handle);

extern int gralloc_register_buffer(gralloc_module_t const* module,
        buffer_handle_t handle);

extern int gralloc_unregister_buffer(gralloc_module_t const* module,
        buffer_handle_t handle);

/*****************************************************************************/

static struct hw_module_methods_t gralloc_module_methods = {
        open: gralloc_device_open
};

struct private_module_t HAL_MODULE_INFO_SYM = {
    base: {
        common: {
            tag: HARDWARE_MODULE_TAG,
            version_major: 1,
            version_minor: 0,
            id: GRALLOC_HARDWARE_MODULE_ID,
            name: "Graphics Memory Allocator Module",
            author: "The Android Open Source Project",
            methods: &gralloc_module_methods
        },
        registerBuffer: gralloc_register_buffer,
        unregisterBuffer: gralloc_unregister_buffer,
        lock: gralloc_lock,
        unlock: gralloc_unlock,
    },
    framebuffer: 0,
    flags: 0,
    numBuffers: 0,
    bufferMask: 0,
    lock: PTHREAD_MUTEX_INITIALIZER,
    currentBuffer: 0,
};

/*****************************************************************************/


/* diting: buffers are dma-bufs from the qcom,system heap (cached), which
 * kgsl imports, so the Adreno driver can render into them. KitKat's ueventd
 * puts the heaps at /dev/<name>. ashmem is the fallback (CPU only). */
struct kk_dma_heap_allocation_data {
    uint64_t len;
    uint32_t fd;
    uint32_t fd_flags;
    uint64_t heap_flags;
};
#define KK_DMA_HEAP_IOCTL_ALLOC _IOWR('H', 0x0, struct kk_dma_heap_allocation_data)

static pthread_once_t sInitOnce = PTHREAD_ONCE_INIT;
static int sHeapFd = -1;
typedef void (*adreno_align_fn)(int width, int height, int bpp, int tile_mode,
        int raster_mode, int padding_threshold, int* aligned_w, int* aligned_h);
static adreno_align_fn sAdrenoAlign;

static void gralloc_init_once()
{
    static const char* heaps[] = { "/dev/qcom,system", "/dev/system",
            "/dev/dma_heap/qcom,system", "/dev/dma_heap/system" };
    for (unsigned i = 0; i < sizeof(heaps) / sizeof(heaps[0]) && sHeapFd < 0; i++)
        sHeapFd = open(heaps[i], O_RDONLY | O_CLOEXEC);
    ALOGE_IF(sHeapFd < 0, "no dma-buf heap (%s), falling back to ashmem", strerror(errno));
    void* lib = dlopen("libadreno_utils.so", RTLD_NOW);
    if (lib)
        sAdrenoAlign = (adreno_align_fn) dlsym(lib, "compute_aligned_width_and_height");
    ALOGE_IF(!sAdrenoAlign, "no Adreno alignment helper: %s", dlerror());
}

/* the stock qti gralloc's AlignUnCompressedRGB for linear RGB buffers */
static void align_rgb(int w, int h, int bpp, int* aw, int* ah)
{
    *aw = (w + 63) & ~63;
    *ah = (h + 31) & ~31;
    if (sAdrenoAlign) {
        int x = 0, y = 0;
        sAdrenoAlign(w, h, bpp, 0 /* linear */, 0, 512, &x, &y);
        if (x >= w && y >= h) {
            *aw = x;
            *ah = y;
        }
    }
}

static int heap_alloc(size_t size)
{
    if (sHeapFd < 0)
        return -ENODEV;
    struct kk_dma_heap_allocation_data d;
    memset(&d, 0, sizeof(d));
    d.len = size;
    d.fd_flags = O_RDWR | O_CLOEXEC;
    if (ioctl(sHeapFd, KK_DMA_HEAP_IOCTL_ALLOC, &d) < 0)
        return -errno;
    return (int) d.fd;
}

static uint64_t next_buffer_id()
{
    static volatile int32_t counter;
    return ((uint64_t) getpid() << 32) | (uint32_t) android_atomic_inc(&counter);
}

static int gralloc_alloc_buffer(alloc_device_t* dev,
        size_t size, int usage, buffer_handle_t* pHandle)
{
    int err = 0;
    int flags = 0;
    size = roundUpToPageSize(size);

    pthread_once(&sInitOnce, gralloc_init_once);
    int fd = heap_alloc(size);
    if (fd >= 0) {
        flags |= QTI_PRIV_FLAGS_USES_ION | QTI_PRIV_FLAGS_CACHED;
    } else {
        flags |= QTI_PRIV_FLAGS_USES_ASHMEM;
        ALOGE("dma-buf heap allocation of %zu bytes failed (%s), using ashmem",
                size, strerror(-fd));
        fd = ashmem_create_region("gralloc-buffer", size);
        if (fd < 0) {
            ALOGE("couldn't create ashmem (%s)", strerror(errno));
            err = -errno;
        }
    }

    if (err == 0) {
        private_handle_t* hnd = new private_handle_t(fd, size, flags);
        hnd->usage = (uint32_t) usage;
        hnd->id = next_buffer_id();
        gralloc_module_t* module = reinterpret_cast<gralloc_module_t*>(
                dev->common.module);
        err = mapBuffer(module, hnd);
        if (err == 0) {
            *pHandle = hnd;
        } else {
            close(hnd->fd);
            close(hnd->fd_metadata);
            delete hnd;
        }
    }

    ALOGE_IF(err, "gralloc failed err=%s", strerror(-err));

    return err;
}

static int gralloc_alloc(alloc_device_t* dev,
        int w, int h, int format, int usage,
        buffer_handle_t* pHandle, int* pStride)
{
    if (!pHandle || !pStride)
        return -EINVAL;

    size_t size, stride;

    int align = 4;
    int bpp = 0;
    switch (format) {
        case HAL_PIXEL_FORMAT_RGBA_8888:
        case HAL_PIXEL_FORMAT_RGBX_8888:
        case HAL_PIXEL_FORMAT_BGRA_8888:
            bpp = 4;
            break;
        case HAL_PIXEL_FORMAT_RGB_888:
            bpp = 3;
            break;
        case HAL_PIXEL_FORMAT_RGB_565:
        case HAL_PIXEL_FORMAT_RAW_SENSOR:
            bpp = 2;
            break;
        default:
            return -EINVAL;
    }
    /* diting: every buffer, the framebuffer targets (HW_FB) included, is a
     * dma-buf laid out the way the Adreno driver wants it (its row and height
     * alignment), so SurfaceFlinger can compose with the GPU. fb_post copies
     * the finished frame into the DRM scanout buffers. */
    int aw, ah;
    pthread_once(&sInitOnce, gralloc_init_once);
    align_rgb(w, h, bpp, &aw, &ah);
    size_t bpr = aw * bpp;
    size = bpr * ah;
    stride = aw;
    (void) align;

    int err = gralloc_alloc_buffer(dev, size, usage, pHandle);

    if (err < 0) {
        return err;
    }

    private_handle_t* hnd = (private_handle_t*) *pHandle;
    hnd->width = stride;
    hnd->height = ah;
    hnd->unaligned_width = w;
    hnd->unaligned_height = h;
    hnd->format = format;
    hnd->usage = (uint32_t) usage;
    if (!hnd->id)
        hnd->id = next_buffer_id();
    *pStride = stride;
    return 0;
}

static int gralloc_free(alloc_device_t* dev,
        buffer_handle_t handle)
{
    if (private_handle_t::validate(handle) < 0)
        return -EINVAL;

    private_handle_t const* hnd = reinterpret_cast<private_handle_t const*>(handle);
    gralloc_module_t* module = reinterpret_cast<gralloc_module_t*>(dev->common.module);
    terminateBuffer(module, const_cast<private_handle_t*>(hnd));

    close(hnd->fd);
    if (hnd->fd_metadata >= 0)
        close(hnd->fd_metadata);
    delete hnd;
    return 0;
}

/*****************************************************************************/

static int gralloc_close(struct hw_device_t *dev)
{
    gralloc_context_t* ctx = reinterpret_cast<gralloc_context_t*>(dev);
    if (ctx) {
        /* TODO: keep a list of all buffer_handle_t created, and free them
         * all here.
         */
        free(ctx);
    }
    return 0;
}

int gralloc_device_open(const hw_module_t* module, const char* name,
        hw_device_t** device)
{
    int status = -EINVAL;
    if (!strcmp(name, GRALLOC_HARDWARE_GPU0)) {
        gralloc_context_t *dev;
        dev = (gralloc_context_t*)malloc(sizeof(*dev));

        /* initialize our state here */
        memset(dev, 0, sizeof(*dev));

        /* initialize the procs */
        dev->device.common.tag = HARDWARE_DEVICE_TAG;
        dev->device.common.version = 0;
        dev->device.common.module = const_cast<hw_module_t*>(module);
        dev->device.common.close = gralloc_close;

        dev->device.alloc   = gralloc_alloc;
        dev->device.free    = gralloc_free;

        *device = &dev->device.common;
        status = 0;
    } else {
        status = fb_device_open(module, name, device);
    }
    return status;
}
