#!/bin/bash
# MIUI V5 for diting with MiCode patchrom (kitkat), on kkbuild.
#
# usage: tools/mkmiui.sh STEP
#   stock      stockrom.zip from the KitKat /system that mkboot.sh staged
#              (run KK_REMOTE=1 tools/mkboot.sh first)
#   prepare    workspace, resource id pinning, 3-way merge, fixes (prepare.sh)
#   build      make target_files + sign: out/ZIP/system is the MIUI system
#   image      kksystem.img.gz from out/ZIP/system (tools/mksystem.sh)
#   sh 'cmd'   run cmd in the project with the patchrom environment
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
P=/srv/patchrom/diting
step=${1:?step}; shift || true
rsync -a "$HERE/patchrom/diting/" kkbuild:$P/
rsync -a "$HERE/patchrom/tools/" kkbuild:/srv/patchrom/kktools/
run() {
    ssh kkbuild "docker run -i --rm -v /srv/aosp:/srv/aosp -v /srv/kk/w:/w -v /srv/patchrom:/srv/patchrom -e HOME=/srv/patchrom/.home kk-build bash -s" <<EOF2 2>&1 | sed '/detected host platform/d'
set -e
export PATH=/srv/aosp/out/host/linux-x86/bin:\$PATH
# apktool keeps installed frameworks in ~/apktool of user.home (/root)
mkdir -p /srv/patchrom/.home/apktool && rm -rf /root/apktool && ln -s /srv/patchrom/.home/apktool /root/apktool
cd /srv/patchrom && . build/envsetup.sh -p diting >/dev/null && cd $P
$1
EOF2
}
case $step in
stock) run 'rm -f stockrom.zip && (cd /srv/aosp/out/kkboot/ramdisk && zip -qry '$P'/stockrom.zip system) && ls -l stockrom.zip' ;;
prepare) run './prepare.sh' ;;
build) run 'rm -rf out && make target_files && ./sign_all.sh && du -sh out/ZIP/system' ;;
image) "$HERE/tools/mksystem.sh" $P/out/ZIP/system ;;
sh) run "$*" ;;
esac
