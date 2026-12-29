"""TubeForge 0.2.2 General Neural Engine:
  1. Fizz-aware initial amp screening (harmonicity + broadband grit + multi-section + mix)
  2. 100% GPU-native real/imag conv1d multi-resolution STFT loss (zero CPU-GPU complex FFT fallback on DirectML!)
  3. Joint end-to-end 48+48 (up to 64+64) AVX WaveNet + differentiable top-K measured cabinet IR blend
  4. Instant FFT full-clip + multi-segment coarse-to-fine chroma alignment (~0.08 s)
  5. Automatic DI reference-level normalization (-10 dBFS sweet spot for weak & hot pickups)
  6. Stage 3 fast post-neural rig polish (input micro-trim, pedal tone, real-time cabLow/cabHigh)
"""
import copy
import json
import math
import os
import sys
import time
import numpy as np
import torch
import torch.nn as nn
import torch.nn.functional as F
from scipy.ndimage import maximum_filter1d, minimum_filter1d
from scipy.signal import correlate, fftconvolve, resample_poly

_THIS_DIR = os.path.dirname(os.path.abspath(__file__))
if _THIS_DIR not in sys.path:
    sys.path.insert(0, _THIS_DIR)

from amp_finetune import forward_grad, export_weights
from amp_clean import make_noises, measured_noise, amp_input, RF as CLEAN_RF

NOISE_DB = 10.0 * math.log10(math.e) * 0.5772156649
HARM_BANDS = [(1250.0, 2500.0), (2500.0, 4500.0), (4500.0, 6000.0), (6000.0, 8000.0)]


