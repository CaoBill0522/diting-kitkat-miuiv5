#!/system/bin/sh
# Run KitKat (phase P2) in a private mount namespace on the running stock
# Android (the kernel has no PID namespaces).
# usage (as root on the phone):  sh kk-container.sh start|stop|log
ROOT=/data/local/kk/root
case "$1" in
start)
    # Hand the display to KitKat: stop the Android UI and the vendor composer.
    stop
    stop vendor.qti.hardware.display.composer
    sleep 1
    # KitKat init runs chrooted in a private mount namespace.
    nohup /data/local/kk/kkns $ROOT </dev/null >/data/local/kk/init.out 2>&1 &
    echo started
    ;;
stop)
    # Kill every process whose root is the KitKat chroot.
    for d in /proc/[0-9]*; do
        [ "$(readlink $d/root 2>/dev/null)" = "$ROOT" ] && kill -9 ${d#/proc/} 2>/dev/null
    done
    pkill -9 -f "kkns $ROOT"
    sleep 1
    start vendor.qti.hardware.display.composer
    start
    echo stopped
    ;;
log)
    dmesg | grep -E "init:|servicemanager|SurfaceFlinger|gralloc|BootAnimation|libEGL|binder" | tail -${2:-80}
    ;;
esac
