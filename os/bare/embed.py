#!/usr/bin/env python3
"""Regenerates the runtime block inside logl.c from the files in this folder:  python3 os/bare/embed.py logl.c"""
import sys, os
here = os.path.dirname(os.path.abspath(__file__))
files = ["rt.h", "rt_kernel.c", "rt_host.c", "boot.S", "linker.ld", "font.h", "build.sh"]
def lit(s):
    out = []
    for line in s.split("\n"):
        e = line.replace("\\", "\\\\").replace('"', '\\"').replace("?", "\\?")
        out.append('"' + e + '\\n"')
    return "\n".join(out)
blk = ["/*BARE-RT-BEGIN*/", "static const struct { const char *name; const char *data; } BARE_FILES[] = {"]
for f in files:
    d = open(os.path.join(here, f), encoding="utf-8").read()
    if d.endswith("\n"): d = d[:-1]
    blk.append('{"%s",\n%s},' % (f, lit(d)))
blk += ["{NULL, NULL}};", "/*BARE-RT-END*/"]
p = sys.argv[1]
s = open(p, encoding="utf-8").read()
a = s.index("/*BARE-RT-BEGIN*/"); b = s.index("/*BARE-RT-END*/") + len("/*BARE-RT-END*/")
open(p, "w", encoding="utf-8").write(s[:a] + "\n".join(blk) + s[b:])
print("embedded", len(files), "files")
