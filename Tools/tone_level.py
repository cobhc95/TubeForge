"""Third step (Leader #173): tone that follows the playing LEVEL.

Finding (bench/tone_level_lab.py): after amp, cabinet and articulation the long-run spectrum matches the reference to a few
tenths of a dB, yet the tone at loud and at quiet moments does not.  On Waking the Demon the capture's loudest fifth of
moments is 1-1.5 dB brighter than the record's at 2.5-5 kHz and ~1.5 dB lighter at 160-200 Hz, its quietest fifth the
reverse: a static EQ cannot fix that, it is how the tone moves with level.

   y = x + (k_lo * g_lo(t) - 1) * low + (k_hi * g_hi(t) - 1) * high
   low  = LP1(x) at LOW_HZ,   high = x - LP1(x) at HIGH_HZ          (first-order, so no notch and exact at unity)
   g_lo_dB(t) = a_lo * v(t),  g_hi_dB(t) = a_hi * v(t)
   v(t) = level of the signal itself (80 Hz-6 kHz, 10 ms) in dB relative to its own median while playing, limited to +-V_MAX

a_lo and a_hi (dB of tilt per dB of level) are FITTED per song, without any time alignment: for the reference and for the
capture, the band's level relative to the mids is measured on the quietest fifth and on the loudest fifth of playing
moments; a is the smallest slope that makes the capture's (quiet minus loud) difference equal the reference's.
k_lo, k_hi keep each band's long-run level, so the long-run spectrum is untouched.  a = 0 returns the input exactly.
"""
import math
import numpy as np
from scipy import signal
from scipy.signal import lfilter

LOW_HZ, HIGH_HZ = 250.0, 2000.0
LOW_BAND, HIGH_BAND, MID_BAND = (100.0, 250.0), (2500.0, 6000.0), (300.0, 2000.0)
V_MAX = 6.0
A_MAX = 1.0
DEAD_DB = 0.5
HOP = 256


def _lp1(x, sr, fc):
    k = math.tan(math.pi * min(fc, sr * 0.45) / sr)
    b0 = k / (1.0 + k); a1 = (k - 1.0) / (k + 1.0)
    return lfilter([b0, b0], [1.0, a1], np.asarray(x, np.float64))


def level_control(x, sr):
    """v(t) in dB: the signal's own level (80 Hz-6 kHz, 10 ms one-pole on the power) relative to its median while playing."""
    e = level_db(x, sr)
    play = e > np.percentile(e, 95) - 25.0
    med = float(np.median(e[play]))
    return np.clip(e - med, -V_MAX, V_MAX), med


def level_db(x, sr):
    """Exactly the detector of ArticulationEngine (RBJ biquads HP 80 Hz -> LP 6 kHz, Q 0.7071; 10 ms one-pole on the power)."""
    def bq(f0, hp):
        w0 = 2.0 * math.pi * min(f0, sr * 0.45) / sr
        cs, sn = math.cos(w0), math.sin(w0); al = sn / (2.0 * 0.70710678); a0 = 1.0 + al
        b = (np.array([(1.0 + cs) * 0.5, -(1.0 + cs), (1.0 + cs) * 0.5]) if hp else np.array([(1.0 - cs) * 0.5, 1.0 - cs, (1.0 - cs) * 0.5])) / a0
        return b, np.array([1.0, -2.0 * cs / a0, (1.0 - al) / a0])
    y = lfilter(*bq(6000.0, False), lfilter(*bq(80.0, True), np.asarray(x, np.float64)))
    a = math.exp(-1.0 / (0.010 * sr))
    return 10.0 * np.log10(lfilter([1.0 - a], [1.0, -a], y * y) + 1e-12)


def _trim(part, g):
    e = part * part; act = e > 1e-3 * np.percentile(e, 99)
    return float(np.sqrt(np.sum(e[act]) / (np.sum((g * g * e)[act]) + 1e-20)))


def trims(x, sr, a_lo, a_hi, v=None):
    w = np.asarray(x, np.float64)
    v = level_control(w, sr)[0] if v is None else v[:len(w)]
    low = _lp1(w, sr, LOW_HZ); high = w - _lp1(w, sr, HIGH_HZ)
    return _trim(low, 10.0 ** (a_lo * v / 20.0)), _trim(high, 10.0 ** (a_hi * v / 20.0))


