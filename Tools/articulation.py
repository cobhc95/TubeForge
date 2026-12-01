"""Articulation stage (Polish v2): note separation WITHOUT moving the tone.

Why it replaces the 4-band neural Polish (measured, bench/artic_table.py + bench/hf_motion.py):
  * v1 gives each of 4 bands its own free gain from a 500-weight MLP.  Against the hidden truths it made the
    time-aligned match worse on all four test mixes and the tone worse on two, and it moves the top band on its own
    ("highs pulling all over the place").
  * The stem's dynamics above ~4 kHz are not evidence (its dip error vs truth ranges from -4.5 to +2.3 dB).

v2 is ONE number and is exactly transparent at zero:
      y = wet * g(t),      g_dB(t) = D * c(t)
  c(t) in [-1, +1] comes from the player's DI only: fast (4 ms) vs slow (45 ms) envelope, + on a pick attack, - in the
  valley before the next note.  The whole spectrum moves TOGETHER, so the tone at any instant is the amp's own.
  (A separate control for the band below 250 Hz was tried and dropped: it needed 8 dB of gain to move the low-band
  note-rate movement by 0.1-0.3 dB on two test cases - the DI envelope is not the right handle for it.)

D is fitted so the capture's dip between notes in the 1-4.2 kHz band reaches the reference's, and only if it falls short
by more than the dead band (0.5 dB or 5 % of the reference dip): on the four hidden-truth mixes the un-polished capture is
already the closest to the truth, and there the stage must do nothing.
"""
import math
import numpy as np
from scipy import signal, ndimage
from scipy.signal import lfilter

D_MAX = 6.0
DEAD_DB, DEAD_REL = 0.5, 0.05
HOLD_S = 0.016
# Only the part above this first-order shelf is moved.  Broadband (v2b) ducked the low-end body between notes and
# lowered 60-250 Hz by ~0.4 dB on the listening window: the Leader heard it as "missing lows / choked" (#92).
SHELF_HZ = 630.0
# The separated stem OVERSTATES the dip between notes of a high-gain guitar: measured against the true guitar it reads
# +0.6 dB (mix A), +0.7 dB (mix A2) and +1.1 dB (B, a real album multitrack) in 1-4.2 kHz (bench/dip_bias.py).  Chasing
# the raw stem made an already-correct capture 1 dB too choppy against hidden truth (bench/gate3b.py Aoc).  The target is
# therefore the stem's dip minus half of the mean measured bias; half, because the one listening verdict available
# (Leader #92, Waking the Demon) preferred an amount close to the raw-stem target.  This is the least certain number here.
# 2026-11-30, Leader #113: with the target at stem minus 0.4 dB (dip 4.5 dB on Waking the Demon) the separation was
# still judged clearly short of the record; #89 (4.8 dB, the raw-stem amount) had been judged right and 6.2 dB unnatural.
# Two listening verdicts on the real song outweigh the correction derived from other mixes, so the correction is off.
# Known cost: on the truth control "right amp driven 12 dB too hot" this adds D = 3.5 dB and a 1 dB dip overshoot.
STEM_DIP_BIAS_DB = 0.0
# Upper edge of the moved band (two cascaded one-pole low-passes).  v2c moved everything above the shelf, so every pick
# attack was brightened up to 20 kHz: the Leader heard "more high end and hissing" (#103) against #79, whose top end was
# the same in the long run.  Above this edge nothing is ever boosted; the highs only follow the VALLEY part of the gain
# (g <= 1), which turns the bright noises at the end of notes down and never up.
TOP_HZ = 5000.0
# Highs in time (Leader #151-#164).  With the top end matched to the separated guitar, the highs still sounded wrong: in
# the separated guitar they sit at the START of each note and fall away before the next one, in the capture they were
# spread evenly (weaker note starts, a high pitch hanging on at note ends).  fit_high() measures, per song, how much
# lift at a note start and how much drop before the next note the capture needs to move like the reference in HF_BAND.
# Only a FRACTION of the fitted amounts is applied: the separator exaggerates this movement (on Waking the Demon the
# record's own exposed guitar moves 6.6-7.8 dB between notes above 4 kHz, its separated version 10-14 dB), and of
# "none / half / all" the Leader chose half by ear (#157).
HF_BAND = (5000.0, 9000.0)
HF_TIME_FRACTION = 0.5
HF_MAX_DB = 12.0
HOP = 128


def _env_sq(x, sr, tau):
    a = math.exp(-1.0 / (tau * sr))
    return np.maximum(0.0, lfilter([1.0 - a], [1.0, -a], np.asarray(x, np.float64) ** 2))


