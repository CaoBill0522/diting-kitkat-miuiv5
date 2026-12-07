#!/system/bin/sh
# One unattended P2 run: start the KitKat container, keep it up for $1 seconds
# (default 25), save logs to /data/local/kk/last-run/, then restore Android.
# Runs detached so a USB re-enumeration (adb drop) does not matter.
T=${1:-25}
OUT=/data/local/kk/last-run
rm -rf $OUT; mkdir -p $OUT
echo 1 > /proc/sys/debug/exception-trace
dmesg -c > /dev/null
sh /data/local/kk/kk-container.sh start > $OUT/start.txt 2>&1
# Nothing in KitKat drives the OLED backlight yet: turn it on once KitKat's
# SurfaceFlinger has set the mode.
BL=/sys/class/backlight/panel0-backlight
sleep 4
echo 0 > $BL/bl_power
echo 2048 > $BL/brightness
echo "backlight: power=$(cat $BL/bl_power) brightness=$(cat $BL/brightness) actual=$(cat $BL/actual_brightness)" > $OUT/backlight.txt
sleep $((T / 2))
# What the display controller is scanning out right now.
# Grab what SurfaceFlinger put in its framebuffers and the bootanimation
# window buffers, straight from process memory.
for name in surfaceflinger bootanimation; do
    pid=$(grep -l "/system/bin/$name" /proc/[0-9]*/cmdline 2>/dev/null | head -1 | cut -d/ -f3)
    [ -n "$pid" ] || continue
    cp /proc/$pid/maps $OUT/maps-$name.txt
    /data/local/kk/memgrab $pid $OUT/$name >> $OUT/dumps.txt 2>&1
done
mountpoint -q /sys/kernel/debug || mount -t debugfs debugfs /sys/kernel/debug
D=/sys/kernel/debug/dri/0
echo "1 1" > $D/crtc149/misr_data 2>/dev/null
for n in 1 2 3; do
    { echo "fps: $(cat $D/crtc149/fps)"; echo "misr: $(cat $D/crtc149/misr_data)"; } >> $OUT/crtc.txt 2>&1
    sleep 1
done
for n in 1 2; do
    { cat $D/state; echo ==fb==; cat $D/framebuffer; echo ==clients==; cat $D/clients; } > $OUT/drm-state-$n.txt 2>&1
    sleep 2
done
sleep $((T / 2))
ps -A -o PID,PPID,USER,ARGS > $OUT/ps.txt 2>&1
for d in /proc/[0-9]*; do
    [ "$(readlink $d/root 2>/dev/null)" = /data/local/kk/root ] && echo "${d#/proc/} $(cat $d/cmdline | tr '\0' ' ')"
done > $OUT/kk-procs.txt
cp /data/local/kk/init.out $OUT/ 2>/dev/null
dmesg > $OUT/dmesg.txt
sh /data/local/kk/kk-container.sh stop > $OUT/stop.txt 2>&1
echo done > $OUT/DONE
