#!/bin/bash
# services.jar: no system_server crash loop without the bandwidth module.
#
# NetworkStatsService.advisePersistThreshold() asserts that bandwidth
# control (xt_qtaguid, not in the GKI kernel) is enabled and throws
# IllegalStateException otherwise. NetworkPolicyManagerService calls it from
# its own handler thread as soon as there is a mobile subscriber (a SIM with
# telephony on), so system_server dies every few seconds. Without bandwidth
# control the threshold is meaningless: return instead of throwing.
#
# usage: nss_bandwidth.sh services.jar
set -e
JAR=$(readlink -f "$1")
T=$(mktemp -d)
trap 'rm -rf $T' EXIT
TOOLS=/srv/patchrom/tools
cd $T
python3 -c "import zipfile,sys; zipfile.ZipFile(sys.argv[1]).extract('classes.dex', '.')" "$JAR"
java -jar $TOOLS/baksmali.jar -o smali classes.dex
python3 - smali/com/android/server/net/NetworkStatsService.smali <<'PY'
import sys
f = sys.argv[1]
s = open(f, encoding='utf-8').read()
if 'kk_bw_ok' in s:
    sys.exit('already patched')
C = 'Lcom/android/server/net/NetworkStatsService;'
assert C + '->isBandwidthControlEnabled()Z' in s, 'no isBandwidthControlEnabled'
a = s.index('.method public advisePersistThreshold(J)V')
b = s.index('.end method', a)
m = s[a:b]
old = '    invoke-direct {p0}, %s->assertBandwidthControlEnabled()V\n' % C
assert m.count(old) == 1, 'assert call'
new = ('    # diting: no bandwidth module (GKI): ignore instead of throwing\n'
       '    invoke-direct {p0}, %s->isBandwidthControlEnabled()Z\n\n'
       '    move-result v0\n\n    if-nez v0, :kk_bw_ok\n\n    return-void\n\n    :kk_bw_ok\n' % C)
s = s[:a] + m.replace(old, new) + s[b:]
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
echo "nss_bandwidth: advisePersistThreshold returns without bandwidth control"
