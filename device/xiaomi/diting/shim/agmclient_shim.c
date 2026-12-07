/*
 * Stand-in for the stock /vendor/lib64/libagmclient.so.
 *
 * The stock client forwards every agm_* call over HIDL to the AGMIPC service,
 * which in turn calls the same functions in libagm.so. Without hwservicemanager
 * we skip the IPC: this library depends on libagm.so, so the tinyalsa AGM
 * plugins resolve agm_* straight to libagm, and its constructor runs agm_init()
 * once, as the service would at start-up.
 *
 * Build (arm64, links against the stock libagm.so for the NEEDED entry):
 *   clang --target=aarch64-linux-android31 -shared -fPIC -Wl,-soname,libagmclient.so \
 *       -o libagmclient.so agmclient_shim.c -L<dir with libagm.so> -lagm
 */
#include <stdio.h>

extern int agm_init(void);

__attribute__((constructor)) static void kk_agm_start(void)
{
    int r = agm_init();
    FILE *f = fopen("/dev/kmsg", "w");
    if (f) {
        fprintf(f, "kkagm: agm_init in-process: %d\n", r);
        fclose(f);
    }
}
