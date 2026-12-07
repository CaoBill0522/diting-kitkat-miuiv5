#!/bin/bash
# Build the static arm64 helpers in device/xiaomi/diting/shim with the NDK.
#   kkshim, kkpdmapper -> probe/   (staged by mkboot.sh as before)
#   kkdm, kkchroot, kklogd, libagmclient.so -> device/xiaomi/diting/stock/bin/
set -eu
HERE="$(cd "$(dirname "$0")/.." && pwd)"
NDK=~/Library/Android/sdk/ndk/28.2.13676358/toolchains/llvm/prebuilt/darwin-x86_64/bin
S=$HERE/device/xiaomi/diting/shim
B=$HERE/device/xiaomi/diting/stock/bin
mkdir -p $B
cc() { $NDK/aarch64-linux-android24-clang -O2 -static -s -Wall -Wno-unused-result "$@"; }
cc -o $HERE/probe/kkshim $S/kkshim.c
cc -o $HERE/probe/kkpdmapper $S/kkpdmapper.c
for t in kkdm kkchroot kklogd; do cc -o $B/$t $S/$t.c; done
# links against the stock libagm.so only for its NEEDED entry
$NDK/aarch64-linux-android31-clang -O2 -s -shared -fPIC -Wall \
    -Wl,-soname,libagmclient.so -o $B/libagmclient.so $S/agmclient_shim.c \
    -L$HERE/out/stocklibs -lagm
ls -la $B
# kkagmd: 64-bit, runs in the stock tree as /data/kk/kkagmd. Links the stock
# libagmmixer.so and a stand-in libtinyalsa.so (only for the NEEDED entry
# and symbol names; the stock tree's own copy is used at run time).
T=$(mktemp -d)
cat > $T/ta.c <<'EOC'
void pcm_open(void){} void pcm_is_ready(void){} void pcm_get_error(void){}
void pcm_close(void){} void pcm_start(void){} void pcm_stop(void){}
void pcm_write(void){} void pcm_read(void){} void mixer_open(void){} void mixer_close(void){}
void mixer_get_ctl_by_name(void){} void mixer_ctl_set_value(void){}
void mixer_ctl_set_array(void){} void mixer_ctl_set_enum_by_string(void){}
EOC
$NDK/aarch64-linux-android31-clang -shared -fPIC -Wl,-soname,libtinyalsa.so -o $T/libtinyalsa.so $T/ta.c
$NDK/aarch64-linux-android31-clang -O2 -s -Wall -Wno-unused-result -o $B/kkagmd $S/kkagmd.c \
    -L$T -L$HERE/out/stocklibs -lagmmixer -ltinyalsa -Wl,--allow-shlib-undefined
rm -rf $T
ls -la $B/kkagmd
# kkssc: SSC test tool (32-bit, runs on the KitKat side), not staged
$NDK/armv7a-linux-androideabi21-clang -O2 -static -s -Wall -o $HERE/probe/kkssc \
    $HERE/device/xiaomi/diting/sensors/kkssc.c $HERE/device/xiaomi/diting/sensors/ssc.c
# kkqmi: QMI over QRTR test tool (32-bit, KitKat side), not staged
$NDK/armv7a-linux-androideabi21-clang -O2 -static -s -Wall -o $HERE/probe/kkqmi \
    $HERE/device/xiaomi/diting/ril/kkqmi.c $HERE/device/xiaomi/diting/ril/qmi.c
