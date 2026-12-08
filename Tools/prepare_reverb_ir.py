"""Turns a recorded room impulse response into the file TubeForge's reverb plays (Resources/reverb/<name>.wav + .json).

    python Tools/prepare_reverb_ir.py <source.wav> <out-dir> <name> --format stereo|ambix|fuma|mono
                                      [--early-ms 80] [--channels 0,1] [--mic-angle 50] [--plot out.png]

What it does, in order:
  1. reads the recording (16/24/32-bit or float WAV) and makes a stereo pair from it:
       stereo   the first two channels (or --channels a,b)
       ambix    first-order B-format, ACN order W Y Z X, SN3D: two virtual cardioids at +-mic-angle degrees
       fuma     first-order B-format, W X Y Z with W at -3 dB: the same pair
       mono     one channel, copied to both sides
  2. resamples it to 48 kHz (polyphase, Kaiser window)
  3. finds the direct sound and starts the IR there; the direct sound itself is taken out, because TubeForge plays the
     dry signal on its own: what is left is the room, from its first reflection on, with its natural gap kept
  4. finds where the decay sinks into the recording's noise floor (per octave band, Lundeby-style) and replaces
     everything after it with a continuation of the room's own decay: noise with the room's spectrum, decay per
     band and left/right coherence, cross-faded in, down to -120 dB.  So the tail is clean and can be lengthened.
  5. measures what the plugin needs to change it: RT60 per octave 125 Hz .. 8 kHz (T30 on the clean IR) -> the .json
  6. --slap: adds the discrete echoes of a stadium bowl (the stands across the field): each one a short, dull copy of
     the room's first reflections, at the given delay, level (dB under the IR's peak) and side (-1 left .. 1 right)
  7. writes <name>.flac (48 kHz, stereo, 24-bit; needs the soundfile package) or a float WAV without it, and
     <name>.json with the RT60s, the early time, the place and the credit.  The audio is stored "flattened": times
     10^(3 t / flatRt), the inverse of the slowest band's decay, so 24 bits reach far below -200 dB in the tail
     (the plugin lengthens the decay by up to 2x, which lifts the tail by up to 100 dB); the plugin undoes it.
"""
import argparse
import json
import math
import os
import sys

import numpy as np
from scipy import signal
from scipy.io import wavfile

FS = 48000
BANDS = [125, 250, 500, 1000, 2000, 4000, 8000]


def read_wav(path):
    rate, data = wavfile.read(path)
    if data.dtype == np.int16:
        x = data.astype(np.float64) / 32768.0
    elif data.dtype == np.int32:
        x = data.astype(np.float64) / 2147483648.0
    elif data.dtype == np.uint8:
        x = (data.astype(np.float64) - 128.0) / 128.0
    else:
        x = data.astype(np.float64)
    if x.ndim == 1:
        x = x[:, None]
    return rate, x.T  # channels x samples


def diffuse_eq(x, fmt, rate):
    """Calibrates the figure-8 channels of a B-format IR on its own diffuse tail: there, each of X, Y and Z carries
    sqrt(2/3) of W's level (FuMa) or 1/sqrt(3) of it (SN3D).  Fixes sets whose channel gains are off.  Measured
    200 Hz .. 4 kHz, from 50 ms to 300 ms after the direct sound."""
    sos = signal.butter(4, [200, 4000], btype="bandpass", fs=rate, output="sos")
    b = signal.sosfiltfilt(sos, x, axis=1)
    pk = int(np.argmax(np.abs(x[0])))
    seg = b[:, pk + int(0.05 * rate):pk + int(0.30 * rate)]
    rms = np.sqrt(np.mean(seg ** 2, axis=1))
    want = math.sqrt(2.0 / 3.0) if fmt == "fuma" else 1.0 / math.sqrt(3.0)
    x = x.copy()
    for c in range(1, 4):
        g = want * rms[0] / (rms[c] + 1e-30)
        print(f"  diffuse-field gain, channel {c}: {20 * math.log10(g):+.1f} dB")
        x[c] *= g
    return x


