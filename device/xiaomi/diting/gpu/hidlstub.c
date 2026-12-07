/*
 * The HIDL side the stock eglSubDriverAndroid needs, for KitKat, which has
 * no HIDL. Built as libhidlbase.so; written in C with the C++ names as asm
 * labels.
 *
 * The driver learns everything about a window buffer (fd, size, stride,
 * format, ...) from vendor.qti IQtiMapperExtensions, which it gets from
 * IMapper@4.0::getService("default") -> IQtiMapper@4.0::castFrom ->
 * getMapperExtensions(). There is no mapper service here, so this file
 * provides one in-process object for each interface: a C struct laid out
 * like the C++ object (vptr, then the virtual base RefBase, built by KitKat's
 * own RefBase constructor so sp<> refcounting works) and a vtable with the
 * slots of the stock interface libraries (vendor/lib
 * vendor.qti.hardware.display.mapper@4.0.so, mapperextensions@1.1.so). The
 * extension methods read our gralloc handle (gralloc/qti_handle.h).
 *
 * ARM EABI / libc++ details used:
 * - constructors and destructors return `this`; a class-type return value
 *   (sp<>, Return<>) goes through a hidden pointer in r0, `this` is then r1.
 * - Return<void> (details::return_status) is 24 bytes, all zero = OK;
 *   Return<sp<T>> has the pointer at +24, Return<Error>/Return<bool> the value
 *   at +24.
 * - HIDL callbacks are std::function, passed by pointer: __f_ at +16 points
 *   to the callable, whose vtable slot 6 is operator()(Args&&...), so every
 *   argument goes by address.
 */
#include <dlfcn.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <android/log.h>

#include "qti_handle.h"

#define CXX(name) __asm__(name)
#define TAG "kkmapper"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)

/* hidl_string: { hidl_pointer<const char> (8), uint32_t size, bool owns } */
struct hidl_string { const char* buf; uint32_t pad; uint32_t size; uint8_t owns; };
/* hidl_handle: { hidl_pointer<const native_handle_t> (8), bool owns } */
struct hidl_handle { const void* h; uint32_t pad; uint8_t owns; };
/* hidl_vec<T>: { hidl_pointer<T> (8), uint32_t size, bool owns } */
struct hidl_vec { const void* p; uint32_t pad; uint32_t size; uint8_t owns; };

void* hidl_string_ctor_cstr(struct hidl_string* s, const char* c) CXX("_ZN7android8hardware11hidl_stringC1EPKc");
void* hidl_string_ctor_cstr(struct hidl_string* s, const char* c)
{
    s->buf = c ? c : "";
    s->pad = 0;
    s->size = strlen(s->buf);
    s->owns = 0;
    return s;
}

/* from a libc++ std::string (32-bit: short form flag in the low bit of byte 0) */
void* hidl_string_ctor_std(struct hidl_string* s, const unsigned char* str) CXX("_ZN7android8hardware11hidl_stringC1ERKNSt3__112basic_stringIcNS2_11char_traitsIcEENS2_9allocatorIcEEEE");
void* hidl_string_ctor_std(struct hidl_string* s, const unsigned char* str)
{
    const char* data;
    uint32_t size;
    if (str[0] & 1) {
        size = *(const uint32_t*) (str + 4);
        data = *(const char* const*) (str + 8);
    } else {
        size = str[0] >> 1;
        data = (const char*) str + 1;
    }
    char* copy = malloc(size + 1);
    if (copy) { memcpy(copy, data, size); copy[size] = 0; }
    s->buf = copy ? copy : "";
    s->pad = 0;
    s->size = copy ? size : 0;
    s->owns = copy != NULL;
    return s;
}

void* hidl_string_dtor(struct hidl_string* s) CXX("_ZN7android8hardware11hidl_stringD1Ev");
void* hidl_string_dtor(struct hidl_string* s)
{
    if (s->owns) free((void*) s->buf);
    s->owns = 0;
    return s;
}

