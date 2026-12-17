#!/usr/bin/env python3
"""Comprehensive static & binary audit for Deluge custom-all firmware features."""
import glob
import json
import re
import sys

errors = []


def check(cond, msg):
    if not cond:
        errors.append(msg)
        print(f"FAIL: {msg}")
    else:
        print(f"PASS: {msg}")


# 1. Localization JSON structure & completeness
with open("src/deluge/gui/l10n/english.json") as f:
    eng_raw = json.load(f)
with open("src/deluge/gui/l10n/seven_segment.json") as f:
    seg_raw = json.load(f)
with open("src/deluge/gui/l10n/g_english.cpp") as f:
    g_eng_text = f.read()
with open("src/deluge/gui/l10n/g_seven_segment.cpp") as f:
    g_seg_text = f.read()

meta = {"type_name", "language_name", "fallback", "strings"}
check(not [k for k in eng_raw if k not in meta], "english.json has no stray top-level keys")
check(not [k for k in seg_raw if k not in meta], "seven_segment.json has no stray top-level keys")

eng_keys = set(eng_raw["strings"].keys())
g_eng_keys = set(re.findall(r"STRING_FOR_[A-Z0-9_]+", g_eng_text))
used = set()
for path in (
    glob.glob("src/**/*.cpp", recursive=True)
    + glob.glob("src/**/*.h", recursive=True)
    + glob.glob("src/**/*.hpp", recursive=True)
):
    if "l10n/g_" in path or "l10n/strings.h" in path:
        continue
    with open(path, errors="ignore") as f:
        used.update(re.findall(r"STRING_FOR_[A-Z0-9_]+", f.read()))

check(not (used - eng_keys), f"All {len(used)} used STRING_FOR_* exist in english.json['strings'] ({sorted(used - eng_keys)})")
check(not (used - g_eng_keys), f"All {len(used)} used STRING_FOR_* exist in g_english.cpp ({sorted(used - g_eng_keys)})")

# 2. OscType enum vs osc/type.h
with open("src/definitions_cxx.hpp") as f:
    cxx = f.read()
m = re.search(r"enum class OscType : uint8_t \{(.*?)\};", cxx, re.S)
osc_enums = [x.strip().split("//")[0].strip().rstrip(",") for x in m.group(1).splitlines() if x.strip() and not x.strip().startswith("//")]
with open("src/deluge/gui/menu_item/osc/type.h") as f:
    osc_type_h = f.read()
m_opts = re.search(r"deluge::vector options = \{(.*?)\};", osc_type_h, re.S)
osc_base_opts = re.findall(r"l10n::getView\((STRING_FOR_[A-Z0-9_]+)\)", m_opts.group(1))
check(len(osc_base_opts) == 16, f"OscType base options == 16 (got {len(osc_base_opts)})")
check(osc_enums[0] == "SINE" and osc_enums[15] == "GRANULAR", "OscType[0..15] == SINE..GRANULAR")
check(osc_enums[16:19] == ["SAMPLE", "DX7", "RING_AM_FILTER"], f"OscType[16..18] == SAMPLE, DX7, RING_AM_FILTER (got {osc_enums[16:19]})")
check(osc_enums[19:22] == ["INPUT_L", "INPUT_R", "INPUT_STEREO"], f"OscType[19..21] == INPUT_L/R/STEREO")
for t in ["KARPLUS_STRONG", "SUPERSAW", "MORPH", "FORMANT", "ADDITIVE", "PHASE_DISTORTION", "WAVEFOLDER", "MODAL", "GRANULAR", "RING_AM_FILTER"]:
    check(f"OscType::{t}" in osc_type_h.split("renderInHorizontalMenu")[1], f"OscType::{t} rendered in horizontal menu")

# 3. ModFXType enum vs modfx::getModNames() and modfx::modFXToString()
m_mfx = re.search(r"enum class ModFXType : uint8_t \{(.*?)\};", cxx, re.S)
mfx_enums = [x.strip().split("//")[0].strip().rstrip(",") for x in m_mfx.group(1).splitlines() if x.strip() and not x.strip().startswith("//")]
with open("src/deluge/model/global_effectable/global_effectable.cpp") as f:
    ge_cpp = f.read()
m_names = re.search(r"getModNames\(\) \{(.*?)\n\}", ge_cpp, re.S)
mod_names = re.findall(r"l10n::getView\((STRING_FOR_[A-Z0-9_]+)\)", m_names.group(1))
check(len(mod_names) == len(mfx_enums), f"modfx::getModNames() length ({len(mod_names)}) == ModFXType count ({len(mfx_enums)})")
m_tostr = re.search(r"modFXToString\(ModFXType type\) \{(.*?)\n\}", ge_cpp, re.S).group(1)
for mfx in mfx_enums:
    if mfx != "NONE":
        check(f"case ModFXType::{mfx}:" in m_tostr, f"modFXToString handles ModFXType::{mfx}")

# 4. Reverb::Model enum vs reverb/model.h
with open("src/deluge/dsp/reverb/reverb.hpp") as f:
    rev_hpp = f.read()
m_rev = re.search(r"enum class Model \{(.*?)\};", rev_hpp, re.S)
rev_enums = [x.strip().split("=")[0].rstrip(",").strip() for x in m_rev.group(1).splitlines() if x.strip() and not x.strip().startswith("//")]
with open("src/deluge/gui/menu_item/reverb/model.h") as f:
    rev_menu = f.read()
rev_opts = re.findall(r"l10n::getView\((STRING_FOR_[A-Z0-9_]+)\)", rev_menu)
check(len(rev_opts) == len(rev_enums), f"reverb::Model menu options ({len(rev_opts)}) == enum count ({len(rev_enums)})")

# 5. FilterMode enum vs filter/mode.h
with open("src/deluge/model/mod_controllable/filters/filter_config.h") as f:
    fc_h = f.read()
m_fm = re.search(r"enum class FilterMode \{(.*?)\};", fc_h, re.S)
fm_enums = [x.strip().split("//")[0].strip().rstrip(",") for x in m_fm.group(1).splitlines() if x.strip() and not x.strip().startswith("//")]
with open("src/deluge/gui/menu_item/filter/mode.h") as f:
    fm_menu = f.read()
hpf_block = fm_menu.split("if (info.getSlot() == FilterSlot::HPF) {")[1].split("}")[0]
after_hpf = fm_menu.split("if (info.getSlot() == FilterSlot::HPF) {")[1]
lpf_block = after_hpf.split("}", 1)[1].split("return {")[1].split("};")[0]
lpf_opts = re.findall(r"l10n::getView\(", lpf_block)
hpf_opts = re.findall(r"l10n::getView\(", hpf_block)
check(len(lpf_opts) == fm_enums.index("MORPH") + 2, f"LPF menu options ({len(lpf_opts)}) == MORPH+OFF ({fm_enums.index('MORPH')+2})")
check(len(hpf_opts) == fm_enums.index("OFF") - fm_enums.index("SVF_BAND") + 1, f"HPF menu options ({len(hpf_opts)}) == SVF_BAND..OFF ({fm_enums.index('OFF') - fm_enums.index('SVF_BAND') + 1})")

# 6. EnvelopeCycleMode enum
check("enum class EnvelopeCycleMode" in cxx, "EnvelopeCycleMode enum exists in definitions_cxx.hpp")

print(f"\n=== STATIC AUDIT COMPLETE: {len(errors)} FAILURES ===")
sys.exit(1 if errors else 0)
