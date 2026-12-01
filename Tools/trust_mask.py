"""
TubeForge - Unified :: Mix-Dominance Trust Mask (Step 1C)
=========================================================
A separated guitar stem is only evidence where the guitar clearly dominates the mix.  Elsewhere (typically above
~5-7 kHz under cymbals) the stem can be far too dark OR too bright, so the tone match must not chase it.

  cell[band, frame] trusted  <=>  P_stem / P_mix > 0.5         (third-octave bands, same channel as the stem)
  observable_hz              =   top of the highest band that is trusted often enough, contiguous from 1 kHz up

Three ways to use it (benchmarked against hidden-truth mixes; see bench/):
  obs     : mask only decides WHERE to match; below observable_hz the plain stem spectrum is used.
  free    : below observable_hz, target = trusted cells only, each frame normalised by its 300 Hz-3 kHz power so the
            "trusted cells are the loud ones" selection bias cancels without any time alignment (free-play DI).
  aligned : below observable_hz, the SAME trusted cells are taken from the time-aligned render and the target
            (only when the DI really plays the same notes as the record).
Above observable_hz the correction is never matched to the stem; see top_end_rule().
"""
import math
import numpy as np
from scipy import signal, ndimage

N_FFT = 4096
HOP = 1024
GRID = 256                                   # alignment grid (samples)
EDGES = 80.0 * 2.0 ** (np.arange(24) / 3.0)  # 23 third-octave bands, 80 Hz .. 16.1 kHz
DOMINANCE = 0.5
MIN_COVERAGE = 0.10                          # share of active frames a band must be trusted in to count as observable
ALIGNED_MIN_SHARE = 0.10
DEBIAS = True                                # control-band de-bias of the guitar-dominant-cell estimate
BIAS_MAX_DB = 24.0                           # never lift a band by more than this on indirect evidence
PLAIN_MIN_COV50 = 0.45                       # band counts as well observed (plain stem trusted as is)
CELLS_MAX_COV15 = 1.00                       # use the dominant-cell estimate only when cov15 is below this
CELLS_MIN_HZ = 6500.0                        # ... and only at or above this frequency
PRIOR_DROP_DB = 14.0                         # no-evidence floor: last evidence minus this ...
PRIOR_SLOPE_DB_OCT = 8.0                     # ... minus this per octave beyond it                     # same-notes share needed before the aligned estimator is used


def _db(p):
    return 10.0 * np.log10(np.maximum(p, 1e-20))


def stft_pow(x, sr):
    f, _, Z = signal.stft(x, sr, window="hann", nperseg=N_FFT, noverlap=N_FFT - HOP, boundary=None, padded=False)
    return f, Z.real ** 2 + Z.imag ** 2


def band_index(f):
    i = np.floor(np.log2(np.maximum(f, 1e-3) / EDGES[0]) * 3.0).astype(int)
    i[(f < EDGES[0]) | (i >= len(EDGES) - 1)] = -1
    return i


def active_frames(P, floor_db=35.0):
    e = _db(P.sum(0))
    return e > (np.percentile(e, 95) - floor_db)


def global_lag(a, b, sr, max_ms=200):
    """Samples by which b lags a (log-envelope cross-correlation)."""
    hop = 64
    ea = np.log(np.sqrt(signal.convolve(a ** 2, np.ones(hop) / hop, "same"))[::hop] + 1e-4)
    eb = np.log(np.sqrt(signal.convolve(b ** 2, np.ones(hop) / hop, "same"))[::hop] + 1e-4)
    n = min(len(ea), len(eb)); ea = ea[:n] - ea[:n].mean(); eb = eb[:n] - eb[:n].mean()
    m = int(max_ms / 1000 * sr / hop)
    c = signal.correlate(eb, ea, "full")[n - 1 - m:n + m]
    return (int(np.argmax(c)) - m) * hop


def shift(x, lag):
    if lag == 0:
        return x
    y = np.zeros_like(x)
    if lag > 0:
        y[lag:] = x[:-lag]
    else:
        y[:lag] = x[-lag:]
    return y