void* hidl_handle_ctor(struct hidl_handle* h) CXX("_ZN7android8hardware11hidl_handleC1Ev");
void* hidl_handle_ctor(struct hidl_handle* h)
{
    memset(h, 0, sizeof(*h));
    return h;
}
void* hidl_handle_copy(struct hidl_handle* h, const struct hidl_handle* o) CXX("_ZN7android8hardware11hidl_handleC1ERKS1_");
void* hidl_handle_copy(struct hidl_handle* h, const struct hidl_handle* o)
{
    h->h = o->h;          /* not owned: nothing here creates handles */
    h->pad = 0;
    h->owns = 0;
    return h;
}
void* hidl_handle_dtor(struct hidl_handle* h) CXX("_ZN7android8hardware11hidl_handleD1Ev");
void* hidl_handle_dtor(struct hidl_handle* h) { return h; }

void* return_status_dtor(void* r) CXX("_ZN7android8hardware7details13return_statusD2Ev");
void* return_status_dtor(void* r) { return r; }
void return_status_retrieved(const void* r) CXX("_ZNK7android8hardware7details13return_status16onValueRetrievalEv");
void return_status_retrieved(const void* r) { (void) r; }

void sp_report_race(void) CXX("_ZN7android14sp_report_raceEv");
void sp_report_race(void) { abort(); }

/* ---- KitKat libutils RefBase ---- */
void refbase_ctor(void* self) CXX("_ZN7android7RefBaseC2Ev");
void refbase_inc_strong(const void* self, const void* id) CXX("_ZNK7android7RefBase9incStrongEPKv");

/* ---- calling a std::function callback ---- */
typedef void (*cb_fn2)(void*, void*, void*);
typedef void (*cb_fn3)(void*, void*, void*, void*);
typedef void (*cb_fn4)(void*, void*, void*, void*, void*);
static void* cb_target(const void* function) { return *(void* const*) ((const char*) function + 16); }
static void* cb_op(void* f) { return (*(void***) f)[6]; }
static void cb2(const void* function, void* a, void* b)
{
    void* f = cb_target(function);
    if (f) ((cb_fn2) cb_op(f))(f, a, b);
}
static void cb3(const void* function, void* a, void* b, void* c)
{
    void* f = cb_target(function);
    if (f) ((cb_fn3) cb_op(f))(f, a, b, c);
}
static void cb4(const void* function, void* a, void* b, void* c, void* d)
{
    void* f = cb_target(function);
    if (f) ((cb_fn4) cb_op(f))(f, a, b, c, d);
}

/* mapper Error values (2.0 .. 4.0 and the qti extensions agree) */
enum { ERR_NONE = 0, ERR_BAD_BUFFER = 2, ERR_BAD_VALUE = 3, ERR_UNSUPPORTED = 7 };

#define RET_VOID(ret)        memset((ret), 0, 24)
#define RET_VALUE(ret, v)    do { memset((ret), 0, 24); *(int32_t*) ((char*) (ret) + 24) = (v); } while (0)

/* ---- the objects ---- */
struct fake_obj {
    const void* const* vptr;
    void* refbase[2];        /* virtual base android::RefBase: vptr, mRefs */
};
#define REFBASE_OFFSET 4

static struct fake_obj sMapper, sExt;

/* the driver calls methods it might not need; say which, a few times each */
static void note(const char* what)
{
    static int count;
    if (count++ < 200) LOGI("%s", what);
}

/* ---- slots every interface shares (android.hidl.base@1.0::IBase) ---- */
static int base_isRemote(const void* self) { (void) self; return 0; }
static void base_void_unsupported(void* ret) { note("IBase method"); RET_VOID(ret); }
static void base_bool(void* ret) { note("IBase linkToDeath/unlinkToDeath"); RET_VALUE(ret, 0); }
static void* base_dtor(void* self) { return self; }

