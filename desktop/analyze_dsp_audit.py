#!/usr/bin/env python3
"""Analyze float32 DSP quality audit captures from /tmp/dsp_audit."""
import glob
import os
import sys
import numpy as np

SR = 44100.0
AUDIT_DIR = sys.argv[1] if len(sys.argv) > 1 else "/tmp/dsp_audit"


def load(name):
    return np.fromfile(os.path.join(AUDIT_DIR, name + ".f32"), dtype=np.float32)


def db(x):
    return 20.0 * np.log10(max(float(x), 1e-9))


def rms(x):
    return float(np.sqrt(np.mean(x.astype(np.float64) ** 2))) if len(x) else 0.0


def spectral_stats(x, f0_hint=None):
    x = x.astype(np.float64)
    x = x - np.mean(x)
    if np.max(np.abs(x)) < 1e-9:
        return dict(peak_hz=0.0, centroid=0.0, thd_db=-99.0, low=0.0, mid=0.0, high=0.0, hf_alias_db=-99.0)
    win = np.hanning(len(x))
    mag = np.abs(np.fft.rfft(x * win))
    freqs = np.fft.rfftfreq(len(x), 1.0 / SR)
    power = mag ** 2
    tot = np.sum(power) + 1e-18
    peak_idx = int(np.argmax(mag[1:]) + 1)
    peak_hz = float(freqs[peak_idx])
    centroid = float(np.sum(freqs * power) / tot)
    low = float(np.sum(power[freqs < 400.0]) / tot)
    mid = float(np.sum(power[(freqs >= 400.0) & (freqs < 3000.0)]) / tot)
    high = float(np.sum(power[freqs >= 3000.0]) / tot)

    thd_db = -99.0
    hf_alias_db = -99.0
    if f0_hint is not None:
        # Energy within +-25 Hz of fundamental vs harmonics
        f_mask = np.abs(freqs - f0_hint) < 25.0
        f_pow = np.sum(power[f_mask]) + 1e-18
        h_pow = 0.0
        for k in range(2, 16):
            hk = k * f0_hint
            if hk > SR / 2 - 50:
                break
            h_pow += np.sum(power[np.abs(freqs - hk) < 25.0])
        thd_db = 10.0 * np.log10(max(h_pow, 1e-18) / f_pow)
        # Non-harmonic aliasing energy (for 3520 Hz high note)
        harm_mask = np.zeros_like(freqs, dtype=bool)
        for k in range(1, 8):
            harm_mask |= np.abs(freqs - k * f0_hint) < 120.0
        alias_pow = np.sum(power[(~harm_mask) & (freqs > 200.0)])
        hf_alias_db = 10.0 * np.log10(max(alias_pow, 1e-18) / tot)

    return dict(peak_hz=peak_hz, centroid=centroid, thd_db=thd_db, low=low, mid=mid, high=high, hf_alias_db=hf_alias_db)


def zipper_ratio(x, steady_dx):
    dx = np.abs(np.diff(x.astype(np.float64)))
    if len(dx) == 0:
        return 0.0
    return float(np.max(dx) / max(steady_dx, 1e-6))