def control(di, sr, span_db=9.0, body=True):
    """c(t) in [-1, 1] from the dry DI.  Silence gives 0 (no action).
    body=True: the envelopes are taken on the note BODY (100-1500 Hz) only, so a finger-lift / string squeak at the end
    of a note (highs only, Leader #84) can never be mistaken for a pick attack and boosted; while the body is dying the
    control is negative, which turns such a squeak DOWN."""
    x = np.asarray(di, np.float64)
    if body:
        # exactly the biquads of ArticulationEngine in Source/dsp/PerceptualPolishEngine.h (RBJ, Q = 0.7071)
        def bq(f0, hp):
            w0 = 2.0 * math.pi * min(f0, sr * 0.45) / sr
            cs, sn = math.cos(w0), math.sin(w0)
            al = sn / (2.0 * 0.70710678)
            a0 = 1.0 + al
            b = (np.array([(1.0 + cs) * 0.5, -(1.0 + cs), (1.0 + cs) * 0.5]) if hp
                 else np.array([(1.0 - cs) * 0.5, 1.0 - cs, (1.0 - cs) * 0.5])) / a0
            return b, np.array([1.0, -2.0 * cs / a0, (1.0 - al) / a0])
        x = lfilter(*bq(1500.0, False), lfilter(*bq(100.0, True), x))
    # 16 ms peak hold before both envelopes: without it the 4 ms envelope follows the string's own vibration on a held
    # low note and the gain ripples at twice the note's pitch (measured 1.9 dB peak-to-peak on a drop-C note at D = 3,
    # bench/artic_audit.py).  With it a single held note down to 62 Hz gives a perfectly steady gain.
    w = max(1, int(round(HOLD_S * sr)))
    h = ndimage.maximum_filter1d(x * x, w, origin=(w - 1) // 2, mode="constant", cval=0.0)     # causal max of the last w samples
    a_f = math.exp(-1.0 / (0.004 * sr)); a_s = math.exp(-1.0 / (0.045 * sr))
    ef = lfilter([1.0 - a_f], [1.0, -a_f], h); es = lfilter([1.0 - a_s], [1.0, -a_s], h)
    eps = 1e-8 if not body else 2.5e-9
    s = 10.0 * np.log10((ef + eps) / (es + eps))
    c = np.clip(s / span_db, -1.0, 1.0)
    a = math.exp(-1.0 / (0.003 * sr))
    return lfilter([1.0 - a], [1.0, -a], c)


def shelf_high(x, sr, fc):
    """h = x - LP1(x), LP1 = bilinear one-pole low-pass at fc (Astra #96).  y = x + (g - 1) * h is then a first-order shelf
    whose magnitude runs monotonically from 1 (at DC) to g (at Nyquist): no crossover notch is possible, and g = 1 is
    exactly the input."""
    k = math.tan(math.pi * min(fc, sr * 0.45) / sr)
    b0 = k / (1.0 + k); a1 = (k - 1.0) / (k + 1.0)
    x = np.asarray(x, np.float64)
    return x - lfilter([b0, b0], [1.0, a1], x)


def _lp1(x, sr, fc):
    k = math.tan(math.pi * min(fc, sr * 0.45) / sr)
    b0 = k / (1.0 + k); a1 = (k - 1.0) / (k + 1.0)
    return lfilter([b0, b0], [1.0, a1], np.asarray(x, np.float64))


def split(wet, sr, fc, top=TOP_HZ):
    """(mid, high): h = wet - LP1(wet) at fc;  mid = LP1(LP1(h)) at top;  high = h - mid.  low + mid + high == wet exactly."""
    w = np.asarray(wet, np.float64)
    h = w - _lp1(w, sr, fc)
    if not top:
        return h, np.zeros_like(h)
    m = _lp1(_lp1(h, sr, top), sr, top)
    return m, h - m


def high_trim(wet, c, sr, D, fc, top=TOP_HZ):
    """Constant k for the MID part so that its long-term level is unchanged (g(t) alone lowers it a little because the
    valleys outweigh the attacks).  With it the long-term spectrum stays where the Cab IR put it."""
    if D <= 0.0 or not fc:
        return 1.0
    m, _ = split(wet, sr, fc, top); g = 10.0 ** (D * c[:len(m)] / 20.0)
    e = m * m; act = e > 1e-3 * np.percentile(e, 99)
    return float(np.sqrt(np.sum(e[act]) / (np.sum((g * g * e)[act]) + 1e-20)))


def high_gain(c, lift, drop):
    """Gain of the part above TOP_HZ: up by `lift` dB at a full pick attack, down by `drop` dB in a full valley."""
    return 10.0 ** ((lift * np.maximum(c, 0.0) + drop * np.minimum(c, 0.0)) / 20.0)


def high_part_trim(u, c, lift, drop):
    """Constant that keeps the long-run level of the high part when it is moved in time."""
    if lift <= 0.0 and drop <= 0.0:
        return 1.0
    gh = high_gain(c[:len(u)], lift, drop); e = u * u; act = e > 1e-3 * np.percentile(e, 99)
    return float(np.sqrt(np.sum(e[act]) / (np.sum((gh * gh * e)[act]) + 1e-20)))


def apply(wet, di, sr, D, c=None, fc=SHELF_HZ, k=None, top=TOP_HZ, lift=0.0, drop=0.0, kh=None):
    """y = wet + (k * g - 1) * mid + G_high * high,   g_dB(t) = D * c(t).
    low (below fc) is never touched; mid (fc..top) gets attack and valley;
    high (above top): lift = drop = 0 -> the valley part of g only (never boosted);
                      otherwise its own movement, (kh * high_gain - 1), level-compensated by kh.
    fc=None: the whole spectrum moves (v2b, kept for comparison).  top=None: everything above fc moves (v2c).
    D = lift = drop = 0 returns the input exactly."""
    hf = lift > 0.0 or drop > 0.0
    if D <= 0.0 and not hf:
        return np.asarray(wet, np.float32)
    n = min(len(wet), len(di))
    c = control(di[:n], sr) if c is None else c[:n]
    w = np.asarray(wet[:n], np.float64)
    g = 10.0 ** (D * c / 20.0)
    if not fc:
        return (w * g).astype(np.float32)
    k = high_trim(w, c, sr, D, fc, top) if k is None else k
    m, u = split(w, sr, fc, top)
    if not hf or not top:
        return (w + (k * g - 1.0) * m + (np.minimum(g, 1.0) - 1.0) * u).astype(np.float32)
    kh = high_part_trim(u, c, lift, drop) if kh is None else kh
    return (w + (k * g - 1.0) * m + (kh * high_gain(c, lift, drop) - 1.0) * u).astype(np.float32)


def fit_high(wet, di, ref, sr, D, k, same_mask=None, log=print, fraction=None):
    """How the highs (HF_BAND) should move in time.  Two numbers, each fitted from the song:
         lift : smallest value at which the capture's loudest moments stand as far above its typical level as the
                reference's do (95th percentile minus median of the 10 ms level);
         drop : smallest value at which its typical level stands as far above its quietest moments (median minus 10th).
    Both are then multiplied by HF_TIME_FRACTION.  Returns (lift, drop, kh, info)."""
    fraction = HF_TIME_FRACTION if fraction is None else fraction
    n = min(len(wet), len(di), len(ref)); wet, di, ref = wet[:n], di[:n], ref[:n]
    c = control(di, sr); w = np.asarray(wet, np.float64)
    m, u = split(w, sr, SHELF_HZ, TOP_HZ); g = 10.0 ** (D * c / 20.0)
    base = w + (k * g - 1.0) * m

    def render(a, v):
        if a <= 0.0 and v <= 0.0:
            return base + (np.minimum(g, 1.0) - 1.0) * u
        return base + (high_part_trim(u, c, a, v) * high_gain(c, a, v) - 1.0) * u

    info = {}
    act_w = _active(w, sr, same_mask, info); act_r = _active(ref, sr, same_mask)

    def pv(x, act):
        e = _band_env_db(x, sr, HF_BAND); e = np.maximum(e, np.percentile(e[act], 95) - 60)[act]
        return float(np.percentile(e, 95) - np.median(e)), float(np.median(e) - np.percentile(e, 10))

    tp, tv = pv(ref, act_r); hp, hv = pv(render(0.0, 0.0), act_w)
    a_fit = 0.0
    if tp - hp > max(DEAD_DB, DEAD_REL * tp):
        for d in np.arange(0.5, HF_MAX_DB + 0.01, 0.5):
            a_fit = float(d)
            if pv(render(d, 0.0), act_w)[0] >= tp:
                break
    v_fit = 0.0
    if tv - hv > max(DEAD_DB, DEAD_REL * tv):
        for d in np.arange(0.5, HF_MAX_DB + 0.01, 0.5):
            v_fit = float(d)
            if pv(render(a_fit, d), act_w)[1] >= tv:
                break
    lift, drop = fraction * a_fit, fraction * v_fit
    kh = high_part_trim(u, c, lift, drop)
    info.update(peak_ref=tp, peak_have=hp, valley_ref=tv, valley_have=hv, lift_fit=a_fit, drop_fit=v_fit)
    log(f"[Articulation] highs in time ({HF_BAND[0] / 1000:g}-{HF_BAND[1] / 1000:g} kHz): loudest above typical {hp:.1f} dB (reference {tp:.1f}), typical above "
        f"quietest {hv:.1f} dB (reference {tv:.1f}) -> fitted lift {a_fit:.1f} / drop {v_fit:.1f} dB, applied x{fraction:g}: lift {lift:.2f}, drop {drop:.2f} dB (k_high {kh:.3f})")
    return lift, drop, kh, info


# ---------------------------------------------------------------------------------------------- fitting
def _band_env_db(x, sr, band):
    sos = signal.butter(4, band, "bandpass", fs=sr, output="sos")
    y = signal.sosfiltfilt(sos, np.asarray(x, np.float64))
    w = int(0.010 * sr)
    return 10 * np.log10(signal.convolve(y ** 2, np.ones(w) / w, "same")[::HOP] + 1e-12)


MIN_MASK_HOPS = 400


def _active(x, sr, mask=None, info=None):
    """Loud playing frames, restricted to `mask` when it leaves at least MIN_MASK_HOPS of them.  info["section"] says
    which happened, so a caller can never mistake a whole-take figure for a section-specific one (Astra #96)."""
    full = _band_env_db(x, sr, (70, 9000))
    slow = 10 * np.log10(ndimage.uniform_filter1d(10 ** (full / 10), int(0.5 * sr / HOP)) + 1e-12)
    act = slow > np.percentile(slow, 95) - 15
    how = "whole take"
    if mask is not None:
        m = np.zeros(len(act), bool); k = min(len(m), len(mask)); m[:k] = mask[:k]
        if (act & m).sum() >= MIN_MASK_HOPS:
            act &= m; how = "same-notes"
        else:
            how = "whole take (same-notes coverage insufficient: %d hops)" % int((act & m).sum())
    if info is not None:
        info["section"] = how
    return act


def _dip(e, act, sr):
    e = np.maximum(e, np.percentile(e[act], 95) - 60)
    k = int(0.15 * sr / HOP)
    return float(np.median((ndimage.maximum_filter1d(e, k) - ndimage.minimum_filter1d(e, k))[act]))


def _mod(e, act, sr):   # used by bench only
    e = np.maximum(e, np.percentile(e[act], 95) - 60)
    sos = signal.butter(2, [4, 16], "bandpass", fs=sr / HOP, output="sos")
    return float(np.sqrt(np.mean(signal.sosfiltfilt(sos, e)[act] ** 2)))


def fit(wet, di, ref, sr, same_mask=None, log=print, fc=SHELF_HZ, bias_db=STEM_DIP_BIAS_DB, top=TOP_HZ):
    """Returns (D, info).  same_mask: bool per HOP frame, True where the DI and the reference play the same notes
    (None = whole take).  D is the smallest depth at which the dip between notes in 1-4.2 kHz, measured on the ACTUAL
    rendered waveform, reaches the reference's dip minus the separator's known bias; nothing is done inside the dead band."""
    n = min(len(wet), len(di), len(ref)); wet, di, ref = wet[:n], di[:n], ref[:n]
    c = control(di, sr)
    info = {}
    act_w = _active(wet, sr, same_mask, info); act_r = _active(ref, sr, same_mask)
    band = (1000, 4200)
    raw = _dip(_band_env_db(ref, sr, band), act_r, sr); tgt = raw - bias_db
    dip_of = lambda y: _dip(_band_env_db(y, sr, band), act_w, sr)
    have = dip_of(wet)
    D, got = 0.0, have
    if tgt - have > max(DEAD_DB, DEAD_REL * tgt):
        for d in np.arange(0.25, D_MAX + 0.01, 0.25):
            D = float(d); got = dip_of(apply(wet, di, sr, D, c=c, fc=fc, top=top))
            if got >= tgt:
                break
    info.update(dip_target=tgt, dip_stem=raw, dip_before=have, dip_after=got, fc=fc, top=top, k=high_trim(wet, c, sr, D, fc, top))
    log(f"[Articulation] D = {D:.1f} dB{'' if not fc else ' in %.0f Hz-%s' % (fc, ('%.1f kHz' % (top / 1000.0)) if top else 'top')} (dip between notes, 1-4.2 kHz: {have:.1f} -> {got:.1f} dB; "
        f"target {tgt:.1f} = stem {raw:.1f} minus {bias_db:.1f} separator bias; fitted on: {info['section']})")
    return D, info
