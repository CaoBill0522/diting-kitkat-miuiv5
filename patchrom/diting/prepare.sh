#!/bin/bash
# Full preparation of the diting MIUI workspace (run by tools/mkmiui.sh
# prepare, inside the build container, in /srv/patchrom/diting):
#  1. decode our framework-res and jars (make workspace)
#  2. give our framework-res MIUI's resource ids, remap our smali to them
#  3. copies of patchrom's base and MIUI smali with their ids moved to the
#     same space (they use a 4.4.2 numbering, MIUI's framework-res another)
#  4. 3-way merge (patch_miui_framework.sh), hand fixes, register remapping
set -e
K=/srv/patchrom/kktools
A=/srv/patchrom/android
rm -rf temp /tmp/rmline_* out framework-res *.jar.out ref
make workspace >/dev/null 2>&1
# ids/their-fw.txt: MIUI's framework-res; ids/our-fw.txt: a framework-res
# built from our tree with the MIUI overlay (names only matter)
python3 $K/pin_res_ids.py ids/their-fw.txt ids/our-fw.txt framework-res/res/values/public.xml ids/our2their.map overlay/framework-res/res /srv/patchrom/miui/src/miui/res-overlay/v5/platform/v19/frameworks/base/core/res/res /srv/patchrom/miui/src/miui/res-overlay/v5/platform/v18/frameworks/base/core/res/res /srv/patchrom/miui/src/miui/res-overlay/v5/platform/v17/frameworks/base/core/res/res /srv/patchrom/miui/src/miui/res-overlay/v5/platform/v16/frameworks/base/core/res/res /srv/patchrom/miui/src/miui/res-overlay/v5/common/frameworks/base/core/res/res
python3 $K/remap_ids.py ids/our2their.map *.jar.out
python3 $K/gen_r_map.py $A/base-framework/framework2.jar.out ids/their-fw.txt ids/base2their.map
mkdir -p ref/android
cp -r $A/base-framework ref/base-framework
cp -r $A/*.jar.out $A/README $A/Editor ref/android/
python3 $K/remap_ids.py ids/base2their.map ref
# android/overlay is copied in by porting.mk at build time: remap it in
# place, from a clean checkout so that it is never shifted twice
git -C $A checkout -- overlay && python3 $K/remap_ids.py ids/base2their.map $A/overlay
$PORT_ROOT/tools/patch_miui_framework.sh ref/base-framework ref/android `pwd` >/dev/null 2>&1 || true
echo "rejects:"; find temp/reject -name "*.rej" | sed "s#temp/reject/##"
python resolve_rejects.py
# methods where MIUI's base and ours differ: per-hunk merge (see the tool).
# scanPackageLI: registers there are identical to base (checked by hand),
# the liveness check trips over move-wide pairs.
python3 $K/hunk_merge.py ref/base-framework ref/android temp/dst_smali_orig . --apply \
    --force 'scanPackageLI(Landroid/content/pm/PackageParser$Package;IIJ'
# MIUI's Editor (selection handles, MiuiCursorController) replaces ours whole
rm -f framework.jar.out/smali/android/widget/Editor.smali framework.jar.out/smali/android/widget/Editor\$*.smali
cp ref/android/Editor/*.smali framework.jar.out/smali/android/widget/
# ContextImpl again: hunk_merge put create*Context back to ours (4.4.4 has
# the constructor hook from resolve_rejects.py instead)
python resolve_rejects.py
