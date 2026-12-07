# Enable automatic brightness in a decoded framework-res (res/values), for a
# stockrom built before the device overlay had it (see PLAN.md Phase 11).
# usage: fwres_autobright.py RESDIR
import re, sys
d = sys.argv[1] + '/values/'
LUX = [2, 5, 10, 20, 40, 80, 150, 300, 600, 1000, 2000, 4000, 8000]
BL = [25, 35, 50, 65, 85, 110, 135, 160, 185, 210, 230, 245, 255, 255]
b = open(d + 'bools.xml', encoding='utf-8').read()
b, n = re.subn(r'(<bool name="config_automatic_brightness_available">)false(</bool>)', r'\1true\2', b)
assert n == 1 or 'config_automatic_brightness_available">true' in b
open(d + 'bools.xml', 'w', encoding='utf-8').write(b)
a = open(d + 'arrays.xml', encoding='utf-8').read()
def arr(name, vals):
    global a
    items = ''.join('\n        <item>%d</item>' % v for v in vals)
    new = '<array name="%s">%s\n    </array>' % (name, items)
    a, n = re.subn(r'<array name="%s"( />|>.*?</array>)' % name, new, a, flags=re.S)
    assert n == 1, name
arr('config_autoBrightnessLevels', LUX)
arr('config_autoBrightnessLcdBacklightValues', BL)
open(d + 'arrays.xml', 'w', encoding='utf-8').write(a)
print('auto brightness: %d levels' % len(LUX))
