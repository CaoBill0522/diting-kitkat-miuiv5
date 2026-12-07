/*
 * gps.diting: a GPS HAL that has no receiver behind it yet.
 *
 * The GNSS engine of SM8475 lives in the modem (no modem/RIL in this port
 * yet). Without any GPS HAL, LocationManager has no "gps" provider at all and
 * apps that ask for it by name crash (MIUI's Compass: "provider doesn't
 * exist: gps" in onResume). This module makes the provider exist; it
 * accepts every request and never reports a fix.
 */
#include <errno.h>
#include <string.h>
#include <stdlib.h>
#include <hardware/gps.h>

#define LOG_TAG "gps.diting"
#include <cutils/log.h>

static GpsCallbacks* sCallbacks;

static int stub_init(GpsCallbacks* cb)
{
    sCallbacks = cb;
    if (cb && cb->set_capabilities_cb)
        cb->set_capabilities_cb(0);
    ALOGI("no GNSS receiver in this port: the gps provider never reports a fix");
    return 0;
}

static int stub_start(void) { return 0; }
static int stub_stop(void) { return 0; }
static void stub_cleanup(void) { sCallbacks = NULL; }
static int stub_inject_time(GpsUtcTime t, int64_t ref, int unc) { (void)t; (void)ref; (void)unc; return 0; }
static int stub_inject_location(double lat, double lon, float acc) { (void)lat; (void)lon; (void)acc; return 0; }
static void stub_delete_aiding_data(GpsAidingData f) { (void)f; }
static int stub_set_position_mode(GpsPositionMode m, GpsPositionRecurrence r, uint32_t interval,
        uint32_t acc, uint32_t ttff)
{
    (void)m; (void)r; (void)interval; (void)acc; (void)ttff;
    return 0;
}
static const void* stub_get_extension(const char* name) { (void)name; return NULL; }

static const GpsInterface sInterface = {
    .size = sizeof(GpsInterface),
    .init = stub_init,
    .start = stub_start,
    .stop = stub_stop,
    .cleanup = stub_cleanup,
    .inject_time = stub_inject_time,
    .inject_location = stub_inject_location,
    .delete_aiding_data = stub_delete_aiding_data,
    .set_position_mode = stub_set_position_mode,
    .get_extension = stub_get_extension,
};

static const GpsInterface* get_gps_interface(struct gps_device_t* dev)
{
    (void)dev;
    return &sInterface;
}

static int close_gps(struct hw_device_t* dev)
{
    free(dev);
    return 0;
}

static int open_gps(const struct hw_module_t* module, const char* name, struct hw_device_t** device)
{
    struct gps_device_t* dev;
    (void)name;
    dev = calloc(1, sizeof(*dev));
    if (!dev)
        return -ENOMEM;
    dev->common.tag = HARDWARE_DEVICE_TAG;
    dev->common.version = 0;
    dev->common.module = (struct hw_module_t*)module;
    dev->common.close = close_gps;
    dev->get_gps_interface = get_gps_interface;
    *device = &dev->common;
    return 0;
}

static struct hw_module_methods_t gps_module_methods = {
    .open = open_gps,
};

struct hw_module_t HAL_MODULE_INFO_SYM = {
    .tag = HARDWARE_MODULE_TAG,
    .module_api_version = 1,
    .hal_api_version = 0,
    .id = GPS_HARDWARE_MODULE_ID,
    .name = "diting GPS stub (no receiver)",
    .author = "diting port",
    .methods = &gps_module_methods,
};