/* ---- IQtiMapperExtensions@1.1 ---- */
static const struct qti_handle* H(const void* buf, const char* fn)
{
    const struct qti_handle* h = qti_handle_get(buf);
    if (!h) LOGI("%s: not a gralloc.diting handle (%p)", fn, buf);
    return h;
}
#define EXT_INT_GETTER(name, expr) \
    static void ext_##name(void* ret, void* self, const void* buf, const void* cb) \
    { \
        const struct qti_handle* h = H(buf, #name); \
        int32_t err = h ? ERR_NONE : ERR_BAD_BUFFER, v = h ? (int32_t) (expr) : 0; \
        (void) self; \
        cb2(cb, &err, &v); \
        RET_VOID(ret); \
    }
#define EXT_U64_GETTER(name, expr) \
    static void ext_##name(void* ret, void* self, const void* buf, const void* cb) \
    { \
        const struct qti_handle* h = H(buf, #name); \
        int32_t err = h ? ERR_NONE : ERR_BAD_BUFFER; \
        uint64_t v = h ? (uint64_t) (expr) : 0; \
        (void) self; \
        cb2(cb, &err, &v); \
        RET_VOID(ret); \
    }
#define EXT_BOOL_FALSE(name) \
    static void ext_##name(void* ret, void* self, const void* buf, const void* cb) \
    { \
        int32_t err = qti_handle_get(buf) ? ERR_NONE : ERR_BAD_BUFFER; \
        uint8_t v = 0; \
        (void) self; \
        cb2(cb, &err, &v); \
        RET_VOID(ret); \
    }

EXT_BOOL_FALSE(getMapSecureBufferFlag)
EXT_BOOL_FALSE(getInterlacedFlag)
EXT_INT_GETTER(getColorSpace, 0)              /* ITU_R_601 */
EXT_INT_GETTER(getFd, h->fd)
EXT_INT_GETTER(getWidth, h->width)
EXT_INT_GETTER(getHeight, h->height)
EXT_U64_GETTER(getOffset, h->offset)
EXT_U64_GETTER(getSize, h->size)
EXT_INT_GETTER(getUnalignedWidth, h->unaligned_width)
EXT_INT_GETTER(getUnalignedHeight, h->unaligned_height)
EXT_U64_GETTER(getLayerCount, h->layer_count ? h->layer_count : 1)
EXT_U64_GETTER(getId, h->id)
EXT_U64_GETTER(getUsageFlags, h->usage)
EXT_INT_GETTER(getFormat, h->format)
EXT_INT_GETTER(getPrivateFlags, h->flags)

static void ext_getCustomDimensions(void* ret, void* self, const void* buf, const void* cb)
{
    const struct qti_handle* h = H(buf, "getCustomDimensions");
    int32_t err = h ? ERR_NONE : ERR_BAD_BUFFER;
    int32_t stride = h ? h->width : 0, height = h ? h->height : 0;
    (void) self;
    cb3(cb, &err, &stride, &height);
    RET_VOID(ret);
}

static void ext_getRgbDataAddress(void* ret, void* self, const void* buf, const void* cb)
{
    const struct qti_handle* h = H(buf, "getRgbDataAddress");
    int32_t err = h && h->base ? ERR_NONE : ERR_BAD_BUFFER;
    void* addr = h ? (void*) (uintptr_t) h->base : NULL;
    (void) self;
    cb2(cb, &err, &addr);
    RET_VOID(ret);
}

/* the stock gralloc's AlignUnCompressedRGB (libadreno_utils) */
typedef void (*adreno_align_fn)(int, int, int, int, int, int, int*, int*);
static void align_rgb(int w, int h, int bpp, int* aw, int* ah)
{
    static adreno_align_fn fn;
    static int tried;
    if (!tried) {
        void* lib = dlopen("libadreno_utils.so", RTLD_NOW);
        fn = lib ? (adreno_align_fn) dlsym(lib, "compute_aligned_width_and_height") : NULL;
        tried = 1;
    }
    *aw = (w + 63) & ~63;
    *ah = (h + 31) & ~31;
    if (fn) {
        int x = 0, y = 0;
        fn(w, h, bpp, 0, 0, 512, &x, &y);
        if (x >= w && y >= h) { *aw = x; *ah = y; }
    }
}

static int format_bpp(int format)
{
    switch (format) {
    case 1: case 2: case 5: return 4;   /* RGBA, RGBX, BGRA 8888 */
    case 3: return 3;                   /* RGB 888 */
    case 4: return 2;                   /* RGB 565 */
    case 0x16: return 8;                /* RGBA_FP16 */
    case 0x2b: return 4;                /* RGBA_1010102 */
    default: return 0;
    }
}

static void ext_calculateBufferAttributes(void* ret, void* self, int32_t w, int32_t h,
        int32_t format, uint64_t usage, const void* cb)
{
    int bpp = format_bpp(format);
    int32_t err = bpp ? ERR_NONE : ERR_UNSUPPORTED;
    int32_t aw = w, ah = h;
    uint8_t ubwc = 0;
    (void) self; (void) usage;
    if (bpp) align_rgb(w, h, bpp, &aw, &ah);
    cb4(cb, &err, &aw, &ah, &ubwc);
    RET_VOID(ret);
}

static void ext_getYuvPlaneInfo(void* ret, void* self, const void* buf, const void* cb)
{
    int32_t err = ERR_UNSUPPORTED;
    struct hidl_vec v = { 0 };
    (void) self; (void) buf;
    note("ext getYuvPlaneInfo");
    cb2(cb, &err, &v);
    RET_VOID(ret);
}

static void ext_setSingleBufferMode(void* ret, void* self, const void* buf, int enable)
{
    (void) self; (void) buf; (void) enable;
    note("ext setSingleBufferMode");
    RET_VALUE(ret, ERR_UNSUPPORTED);
}

static void ext_getCustomFormatFlags(void* ret, void* self, int32_t format, uint64_t usage,
        const void* cb)
{
    int32_t err = ERR_NONE, fmt = format;
    uint64_t flags = 0;
    (void) self; (void) usage;
    cb3(cb, &err, &fmt, &flags);
    RET_VOID(ret);
}

static void ext_getSurfaceMetadata(void* ret, void* self, const void* buf, const void* cb)
{
    int32_t err = ERR_UNSUPPORTED;
    void* p = NULL;
    (void) self; (void) buf;
    note("ext getSurfaceMetadata");
    cb2(cb, &err, &p);
    RET_VOID(ret);
}

/* mapperextensions@1.0 PlaneLayout, 36 bytes */
struct plane_layout {
    uint32_t component;         /* PlaneComponent bits */
    uint32_t h_subsampling;
    uint32_t v_subsampling;
    uint32_t offset;
    int32_t pixel_increment;
    int32_t stride;
    int32_t stride_bytes;
    int32_t scanlines;
    uint32_t size;
};
#define PLANE_R (1u << 10)
#define PLANE_G (1u << 11)
#define PLANE_B (1u << 12)
#define PLANE_A (1u << 20)

static int format_has_alpha(int format)
{
    return format == 1 || format == 5 || format == 0x16 || format == 0x2b;
}

/* the stock gralloc's GetRGBPlaneInfo for linear RGB: one plane */
static void ext_getFormatLayout(void* ret, void* self, int32_t format, uint64_t usage,
        int32_t flags, int32_t w, int32_t h, const void* cb)
{
    int bpp = format_bpp(format);
    int32_t err = bpp ? ERR_NONE : ERR_UNSUPPORTED;
    uint64_t size = 0;
    struct plane_layout pl;
    struct hidl_vec v = { 0 };
    (void) self; (void) usage; (void) flags;
    memset(&pl, 0, sizeof(pl));
    if (bpp) {
        int aw, ah;
        align_rgb(w, h, bpp, &aw, &ah);
        pl.component = PLANE_R | PLANE_G | PLANE_B | (format_has_alpha(format) ? PLANE_A : 0);
        pl.pixel_increment = bpp;
        pl.stride = aw;
        pl.stride_bytes = aw * bpp;
        pl.scanlines = ah;
        pl.size = (uint32_t) aw * ah * bpp;
        size = pl.size;
        v.p = &pl;
        v.size = 1;
    } else {
        LOGI("getFormatLayout: format %d unsupported", format);
    }
    cb3(cb, &err, &size, &v);
    RET_VOID(ret);
}

static void ext_getSurfaceMetadata_V1(void* ret, void* self, const void* buf, void* metadata)
{
    /* no qti surface metadata here: the driver asks for every new buffer and
     * does without it, so not worth a note */
    (void) self; (void) buf; (void) metadata;
    RET_VALUE(ret, ERR_UNSUPPORTED);
}

#define IBASE_SLOTS \
    (const void*) base_isRemote,          /* 0x00 isRemote */ \
    (const void*) base_void_unsupported,  /* 0x04 interfaceChain */ \
    (const void*) base_void_unsupported,  /* 0x08 debug */ \
    (const void*) base_void_unsupported,  /* 0x0c interfaceDescriptor */ \
    (const void*) base_void_unsupported,  /* 0x10 getHashChain */ \
    (const void*) base_void_unsupported,  /* 0x14 setHALInstrumentation */ \
    (const void*) base_bool,              /* 0x18 linkToDeath */ \
    (const void*) base_void_unsupported,  /* 0x1c ping */ \
    (const void*) base_void_unsupported,  /* 0x20 getDebugInfo */ \
    (const void*) base_void_unsupported,  /* 0x24 notifySyspropsChanged */ \
    (const void*) base_bool,              /* 0x28 unlinkToDeath */ \
    (const void*) base_dtor,              /* 0x2c ~ (complete) */ \
    (const void*) base_dtor               /* 0x30 ~ (deleting) */

/* [-3] virtual base offset, [-2] offset to top, [-1] RTTI, then the slots */
static const void* const sExtVtbl[] = {
    (const void*) REFBASE_OFFSET, 0, 0,
    IBASE_SLOTS,
    (const void*) ext_getMapSecureBufferFlag,     /* 0x34 */
    (const void*) ext_getInterlacedFlag,          /* 0x38 */
    (const void*) ext_getCustomDimensions,        /* 0x3c */
    (const void*) ext_getRgbDataAddress,          /* 0x40 */
    (const void*) ext_calculateBufferAttributes,  /* 0x44 */
    (const void*) ext_getColorSpace,              /* 0x48 */
    (const void*) ext_getYuvPlaneInfo,            /* 0x4c */
    (const void*) ext_setSingleBufferMode,        /* 0x50 */
    (const void*) ext_getCustomFormatFlags,       /* 0x54 */
    (const void*) ext_getFd,                      /* 0x58 */
    (const void*) ext_getWidth,                   /* 0x5c */
    (const void*) ext_getHeight,                  /* 0x60 */
    (const void*) ext_getOffset,                  /* 0x64 */
    (const void*) ext_getSize,                    /* 0x68 */
    (const void*) ext_getUnalignedWidth,          /* 0x6c */
    (const void*) ext_getUnalignedHeight,         /* 0x70 */
    (const void*) ext_getLayerCount,              /* 0x74 */
    (const void*) ext_getId,                      /* 0x78 */
    (const void*) ext_getUsageFlags,              /* 0x7c */
    (const void*) ext_getFormat,                  /* 0x80 */
    (const void*) ext_getPrivateFlags,            /* 0x84 */
    (const void*) ext_getSurfaceMetadata,         /* 0x88 */
    (const void*) ext_getFormatLayout,            /* 0x8c */
    (const void*) ext_getSurfaceMetadata_V1,      /* 0x90 */
};

/* ---- IQtiMapper@4.0 (IMapper@4.0 + getMapperExtensions) ---- */
struct kk_dma_buf_sync { uint64_t flags; };
#define KK_DMA_BUF_IOCTL_SYNC _IOW('b', 0, struct kk_dma_buf_sync)

static void map_unsupported(void* ret)
{
    note("IMapper method (unsupported)");
    RET_VOID(ret);
}

static void map_importBuffer(void* ret, void* self, const struct hidl_handle* raw, const void* cb)
{
    /* KitKat's GraphicBufferMapper already registered (mapped) the handle */
    int32_t err = qti_handle_get(raw->h) ? ERR_NONE : ERR_BAD_BUFFER;
    void* buffer = err == ERR_NONE ? (void*) raw->h : NULL;
    (void) self;
    cb2(cb, &err, &buffer);
    RET_VOID(ret);
}

static void map_freeBuffer(void* ret, void* self, void* buffer)
{
    (void) self; (void) buffer;
    RET_VALUE(ret, ERR_NONE);
}

static void map_lock(void* ret, void* self, const void* buf, uint64_t usage,
        const void* rect, const struct hidl_handle* fence, const void* cb)
{
    const struct qti_handle* h = H(buf, "lock");
    int32_t err = h && h->base ? ERR_NONE : ERR_BAD_BUFFER;
    void* data = err == ERR_NONE ? (void*) (uintptr_t) h->base : NULL;
    (void) self; (void) usage; (void) rect; (void) fence;
    if (h && (h->flags & QTI_PRIV_FLAGS_CACHED)) {
        struct kk_dma_buf_sync s = { 0 /* START */ | 3 /* RW */ };
        ioctl(h->fd, KK_DMA_BUF_IOCTL_SYNC, &s);
    }
    cb2(cb, &err, &data);
    RET_VOID(ret);
}

static void map_unlock(void* ret, void* self, const void* buf, const void* cb)
{
    const struct qti_handle* h = H(buf, "unlock");
    int32_t err = h ? ERR_NONE : ERR_BAD_BUFFER;
    struct hidl_handle fence = { 0 };
    (void) self;
    if (h && (h->flags & QTI_PRIV_FLAGS_CACHED)) {
        struct kk_dma_buf_sync s = { 4 /* END */ | 3 /* RW */ };
        ioctl(h->fd, KK_DMA_BUF_IOCTL_SYNC, &s);
    }
    cb2(cb, &err, &fence);
    RET_VOID(ret);
}

static void map_get(void* ret, void* self, const void* buf, const void* type, const void* cb)
{
    int32_t err = ERR_UNSUPPORTED;
    struct hidl_vec v = { 0 };
    (void) self; (void) buf;
    /* MetadataType { hidl_string name; int64_t value; } */
    LOGI("IMapper::get(%s, %lld): unsupported",
         ((const struct hidl_string*) type)->buf,
         (long long) *(const int64_t*) ((const char*) type + 16));
    cb2(cb, &err, &v);
    RET_VOID(ret);
}

static void map_getMapperExtensions(void* ret, void* self, const void* cb)
{
    int32_t err = ERR_NONE;
    void* ext = &sExt;
    (void) self;
    cb2(cb, &err, &ext);     /* the callback copies the sp<> (incStrong) */
    RET_VOID(ret);
}

static const void* const sMapperVtbl[] = {
    (const void*) REFBASE_OFFSET, 0, 0,
    IBASE_SLOTS,
    (const void*) map_unsupported,          /* 0x34 createDescriptor */
    (const void*) map_importBuffer,         /* 0x38 importBuffer */
    (const void*) map_freeBuffer,           /* 0x3c freeBuffer */
    (const void*) map_unsupported,          /* 0x40 validateBufferSize (Return<Error>) */
    (const void*) map_unsupported,          /* 0x44 getTransportSize */
    (const void*) map_lock,                 /* 0x48 lock */
    (const void*) map_unlock,               /* 0x4c unlock */
    (const void*) map_unsupported,          /* 0x50 flushLockedBuffer */
    (const void*) map_unsupported,          /* 0x54 rereadLockedBuffer (Return<Error>) */
    (const void*) map_unsupported,          /* 0x58 isSupported */
    (const void*) map_get,                  /* 0x5c get */
    (const void*) map_unsupported,          /* 0x60 set (Return<Error>) */
    (const void*) map_unsupported,          /* 0x64 getFromBufferDescriptorInfo */
    (const void*) map_unsupported,          /* 0x68 listSupportedMetadataTypes */
    (const void*) map_unsupported,          /* 0x6c dumpBuffer */
    (const void*) map_unsupported,          /* 0x70 dumpBuffers */
    (const void*) map_unsupported,          /* 0x74 getReservedRegion */
    (const void*) map_getMapperExtensions,  /* 0x78 getMapperExtensions */
};

static void init_obj(struct fake_obj* o, const void* const* vtbl)
{
    o->vptr = vtbl + 3;
    refbase_ctor(o->refbase);
    refbase_inc_strong(o->refbase, o);   /* ours, never dropped: never deleted */
}

static void __attribute__((constructor)) init_objects(void)
{
    init_obj(&sMapper, sMapperVtbl);
    init_obj(&sExt, sExtVtbl);
}

/* sp<T> result in *ret: a new strong reference */
static void give(void** ret, struct fake_obj* o)
{
    refbase_inc_strong(o->refbase, ret);
    *ret = o;
}

/* IMapper@4.0::getService(name, getStub): our mapper; 2.0/3.0: none */
void mapper4_get(void** ret, const void* name, int stub) CXX("_ZN7android8hardware8graphics6mapper4V4_07IMapper10getServiceERKNSt3__112basic_stringIcNS5_11char_traitsIcEENS5_9allocatorIcEEEEb");
void mapper4_get(void** ret, const void* name, int stub) { (void) name; (void) stub; give(ret, &sMapper); }

#define NULL_SP(fn, name) \
    void fn(void** ret) CXX(name); \
    void fn(void** ret) { *ret = NULL; }
NULL_SP(mapper2_get, "_ZN7android8hardware8graphics6mapper4V2_07IMapper10getServiceERKNSt3__112basic_stringIcNS5_11char_traitsIcEENS5_9allocatorIcEEEEb")
NULL_SP(mapper3_get, "_ZN7android8hardware8graphics6mapper4V3_07IMapper10getServiceERKNSt3__112basic_stringIcNS5_11char_traitsIcEENS5_9allocatorIcEEEEb")

/* castFrom(const sp<Parent>&, bool) returns Return<sp<T>> (pointer at +24) */
static void cast_result(void* ret, struct fake_obj* o)
{
    RET_VOID(ret);
    if (o) give((void**) ((char*) ret + 24), o);
    else *(void**) ((char*) ret + 24) = NULL;
}
#define CAST(fn, name, expect) \
    void fn(void* ret, void* const* parent, int emitError) CXX(name); \
    void fn(void* ret, void* const* parent, int emitError) \
    { \
        (void) emitError; \
        cast_result(ret, *parent == (void*) (expect) ? (expect) : NULL); \
    }
CAST(qti4_cast, "_ZN6vendor3qti8hardware7display6mapper4V4_010IQtiMapper8castFromERKN7android2spINS6_8hardware8graphics6mapper4V4_07IMapperEEEb", &sMapper)
CAST(qti_ext_cast, "_ZN6vendor3qti8hardware7display16mapperextensions4V1_120IQtiMapperExtensions8castFromERKN7android2spINS3_4V1_020IQtiMapperExtensionsEEEb", &sExt)
CAST(qti2_cast, "_ZN6vendor3qti8hardware7display6mapper4V2_010IQtiMapper8castFromERKN7android2spINS6_8hardware8graphics6mapper4V2_07IMapperEEEb", (struct fake_obj*) NULL)
CAST(qti3_cast, "_ZN6vendor3qti8hardware7display6mapper4V3_010IQtiMapper8castFromERKN7android2spINS6_8hardware8graphics6mapper4V3_07IMapperEEEb", (struct fake_obj*) NULL)
