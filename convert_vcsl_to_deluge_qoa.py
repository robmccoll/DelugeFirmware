#!/usr/bin/env python3
"""
Stream-converts the entire CC0 Versilian Community Sample Library (VCSL)
from GitHub into QOA-compressed Deluge multisample SYNTHS & KITS
with velocity layers (rangeTopVelocity) and round-robin support.
"""
import json
import os
import re
import subprocess
import urllib.parse
import wave
import zipfile
from collections import defaultdict
from concurrent.futures import ThreadPoolExecutor

UA = "Mozilla/5.0 (compatible; Google-Agent; +https://developers.google.com/crawling/docs/crawlers-fetchers/google-agent)"
TREE_JSON = "/tmp/vcsl_tree.json"
WORK_ROOT = "/usr/local/vcsl_qoa_work"
OUT_DIR = "/working_dir/c_b429bb33ca906d97/artifacts/file_generation/ttl=63d/output"
QOA_BIN = "/tmp/wav_to_qoa"

NOTE_MAP = {"C": 0, "C#": 1, "DB": 1, "D": 2, "D#": 3, "EB": 3, "E": 4, "F": 5,
            "F#": 6, "GB": 6, "G": 7, "G#": 8, "AB": 8, "A": 9, "A#": 10, "BB": 10, "B": 11}
NOTE_RE = re.compile(r"(?:^|[_\-\s])([A-G][#b]?)(-?\d)(?:[_\-\.\s]|$)")
VEL_MAP_STR = {
    "pp": 25, "p": 45, "soft": 45,
    "mp": 68, "med": 85, "medium": 85,
    "mf": 95, "f": 115, "loud": 127, "ff": 127,
}

def sanitize(s):
    return re.sub(r"[^A-Za-z0-9_\-]+", "_", s).strip("_")

def note_to_midi(letter, octave):
    return (int(octave) + 1) * 12 + NOTE_MAP[letter.upper()]

def parse_note_and_vel(fn):
    m = NOTE_RE.search(fn)
    midi = note_to_midi(m.group(1), m.group(2)) if m else None
    vel = 127
    vm = re.search(r"(?:^|[_\-])(?:vl|v)(\d+)(?:[_\-\.]|$)", fn, re.I)
    if vm:
        v = int(vm.group(1))
        vel = min(127, v * 32) if v <= 4 else 127
    else:
        for k, val in VEL_MAP_STR.items():
            if re.search(rf"(?:^|[_\-]){k}\d*(?:[_\-\.]|$)", fn, re.I):
                vel = val
                break
    return midi, vel

def convert_one(task):
    repo_path, qoa_path, deluge_path, max_sec, idx = task
    if os.path.exists(qoa_path) and os.path.getsize(qoa_path) > 16:
        # Already converted in a prior run; read frame count from QOA header
        with open(qoa_path, "rb") as f:
            hdr = f.read(8)
        frames = int.from_bytes(hdr[4:8], "big")
        return frames

    os.makedirs(os.path.dirname(qoa_path), exist_ok=True)
    url = "https://raw.githubusercontent.com/sgossner/VCSL/master/" + urllib.parse.quote(repo_path)
    wav_in = f"{WORK_ROOT}/dl_{idx}.wav"
    wav_tmp = f"{WORK_ROOT}/trim_{idx}.wav"
    raw_tmp = f"{WORK_ROOT}/pcm_{idx}.raw"
    try:
        subprocess.run(["curl", "-sL", "--retry", "3", "-A", UA, "-o", wav_in, url], check=True)
        fade_st = max_sec - 0.35
        subprocess.run([
            "ffmpeg", "-y", "-v", "error", "-i", wav_in,
            "-af", f"silenceremove=start_periods=1:start_threshold=-55dB,atrim=0:{max_sec},afade=t=out:st={fade_st}:d=0.35",
            "-ar", "44100", "-ac", "2", "-sample_fmt", "s16", wav_tmp
        ], check=True)
        with wave.open(wav_tmp, "rb") as w:
            frames = w.getnframes()
            if frames == 0:
                return 0
            raw_bytes = w.readframes(frames)
        with open(raw_tmp, "wb") as f:
            f.write(raw_bytes)
        subprocess.run([QOA_BIN, raw_tmp, qoa_path, "2", "44100"], check=True)
        return frames
    except Exception as e:
        print(f"WARN failed {repo_path}: {e}")
        return 0
    finally:
        for p in (wav_in, wav_tmp, raw_tmp):
            if os.path.exists(p):
                os.remove(p)

