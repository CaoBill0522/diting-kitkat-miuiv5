/*
 * diting: the gralloc buffer handle in the layout of the stock qti gralloc
 * (display HAL gr_priv_handle.h, Android 12), so the stock Adreno driver
 * and our IQtiMapperExtensions emulation (gpu/hidlstub.c) see the buffer the
 * way they expect. Shared by gralloc.diting (C++) and libhidlbase (C).
 *
 * Offsets (32-bit): native_handle header 0..11, fd 12, fd_metadata 16,
 * magic 20, ..., id 56, usage 64, size 72, offset 76, base 88; 112 bytes.
 */
#ifndef DITING_QTI_HANDLE_H
#define DITING_QTI_HANDLE_H

#include <stdint.h>

#define QTI_HANDLE_MAGIC     0x676d736d   /* 'gmsm' */
#define QTI_HANDLE_NUM_FDS   2
#define QTI_HANDLE_NUM_INTS  23           /* (112 - 12) / 4 - 2 */

/* private flags (qti gr_priv_handle.h values; the driver tests USES_ION) */
#define QTI_PRIV_FLAGS_FRAMEBUFFER   0x00000001
#define QTI_PRIV_FLAGS_USES_ION      0x00000008
#define QTI_PRIV_FLAGS_USES_ASHMEM   0x00000010
#define QTI_PRIV_FLAGS_CACHED        0x00000200

struct qti_handle {
    int version;            /* native_handle: sizeof(native_handle) == 12 */
    int numFds;
    int numInts;
    int fd;                 /* dma-buf (or the DRM fd for framebuffer slices) */
    int fd_metadata;        /* dup of fd: nothing here reads qti metadata */
    int magic;
    int flags;
    int width;              /* aligned (== stride in pixels) */
    int height;             /* aligned */
    int unaligned_width;
    int unaligned_height;
    int format;             /* HAL_PIXEL_FORMAT_* */
    int buffer_type;        /* 0: interleaved RGB */
    unsigned int layer_count;
    uint64_t id;
    uint64_t usage;
    unsigned int size;
    unsigned int offset;
    unsigned int offset_metadata;
    uint64_t base;          /* this process's mapping, 0 if not mapped */
    uint64_t base_metadata;
    uint64_t gpuaddr;
};

typedef char qti_handle_size_check[sizeof(struct qti_handle) == 112 ? 1 : -1];
typedef char qti_handle_id_check[__builtin_offsetof(struct qti_handle, id) == 56 ? 1 : -1];
typedef char qti_handle_base_check[__builtin_offsetof(struct qti_handle, base) == 88 ? 1 : -1];

static inline const struct qti_handle* qti_handle_get(const void* h)
{
    const struct qti_handle* q = (const struct qti_handle*) h;
    if (!q || q->version != 12 || q->numFds != QTI_HANDLE_NUM_FDS ||
            q->numInts != QTI_HANDLE_NUM_INTS || q->magic != QTI_HANDLE_MAGIC)
        return 0;
    return q;
}

#endif
