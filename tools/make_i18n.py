#!/usr/bin/env python3
# RadarMASH - SPDX-License-Identifier: GPL-3.0-or-later
# Compress web/i18n.json (all 19 languages) into PROGMEM gzip arrays for /api/i18n?lang=<code>.
# Usage: make_i18n.py web/i18n.json out.h
import gzip
import json
import sys
from pathlib import Path

src, dst = Path(sys.argv[1]), Path(sys.argv[2])
data = json.loads(src.read_text(encoding="utf-8"))
if "en" not in data or not isinstance(data["en"], dict):
    raise SystemExit("i18n.json must contain an 'en' object")

req_keys = set(data["en"].keys())
lines = [
    "// Generated from web/i18n.json by tools/make_i18n.py. Do not edit.",
    "#pragma once",
    "#include <stddef.h>",
    "#include <stdint.h>",
    "#include <string.h>",
    "",
]

entries = []
for code in sorted(data.keys()):
    tbl = data[code]
    if not isinstance(tbl, dict):
        raise SystemExit(f"language {code!r} is not an object")
    missing = req_keys - set(tbl.keys())
    if missing:
        raise SystemExit(f"language {code!r} missing keys: {sorted(missing)[:5]}")
    raw = json.dumps(tbl, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
    gz = gzip.compress(raw, compresslevel=9, mtime=0)
    ident = "I18N_" + "".join(ch if ch.isalnum() else "_" for ch in code).upper()
    lines.append(f"static const uint8_t {ident}_GZ[] = {{")
    for i in range(0, len(gz), 20):
        chunk = ",".join(str(b) for b in gz[i:i + 20])
        lines.append(f"  {chunk},")
    lines.append("};")
    entries.append((code, ident, len(gz)))

lines.append("struct I18nEntry { const char *code; const uint8_t *gz; size_t len; };")
lines.append("static const I18nEntry I18N_ENTRIES[] = {")
for code, ident, sz in entries:
    lines.append(f'  {{"{code}", {ident}_GZ, {sz}}},')
lines.append("};")
lines.append(
    "static inline bool findI18nGz(const char *code, const uint8_t *&gz, size_t &len) {\n"
    "  if (!code || !code[0]) return false;\n"
    "  for (size_t i = 0; i < sizeof I18N_ENTRIES / sizeof I18N_ENTRIES[0]; i++) {\n"
    "    if (strcmp(I18N_ENTRIES[i].code, code) == 0) { gz = I18N_ENTRIES[i].gz; len = I18N_ENTRIES[i].len; return true; }\n"
    "  }\n"
    "  const char *dash = strchr(code, '-');\n"
    "  size_t base_n = dash ? (size_t)(dash - code) : strlen(code);\n"
    "  for (size_t i = 0; i < sizeof I18N_ENTRIES / sizeof I18N_ENTRIES[0]; i++) {\n"
    "    const char *ec = I18N_ENTRIES[i].code;\n"
    "    if (strncmp(ec, code, base_n) == 0 && (ec[base_n] == 0 || ec[base_n] == '-')) {\n"
    "      gz = I18N_ENTRIES[i].gz; len = I18N_ENTRIES[i].len; return true;\n"
    "    }\n"
    "  }\n"
    "  return false;\n"
    "}\n"
)

out = "\n".join(lines)
try:
    if dst.read_text(encoding="utf-8") == out:
        sys.exit(0)
except OSError:
    pass
dst.write_text(out, encoding="utf-8")
total_gz = sum(sz for _, _, sz in entries)
print(f"i18n ok: {len(entries)} languages, {len(req_keys)} keys, {total_gz} bytes gzipped total")