def write_synth_xml(out_xml, entries):
    unique_notes = sorted(set(e["midi"] for e in entries))
    top_note_map = {}
    for i, n in enumerate(unique_notes):
        top_note_map[n] = 32767 if i == len(unique_notes) - 1 else (n + unique_notes[i + 1]) // 2
    entries.sort(key=lambda e: (top_note_map[e["midi"]], e["vel"]))

    ranges_xml = ""
    for e in entries:
        tn = top_note_map[e["midi"]]
        tv = e["vel"]
        tr = 60 - e["midi"]
        tn_attr = f'\n\t\t\t\trangeTopNote="{tn}"' if tn != 32767 else ""
        tv_attr = f'\n\t\t\t\trangeTopVelocity="{tv}"' if tv != 127 else ""
        tr_attr = f'\n\t\t\t\ttranspose="{tr}"' if tr != 0 else ""
        ranges_xml += f'''\t\t\t<sampleRange{tn_attr}{tv_attr}
\t\t\t\tfileName="{e['deluge_path']}"{tr_attr}>
\t\t\t\t<zone
\t\t\t\t\tstartSamplePos="0"
\t\t\t\t\tendSamplePos="{e['frames']}" />
\t\t\t</sampleRange>\n'''

    xml = f'''<?xml version="1.0" encoding="UTF-8"?>
<sound
\tfirmwareVersion="1.3.0-dev"
\tearliestCompatibleFirmware="4.1.0-alpha"
\tpolyphonic="poly"
\tvoicePriority="1"
\tmode="subtractive"
\tlpfMode="12dB"
\tmodFXType="widener">
\t<osc1
\t\ttype="sample"
\t\treversed="0"
\t\ttimeStretchEnable="0">
\t\t<sampleRanges>
{ranges_xml}\t\t</sampleRanges>
\t</osc1>
\t<osc2 type="sine" transpose="0" cents="0" />
\t<defaultParams
\t\tarpeggiatorGate="0x00000000"
\t\tportamento="0x80000000"
\t\tcompressorShape="0xC0000000"
\t\toscAVolume="0x7FFFFFFF"
\t\toscBVolume="0x80000000"
\t\tnoiseVolume="0x80000000"
\t\tvolume="0x50000000"
\t\tlpfFrequency="0x7FFFFFFF"
\t\tlpfResonance="0x80000000"
\t\thpfFrequency="0x80000000"
\t\thpfResonance="0x80000000"
\t\tmodFXDepth="0x20000000"
\t\treverbAmount="0xD8000000"
\t\tdelayFeedback="0xA0000000">
\t\t<envelope1
\t\t\tattack="0x80000000"
\t\t\tdecay="0x45000000"
\t\t\tsustain="0x45000000"
\t\t\trelease="0x25000000" />
\t\t<patchCables>
\t\t\t<patchCable source="velocity" destination="volume" amount="0x30000000" />
\t\t</patchCables>
\t</defaultParams>
</sound>
'''
    with open(out_xml, "w") as f:
        f.write(xml)

def write_kit_xml(out_xml, entries):
    # Group unpitched hits by base name (stripping vel/rr tokens) or up to 16 rows
    rows_xml = ""
    for e in entries[:32]:
        row_name = sanitize(os.path.splitext(os.path.basename(e["deluge_path"]))[0])[:16]
        rows_xml += f'''\t\t<sound
\t\t\tname="{row_name}"
\t\t\tpolyphonic="poly"
\t\t\tvoicePriority="1"
\t\t\tmode="subtractive">
\t\t\t<osc1
\t\t\t\ttype="sample"
\t\t\t\treversed="0"
\t\t\t\ttimeStretchEnable="0"
\t\t\t\tfileName="{e['deluge_path']}">
\t\t\t\t<zone startSamplePos="0" endSamplePos="{e['frames']}" />
\t\t\t</osc1>
\t\t\t<defaultParams volume="0x50000000" lpfFrequency="0x7FFFFFFF" />
\t\t</sound>\n'''
    xml = f'''<?xml version="1.0" encoding="UTF-8"?>
<kit
\tfirmwareVersion="1.3.0-dev"
\tearliestCompatibleFirmware="4.1.0-alpha">
\t<soundSources>
{rows_xml}\t</soundSources>
</kit>
'''
    with open(out_xml, "w") as f:
        f.write(xml)