def apply(x, sr, a_lo, a_hi, v=None, k_lo=None, k_hi=None, median_db=None):
    """median_db: use this level reference instead of measuring it on x (what the plugin does with the stored value)."""
    if a_lo == 0.0 and a_hi == 0.0:
        return np.asarray(x, np.float32)
    w = np.asarray(x, np.float64)
    if v is None:
        v = level_control(w, sr)[0] if median_db is None else np.clip(level_db(w, sr) - median_db, -V_MAX, V_MAX)
    v = v[:len(w)]
    low = _lp1(w, sr, LOW_HZ); high = w - _lp1(w, sr, HIGH_HZ)
    g_lo = 10.0 ** (a_lo * v / 20.0); g_hi = 10.0 ** (a_hi * v / 20.0)
    k_lo = _trim(low, g_lo) if k_lo is None else k_lo; k_hi = _trim(high, g_hi) if k_hi is None else k_hi
    return (w + (k_lo * g_lo - 1.0) * low + (k_hi * g_hi - 1.0) * high).astype(np.float32)


def tilt_by_level(x, sr, mask=None):
    """(low, high): band level relative to the mids on the quietest fifth minus on the loudest fifth of playing frames, dB."""
    f, t, Z = signal.stft(np.asarray(x, np.float64), sr, nperseg=2048, noverlap=2048 - HOP, boundary=None, padded=False)
    P = np.abs(Z) ** 2 + 1e-16
    tot = 10.0 * np.log10(P[(f >= 80) & (f < 6000)].sum(0))
    play = tot > np.percentile(tot, 95) - 25.0
    if mask is not None:
        m = np.zeros(len(play), bool); k = min(len(m), len(mask)); m[:k] = mask[:k]
        if (play & m).sum() >= 400:
            play &= m
    q20, q80 = np.percentile(tot[play], [20, 80])
    quiet = play & (tot <= q20); loud = play & (tot >= q80)
    lev = lambda band, sel: 10.0 * np.log10(P[(f >= band[0]) & (f < band[1])][:, sel].sum(0).mean())
    rel = lambda band, sel: lev(band, sel) - lev(MID_BAND, sel)
    return rel(LOW_BAND, quiet) - rel(LOW_BAND, loud), rel(HIGH_BAND, quiet) - rel(HIGH_BAND, loud)


def fit(x, ref, sr, mask=None, log=print):
    """Returns (a_lo, a_hi, info).  Each slope is searched on its own, smallest magnitude first."""
    n = min(len(x), len(ref)); x = np.asarray(x[:n], np.float64); ref = np.asarray(ref[:n], np.float64)
    v, _ = level_control(x, sr)
    t_lo, t_hi = tilt_by_level(ref, sr, mask); h_lo, h_hi = tilt_by_level(x, sr, mask)

    def search(which, target, have):
        if abs(target - have) <= DEAD_DB:
            return 0.0, have
        # One-sided, because of how the separator errs (measured on truth mix A, where the stem asked for a_lo = -0.9 and
        # the truth for none): other instruments leaking into the stem fill its lows at quiet moments, so only a
        # reference whose lows fall MORE at quiet moments than the capture's is believed (a_lo > 0); and it thins the
        # stem's highs at quiet moments, so only a reference that stays BRIGHTER there is believed (a_hi < 0).
        if (which == "lo" and target > have) or (which == "hi" and target < have):
            return 0.0, have
        sign_try = (1.0,) if which == "lo" else (-1.0,)
        best = (0.0, have)
        for s in sign_try:
            prev = abs(have - target)
            for a in np.arange(0.05, A_MAX + 0.001, 0.05):
                y = apply(x, sr, s * a if which == "lo" else 0.0, s * a if which == "hi" else 0.0, v=v)
                got = tilt_by_level(y, sr, mask)[0 if which == "lo" else 1]
                err = abs(got - target)
                if err < abs(best[1] - target):
                    best = (s * a, got)
                if err > prev + 0.05:
                    break
                prev = err
                if (got - target) * (have - target) <= 0:
                    break
        return best

    a_lo, g_lo = search("lo", t_lo, h_lo); a_hi, g_hi = search("hi", t_hi, h_hi)
    info = dict(low_ref=t_lo, low_have=h_lo, low_got=g_lo, high_ref=t_hi, high_have=h_hi, high_got=g_hi)
    log(f"[Tone-vs-level] quiet-minus-loud tilt: lows {h_lo:+.1f} dB (reference {t_lo:+.1f}) -> a_lo = {a_lo:+.2f} dB/dB gives {g_lo:+.1f}; "
        f"highs {h_hi:+.1f} dB (reference {t_hi:+.1f}) -> a_hi = {a_hi:+.2f} dB/dB gives {g_hi:+.1f}")
    return float(a_lo), float(a_hi), info
