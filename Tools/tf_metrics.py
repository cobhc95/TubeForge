"""Objective tone-match metrics. All timing-tolerant; all in dB so they are easy to read.

  ltas    : long-term spectrum error (1/6-oct smoothed), RMS dB over 80 Hz..10 kHz   -> EQ / cab match
  mel     : time-aligned log-mel frame error, mean |dB|                              -> note-by-note match
  dyn     : per-band level-distribution error (quantiles), RMS dB                    -> compression / gain
  texture : per-band spectral-flatness error (harmonic peaks vs fill), RMS dB        -> distortion character
"""
import numpy as np
from scipy import signal

SR = 44100


def to_db(p):
    return 10.0 * np.log10(np.maximum(p, 1e-20))


def stft_pow(x, n, hop):
    f, t, Z = signal.stft(x, SR, window="hann", nperseg=n, noverlap=n - hop, boundary=None, padded=False)
    return f, (Z.real ** 2 + Z.imag ** 2)


def mel_fb(n_fft, n_mels=64, fmin=70.0, fmax=12000.0):
    mel = lambda f: 2595 * np.log10(1 + f / 700.0)
    imel = lambda m: 700 * (10 ** (m / 2595.0) - 1)
    pts = imel(np.linspace(mel(fmin), mel(fmax), n_mels + 2))
    freqs = np.fft.rfftfreq(n_fft, 1 / SR)
    fb = np.zeros((n_mels, len(freqs)))
    for i in range(n_mels):
        a, b, c = pts[i], pts[i + 1], pts[i + 2]
        fb[i] = np.clip(np.minimum((freqs - a) / (b - a), (c - freqs) / (c - b)), 0, None)
    fb /= fb.sum(1, keepdims=True) + 1e-12
    return fb, pts[1:-1]


def frac_oct_smooth(freqs, p, frac=6):
    """Smooth a power spectrum over 1/frac-octave windows (in the power domain)."""
    out = np.empty_like(p)
    c = np.concatenate([[0], np.cumsum(p)])
    k = 2 ** (0.5 / frac)
    lo = np.searchsorted(freqs, freqs / k, "left")
    hi = np.searchsorted(freqs, freqs * k, "right")
    hi = np.maximum(hi, lo + 1)
    return (c[hi] - c[lo]) / (hi - lo)


def global_lag(a, b, max_ms=200):
    """Samples by which b lags a, from log-envelope cross-correlation."""
    hop = 64
    ea = np.log(np.sqrt(signal.convolve(a ** 2, np.ones(hop) / hop, "same"))[::hop] + 1e-4)
    eb = np.log(np.sqrt(signal.convolve(b ** 2, np.ones(hop) / hop, "same"))[::hop] + 1e-4)
    n = min(len(ea), len(eb)); ea = ea[:n] - ea[:n].mean(); eb = eb[:n] - eb[:n].mean()
    m = int(max_ms / 1000 * SR / hop)
    c = signal.correlate(eb, ea, "full")[n - 1 - m:n + m]
    return (int(np.argmax(c)) - m) * hop


def shift(x, lag):
    """Delay x by lag samples (negative = advance), keeping length."""
    if lag == 0: return x
    y = np.zeros_like(x)
    if lag > 0: y[lag:] = x[:-lag]
    else: y[:lag] = x[-lag:]
    return y


def active_mask(P_ref, floor_db=35):
    e = to_db(P_ref.sum(0))
    return e > (np.percentile(e, 95) - floor_db)


