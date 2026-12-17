#!/usr/bin/env python3
"""Static & symmetry round-trip audit for custom XML serialization, cloneFrom(),
FXOrder, EnvelopeCycleMode, and multisample velocity layers.
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
MCA_CPP = (ROOT / "src/deluge/model/mod_controllable/mod_controllable_audio.cpp").read_text()
MCA_H = (ROOT / "src/deluge/model/mod_controllable/mod_controllable_audio.h").read_text()
SND_CPP = (ROOT / "src/deluge/processing/sound/sound.cpp").read_text()
GE_CPP = (ROOT / "src/deluge/model/global_effectable/global_effectable.cpp").read_text()
SLOT_MENUS = (ROOT / "src/deluge/gui/menu_item/mod_fx/slot_menus.h").read_text()

failures = []

def check(cond, msg):
    if not cond:
        failures.append(msg)
        print(f"FAIL: {msg}")
    else:
        print(f"PASS: {msg}")

# 1. Exact symmetry for all 11 ModFX2/3 + FXOrder fields across cloneFrom, write, Sound read, GE read
fields = [
    ("modFX2Type_", "modFX2Type"),
    ("modFX2Depth_", "modFX2Depth"),
    ("modFX2Rate_", "modFX2Rate"),
    ("modFX2Offset_", "modFX2Offset"),
    ("modFX2Feedback_", "modFX2Feedback"),
    ("modFX3Type_", "modFX3Type"),
    ("modFX3Depth_", "modFX3Depth"),
    ("modFX3Rate_", "modFX3Rate"),
    ("modFX3Offset_", "modFX3Offset"),
    ("modFX3Feedback_", "modFX3Feedback"),
    ("fxOrder_", "fxOrder"),
]

# Extract cloneFrom body
m_clone = re.search(r"void ModControllableAudio::cloneFrom\([^)]*\)\s*\{(.*?)\n\}", MCA_CPP, re.S)
check(m_clone is not None, "Found ModControllableAudio::cloneFrom()")
clone_body = m_clone.group(1) if m_clone else ""

for member, tag in fields:
    check(f"{member} = other->{member};" in clone_body, f"cloneFrom copies {member}")
    check(f'writer.writeAttribute("{tag}"' in MCA_CPP, f"ModControllableAudio writes XML attribute '{tag}'")
    check(f'!strcmp(tagName, "{tag}")' in SND_CPP, f"Sound::readTagFromFile reads XML tag '{tag}'")
    check(f'!strcmp(tagName, "{tag}")' in GE_CPP, f"GlobalEffectable::readTagFromFile reads XML tag '{tag}'")

# 2. Verify FXOrder clamping in both readers
check("fxOrder_ = (v >= 0 && v <= 2) ? static_cast<FXOrder>(v) : FXOrder::MOD_PRE_DLY;" in SND_CPP,
      "Sound clamps fxOrder to [0..2]")
check("fxOrder_ = (v >= 0 && v <= 2) ? static_cast<FXOrder>(v) : FXOrder::MOD_PRE_DLY;" in GE_CPP,
      "GlobalEffectable clamps fxOrder to [0..2]")

# 3. Verify envelopeCycleMode write/read for all 4 envelopes
check('char attrName[12] = "env1Cycle";' in SND_CPP and "for (int32_t e = 0; e < kNumEnvelopes; e++)" in SND_CPP,
      "Sound writes env1Cycle..env4Cycle attributes")
check('!strncmp(tagName, "env", 3)' in SND_CPP and '!strcmp(tagName + 4, "Cycle")' in SND_CPP,
      "Sound reads env1Cycle..env4Cycle attributes")
for e in range(4):
    check(f"envelopeCycleMode[{e}] = EnvelopeCycleMode::GATE;" in SND_CPP and
          f"envelopeCycleMode[{e}] = EnvelopeCycleMode::LOOP;" in SND_CPP,
          f"Sound reads nested <cycle> for envelope {e+1}")

# 4. Verify velocity layer XML read/write symmetry
check('writer.writeAttribute("rangeTopVelocity", range->topVelocity);' in SND_CPP,
      "Sound writes rangeTopVelocity when != 127")
check('!strcmp(tagName, "rangeTopVelocity")' in SND_CPP and "clamp<int32_t>(v, 0, 127)" in SND_CPP,
      "Sound reads and clamps rangeTopVelocity to [0..127]")
check("existingRange->topVelocity > tempRange->topVelocity" in SND_CPP,
      "Sound sorts same-topNote ranges by topVelocity ascending")

# 5. Verify slot_menus.h does not silently remap GRAIN -> NONE
check("ModFXType::GRAIN" not in SLOT_MENUS or "NONE" not in SLOT_MENUS,
      "slot_menus.h does not silently strip GRAIN on slots 2 & 3")

# 6. Verify non-GRAIN slots 2 & 3 pass independent offset/feedback with useAbsoluteParams=true
check("modfx2.processModFX(buffer, modFX2Type_, modFX2Rate_, modFX2Depth_, postFXVolume, unpatchedParams, anySoundComingIn, modFX2Offset_, modFX2Feedback_, true);" in MCA_CPP,
      "runModFX23 passes independent modFX2Offset_/modFX2Feedback_ with useAbsoluteParams=true")
check("modfx3.processModFX(buffer, modFX3Type_, modFX3Rate_, modFX3Depth_, postFXVolume, unpatchedParams, anySoundComingIn, modFX3Offset_, modFX3Feedback_, true);" in MCA_CPP,
      "runModFX23 passes independent modFX3Offset_/modFX3Feedback_ with useAbsoluteParams=true")

# 7. Verify all 3 ModFX processors are cleaned up / Grain pointers deleted in destructor
check("delete grainFX2;" in MCA_CPP and "delete grainFX3;" in MCA_CPP,
      "ModControllableAudio destructor deletes grainFX2 and grainFX3")

# 8. Check GlobalEffectable doesn't shadow cloneFrom without calling base
ge_clone = re.search(r"void GlobalEffectable::cloneFrom\([^)]*\)\s*\{(.*?)\n\}", GE_CPP, re.S)
if ge_clone:
    check("ModControllableAudio::cloneFrom" in ge_clone.group(1),
          "GlobalEffectable::cloneFrom calls ModControllableAudio::cloneFrom")
else:
    print("PASS: GlobalEffectable inherits ModControllableAudio::cloneFrom directly")

# 9. Verify Sound writes ModControllableAudio attributes (via writeToFile)
check("ModControllableAudio::writeAttributesToFile" in SND_CPP or "writeParamAttributesToFile" in SND_CPP,
      "Sound delegates ModFX attributes to base writer")

if failures:
    print(f"\nTOTAL FAILURES: {len(failures)}")
    sys.exit(1)
print("\nALL XML & CLONEFROM ROUND-TRIP AUDIT CHECKS PASSED (0 failures)!")
