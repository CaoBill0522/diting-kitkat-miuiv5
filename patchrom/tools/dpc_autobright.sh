#!/bin/bash
# services.jar: make KitKat's auto brightness quicker and its slider linear.
#
# 1. Debounce: DisplayPowerController waits 4 s before brightening and 8 s
#    before darkening after the ambient light changed; on a phone that feels
#    like "auto brightness does nothing". Halved to 2 s / 4 s.
# 2. Adjustment slider (screen_auto_brightness_adj, -1..1): KitKat applies it
#    as a gamma, value^(3^-adj); at adj=1 a dim-room value of 0.28 only
#    becomes 0.65, so the slider at its top stays far below manual maximum.
#    Replaced by a linear blend: adj>0 moves value towards 1 (adj=1 -> full
#    brightness), adj<0 scales it towards 0 (adj=-1 -> the minimum).
#
# usage: dpc_autobright.sh services.jar
set -e
JAR=$(readlink -f "$1")
T=$(mktemp -d)
trap 'rm -rf $T' EXIT
TOOLS=/srv/patchrom/tools
F=smali/com/android/server/power/DisplayPowerController.smali
cd $T
python3 -c "import zipfile,sys; zipfile.ZipFile(sys.argv[1]).extract('classes.dex', '.')" "$JAR"
java -jar $TOOLS/baksmali.jar -o smali classes.dex
python3 - "$F" <<'PY'
import sys, re
f = sys.argv[1]
s = open(f, encoding='utf-8').read()
if 'diting: linear' in s:
    sys.exit('already patched')

# --- debounce, only inside updateAmbientLux ---------------------------------
a = s.index('.method private updateAmbientLux(J)V')
b = s.index('.end method', a)
m = s[a:b]
DBN = 'iget-wide v4, p0, Lcom/android/server/power/DisplayPowerController;->mDebounceLuxTime:J\n\n    const-wide/16 v6, '
for old, new in (('0xfa0', '0x7d0'), ('0x1f40', '0xfa0')):
    assert m.count(DBN + old + '\n') == 1, 'debounce ' + old
    m = m.replace(DBN + old + '\n', DBN + new + '\n')
s = s[:a] + m + s[b:]

# --- adjustment: gamma -> linear blend, inside updateAutoBrightness ----------
a = s.index('.method private updateAutoBrightness(Z)V')
b = s.index('.end method', a)
m = s[a:b]
REQ = 'Lcom/android/server/power/DisplayPowerController;->mPowerRequest:Lcom/android/server/power/DisplayPowerRequest;'
ADJ = 'Lcom/android/server/power/DisplayPowerRequest;->screenAutoBrightnessAdjustment:F'
old = re.compile(
    r'    const/high16 v2, 0x40400000\n.*?'
    r'invoke-static \{v2, v3\}, Landroid/util/FloatMath;->pow\(FF\)F\n\n'
    r'    move-result v6\n', re.S)
assert len(old.findall(m)) == 1, 'adjGamma block'
new = '''    # diting: linear auto-brightness adjustment (value is v13, gamma stays 1)
    iget-object v5, p0, %s

    iget v5, v5, %s

    const/high16 v3, 0x3f800000

    invoke-static {v3, v5}, Ljava/lang/Math;->min(FF)F

    move-result v5

    const/high16 v4, -0x40800000

    invoke-static {v4, v5}, Ljava/lang/Math;->max(FF)F

    move-result v5

    const/4 v4, 0x0

    cmpl-float v2, v5, v4

    if-gtz v2, :kk_adj_up

    add-float v2, v3, v5

    mul-float/2addr v13, v2

    goto :kk_adj_done

    :kk_adj_up
    sub-float v2, v3, v13

    mul-float/2addr v2, v5

    add-float/2addr v13, v2

    :kk_adj_done
    const/high16 v6, 0x3f800000
''' % (REQ, ADJ)
m = old.sub(lambda _: new, m)
s = s[:a] + m + s[b:]
open(f, 'w', encoding='utf-8').write(s)
PY
java -jar $TOOLS/smali.jar -o classes.dex smali
python3 - "$JAR" classes.dex <<'PY'
import sys, zipfile, shutil
jar, dex = sys.argv[1], sys.argv[2]
tmp = jar + '.tmp'
with zipfile.ZipFile(jar) as zi, zipfile.ZipFile(tmp, 'w') as zo:
    for it in zi.infolist():
        if it.filename == 'classes.dex':
            zo.write(dex, 'classes.dex', zipfile.ZIP_DEFLATED)
        else:
            zo.writestr(it, zi.read(it.filename))
shutil.move(tmp, jar)
PY
echo "dpc_autobright: debounce 2s/4s, linear adjustment"