def to_stereo(x, fmt, channels, angle_deg):
    a = math.radians(angle_deg)
    if fmt == "stereo":
        i, j = channels if channels else (0, 1)
        return np.stack([x[i], x[j]])
    if fmt == "mono":
        i = channels[0] if channels else 0
        return np.stack([x[i], x[i]])
    if fmt == "ambix":       # ACN: W Y Z X, SN3D (W at unit gain)
        w, y, xx = x[0], x[1], x[3]
    elif fmt == "fuma":      # W X Y Z, W at -3 dB
        w, xx, y = x[0] * math.sqrt(2.0), x[1], x[2]
    else:
        raise SystemExit("unknown format " + fmt)
    # a cardioid aimed at azimuth phi (anticlockwise from the front, so +phi is to the left)
    left = 0.5 * w + 0.5 * (xx * math.cos(a) + y * math.sin(a))
    right = 0.5 * w + 0.5 * (xx * math.cos(a) - y * math.sin(a))
    return np.stack([left, right])


def resample(x, rate):
    if rate == FS:
        return x
    g = math.gcd(int(rate), FS)
    return signal.resample_poly(x, FS // g, int(rate) // g, axis=1, window=("kaiser", 10.0))


def octave_sos(fc):
    lo, hi = fc / math.sqrt(2.0), min(fc * math.sqrt(2.0), FS * 0.45)
    return signal.butter(4, [lo, hi], btype="bandpass", fs=FS, output="sos")


def energy_db(x, win):
    e = signal.fftconvolve(x * x, np.ones(win) / win, mode="same")
    return 10.0 * np.log10(np.maximum(e, 0.0) + 1e-30)   # an FFT convolution can leave tiny negative values


def noise_point(band):
    """Where this band's decay meets its noise floor (samples), and the noise level (dB): an iteration in the spirit
    of Lundeby et al. (1995): the noise, a regression line on the decay, the crossing, again."""
    win = int(0.010 * FS)
    env = energy_db(band, win)[::win // 2]
    hop = win // 2
    n = len(env)
    # the noise: the median of the last 40 % (a median, so a rise at the very end, which some measurement sets
    # have, or the decay still running into that stretch, does not pull it)
    noise = np.median(env[int(n * 0.6):])
    peak_i = int(np.argmax(env))
    cross = n - 1
    for _ in range(5):
        top = env[peak_i]
        hi_i = peak_i
        # the regression range: from 5 dB under the peak to 10 dB over the noise
        lo_db, hi_db = noise + 10.0, top - 5.0
        # the decay from the peak until it first reaches noise + 10 dB (never anything after that: a set can have a
        # rise at its very end)
        below = np.where(env[peak_i:] < lo_db)[0]
        end_i = peak_i + (int(below[0]) if len(below) else n - peak_i)
        idx = np.where(env[peak_i:end_i] <= hi_db)[0] + peak_i
        if len(idx) < 4 or hi_db - lo_db < 10.0:
            break
        slope, icpt = np.polyfit(idx.astype(float), env[idx], 1)
        if slope >= 0:
            break
        new_cross = int(min(n - 1, max(hi_i + 1, (noise - icpt) / slope)))
        # the noise again, from after the crossing plus a margin of the decay's 10 dB
        start = min(n - 2, new_cross + int(10.0 / -slope))
        noise = np.median(env[start:]) if start < n - 1 else noise
        if abs(new_cross - cross) < 2:
            cross = new_cross
            break
        cross = new_cross
    return cross * hop, noise


def schroeder_rt(band, lo=-5.0, hi=-35.0):
    e = np.cumsum((band * band)[::-1])[::-1]
    edc = 10.0 * np.log10(e / e[0] + 1e-30)
    i0 = np.argmax(edc <= lo)
    i1 = np.argmax(edc <= hi)
    if i1 <= i0 + 10:
        return float("nan")
    t = np.arange(i0, i1) / FS
    slope, _ = np.polyfit(t, edc[i0:i1], 1)
    return -60.0 / slope


def extend_tail(ir, cut):
    """Replaces ir[:, cut:] by a continuation of the decay: STFT frames of noise whose magnitude per bin carries on
    from the recording's last clean stretch, with the decay rate of its band and its left/right coherence."""
    nfft, hop = 4096, 1024
    win = signal.windows.hann(nfft, sym=False)
    freqs = np.fft.rfftfreq(nfft, 1.0 / FS)
    # the last clean stretch: 300 ms (or less on short rooms) before the cut
    span = min(int(0.30 * FS), cut // 2)
    ref0 = cut - span
    frames = []
    for s in range(ref0, cut - nfft + 1, hop // 2):
        frames.append(np.fft.rfft(ir[:, s:s + nfft] * win, axis=1))
    if not frames:
        return ir
    F = np.array(frames)                       # frames x 2 x bins
    mag2 = np.mean(np.abs(F) ** 2, axis=0)     # 2 x bins, at the stretch's middle
    t_ref = (ref0 + cut) / 2.0 / FS
    cross = np.mean(F[:, 0, :] * np.conj(F[:, 1, :]), axis=0)
    coh = np.real(cross) / np.sqrt(mag2[0] * mag2[1] + 1e-30)
    # smooth over frequency (third of an octave), so single bins don't stick out
    def smooth(v):
        out = np.empty_like(v)
        for k in range(len(v)):
            lo, hi = int(k / 1.12), int(k * 1.12) + 1
            out[k] = np.mean(v[max(lo, 0):max(hi, lo + 1)])
        return out
    mag2 = np.stack([smooth(mag2[0]), smooth(mag2[1])])
    coh = np.clip(smooth(coh), 0.0, 0.98)
    # decay rate per bin from the bands' RT60 on the clean part
    rts = []
    for fc in BANDS:
        if fc * math.sqrt(2) > FS * 0.45:
            rts.append(rts[-1])
            continue
        b = signal.sosfiltfilt(octave_sos(fc), ir[:, :cut], axis=1)
        r = np.nanmean([schroeder_rt(b[0], -5, -25), schroeder_rt(b[1], -5, -25)])
        rts.append(r if np.isfinite(r) else (rts[-1] if rts else 1.0))
    rts = np.array(rts)
    lf = np.log2(np.clip(freqs, BANDS[0], BANDS[-1]) / BANDS[0])
    rt_bin = np.interp(lf, np.arange(len(BANDS)), rts)
    # length: the slowest band 120 dB under its level at the cut, and at least 3.6 RT60 (-216 dB): enough for the
    # plugin to play it at twice its decay down to -105 dB
    total = max(cut + int(max(rts) * 2.0 * FS), int(max(rts) * 3.6 * FS)) + nfft
    out = np.zeros((2, total))
    out[:, :ir.shape[1]] = ir[:, :total] if ir.shape[1] >= total else ir
    rng = np.random.default_rng(20261208)
    tail = np.zeros((2, total + nfft))
    wsum = np.zeros(total + nfft)
    start = cut - span // 2
    for s in range(start - nfft // 2, total, hop):
        tc = (s + nfft / 2) / FS
        g = np.sqrt(mag2) * 10.0 ** (-3.0 * (tc - t_ref) / rt_bin)   # amplitude: -60 dB per RT60
        n1 = rng.standard_normal(len(freqs)) + 1j * rng.standard_normal(len(freqs))
        n2 = rng.standard_normal(len(freqs)) + 1j * rng.standard_normal(len(freqs))
        sl = g[0] * n1 / math.sqrt(2)
        sr = g[1] * (coh * n1 + np.sqrt(1 - coh ** 2) * n2) / math.sqrt(2)
        fl = np.fft.irfft(sl, nfft) * win
        fr = np.fft.irfft(sr, nfft) * win
        a = max(s, 0)
        o = a - s
        e = min(s + nfft, total + nfft)
        tail[0, a:e] += fl[o:o + e - a]
        tail[1, a:e] += fr[o:o + e - a]
        wsum[a:e] += (win * win)[o:o + e - a]
    tail = tail[:, :total]
    # level match: the synthetic tail and the recording over the reference stretch must carry the same energy
    a0, a1 = cut - span // 2, cut
    er = np.sum(out[:, a0:a1] ** 2)
    es = np.sum(tail[:, a0:a1] ** 2)
    if es > 0:
        tail *= math.sqrt(er / es)
    # cross-fade from the recording to the continuation over the stretch's last half
    fade = np.zeros(total)
    fade[a1:] = 1.0
    fade[a0:a1] = 0.5 - 0.5 * np.cos(np.pi * np.arange(a1 - a0) / (a1 - a0))
    out = out * (1.0 - fade) + tail * fade
    return out


def add_slap(ir, spec):
    """The echoes off far walls (a stadium's stands): the room's first 30 ms of reflections, low-passed as by 100 m+
    of air and a concrete bowl (2.5 kHz), as a short burst at each delay; the room's tail carries on underneath."""
    burst = ir[:, :int(0.030 * FS)].copy()
    burst *= signal.windows.tukey(burst.shape[1], 0.5)[None, :]
    burst = signal.sosfilt(signal.butter(2, 2500, fs=FS, output="sos"), burst, axis=1)
    burst = signal.sosfilt(signal.butter(1, 150, btype="high", fs=FS, output="sos"), burst, axis=1)
    peak = np.max(np.abs(ir))
    bpk = np.max(np.abs(burst)) + 1e-30
    out = ir.copy()
    for item in spec.split(","):
        ms, db, side = (float(v) for v in item.split(":"))
        d = int(ms * 0.001 * FS)
        g = peak / bpk * 10.0 ** (db / 20.0)
        gl, gr = math.sqrt(0.5 * (1.0 - side)), math.sqrt(0.5 * (1.0 + side))
        mono = 0.5 * (burst[0] + burst[1])
        n = min(burst.shape[1], out.shape[1] - d)
        if n <= 0:
            continue
        out[0, d:d + n] += g * gl * math.sqrt(2) * mono[:n]
        out[1, d:d + n] += g * gr * math.sqrt(2) * mono[:n]
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("source")
    ap.add_argument("outdir")
    ap.add_argument("name")
    ap.add_argument("--format", required=True, choices=["stereo", "ambix", "fuma", "mono"])
    ap.add_argument("--channels", default="")
    ap.add_argument("--mic-angle", type=float, default=50.0)
    ap.add_argument("--early-ms", type=float, default=80.0)
    ap.add_argument("--max-seconds", type=float, default=0.0, help="cut the source here first (0: all of it)")
    ap.add_argument("--plot", default="")
    ap.add_argument("--slap", default="", help="ms:dB:side,... e.g. 260:-16:-0.4,440:-12:0.3")
    ap.add_argument("--start-s", type=float, default=0.0, help="skip this much of the source first (seconds)")
    ap.add_argument("--place", default="")
    ap.add_argument("--credit", default="")
    ap.add_argument("--diffuse-eq", action="store_true", help="B-format: calibrate X, Y, Z on the diffuse tail")
    a = ap.parse_args()

    rate, x = read_wav(a.source)
    ch = [int(c) for c in a.channels.split(",")] if a.channels else None
    if a.diffuse_eq and a.format in ("fuma", "ambix"):
        x = diffuse_eq(x, a.format, rate)
    st = to_stereo(x, a.format, ch, a.mic_angle)
    if a.start_s > 0:
        st = st[:, int(a.start_s * rate):]
    st = resample(st, rate)
    if a.max_seconds > 0:
        st = st[:, :int(a.max_seconds * FS)]

    # the direct sound: the first sample within 6 dB of the peak, then back to where it starts (20 dB under)
    env = np.max(np.abs(st), axis=0)
    peak = env.max()
    first = int(np.argmax(env >= peak * 0.5))
    onset = first
    while onset > 0 and env[onset - 1] > peak * 0.1:
        onset -= 1
    st = st[:, max(0, onset - int(0.0005 * FS)):]
    # take the direct sound out: zero until 1.5 ms after it starts, raised-cosine in over the next 1.5 ms
    d0, d1 = int(0.0020 * FS), int(0.0035 * FS)
    ramp = np.ones(st.shape[1])
    ramp[:d0] = 0.0
    ramp[d0:d1] = 0.5 - 0.5 * np.cos(np.pi * np.arange(d1 - d0) / (d1 - d0))
    st = st * ramp

    # where the recording sinks into its noise, per octave (125 Hz .. 16 kHz): each band continues its own decay from
    # its own crossing (the highs of a hall reach the noise floor long before the lows), and the bands are put back
    # together with complementary zero-phase masks (they sum to exactly 1)
    split_hz = BANDS + [16000]
    cuts = []
    for fc in split_hz:
        b = signal.sosfiltfilt(octave_sos(fc), st, axis=1)
        c, _ = noise_point(b[0] + b[1])
        if c >= st.shape[1] - int(0.1 * FS) and cuts:
            c = cuts[-1]                    # no crossing found (a band that is noise all along): the band below's
        cuts.append(max(int(c), int(0.15 * FS)))
    print("  noise reached at " + ", ".join(f"{f} Hz {c / FS:.2f} s" for f, c in zip(split_hz, cuts)))
    cut = int(np.median(cuts))
    exts = {}
    for c in sorted(set(cuts)):
        exts[c] = extend_tail(st, c)
    total = max(e.shape[1] for e in exts.values())
    nfft = 1 << int(math.ceil(math.log2(total)))
    freqs = np.fft.rfftfreq(nfft, 1.0 / FS)
    lf = np.log2(np.maximum(freqs, 1.0))
    centres = np.log2(np.array(split_hz, dtype=float))
    spec = np.zeros((2, len(freqs)), dtype=complex)
    for i, c in enumerate(cuts):
        # raised cosine in log frequency between this band's centre and its neighbours'
        m = np.ones(len(freqs))
        if i > 0:
            lo = centres[i - 1]
            m = np.where(lf < lo, 0.0, np.where(lf < centres[i], 0.5 - 0.5 * np.cos(np.pi * (lf - lo) / (centres[i] - lo)), m))
        if i < len(cuts) - 1:
            hi = centres[i + 1]
            m = np.where(lf > hi, 0.0, np.where(lf > centres[i], 0.5 + 0.5 * np.cos(np.pi * (lf - centres[i]) / (hi - centres[i])), m))
        e = np.zeros((2, nfft))
        e[:, :exts[c].shape[1]] = exts[c]
        spec += np.fft.rfft(e, axis=1) * m[None, :]
    clean = np.fft.irfft(spec, nfft, axis=1)[:, :total]

    if a.slap:
        clean = add_slap(clean, a.slap)

    # RT60 per band on the clean IR (T30)
    rts = []
    for fc in BANDS:
        if fc * math.sqrt(2) > FS * 0.45:
            rts.append(rts[-1])
            continue
        b = signal.sosfiltfilt(octave_sos(fc), clean, axis=1)
        rts.append(float(np.nanmean([schroeder_rt(b[0]), schroeder_rt(b[1])])))

    # level: energy 0.5 per channel, both channels alike (the recordings were made at real seats, a little off to one
    # side; the reverb of a guitar in the middle should not lean)
    for c in range(2):
        clean[c] *= math.sqrt(0.5 / np.sum(clean[c] ** 2))
    # a 20 ms fade at the end
    f = int(0.02 * FS)
    clean[:, -f:] *= np.linspace(1.0, 0.0, f)

    os.makedirs(a.outdir, exist_ok=True)
    # stored flattened: multiplied by the inverse of the slowest band's decay, so the tail stays loud and 24 bits
    # cover it down to -200 dB and more; the plugin multiplies the decay back in (json "flatRt")
    flat_rt = float(max(rts))
    t = np.arange(clean.shape[1]) / FS
    flat = clean * 10.0 ** (3.0 * t / flat_rt)[None, :]
    flat *= 0.5 / np.max(np.abs(flat))
    try:
        import soundfile
        soundfile.write(os.path.join(a.outdir, a.name + ".flac"), flat.T.astype(np.float32), FS, subtype="PCM_24")
    except ImportError:
        wavfile.write(os.path.join(a.outdir, a.name + ".wav"), FS, flat.T.astype(np.float32))
    meta = {
        "name": a.name,
        "rt60": [round(r, 4) for r in rts],
        "bandsHz": BANDS,
        "earlyMs": a.early_ms,
        "flatRt": round(flat_rt, 5),
        "lengthS": round(clean.shape[1] / FS, 3),
        "recordedUntilS": round(cut / FS, 3),
        "source": os.path.basename(a.source),
        "sourceRate": int(rate),
        "format": a.format,
        "place": a.place,
        "credit": a.credit,
        "slap": a.slap,
    }
    with open(os.path.join(a.outdir, a.name + ".json"), "w") as fh:
        json.dump(meta, fh, indent=1)
    print(json.dumps(meta))

    if a.plot:
        import matplotlib
        matplotlib.use("Agg")
        import matplotlib.pyplot as plt
        fig, ax = plt.subplots(2, 1, figsize=(10, 7))
        for c in range(2):
            ax[0].plot(np.arange(st.shape[1]) / FS, energy_db(st[c], 480), lw=0.6, label=f"recorded {'LR'[c]}")
            ax[0].plot(np.arange(clean.shape[1]) / FS, energy_db(clean[c], 480), lw=0.6, label=f"clean {'LR'[c]}")
        ax[0].axvline(cut / FS, color="k", ls="--")
        ax[0].set_ylim(-150, 0)
        ax[0].legend()
        ax[1].semilogx(BANDS, rts, "o-")
        ax[1].set_xlabel("Hz")
        ax[1].set_ylabel("RT60 s")
        fig.savefig(a.plot, dpi=90)


if __name__ == "__main__":
    sys.exit(main())
