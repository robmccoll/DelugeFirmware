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


# 7. Custom seven_segment.json & g_seven_segment.cpp coverage
seg_keys = set(seg_raw["strings"].keys())
g_seg_keys = set(re.findall(r"STRING_FOR_[A-Z0-9_]+", g_seg_text))
custom_ss_keys = [
    "STRING_FOR_HPF_MORPH",
    "STRING_FOR_LPF_MORPH",
    "STRING_FOR_PARAM_LOCAL_HPF_MORPH",
    "STRING_FOR_PARAM_LOCAL_LPF_MORPH",
    "STRING_FOR_MORPH",
    "STRING_FOR_MORPH_SHORT",
    "STRING_FOR_MS20",
    "STRING_FOR_MS20_SHORT",
    "STRING_FOR_COMB",
    "STRING_FOR_COMB_SHORT",
    "STRING_FOR_CYCLE",
    "STRING_FOR_ENV_CYCLE_MENU_TITLE",
    "STRING_FOR_FX_ORDER",
    "STRING_FOR_FX_ORDER_MOD_DLY",
    "STRING_FOR_FX_ORDER_DLY_MOD",
    "STRING_FOR_FX_ORDER_SPLIT",
]
for k in custom_ss_keys:
    check(k in seg_keys, f"{k} exists in seven_segment.json['strings']")
    check(k in g_seg_keys, f"{k} exists in g_seven_segment.cpp")

# 8. toString / fromString serialization symmetry (functions.cpp & filter_config.cpp)
with open("src/deluge/util/functions.cpp") as f:
    fn_cpp = f.read()

# OscType round-trip
osc_to_str_body = re.search(r"char const\* oscTypeToString\(OscType oscType\) \{(.*?)\n\}", fn_cpp, re.S).group(1)
osc_from_str_body = re.search(r"OscType stringToOscType\(char const\* string\) \{(.*?)\n\}", fn_cpp, re.S).group(1)
osc_to_map = dict(re.findall(r'case OscType::([A-Z0-9_]+):\s*return "([^"]+)";', osc_to_str_body))
osc_from_map = dict(re.findall(r'strcmp\(string, "([^"]+)"\)\)\s*\{\s*return OscType::([A-Z0-9_]+);', osc_from_str_body))
for o in osc_enums:
    check(o in osc_to_map, f"oscTypeToString handles OscType::{o}")
    if o in osc_to_map:
        s = osc_to_map[o]
        if o == "TRIANGLE":
            check(s == "triangle", "oscTypeToString(TRIANGLE) == 'triangle' (default fallback in stringToOscType)")
        else:
            check(osc_from_map.get(s) == o, f"stringToOscType('{s}') == OscType::{o}")

# LFOType round-trip
m_lfo = re.search(r"enum class LFOType : uint8_t \{(.*?)\};", cxx, re.S)
lfo_enums = [x.strip().split("//")[0].strip().rstrip(",") for x in m_lfo.group(1).splitlines() if x.strip() and not x.strip().startswith("//")]
lfo_to_body = re.search(r"char const\* lfoTypeToString\(LFOType oscType\) \{(.*?)\n\}", fn_cpp, re.S).group(1)
lfo_from_body = re.search(r"LFOType stringToLFOType\(char const\* string\) \{(.*?)\n\}", fn_cpp, re.S).group(1)
lfo_to_map = dict(re.findall(r'case LFOType::([A-Z0-9_]+):\s*return "([^"]+)";', lfo_to_body))
lfo_from_map = dict(re.findall(r'strcmp\(string, "([^"]+)"\)\)\s*\{\s*return LFOType::([A-Z0-9_]+);', lfo_from_body))
for l in lfo_enums:
    if l == "TRIANGLE":
        continue  # default fallback
    check(l in lfo_to_map, f"lfoTypeToString handles LFOType::{l}")
    if l in lfo_to_map:
        check(lfo_from_map.get(lfo_to_map[l]) == l, f"stringToLFOType('{lfo_to_map[l]}') == LFOType::{l}")

# ModFXType round-trip
fx_to_body = re.search(r"char const\* fxTypeToString\(ModFXType fxType\) \{(.*?)\n\}", fn_cpp, re.S).group(1)
fx_from_body = re.search(r"ModFXType stringToFXType\(char const\* string\) \{(.*?)\n\}", fn_cpp, re.S).group(1)
fx_to_map = dict(re.findall(r'case ModFXType::([A-Z0-9_]+):\s*return "([^"]+)";', fx_to_body))
fx_from_map = dict(re.findall(r'strcmp\(string, "([^"]+)"\)\)\s*\{\s*return ModFXType::([A-Z0-9_]+);', fx_from_body))
for mfx in mfx_enums:
    if mfx == "NONE":
        continue  # default fallback
    check(mfx in fx_to_map, f"fxTypeToString handles ModFXType::{mfx}")
    if mfx in fx_to_map:
        check(fx_from_map.get(fx_to_map[mfx]) == mfx, f"stringToFXType('{fx_to_map[mfx]}') == ModFXType::{mfx}")

