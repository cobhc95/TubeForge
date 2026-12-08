"""Chord meter: the test chords and the chord harmonic-to-IMD ratio (CHIR).  Used by the capture engine's amp choice
(tubforge_engine.py, --chord-clarity) and by bench/chord_clarity.py, which documents the metric."""
import math
import numpy as np

SR = 44100
A4 = 440.0
NOTE = {n: i for i, n in enumerate(["C", "C#", "D", "Eb", "E", "F", "F#", "G", "G#", "A", "Bb", "B"])}


def hz(name):
    """'E2' -> 82.41 (equal temperament)"""
    n, o = name[:-1], int(name[-1])
    return A4 * 2 ** ((NOTE[n] - 9) / 12 + (o - 4))


# voicings a guitarist would play low on the neck; power chord first as the easy reference (its 2:3 ratios hide IMD)
CHORDS = {
    "E5 (power)":  ["E2", "B2", "E3"],
    "Eadd9":       ["E2", "B2", "F#3", "G#3", "B3"],
    "Asus2":       ["A2", "E3", "A3", "B3", "E4"],
    "Em7":         ["E2", "B2", "D3", "G3", "B3", "E4"],
    "Cmaj7":       ["C3", "E3", "G3", "B3", "E4"],
    "C-G-D-Eb":    ["C3", "G3", "D4", "Eb4"],
    "D-A-E-F#":    ["D3", "A3", "E4", "F#4"],
}
SINGLES = ["E2", "A2", "D3", "G3", "B3", "E4"]
STRUM_MS = 9.0
DUR = 1.0
LEVEL_PEAK_DB = -12.0          # the peak of the user's own DI
SOFT_DB = 50.0                 # the saturation control's softer note


# ----------------------------------------------------------------------------------------------------------------------
# the test DI
def pluck(f0, dur=DUR, sr=SR, pick=0.18, seed=0):
    """One plucked string as a pickup hears it: exact harmonics k * f0 (clean intonation, so the chord's own
    harmonics are known), higher partials die faster, pick position comb, pickup resonance at 3.2 kHz, 2 ms attack."""
    rng = np.random.default_rng(seed)
    t = np.arange(int(dur * sr)) / sr
    x = np.zeros_like(t)
    k = 1
    while k * f0 < min(9000.0, sr * 0.45):
        f = k * f0
        a = abs(math.sin(math.pi * k * pick)) / k ** 1.1                       # pick position, string roll-off
        w = 2 * math.pi * f / (2 * math.pi * 3200.0)
        a *= 1.0 / math.sqrt((1 - w * w) ** 2 + (w / 2.2) ** 2)                # pickup + cable: 2nd-order resonance
        tau = 0.9 / (1.0 + 0.22 * k + 0.004 * k * k)
        x += a * np.exp(-t / tau) * np.sin(2 * math.pi * f * t + rng.uniform(0, 2 * math.pi))
        k += 1
    return x * np.minimum(1.0, t / 0.002)


def strum(notes, stagger_ms=STRUM_MS, dur=DUR, sr=SR, seed=1):
    """Strings entering stagger_ms apart, low to high.  Returns (signal, note frequencies, onset times in s)."""
    f = [hz(n) for n in notes]
    n_tot = int((dur + 0.001 * stagger_ms * len(f) + 0.05) * sr)
    x = np.zeros(n_tot); onsets = []
    for i, fi in enumerate(f):
        s = int((0.02 + 0.001 * stagger_ms * i) * sr)
        y = pluck(fi, dur, sr, seed=seed * 31 + i)
        x[s:s + len(y)] += y[:n_tot - s]
        onsets.append(s / sr)
    return x, f, onsets


def _spec(y, t0, t1, sr=SR, nfft=1 << 15):
    s = y[int(t0 * sr):int(t1 * sr)]
    X = np.abs(np.fft.rfft(s * np.hanning(len(s)), nfft)) ** 2
    return np.fft.rfftfreq(nfft, 1 / sr), X


def _harmonic_mask(f, notes, lo, hi):
    m = np.zeros(len(f), bool)
    for fi in notes:
        k = 1
        while k * fi <= hi * 1.03:
            c = k * fi
            half = max(c * (2 ** (25 / 1200) - 1), 7.0)          # +-25 cents, never narrower than the window's main lobe
            m |= np.abs(f - c) <= half
            k += 1
    return m


def chir(y, notes, t_last, sr=SR, lo=250.0, hi=5000.0):
    f, X = _spec(y, t_last + 0.10, t_last + 0.40, sr)
    band = (f >= lo) & (f <= hi); h = _harmonic_mask(f, notes, lo, hi)
    return float(10 * np.log10(X[band & h].sum() / (X[band & ~h].sum() + 1e-30)))