def compare(cand, target, mask_extra=None, verbose=False, ref_mix=None, dominance=0.5, slack=3):
    """cand, target: mono float arrays, roughly time-synchronised (same performance of the same riff)."""
    n = min(len(cand), len(target)); cand = cand[:n]; target = target[:n]
    cand = shift(cand, global_lag(cand, target))
    N, H = 4096, 1024
    f, Pc = stft_pow(cand, N, H); _, Pt = stft_pow(target, N, H)
    act = active_mask(Pt) & active_mask(Pc)
    if mask_extra is not None:
        act &= mask_extra[:len(act)]
    band = (f >= 80) & (f <= 9000)
    # trust mask: third-octave x frame cells where the target dominates the mix it was separated from
    ti = np.floor(np.log2(np.maximum(f, 1e-3) / 80.0) * 3).astype(int); ti[(f < 80) | (ti >= 21)] = -1
    T3 = np.stack([(ti == b) for b in range(21)]).astype(np.float64)
    if ref_mix is not None:
        _, Pm = stft_pow(ref_mix[:n], N, H)
        cell = ((T3 @ Pt) / (T3 @ Pm + 1e-12) > dominance).astype(np.float64)
    else:
        cell = np.ones((21, Pt.shape[1]))
    binm = cell[np.maximum(ti, 0)] * (ti >= 0)[:, None]                 # (bins, frames)
    if ref_mix is not None:
        cov = binm[:, act].mean(1)
        band &= cov > 0.04

    # --- LTAS
    Lc = frac_oct_smooth(f, (Pc * binm)[:, act].mean(1)); Lt = frac_oct_smooth(f, (Pt * binm)[:, act].mean(1))
    # log-frequency weighting so every octave counts the same; ignore anything >45 dB under the peak
    w = 1.0 / f[band]; w /= w.sum()
    dc, dt = to_db(Lc), to_db(Lt)
    gain_db = float((w * (dt - dc)[band]).sum())
    dc = dc + gain_db
    fl = dt[band].max() - 45
    d = np.maximum(dc, fl) - np.maximum(dt, fl)
    ltas = float(np.sqrt((w * d[band] ** 2).sum()))

    # --- aligned log-mel (level matched, +-3 frame slack)
    fb, mel_f = mel_fb(N)
    Mc = to_db(fb @ Pc) + gain_db; Mt = to_db(fb @ Pt)
    floor = Mt[:, act].max() - 60
    Mc = np.maximum(Mc, floor); Mt = np.maximum(Mt, floor)
    mt3 = np.floor(np.log2(mel_f / 80.0) * 3).astype(int); mv = (mel_f >= 80) & (mt3 < 21)
    mm = cell[np.clip(mt3, 0, 20)] * mv[:, None]
    best = None
    for s in range(-slack, slack + 1):
        e = (np.abs(np.roll(Mc, s, axis=1) - Mt) * mm).sum(0) / (mm.sum(0) + 1.0)
        best = e if best is None else np.minimum(best, e)
    wfr = act * mm.mean(0)
    mel = float((best * wfr).sum() / (wfr.sum() + 1e-9))

    # --- dynamics: distribution of frame level per octave band, median removed
    edges = [80, 160, 320, 640, 1280, 2560, 5120, 10240]
    qs = np.linspace(5, 95, 19)
    dyn = []; tex = []
    kb = (f >= 160) & (f < 5120)
    totc = to_db((Pc * binm)[kb].sum(0) + 1e-12); tott = to_db((Pt * binm)[kb].sum(0) + 1e-12)
    for oi, (a, b) in enumerate(zip(edges[:-1], edges[1:])):
        k = (f >= a) & (f < b)
        act_o = act & (cell[3 * oi:3 * oi + 3].mean(0) > 0.6)
        if act_o.sum() < 50:
            continue
        ec = to_db(Pc[k][:, act_o].sum(0)) - totc[act_o]; et = to_db(Pt[k][:, act_o].sum(0)) - tott[act_o]
        qc = np.percentile(ec, qs); qt = np.percentile(et, qs)
        dyn.append((qc - np.median(ec)) - (qt - np.median(et)))
        # texture: arithmetic-mean power vs geometric-mean power inside the band (0 dB = noise-flat)
        fc = to_db(Pc[k][:, act_o].mean(0)) - to_db(Pc[k][:, act_o]).mean(0)
        ft = to_db(Pt[k][:, act_o].mean(0)) - to_db(Pt[k][:, act_o]).mean(0)
        tex.append(np.median(fc) - np.median(ft))
    dyn = float(np.sqrt(np.mean(np.square(dyn)))); texv = float(np.sqrt(np.mean(np.square(tex))))
    res = dict(ltas=ltas, mel=mel, dyn=dyn, texture=texv, tex_bands=[round(float(t), 1) for t in tex])
    if verbose:
        res["ltas_curve"] = (f[band], d[band])
    return res


def fmt(name, r):
    return f"{name:34s} ltas {r['ltas']:5.2f} dB | mel {r['mel']:5.2f} dB | dyn {r['dyn']:5.2f} dB | texture {r['texture']:5.2f} dB  {r['tex_bands']}"