# FilterMode map coverage
with open("src/deluge/model/mod_controllable/filters/filter_config.cpp") as f:
    fc_cpp = f.read()
fm_map = dict(re.findall(r'\{FilterMode::([A-Z0-9_]+),\s*"([^"]+)"\}', fc_cpp))
for fm in fm_enums:
    check(fm in fm_map, f"filterMap handles FilterMode::{fm}")
check(len(fm_map) == len(set(fm_map.values())), "filterMap string values are unique (lossless round-trip)")

# PatchSource string coverage & 4-char short names
m_ps = re.search(r"enum class PatchSource : uint8_t \{(.*?)\};", cxx, re.S)
ps_enums = [
    x.strip().split("=")[0].split(",")[0].strip()
    for x in m_ps.group(1).splitlines()
    if x.strip() and not x.strip().startswith("//")
]
ps_enums = [p for p in ps_enums if p not in ("NONE", "SOON", "NOT_AVAILABLE")]
ps_to_body = re.search(r"char const\* sourceToString\(PatchSource source\) \{(.*?)\n\}", fn_cpp, re.S).group(1)
ps_short_body = re.search(r"char const\* sourceToStringShort\(PatchSource source\) \{(.*?)\n\}", fn_cpp, re.S).group(1)
ps_oled_body = re.search(r"char const\* getSourceDisplayNameForOLED\(PatchSource s\) \{(.*?)\n\}", fn_cpp, re.S).group(1)
ps_to_map = dict(re.findall(r'case PatchSource::([A-Z0-9_]+):\s*return "([^"]+)";', ps_to_body))
ps_short_map = dict(re.findall(r'case PatchSource::([A-Z0-9_]+):\s*return "([^"]+)";', ps_short_body))
for ps in ps_enums:
    check(ps in ps_to_map, f"sourceToString handles PatchSource::{ps}")
    check(ps in ps_short_map and len(ps_short_map[ps]) == 4, f"sourceToStringShort(PatchSource::{ps}) == '{ps_short_map.get(ps)}' (4 chars)")
    check(f"case PatchSource::{ps}:" in ps_oled_body, f"getSourceDisplayNameForOLED handles PatchSource::{ps}")
check(len(ps_to_map) == len(set(ps_to_map.values())), "sourceToString values are unique (lossless stringToSource)")

# 9. XML read/write parity for FXOrder, EnvelopeCycleMode, and 6 new mod destinations
with open("src/deluge/processing/sound/sound.cpp") as f:
    sound_cpp = f.read()
with open("src/deluge/model/mod_controllable/mod_controllable_audio.cpp") as f:
    mca_cpp = f.read()
for attr in ["oscAChar", "oscBChar", "noiseColorMod", "modFXOffsetMod", "modFXFeedbackMod", "busFoldMod"]:
    check(f'"{attr}"' in sound_cpp and f'writeParamAsAttribute(writer, "{attr}"' in sound_cpp, f"Mod dest '{attr}' read & written in sound.cpp")
check('"fxOrder"' in sound_cpp and '"fxOrder"' in ge_cpp and 'writeAttribute("fxOrder"' in mca_cpp, "fxOrder read in sound.cpp/global_effectable.cpp and written in mod_controllable_audio.cpp")
check("attrName[3] = static_cast<char>('1' + e)" in sound_cpp and 'strncmp(tagName, "env", 3)' in sound_cpp, "env1Cycle..env4Cycle read & written in sound.cpp")


# 10. Multi-slot GRAIN FX support
with open("src/deluge/gui/menu_item/mod_fx/slot_menus.h") as f:
    slot_h = f.read()
check("val = ModFXType::NONE" not in slot_h, "slot_menus.h does not silently remap GRAIN to NONE")
check("enableGrainSlot(slot)" in mca_cpp and "processGrainFXSlot(1," in mca_cpp and "processGrainFXSlot(2," in mca_cpp, "mod_controllable_audio.cpp enables & runs GRAIN on slots 2 and 3")
check("delete grainFX2;" in mca_cpp and "delete grainFX3;" in mca_cpp, "~ModControllableAudio deletes grainFX2 and grainFX3")
check("if (grainFX)" in mca_cpp and "if (grainFX2)" in mca_cpp and "if (grainFX3)" in mca_cpp, "clearModFXMemory null-checks all 3 grainFX pointers")

print(f"\n=== STATIC AUDIT COMPLETE: {len(errors)} FAILURES ===")
sys.exit(1 if errors else 0)
