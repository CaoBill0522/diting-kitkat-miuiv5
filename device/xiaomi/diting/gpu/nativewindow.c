/*
 * libnativewindow for KitKat: the ANativeWindow_* NDK calls the stock
 * eglSubDriverAndroid makes, on KitKat's ANativeWindow (the struct and its
 * function table are the same frozen NDK ABI).
 */
#include <errno.h>
#include <stdint.h>
#include <system/window.h>

void ANativeWindow_acquire(ANativeWindow* w) { w->common.incRef(&w->common); }
void ANativeWindow_release(ANativeWindow* w) { w->common.decRef(&w->common); }

int ANativeWindow_query(const ANativeWindow* w, int what, int* value)
{
    return w->query(w, what, value);
}

int32_t ANativeWindow_getFormat(ANativeWindow* w)
{
    int v;
    return w->query(w, NATIVE_WINDOW_FORMAT, &v) == 0 ? v : -EINVAL;
}

int ANativeWindow_dequeueBuffer(ANativeWindow* w, struct ANativeWindowBuffer** b, int* fence)
{
    return w->dequeueBuffer(w, b, fence);
}

int ANativeWindow_queueBuffer(ANativeWindow* w, struct ANativeWindowBuffer* b, int fence)
{
    return w->queueBuffer(w, b, fence);
}

int ANativeWindow_cancelBuffer(ANativeWindow* w, struct ANativeWindowBuffer* b, int fence)
{
    return w->cancelBuffer(w, b, fence);
}

int ANativeWindow_setBuffersDimensions(ANativeWindow* w, uint32_t width, uint32_t height)
{
    return native_window_set_buffers_dimensions(w, width, height);
}

int ANativeWindow_setBuffersFormat(ANativeWindow* w, int format)
{
    return native_window_set_buffers_format(w, format);
}

int ANativeWindow_setBuffersTransform(ANativeWindow* w, int transform)
{
    return native_window_set_buffers_transform(w, transform);
}

int ANativeWindow_setUsage(ANativeWindow* w, uint64_t usage)
{
    return native_window_set_usage(w, (int) usage);
}

int ANativeWindow_setSwapInterval(ANativeWindow* w, int interval)
{
    return w->setSwapInterval(w, interval);
}

/* KitKat's BufferQueue has no shared-buffer mode */
int ANativeWindow_setSharedBufferMode(ANativeWindow* w, int shared)
{
    (void) w;
    return shared ? -EINVAL : 0;
}