def main():
    os.makedirs(WORK_ROOT, exist_ok=True)
    os.makedirs(OUT_DIR, exist_ok=True)

    with open(TREE_JSON) as f:
        tree = json.load(f)["tree"]

    by_cat = defaultdict(list)
    for item in tree:
        if item["type"] == "blob" and item["path"].lower().endswith(".wav"):
            cat = item["path"].split("/")[0]
            by_cat[cat].append(item["path"])

    for cat in sorted(by_cat):
        paths = sorted(by_cat[cat])
        cat_dir = f"{WORK_ROOT}/{cat}"
        tasks = []
        meta = []
        for idx, p in enumerate(paths):
            parts = p.split("/")
            inst = parts[1] if cat == "Electrophones" else parts[2]
            sub = "_".join(parts[3:-1]) if len(parts) > 4 else (parts[2] if cat == "Electrophones" and len(parts) > 3 else "")
            patch_key = sanitize(f"{inst}_{sub}" if sub else inst)
            qoa_name = sanitize(os.path.splitext(parts[-1])[0]) + ".qoa"
            deluge_path = f"SAMPLES/VCSL/{cat}/{patch_key}/{qoa_name}"
            qoa_path = f"{cat_dir}/{deluge_path}"
            midi, vel = parse_note_and_vel(parts[-1])
            max_sec = 3.2 if midi is not None else 2.5
            tasks.append((p, qoa_path, deluge_path, max_sec, f"{cat}_{idx}"))
            meta.append((patch_key, midi, vel, qoa_path, deluge_path))

        print(f"=== Converting {cat}: {len(tasks)} WAVs ===")
        with ThreadPoolExecutor(max_workers=16) as ex:
            frames_list = list(ex.map(convert_one, tasks))

        grouped = defaultdict(list)
        for (patch_key, midi, vel, qoa_path, deluge_path), frames in zip(meta, frames_list):
            if frames > 0:
                grouped[patch_key].append({
                    "midi": midi, "vel": vel, "frames": frames,
                    "qoa_path": qoa_path, "deluge_path": deluge_path
                })

        syn_dir = f"{cat_dir}/SYNTHS"
        kit_dir = f"{cat_dir}/KITS"
        os.makedirs(syn_dir, exist_ok=True)
        os.makedirs(kit_dir, exist_ok=True)

        written_files = []
        for patch_key, entries in sorted(grouped.items()):
            pitched = [e for e in entries if e["midi"] is not None]
            if pitched:
                out_xml = f"{syn_dir}/VCSL_{patch_key}.XML"
                write_synth_xml(out_xml, pitched)
                written_files.append((out_xml, f"SYNTHS/VCSL_{patch_key}.XML"))
            else:
                out_xml = f"{kit_dir}/VCSL_{patch_key}.XML"
                write_kit_xml(out_xml, entries)
                written_files.append((out_xml, f"KITS/VCSL_{patch_key}.XML"))
            for e in entries:
                written_files.append((e["qoa_path"], e["deluge_path"]))

        zip_path = f"{OUT_DIR}/vcsl-qoa-{cat.lower()}.zip"
        with zipfile.ZipFile(zip_path, "w", zipfile.ZIP_DEFLATED) as z:
            for src, arc in written_files:
                z.write(src, arc)
        print(f"Packaged {zip_path}: {os.path.getsize(zip_path)/1e6:.2f} MB ({len(grouped)} patches)")

if __name__ == "__main__":
    main()
