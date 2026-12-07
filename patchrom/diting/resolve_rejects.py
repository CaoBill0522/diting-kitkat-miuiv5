#!/usr/bin/env python
# Hand resolution of the firstpatch rejects for diting (AOSP 4.4.4 smali,
# registers differ from the patchrom 4.4.2 base). Run in the project dir
# after `make firstpatch`. Idempotent: each edit checks for its marker.
#
# Not applied (register allocation in our build makes them unsafe, the
# features are minor):
#   ActivityManagerService adjustMediaButtonReceivers (media button order)
#   MccTable getLocaleFromMcc removal (no RIL here)
# Already in our tree: LocalSocketImpl mFdCreatedInternally (4.4.4 has it).
import re, sys

L = r'(?:[ \t]*\.line \d+\n)?'   # optional .line before an instruction


def edit(path, pattern, repl, marker, count=1):
    s = open(path).read()
    if marker in s and count == 1:
        print('already: %s' % path)
        return
    n = len(re.findall(pattern, s))
    if n != count:
        sys.exit('%s: pattern found %d times, expected %d\n%s' % (path, n, count, pattern))
    s = re.sub(pattern, repl, s)
    open(path, 'w').write(s)
    print('patched: %s' % path)


# DisplayPowerController.setScreenOn: tell MIUI's PowerManagerService about
# real screen on/off changes (not on the no-change path).
edit('services.jar.out/smali/com/android/server/power/DisplayPowerController.smali',
     r'(invoke-virtual \{v0\}, Lcom/android/server/power/Notifier;->onScreenOn\(\)V\n\n'
     + L + r')    :cond_0\n    :goto_0\n    return-void\n',
     r'\1    :goto_0\n    invoke-static {p1}, Lcom/android/server/power/PowerManagerService$Injector;->setScreenOn(Z)V\n\n    :cond_0\n    return-void\n',
     'PowerManagerService$Injector;->setScreenOn')

# PhoneWindowManager.applyPostLayoutPolicyLw: one return-void at the end.
p = 'android.policy.jar.out/smali/com/android/internal/policy/impl/PhoneWindowManager.smali'
s = open(p).read()
if 'setAboveStatusBarFullScreenWindow' not in s:
    a = s.index('.method public applyPostLayoutPolicyLw(')
    b = s.index('.end method', a)
    body = s[a:b]
    assert body.count('return-void') == 1, body.count('return-void')
    body = body.replace('    return-void\n',
        '    invoke-static {p0, p1, p2}, Lcom/android/internal/policy/impl/PhoneWindowManager$Injector;->setAboveStatusBarFullScreenWindow(Lcom/android/internal/policy/impl/PhoneWindowManager;Landroid/view/WindowManagerPolicy$WindowState;Landroid/view/WindowManager$LayoutParams;)V\n\n    return-void\n')
    open(p, 'w').write(s[:a] + body + s[b:])
    print('patched: ' + p)

# ContextImpl: resources carry the package name for MIUI theming. 4.4.4
# sets mResources only in the constructor (4.4.2 had three sites: two
# create*Context methods and init()), so hook there.
p = 'framework.jar.out/smali/android/app/ContextImpl.smali'
s = open(p).read()
if 'setResourcesPackageName' not in s:
    pat = r'(    iput-object v8, p0, Landroid/app/ContextImpl;->mResources:Landroid/content/res/Resources;\n\n)'
    assert len(re.findall(pat, s)) == 1, len(re.findall(pat, s))
    s = re.sub(pat, lambda m: m.group(1) +
        '    if-eqz v8, :cond_kk_res\n\n'
        '    iget-object v1, p3, Landroid/app/LoadedApk;->mPackageName:Ljava/lang/String;\n\n'
        '    invoke-static {v8, v1}, Landroid/app/Injector$ActivityThreadHook;->setResourcesPackageName(Landroid/content/res/Resources;Ljava/lang/String;)V\n\n'
        '    :cond_kk_res\n', s)
    open(p, 'w').write(s)
    print('patched: ' + p)

# ViewConfiguration(Context): MIUI overscroll 6dp and its hooks.
p = 'framework.jar.out/smali/android/view/ViewConfiguration.smali'
s = open(p).read()
if 'ViewConfigurationHook;->getOverscrollDistance' not in s:
    for field, fn, const in (('mOverscrollDistance', 'getOverscrollDistance', r'const/4 (v\d+), 0x0'),
                             ('mOverflingDistance', 'getOverflingDistance', r'const/high16 (v\d+), 0x40c0')):
        pat = (r'    ' + const + r'\n\n' + L + r'(    mul-float/2addr \1, v\d+\n\n(?:' + L + r'    .*\n\n){3}' + L + r')'
               r'(    iput \1, p0, Landroid/view/ViewConfiguration;->' + field + ':I)')
        m = list(re.finditer(pat, s))
        assert len(m) == 1, (field, len(m))
        m = m[0]
        r = m.group(1)
        s = s[:m.start()] + ('    const/high16 %s, 0x40c0\n\n' % r) + m.group(2) + \
            ('    invoke-static {p1, %s}, Landroid/view/Injector$ViewConfigurationHook;->%s(Landroid/content/Context;I)I\n\n    move-result %s\n\n' % (r, fn, r)) + \
            m.group(3) + s[m.end():]
    open(p, 'w').write(s)
    print('patched: ' + p)

# TextView against MIUI's Editor (ref/android/Editor replaces ours):
# android/clipboard.patch (cursor controllers are MiuiCursorController) and
# Editor.onTouchEvent returning Z (true: the editor consumed the event).
p = 'framework.jar.out/smali/android/widget/TextView.smali'
s = open(p).read()
if 'Landroid/widget/MiuiCursorController;->isSelectionStartDragged' not in s:
    s = s.replace('Landroid/widget/Editor;->mSelectionModifierCursorController:Landroid/widget/Editor$SelectionModifierCursorController;',
                  'Landroid/widget/Editor;->mSelectionModifierCursorController:Landroid/widget/MiuiCursorController;')
    s = s.replace('invoke-virtual {v1}, Landroid/widget/Editor$SelectionModifierCursorController;->isSelectionStartDragged()Z',
                  'invoke-virtual {v1}, Landroid/widget/MiuiCursorController;->isSelectionStartDragged()Z')
    pat = r'    invoke-virtual \{(v\d+), p1\}, Landroid/widget/Editor;->onTouchEvent\(Landroid/view/MotionEvent;\)V\n'
    assert len(re.findall(pat, s)) == 1, len(re.findall(pat, s))
    s = re.sub(pat, lambda m: ('    invoke-virtual {%s, p1}, Landroid/widget/Editor;->onTouchEvent(Landroid/view/MotionEvent;)Z\n\n'
                               '    move-result %s\n\n    if-eqz %s, :cond_kk_touch\n\n    const/4 %s, 0x1\n\n    return %s\n\n'
                               '    :cond_kk_touch\n') % ((m.group(1),) * 5), s)
    assert 'Editor$SelectionModifierCursorController' not in s
    open(p, 'w').write(s)
    print('patched: ' + p)
