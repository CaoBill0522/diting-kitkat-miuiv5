/*
 * libkknetd: LD_PRELOAD for the stock netmgrd in the stock tree (kkdata.sh).
 *
 * netmgrd's main thread starts with NetmgrNetdClientInit() (libnetmgr_utils),
 * which waits for Android's netd HIDL HAL (android.system.net.netd@1.1) to be
 * registered. KitKat has no such HAL, so the wait never ends: the rest of
 * netmgrd's init (netmgr_sscm3_register among it) never runs, while its worker
 * threads already handle the modem's events, and the first data call that comes
 * up aborts netmgrd ("netmgr_sscm3.c, 178: assertion (a) failed").
 *
 * netmgrd only uses the client's C API, for OEM networks (iWLAN reverse links)
 * and IP forwarding (tethering), neither of which KitKat uses: these stubs
 * take its place, so init goes on at once and no HIDL lookup is made.
 *
 * Build: aarch64-linux-android31-clang -shared -fPIC -O2 -o libkknetd.so kknetd.c
 */
#include <stdint.h>

void NetmgrNetdClientInit(void) {}
int NetmgrNetdClientRegisterNetwork(void) { return 0; }
int NetmgrNetdClientUnregisterNetwork(uint64_t handle) { (void)handle; return 0; }
uint64_t NetmgrNetdClientGetNetworkHandle(const char *name) { (void)name; return 0; }
int NetmgrNetdClientAddInterfaceToOemNetwork() { return 0; }
int NetmgrNetdClientRemoveInterfaceFromOemNetwork() { return 0; }
int NetmgrNetdClientAddRouteToOemNetwork() { return 0; }
int NetmgrNetdClientRemoveRouteFromOemNetwork() { return 0; }
int NetmgrNetdClientSetForwardingBetweenInterfaces() { return 0; }
int NetmgrNetdClientSetIpForwardEnable() { return 0; }
