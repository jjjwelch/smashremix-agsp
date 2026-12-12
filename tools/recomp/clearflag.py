#!/usr/bin/env python3
"""remix_hook_tail is a global flag meaning "the callee already finished my function (tail jump)". A flag left set by an unchecked
caller made the next checked call (e.g. syMallocSet -> CharacterSelect_increase_heap_) return early with the wrong value.
Clear it right before every checked call."""
import glob, re, sys
d = sys.argv[1]
pat = re.compile(r"^(\s*)(\w+\(rdram, ctx\);)\n(\s*if \(remix_hook_tail\) \{ remix_hook_tail = 0; return; \})", re.M)
n = 0
for f in glob.glob(d + '/funcs_*.c'):
    s = open(f).read()
    s2, k = pat.subn(lambda c: "%sremix_hook_tail = 0;\n%s%s\n%s" % (c.group(1), c.group(1), c.group(2), c.group(3)), s)
    if k:
        open(f, 'w').write(s2); n += k
print('cleared before', n, 'checked calls')
