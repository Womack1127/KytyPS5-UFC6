# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

r"""Builds the PS5 Pro (PSSR -> DLSS) game patch from the base one.

  python make_pro_patch.py <base patch.json> <out.json> <ultraperf|perf|balanced|quality|dlaa>

Adds the patches PORTHEON's launcher (UFC6.exe) applies for a DLSS preset, rebuilt from its byte
patterns and located in this eboot.bin (v01.006.000, 2026-12-05):
- "temporal upsample 1-19": each stores 2 (the PSSR path) into the render settings' upscaler field
  (+0x1E0) instead of the game's own value. Without them Pro mode crashed in game code
  (20261205_014754, null read at +0x40) though DLSS ran.
- "quality mode": the game's PSSR2 quality (read from [r14+0x3E8]) fixed to 0x900 + q, as PORTHEON's
  ufc6.c does (q: Ultra Performance 0, Performance 1, Balanced 2, Quality 3, Native/DLAA 5; PORTHEON's
  automatic choice is Performance). The quality picks the render size.
- "upscaler available": the PSSR "supported" check answers 1 (PORTHEON's eboot has a stub there that
  returns 0; ours calls the check, so the call becomes mov eax, 1).
- render scale 1.0: the "Render scale (fixed)" site pointing at the constant 1.0 (8BB59807 in the
  launcher's words, PORTHEON's "DLSS: render scale 1.0").
Offsets are eboot file offsets - 0x402D0 (the "Render scale (fixed)" pattern: file 0x1B97F66, patch
0x1B57C96).
"""
import json
import sys

DELTA = 0x402D0
UPSAMPLE_ON = "C780E0010000020000000F1F00"  # mov dword [rax+0x1E0], 2 ; nop3
UPSAMPLE = [  # (file offset, field the game would copy)
    (0x1B98C2E, "44"), (0x1B98C4E, "70"), (0x1B98C6E, "68"), (0x1B98C8E, "3C"), (0x1B98CAE, "54"),
    (0x1B98CCE, "60"), (0x1B98CEE, "34"), (0x1B98D0E, "4C"), (0x1B98D2E, "6C"), (0x1B98D4E, "50"),
    (0x1B98D6E, "2C"), (0x1B98D8E, "48"), (0x1B98DAE, "74"), (0x1B98DC7, "58"), (0x1B98DE7, "64"),
    (0x1B98E07, "5C"), (0x1B98E27, "28"), (0x1B98E54, "38"), (0x1B98E74, "30"),
]
QUALITY_FILE = 0x1B98F82
QUALITY_OFF = "498D8EE80300008B09"  # lea rcx, [r14+0x3E8] ; mov ecx, [rcx]
QUALITY = {"ultraperf": 0, "perf": 1, "balanced": 2, "quality": 3, "dlaa": 5}
AVAIL_FILE = 0x3E0EBE9
AVAIL_OFF = "E842A5110485C07453"  # call <PSSR supported> ; test eax, eax ; je
AVAIL_ON = "B80100000085C07453"  # mov eax, 1
SCALE_SITE = "7829D2E906010000C57828E0488D15"
SCALE_ONE = "8BB59807"  # displacement to the constant 1.0


def mod(name, file_offset, off, on):
    assert len(off) == len(on), name
    return {"name": name, "type": "checkbox",
            "memory": [{"offset": hex(file_offset - DELTA).upper().replace("0X", "0x"), "off": off, "on": on}]}


def main():
    base, out, quality = sys.argv[1], sys.argv[2], sys.argv[3]
    patch = json.load(open(base, encoding="utf-8"))
    for m in patch["mods"]:
        if m["name"] == "Render scale (fixed)":
            for entry in m["memory"]:
                i = entry["on"].find(SCALE_SITE)
                assert i >= 0
                j = i + len(SCALE_SITE)
                entry["on"] = entry["on"][:j] + SCALE_ONE + entry["on"][j + 8:]
    for n, (file_offset, field) in enumerate(UPSAMPLE, 1):
        patch["mods"].append(mod(f"DLSS: temporal upsample {n}", file_offset,
                                 f"418B8E{field}0500008988E0010000", UPSAMPLE_ON))
    on = "B9" + (0x900 + QUALITY[quality]).to_bytes(4, "little").hex().upper() + "EB02EBF7"  # PORTHEON's bytes
    patch["mods"].append(mod("DLSS: quality mode", QUALITY_FILE, QUALITY_OFF, on))
    patch["mods"].append(mod("DLSS: upscaler available", AVAIL_FILE, AVAIL_OFF, AVAIL_ON))
    with open(out, "w", encoding="ascii", newline="") as f:
        json.dump(patch, f, indent=1)
    print(f"{out}: {len(patch['mods'])} mods, quality {quality}")


if __name__ == "__main__":
    main()
