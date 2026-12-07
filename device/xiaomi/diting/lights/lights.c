/*
 * lights.diting: the KitKat lights HAL for the Xiaomi 12T Pro.
 *
 * Only the LCD backlight: the AMOLED panel (L12, DSI command mode) takes
 * 1..4095 on /sys/class/backlight/panel0-backlight/brightness, where
 * 1..2047 is the normal range and 2048..4095 is high brightness mode
 * (mi,hbm-bl-max-level / mi,mdss-fac-brightness-max-level = 2047 in the
 * panel's device tree node). KitKat's 1..255 maps onto 1..2047 on a square
 * curve, so the low end of the slider stays usable (an OLED is very bright
 * at linear 10/255) and 255 is the panel's normal maximum.
 * init.diting.rc gives the node to system.
 */
#define LOG_TAG "lights.diting"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <cutils/log.h>
#include <hardware/lights.h>

#define BL_NODE "/sys/class/backlight/panel0-backlight/brightness"
#define BL_MAX  2047

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static int last = -1;

static int rgb_to_brightness(const struct light_state_t *state)
{
    int c = state->color & 0x00ffffff;
    return ((77 * ((c >> 16) & 0xff)) + (150 * ((c >> 8) & 0xff)) + (29 * (c & 0xff))) >> 8;
}

static int set_backlight(struct light_device_t *dev, const struct light_state_t *state)
{
    int v = rgb_to_brightness(state), level, err = 0;
    (void) dev;
    if (v <= 0)
        level = 0;
    else
        level = 1 + (v * v * (BL_MAX - 1) + 255 * 255 / 2) / (255 * 255);

    pthread_mutex_lock(&lock);
    if (level != last) {
        int fd = open(BL_NODE, O_WRONLY | O_CLOEXEC);
        if (fd < 0) {
            err = -errno;
            ALOGE("open %s: %s", BL_NODE, strerror(errno));
        } else {
            char buf[16];
            int n = snprintf(buf, sizeof buf, "%d\n", level);
            if (write(fd, buf, n) != n) {
                err = -errno;
                ALOGE("write %s: %s", BL_NODE, strerror(errno));
            } else {
                last = level;
            }
            close(fd);
        }
    }
    pthread_mutex_unlock(&lock);
    return err;
}

static int close_lights(struct light_device_t *dev)
{
    free(dev);
    return 0;
}

static int open_lights(const struct hw_module_t *module, const char *name,
                       struct hw_device_t **device)
{
    if (strcmp(name, LIGHT_ID_BACKLIGHT))
        return -EINVAL;     /* no notification/battery LED on this phone */

    struct light_device_t *dev = calloc(1, sizeof(*dev));
    if (!dev)
        return -ENOMEM;
    dev->common.tag = HARDWARE_DEVICE_TAG;
    dev->common.version = 0;
    dev->common.module = (struct hw_module_t *) module;
    dev->common.close = (int (*)(struct hw_device_t *)) close_lights;
    dev->set_light = set_backlight;
    *device = (struct hw_device_t *) dev;
    return 0;
}

static struct hw_module_methods_t lights_module_methods = {
    .open = open_lights,
};

struct hw_module_t HAL_MODULE_INFO_SYM = {
    .tag = HARDWARE_MODULE_TAG,
    .version_major = 1,
    .version_minor = 0,
    .id = LIGHTS_HARDWARE_MODULE_ID,
    .name = "diting lights (panel backlight)",
    .author = "kkditing",
    .methods = &lights_module_methods,
};