# ------------------------------------------------------------------ pitch-content alignment (same-notes detection)
def _whitened(x, sr, n=4096, lo=80.0, hi=1600.0):
    """Envelope-whitened log spectrogram: keeps WHICH NOTES are sounding, discards tone."""
    f, _, Z = signal.stft(x, sr, window="hann", nperseg=n, noverlap=n - GRID, boundary=None, padded=False)
    A = np.abs(Z)
    L = np.log(A + 1e-9)
    W = (L - ndimage.uniform_filter1d(L, 25, axis=0, mode="nearest"))[(f >= lo) & (f <= hi)]
    W = W - W.mean(0)
    return W / (np.linalg.norm(W, axis=0) + 1e-6), (A ** 2).sum(0)


def align(render, target, sr, max_ms=80, sec_s=6.0):
    """Returns per-GRID arrays: lag (samples the target is late), frame similarity, activity mask."""
    A, Ea = _whitened(render, sr); B, Eb = _whitened(target, sr)
    n = min(A.shape[1], B.shape[1]); A, B, Ea, Eb = A[:, :n], B[:, :n], Ea[:n], Eb[:n]
    m = int(max_ms / 1000 * sr / GRID)
    Bp = np.pad(B, ((0, 0), (m, m)))
    sim = np.stack([(A * Bp[:, m + l:m + l + n]).sum(0) for l in range(-m, m + 1)])
    k = int(sec_s * sr / GRID) | 1
    sm = ndimage.uniform_filter1d(sim, k, axis=1, mode="nearest")
    pen = 0.02 * np.abs(np.arange(-m, m + 1) / m)[:, None]
    lag = (sm - pen).argmax(0).astype(np.float64) - m
    lag = ndimage.median_filter(lag, size=int(1.5 * sr / GRID) | 1, mode="nearest")
    j = np.clip(np.round(lag).astype(int) + m, 0, 2 * m)
    fs = ndimage.uniform_filter1d(sim, int(0.25 * sr / GRID) | 1, axis=1, mode="nearest")
    t = np.arange(n)
    frame_sim = np.max(np.stack([fs[np.clip(j + d, 0, 2 * m), t] for d in (-2, -1, 0, 1, 2)]), 0)
    act = (_db(Ea) > np.quantile(_db(Ea)[::7], 0.95) - 30) & (_db(Eb) > np.quantile(_db(Eb)[::7], 0.95) - 30)
    off = 4096 // 2 // GRID
    sg = lambda v: np.concatenate([np.full(off, v[0]), v])[:n]
    return sg(lag * GRID), sg(frame_sim), sg(act.astype(float)) > 0.5


def reference_render(di, sr):
    """Cheap stand-in for 'the DI through a high-gain amp', only used to find timing and same-notes passages."""
    x = di / (np.sqrt(np.mean(di ** 2)) + 1e-9) * 0.05
    sos = signal.butter(1, 200.0, "highpass", fs=sr, output="sos")
    return np.tanh(60.0 * signal.sosfilt(sos, x)).astype(np.float64)


