/*
 * libdmabufheap for KitKat: the C API (BufferAllocatorWrapper.h) that the
 * stock Adreno libgsl imports, on the kernel's DMA-BUF heaps. The real one
 * needs libbase/liblog from newer Android. No ION fallback (the GKI 5.10
 * kernel has none). KitKat's ueventd creates the heaps as /dev/<name>, not
 * /dev/dma_heap/<name>; both are tried.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define LOG_TAG "kkdmabufheap"
#include <cutils/log.h>

struct dma_heap_allocation_data {
    uint64_t len;
    uint32_t fd;
    uint32_t fd_flags;
    uint64_t heap_flags;
};
#define DMA_HEAP_IOCTL_ALLOC _IOWR('H', 0x0, struct dma_heap_allocation_data)
#define MAX_HEAPS 16

typedef struct BufferAllocator {
    struct { char name[64]; int fd; } heap[MAX_HEAPS];
    int n;
} BufferAllocator;

BufferAllocator* CreateDmabufHeapBufferAllocator(void)
{
    return (BufferAllocator*) calloc(1, sizeof(BufferAllocator));
}

void FreeDmabufHeapBufferAllocator(BufferAllocator* a)
{
    if (a == NULL) return;
    for (int i = 0; i < a->n; i++) close(a->heap[i].fd);
    free(a);
}

static int heap_fd(BufferAllocator* a, const char* name)
{
    for (int i = 0; i < a->n; i++)
        if (!strcmp(a->heap[i].name, name)) return a->heap[i].fd;
    char path[96];
    snprintf(path, sizeof(path), "/dev/%s", name);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        snprintf(path, sizeof(path), "/dev/dma_heap/%s", name);
        fd = open(path, O_RDONLY | O_CLOEXEC);
    }
    if (fd < 0) {
        ALOGE("no dma-buf heap %s: %s", name, strerror(errno));
        return -errno;
    }
    if (a->n < MAX_HEAPS) {
        strlcpy(a->heap[a->n].name, name, sizeof(a->heap[a->n].name));
        a->heap[a->n++].fd = fd;
    }
    return fd;
}

int DmabufHeapAlloc(BufferAllocator* a, const char* heap_name, size_t len,
                    unsigned int heap_flags, size_t legacy_align)
{
    (void) legacy_align;
    if (a == NULL || heap_name == NULL) return -EINVAL;
    int h = heap_fd(a, heap_name);
    if (h < 0) return h;
    struct dma_heap_allocation_data d;
    memset(&d, 0, sizeof(d));
    d.len = len;
    d.fd_flags = O_RDWR | O_CLOEXEC;
    d.heap_flags = heap_flags;
    if (ioctl(h, DMA_HEAP_IOCTL_ALLOC, &d) < 0) {
        int e = errno;
        ALOGE("alloc %zu from %s: %s", len, heap_name, strerror(e));
        return -e;
    }
    return (int) d.fd;
}

int DmabufHeapAllocSystem(BufferAllocator* a, bool cpu_access, size_t len,
                          unsigned int heap_flags, size_t legacy_align)
{
    return DmabufHeapAlloc(a, cpu_access ? "system" : "system-uncached", len, heap_flags,
                           legacy_align);
}

/* ION mapping only matters on kernels without DMA-BUF heaps */
int MapDmabufHeapNameToIonHeap(BufferAllocator* a, const char* heap_name,
                               const char* ion_heap_name, unsigned int ion_heap_flags,
                               unsigned int legacy_ion_heap_mask, unsigned int legacy_ion_heap_flags)
{
    (void) a; (void) heap_name; (void) ion_heap_name; (void) ion_heap_flags;
    (void) legacy_ion_heap_mask; (void) legacy_ion_heap_flags;
    return 0;
}

bool CheckIonSupport(void) { return false; }
