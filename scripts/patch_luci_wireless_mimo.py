#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""
Patch LuCI luci-mod-network wireless.js and luci-base Simplified Chinese PO
to add manual SU-MIMO (Single-User Beamforming) and MU-MIMO (Multi-User
Beamforming) toggles under Device Configuration -> Advanced Settings.
"""

import os
import sys

MARKER = "'_su_mimo'"

ANCHOR = (
    "\t\t\t\t\to = ss.taboption('advanced', form.Flag, 'ldpc', _('Tx LDPC'));\n"
    "\t\t\t\t\to.depends({'rxldpc': '1'});\n"
    "\t\t\t\t\to.default = '1';\n"
)

INJECT_JS = (
    "\n"
    "\t\t\t\t\to = ss.taboption('advanced', form.Flag, '_su_mimo', _('SU-MIMO (Single-User Beamforming)'), "
    "_('Enable Wi-Fi 5/6/7 Single-User MIMO Beamforming (VHT/HE/EHT SU Beamformer & Beamformee). "
    "Recommended ON for maximum single-client throughput and wall penetration.'));\n"
    "\t\t\t\t\to.rmempty = false;\n"
    "\t\t\t\t\to.default = '1';\n"
    "\t\t\t\t\to.cfgvalue = function(section_id) {\n"
    "\t\t\t\t\t\tconst opts = ['su_beamformer', 'he_su_beamformer', 'eht_su_beamformer'];\n"
    "\t\t\t\t\t\tfor (let i = 0; i < opts.length; i++) {\n"
    "\t\t\t\t\t\t\tconst v = uci.get('wireless', section_id, opts[i]);\n"
    "\t\t\t\t\t\t\tif (v === '0' || v === 0 || v === false)\n"
    "\t\t\t\t\t\t\t\treturn '0';\n"
    "\t\t\t\t\t\t}\n"
    "\t\t\t\t\t\treturn '1';\n"
    "\t\t\t\t\t};\n"
    "\t\t\t\t\to.write = function(section_id, formvalue) {\n"
    "\t\t\t\t\t\tconst val = (formvalue == '1') ? '1' : '0';\n"
    "\t\t\t\t\t\tuci.set('wireless', section_id, 'su_beamformer', val);\n"
    "\t\t\t\t\t\tuci.set('wireless', section_id, 'su_beamformee', val);\n"
    "\t\t\t\t\t\tuci.set('wireless', section_id, 'he_su_beamformer', val);\n"
    "\t\t\t\t\t\tuci.set('wireless', section_id, 'he_su_beamformee', val);\n"
    "\t\t\t\t\t\tuci.set('wireless', section_id, 'eht_su_beamformer', val);\n"
    "\t\t\t\t\t\tuci.set('wireless', section_id, 'eht_su_beamformee', val);\n"
    "\t\t\t\t\t};\n"
    "\t\t\t\t\to.remove = function(section_id) {\n"
    "\t\t\t\t\t\treturn this.write(section_id, '0');\n"
    "\t\t\t\t\t};\n"
    "\n"
    "\t\t\t\t\to = ss.taboption('advanced', form.Flag, '_mu_mimo', _('MU-MIMO (Multi-User Beamforming)'), "
    "_('Enable Wi-Fi 5/6/7 Multi-User MIMO Beamforming (VHT/HE/EHT MU Beamformer & Beamformee). "
    "Disabled by default on 5 GHz MT7990 to avoid upstream mt76 stall issue #1220; toggle manually if needed.'));\n"
    "\t\t\t\t\to.rmempty = false;\n"
    "\t\t\t\t\to.default = '1';\n"
    "\t\t\t\t\to.cfgvalue = function(section_id) {\n"
    "\t\t\t\t\t\tconst opts = ['mu_beamformer', 'he_mu_beamformer', 'eht_mu_beamformer'];\n"
    "\t\t\t\t\t\tfor (let i = 0; i < opts.length; i++) {\n"
    "\t\t\t\t\t\t\tconst v = uci.get('wireless', section_id, opts[i]);\n"
    "\t\t\t\t\t\t\tif (v === '0' || v === 0 || v === false)\n"
    "\t\t\t\t\t\t\t\treturn '0';\n"
    "\t\t\t\t\t\t}\n"
    "\t\t\t\t\t\treturn '1';\n"
    "\t\t\t\t\t};\n"
    "\t\t\t\t\to.write = function(section_id, formvalue) {\n"
    "\t\t\t\t\t\tconst val = (formvalue == '1') ? '1' : '0';\n"
    "\t\t\t\t\t\tuci.set('wireless', section_id, 'mu_beamformer', val);\n"
    "\t\t\t\t\t\tuci.set('wireless', section_id, 'mu_beamformee', val);\n"
    "\t\t\t\t\t\tuci.set('wireless', section_id, 'he_mu_beamformer', val);\n"
    "\t\t\t\t\t\tuci.set('wireless', section_id, 'eht_mu_beamformer', val);\n"
    "\t\t\t\t\t};\n"
    "\t\t\t\t\to.remove = function(section_id) {\n"
    "\t\t\t\t\t\treturn this.write(section_id, '0');\n"
    "\t\t\t\t\t};\n"
)

PO_ENTRIES = [
    (
        "SU-MIMO (Single-User Beamforming)",
        "SU-MIMO（单用户波束成形）",
    ),
    (
        "Enable Wi-Fi 5/6/7 Single-User MIMO Beamforming (VHT/HE/EHT SU Beamformer & Beamformee). "
        "Recommended ON for maximum single-client throughput and wall penetration.",
        "开启 Wi-Fi 5/6/7 单用户波束成形（VHT/HE/EHT SU Beamformer & Beamformee）。推荐保持开启以获得最佳单设备穿墙与满血速率。",
    ),
    (
        "MU-MIMO (Multi-User Beamforming)",
        "MU-MIMO（多用户 MIMO）",
    ),
    (
        "Enable Wi-Fi 5/6/7 Multi-User MIMO Beamforming (VHT/HE/EHT MU Beamformer & Beamformee). "
        "Disabled by default on 5 GHz MT7990 to avoid upstream mt76 stall issue #1220; toggle manually if needed.",
        "开启 Wi-Fi 5/6/7 多用户多输入多输出（VHT/HE/EHT MU Beamformer & Beamformee）。MT7990 5 GHz 默认关闭以规避上游驱动断流问题（mt76 #1220），可按需手动开关。",
    ),
]


def patch_wireless_js(js_path: str) -> None:
    with open(js_path, "r", encoding="utf-8") as f:
        text = f.read()

    if MARKER in text:
        print(f"wireless.js already patched: {js_path}")
        return

    if ANCHOR in text:
        new_text = text.replace(ANCHOR, ANCHOR + INJECT_JS, 1)
    else:
        # Fallback: locate the 'ldpc' option and insert right after its default line
        idx = text.find("'ldpc'")
        if idx < 0:
            raise RuntimeError(f"Could not find 'ldpc' anchor in {js_path}")
        def_idx = text.find("o.default = '1';\n", idx)
        if def_idx < 0:
            raise RuntimeError(f"Could not find ldpc o.default anchor in {js_path}")
        insert_pos = def_idx + len("o.default = '1';\n")
        new_text = text[:insert_pos] + INJECT_JS + text[insert_pos:]

    with open(js_path, "w", encoding="utf-8", newline="\n") as f:
        f.write(new_text)
    print(f"Patched SU-MIMO & MU-MIMO toggles into {js_path}")


def patch_base_po(po_path: str) -> None:
    if not os.path.isfile(po_path):
        print(f"Skipping missing PO file: {po_path}")
        return

    with open(po_path, "r", encoding="utf-8") as f:
        text = f.read()

    added = 0
    chunks = []
    for msgid, msgstr in PO_ENTRIES:
        needle = f'msgid "{msgid}"'
        if needle not in text:
            chunks.append(f'\nmsgid "{msgid}"\nmsgstr "{msgstr}"\n')
            added += 1

    if added > 0:
        if text and not text.endswith("\n"):
            text += "\n"
        text += "".join(chunks)
        with open(po_path, "w", encoding="utf-8", newline="\n") as f:
            f.write(text)
        print(f"Added {added} zh_Hans translations to {po_path}")
    else:
        print(f"PO translations already present in {po_path}")


def main() -> int:
    if len(sys.argv) != 2:
        print(f"Usage: {sys.argv[0]} <openwrt_dir>", file=sys.stderr)
        return 2

    openwrt_dir = sys.argv[1]
    js_path = os.path.join(
        openwrt_dir,
        "feeds",
        "luci",
        "modules",
        "luci-mod-network",
        "htdocs",
        "luci-static",
        "resources",
        "view",
        "network",
        "wireless.js",
    )
    po_path = os.path.join(
        openwrt_dir,
        "feeds",
        "luci",
        "modules",
        "luci-base",
        "po",
        "zh_Hans",
        "base.po",
    )

    if not os.path.isfile(js_path):
        raise FileNotFoundError(f"Expected LuCI wireless.js not found: {js_path}")

    patch_wireless_js(js_path)
    patch_base_po(po_path)
    return 0


if __name__ == "__main__":
    sys.exit(main())