def meter_battery(level_rms, sr=SR):
    """The six test chords one after the other, at the playing level of the player's DI (its active RMS).
    Returns (signal, [(start sample, note frequencies, time of the last string's onset)])."""
    parts, marks, pos = [], [], 0
    for i, (name, notes) in enumerate(CHORDS.items()):
        if "power" in name: continue
        x, f, on = strum(notes, dur=0.55, sr=sr, seed=i + 1)
        marks.append((pos, f, on[-1])); parts.append(x); pos += len(x)
    y = np.concatenate(parts)
    return (y * (level_rms / (np.sqrt(np.mean(y ** 2)) + 1e-12))).astype(np.float32), marks


def meter_chir(y, marks, sr=SR):
    """mean CHIR (dB) of a rig's output for meter_battery's signal"""
    return float(np.mean([chir(y[s:], f, t_last, sr) for s, f, t_last in marks]))


# ----------------------------------------------------------------------------------------------------------------------
# fast single notes: does a quick run stay notes ("dit dit") or turn into a wash ("whoosh whoosh")?
# Measured on the player's OWN fast notes (picks 60-170 ms apart in their DI): in the 60 ms after each pick, how
# noise-like the rig's spectrum is between 300 Hz and 3 kHz once its tone is taken out (each bin against the mean of
# the 1/3 octave around it; flatness 0 = pure tones, 1 = noise).  Taking the tone out matters: the plain flatness
# moves with the EQ alone.  (A synthetic run of plucked notes was tried first; it only repeated what the chord meter
# says and rated an amp sim the player hears as clean no better than the capture it was cleaner than.)
def fast_marks(di, sr=SR, max_notes=120):
    """sample positions of the picks of short notes in a DI ([] if it has fewer than 8)"""
    h = sr // 1000; n = len(di) // h
    ed = 20 * np.log10(np.sqrt(np.mean(np.asarray(di[:n * h], np.float64).reshape(n, h) ** 2, 1)) + 1e-9)
    thr = np.percentile(ed, 70)
    on = [i for i in range(20, n - 200) if ed[i] - ed[i - 8] > 10 and ed[i] > thr and ed[i] >= ed[i - 3:i + 4].max() - 0.01]
    on = [o for k, o in enumerate(on) if k == 0 or o - on[k - 1] > 40]
    short = [o * h for k, o in enumerate(on[:-1]) if 60 <= on[k + 1] - o <= 170]
    if len(short) > max_notes: short = [short[i] for i in np.linspace(0, len(short) - 1, max_notes).astype(int)]
    return short if len(short) >= 8 else []


def meter_fast(y, marks, sr=SR, lat=0, lo=300.0, hi=3000.0):
    """mean tone-free flatness of a rig's output after each pick in marks (lower = cleaner notes)"""
    nfft = 8192; f = np.fft.rfftfreq(nfft, 1 / sr); idx = np.flatnonzero((f >= lo) & (f <= hi))
    b0 = np.searchsorted(f, f[idx] / 2 ** (1 / 6)); b1 = np.searchsorted(f, f[idx] * 2 ** (1 / 6)); v = []
    for s0 in marks:
        seg = np.asarray(y[s0 + lat + int(0.008 * sr):s0 + lat + int(0.068 * sr)], np.float64)
        if len(seg) < int(0.06 * sr) - 1: continue
        X = np.abs(np.fft.rfft(seg * np.hanning(len(seg)), nfft)) ** 2; cs = np.concatenate([[0.0], np.cumsum(X)])
        W = X[idx] / ((cs[b1] - cs[b0]) / np.maximum(b1 - b0, 1) + 1e-20)
        v.append(np.exp(np.mean(np.log(W + 1e-20))) / np.mean(W))
    return float(np.mean(v)) if v else 0.0


def fast_excerpts(di, sr=SR, n=24, pre=0.12, post=0.075):
    """A short test signal for the amp choice: the surroundings of up to n of the DI's fast notes (pre s before each
    pick, so the amp has its run-up, post s after), one after the other, each faded in.  Returns (signal, marks) for
    meter_fast, or (None, None) if the DI has no fast notes."""
    marks = [m for m in fast_marks(di, sr) if m >= int(pre * sr) and m + int(post * sr) <= len(di)]
    if len(marks) < 8: return None, None
    if len(marks) > n: marks = [marks[i] for i in np.linspace(0, len(marks) - 1, n).astype(int)]
    a, b = int(pre * sr), int(post * sr); fade = np.minimum(1.0, np.arange(a + b) / (0.005 * sr))
    x = np.concatenate([np.asarray(di[m - a:m + b], np.float32) * fade for m in marks])
    return x.astype(np.float32), [i * (a + b) + a for i in range(len(marks))]