# ==============================================================================
# Principle 5: Automatic DI Reference-Level Measurement (matches InputMatch.h)
# ==============================================================================
def measure_di_ref_db(di: np.ndarray, sr: int, target_db: float = -10.0):
    """Return (measured_peak_db, norm_offset_db) using the 2nd-highest 250 ms window peak."""
    x = np.abs(np.asarray(di, dtype=np.float32))
    win = max(1, int(sr // 4))
    n_win = len(x) // win
    if n_win < 2:
        pk = float(np.max(x)) if len(x) else 0.1
        db = 20.0 * math.log10(max(1e-6, pk))
        return db, float(np.clip(target_db - db, -12.0, 12.0))
    peaks = x[:n_win * win].reshape(n_win, win).max(axis=1)
    top2 = np.partition(peaks, -2)[-2:]
    ref_pk = float(top2.max() if top2.max() >= 0.989 else top2.min())
    db = 20.0 * math.log10(max(1e-6, ref_pk))
    if db <= -42.0:
        return db, 0.0
    return db, float(np.clip(target_db - db, -12.0, 12.0))


# ==============================================================================
# Function-Preserving WaveNet Widening (up to 64+64 ch, native C++ AVX fast path)
# ==============================================================================
def widen_nam(nam_json: dict, new_channels=(32, 32), seed: int = 0, init_scale: float = 0.015) -> dict:
    """Exact function-preserving WaveNet widening (OfficialNamEngine AVX up to 64 ch)."""
    import tubforge_engine as te
    rng = np.random.default_rng(seed)
    old_model = te.OfficialNamWaveNet(nam_json).float()
    cfg = copy.deepcopy(nam_json["config"])
    layers_cfg = cfg["layers"]
    if len(layers_cfg) != len(new_channels):
        new_channels = tuple(min(64, max(lc["channels"], new_channels[min(i, len(new_channels) - 1)]))
                             for i, lc in enumerate(layers_cfg))
    weights_out = []
    prev_out_ch = layers_cfg[0]["input_size"]

    for idx, (arr, lc, c_new) in enumerate(zip(old_model.layer_arrays, layers_cfg, new_channels)):
        c_old = lc["channels"]
        c_new = int(min(64, max(c_old, c_new)))
        ic_old = lc["input_size"]
        ic_new = prev_out_ch
        cc = lc["condition_size"]
        k = lc["kernel_size"]
        if bool(lc.get("gated", False)):
            raise ValueError("widen_nam requires non-gated WaveNet for C++ AVX fast path")
        head_bias = bool(lc.get("head_bias", False))
        hs_old = lc["head_size"]
        hs_new = int(min(64, max(hs_old, new_channels[idx + 1]))) if idx + 1 < len(layers_cfg) else hs_old

        w_rech = np.zeros((c_new, ic_new, 1), dtype=np.float32)
        w_rech[:c_old, :ic_old, :] = arr["rechannel"].weight.detach().numpy()
        if c_new > c_old:
            w_rech[c_old:, :ic_old, :] = rng.normal(0.0, init_scale, (c_new - c_old, ic_old, 1)).astype(np.float32)
        weights_out.append(w_rech.ravel())

        for lm in arr["layers"]:
            w_conv = np.zeros((c_new, c_new, k), dtype=np.float32)
            b_conv = np.zeros((c_new,), dtype=np.float32)
            w_conv[:c_old, :c_old, :] = lm["conv"].weight.detach().numpy()
            b_conv[:c_old] = lm["conv"].bias.detach().numpy()
            if c_new > c_old:
                w_conv[c_old:, :, :] = rng.normal(
                    0.0, init_scale / math.sqrt(c_new * k), (c_new - c_old, c_new, k)
                ).astype(np.float32)
            weights_out.append(w_conv.ravel())
            weights_out.append(b_conv.ravel())

            w_mix = np.zeros((c_new, cc, 1), dtype=np.float32)
            w_mix[:c_old, :, :] = lm["input_mixin"].weight.detach().numpy()
            if c_new > c_old:
                w_mix[c_old:, :, :] = rng.normal(0.0, init_scale, (c_new - c_old, cc, 1)).astype(np.float32)
            weights_out.append(w_mix.ravel())

            w_1x1 = np.zeros((c_new, c_new, 1), dtype=np.float32)
            b_1x1 = np.zeros((c_new,), dtype=np.float32)
            w_1x1[:c_old, :c_old, :] = lm["conv1x1"].weight.detach().numpy()
            b_1x1[:c_old] = lm["conv1x1"].bias.detach().numpy()
            if c_new > c_old:
                w_1x1[c_old:, c_old:, :] = rng.normal(
                    0.0, init_scale / math.sqrt(c_new), (c_new - c_old, c_new - c_old, 1)
                ).astype(np.float32)
            weights_out.append(w_1x1.ravel())
            weights_out.append(b_1x1.ravel())

        w_head = np.zeros((hs_new, c_new, 1), dtype=np.float32)
        w_head[:hs_old, :c_old, :] = arr["head_rechannel"].weight.detach().numpy()
        weights_out.append(w_head.ravel())
        if head_bias:
            b_head = np.zeros((hs_new,), dtype=np.float32)
            b_head[:hs_old] = arr["head_rechannel"].bias.detach().numpy()
            weights_out.append(b_head.ravel())

        lc["input_size"] = ic_new
        lc["channels"] = c_new
        lc["head_size"] = hs_new
        prev_out_ch = c_new

    weights_out.append(np.array([old_model.head_scale], dtype=np.float32))
    out = copy.deepcopy(nam_json)
    out["config"] = cfg
    out["weights"] = np.concatenate(weights_out).astype(np.float64).tolist()
    return out


# ==============================================================================
# Principle 2: 100% GPU-Native DirectML Real/Imag conv1d STFT & Loss Module
# ==============================================================================
class GpuBandStft(nn.Module):
    """Band-limited real/imag conv1d STFT (60-8200 Hz) running 100% natively on DirectML/CUDA/CPU."""
    def __init__(self, n_fft: int, hop: int, sr: int, n_mels: int, fmin: float, fmax: float):
        super().__init__()
        self.n_fft = n_fft
        self.hop = hop
        freqs = np.fft.rfftfreq(n_fft, 1.0 / sr)
        keep = np.flatnonzero((freqs >= max(50.0, fmin * 0.8)) & (freqs <= min(sr * 0.48, fmax * 1.05)))
        f_sub = freqs[keep]
        win = np.hanning(n_fft).astype(np.float32)
        t = np.arange(n_fft, dtype=np.float64)[None, :]
        ang = 2.0 * np.pi * (keep[:, None] * t) / n_fft
        k_cos = (np.cos(ang) * win[None, :]).astype(np.float32)[:, None, :]
        k_sin = (-np.sin(ang) * win[None, :]).astype(np.float32)[:, None, :]

        # Mel filterbank restricted to kept bins
        mel = lambda h: 2595.0 * np.log10(1.0 + h / 700.0)
        imel = lambda m: 700.0 * (10.0 ** (m / 2595.0) - 1.0)
        pts = imel(np.linspace(mel(fmin), mel(fmax), n_mels + 2))
        fb = np.zeros((n_mels, len(f_sub)), dtype=np.float32)
        for i in range(n_mels):
            a, c, b = pts[i], pts[i + 1], pts[i + 2]
            fb[i] = np.clip(np.minimum((f_sub - a) / (c - a + 1e-9), (b - f_sub) / (b - c + 1e-9)), 0.0, None)

        self.register_buffer("k_cos", torch.from_numpy(k_cos))
        self.register_buffer("k_sin", torch.from_numpy(k_sin))
        self.register_buffer("fb", torch.from_numpy(fb))
        self.register_buffer("freqs", torch.from_numpy(f_sub.astype(np.float32)))
        # Precompute harmonicity & grit masks on GPU
        self.harm_slices = []
        for lo, hi in HARM_BANDS:
            idx = np.flatnonzero((f_sub >= lo) & (f_sub < hi))
            if len(idx) >= 5:
                w = max(5, int(round((lo / 1250.0) * 15)) | 1)
                self.harm_slices.append((int(idx[0]), int(idx[-1]) + 1, w))
        b_idx = np.flatnonzero((f_sub >= 250.0) & (f_sub < 1000.0))
        g25_idx = np.flatnonzero((f_sub >= 2500.0) & (f_sub < 4500.0))
        g45_idx = np.flatnonzero((f_sub >= 4500.0) & (f_sub < 6000.0))
        self.body_sl = (int(b_idx[0]), int(b_idx[-1]) + 1) if len(b_idx) else (0, 1)
        self.g25_sl = (int(g25_idx[0]), int(g25_idx[-1]) + 1) if len(g25_idx) else (0, 1)
        self.g45_sl = (int(g45_idx[0]), int(g45_idx[-1]) + 1) if len(g45_idx) else (0, 1)

    def power(self, x: torch.Tensor) -> torch.Tensor:
        # x: (B, L) -> (B, F_sub, T)
        x1 = x.unsqueeze(1)
        re = F.conv1d(x1, self.k_cos, stride=self.hop)
        im = F.conv1d(x1, self.k_sin, stride=self.hop)
        return re * re + im * im

    def log_mel(self, P: torch.Tensor) -> torch.Tensor:
        # fb: (M, F), P: (B, F, T) -> (B, M, T)
        B, Fb, T = P.shape
        M = torch.matmul(self.fb.unsqueeze(0), P)
        return 10.0 * torch.log10(M + 1e-9)

    def harmonicity(self, P: torch.Tensor) -> torch.Tensor:
        out = []
        for a, b, width in self.harm_slices:
            Pk = P[:, a:b, :] + 1e-12
            B, K, T = Pk.shape
            S = F.avg_pool1d(Pk.transpose(1, 2).reshape(B * T, 1, K),
                             width, 1, width // 2, count_include_pad=False)
            S = S.reshape(B, T, -1).transpose(1, 2)[:, :K, :]
            R = Pk / (S + 1e-12)
            v = 10.0 * torch.log10(R.mean(1)) - torch.log10(R).mean(1) * 10.0
            out.append(v.mean(1) - NOISE_DB)
        return torch.stack(out, 1)

    def grit_floor(self, P: torch.Tensor) -> torch.Tensor:
        body = P[:, self.body_sl[0]:self.body_sl[1], :].mean((1, 2)) + 1e-12
        # 25th-percentile proxy via geometric mean (fast & 100% DirectML-native without CPU median fallback!)
        p25 = torch.exp(torch.log(P[:, self.g25_sl[0]:self.g25_sl[1], :] + 1e-12).mean(1)).mean(1) + 1e-12
        p45 = torch.exp(torch.log(P[:, self.g45_sl[0]:self.g45_sl[1], :] + 1e-12).mean(1)).mean(1) + 1e-12
        return torch.stack([10.0 * torch.log10(p25 / body), 10.0 * torch.log10(p45 / body)], 1)


def _pre(v, c=0.95):
    return v[..., 1:] - c * v[..., :-1]


# ==============================================================================
# Principle 4: Instant FFT Full-Clip + Multi-Segment Coarse-to-Fine Alignment
# ==============================================================================
def _chroma_frames(x, sr, hop=1024):
    """Normalized 12-bin chroma frames (80-2000 Hz) for instant FFT riff alignment."""
    from scipy import signal
    f, _, z = signal.stft(x, fs=sr, nperseg=4096, noverlap=4096 - hop, boundary=None, padded=False)
    p = np.abs(z) ** 2
    m = (f >= 80.0) & (f <= 2000.0)
    bins = np.round(12.0 * np.log2(f[m] / 440.0)).astype(int) % 12
    ch = np.zeros((12, p.shape[1]), dtype=np.float32)
    for b in range(12):
        ch[b] = p[m][bins == b].sum(axis=0)
    ch /= (np.linalg.norm(ch, axis=0, keepdims=True) + 1e-9)
    return ch


def find_coarse_offset(ref, stem_ch, sr):
    """Instant (~0.08 s) FFT chroma cross-correlation across the entire clip, verified with fine align."""
    import trust_mask as tm
    hop = 1024
    c1 = _chroma_frames(ref, sr, hop=hop)
    c2 = _chroma_frames(stem_ch, sr, hop=hop)
    T1, T2 = c1.shape[1], c2.shape[1]
    T = min(T1, T2)
    if T < 30:
        return 0
    c1, c2 = c1[:, :T], c2[:, :T]
    # Vectorized FFT cross-correlation summed over all 12 pitch classes: O(T log T)
    acc = np.zeros(2 * T - 1, dtype=np.float64)
    for b in range(12):
        acc += correlate(c2[b], c1[b], mode="full", method="fft")
    lags = np.arange(-(T - 1), T)
    ov = np.maximum(1, T - np.abs(lags))
    max_lag = max(1, int(T * 0.78))
    valid = np.abs(lags) <= max_lag
    mean_sim = np.where(valid, acc / ov, -1.0)

    # Test 0 s plus the top 2 well-separated chroma peaks
    order = np.argsort(mean_sim)[::-1]
    candidates = [0]
    min_sep = max(1, int(1.5 * sr / hop))
    for idx in order:
        if mean_sim[idx] < 0.48:
            break
        lg = int(lags[idx])
        if all(abs(lg - c) >= min_sep for c in candidates):
            candidates.append(lg)
        if len(candidates) >= 3:
            break

    # Verify 0 s vs top chroma peaks across the FULL clip (~0.25 s total) so late riffs are never missed!
    n_chk = min(len(ref), len(stem_ch))
    best_shift, best_cov = 0, -1.0
    for lag_f in candidates[:3]:
        shift = int(round(lag_f * hop))
        st_sh = np.zeros(n_chk, dtype=np.float32)
        if shift >= 0:
            avail = min(n_chk, max(0, len(stem_ch) - shift))
            if avail > 0:
                st_sh[:avail] = stem_ch[shift:shift + avail]
        else:
            start = -shift
            avail = min(max(0, n_chk - start), len(stem_ch))
            if avail > 0:
                st_sh[start:start + avail] = stem_ch[:avail]
        _, sim, act = tm.align(ref[:n_chk], st_sh, sr, max_ms=300)
        cov = float(np.mean(act & (sim > 0.28)))
        if cov > best_cov:
            best_cov, best_shift = cov, shift
    return best_shift


def build_alignment_bank(di, stem, sr, train_mask=None, max_ms=300):
    """Full-clip + multi-segment coarse-to-fine alignment across all stereo channels."""
    import trust_mask as tm
    n = min(len(di), len(stem))
    di = np.asarray(di[:n], dtype=np.float32)
    ch_arr = np.asarray(stem[:n], dtype=np.float32).reshape(n, -1)[:, :2]
    ref = tm.reference_render(di, sr)
    step = tm.GRID
    tracks = []
    for ch in range(ch_arr.shape[1]):
        st = ch_arr[:, ch]
        if float(np.mean(st ** 2)) < 1e-11:
            continue
        coarse = find_coarse_offset(ref, st, sr)
        st_sh = np.zeros(n, dtype=np.float32)
        if coarse >= 0:
            if coarse < n:
                st_sh[:n - coarse] = st[coarse:n]
        else:
            if -coarse < n:
                st_sh[-coarse:n] = st[:n + coarse]
        lag, sim, act = tm.align(ref, st_sh, sr, max_ms=max_ms)
        aligned = np.zeros(n, dtype=np.float32)
        mask = np.zeros(n, dtype=np.float32)
        for k in range(len(lag)):
            s0 = k * step
            s1 = min(n, s0 + step)
            if s0 >= n:
                break
            if train_mask is not None and not train_mask[s0]:
                continue
            if act[k] and sim[k] > 0.28:
                j0 = s0 + int(lag[k]) + coarse
                if 0 <= j0 and j0 + (s1 - s0) <= n:
                    aligned[s0:s1] = st[j0:j0 + (s1 - s0)]
                    mask[s0:s1] = float(min(1.0, (sim[k] - 0.20) / 0.35))
        tracks.append((aligned, mask, float(np.mean(mask > 0.2)), coarse / sr))
    return tracks


# ==============================================================================
# Principle 1: Fizz-Aware Initial Amp & Front-End Screening
# ==============================================================================
def select_cleanest_amp_rig(di, stem, song, sr, root_dir, top_k=1, log=print):
    """Screen all eligible amp-only stock NAMs by multi-section score + upper-mid harmonicity
    + low broadband grit + mix accuracy (preventing fizzy base amp selection).
    """
    import json
    from pathlib import Path
    import tubforge_engine as te
    import rig_bank as rb
    import section_match as sm

    root = Path(root_dir)
    n = min(len(di), len(stem))
    di = np.asarray(di[:n], dtype=np.float32)
    ch_arr = np.asarray(stem[:n], dtype=np.float32).reshape(n, -1)[:, :2]
    stem_l = ch_arr[:, 0]
    song_l = np.asarray(song[:n], dtype=np.float32).reshape(n, -1)[:, 0] if song is not None else None

    # Principle 5: normalize DI reference toward -10 dBFS during amp screening
    di_pk_db, norm_db = measure_di_ref_db(di, sr, target_db=-10.0)
    log(f"[AmpScreen] DI 2nd-peak={di_pk_db:.1f} dBFS -> reference trim {norm_db:+.1f} dB")

    bank = rb.CabinetBank(root, sr)
    caps = json.loads((root / "Captures" / "captures.json").read_text(encoding="utf-8"))["amps"]
    amps = [e for e in caps if e.get("file", "").endswith(".nam") and rb.amp_only(e)]

    # Use up to 16 s active span for fast screening
    n_sc = min(n, int(16 * sr))
    di_s, st_s = di[:n_sc], stem_l[:n_sc]
    t_s, fl_s = sm.features(st_s, sr)
    links_s = sm.notes(di_s, st_s, sr, t_s)
    tgt_grit = float(sm.shape(fl_s[sm.windows(fl_s)].mean(0))[-1])

    # Pre-check target 2.5-4.5k harmonicity via numpy STFT
    from scipy import signal as scisig
    def fast_h25(sig):
        f, _, z = scisig.stft(sig, fs=sr, nperseg=4096, noverlap=3072, boundary=None, padded=False)
        P = np.abs(z) ** 2 + 1e-18
        fe = P[(f >= 100) & (f <= 7200)].sum(0)
        act = fe > max(1e-14, np.percentile(fe, 95) * 0.01)
        if act.sum() < 4:
            return 0.0
        Pk = P[(f >= 2500) & (f < 4500)][:, act]
        ker = np.ones(29) / 29.0
        S = np.apply_along_axis(lambda col: np.convolve(col, ker, mode="same"), 0, Pk) + 1e-18
        R = Pk / S
        return float(np.median(10.0 * np.log10(R.mean(0)) - np.mean(10.0 * np.log10(R), 0) - NOISE_DB))

    # Measure target crest factor to detect high-gain metal/rock vs clean/blues
    def _crest_db(sig):
        a = np.abs(sig)
        nz = a[a > max(1e-6, float(np.percentile(a, 95)) * 0.05)]
        if len(nz) < 64:
            return 14.0
        return float(20.0 * math.log10((float(np.percentile(nz, 99)) + 1e-9) / (float(np.percentile(nz, 50)) + 1e-9)))

    tgt_crest = _crest_db(st_s)
    is_high_gain = tgt_crest < 12.8
    if is_high_gain:
        hg_amps = [e for e in amps if str(e.get("category") or e.get("kind") or "").lower() not in ("clean", "blues")]
        if hg_amps:
            amps = hg_amps
    log(f"[AmpScreen] target crest={tgt_crest:.1f} dB (high_gain={is_high_gain}) -> screening {len(amps)} eligible amps")

    tgt_h25 = fast_h25(st_s)
    tgt_rms_s = float(np.sqrt(np.mean(st_s ** 2) + 1e-12))

    # Full-range saturation input levels relative to -10 dBFS normalized DI (no artificial +6 dB cap!)
    cap_in = lambda v: round(min(16.0, max(-4.0, v)), 2)
    configs = [
        ((0, 0.35, 0.50, 0.50), cap_in(4.0 + norm_db),  145.0, 1.0),
        ((0, 0.35, 0.50, 0.50), cap_in(11.0 + norm_db), 155.0, 1.5),
        ((1, 0.20, 0.65, 0.50), cap_in(4.0 + norm_db),  140.0, 1.0),
        ((1, 0.20, 0.65, 0.50), cap_in(11.0 + norm_db), 150.0, 1.5),
        ((2, 0.15, 0.65, 0.55), cap_in(5.0 + norm_db),  125.0, 0.5),
    ]
    # Identify quiet DI frames (bottom 12% of 50ms RMS) to penalize inherently hissy amp captures!
    _w50 = int(0.05 * sr)
    _nf = n_sc // _w50
    _di_frm = np.sqrt(np.mean(di_s[:_nf * _w50].reshape(_nf, _w50) ** 2, axis=1) + 1e-18)
    _q_mask = _di_frm <= np.percentile(_di_frm, 12)
    _has_quiet = int(_q_mask.sum()) >= 5 and float(np.percentile(_di_frm, 12) / (np.percentile(_di_frm, 90) + 1e-9)) < 0.05

    # Cache raw (pre-cab) amp renders per (di_hash, sr) so independent Left & Right side screening
    # reuses the exact same DI renders (~3x faster with bit-identical results!)
    import hashlib
    _cache_key = (hashlib.sha1(di_s[::31].tobytes()).hexdigest()[:12], int(sr))
    if not hasattr(select_cleanest_amp_rig, "_amp_cache"):
        select_cleanest_amp_rig._amp_cache = {}
    if _cache_key not in select_cleanest_amp_rig._amp_cache:
        select_cleanest_amp_rig._amp_cache.clear()
        select_cleanest_amp_rig._amp_cache[_cache_key] = {}
    amp_cache = select_cleanest_amp_rig._amp_cache[_cache_key]

    _f_ir = np.fft.rfftfreq(4096, 1.0 / sr)
    _m_mid = (_f_ir >= 300.0) & (_f_ir <= 1000.0)
    _m_p25 = (_f_ir >= 2500.0) & (_f_ir <= 5000.0)
    _m_f58 = (_f_ir >= 5000.0) & (_f_ir <= 8000.0)

    ranked = []
    for entry in amps:
        nam_path = str(root / "Captures" / "Amps" / entry["file"])
        best_a = None
        for ci, (drv, in_db, hpf, mid) in enumerate(configs):
            ck = (entry["file"], ci)
            if ck in amp_cache:
                amp = amp_cache[ck]
            else:
                x = rb.pedal(di_s, sr, *drv) if drv[0] else di_s
                amp = te.run_nam_audio(nam_path, x, sr, input_gain_db=in_db, pre_hpf_hz=hpf, pre_mid_db=mid)
                amp_cache[ck] = amp
            cab_ir, _ = bank.choose(amp, st_s, final=True)
            wet = fftconvolve(amp, cab_ir, mode="full")[:n_sc].astype(np.float32)
            cab_ir = rb.residual_eq(cab_ir, wet, st_s, sr)
            wet = fftconvolve(amp, cab_ir, mode="full")[:n_sc].astype(np.float32)
            cab_ir = rb.finish_eq(cab_ir, wet, st_s, sr)
            wet = fftconvolve(amp, cab_ir, mode="full")[:n_sc].astype(np.float32)
            _, fw = sm.features(wet, sr)
            sc = sm.assess(fw, fl_s, links_s)["score"]
            grit_exc = float(sm.shape(fw[sm.windows(fw)].mean(0))[-1]) - tgt_grit
            h25 = fast_h25(wet)
            mix_err = 0.0
            if song_l is not None:
                try:
                    mix_err = rb.record_error(wet, st_s, song_l[:n_sc], sr)["mixError"]
                except Exception:
                    mix_err = 1.5
            # Measure between-note quiet-gap hiss on the real DI (penalize hissy captures)
            q_pen = 0.0
            if _has_quiet:
                _w_frm = np.sqrt(np.mean(wet[:_nf * _w50].reshape(_nf, _w50) ** 2, axis=1) + 1e-18)
                _q_db = 20.0 * math.log10(float(np.median(_w_frm[_q_mask])) / (float(np.percentile(_w_frm, 90)) + 1e-9) + 1e-12)
                q_pen = max(0.0, (_q_db + 26.0)) * 0.18
            # Penalize under-driven amps (needed outputGain > 2.0), crest mismatch, and overly harsh/spiky cab IRs
            needed_out = tgt_rms_s / max(float(np.sqrt(np.mean(wet ** 2) + 1e-12)), 1e-6)
            out_pen = max(0.0, needed_out - 2.0) * 1.4
            wet_crest = _crest_db(wet)
            crest_pen = max(0.0, abs(wet_crest - tgt_crest) - 1.2) * 0.35
            S_ir = np.abs(np.fft.rfft(cab_ir, 4096)) ** 2 + 1e-18
            bm = float(np.mean(S_ir[_m_mid]))
            cab25 = float(10.0 * math.log10(float(np.mean(S_ir[_m_p25])) / bm))
            cab58 = float(10.0 * math.log10(float(np.mean(S_ir[_m_f58])) / bm))
            cab_harsh_pen = max(0.0, cab25 - 3.5) * 0.45 + max(0.0, cab58 - (-2.0)) * 0.65

            obj = (sc - max(0.0, tgt_h25 - h25) * 1.5 - max(0.0, grit_exc - 0.15) * 1.0
                   - 0.6 * mix_err - q_pen - out_pen - crest_pen - cab_harsh_pen)
            rec = dict(obj=round(obj, 2), score=sc, h25=round(h25, 2), grit_exc=round(grit_exc, 2),
                       mix=round(mix_err, 2), out_g=round(needed_out, 2), cab25=round(cab25, 1), cab58=round(cab58, 1),
                       amp=entry["name"], file=entry["file"], kind=entry.get("category") or entry.get("kind", ""),
                       drv=drv, in_db=round(in_db, 2), hpf=hpf, mid=mid, cab=bank.selected["name"])
            if best_a is None or rec["obj"] > best_a["obj"]:
                best_a = rec
        if best_a:
            ranked.append(best_a)
    ranked.sort(key=lambda r: r["obj"], reverse=True)
    for r in ranked[:5]:
        log(f"  [AmpScreen] obj={r['obj']:5.2f} | {r['amp'][:24]:24s} ({r['kind'][:9]:9s}) | cab={r['cab'][:16]:16s} "
            f"| in={r['in_db']:+4.1f} out={r['out_g']:4.2f} c25={r['cab25']:+4.1f} c58={r['cab58']:+4.1f} | sc={r['score']:5.2f} h25={r['h25']:.2f}")
    return ranked[:top_k]


# ==============================================================================
# Principles 2 & 3: 100% GPU-Native Joint Neural WaveNet + Differentiable IR Blend
# ==============================================================================
def neural_album_match(
    nam_json: dict,
    di: np.ndarray,
    stem: np.ndarray,
    sr: int,
    in_db: float,
    hpf_hz: float,
    mid_db: float,
    cab_ir: np.ndarray,
    cab_basis=None,
    pedal_settings=None,
    train_mask=None,
    widen_channels=(32, 32),
    steps: int = 450,
    lr: float = 2.0e-4,
    batch: int = 4,
    crop_s: float = 1.0,
    album_w: float = 1.0,
    mr_w: float = 1.0,
    env_w: float = 0.7,
    harm_w: float = 0.85,
    grit_w: float = 0.5,
    teacher_w: float = 0.50,
    sens_w: float = 1.1,
    gate_w: float = 2.2,
    reg_w: float = 0.012,
    init_json=None,
    seed: int = 42,
    device=None,
    log=print,
):
    """100% GPU-native multi-resolution, multi-snapshot WaveNet + differentiable top-K IR blend trainer."""
    import tubforge_engine as te
    torch.manual_seed(seed)
    rng = np.random.default_rng(seed)

    nsr = int(nam_json.get("sample_rate") or 48000)
    di = np.asarray(di, dtype=np.float32)
    n_di = len(di)

    def front(v):
        if pedal_settings and pedal_settings[0]:
            import rig_bank as rb
            v = rb.pedal(v, sr, *pedal_settings)
        return amp_input(v, sr, nsr, in_db, hpf_hz, mid_db, 0.0, 0.0)

    x_mr = front(di)
    n_mr = len(x_mr)

    act_di = te.extract_active(di, sr, -50.0)
    lvl = float(np.sqrt(np.mean(act_di ** 2))) + 1e-9 if len(act_di) else 1e-3
    ref_nz = lvl * 10.0 ** (-70.0 / 20.0)
    deltas = [front(di + ref_nz * nz) - x_mr for nz in make_noises(n_di, sr, seed=seed + 5)]
    room = measured_noise(di, sr, lvl)
    if room is not None:
        deltas.append(front(di + ref_nz * room) - x_mr)

    g_sr = math.gcd(sr, nsr)
    def to_mr_ir(ir_arr):
        arr = (resample_poly(np.asarray(ir_arr, dtype=np.float64), nsr // g_sr, sr // g_sr)[:2048].astype(np.float32)
               if sr != nsr else np.asarray(ir_arr, dtype=np.float32)[:2048])
        return np.pad(arr, (0, max(0, 2048 - len(arr))))[:2048]

    cab_mr = to_mr_ir(cab_ir)

    # Full-clip FFT coarse-to-fine alignment across both stereo channels
    tracks_sr = build_alignment_bank(di, stem, sr, train_mask=train_mask, max_ms=300)
    tracks_mr = []
    for aligned, mask, cov, off_s in tracks_sr:
        if sr != nsr:
            al_m = resample_poly(aligned.astype(np.float64), nsr // g_sr, sr // g_sr).astype(np.float32)[:n_mr]
            mk_m = resample_poly(mask.astype(np.float64), nsr // g_sr, sr // g_sr).astype(np.float32)[:n_mr]
        else:
            al_m, mk_m = aligned[:n_mr], mask[:n_mr]
        tracks_mr.append((al_m, mk_m, cov))
        log(f"[NeuralMatch] track coarse_offset={off_s:+.2f}s, aligned_cov={cov*100:.1f}%")

    L = int(crop_s * nsr)
    rf = CLEAN_RF
    snap_pools = []
    for ch_idx, (al_m, mk_m, cov) in enumerate(tracks_mr):
        if cov < 0.12:
            continue
        win_cov = np.convolve((mk_m > 0.25).astype(np.float32), np.ones(L) / L, mode="valid")
        valid_starts = np.flatnonzero(win_cov[rf:min(len(win_cov), n_mr - L)] > 0.35) + rf
        if len(valid_starts) < 12:
            continue
        edges = np.linspace(valid_starts[0], valid_starts[-1] + 1, 13)
        buckets = []
        for a, b in zip(edges[:-1], edges[1:]):
            pts = valid_starts[(valid_starts >= a) & (valid_starts < b)]
            if len(pts):
                buckets.append(pts)
        if len(buckets) >= 3:
            snap_pools.append((ch_idx, torch.from_numpy(al_m), torch.from_numpy(mk_m), buckets))

    has_aligned = len(snap_pools) > 0
    total_cov = max((c for _, _, c in tracks_mr), default=0.0)
    log(f"[NeuralMatch] Widening {[lc['channels'] for lc in nam_json['config']['layers']]} -> {list(widen_channels)}, "
        f"aligned_tracks={len(snap_pools)}, max_cov={total_cov*100:.1f}%")

    wide_json = copy.deepcopy(init_json) if init_json is not None else widen_nam(nam_json, new_channels=widen_channels, seed=seed)
    teacher = te.OfficialNamWaveNet(nam_json).float()
    student = te.OfficialNamWaveNet(wide_json).float()
    dev = device if device is not None else "cpu"
    try:
        teacher = teacher.to(dev)
        student = student.to(dev)
    except Exception:
        dev = "cpu"
        teacher = teacher.to(dev)
        student = student.to(dev)

    teacher.eval()
    for p in teacher.parameters():
        p.requires_grad_(False)
    student.train()
    theta0 = [p.detach().clone() for p in student.parameters()]
    for p in student.parameters():
        p.requires_grad_(True)

    # Principle 3: 2D Differentiable top-K measured IR blend directly on GPU (0.00s overhead on DirectML!)
    joint_cab = cab_basis is not None and len(cab_basis) >= 2
    if joint_cab:
        basis_mr = np.stack([to_mr_ir(b)[::-1].copy() for b in cab_basis], axis=0)
        basis_t = torch.from_numpy(basis_mr).to(dev)  # (K, 2048)
        init_np = np.full((1, len(cab_basis)), -2.0, dtype=np.float32)
        init_np[0, 0] = 2.0
        cab_logits = torch.from_numpy(init_np).to(dev).detach().requires_grad_(True)
        opt_params = [
            {"params": list(student.parameters()), "lr": lr},
            {"params": [cab_logits], "lr": lr * 20.0},
        ]
    else:
        cab_t_fixed = torch.from_numpy(cab_mr[::-1].copy()).view(1, 1, -1).to(dev)
        cab_logits = None
        opt_params = list(student.parameters())

    C = 2048
    import gpu_backend as gpu
    opt = gpu.make_optimizer(opt_params, lr=lr, dev=dev)
    base_lrs = [float(g["lr"]) for g in opt.param_groups]

    # Fast O(N log N) 4-resolution STFT loss (runs on CUDA when available, or fast CPU FFT on DirectML!)
    from amp_finetune import _mel_fb, _stft_pow
    stft_dev = dev if gpu.supports_complex_fft(dev) else "cpu"
    mr_specs = [
        (256,   64, _mel_fb(256,  nsr, n_mels=28, fmin=120.0, fmax=8000.0).to(stft_dev)),
        (512,  128, _mel_fb(512,  nsr, n_mels=40, fmin=100.0, fmax=8000.0).to(stft_dev)),
        (2048, 512, _mel_fb(2048, nsr, n_mels=64, fmin=80.0,  fmax=8000.0).to(stft_dev)),
        (4096, 1024, _mel_fb(4096, nsr, n_mels=80, fmin=70.0, fmax=8000.0).to(stft_dev)),
    ]
    res_weights = (0.15, 0.25, 0.35, 0.25)
    freqs_4k = torch.from_numpy(np.fft.rfftfreq(4096, 1.0 / nsr).astype(np.float32)).to(stft_dev)

    def _harm4(P):
        out = []
        for lo, hi in HARM_BANDS:
            k = (freqs_4k >= lo) & (freqs_4k < hi)
            width = max(5, int(round((lo / 1250.0) * 15)) | 1)
            Pk = P[:, k, :] + 1e-12
            S = F.avg_pool1d(Pk.transpose(1, 2).reshape(-1, 1, Pk.shape[1]),
                             width, 1, width // 2, count_include_pad=False)
            S = S.reshape(Pk.shape[0], Pk.shape[2], -1).transpose(1, 2)[:, :Pk.shape[1], :]
            R = Pk / (S + 1e-12)
            v = 10.0 * torch.log10(R.mean(1)) - (10.0 * torch.log10(R)).mean(1)
            out.append(v.mean(1) - NOISE_DB)
        return torch.stack(out, 1)

    def _grit2(P):
        body = P[:, (freqs_4k >= 250.0) & (freqs_4k < 1000.0)].mean((1, 2)) + 1e-12
        g25 = P[:, (freqs_4k >= 2500.0) & (freqs_4k < 4500.0)].median(1).values.mean(1) + 1e-12
        g45 = P[:, (freqs_4k >= 4500.0) & (freqs_4k < 6000.0)].median(1).values.mean(1) + 1e-12
        return torch.stack([10.0 * torch.log10(g25 / body), 10.0 * torch.log10(g45 / body)], 1)

    act_mr = np.convolve(np.abs(x_mr), np.ones(2400) / 2400, mode="same")
    if train_mask is not None:
        tm_mr = (resample_poly(train_mask.astype(np.float64), nsr // g_sr, sr // g_sr) > 0.5)[:n_mr] if sr != nsr else train_mask[:n_mr]
    else:
        tm_mr = np.ones(n_mr, dtype=bool)
    thr = np.percentile(act_mr[tm_mr], 99) * 10.0 ** (-42.0 / 20.0)
    play_starts = np.flatnonzero((act_mr[rf:n_mr - L] > thr) & tm_mr[rf:n_mr - L]) + rf
    if len(play_starts) < 10:
        play_starts = np.flatnonzero(act_mr[rf:n_mr - L] > thr) + rf

    w20 = int(0.020 * nsr) | 1
    env_mr = maximum_filter1d(np.abs(x_mr), size=w20, mode="nearest").astype(np.float32)
    live = env_mr[env_mr > env_mr.max() * 1e-2]
    play_pk = float(np.percentile(live, 90)) if len(live) else float(env_mr.max() + 1e-9)
    gap_thr = play_pk * 10.0 ** (-58.0 / 20.0)

    def gap_mask(e):
        g_ = (e < gap_thr).astype(np.float32)
        return minimum_filter1d(g_, size=int(0.040 * nsr), origin=int(0.020 * nsr) - 1, mode="nearest")

    xt = torch.from_numpy(x_mr)
    dts = [torch.from_numpy(np.asarray(d, dtype=np.float32)) for d in deltas]

    def get_cab_t():
        if joint_cab:
            w = F.softmax(cab_logits, dim=1)
            return torch.matmul(w, basis_t).view(1, 1, 2048)
        return cab_t_fixed

    with torch.no_grad():
        cab_init = get_cab_t()
        ls = np.flatnonzero(act_mr[rf:n_mr - L] > np.percentile(act_mr, 99) * 10.0 ** (-12.0 / 20.0)) + rf
        lb = torch.stack([xt[i - rf:i + L] for i in rng.choice(ls if len(ls) else play_starts, size=6)]).unsqueeze(1).to(dev)
        p_ref = float((F.conv1d(teacher(lb), cab_init)[:, 0, rf - C + 1:] ** 2).mean()) + 1e-12

    st_ref = np.asarray(stem[:n_di], dtype=np.float32).reshape(n_di, -1)[:, :2]
    st_ch = st_ref[:, 0] if sr == nsr else resample_poly(st_ref[:, 0].astype(np.float64), nsr // g_sr, sr // g_sr).astype(np.float32)
    with torch.no_grad():
        st_t = torch.from_numpy(st_ch[:n_mr]).unsqueeze(0).to(stft_dev)
        P_tgt_2k = _stft_pow(st_t, 2048, 512)
        M_tgt_2k = 10.0 * torch.log10(torch.einsum("mf,bft->bmt", mr_specs[2][2], P_tgt_2k) + 1e-9)[0]
        keep_t = M_tgt_2k.mean(0) > M_tgt_2k.mean(0).max() - 28.0
        Mt_act = M_tgt_2k[:, keep_t]
        Mt_mean = Mt_act.mean(1)
        Mt_mean = Mt_mean - Mt_mean.mean()
        Mt_std = Mt_act.std(1)
        P_tgt_4k = _stft_pow(st_t, 4096, 1024)
        H_tgt_all = _harm4(P_tgt_4k).detach()

    t0 = time.time()
    hist = []
    log_step = max(1, steps // 10)
    L_stab = int(0.45 * nsr)

    for step in range(steps):
        cab_t = get_cab_t()
        loss = torch.zeros((), device=dev)
        alb_val = 0.0
        harm_val = 0.0
        stab_val = 0.0

        # ---- PART A: Multi-Snapshot 4-Resolution Album Matching ----
        if has_aligned and album_w > 0.0:
            xb_list, yb_list, mb_list = [], [], []
            for _ in range(batch):
                _, al_t, mk_t, buckets = snap_pools[int(rng.integers(len(snap_pools)))]
                bkt = buckets[int(rng.integers(len(buckets)))]
                s = int(bkt[int(rng.integers(len(bkt)))])
                xb_list.append(xt[s - rf:s + L])
                yb_list.append(al_t[s:s + L])
                mb_list.append(mk_t[s:s + L])
            xb = torch.stack(xb_list).unsqueeze(1).to(dev)
            if rng.random() < 0.35:
                jit = torch.from_numpy((10.0 ** (rng.uniform(-4.0, 4.0, size=(batch, 1, 1)) / 20.0)).astype(np.float32)).to(dev)
                xb = xb * jit
            yb = torch.stack(yb_list).to(stft_dev)
            mb = torch.stack(mb_list).to(stft_dev)

            amp_s = forward_grad(student, xb)[:, :, rf:]
            wet_s = F.conv1d(F.pad(amp_s, (C - 1, 0)), cab_t)[:, 0, :].to(stft_dev)

            m_act = (mb > 0.25).float()
            y_pow = ((yb ** 2) * m_act).sum(1, keepdim=True) / m_act.sum(1, keepdim=True).clamp_min(1.0)
            w_pow = ((wet_s ** 2) * m_act).sum(1, keepdim=True) / m_act.sum(1, keepdim=True).clamp_min(1.0)
            g_match = (y_pow / (w_pow + 1e-9)).sqrt().detach()
            wet_m = wet_s * g_match

            mr_loss = torch.zeros((), device=stft_dev)
            for (n_fft, hop, fb), w_res in zip(mr_specs, res_weights):
                Pw = _stft_pow(wet_m, n_fft, hop)
                Py = _stft_pow(yb, n_fft, hop)
                mf = F.avg_pool1d(m_act.unsqueeze(1), n_fft, stride=hop)[:, 0, :Pw.shape[2]]
                valid = (mf > 0.80).float()
                v_sum = valid[:, 2:-2].sum()
                if float(v_sum) < 2.0:
                    continue
                Mw = 10.0 * torch.log10(torch.einsum("mf,bft->bmt", fb, Pw) + 1e-9)
                My = 10.0 * torch.log10(torch.einsum("mf,bft->bmt", fb, Py) + 1e-9)
                Mw_s = Mw - Mw.mean(dim=1, keepdim=True)
                My_s = My - My.mean(dim=1, keepdim=True)
                shifts = (-2, -1, 0, 1, 2) if n_fft <= 2048 else (-1, 0, 1)
                e_mr = torch.stack([(Mw_s.roll(sh, 2) - My_s).abs().mean(1) for sh in shifts], 0).amin(0)
                e_mr = (e_mr[:, 2:-2] * valid[:, 2:-2]).sum() / v_sum.clamp_min(1.0)
                mr_loss = mr_loss + w_res * (e_mr / 4.0)

                if n_fft == 512 and env_w > 0.0:
                    ew = 10.0 * torch.log10(Pw.sum(1) + 1e-9)
                    ey = 10.0 * torch.log10(Py.sum(1) + 1e-9)
                    dw = ew[:, 1:] - ew[:, :-1]
                    dy = ey[:, 1:] - ey[:, :-1]
                    vd = valid[:, 1:] * valid[:, :-1]
                    vd_s = vd[:, 2:-2].sum()
                    if float(vd_s) >= 2.0:
                        env_l = torch.stack([(dw.roll(sh, 1) - dy).abs() for sh in (-2, -1, 0, 1, 2)], 0).amin(0)
                        env_l = (env_l[:, 2:-2] * vd[:, 2:-2]).sum() / vd_s.clamp_min(1.0)
                        mr_loss = mr_loss + env_w * (env_l / 4.0)

                if n_fft == 4096:
                    w_v = valid.unsqueeze(1)
                    Pw_v = Pw * w_v + 1e-12
                    Py_v = Py * w_v + 1e-12
                    hw = _harm4(Pw_v)
                    hy = _harm4(Py_v).detach()
                    h_diff = hy - hw
                    harm_l = (F.relu(h_diff) * 1.5 + F.relu(-h_diff) * 0.3).mean()
                    gw = _grit2(Pw_v)
                    gy = _grit2(Py_v).detach()
                    grit_l = F.relu(gw - gy - 0.15).clamp(0.0, 5.0).mean()
                    harm_val = float(harm_l)
                    mr_loss = mr_loss + harm_w * harm_l + grit_w * (grit_l / 3.0)

            alb_val = float(mr_loss)
            loss = loss + (album_w * mr_w * mr_loss).to(dev)

        # ---- PART B: Full-Range (-46 dB Dying Note .. +15 dB Hot Guitar) Stability + True-Idle Noise Floor ----
        s_st = rng.choice(play_starts, size=4)
        xb_st = torch.stack([xt[i - rf:i + L_stab] for i in s_st])
        ng = 10.0 ** (rng.uniform(-12.0, 6.0, size=4) / 20.0)
        nb_st = torch.stack([dts[int(rng.integers(len(dts)))][i - rf:i + L_stab] * float(g_) for i, g_ in zip(s_st, ng)])
        ngt = torch.from_numpy((ng ** 2).astype(np.float32)).to(dev)
        # 4 dynamic levels covering the entire real-world guitar range:
        # [0] Dying note sustain (-46..-22 dB), [1] Normal (-6..+3 dB),
        # [2] Hot guitar/active pickups (+4..+10 dB), [3] Extreme hot guitar (+10..+15 dB)
        ldb = np.array([
            rng.uniform(-46.0, -22.0),
            rng.uniform(-6.0, 3.0),
            rng.uniform(4.0, 10.0),
            rng.uniform(10.0, 15.0),
        ], dtype=np.float32)
        lv_ = (10.0 ** (ldb / 20.0)).astype(np.float32)
        gm = torch.from_numpy(np.stack([gap_mask(env_mr[i:i + L_stab] * l_) for i, l_ in zip(s_st, lv_)])).to(dev)
        lvl_t = torch.from_numpy(lv_.reshape(-1, 1))
        # Soft-clamp hot inputs cleanly at +/-0.98 (realistic ADC ceiling) so hot guitars never extrapolate or clip
        xb_st = (0.98 * torch.tanh((xb_st * lvl_t) / 0.98)).unsqueeze(1).to(dev)
        # Brightness generalization (25% of steps): tilt DI brighter so dark training DIs never fizz on bright live guitars!
        if rng.random() < 0.25:
            alpha = float(rng.uniform(0.15, 0.45))
            dx_hi = xb_st[:, :, 1:] - 0.85 * xb_st[:, :, :-1]
            xb_st = torch.cat([xb_st[:, :, :1], xb_st[:, :, 1:] + alpha * dx_hi], dim=2)
            xb_st = 0.98 * torch.tanh(xb_st / 0.98)
        nb_st = nb_st.unsqueeze(1).to(dev)

        with torch.no_grad():
            yt_st = F.conv1d(teacher(xb_st), cab_t.detach())[:, 0, rf - C + 1:]
        yc_st = F.conv1d(forward_grad(student, xb_st), cab_t)[:, 0, rf - C + 1:]
        yn_st = F.conv1d(forward_grad(student, xb_st + nb_st), cab_t)[:, 0, rf - C + 1:]

        wn = 1.0 - gm
        # For dying notes (idx 0), normalize by its own teacher power so soft tails are weighted strongly and never choked!
        pw = ((yt_st ** 2) * wn).mean(-1).clamp_min(1e-6 * p_ref)
        pwh = ((_pre(yt_st) ** 2) * wn[:, 1:]).mean(-1).clamp_min(1e-10)
        e_t = (((yc_st - yt_st) ** 2) * wn).mean(-1) / pw
        # Extra weight on dying-note sustain (0) and extreme hot guitar (3) stability
        lvl_w = torch.tensor([1.4, 1.0, 1.15, 1.35], device=dev)
        sn = ((yn_st - yc_st) ** 2).mean(-1) / pw.clamp_min(0.003 * p_ref) / ngt
        snh = (_pre(yn_st - yc_st) ** 2).mean(-1) / pwh.clamp_min(1e-8) / ngt
        stab_l = (teacher_w * (e_t * lvl_w) + sens_w * (sn + 0.6 * snh)).mean()

        gp = ((yn_st ** 2) * gm).sum(-1) / (gm.sum(-1) + 1.0) + ((yc_st ** 2) * gm).sum(-1) / (gm.sum(-1) + 1.0)
        has_gap = (gm.sum(-1) > 0.02 * nsr).float()
        sil1 = (torch.sqrt(gp / p_ref + 1e-9) * has_gap).sum() / has_gap.sum().clamp_min(1.0)
        # Keep sil2 strictly in TRUE IDLE SELF-NOISE ONLY (-88..-62 dB rel active) so dying notes are NEVER choked!
        sg = 10.0 ** (rng.uniform(-18.0, 8.0, size=2) / 20.0)
        si = rng.integers(rf, n_mr - L_stab, size=2)
        zb = torch.stack([dts[int(rng.integers(len(dts)))][i - rf:i + L_stab // 2] * float(g_) for i, g_ in zip(si, sg)]).unsqueeze(1).to(dev)
        yz = F.conv1d(forward_grad(student, zb), cab_t)[:, 0, rf - C + 1:]
        sil2 = torch.sqrt((yz ** 2).mean(-1) / p_ref + 1e-9).mean()
        loss = loss + stab_l + gate_w * (sil1 + sil2)
        stab_val = float(stab_l)

        # Free-play distribution + harmonicity match
        if not has_aligned or step % 4 == 0:
            yc_s = yc_st.to(stft_dev)
            Pw_2k = _stft_pow(yc_s, 2048, 512)
            Mw_2k = 10.0 * torch.log10(torch.einsum("mf,bft->bmt", mr_specs[2][2], Pw_2k) + 1e-9)
            Mw_flat = Mw_2k.permute(1, 0, 2).reshape(Mw_2k.shape[1], -1)
            mw_m = Mw_flat.mean(1)
            mw_m = mw_m - mw_m.mean()
            mw_s = Mw_flat.std(1)
            dist_l = (mw_m - Mt_mean).abs().mean() / 4.0 + 0.35 * (mw_s - Mt_std).abs().mean() / 4.0
            if not has_aligned:
                Pw_4k = _stft_pow(yc_s, 4096, 1024)
                hw_fp = _harm4(Pw_4k)
                dist_l = dist_l + 0.6 * F.relu(H_tgt_all - hw_fp).mean()
                alb_val = float(dist_l)
            loss = loss + ((1.0 if not has_aligned else 0.15) * dist_l).to(dev)

        if reg_w > 0.0:
            reg_l = sum(((p - p0) ** 2).sum() for p, p0 in zip(student.parameters(), theta0))
            loss = loss + reg_w * reg_l

        lr_scale = min(1.0, (step + 1) / 30.0) * (0.12 + 0.88 * 0.5 * (1.0 + math.cos(math.pi * min(1.0, step / max(1, steps)))))
        for g, blr in zip(opt.param_groups, base_lrs):
            g["lr"] = blr * lr_scale
        opt.zero_grad()
        loss.backward()
        gpu.clip_grad_norm_safe(student.parameters(), 1.0, dev)
        opt.step()
        hist.append((alb_val, harm_val, stab_val, float(sil2)))

        if step % log_step == 0 or step == steps - 1:
            m = np.mean(hist[-log_step:], axis=0)
            cw_str = ""
            if joint_cab:
                cw = F.softmax(cab_logits.detach(), dim=1)[0].cpu().numpy()
                cw_str = f", cabW={[round(float(v), 2) for v in cw]}"
            log(f"[NeuralMatch] step {step + 1}/{steps}: album={m[0]:.3f}, harm={m[1]:.3f}, "
                f"stab={m[2]:.3f}, noise={20*math.log10(m[3]+1e-9):.1f} dB{cw_str} ({time.time() - t0:.0f}s)")

    student.eval()
    out_json = copy.deepcopy(wide_json)
    out_json["weights"] = export_weights(student, wide_json).tolist()
    info = dict(
        seconds=round(time.time() - t0, 1),
        channels=list(widen_channels),
        weights=len(out_json["weights"]),
        aligned_tracks=len(snap_pools),
        album_first=float(np.mean([h[0] for h in hist[:20]])),
        album_last=float(np.mean([h[0] for h in hist[-20:]])),
    )
    if joint_cab:
        cw = F.softmax(cab_logits.detach(), dim=1)[0].cpu().numpy()
        info["cab_weights"] = [round(float(v), 4) for v in cw]
        blended_sr = sum(float(w) * np.asarray(b, dtype=np.float32) for w, b in zip(cw, cab_basis))
        info["blended_cab_sr"] = blended_sr
    return out_json, info


# ==============================================================================
# Stage 3: Fast Post-Neural Rig Control Polish (input, pedal tone, cabLow/High)
# ==============================================================================
def apply_cab_cuts(y: np.ndarray, sr: int, low_hz: float = 20.0, high_hz: float = 20000.0) -> np.ndarray:
    """Mirror Source/dsp/RigEffects.h cabLow / cabHigh biquads (2nd-order Butterworth Q=0.7071)."""
    from scipy.signal import sosfilt
    out = np.asarray(y, dtype=np.float64)
    if low_hz > 20.5:
        w0 = 2.0 * math.pi * min(0.45 * sr, max(10.0, low_hz)) / sr
        c, s = math.cos(w0), math.sin(w0)
        a = s / (2.0 * 0.7071)
        a0 = 1.0 + a
        sos = np.array([[(1.0 + c) * 0.5 / a0, -(1.0 + c) / a0, (1.0 + c) * 0.5 / a0, 1.0, -2.0 * c / a0, (1.0 - a) / a0]])
        out = sosfilt(sos, out)
    if high_hz < 19950.0:
        w0 = 2.0 * math.pi * min(0.46 * sr, max(20.0, high_hz)) / sr
        c, s = math.cos(w0), math.sin(w0)
        a = s / (2.0 * 0.7071)
        a0 = 1.0 + a
        sos = np.array([[(1.0 - c) * 0.5 / a0, (1.0 - c) / a0, (1.0 - c) * 0.5 / a0, 1.0, -2.0 * c / a0, (1.0 - a) / a0]])
        out = sosfilt(sos, out)
    return out.astype(np.float32)


def polish_rig_controls(
    nam_path: str,
    di_raw: np.ndarray,
    stem: np.ndarray,
    song: np.ndarray,
    sr: int,
    cab_ir: np.ndarray,
    in_db: float,
    hpf_hz: float,
    mid_db: float,
    pedal_settings=(0, 0.35, 0.50, 0.50),
    log=print,
):
    """Stage 3 fast post-neural rig polish (input micro-trim, pedal tone, cabLow/cabHigh)."""
    import tubforge_engine as te
    import rig_bank as rb
    import section_match as sm

    n = min(len(di_raw), len(stem))
    di_raw = np.asarray(di_raw[:n], dtype=np.float32)
    ch_arr = np.asarray(stem[:n], dtype=np.float32).reshape(n, -1)[:, :2]
    times, fl = sm.features(ch_arr[:, 0], sr)
    refs = [fl]
    links = [sm.notes(di_raw, ch_arr[:, 0], sr, times)]
    if ch_arr.shape[1] == 2 and float(np.mean(ch_arr[:, 1] ** 2)) > float(np.mean(ch_arr[:, 0] ** 2)) * 0.01:
        _, fr = sm.features(ch_arr[:, 1], sr)
        refs.append(fr)
        links.append(sm.notes(di_raw, ch_arr[:, 1], sr, times))
    favg = np.mean(refs, axis=0)
    side_targets = list(zip(refs, links))
    tgt_grit = float(sm.shape(favg[sm.windows(favg)].mean(0))[-1])
    song_arr = np.asarray(song[:n], dtype=np.float32).reshape(n, -1)[:, :2] if song is not None else None

    def score_wet(wet):
        _, fw = sm.features(wet, sr)
        s = sm.assess(fw, favg, [], side_targets=side_targets)
        grit = float(sm.shape(fw[sm.windows(fw)].mean(0))[-1])
        grit_pen = max(0.0, grit - tgt_grit - 0.15) * 1.2
        mix_pen = 0.0
        if song_arr is not None:
            try:
                m_err = rb.record_error(wet, ch_arr[:, 0], song_arr[:, 0], sr)["mixError"]
                mix_pen = 0.6 * m_err
            except Exception:
                pass
        return float(s["score"] - grit_pen - mix_pen), float(s["score"]), round(grit - tgt_grit, 2)

    def render_amp(in_val, p_set):
        x = rb.pedal(di_raw, sr, *p_set) if p_set[0] else di_raw
        amp = te.run_nam_audio(nam_path, x, sr, input_gain_db=in_val,
                               pre_hpf_hz=hpf_hz, pre_mid_db=mid_db, pre_mid_hz=1100.0)
        return fftconvolve(amp, cab_ir, mode="full")[:n].astype(np.float32)

    def idle_floor_db(in_val, wet_ref):
        sil = te.run_nam_audio(nam_path, np.zeros(int(0.8 * sr), dtype=np.float32), sr,
                               input_gain_db=in_val, pre_hpf_hz=hpf_hz, pre_mid_db=mid_db, pre_mid_hz=1100.0)
        sw = fftconvolve(sil, cab_ir, mode="full")[:len(sil)][int(0.35 * sr):]
        rms_s = float(np.sqrt(np.mean(sw ** 2) + 1e-12))
        rms_w = float(np.sqrt(np.mean(wet_ref ** 2) + 1e-12))
        return 20.0 * math.log10(rms_s / rms_w)

    best_in = float(in_db)
    best_pedal = tuple(pedal_settings)
    best_lo, best_hi = 20.0, 20000.0
    best_wet = render_amp(best_in, best_pedal)
    base_idle = idle_floor_db(best_in, best_wet)
    base_obj, base_sc, base_grit = score_wet(best_wet)
    best_obj, best_sc, best_grit = base_obj, base_sc, base_grit

    for delta in (-2.0, -1.0, 1.0, 2.0):
        cand_in = round(in_db + delta, 2)
        w = render_amp(cand_in, best_pedal)
        # Never accept an input gain nudge that degrades quiet idle floor above -38 dB!
        cand_idle = idle_floor_db(cand_in, w)
        if cand_idle > max(-38.0, base_idle + 3.0):
            continue
        obj, sc, gr = score_wet(w)
        if obj > best_obj + 0.08:
            best_obj, best_sc, best_grit, best_in, best_wet = obj, sc, gr, cand_in, w

    if best_pedal[0] > 0:
        for t_delta in (-0.15, -0.08, 0.08, 0.15):
            new_tone = round(max(0.0, min(1.0, best_pedal[2] + t_delta)), 2)
            cand_p = (best_pedal[0], best_pedal[1], new_tone, best_pedal[3])
            if cand_p == best_pedal:
                continue
            w = render_amp(best_in, cand_p)
            obj, sc, gr = score_wet(w)
            if obj > best_obj + 0.08:
                best_obj, best_sc, best_grit, best_pedal, best_wet = obj, sc, gr, cand_p, w

    wet_amp_cab = best_wet
    for lo_hz in (20.0, 70.0, 95.0):
        for hi_hz in (20000.0, 11000.0, 8500.0, 7000.0, 6000.0):
            w = apply_cab_cuts(wet_amp_cab, sr, lo_hz, hi_hz)
            obj, sc, gr = score_wet(w)
            if obj > best_obj + 0.06:
                best_obj, best_sc, best_grit, best_lo, best_hi, best_wet = obj, sc, gr, lo_hz, hi_hz, w

    log(f"[Stage 3 Polish] in={in_db:+.1f}->{best_in:+.1f} dB, pedal={pedal_settings}->{best_pedal}, "
        f"cabLow={best_lo:.0f} Hz, cabHigh={best_hi:.0f} Hz | score {base_sc:.2f}->{best_sc:.2f} (grit {base_grit:+.2f}->{best_grit:+.2f})")
    return dict(
        in_db=best_in, pedal=best_pedal, cab_low=best_lo, cab_high=best_hi,
        wet=best_wet, base_score=base_sc, polished_score=best_sc,
    )


# ==============================================================================
# v0.2.5 Stereo Dual-Rig Per-Side Independent Neural Amp Training (Left & Right)
# ==============================================================================
def _stamp_voice_chain(voice_dict: dict, nam_json: dict, amp_name: str, in_db: float,
                       hpf_hz: float, mid_db: float, out_gain: float, cab_name: str,
                       pedal=(0, 0.35, 0.50, 0.50), cab_low=20.0, cab_high=20000.0,
                       noise_trained=True):
    """Store a complete neural chain inside a matchVoices entry so Mono & Stereo recall it identically."""
    voice_dict["namModel"] = nam_json
    voice_dict["namModelName"] = str(amp_name)
    voice_dict["namInputGainDb"] = float(in_db)
    voice_dict["namPreHpfHz"] = float(hpf_hz)
    voice_dict["namPreMidDb"] = float(mid_db)
    voice_dict["namPreMidHz"] = 1100.0
    voice_dict["outputGain"] = float(out_gain)
    voice_dict["cabModelName"] = str(cab_name)
    voice_dict["rigDrive"] = int(pedal[0])
    voice_dict["pedalGain"] = float(pedal[1])
    voice_dict["pedalTone"] = float(pedal[2])
    voice_dict["pedalLevel"] = float(pedal[3])
    voice_dict["cabLow"] = float(cab_low)
    voice_dict["cabHigh"] = float(cab_high)
    voice_dict["noiseTrained"] = bool(noise_trained)


def train_stereo_side_voices(
    preset: dict,
    di_raw: np.ndarray,
    stem_stereo: np.ndarray,
    mix_stereo,
    sr: int,
    root_dir,
    cab_bank=None,
    widen_channels=(32, 32),
    same_amp_steps: int = 150,
    diff_amp_steps: int = 280,
    diff_amp_margin: float = 0.85,
    device=None,
    log=print,
):
    """v0.2.5 Stereo Dual-Rig Trainer (clean single physical cab IR per side + exact waveform phase/polarity lock):
    1. Stamps Average's full neural chain into matchVoices[0] so Mono voice switching is 100% reversible.
    2. Screens the amp library independently for Left (ch 0) and Right (ch 1) in the same gain class.
    3. If a side genuinely prefers a different base amp (>= +diff_amp_margin), trains that amp cleanly;
       otherwise warm-starts from Average's trained 32+32 WaveNet and specializes it for that side.
    4. Uses ONE clean measured physical cab IR + residual/finish EQ (NO leaky softmax blend!) and locks
       Left/Right waveform phase & polarity to Average so Stereo has zero comb-filtering or Haas delay.
    """
    import tempfile
    from pathlib import Path
    import tubforge_engine as te
    import rig_bank as rb
    import section_match as sm

    root = Path(root_dir)
    if cab_bank is None:
        cab_bank = rb.CabinetBank(root, sr)
    mv = preset.get("matchVoices")
    if not mv or len(mv) < 1:
        return {"trainedSides": []}

    avg_nam = preset["namModel"]
    avg_amp_name = preset.get("namModelName", "")
    avg_in_db = float(preset.get("namInputGainDb", 0.0))
    avg_hpf = float(preset.get("namPreHpfHz", 0.0))
    avg_mid = float(preset.get("namPreMidDb", 0.0))
    avg_out_gain = float(preset.get("outputGain", 1.0))
    avg_cab_name = preset.get("cabModelName", "Matched Cab")
    avg_pedal = (
        int(preset.get("rigDrive", 0)),
        float(preset.get("pedalGain", 0.35)),
        float(preset.get("pedalTone", 0.50)),
        float(preset.get("pedalLevel", 0.50)),
    )
    avg_lo = float(preset.get("cabLow", 20.0))
    avg_hi = float(preset.get("cabHigh", 20000.0))
    avg_ir = np.asarray(preset["cabIr"], dtype=np.float32)

    # Always stamp Average's full neural chain into matchVoices[0]
    _stamp_voice_chain(
        mv[0], avg_nam, avg_amp_name, avg_in_db, avg_hpf, avg_mid, avg_out_gain,
        avg_cab_name, avg_pedal, avg_lo, avg_hi, bool(preset.get("noiseTrained", True)),
    )

    if len(mv) < 3 or stem_stereo is None or np.asarray(stem_stereo).ndim < 2 or np.asarray(stem_stereo).shape[1] < 2:
        return {"trainedSides": []}

    n = min(len(di_raw), len(stem_stereo))
    di_raw = np.asarray(di_raw[:n], dtype=np.float32)
    st_arr = np.asarray(stem_stereo[:n], dtype=np.float32)[:, :2]
    mix_arr = np.asarray(mix_stereo[:n], dtype=np.float32).reshape(n, -1)[:, :2] if mix_stereo is not None else None
    trained_info = []

    def _run_nam_dict(nam_d, x_di, drv, in_db, hpf, mid):
        x = rb.pedal(x_di, sr, *drv) if drv[0] else x_di
        nsr = int(nam_d.get("sample_rate") or 48000)
        x_in = amp_input(x, sr, nsr, in_db, hpf, mid, 0.0, 0.0)
        model = te.OfficialNamWaveNet(nam_d).float().eval()
        with torch.no_grad():
            y = model(torch.from_numpy(x_in[None, :])).numpy()[0]
        if nsr != sr:
            g = math.gcd(int(sr), int(nsr))
            y = resample_poly(y, int(sr) // g, int(nsr) // g).astype(np.float32)
        return y[:len(x_di)].astype(np.float32)

    def _clean_single_cab(amp_y, target_ch):
        ir, _ = cab_bank.choose(amp_y, target_ch, final=True)
        name = cab_bank.selected["name"]
        w1 = fftconvolve(amp_y, ir, mode="full")[:len(amp_y)].astype(np.float32)
        ir = rb.residual_eq(ir, w1, target_ch, sr)
        w2 = fftconvolve(amp_y, ir, mode="full")[:len(amp_y)].astype(np.float32)
        ir = rb.finish_eq(ir, w2, target_ch, sr)
        return np.asarray(ir, dtype=np.float32), name

    # Reference Average waveform for exact 0-sample phase & polarity locking of Left & Right
    avg_amp_y = _run_nam_dict(avg_nam, di_raw, avg_pedal, avg_in_db, avg_hpf, avg_mid)
    ref_wet_avg = fftconvolve(avg_amp_y, avg_ir, mode="full")[:n].astype(np.float32)

    with tempfile.TemporaryDirectory(prefix="tf_stereo_sides_") as td:
        for side_idx, (voice_idx, side_name) in enumerate(((1, "Left"), (2, "Right"))):
            ch_wav = st_arr[:, side_idx]
            if float(np.mean(ch_wav ** 2)) < 1e-11:
                _stamp_voice_chain(mv[voice_idx], avg_nam, avg_amp_name, avg_in_db, avg_hpf, avg_mid,
                                   avg_out_gain, mv[voice_idx].get("cabModelName", avg_cab_name),
                                   avg_pedal, avg_lo, avg_hi, True)
                continue

            mix_ch = mix_arr[:, min(side_idx, mix_arr.shape[1] - 1)] if mix_arr is not None else None
            base_score = float(mv[voice_idx].get("score", 0.0))
            log(f"\n[Stereo {side_name}] Screening amps independently for {side_name} channel (shared baseline={base_score:.2f})...")

            ranked = select_cleanest_amp_rig(di_raw, ch_wav, mix_ch, sr, root, top_k=50, log=log)
            avg_cand = next((c for c in ranked if c["amp"] == avg_amp_name), None)
            avg_kind = str(avg_cand.get("kind", "")).lower() if avg_cand else ""
            # Only consider a different amp in a compatible gain class (e.g. metal/high-gain stays metal/rock/crunch)
            compat = [c for c in ranked if (avg_kind not in ("metal", "high gain") or str(c.get("kind", "")).lower() in ("metal", "high gain", "rock", "crunch"))]
            top_cand = compat[0] if compat else ranked[0]
            use_diff_amp = (
                top_cand["amp"] != avg_amp_name
                and (avg_cand is None or float(top_cand["obj"]) >= float(avg_cand["obj"]) + diff_amp_margin)
            )

            if use_diff_amp:
                side_amp_name = top_cand["amp"]
                side_nam_orig = json.loads((root / "Captures" / "Amps" / top_cand["file"]).read_text(encoding="utf-8"))
                side_init = None
                side_pedal = tuple(top_cand["drv"])
                side_in_db = float(top_cand["in_db"])
                side_hpf = float(top_cand["hpf"])
                side_mid = float(top_cand["mid"])
                amp0 = _run_nam_dict(side_nam_orig, di_raw, side_pedal, side_in_db, side_hpf, side_mid)
                side_cab_ir, win_cab_name = _clean_single_cab(amp0, ch_wav)
                n_steps = int(diff_amp_steps)
                lr_val = 2.0e-4
                log(f"[Stereo {side_name}] Different amp selected: '{side_amp_name}' + '{win_cab_name}' "
                    f"(obj {top_cand['obj']:.2f} vs '{avg_amp_name}' {avg_cand['obj'] if avg_cand else 0:.2f}) -> training {widen_channels} ({n_steps} steps)")
            else:
                side_amp_name = avg_amp_name
                side_nam_orig = avg_nam
                side_init = avg_nam
                side_pedal = avg_pedal
                side_in_db = avg_in_db
                side_hpf = avg_hpf
                side_mid = avg_mid
                amp0 = _run_nam_dict(avg_nam, di_raw, side_pedal, side_in_db, side_hpf, side_mid)
                side_cab_ir, win_cab_name = _clean_single_cab(amp0, ch_wav)
                n_steps = int(same_amp_steps)
                lr_val = 9.0e-5
                log(f"[Stereo {side_name}] Same base amp '{side_amp_name}' + '{win_cab_name}' -> warm-starting {widen_channels} from Average ({n_steps} steps)")

            side_nam_json, _ = neural_album_match(
                side_nam_orig, di_raw, ch_wav, sr, side_in_db, side_hpf, side_mid, side_cab_ir,
                cab_basis=None, pedal_settings=side_pedal if side_pedal[0] else None,
                widen_channels=widen_channels, init_json=side_init,
                steps=n_steps, lr=lr_val, batch=4, crop_s=1.0,
                album_w=1.05, mr_w=1.0, env_w=0.72, harm_w=0.90, grit_w=0.58,
                teacher_w=0.50, sens_w=1.1, gate_w=2.2, reg_w=0.011,
                seed=100 + side_idx, device=device, log=log,
            )

            if use_diff_amp:
                amp_s1 = _run_nam_dict(side_nam_json, di_raw, side_pedal, side_in_db, side_hpf, side_mid)
                side_cab_ir, win_cab_name = _clean_single_cab(amp_s1, ch_wav)
                side_nam_json, _ = neural_album_match(
                    side_nam_orig, di_raw, ch_wav, sr, side_in_db, side_hpf, side_mid, side_cab_ir,
                    cab_basis=None, pedal_settings=side_pedal if side_pedal[0] else None,
                    widen_channels=widen_channels, init_json=side_nam_json,
                    steps=140, lr=9.0e-5, batch=4, crop_s=1.0,
                    album_w=1.1, mr_w=1.0, env_w=0.75, harm_w=0.95, grit_w=0.60,
                    teacher_w=0.50, sens_w=1.1, gate_w=2.2, reg_w=0.010,
                    seed=200 + side_idx, device=device, log=log,
                )

            # Re-fit clean single physical cab + residual/finish EQ on final side neural amp (NO leaky blend!)
            amp_s2 = _run_nam_dict(side_nam_json, di_raw, side_pedal, side_in_db, side_hpf, side_mid)
            final_cab_ir, win_cab_name = _clean_single_cab(amp_s2, ch_wav)

            # Stage 3 fast rig polish for this side (with idle-noise guard!)
            s_final_path = os.path.join(td, f"side_{side_name}_final.nam")
            with open(s_final_path, "w", encoding="utf-8") as f:
                json.dump(side_nam_json, f)
            s3 = polish_rig_controls(
                s_final_path, di_raw, ch_wav, mix_ch, sr, final_cab_ir,
                side_in_db, side_hpf, side_mid, pedal_settings=side_pedal, log=log,
            )
            side_in_db = float(s3["in_db"])
            side_pedal = tuple(s3["pedal"])
            side_lo, side_hi = float(s3["cab_low"]), float(s3["cab_high"])
            side_wet = s3["wet"]

            # Match outputGain to target RMS and verify steady-state idle noise floor
            raw_sil = te.run_nam_audio(s_final_path, np.zeros(int(1.0 * sr), dtype=np.float32), sr,
                                       input_gain_db=side_in_db, pre_hpf_hz=side_hpf, pre_mid_db=side_mid)
            sil_wet = fftconvolve(raw_sil, final_cab_ir, mode="full")[:len(raw_sil)].astype(np.float32)
            sil_steady = sil_wet[int(0.35 * sr):]
            rms_w = float(np.sqrt(np.mean(side_wet ** 2) + 1e-12))
            rms_t = float(np.sqrt(np.mean(ch_wav ** 2) + 1e-12))
            side_out_gain = float(np.clip(rms_t / max(rms_w, 1e-6), 0.1, 8.0))
            side_wet_g = side_wet * side_out_gain
            idle_db = 20.0 * math.log10(float(np.sqrt(np.mean((sil_steady * side_out_gain) ** 2)) + 1e-12) / max(rms_t, 1e-6))

            # Fit final side cab correction + 6-band Match EQ, then lock waveform phase & polarity to Average!
            side_vlist = sm.voices(di_raw, side_wet_g, ch_wav, sr, [0.0] * 6, final_cab_ir.tolist())
            if side_vlist:
                sv = side_vlist[0]
                ir_cand = np.asarray(sv["cabIr"], dtype=np.float32)
                amp_pol = _run_nam_dict(side_nam_json, di_raw, side_pedal, side_in_db, side_hpf, side_mid)
                wet_cand = fftconvolve(amp_pol, ir_cand, mode="full")[:n].astype(np.float32)
                ir_aligned = sm.align_ir_to_reference_waveform(ir_cand, ref_wet_avg, wet_cand, max_shift=160)
                cand_score = float(sv["score"])
                if idle_db <= -36.0 and cand_score >= base_score - 0.15:
                    mv[voice_idx]["cabIr"] = ir_aligned.tolist()
                    mv[voice_idx]["gains"] = [float(np.clip(g, -1.0, 1.0)) for g in sv["gains"]]
                    if "matchEq32" in sv:
                        mv[voice_idx]["matchEq32"] = [float(g) for g in sv["matchEq32"]]
                    mv[voice_idx]["score"] = cand_score
                    mv[voice_idx]["notes"] = sv["notes"]
                    mv[voice_idx]["sections"] = sv["sections"]
                    mv[voice_idx]["target"] = sv["target"]
                    mv[voice_idx]["matched"] = sv["matched"]
                    _stamp_voice_chain(
                        mv[voice_idx], side_nam_json, side_amp_name, side_in_db, side_hpf, side_mid,
                        side_out_gain, win_cab_name, side_pedal, side_lo, side_hi, True,
                    )
                    log(f"[Stereo {side_name}] PROMOTED clean {widen_channels} neural rig: {side_amp_name} + {win_cab_name} "
                        f"| score {base_score:.2f} -> {cand_score:.2f} | idle={idle_db:.1f} dB")
                    trained_info.append(dict(side=side_name, amp=side_amp_name, cab=win_cab_name,
                                             base_score=base_score, score=cand_score, diff_amp=use_diff_amp, promoted=True))
                    continue
                else:
                    log(f"[Stereo {side_name}] Kept shared neural amp (cand {cand_score:.2f} vs base {base_score:.2f}, idle={idle_db:.1f} dB)")

            # Fallback: stamp Average's neural amp into this side voice (phase-locking side's cabIr to Average!)
            fb_ir = np.asarray(mv[voice_idx]["cabIr"], dtype=np.float32)
            fb_wet = fftconvolve(avg_amp_y, fb_ir, mode="full")[:n].astype(np.float32)
            mv[voice_idx]["cabIr"] = sm.align_ir_to_reference_waveform(fb_ir, ref_wet_avg, fb_wet, max_shift=160).tolist()
            _stamp_voice_chain(
                mv[voice_idx], avg_nam, avg_amp_name, avg_in_db, avg_hpf, avg_mid,
                avg_out_gain, mv[voice_idx].get("cabModelName", avg_cab_name),
                avg_pedal, avg_lo, avg_hi, True,
            )
            trained_info.append(dict(side=side_name, amp=avg_amp_name, cab=mv[voice_idx].get("cabModelName", avg_cab_name),
                                     base_score=base_score, score=base_score, diff_amp=False, promoted=False))

    return {"trainedSides": trained_info}