# ------------------------------------------------------------------ the trusted target
class TrustedTarget:
    def __init__(self, tgt, mix, sr, di=None, log=print):
        """tgt: separated guitar (one channel).  mix: the mix it came from, same channel, same timeline.
        di: the player's DI on the same timeline (enables same-notes detection); may be None."""
        self.sr = sr
        tgt = np.asarray(tgt, dtype=np.float64); mix = np.asarray(mix, dtype=np.float64)
        n = min(len(tgt), len(mix)); tgt, mix = tgt[:n], mix[:n]
        self.lag0 = 0; self.same_notes_share = 0.0; self.al = None
        if di is not None and len(di) >= 4 * sr:
            ref = reference_render(np.asarray(di, dtype=np.float64)[:n], sr)
            # No envelope pre-shift: on a 45 s riff the envelope correlation locks onto the wrong repeat (it gave
            # -186 ms on a take whose true offset is ~0).  The pitch-content search covers +-200 ms by itself.
            self.lag0 = 0
            lag, fsim, act = align(ref, tgt[:len(ref)], sr, max_ms=200)
            w = np.clip((fsim - 0.2) / 0.2, 0, 1) * act
            self.al = (lag, w)
            self.same_notes_share = float(np.mean(w > 0.5))
        self.f, self.Pt = stft_pow(tgt, sr)
        _, Pm = stft_pow(mix, sr)
        self.bi = band_index(self.f)
        nb = len(EDGES) - 1
        T3 = np.stack([(self.bi == b) for b in range(nb)]).astype(np.float64)
        self.act = active_frames(self.Pt)
        cell = (T3 @ self.Pt) / (T3 @ Pm + 1e-20) > DOMINANCE                      # (bands, frames)
        self.coverage = cell[:, self.act].mean(1)
        # observable: contiguous from the band holding 1 kHz upward
        b0 = int(np.floor(np.log2(1000.0 / EDGES[0]) * 3.0)); top = b0
        while top + 1 < nb and self.coverage[top + 1] >= MIN_COVERAGE:
            top += 1
        self.observable_hz = float(EDGES[top + 1]) if self.coverage[b0] >= MIN_COVERAGE else 1000.0
        self.low_ok = self.coverage >= 0.03                                         # per band: enough cells for masked stats
        self.binmask = np.where(self.bi[:, None] >= 0, cell[np.maximum(self.bi, 0)], True)   # (bins, frames)
        self.anchor = (self.f >= 300.0) & (self.f <= 3000.0)
        Bt = self.Pt[self.anchor].sum(0) + 1e-20
        m = self.binmask & self.act[None, :]
        cnt = m.sum(1)
        self.St_masked = (self.Pt / Bt * m).sum(1) / np.maximum(cnt, 1)            # normalised shape, trusted cells
        self.St_plain = (self.Pt / Bt)[:, self.act].mean(1)                         # normalised shape, all active frames
        use_masked = (cnt >= 8) & np.where(self.bi >= 0, self.low_ok[np.maximum(self.bi, 0)], False)
        self.St = np.where(use_masked, self.St_masked, self.St_plain)
        self.Lt_plain = self.Pt[:, self.act].mean(1)                                # plain long-term spectrum
        self._stem_bias_table(Pm, log)

    # -- "adapt" mode: how far the plain stem under-reads each band above 3 kHz ------------------------------------
    def _stem_bias_table(self, Pm, log):
        """Measured on hidden-truth mixes (bench/topend_study.py): where the guitar is well observed the plain stem
        is accurate (+-0.3 dB) and masking only adds a small upward selection bias; where other instruments take
        over, the plain stem reads 4-26 dB LOW, while the frame-normalised level of the few guitar-dominant cells
        stays within ~1-2 dB of the truth.  So: keep the stem, add a per-band correction only where it is needed."""
        f, Pt, act = self.f, self.Pt, self.act
        mid = (f >= 400.0) & (f < 2500.0)
        Ms = Pt[mid].sum(0) + 1e-20
        nb = len(EDGES) - 1
        centres = np.sqrt(EDGES[:-1] * EDGES[1:])
        n_min = max(12, int(0.015 * act.sum()))
        E = np.full(nb, np.nan); plain = np.full(nb, np.nan); plain_lt = np.full(nb, np.nan); how = [""] * nb
        self.cov50_band = np.zeros(nb); self.cov15_band = np.zeros(nb)
        last_ev = None
        mid_lt = _db(np.mean(Ms[act]))
        # Control band (1.8-3.2 kHz, where the stem is reliable): guitar-dominant cells are not a random sample of
        # frames - on clean/dynamic playing they are the pick attacks, which are brighter everywhere.  Whatever
        # brightness excess the selected frames show in the control band is removed from their estimate.
        Rc = Pt[(f >= 1800.0) & (f < 3200.0)].sum(0) / Ms
        ctrl_all = _db(np.mean(Rc[act]))
        debias = lambda sel: (_db(np.mean(Rc[sel])) - ctrl_all) if DEBIAS else 0.0
        for b in range(nb):
            kb = self.bi == b
            if not kb.any():
                continue
            bs = Pt[kb].sum(0); bm = Pm[kb].sum(0) + 1e-20
            plain[b] = _db(np.mean((bs / Ms)[act]))                 # frame-normalised: the better lower bound
            plain_lt[b] = _db(np.mean(bs[act])) - mid_lt            # long-term: what the Cab IR solve actually sees
            if centres[b] < CELLS_MIN_HZ:
                # measured on five hidden-truth mixes: below ~6.5 kHz the plain Roformer stem is within ~2 dB of the
                # truth even where the guitar never dominates the mix, so it is left exactly as it is
                E[b] = plain_lt[b]; how[b] = "-"; last_ev = b; continue
            t50 = (bs / bm > 0.5) & act; t15 = (bs / bm > 0.15) & act
            cov50, cov15 = t50.mean() / max(act.mean(), 1e-9), t15.mean() / max(act.mean(), 1e-9)
            self.cov50_band[b], self.cov15_band[b] = cov50, cov15
            if cov50 >= PLAIN_MIN_COV50:
                E[b] = plain_lt[b]; how[b] = "plain"; last_ev = b
            elif t15.sum() >= n_min and cov15 < CELLS_MAX_COV15 and centres[b] >= CELLS_MIN_HZ:
                tr = _db(np.mean((bs / Ms)[t15])) - debias(t15)
                w = 0.5 * float(np.clip((cov15 - 0.15) / 0.30, 0.0, 1.0))        # still fairly well observed: lean on the stem
                E[b] = (1.0 - w) * tr + w * plain_lt[b]; how[b] = "cells"; last_ev = b
                if t50.sum() >= n_min:                                            # leak guard
                    E[b] = min(E[b], _db(np.mean((bs / Ms)[t50])) - debias(t50) + 1.5)
            elif last_ev is not None:
                # no evidence at all: the stem is a lower bound; above it, at most a speaker-like drop from the last evidence
                octs = math.log2(centres[b] / centres[last_ev])
                E[b] = max(plain[b], plain_lt[b], E[last_ev] - PRIOR_DROP_DB - PRIOR_SLOPE_DB_OCT * octs); how[b] = "prior"
            else:
                E[b] = plain_lt[b]; how[b] = "plain"
        self.plain_lt_band = plain_lt
        self.bias_centres = centres
        self.bias_db_band = np.clip(np.nan_to_num(E - plain_lt), -3.0, BIAS_MAX_DB)   # added to the long-term stem spectrum
        self.bias_how = how
        hi = centres >= 3000.0
        log("[Trust mask] stem-bias correction (0 below 6.5 kHz) (band Hz: +dB how): "
            + "  ".join(f"{int(c)}: {d:+.1f} {h}" for c, d, h in zip(centres[hi], self.bias_db_band[hi], np.array(how)[hi])))

    def bias_db(self, freqs):
        """Correction (dB) to ADD to the plain stem spectrum at `freqs` (0 below ~3 kHz)."""
        lf = np.log(np.maximum(np.asarray(freqs, dtype=np.float64), 1.0))
        return np.interp(lf, np.log(self.bias_centres), self.bias_db_band)
        log(f"[Trust mask] observable up to {self.observable_hz:.0f} Hz | same-notes share {self.same_notes_share * 100:.0f}% "
            f"| global lag {self.lag0 / sr * 1000:.0f} ms | coverage by third-octave 80 Hz.. : "
            + " ".join(f"{c * 100:.0f}" for c in self.coverage))

    # -- curves on this object's frequency grid: (target dB, prediction dB), prediction = any amp render of the DI
    def curves(self, pred, mode, start_sample=0):
        """mode: 'free' or 'aligned'.  start_sample: where `pred` starts on the DI timeline (for aligned mode)."""
        f, Pp = stft_pow(np.asarray(pred, dtype=np.float64), self.sr)
        actp = active_frames(Pp)
        Bp = Pp[self.anchor].sum(0) + 1e-20
        Sp = (Pp / Bp)[:, actp].mean(1)
        Tdb, Pdb = _db(self.St), _db(Sp)
        if mode != "aligned" or self.al is None or self.same_notes_share < ALIGNED_MIN_SHARE:
            return Tdb, Pdb, "free"
        lag, w = self.al
        j = np.arange(Pp.shape[1]); c = start_sample + j * HOP + N_FFT // 2
        ci = np.clip(c // GRID, 0, len(lag) - 1)
        k = np.round((c + lag[ci] - N_FFT // 2) / HOP).astype(int)
        ok = (w[ci] > 0.5) & (k >= 0) & (k < self.Pt.shape[1]) & actp
        if ok.sum() * HOP < 6 * self.sr:                                            # under 6 s of same-notes material
            return Tdb, Pdb, "free"
        kk = k[ok]; m = self.binmask[:, kk]
        num = (self.Pt[:, kk] * m).sum(1); den = (Pp[:, ok] * m).sum(1); cov = m.mean(1)
        d_al = _db(num) - _db(den)
        d_free = Tdb - Pdb
        good = cov >= 0.03
        if good.sum() < 16:
            return Tdb, Pdb, "free"
        # level of the aligned estimate is absolute, the free one is relative: line them up over the trusted mids
        ref = good & self.anchor
        d_free = d_free + np.median((d_al - d_free)[ref])
        idx = np.arange(len(d_al)); gi = idx[good]
        near = gi[np.abs(idx[:, None] - gi[None, :]).argmin(1)]
        d = np.where(good, d_al, d_free + (d_al - d_free)[near])
        return Pdb + d, Pdb, "aligned"


def frac_oct_smooth_db(freqs, db, frac=24.0):
    out = np.empty_like(db); k = 2.0 ** (0.5 / frac)
    c = np.concatenate([[0.0], np.cumsum(db)])
    lo = np.searchsorted(freqs, freqs / k, "left"); hi = np.maximum(np.searchsorted(freqs, freqs * k, "right"), lo + 1)
    return (c[hi] - c[lo]) / (hi - lo)


CAB_PRIOR_DB_PER_OCT = -16.5


def top_end_rule(freqs, g_db, t_db, p_db, f_obs, rule):
    """Fill the correction above observable_hz without looking at the stem there.
    g_db: smoothed correction (target-prediction), t_db / p_db: smoothed target and prediction level curves.
      d1  : hold the correction flat from f_obs.
      d2  : continue the TARGET's own roll-off slope (measured over the last trusted octave, -6..-36 dB/oct).
      d2p : as d2, but the slope is measured only above the upper-mid presence peak and blended with a speaker
            prior (-16.5 dB/oct) when little roll-off is visible below f_obs."""
    g = g_db.copy()
    hi = freqs > f_obs
    if not hi.any() or f_obs >= freqs[-1] * 0.98:
        return g, None
    i0 = max(1, int(np.searchsorted(freqs, f_obs)) - 1)
    oct_ = np.log2(np.maximum(freqs, 1.0) / f_obs)
    ts = frac_oct_smooth_db(freqs, t_db, 3.0)
    if rule == "d1":
        g[hi] = g[i0]
        slope = None
    else:
        if rule == "d2p":
            pk_band = (freqs >= 1500.0) & (freqs <= f_obs)
            f_pk = freqs[pk_band][np.argmax(ts[pk_band])] if pk_band.any() else f_obs
            bw = math.log2(f_obs / max(f_pk, 1.0))
            sel = (freqs >= f_pk * 1.12) & (freqs <= f_obs)
            meas = np.polyfit(np.log2(freqs[sel]), ts[sel], 1)[0] if (bw > 0.25 and sel.sum() >= 8) else CAB_PRIOR_DB_PER_OCT
            wgt = float(np.clip(bw / 0.75, 0.0, 1.0))
            slope = wgt * meas + (1.0 - wgt) * CAB_PRIOR_DB_PER_OCT
        else:
            sel = (freqs >= f_obs / 2.0) & (freqs <= f_obs)
            slope = np.polyfit(np.log2(freqs[sel]), ts[sel], 1)[0]
        slope = float(np.clip(slope, -36.0, -6.0))
        # target continues along `slope`; the correction is whatever takes the prediction's own shape there
        g[hi] = g[i0] + slope * oct_[hi] - (p_db[hi] - p_db[i0])
    # safety net only: nothing may be boosted far beyond the last trusted correction, and the very top is eased off
    g[hi] = np.minimum(g[hi], g[i0] + 12.0)
    top = freqs > 12000.0
    g[top] -= 18.0 * np.log2(freqs[top] / 12000.0)
    return g, slope
