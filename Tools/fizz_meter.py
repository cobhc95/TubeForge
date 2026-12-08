"""Fizz meter: how harmonic (vs noise-like) a guitar sound is, per band, independent of EQ.

For each active STFT frame the power spectrum P is divided by its own local envelope S (a running mean across
frequency, wide enough to hold several harmonics).  For pure noise P/S is exponentially distributed and
10*log10(mean(P/S)) - mean(10*log10(P/S)) = 2.51 dB (Euler's constant).  Clear harmonics make the ratio peaky and the
number larger.  "Harmonicity" below is that number minus 2.51 dB: 0 = noise, higher = cleaner, more defined notes.
An EQ (including a cab's broad shape) does not change it; distortion that turns into hash, aliasing, separation
residue and hiss all lower it.  That is what "fizz" sounds like.

  harmonicity(x, sr) -> {"1.2-2.5k": dB, "2.5-5k": dB, "5-10k": dB}
"""
import numpy as np
from scipy import signal
from scipy.ndimage import uniform_filter1d

BANDS = [(1250.0, 2500.0, 15), (2500.0, 5000.0, 27), (5000.0, 10000.0, 51)]   # (lo, hi, envelope width in bins at 4096/44.1k)
NOISE_DB = 10 * np.log10(np.e) * 0.5772156649


def harmonicity(x, sr, n_fft=4096, hop=1024, act_db=-30.0, max_seconds=60.0):
    x = np.asarray(x, dtype=np.float64)
    if x.ndim == 2:
        x = x[:, 0]
    x = x[: int(max_seconds * sr)]
    f, _, Z = signal.stft(x, fs=sr, nperseg=n_fft, noverlap=n_fft - hop, window="hann", boundary=None, padded=False)
    P = np.abs(Z) ** 2 + 1e-20
    lvl = 10 * np.log10(P[(f > 80) & (f < 8000)].sum(0) + 1e-20)
    act = lvl > lvl.max() + act_db
    scale = 4096.0 / n_fft * sr / 44100.0
    out = {}
    for lo, hi, w in BANDS:
        k = (f >= lo) & (f < hi)
        ww = max(3, int(round(w / scale)) | 1)
        sub = P[:, act]
        S = uniform_filter1d(sub, ww, axis=0, mode="nearest")[k]
        R = sub[k] / S
        v = 10 * np.log10(R.mean(0)) - (10 * np.log10(R)).mean(0)
        out[f"{lo / 1000:g}-{hi / 1000:g}k"] = float(np.median(v) - NOISE_DB)
    return out


# NOTES and FLOOR.  The level of a band says nothing about what it is made of.  Frame by frame the spectrum is split
# into notes (peaks standing more than 4.8 dB above the local floor) and the floor itself (the noise-like bed between
# them: hash from the amp, hiss, separation residue, many guitars smeared together).  A capture can reach the
# record's level in a band with fewer notes and more floor: that is "wrong frequencies added", and it sounds like "sh".
PART_BANDS = [(1500.0, 2500.0), (2500.0, 3500.0), (3500.0, 4500.0), (4500.0, 6000.0), (6000.0, 8000.0), (8000.0, 10000.0)]


def note_floor_power(x, sr, n_fft=4096, hop=1024, max_seconds=60.0):
    """(f, notes power, floor power, active frames): bins x frames"""
    from scipy.ndimage import median_filter
    x = np.asarray(x, dtype=np.float64)
    if x.ndim == 2:
        x = x[:, 0]
    f, _, Z = signal.stft(x[: int(max_seconds * sr)], fs=sr, nperseg=n_fft, noverlap=n_fft - hop, window="hann", boundary=None, padded=False)
    P = np.abs(Z) ** 2 + 1e-20
    lvl = 10 * np.log10(P[(f > 80) & (f < 8000)].sum(0)); act = lvl > lvl.max() - 30.0
    w = max(5, int(round(41 * n_fft / 4096.0 * 44100.0 / sr)) | 1)       # 440 Hz: several harmonics of any guitar note
    floor = median_filter(P, size=(w, 1), mode="nearest") / np.log(2.0)  # noise-like spectrum: mean = median / ln 2
    peak = P > 3.0 * floor
    return f, np.where(peak, P - floor, 0.0), np.where(peak, floor, P), act


def note_floor(x, sr):
    """[(notes dB, floor dB)] per PART_BANDS, under the sound's own 250-1000 Hz body"""
    f, T, N, act = note_floor_power(x, sr); body = (f >= 250) & (f < 1000)
    ref = 10 * np.log10((T + N)[body][:, act].sum(0).mean())
    return [(float(10 * np.log10(T[(f >= lo) & (f < hi)][:, act].sum(0).mean() + 1e-20) - ref),
             float(10 * np.log10(N[(f >= lo) & (f < hi)][:, act].sum(0).mean() + 1e-20) - ref)) for lo, hi in PART_BANDS]


if __name__ == "__main__":
    import sys, soundfile as sf
    for p in sys.argv[1:]:
        x, sr = sf.read(p, always_2d=True)
        h = harmonicity(x[:, 0], sr)
        print(f"{p[-60:]:60s} " + "  ".join(f"{k}: {v:5.2f}" for k, v in h.items()))