def main():
    print("=== 1. CUSTOM OSCILLATORS (9) ===")
    print(f"{'Name':16s} {'Peak':>6s} {'PeakHz':>7s} {'Cent_m0':>8s} {'Cent_m50':>8s} {'THD_m50':>8s} {'Alias3.5k':>10s} {'ZipX':>6s}")
    osc_flags = []
    for p in sorted(glob.glob(os.path.join(AUDIT_DIR, "osc_*_220_m0.f32"))):
        name = os.path.basename(p)[len("osc_"):-len("_220_m0.f32")]
        m0 = load(f"osc_{name}_220_m0")
        m50 = load(f"osc_{name}_220_m50")
        hi = load(f"osc_{name}_3520_m37")
        rmp = load(f"osc_{name}_ramp")
        s0 = spectral_stats(m0, 220.0)
        s50 = spectral_stats(m50, 220.0)
        shi = spectral_stats(hi, 3520.0)
        # Expected steady dx for a 220 Hz wave scaled to ~peak
        steady_dx = float(np.percentile(np.abs(np.diff(m50)), 99.0))
        zx = zipper_ratio(rmp, steady_dx)
        pk = float(max(np.max(np.abs(m0)), np.max(np.abs(m50))))
        print(f"{name:16s} {pk:6.3f} {s50['peak_hz']:7.1f} {s0['centroid']:8.0f} {s50['centroid']:8.0f} {s50['thd_db']:7.1f}dB {shi['hf_alias_db']:8.1f}dB {zx:6.2f}")
        if zx > 5.0:
            osc_flags.append(f"OSC {name}: high ramp discontinuity ratio ({zx:.2f}x)")
        if shi["hf_alias_db"] > -12.0:
            osc_flags.append(f"OSC {name}: notable non-harmonic/aliasing energy at 3520 Hz ({shi['hf_alias_db']:.1f} dB)")
        if abs(s50["peak_hz"] - 220.0) > 15.0 and name not in ("SuperSaw", "ModalOsc", "GranularOsc"):
            osc_flags.append(f"OSC {name}: peak frequency {s50['peak_hz']:.1f} Hz drifted from 220 Hz")

    print("\n=== 2. FILTERS (8 modes, white noise @ res=25) ===")
    print(f"{'Name':14s} {'Cent_c10':>9s} {'Cent_c25':>9s} {'Cent_c42':>9s} {'RMS_c10':>8s} {'RMS_c25':>8s} {'RMS_c42':>8s} {'Trend'}")
    flt_flags = []
    for p in sorted(glob.glob(os.path.join(AUDIT_DIR, "flt_*_c10.f32"))):
        name = os.path.basename(p)[len("flt_"):-len("_c10.f32")]
        cs, rs = [], []
        for c in (10, 25, 42):
            buf = load(f"flt_{name}_c{c}")
            L = buf[0::2]
            cs.append(spectral_stats(L)["centroid"])
            rs.append(db(rms(L)))
        trend = "UP" if cs[2] > cs[0] + 100 else ("DOWN" if cs[2] < cs[0] - 100 else "FLAT")
        print(f"{name:14s} {cs[0]:9.0f} {cs[1]:9.0f} {cs[2]:9.0f} {rs[0]:7.1f}d {rs[1]:7.1f}d {rs[2]:7.1f}d {trend}")
        if trend == "FLAT":
            flt_flags.append(f"FLT {name}: centroid barely moved across cut 10->42 ({cs[0]:.0f}->{cs[2]:.0f} Hz)")
        if rs[1] < -55.0:
            flt_flags.append(f"FLT {name}: very quiet mid-cutoff RMS ({rs[1]:.1f} dBFS)")

    print("\n=== 3. ModFX MODES (32 active, sine/burst/noise/ramp @ r=25 d=35 o=30 f=28) ===")
    print(f"{'Name':14s} {'Peak':>5s} {'THD':>7s} {'L/R_r':>6s} {'N_Cent':>7s} {'Burst_0':>7s} {'Tail_1':>7s} {'Tail_2':>7s} {'ZipX':>6s}")
    fx_flags = []
    for p in sorted(glob.glob(os.path.join(AUDIT_DIR, "fx_*_sine.f32"))):
        name = os.path.basename(p)[len("fx_"):-len("_sine.f32")]
        sin = load(f"fx_{name}_sine")
        bst = load(f"fx_{name}_burst")
        noi = load(f"fx_{name}_noise")
        rmp = load(f"fx_{name}_ramp")
        sL, sR = sin[0::2], sin[1::2]
        nL = noi[0::2]
        bL = bst[0::2]
        rL = rmp[0::2]
        ss = spectral_stats(sL, 440.0)
        sn = spectral_stats(nL)
        pk = float(np.max(np.abs(sin)))
        if np.std(sL) > 1e-7 and np.std(sR) > 1e-7:
            lr_corr = float(np.corrcoef(sL, sR)[0, 1])
        else:
            lr_corr = 1.0
        # Burst envelope: 0..0.25s active, 0.25..0.50s early tail, 0.50..0.75s late tail
        b0 = db(rms(bL[:11025]))
        b1 = db(rms(bL[11025:22050]))
        b2 = db(rms(bL[22050:33075]))
        steady_dx = float(np.percentile(np.abs(np.diff(sL)), 99.0))
        zx = zipper_ratio(rL, steady_dx)
        print(f"{name:14s} {pk:5.2f} {ss['thd_db']:6.1f}d {lr_corr:6.2f} {sn['centroid']:7.0f} {b0:6.1f}d {b1:6.1f}d {b2:6.1f}d {zx:6.2f}")
        if pk < 0.02:
            fx_flags.append(f"FX {name}: very quiet sine output (peak={pk:.4f})")
        if pk > 0.99:
            fx_flags.append(f"FX {name}: hitting full scale / near clipping on 0.35 input (peak={pk:.3f})")
        if zx > 6.0:
            fx_flags.append(f"FX {name}: high depth-ramp click/zipper ratio ({zx:.2f}x)")
        if np.abs(np.mean(sL)) > 0.08:
            fx_flags.append(f"FX {name}: noticeable DC offset ({np.mean(sL):.3f})")

    print("\n=== FLAGGED ITEMS ===")
    all_flags = osc_flags + flt_flags + fx_flags
    if not all_flags:
        print("None!")
    else:
        for f in all_flags:
            print(" -", f)


if __name__ == "__main__":
    main()
