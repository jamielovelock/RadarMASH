#!/usr/bin/env python3
# RadarMASH - SPDX-License-Identifier: GPL-3.0-or-later
# Turn a text file into a C++ header holding it as a string (or gzipped byte array with --gzip), so the simulator
# and the firmware can both serve the same pages.
#   usage: embed.py [--gzip] web/admin.html out.h ADMIN_HTML
import gzip, re, sys

def compact_html(text):
    # Safe lossless compaction for gzipped firmware assets: leaves <script> and <pre> bodies untouched,
    # strips HTML comments outside them, strips CSS comments + indentation inside <style>, and trims HTML lines.
    parts = re.split(r"(<script\b[^>]*>.*?</script>|<pre\b[^>]*>.*?</pre>|<style\b[^>]*>.*?</style>)", text, flags=re.S | re.I)
    out = []
    for part in parts:
        low = part.lstrip().lower()
        if low.startswith("<script") or low.startswith("<pre"):
            out.append(part)
        elif low.startswith("<style"):
            m = re.match(r"(<style\b[^>]*>)(.*?)(</style>)", part, flags=re.S | re.I)
            if m:
                css = re.sub(r"/\*.*?\*/", "", m.group(2), flags=re.S)
                css = "\n".join(ln.strip() for ln in css.splitlines() if ln.strip())
                out.append(m.group(1) + css + m.group(3))
            else:
                out.append(part)
        else:
            html = re.sub(r"<!--.*?-->", "", part, flags=re.S)
            html = "\n".join(ln.strip() for ln in html.splitlines() if ln.strip())
            out.append(html)
    return "\n".join(p for p in out if p)

gz_mode = len(sys.argv) >= 2 and sys.argv[1] == "--gzip"
args = sys.argv[2:] if gz_mode else sys.argv[1:]
src, dst, name = args[0:3]

if gz_mode:
    raw = compact_html(open(src, encoding="utf-8").read()).encode("utf-8")
    gz = gzip.compress(raw, compresslevel=9, mtime=0)
    lines = [
        f"// Generated from {src} by tools/embed.py --gzip. Do not edit.",
        "#pragma once",
        "#include <stddef.h>",
        "#include <stdint.h>",
        f"static const uint8_t {name}_GZ[] = {{",
    ]
    for i in range(0, len(gz), 20):
        lines.append("  " + ",".join(str(b) for b in gz[i:i + 20]) + ",")
    lines.append("};")
    lines.append(f"static const size_t {name}_GZ_LEN = {len(gz)};")
    out = "\n".join(lines) + "\n"
else:
    text = open(src, encoding="utf-8").read()
    assert ')RMEMBED"' not in text
    out = f"// Generated from {src} by tools/embed.py. Do not edit.\n#pragma once\nstatic const char {name}[] = R\"RMEMBED({text})RMEMBED\";\n"

try:
    if open(dst, encoding="utf-8").read() == out: sys.exit(0)      # unchanged: leave the timestamp alone
except OSError:
    pass
open(dst, "w", encoding="utf-8").write(out)
