#!/bin/bash
# framework.jar: make SntpClient reject Kiss-o'-Death and malformed replies.
#
# KitKat's SntpClient takes any reply. An NTP server that rate-limits answers
# with a Kiss-o'-Death packet (stratum 0) whose timestamps are not real time;
# the computed clock offset is then about 0 and the "network time" is simply
# the phone's own clock. At boot GpsLocationProvider and
# NetworkTimeUpdateService ask the pool at the same moment, one of them gets
# the KoD, and NetworkTimeUpdateService "sets" the clock to the 1970 it
# already had (the diting RTC is read-only, every boot starts in 1970).
# Like Android 7's checkValidServerReply: stratum must be 1..15, mode 4
# (server) or 5 (broadcast); otherwise requestTime() fails and
# NetworkTimeUpdateService retries a minute later.
#
# usage: sntp_check.sh framework.jar
set -e
JAR=$(readlink -f "$1")
T=$(mktemp -d)
trap 'rm -rf $T' EXIT
TOOLS=/srv/patchrom/tools
F=smali/android/net/SntpClient.smali
cd $T
python3 -c "import zipfile,sys; zipfile.ZipFile(sys.argv[1]).extract('classes.dex', '.')" "$JAR"
java -jar $TOOLS/baksmali.jar -o smali classes.dex
python3 - "$F" <<'PY'
import sys
f = sys.argv[1]
s = open(f).read()
if 'diting: reject' in s:
    sys.exit('already patched')
anchor = '    move-result-wide v27\n'
assert s.count(anchor) == 1, 'anchor not unique'
# v0/v1 are scratch here (set again before every later use), v5 is the
# reply buffer; an exception lands in the existing catch, which returns false.
check = anchor + '''
    # diting: reject Kiss-o'-Death / malformed replies (stratum 1..15, mode 4 or 5)
    const/4 v1, 0x1

    aget-byte v0, v5, v1

    and-int/lit16 v0, v0, 0xff

    if-eqz v0, :kk_bad_reply

    const/16 v1, 0xf

    if-gt v0, v1, :kk_bad_reply

    const/4 v1, 0x0

    aget-byte v0, v5, v1

    and-int/lit8 v0, v0, 0x7

    const/4 v1, 0x4

    if-eq v0, v1, :kk_good_reply

    const/4 v1, 0x5

    if-eq v0, v1, :kk_good_reply

    :kk_bad_reply
    new-instance v0, Ljava/io/IOException;

    const-string v1, "rejected NTP reply (kiss-o'-death or bad mode)"

    invoke-direct {v0, v1}, Ljava/io/IOException;-><init>(Ljava/lang/String;)V

    throw v0

    :kk_good_reply
'''
s = s.replace(anchor, check)
open(f, 'w').write(s)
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
echo "sntp_check: SntpClient.requestTime now rejects KoD/bad-mode replies"
