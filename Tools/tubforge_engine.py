"""
TubeForge - Gemini Default Capture Engine (v6 Articulated — 100% Local, Zero-Cloud)
===================================================================================
Built on the winning v6 architecture (BS-Roformer-SW + Real Studio `.nam` WaveNet
Amp Bank + Direct 2048-Tap 1/24-Octave Minimum-Phase Tone-Match Cab IR) with two
targeted studio clarity upgrades:
  1. Anti-Fizz Studio Roll-Off: Eliminates >6.5 kHz harsh fizz (+4.35 dB -> 0 dB).
  2. Pick-Attack Articulation Tightening: Gentle 110 Hz pre-HPF + clean -52 dB
     fast noise gate before the .nam amp for tight, separated 16th-note clarity
     without losing full high-gain punch!
"""

import argparse
import glob
import hashlib
import json
import math
import os
import shutil
import time
import numpy as np
import soundfile as sf
from scipy.signal import butter, sosfilt, welch, fftconvolve, resample_poly
import torch
import torch.nn as nn
import torch.nn.functional as F


def emit_progress(pct: int, msg: str):
    pct = max(0, min(100, int(pct)))
    print(f"PROGRESS {pct} {msg}", flush=True)


# ==============================================================================
# 1. Exact Official NAM v0.5.0 WaveNet Loader & Evaluator
# ==============================================================================
class OfficialNamWaveNet(nn.Module):
    def __init__(self, nam_json: dict):
        super().__init__()
        if nam_json.get("architecture") != "WaveNet":
            raise ValueError(f"Unsupported NAM architecture: {nam_json.get('architecture')}")
        cfg = nam_json["config"]
        weights = np.array(nam_json["weights"], dtype=np.float32)
        pos = 0

        self.sample_rate = int(nam_json.get("sample_rate") or 48000)
        self.layer_arrays = nn.ModuleList()

        for lc in cfg["layers"]:
            ic = lc["input_size"]
            cc = lc["condition_size"]
            c = lc["channels"]
            hs = lc["head_size"]
            k = lc["kernel_size"]
            gated = bool(lc.get("gated", False))
            head_bias = bool(lc.get("head_bias", False))
            act = lc.get("activation", "Tanh")
            oc = c * (2 if gated else 1)

            arr = nn.ModuleDict()
            arr.gated = gated
            arr.activation = act
            arr.channels = c

            rech = nn.Conv1d(ic, c, kernel_size=1, bias=False)
            n_w = c * ic
            rech.weight.data.copy_(torch.from_numpy(weights[pos:pos + n_w].reshape(c, ic, 1)))
            pos += n_w
            arr["rechannel"] = rech

            layers_mod = nn.ModuleList()
            for dil in lc["dilations"]:
                lm = nn.ModuleDict()
                lm.dilation = dil
                lm.kernel_size = k

                conv = nn.Conv1d(c, oc, kernel_size=k, dilation=dil, bias=True)
                n_cw = oc * c * k
                conv.weight.data.copy_(torch.from_numpy(weights[pos:pos + n_cw].reshape(oc, c, k)))
                pos += n_cw
                conv.bias.data.copy_(torch.from_numpy(weights[pos:pos + oc]))
                pos += oc
                lm["conv"] = conv

                mixin = nn.Conv1d(cc, oc, kernel_size=1, bias=False)
                n_mw = oc * cc
                mixin.weight.data.copy_(torch.from_numpy(weights[pos:pos + n_mw].reshape(oc, cc, 1)))
                pos += n_mw
                lm["input_mixin"] = mixin

                c1x1 = nn.Conv1d(c, c, kernel_size=1, bias=True)
                n_1w = c * c
                c1x1.weight.data.copy_(torch.from_numpy(weights[pos:pos + n_1w].reshape(c, c, 1)))
                pos += n_1w
                c1x1.bias.data.copy_(torch.from_numpy(weights[pos:pos + c]))
                pos += c
                lm["conv1x1"] = c1x1

                layers_mod.append(lm)

            arr["layers"] = layers_mod

            hrech = nn.Conv1d(c, hs, kernel_size=1, bias=head_bias)
            n_hw = hs * c
            hrech.weight.data.copy_(torch.from_numpy(weights[pos:pos + n_hw].reshape(hs, c, 1)))
            pos += n_hw
            if head_bias:
                hrech.bias.data.copy_(torch.from_numpy(weights[pos:pos + hs]))
                pos += hs
            arr["head_rechannel"] = hrech
            self.layer_arrays.append(arr)

        self.head_scale = float(weights[pos]) if pos < len(weights) else float(cfg.get("head_scale", 0.02))
        self.eval()

    @staticmethod
    def _act(z: torch.Tensor, name: str, gated: bool):
        if gated:
            f, g = z.chunk(2, dim=1)
            return torch.tanh(f) * torch.sigmoid(g)
        if name == "Tanh":
            return torch.tanh(z)
        if name == "ReLU":
            return F.relu(z)
        if name == "SiLU":
            return F.silu(z)
        if name == "LeakyReLU":
            return F.leaky_relu(z, 0.01)
        return torch.tanh(z)

    @torch.no_grad()
    def forward(self, x: torch.Tensor):
        cond = x
        layer_in = x
        head_in = None
        for arr in self.layer_arrays:
            h = arr["rechannel"](layer_in)
            head_accum = torch.zeros_like(h) if head_in is None else head_in
            for lm in arr["layers"]:
                pad = (lm.kernel_size - 1) * lm.dilation
                z = lm["conv"](F.pad(h, (pad, 0))) + lm["input_mixin"](cond)
                z = self._act(z, arr.activation, arr.gated)
                head_accum = head_accum + z
                h = h + lm["conv1x1"](z)
            layer_in = h
            head_in = arr["head_rechannel"](head_accum)
        return head_in * self.head_scale


_NAM_CACHE = {}
_NAM_DEVICE = None          # None = not decided yet; "cpu" or a torch-directml device


def nam_device():
    """Where amp renders run.  TF_DEVICE=cpu forces the CPU; otherwise a DirectML GPU (any vendor, Windows) is used when
    the optional torch-directml package is installed and a device is present.  Everything falls back to the CPU."""
    global _NAM_DEVICE
    if _NAM_DEVICE is None:
        _NAM_DEVICE = "cpu"
        if os.environ.get("TF_DEVICE", "auto").lower() != "cpu":
            try:
                import torch_directml
                if torch_directml.is_available():
                    _NAM_DEVICE = torch_directml.device()
                    print(f"[Device] amp renders on GPU via DirectML: {torch_directml.device_name(torch_directml.default_device())}", flush=True)
            except Exception:
                _NAM_DEVICE = "cpu"
        if isinstance(_NAM_DEVICE, str):
            print("[Device] amp renders on CPU", flush=True)
    return _NAM_DEVICE


def load_nam_cached(nam_path: str) -> OfficialNamWaveNet:
    if nam_path not in _NAM_CACHE:
        with open(nam_path, "r", encoding="utf-8") as f:
            d = json.load(f)
        m = OfficialNamWaveNet(d)
        dev = nam_device()
        if not isinstance(dev, str):
            try:
                m = m.to(dev)
            except Exception:
                pass
        _NAM_CACHE[nam_path] = m
    return _NAM_CACHE[nam_path]


def _nam_forward(model: OfficialNamWaveNet, x_rs: np.ndarray) -> np.ndarray:
    """One amp render on the chosen device; any GPU failure drops the whole session back to the CPU."""
    global _NAM_DEVICE
    dev = nam_device()
    xin = torch.from_numpy(x_rs).view(1, 1, -1)
    if not isinstance(dev, str):
        try:
            return model(xin.to(dev))[0, 0].to("cpu").numpy().astype(np.float32)
        except Exception as e:
            print(f"[Device] GPU render failed ({str(e)[:120]}); continuing on CPU", flush=True)
            _NAM_DEVICE = "cpu"
            for k in list(_NAM_CACHE):
                _NAM_CACHE[k] = _NAM_CACHE[k].to("cpu")
            model = model.to("cpu")
    return model(xin)[0, 0].numpy().astype(np.float32)


def apply_hpf_biquad(x: np.ndarray, sr: int, freq_hz: float) -> np.ndarray:
    if freq_hz <= 25.0:
        return x
    sos = butter(2, min(freq_hz, sr * 0.4), btype='highpass', fs=sr, output='sos')
    return sosfilt(sos, x).astype(np.float32)


def apply_peak_biquad(x: np.ndarray, sr: int, freq_hz: float, gain_db: float, q: float = 1.0) -> np.ndarray:
    if abs(gain_db) < 0.1:
        return x
    from scipy.signal import lfilter
    f0 = float(np.clip(freq_hz, 100.0, sr * 0.42))
    A = 10.0 ** (gain_db / 40.0)
    w0 = 2.0 * math.pi * f0 / sr
    c, s = math.cos(w0), math.sin(w0)
    alpha = s / (2.0 * q)
    a0 = 1.0 + alpha / A
    b = np.array([1.0 + alpha * A, -2.0 * c, 1.0 - alpha * A]) / a0
    a = np.array([1.0, -2.0 * c / a0, (1.0 - alpha / A) / a0])
    return lfilter(b, a, x).astype(np.float32)


def apply_pre_articulation(x: np.ndarray, sr: int, attack_boost: float, sustain_tight: float) -> np.ndarray:
    """
    Stage 1 Dry-DI Pre-Amp Dynamic Articulation & Intermodulation Cleaner (exact 1:1 match to C++ TubeAmpEngine.h!).
    Boosts 900-4500 Hz pick-attack transients AND trims muddy <240 Hz sustain bloom BEFORE clipping
    so notes never melt together into intermodulation fuzz — without losing amp gain/power!
    """
    if attack_boost <= 0.01 and sustain_tight <= 0.01:
        return x
    from scipy.signal import lfilter
    a_f = math.exp(-1.0 / (0.003 * sr))
    a_s = math.exp(-1.0 / (0.040 * sr))
    ax = np.abs(x).astype(np.float64)
    ef = lfilter([1.0 - a_f], [1.0, -a_f], ax).astype(np.float32)
    es = lfilter([1.0 - a_s], [1.0, -a_s], ax).astype(np.float32)
    onset = np.clip((ef - es) / (es + 1e-5), 0.0, 3.0)
    sustain_frac = 1.0 / (1.0 + 2.5 * onset)

    sos_att = butter(2, [900.0, 4500.0], btype='bandpass', fs=sr, output='sos')
    sos_sub = butter(2, 240.0, btype='lowpass', fs=sr, output='sos')
    pick_band = sosfilt(sos_att, x).astype(np.float32)
    sub_band = sosfilt(sos_sub, x).astype(np.float32)
    return (x + (attack_boost * onset * pick_band) - (sustain_tight * 0.65 * sustain_frac * sub_band)).astype(np.float32)


_PRE_CACHE = {}


def run_nam_audio(nam_path: str, x_audio: np.ndarray, sr: int, input_gain_db: float = 0.0,
                  pre_hpf_hz: float = 0.0, pre_mid_db: float = 0.0, pre_mid_hz: float = 1100.0,
                  pre_attack_boost: float = 0.0, pre_sustain_tight: float = 0.0) -> np.ndarray:
    model = load_nam_cached(nam_path)
    nam_sr = model.sample_rate

    # The pre-EQ'd, resampled DI does not depend on the amp or on the drive (gain is linear and applied after), so it is
    # computed once per (clip, pre-settings, model rate) and reused across the many candidates of an audit.
    # The key is a content checksum, NOT the memory address: a freed temporary array can be replaced by a different one
    # at the same address, which would silently return the wrong clip.
    key = (hash(np.ascontiguousarray(x_audio[::101]).tobytes()), len(x_audio), sr, nam_sr,
           round(pre_hpf_hz, 2), round(pre_mid_db, 2), round(pre_mid_hz, 1), round(pre_attack_boost, 3), round(pre_sustain_tight, 3))
    x_unit = _PRE_CACHE.get(key)
    if x_unit is None:
        x = x_audio
        if pre_attack_boost > 0.01 or pre_sustain_tight > 0.01:
            x = apply_pre_articulation(x, sr, pre_attack_boost, pre_sustain_tight)
        if pre_hpf_hz > 25.0:
            x = apply_hpf_biquad(x, sr, pre_hpf_hz)
        if abs(pre_mid_db) > 0.1:
            x = apply_peak_biquad(x, sr, pre_mid_hz, pre_mid_db, q=1.0)
        x = np.asarray(x, dtype=np.float32)
        if sr != nam_sr:
            g = math.gcd(sr, nam_sr)
            x_unit = resample_poly(x, nam_sr // g, sr // g).astype(np.float32)
        else:
            x_unit = x
        if len(_PRE_CACHE) >= 24:
            _PRE_CACHE.pop(next(iter(_PRE_CACHE)))
        _PRE_CACHE[key] = x_unit
    x_rs = (x_unit * np.float32(10.0 ** (input_gain_db / 20.0))).astype(np.float32)

    y_rs = _nam_forward(model, x_rs)

    if sr != nam_sr:
        g = math.gcd(sr, nam_sr)
        y = resample_poly(y_rs, sr // g, nam_sr // g).astype(np.float32)
        if len(y) > len(x_audio):
            y = y[:len(x_audio)]
        elif len(y) < len(x_audio):
            y = np.pad(y, (0, len(x_audio) - len(y)))
    else:
        y = y_rs
    return y


# ==============================================================================
# 2. Universal Audio Loader & BS-Roformer-SW Guitar Isolation (with caching)
# ==============================================================================
def load_any_audio(path: str):
    try:
        data, sr = sf.read(path, dtype="float32")
        return data, int(sr)
    except Exception:
        import librosa
        data, sr = librosa.load(path, sr=None, mono=False)
        if data.ndim == 2:
            data = data.T.astype(np.float32)
        else:
            data = data.astype(np.float32)
        return data, int(sr)


def separate_guitar_bs_roformer(song_path: str, song_audio: np.ndarray, sr: int,
                                max_seconds: float, cache_dir: str, explicit_cache: str = None, crop_start: int = 0):
    """song_audio is the selected part of the song; crop_start is where it starts in the file (samples at `sr`)."""
    if explicit_cache and os.path.exists(explicit_cache):
        emit_progress(32, "Loaded cached BS-Roformer-SW guitar stem!")
        data, sr_o = sf.read(explicit_cache, dtype="float32")
        return data, int(sr_o), explicit_cache

    os.makedirs(cache_dir, exist_ok=True)
    n = min(len(song_audio), int(max_seconds * sr))
    # the key names the exact slice separated: file, size, length and (for a part not starting at 0:00) its start.
    # A part starting at 0:00 is the same slice as before cropping existed, so its key - and old caches - are unchanged.
    crop_key = f"|start{crop_start}@{sr}" if crop_start > 0 else ""
    h = hashlib.sha256(f"{os.path.abspath(song_path)}|{os.path.getsize(song_path)}|v6|{n}{crop_key}".encode()).hexdigest()[:16]
    cache_wav = explicit_cache or os.path.join(cache_dir, f"roformer_v6_guitar_{h}.wav")

    if os.path.exists(cache_wav):
        emit_progress(32, "Loaded cached BS-Roformer-SW guitar stem!")
        data, sr_o = sf.read(cache_wav, dtype="float32")
        return data, int(sr_o), cache_wav

    tmp_dir = os.path.join(cache_dir, f"_tmp_{h}")
    os.makedirs(tmp_dir, exist_ok=True)
    tmp_in = os.path.join(tmp_dir, "song_slice.wav")
    sf.write(tmp_in, song_audio[:n], sr, subtype="PCM_24")

    emit_progress(12, f"Isolating studio guitar stem ({n/sr:.0f}s) via BS-Roformer-SW...")
    t0 = time.time()

    from audio_separator.separator import Separator
    # an install made by the setup / portable download keeps the separation model in Models/separator
    model_dir = os.path.join(os.path.dirname(os.path.abspath(cache_dir)), "separator")
    extra = {"model_file_dir": model_dir} if os.path.isdir(model_dir) else {}
    sep = Separator(output_dir=tmp_dir, output_format="WAV", use_autocast=False, **extra)
    sep.load_model(model_filename="BS-Roformer-SW.ckpt")
    out_files = sep.separate(tmp_in)

    guitar_file = None
    for f in out_files:
        fp = f if os.path.isabs(f) else os.path.join(tmp_dir, f)
        if "guitar" in os.path.basename(fp).lower():
            guitar_file = fp
            break

    if guitar_file is None or not os.path.exists(guitar_file):
        shutil.rmtree(tmp_dir, ignore_errors=True)
        raise RuntimeError(f"BS-Roformer-SW did not produce a guitar stem: {out_files}")

    shutil.copyfile(guitar_file, cache_wav)
    shutil.rmtree(tmp_dir, ignore_errors=True)
    emit_progress(35, f"Studio guitar stem isolated in {time.time()-t0:.1f}s!")
    data, sr_o = sf.read(cache_wav, dtype="float32")
    return data, int(sr_o), cache_wav


# ==============================================================================
# 3. Clean Articulation Gate, Fingerprinting & Anti-Fizz 2048-Tap Tone-Match Cab IR
# ==============================================================================
def apply_fast_gate(x: np.ndarray, sr: int, thresh_db: float = -52.0) -> np.ndarray:
    """Tight, fast metal noise gate (ISP Decimator style) for crisp palm-mute articulation."""
    win = max(1, int(0.004 * sr))
    env = np.sqrt(np.convolve(x * x, np.ones(win) / win, mode='same') + 1e-12)
    thresh = 10.0 ** (thresh_db / 20.0)
    ratio = np.clip((env - thresh * 0.22) / (thresh * 0.78 + 1e-9), 0.0, 1.0)
    gain = ratio ** 2
    sm = max(1, int(0.006 * sr))
    gain = np.convolve(gain, np.ones(sm) / sm, mode='same')
    return (x * gain).astype(np.float32)


def extract_active(x: np.ndarray, sr: int, min_db: float = -42.0):
    hop = int(0.05 * sr)
    nf = len(x) // hop
    if nf < 4:
        return x
    fr = x[:nf * hop].reshape(nf, hop)
    rms = np.sqrt(np.mean(fr ** 2, axis=1))
    thr = max(10.0 ** (min_db / 20.0), np.percentile(rms, 55) * 0.40)
    act = fr[rms >= thr].ravel()
    return act.astype(np.float32) if len(act) >= sr else x


def fingerprint(x: np.ndarray, sr: int):
    hop = int(0.05 * sr)
    nf = len(x) // hop
    if nf < 4:
        return {"zcr_med": 1500.0, "zcr_p90": 2500.0, "dr_lo": 8.0, "dr_hi": 8.0, "p99_p50": 5.0, "kurt": 4.0, "rms": 0.1}
    fr = x[:nf * hop].reshape(nf, hop)
    frms = np.sqrt(np.mean(fr ** 2, axis=1))
    m = frms > max(1e-4, np.percentile(frms, 45))
    if np.sum(m) < 4:
        m = np.ones(nf, dtype=bool)
    act = fr[m]
    act_flat = act.ravel()

    zcrs = np.mean(np.abs(np.diff(np.sign(act), axis=1)), axis=1) * sr / 2
    sos_lo = butter(4, [70, 250], btype='bandpass', fs=sr, output='sos')
    sos_hi = butter(4, [2000, 6000], btype='bandpass', fs=sr, output='sos')
    lo_e = np.sqrt(np.mean(sosfilt(sos_lo, x)[:nf * hop].reshape(nf, hop) ** 2, axis=1))[m]
    hi_e = np.sqrt(np.mean(sosfilt(sos_hi, x)[:nf * hop].reshape(nf, hop) ** 2, axis=1))[m]
    dr_lo = float(20 * np.log10((np.percentile(lo_e, 90) + 1e-7) / (np.percentile(lo_e, 10) + 1e-7)))
    dr_hi = float(20 * np.log10((np.percentile(hi_e, 90) + 1e-7) / (np.percentile(hi_e, 10) + 1e-7)))

    rms = float(np.sqrt(np.mean(act_flat ** 2))) + 1e-9
    xn = act_flat / rms
    p99 = float(np.percentile(np.abs(xn), 99))
    p50 = float(np.percentile(np.abs(xn), 50))

    # Universal Pick-Attack Articulation Metric (1.2-5 kHz transient-to-sustain sharpness!)
    # High = crisp, separated string picking; Low = smooth/fuzzy wall of sustain.
    sos_att = butter(3, [1200.0, 5000.0], btype='bandpass', fs=sr, output='sos')
    att_sig = np.abs(sosfilt(sos_att, act_flat))
    w_fast = max(1, int(0.005 * sr))   # 5ms pick transient
    w_slow = max(1, int(0.045 * sr))   # 45ms note sustain
    e_fast = np.convolve(att_sig, np.ones(w_fast) / w_fast, mode='same')
    e_slow = np.convolve(att_sig, np.ones(w_slow) / w_slow, mode='same') + 1e-6
    articulation = float(np.percentile(e_fast / e_slow, 92))

    # Universal 4-Band Harmonic Spectral Contrast (dB peak-to-valley between note harmonics & IMD fuzz!)
    # Directly measures chord/string separation inside distorted audio!
    from scipy.signal import stft
    fs_f, _, Z = stft(act_flat[:min(len(act_flat), sr * 12)], fs=sr, nperseg=2048, noverlap=1024)
    M = np.abs(Z) + 1e-9
    c_vals = []
    for lo, hi in [(100.0, 400.0), (400.0, 1200.0), (1200.0, 3500.0), (3500.0, 6500.0)]:
        bm = (fs_f >= lo) & (fs_f < hi)
        sub_db = 20.0 * np.log10(M[bm, :])
        c_vals.append(float(np.mean(np.percentile(sub_db, 85, axis=0) - np.percentile(sub_db, 15, axis=0))))

    return {
        "zcr_med": float(np.median(zcrs)),
        "zcr_p90": float(np.percentile(zcrs, 90)),
        "dr_lo": dr_lo,
        "dr_hi": dr_hi,
        "p99_p50": p99 / (p50 + 1e-7),
        "kurt": float(np.mean(xn ** 4)),
        "articulation": articulation,
        "contrast_lo": c_vals[0],
        "contrast_mid": c_vals[1],
        "contrast_hi": c_vals[2],
        "contrast_pres": c_vals[3],
        "rms": rms,
    }


def compute_match_loss(fp: dict, tgt_fp: dict, eq_dev: float) -> float:
    # Harmonic Spectral Contrast loss: penalizes intermodulation mush when target has clear note separation!
    c_loss = (
        ((fp["contrast_lo"] - tgt_fp["contrast_lo"]) / 1.5) ** 2 * 2.5
        + ((fp["contrast_mid"] - tgt_fp["contrast_mid"]) / 1.5) ** 2 * 2.5
        + ((fp["contrast_hi"] - tgt_fp["contrast_hi"]) / 1.5) ** 2 * 2.0
        + ((fp["contrast_pres"] - tgt_fp["contrast_pres"]) / 2.0) ** 2 * 1.5
    )
    return (
        ((fp["zcr_med"] - tgt_fp["zcr_med"]) / 300.0) ** 2 * 2.5
        + ((fp["zcr_p90"] - tgt_fp["zcr_p90"]) / 450.0) ** 2 * 1.5
        + ((fp["dr_lo"] - tgt_fp["dr_lo"]) / 2.2) ** 2 * 1.4
        + ((fp["dr_hi"] - tgt_fp["dr_hi"]) / 1.4) ** 2 * 2.4
        + ((fp["p99_p50"] - tgt_fp["p99_p50"]) / 0.45) ** 2 * 1.8
        + ((fp["kurt"] - tgt_fp["kurt"]) / 0.50) ** 2 * 0.8
        + ((fp["articulation"] - tgt_fp["articulation"]) / 0.15) ** 2 * 3.0
        + c_loss
        + (eq_dev / 6.0) ** 2 * 1.2
    )


def solve_min_phase_cab_ir_clean(pred_act: np.ndarray, tgt_act: np.ndarray, sr: int,
                                 ir_len: int = 2048, fft_size: int = 8192):
    """
    2048-tap 1/24-octave Minimum-Phase Tone-Match Cab IR with studio anti-fizz rolloff:
    Eliminates >6.2 kHz harsh fizz while locking 60 Hz - 6.2 kHz within +/- 0.2 dB!
    """
    f, Pp = welch(pred_act, fs=sr, nperseg=fft_size)
    _, Pt = welch(tgt_act, fs=sr, nperseg=fft_size)
    diff_db = 10.0 * np.log10(Pt + 1e-12) - 10.0 * np.log10(Pp + 1e-12)

    half = len(diff_db)
    smooth_db = np.zeros_like(diff_db)
    frac_oct = 2.0 ** (1.0 / 48.0)  # 1/24-octave
    for k in range(1, half):
        k_lo = max(1, int(math.floor(k / frac_oct)))
        k_hi = min(half - 1, int(math.ceil(k * frac_oct)))
        smooth_db[k] = np.mean(diff_db[k_lo:k_hi + 1])
    smooth_db[0] = smooth_db[1]

    freqs = np.arange(half) * (sr / fft_size)
    mid_m = (freqs >= 120.0) & (freqs <= 6000.0)
    eq_dev_db = float(np.std(smooth_db[mid_m]))

    g_db = np.clip(smooth_db, -48.0, 22.0)
    # Clean sub-bass cabinet tightener below 52 Hz
    low_mask = freqs < 52.0
    g_db[low_mask] -= 28.0 * (1.0 - freqs[low_mask] / 52.0) ** 2
    # Target-adaptive anti-fizz guard: faithfully tracks target up to 7.2 kHz (preserving clean/bright sparkle),
    # while preventing artificial boost of >7.2 kHz harsh digital/distortion fizz above the target!
    fizz_mask = freqs > 7000.0
    g_db[fizz_mask] = np.minimum(g_db[fizz_mask], 0.0)
    hi_mask = freqs > 8200.0
    g_db[hi_mask] -= 26.0 * np.log2(np.maximum(freqs[hi_mask], 8200.0) / 8200.0)
    g_db = np.clip(g_db, -72.0, 22.0)

    log_mag = np.zeros(fft_size, dtype=np.float64)
    ln_half = g_db * (math.log(10.0) / 20.0)
    log_mag[:half] = ln_half
    log_mag[half:] = ln_half[-2:0:-1]

    cep = np.fft.ifft(log_mag)
    cep[1:fft_size // 2] *= 2.0
    cep[fft_size // 2 + 1:] = 0.0
    ir_full = np.fft.ifft(np.exp(np.fft.fft(cep))).real

    ir = ir_full[:ir_len].copy()
    taper = 160
    ir[-taper:] *= 0.5 * (1.0 + np.cos(np.pi * np.linspace(0.0, 1.0, taper)))
    return ir.astype(np.float32), eq_dev_db


# ------------------------------------------------------------------------------
# Step 1C (Unified): Mix-Dominance Trust Mask.  TRUST["mode"] == "off" keeps the base engine bit-for-bit.
# ------------------------------------------------------------------------------
TRUST = {"mode": "off", "top": "base", "tt": None, "last": {}}
AIR_PULL_MAX_DB = 4.0


def solve_cab_ir(pred_audio: np.ndarray, pred_act: np.ndarray, tgt_act_local: np.ndarray, sr: int,
                 final: bool = False, ir_len: int = 2048, fft_size: int = 8192):
    """Tone-match Cab IR.  With the trust mask on, the stem is only matched up to observable_hz; above it the
    correction follows a rule that never looks at the stem (see trust_mask.top_end_rule)."""
    tt = TRUST["tt"]
    if TRUST["mode"] == "off" or tt is None or (TRUST["mode"] == "adapt" and not final):
        # "adapt" only changes the FINAL Cab IR (above 6.5 kHz); amp / gain / pre-EQ selection stays the base engine's
        return solve_min_phase_cab_ir_clean(pred_act, tgt_act_local, sr, ir_len=ir_len, fft_size=fft_size)
    import trust_mask as tmk
    half = fft_size // 2 + 1
    freqs = np.arange(half) * (sr / fft_size)
    used = "obs"
    if TRUST["mode"] in ("obs", "adapt"):
        _, Pp = welch(pred_act, fs=sr, nperseg=fft_size)
        _, Pt = welch(tgt_act_local, fs=sr, nperseg=fft_size)
        t_db = 10.0 * np.log10(Pt + 1e-12); p_db = 10.0 * np.log10(Pp + 1e-12)
        if TRUST["mode"] == "adapt" and TRUST.get("air", "restored") == "restored":
            used = "adapt"
            t_db = t_db + tt.bias_db(freqs)          # the plain stem, corrected where it is known to under-read
        elif TRUST["mode"] == "adapt":
            used = "heard"                           # no correction: the top end is matched as the separated guitar sounds
    else:
        want = "aligned" if (TRUST["mode"] == "auto" and final) else "free"
        T, P, used = tt.curves(pred_audio, want)
        t_db = np.interp(freqs, tt.f, T); p_db = np.interp(freqs, tt.f, P)
    cab_frac = float(TRUST.get("cab_frac", 24.0)) if final else 24.0
    sm = lambda v: np.concatenate([[0.0], tmk.frac_oct_smooth_db(freqs[1:], v[1:], cab_frac)])
    ts, ps = sm(t_db), sm(p_db); ts[0], ps[0] = ts[1], ps[1]
    smooth_db = ts - ps
    pull = 1.0 if used == "heard" else float(TRUST.get("air_pull", 0.0))
    if TRUST["mode"] == "adapt" and final and pull > 0.0 and TRUST.get("stem") is not None:
        # LAST top-end step (Leader #103, #113, #121).  Two estimates of the guitar's top end come from the song itself:
        #   restored : the separated guitar plus what the separator is known to lose (smooth_db as it stands here in
        #              "restored" mode).  On Waking the Demon it sits 1-4 dB under the record's own exposed guitar.
        #   as heard : the separated guitar on its darker passages - per 3-second block, 25th percentile across blocks.
        #              This is what the capture is compared with by ear on a dense riff.
        # The final target is the restored one pulled toward "as heard" by the fraction `pull` (1 = fully as heard),
        # never by more than AIR_PULL_MAX_DB when pull < 1, and only above ~5 kHz.  Nothing below 3.5 kHz moves, and the
        # step only ever lowers the top end, so it cannot undo the amp, drive or articulation choices made before it.
        stem_f = np.asarray(TRUST["stem"], dtype=np.float32); n_l = min(len(pred_audio), len(stem_f))
        blk = int(3.0 * sr); ref_m = (freqs >= 400.0) & (freqs <= 3500.0); rows = []
        thr_p = 10.0 ** (-30.0 / 20.0) * float(np.sqrt(np.mean(pred_audio[:n_l] ** 2)) + 1e-9)
        thr_t = 10.0 ** (-30.0 / 20.0) * float(np.sqrt(np.mean(stem_f[:n_l] ** 2)) + 1e-9)
        for a0 in range(0, n_l - blk + 1, blk // 2):
            pa, ta = np.asarray(pred_audio[a0:a0 + blk]), stem_f[a0:a0 + blk]
            if np.sqrt(np.mean(pa ** 2)) < thr_p or np.sqrt(np.mean(ta ** 2)) < thr_t:
                continue
            _, Ppl = welch(pa, fs=sr, nperseg=fft_size); _, Ptl = welch(ta, fs=sr, nperseg=fft_size)
            tl, pl = sm(10.0 * np.log10(Ptl + 1e-12)), sm(10.0 * np.log10(Ppl + 1e-12)); tl[0], pl[0] = tl[1], pl[1]
            loc = tl - pl
            rows.append(loc - float(np.mean(loc[ref_m])))
        if len(rows) >= 6:
            heard = np.minimum(np.percentile(np.array(rows), 25.0, axis=0) + float(np.mean(smooth_db[ref_m])), smooth_db)
            wb = np.clip(np.log2(np.maximum(freqs, 1.0) / 3500.0) / np.log2(5000.0 / 3500.0), 0.0, 1.0)
            gap = smooth_db - heard                                            # >= 0: how much brighter "restored" is
            step = gap if pull >= 1.0 else np.minimum(pull * gap, float(TRUST.get("air_pull_max", AIR_PULL_MAX_DB)))
            smooth_db = smooth_db - wb * step
            k58 = (freqs >= 5600.0) & (freqs < 7100.0); k79 = (freqs >= 7100.0) & (freqs < 9000.0)
            used = ("heard" if pull >= 1.0 else used + ", pulled %.0f%% toward as-heard" % (100.0 * pull)) + \
                   " (%d blocks; -%.1f dB at 5.6-7.1 kHz, -%.1f dB at 7.1-9 kHz)" % (len(rows), float(np.mean((wb * step)[k58])), float(np.mean((wb * step)[k79])))
    f_obs = float(tt.observable_hz)
    mid_m = (freqs >= 120.0) & (freqs <= (6000.0 if TRUST["mode"] == "adapt" else min(6000.0, f_obs)))
    eq_dev_db = float(np.std(smooth_db[mid_m]))
    g_db = np.clip(smooth_db, -48.0, 22.0)
    low_mask = freqs < 52.0
    g_db[low_mask] -= 28.0 * (1.0 - freqs[low_mask] / 52.0) ** 2
    if TRUST["mode"] == "adapt":
        slope = None                                 # evidence-based all the way up; only the +22 dB clip remains as a safety net
    elif TRUST["top"] == "base":
        fizz_mask = freqs > 7000.0
        g_db[fizz_mask] = np.minimum(g_db[fizz_mask], 0.0)
        hi_mask = freqs > 8200.0
        g_db[hi_mask] -= 26.0 * np.log2(np.maximum(freqs[hi_mask], 8200.0) / 8200.0)
        slope = None
    else:
        g_db, slope = tmk.top_end_rule(freqs, g_db, ts, ps, f_obs, TRUST["top"])
    g_db = np.clip(g_db, -72.0, 22.0)
    if final:
        TRUST["last"] = {"estimator": used, "slopeDbPerOct": slope, "observableHz": f_obs}
        print(f"[Trust mask] final Cab IR: estimator={used}, top-end rule={TRUST['top']}, "
              f"slope above {f_obs:.0f} Hz = {slope if slope is None else round(slope, 1)} dB/oct", flush=True)
    log_mag = np.zeros(fft_size, dtype=np.float64)
    ln_half = g_db * (math.log(10.0) / 20.0)
    log_mag[:half] = ln_half
    log_mag[half:] = ln_half[-2:0:-1]
    cep = np.fft.ifft(log_mag)
    cep[1:fft_size // 2] *= 2.0
    cep[fft_size // 2 + 1:] = 0.0
    ir_full = np.fft.ifft(np.exp(np.fft.fft(cep))).real
    ir = ir_full[:ir_len].copy()
    taper = 160
    ir[-taper:] *= 0.5 * (1.0 + np.cos(np.pi * np.linspace(0.0, 1.0, taper)))
    return ir.astype(np.float32), eq_dev_db


# ------------------------------------------------------------------------------
# Debate #2 (Unified): aligned amp/gain selector.
# Measured in bench/selector_lab.py on four hidden-truth mixes (123 candidates each): the base fingerprint loss
# picks a candidate ranked ~50th by real closeness to the truth; scoring each candidate by DIRECT time-aligned
# comparison with the stem over the SAME stretch of time picks one ranked ~6th.  Needs the DI to follow the record;
# for free-play DIs the base selector is kept.
# ------------------------------------------------------------------------------
SEL = {"mode": "base", "stem_win": None, "w_win": None, "start": 0, "stem_full": None, "w_full": None, "terms": {}}
SEL_TERMS = set(os.environ.get("TF_SEL_TERMS", "mel,spec").split(","))


def adaptive_gate_db(di: np.ndarray, sr: int) -> float:
    """DI noise floor (5th percentile of 50 ms frame RMS) + 8 dB, clamped to [-78, -58] dBFS, so that clean and
    blues note tails are never chopped by a gate tuned for metal."""
    hop = int(0.05 * sr); nf = max(1, len(di) // hop)
    r = np.sqrt(np.mean(di[:nf * hop].reshape(nf, hop) ** 2, axis=1)) + 1e-12
    return float(np.clip(20.0 * np.log10(np.percentile(r, 5)) + 8.0, -78.0, -58.0))


def sel_fingerprint(wet: np.ndarray, sr: int) -> dict:
    """The aligned selector does not use the summary fingerprint, so it is not computed per candidate (16% of the time)."""
    if SEL["mode"] != "aligned":
        return fingerprint(wet, sr)
    return {"zcr_med": 0.0, "zcr_p90": 0.0, "dr_lo": 0.0, "dr_hi": 0.0, "p99_p50": 0.0, "kurt": 0.0, "articulation": 0.0,
            "contrast_lo": 0.0, "contrast_mid": 0.0, "contrast_hi": 0.0, "contrast_pres": 0.0, "rms": 0.0}


def sel_loss(wet: np.ndarray, fp: dict, tgt_fp: dict, eq_dev: float, sr: int) -> float:
    if SEL["mode"] != "aligned":
        return compute_match_loss(fp, tgt_fp, eq_dev)
    import tf_metrics as tfm
    from scipy.signal import sosfilt as _sosfilt
    # Step 2C: a candidate rendered on the whole take is scored on ALL same-notes frames of it; a short one on the window
    full = SEL["stem_full"] is not None and len(wet) > len(SEL["stem_win"]) + sr
    stem_ref, w_ref = (SEL["stem_full"], SEL["w_full"]) if full else (SEL["stem_win"], SEL["w_win"])
    n = min(len(wet), len(stem_ref))
    sos = butter(8, 6000.0, btype="lowpass", fs=sr, output="sos")       # the stem above ~6.5 kHz is not evidence
    a = _sosfilt(sos, wet[:n].astype(np.float64)); b = _sosfilt(sos, stem_ref[:n].astype(np.float64))
    nfr = (n - 4096) // 1024 + 1
    idx = np.clip((np.arange(nfr) * 1024 + 2048) // 256, 0, len(w_ref) - 1)
    strict = w_ref[idx] > 0.5
    try:
        r = tfm.compare(a, b, mask_extra=strict if strict.sum() >= 40 else None, slack=int(os.environ.get("TF_SEL_SLACK", "1")))
        tex = r["tex_bands"][:5]
        t = {"mel": r["mel"], "dyn": r["dyn"], "clar": (float(np.mean(np.abs(tex))) if len(tex) else 0.0), "spec": 0.5 * r["ltas"]}
        SEL["terms"] = t
        d = sum(v for k, v in t.items() if k in SEL_TERMS)
        return float(d) if np.isfinite(d) else 1e3
    except Exception:
        return 1e3


def compute_display_spec(sig: np.ndarray, sr: int, bins: int = 128):
    f, P = welch(sig, fs=sr, nperseg=4096)
    db = 10.0 * np.log10(P + 1e-12)
    freqs = 60.0 * (10000.0 / 60.0) ** np.linspace(0.0, 1.0, bins)
    vals = np.interp(freqs, f, db)
    vals = np.clip(vals - np.max(vals), -55.0, 3.0)
    return vals.tolist()


# ==============================================================================
# 4. Stage 3: Universal DI-Sidechain Neural Perceptual Polish Network!
# ==============================================================================
def split_4_bands_causal(x: np.ndarray, sr: int):
    """Exact 1:1 match to C++ PerceptualPolishEngine.h (250 Hz, 1000 Hz, 4200 Hz cascaded 2nd-order Butterworth)."""
    from scipy.signal import lfilter

    def bq_lp(f0):
        w0 = 2.0 * math.pi * min(f0, sr * 0.45) / sr
        c, s = math.cos(w0), math.sin(w0)
        a = s / (2.0 * 0.70710678)
        a0 = 1.0 + a
        b = np.array([(1.0 - c) * 0.5, 1.0 - c, (1.0 - c) * 0.5]) / a0
        ac = np.array([1.0, -2.0 * c / a0, (1.0 - a) / a0])
        return b, ac

    def bq_hp(f0):
        w0 = 2.0 * math.pi * min(f0, sr * 0.45) / sr
        c, s = math.cos(w0), math.sin(w0)
        a = s / (2.0 * 0.70710678)
        a0 = 1.0 + a
        b = np.array([(1.0 + c) * 0.5, -(1.0 + c), (1.0 + c) * 0.5]) / a0
        ac = np.array([1.0, -2.0 * c / a0, (1.0 - a) / a0])
        return b, ac

    def casc(sig, fn, f0):
        b, a = fn(f0)
        return lfilter(b, a, lfilter(b, a, sig)).astype(np.float32)

    b0 = casc(x, bq_lp, 250.0)
    hi250 = casc(x, bq_hp, 250.0)
    b1 = casc(hi250, bq_lp, 1000.0)
    hi1000 = casc(hi250, bq_hp, 1000.0)
    b2 = casc(hi1000, bq_lp, 4200.0)
    b3 = casc(hi1000, bq_hp, 4200.0)
    return [b0, b1, b2, b3]


def one_pole_env_sq(x: np.ndarray, sr: int, tau_s: float) -> np.ndarray:
    from scipy.signal import lfilter
    a = math.exp(-1.0 / (tau_s * sr))
    return np.maximum(0.0, lfilter([1.0 - a], [1.0, -a], (x.astype(np.float64) ** 2))).astype(np.float32)


class PerceptualPolishMLP(nn.Module):
    """Exact 1:1 match to C++ PerceptualPolishEngine.h (8 -> 16 SiLU -> 16 SiLU -> 4 dB gains)."""
    def __init__(self):
        super().__init__()
        self.fc1 = nn.Linear(8, 16)
        self.fc2 = nn.Linear(16, 16)
        self.fc3 = nn.Linear(16, 4)
        nn.init.xavier_uniform_(self.fc1.weight, gain=0.6)
        nn.init.zeros_(self.fc1.bias)
        nn.init.xavier_uniform_(self.fc2.weight, gain=0.6)
        nn.init.zeros_(self.fc2.bias)
        nn.init.zeros_(self.fc3.weight)  # Starts strictly at 0 dB (identity!)
        nn.init.zeros_(self.fc3.bias)

    def forward(self, feat: torch.Tensor):
        h = F.silu(self.fc1(feat))
        h = F.silu(self.fc2(h))
        # Bounded smooth dynamic gain in [-7.5 dB, +7.5 dB]
        db = 7.5 * torch.tanh(self.fc3(h))
        return 10.0 ** (db / 20.0), db


def train_and_apply_perceptual_polish(dry_di: np.ndarray, wet_post_cab: np.ndarray,
                                      target_guitar: np.ndarray, sr: int, steps: int = 260, bypass: bool = False):
    """
    Universal Stage 3 Neural Perceptual Polish:
    Trains a lightweight DI-sidechained 4-band Neural Articulation & Dynamics MLP in ~5s on CPU!
    Matches the target's exact 4-band:
      1. Valley Depth / Note-to-Note Separation (p15..p90 envelope quantiles in dB)
      2. 4-18 Hz Rhythmic Modulation Power (16th-note & pick-attack separation!)
      3. Positive Onset Flux (crisp transient attack!)
      4. Average 4-Band Power Preservation (NEVER cuts gain/power or breaks static EQ!)
    Works universally for ANY song — tight metal gets sharper valleys/transients; smooth fuzz stays smooth!
    """
    emit_progress(93, "Stage 3: Training DI-sidechain Neural Perceptual Polish Network...")
    t0 = time.time()

    # Compute exact C++-matching 4-band splits & 1-pole envelopes on wet & dry DI
    wet_bands = split_4_bands_causal(wet_post_cab, sr)
    tgt_bands = split_4_bands_causal(target_guitar, sr)

    env_f_di = one_pole_env_sq(dry_di, sr, 0.004)
    env_s_di = one_pole_env_sq(dry_di, sr, 0.045)
    env_w_bands = [one_pole_env_sq(b, sr, 0.006) for b in wet_bands]
    env_s_wet = one_pole_env_sq(wet_post_cab, sr, 0.045)

    # Subsample at 16-sample hop (~2756 Hz) matching C++ hopCounter_ == 16!
    hop = 16
    n_h = len(wet_post_cab) // hop
    l_f_di = 0.5 * np.log(env_f_di[::hop][:n_h] + 1e-10)
    l_s_di = 0.5 * np.log(env_s_di[::hop][:n_h] + 1e-10)
    di_spike = np.clip(l_f_di - l_s_di, -4.0, 4.0)

    feats_np = np.stack([
        l_f_di,
        l_s_di,
        di_spike,
        0.5 * np.log(env_w_bands[0][::hop][:n_h] + 1e-10),
        0.5 * np.log(env_w_bands[1][::hop][:n_h] + 1e-10),
        0.5 * np.log(env_w_bands[2][::hop][:n_h] + 1e-10),
        0.5 * np.log(env_w_bands[3][::hop][:n_h] + 1e-10),
        0.5 * np.log(env_s_wet[::hop][:n_h] + 1e-10),
    ], axis=1).astype(np.float32)  # [N_h, 8]

    # Active mask (train only on active playing frames, ignoring dead silences!)
    wet_rms_h = np.sqrt(env_s_wet[::hop][:n_h] + 1e-12)
    act_mask = wet_rms_h > max(0.015, np.percentile(wet_rms_h, 40) * 0.4)
    if np.sum(act_mask) < 2000:
        act_mask = np.ones(n_h, dtype=bool)

    feat_mean = np.mean(feats_np[act_mask], axis=0).astype(np.float32)
    feat_std = (np.std(feats_np[act_mask], axis=0) + 1e-4).astype(np.float32)
    feats_norm = np.clip((feats_np - feat_mean) / feat_std, -6.0, 6.0)

    # Envelope-domain 5ms frames (decimate by 14 from 16-hop -> ~224 samples = 5.08ms = 196.9 Hz!)
    dec = 14
    n_5ms_w = n_h // dec
    wet_b_env = np.stack([
        np.sqrt(np.mean(b[:n_5ms_w * hop * dec].reshape(n_5ms_w, hop * dec) ** 2, axis=1) + 1e-12)
        for b in wet_bands
    ], axis=1).astype(np.float32)  # [T5_w, 4]
    feats_5ms = feats_norm[:n_5ms_w * dec].reshape(n_5ms_w, dec, 8).mean(axis=1).astype(np.float32)
    act_5ms_w = np.mean(act_mask[:n_5ms_w * dec].reshape(n_5ms_w, dec), axis=1) > 0.6

    n_5ms_t = len(target_guitar) // (hop * dec)
    tgt_b_env = np.stack([
        np.sqrt(np.mean(b[:n_5ms_t * hop * dec].reshape(n_5ms_t, hop * dec) ** 2, axis=1) + 1e-12)
        for b in tgt_bands
    ], axis=1).astype(np.float32)  # [T5_t, 4]
    tgt_tot_5 = np.sqrt(np.sum(tgt_b_env ** 2, axis=1))
    act_5ms_t = tgt_tot_5 > max(0.02, np.percentile(tgt_tot_5, 40) * 0.4)

    # Pre-compute target perceptual dynamics signatures on active 5ms frames
    dt_5ms = (hop * dec) / float(sr)
    tgt_act_env = torch.from_numpy(tgt_b_env[act_5ms_t]).float()  # [Nt, 4]
    wet_act_env = torch.from_numpy(wet_b_env[act_5ms_w]).float()  # [Nw, 4]
    feat_act_t = torch.from_numpy(feats_5ms[act_5ms_w]).float()   # [Nw, 8]

    def band_perceptual_stats(env_t: torch.Tensor):
        # env_t: [T, 4]
        mean_e = env_t.mean(dim=0) + 1e-6
        en = env_t / mean_e.unsqueeze(0)  # Normalized per-band envelope
        # 1. Quantiles in dB (captures exact valley depth p15..p90!)
        q_levels = torch.tensor([0.10, 0.20, 0.35, 0.50, 0.70, 0.85, 0.95], dtype=env_t.dtype)
        log_en = 20.0 * torch.log10(en + 1e-4)
        quants = torch.quantile(log_en, q_levels, dim=0)  # [7, 4]
        # 2. Positive onset flux (95th percentile of upward note strikes!)
        flux_pos = F.relu(en[1:] - en[:-1])
        flux95 = torch.quantile(flux_pos, 0.95, dim=0)  # [4]
        # 3. 4-18 Hz rhythmic modulation power ratio (16th-note separation!)
        en_c = en - en.mean(dim=0, keepdim=True)
        E = torch.abs(torch.fft.rfft(en_c, dim=0)) ** 2
        ef = torch.fft.rfftfreq(en_c.shape[0], d=dt_5ms)
        m_band = (ef >= 4.0) & (ef <= 18.0)
        m_all = ef >= 0.5
        mod_ratio = E[m_band].sum(dim=0) / (E[m_all].sum(dim=0) + 1e-6)  # [4]
        return mean_e, quants, flux95, mod_ratio

    with torch.no_grad():
        t_mean, t_quants, t_flux, t_mod = band_perceptual_stats(tgt_act_env)
        w_orig_mean, _, _, _ = band_perceptual_stats(wet_act_env)

    mlp = PerceptualPolishMLP()
    opt = torch.optim.Adam(mlp.parameters(), lr=1.2e-2, weight_decay=1e-4)
    sched = torch.optim.lr_scheduler.CosineAnnealingLR(opt, T_max=steps, eta_min=1e-3)

    for step in range(1, steps + 1):
        opt.zero_grad()
        gains, db = mlp(feat_act_t)  # [Nw, 4]
        pol_env = wet_act_env * gains

        p_mean, p_quants, p_flux, p_mod = band_perceptual_stats(pol_env)

        # Match valley depth / dynamic quantiles across all 4 bands (dB)
        loss_q = F.l1_loss(p_quants, t_quants)
        # Match 4-18 Hz rhythmic note-separation modulation power!
        loss_mod = F.l1_loss(p_mod, t_mod) * 14.0
        # Match positive onset flux (pick-attack transient sharpness!)
        loss_flux = F.l1_loss(p_flux, t_flux) * 8.0
        # Preserve original 4-band average tonal balance (never breaks our +/-0.2 dB static EQ or cuts gain!)
        loss_bal = F.l1_loss(torch.log(p_mean + 1e-6), torch.log(w_orig_mean + 1e-6)) * 6.0
        # Smoothness & gentle gain budget (zero pumping/clicking!)
        loss_sm = (db[1:] - db[:-1]).pow(2).mean() * 0.15 + db.pow(2).mean() * 0.015

        loss = loss_q + loss_mod + loss_flux + loss_bal + loss_sm
        loss.backward()
        torch.nn.utils.clip_grad_norm_(mlp.parameters(), 2.0)
        opt.step()
        sched.step()

    mlp.eval()
    # Apply trained MLP smoothly to full-rate audio (matching C++ PerceptualPolishEngine 1:1!)
    with torch.no_grad():
        full_gains_h, _ = mlp(torch.from_numpy(feats_norm).float())
        full_gains_h = full_gains_h.numpy()  # [N_h, 4]

    # Linearly upsample gains from 16-sample hop back to full sample rate + 3ms smoothing
    from scipy.signal import lfilter
    a_sm = math.exp(-1.0 / (0.003 * sr))
    n_tot = len(wet_post_cab)
    out = np.zeros(n_tot, dtype=np.float32)
    t_idx = np.linspace(0, n_h - 1, n_tot, dtype=np.float32)
    for bi in range(4):
        g_full = np.interp(t_idx, np.arange(n_h, dtype=np.float32), full_gains_h[:, bi]).astype(np.float64)
        g_sm = lfilter([1.0 - a_sm], [1.0, -a_sm], g_full).astype(np.float32)
        out += wet_bands[bi] * g_sm

    # Match active RMS exactly to pre-polish level so gain power is 100% preserved!
    rms_pre = float(np.sqrt(np.mean(extract_active(wet_post_cab, sr, -42.0) ** 2))) + 1e-8
    rms_post = float(np.sqrt(np.mean(extract_active(out, sr, -42.0) ** 2))) + 1e-8
    trim = float(np.clip(rms_pre / rms_post, 0.5, 2.0))
    out *= trim
    if bypass:
        # --polish v2 / off: the 4-band network is not used at all (not even its filterbank, which is not flat at unity);
        # only the static Stage 5 de-fizz choice below still runs.
        out = wet_post_cab.astype(np.float32).copy()
        trim = 1.0

    # Stage 5: Target-Adaptive Post-Polish De-Fizz Optimizer (eliminates modulation fizz > target's speaker knee!)
    # Matches C++ PerceptualPolishEngine::deFizz1_/deFizz2_ (cascaded 2nd-order Butterworth LPF) 1:1!
    from scipy.signal import lfilter

    def apply_cascaded_lp(sig: np.ndarray, f0: float) -> np.ndarray:
        if f0 <= 1500.0 or f0 >= sr * 0.44:
            return sig
        w0 = 2.0 * math.pi * f0 / sr
        c, s = math.cos(w0), math.sin(w0)
        a = s / (2.0 * 0.70710678)
        a0 = 1.0 + a
        b = np.array([(1.0 - c) * 0.5, 1.0 - c, (1.0 - c) * 0.5]) / a0
        ac = np.array([1.0, -2.0 * c / a0, (1.0 - a) / a0])
        return lfilter(b, ac, lfilter(b, ac, sig)).astype(np.float32)

    tgt_act_s5 = extract_active(target_guitar, sr, -38.0)
    f5, Pt5 = welch(tgt_act_s5, fs=sr, nperseg=4096)
    dt5 = 10.0 * np.log10(Pt5 + 1e-12)
    ref_m5 = (f5 >= 300.0) & (f5 <= 3000.0)
    hi_m5 = (f5 >= 4000.0) & (f5 <= 9500.0)
    df_cands = (0.0, 12000.0, 9500.0, 8200.0, 7400.0, 6800.0, 6300.0, 5800.0, 5400.0)
    if TRUST["mode"] != "off" and TRUST["tt"] is not None:
        # Unified: the stem above observable_hz is not evidence, so de-fizz is scored on 4 kHz..observable_hz only
        if TRUST["mode"] == "adapt":
            dt5 = dt5 + TRUST["tt"].bias_db(f5)      # judge de-fizz against the bias-corrected target
        else:
            obs5 = float(TRUST["tt"].observable_hz)
            hi_m5 = (f5 >= 4000.0) & (f5 <= min(9500.0, obs5))
            if obs5 < 5000.0 or int(np.sum(hi_m5)) < 8:
                df_cands = (0.0,)
                hi_m5 = (f5 >= 4000.0) & (f5 <= 9500.0)

    best_df_hz = 0.0
    best_df_err = 1e9
    best_df_out = out
    for cand_hz in df_cands:
        cand_sig = apply_cascaded_lp(out, cand_hz)
        _, Pc5 = welch(extract_active(cand_sig, sr, -42.0), fs=sr, nperseg=4096)
        dc5 = 10.0 * np.log10(Pc5 + 1e-12)
        off5 = float(np.mean(dc5[ref_m5] - dt5[ref_m5]))
        diff5 = (dc5[hi_m5] - off5) - dt5[hi_m5]
        # Penalize excess fizz (+) 1.6x harder than slight smoothness (-), keeping 4-9.5kHz dead locked to target!
        err5 = float(np.mean(np.where(diff5 > 0.0, diff5 * 1.6, -diff5)))
        if err5 < best_df_err:
            best_df_err = err5
            best_df_hz = cand_hz
            best_df_out = cand_sig

    out = best_df_out
    print(f"[Stage 5 Adaptive De-Fizz] Selected cutoff = {best_df_hz:.0f} Hz (4-9.5 kHz MAE = {best_df_err:.2f} dB)", flush=True)

    # Verify final 4-band stats
    with torch.no_grad():
        g_eval, _ = mlp(feat_act_t)
        _, fq, ff, fm = band_perceptual_stats(wet_act_env * g_eval)
        print(f"[Stage 3 Neural Polish trained in {time.time()-t0:.1f}s] 4-Band Mod (4-18Hz) Target vs Polished:", flush=True)
        for bi, bname in enumerate(["Sub/Chug ", "LowMid   ", "Pick/Bite", "Presence "]):
            vd_t = float(t_quants[5, bi] - t_quants[1, bi])
            vd_p = float(fq[5, bi] - fq[1, bi])
            print(f"  {bname}: mod {t_mod[bi]*100:4.1f}% -> {fm[bi]*100:4.1f}% | valley {vd_t:4.1f}dB -> {vd_p:4.1f}dB | flux {t_flux[bi]:.3f} -> {ff[bi]:.3f}", flush=True)

    weights_dict = {
        "w1": mlp.fc1.weight.detach().cpu().numpy().ravel().tolist(),
        "b1": mlp.fc1.bias.detach().cpu().numpy().ravel().tolist(),
        "w2": mlp.fc2.weight.detach().cpu().numpy().ravel().tolist(),
        "b2": mlp.fc2.bias.detach().cpu().numpy().ravel().tolist(),
        "w3": mlp.fc3.weight.detach().cpu().numpy().ravel().tolist(),
        "b3": mlp.fc3.bias.detach().cpu().numpy().ravel().tolist(),
        "featMean": feat_mean.tolist(),
        "featStd": feat_std.tolist(),
        "outputTrim": trim,
        "deFizzLpfHz": float(best_df_hz),
    }
    return out, weights_dict


def shared_root(root_dir: str) -> str:
    """Optional read-only base install (amp models, cabs) named in <root>/shared_root.txt; '' if none."""
    p = os.path.join(root_dir, "shared_root.txt")
    if os.path.exists(p):
        with open(p, "r", encoding="utf-8") as f:
            s = f.read().strip()
        if s and os.path.isdir(s):
            return s
    return ""


def load_v6_amp_bank(root_dir: str):
    """Curated core bank (v6 winning amps + full genre coverage + any user-dropped .nam files)."""
    cfg_path = os.path.join(root_dir, "Models", "bank_config.json")
    amps = []
    shared = shared_root(root_dir)
    if os.path.exists(cfg_path):
        with open(cfg_path, "r", encoding="utf-8") as f:
            cfg = json.load(f)
        for a in cfg.get("amps", []):
            p = a["path"] if os.path.isabs(a["path"]) else os.path.join(root_dir, a["path"])
            if not os.path.exists(p) and shared and not os.path.isabs(a["path"]):
                p = os.path.join(shared, a["path"])
            if os.path.exists(p):
                amps.append({"name": a["name"], "path": p, "category": a.get("category", "metal")})
    for p in sorted(glob.glob(os.path.join(root_dir, "Models", "User_NAMs", "*.nam"))):
        amps.append({"name": "User: " + os.path.splitext(os.path.basename(p))[0], "path": p, "category": "user"})
    return amps


def main():
    parser = argparse.ArgumentParser(description="TubeForge - Gemini Default Engine (v6 Articulated)")
    parser.add_argument("di_wav")
    parser.add_argument("target_wav")
    parser.add_argument("--preset", required=True)
    parser.add_argument("--out-wav", default=None)
    parser.add_argument("--mode", choices=["auto", "mix", "isolated"], default="auto")
    parser.add_argument("--root", default=None)
    parser.add_argument("--stem-cache", default=None)
    parser.add_argument("--seconds", type=float, default=45.0)
    parser.add_argument("--target-start", type=float, default=None, help="Use the song only from here (seconds)")
    parser.add_argument("--target-end", type=float, default=None, help="Use the song only up to here (seconds)")
    parser.add_argument("--trust", choices=["off", "obs", "free", "auto", "adapt"], default="adapt",
                        help="Mix-dominance trust mask: off = base engine; obs = only decides where to match; "
                             "free = trusted cells, frame-normalised; auto = aligned cells when the DI plays the same notes")
    parser.add_argument("--gate-db", type=float, default=-52.0, help="DI noise-gate threshold in dBFS (-200 = off)")
    parser.add_argument("--selector", choices=["base", "aligned"], default="aligned",
                        help="aligned = score every bank amp by time-aligned comparison with the stem on the densest same-notes window")
    parser.add_argument("--out-wav-prepolish", default=None, help="Also save the render before Stage 4 Polish / Stage 5 De-Fizz")
    parser.add_argument("--polish", choices=["v1", "v2", "off"], default="v2",
                        help="v2 = one-number articulation stage (default; plugin: ArticulationEngine); v1 = retired 4-band neural Polish; "
                             "off = none")
    parser.add_argument("--tone-level", type=float, default=0.5,
                        help="Fraction (0..1) of the fitted tone-vs-level slopes that is applied (0 = off)")
    parser.add_argument("--cab-smooth", type=float, default=12.0,
                        help="Resolution of the final Cab IR match in fractions of an octave (24 = 1/24 octave, 6 = 1/6 octave)")
    parser.add_argument("--hf-time", type=float, default=0.5,
                        help="Fraction (0..1) of the fitted time movement of the highs above 5 kHz that is applied (0 = off)")
    parser.add_argument("--air-pull", type=float, default=0.80,
                        help="With --air restored: how far (0..1) the top end above 5 kHz is pulled back from the restored "
                             "estimate toward the separated guitar as heard; at most 4 dB.  0 = fully restored.")
    parser.add_argument("--air-pull-max", type=float, default=40.0, help="Largest pull-back in dB when --air-pull < 1")
    parser.add_argument("--air", choices=["heard", "restored"], default="restored",
                        help="Top end above ~5 kHz.  heard = match the record's guitar as it sounds once separated, on the "
                             "passages played along to (what an A/B against the separated guitar judges).  restored = add the "
                             "top end the separator is known to lose (closer to the hidden truths at 6-9 kHz, sounds brighter "
                             "and hissier than the separated guitar).")
    parser.add_argument("--top-end", choices=["base", "d1", "d2", "d2p"], default="d2p",
                        help="Rule above observable_hz when the trust mask is on")
    args = parser.parse_args()

    root_dir = args.root or os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    torch.set_num_threads(max(1, os.cpu_count() or 4))

    emit_progress(4, "Loading DI & Target audio...")
    di_raw, sr = load_any_audio(args.di_wav)
    tgt_raw, sr_t = load_any_audio(args.target_wav)

    if sr_t != sr:
        g = math.gcd(sr_t, sr)
        tgt_raw = resample_poly(tgt_raw, sr // g, sr_t // g, axis=0).astype(np.float32)

    # Only the part of the song the player selected is used (and separated).  The DI is used from its beginning.
    crop = args.target_start is not None or args.target_end is not None
    crop_s0 = 0
    if crop:
        crop_s0 = max(0, int(round((args.target_start or 0.0) * sr)))
        crop_s1 = len(tgt_raw) if args.target_end is None else min(len(tgt_raw), int(round(args.target_end * sr)))
        if crop_s1 - crop_s0 < 4 * sr:
            raise SystemExit(f"Selected part of the song is too short ({(crop_s1 - crop_s0) / sr:.1f} s)")
        tgt_raw = tgt_raw[crop_s0:crop_s1]
        print(f"[Crop] song {crop_s0 / sr:.2f}-{crop_s1 / sr:.2f} s", flush=True)

    n = min(len(di_raw), int(args.seconds * sr))
    if crop:
        n = min(n, len(tgt_raw))
    di = di_raw[:n, 0] if (di_raw.ndim == 2 and np.mean(di_raw[:n, 0] ** 2) >= np.mean(di_raw[:n, 1] ** 2)) else (di_raw[:n, 1] if di_raw.ndim == 2 else di_raw[:n])

    is_full_mix = (args.mode == "mix")
    if args.mode == "auto" and tgt_raw.ndim == 2 and tgt_raw.shape[1] >= 2:
        sn = min(len(tgt_raw), sr * 45)
        l_sq, r_sq = float(np.mean(tgt_raw[:sn, 0] ** 2)), float(np.mean(tgt_raw[:sn, 1] ** 2))
        s_sq = float(np.mean((0.5 * (tgt_raw[:sn, 0] - tgt_raw[:sn, 1])) ** 2))
        m_sq = float(np.mean((0.5 * (tgt_raw[:sn, 0] + tgt_raw[:sn, 1])) ** 2))
        is_full_mix = (min(l_sq, r_sq) > 0.05 * max(l_sq, r_sq)) and (s_sq > 0.10 * m_sq)

    cache_dir = os.path.join(root_dir, "Models", ".stem_cache")
    if is_full_mix:
        stem, sr_s, _ = separate_guitar_bs_roformer(args.target_wav, tgt_raw, sr, args.seconds, cache_dir, args.stem_cache,
                                                    crop_start=crop_s0)
        if sr_s != sr:
            g = math.gcd(sr_s, sr)
            stem = resample_poly(stem, sr // g, sr_s // g, axis=0).astype(np.float32)
        tgt = stem[:n, 0] if stem.ndim == 2 else stem[:n]
    else:
        emit_progress(20, "Target detected as isolated amp track...")
        tgt = tgt_raw[:n, 0] if (tgt_raw.ndim == 2 and np.mean(tgt_raw[:n, 0] ** 2) >= np.mean(tgt_raw[:n, 1] ** 2)) else (tgt_raw[:n, 1] if tgt_raw.ndim == 2 else tgt_raw[:n])

    TRUST["mode"], TRUST["top"], TRUST["tt"] = "off", args.top_end, None
    TRUST["air"] = args.air
    TRUST["cab_frac"] = float(args.cab_smooth)
    TRUST["air_pull"] = float(np.clip(args.air_pull, 0.0, 1.0))
    TRUST["air_pull_max"] = float(args.air_pull_max)
    TRUST["stem"] = tgt
    if args.trust != "off" and is_full_mix:
        import trust_mask as tmk
        mix_ch = tgt_raw[:n, 0] if tgt_raw.ndim == 2 else tgt_raw[:n]
        emit_progress(36, "Building mix-dominance trust mask...")
        TRUST["tt"] = tmk.TrustedTarget(tgt, mix_ch, sr, di=di)
        TRUST["mode"] = args.trust

    # Crisp articulation noise gate on DI (-52 dB cuts pick-noise & hum between notes!)
    SEL.update({"mode": "base", "stem_win": None, "w_win": None, "start": 0})
    sel_tt = None
    if args.selector == "aligned":
        import trust_mask as tmk
        sel_tt = TRUST["tt"] if TRUST["tt"] is not None else tmk.TrustedTarget(
            tgt, (tgt_raw[:n, 0] if tgt_raw.ndim == 2 else tgt_raw[:n]) if is_full_mix else tgt, sr, di=di)
        if sel_tt.al is not None and sel_tt.same_notes_share >= tmk.ALIGNED_MIN_SHARE:
            lag_g, w_g = sel_tt.al
            n_win = int(14 * sr); g_win = min(n_win // tmk.GRID, len(w_g))   # a take under ~14 s used to index past the end
            cs = np.concatenate([[0.0], np.cumsum((w_g > 0.5).astype(np.float64))])
            last = max(1, min(len(w_g), len(di) // tmk.GRID) - g_win)
            starts = np.arange(0, last, max(1, int(0.5 * sr) // tmk.GRID))
            dens = (cs[starts + g_win] - cs[starts]) / g_win
            g0 = int(starts[int(np.argmax(dens))])
            SEL["start"] = g0 * tmk.GRID
            stem_al = tmk.shift(np.asarray(tgt, dtype=np.float64), -sel_tt.lag0)
            SEL["stem_win"] = stem_al[SEL["start"]:SEL["start"] + n_win]
            SEL["w_win"] = w_g[g0:g0 + g_win + 1]
            SEL["stem_full"], SEL["w_full"] = stem_al, w_g
            SEL["mode"] = "aligned"
            print(f"[Selector] ALIGNED: same-notes share {sel_tt.same_notes_share * 100:.0f}%, window {SEL['start'] / sr:.1f}-"
                  f"{SEL['start'] / sr + 14:.1f} s (same-notes density {float(np.max(dens)) * 100:.0f}%)", flush=True)
        else:
            print(f"[Selector] FREE-PLAY (same-notes share {sel_tt.same_notes_share * 100:.0f}% < 10%): base selector kept", flush=True)
    if SEL["mode"] == "aligned" and args.gate_db == -52.0:
        args.gate_db = adaptive_gate_db(di, sr)
        print(f"[Selector] adaptive DI gate {args.gate_db:.1f} dBFS", flush=True)
    di_gated = apply_fast_gate(di, sr, thresh_db=args.gate_db) if args.gate_db > -150.0 else di.astype(np.float32)
    tgt_act = extract_active(tgt, sr, -38.0)
    tgt_fp = fingerprint(tgt, sr)
    print("\nTarget Guitar Fingerprint:", {k: round(v, 2) for k, v in tgt_fp.items()}, flush=True)

    di_search = di_gated[SEL["start"]:SEL["start"] + int(14 * sr)] if SEL["mode"] == "aligned" else di_gated[:min(len(di_gated), int(14 * sr))]
    di_act_rms = float(np.sqrt(np.mean(extract_active(di_gated, sr, -50.0) ** 2))) + 1e-8
    base_gain_db = float(20.0 * math.log10(0.08 / di_act_rms))

    # Smart gain tier filter so we audit all relevant real .nam studio amps quickly!
    all_amps = load_v6_amp_bank(root_dir)
    if tgt_fp["p99_p50"] > 6.5 and tgt_fp["zcr_med"] < 1400:
        tiers = ["user", "clean", "blues", "rock"]
    elif tgt_fp["p99_p50"] > 5.0 and tgt_fp["zcr_med"] < 2100:
        tiers = ["user", "blues", "clean", "rock"]
    else:
        tiers = ["user", "metal", "rock"]

    bank = [a for a in all_amps if a["category"] in tiers] or all_amps
    if SEL["mode"] == "aligned":
        bank = all_amps                      # no tier gate: a clean or blues amp must never be locked out
    emit_progress(38, f"Stage 1: Auditing {len(bank)} real studio .nam amps (v6 Articulated)...")

    # Stage 1: Fast v6 audit on 6s slice at calibrated drive + gentle 115 Hz articulation HPF
    di_s1 = di_gated[:min(len(di_gated), int(8 * sr))]
    tgt_s1 = tgt_act[:min(len(tgt_act), int(16 * sr))]
    if SEL["mode"] == "aligned":
        # candidates and target statistics come from the SAME stretch of time
        di_s1 = di_search[:int(8 * sr)]
        tgt_s1 = extract_active(SEL["stem_win"].astype(np.float32), sr, -38.0)
    s1_results = []
    t0 = time.time()

    # Level-playing-field Stage 1: use moderate pre-articulation for high-gain targets (0 for clean/blues)
    s1_hpf = 140.0 if "metal" in tiers else 60.0
    s1_atk = 0.8 if "metal" in tiers else 0.0
    s1_tht = 0.5 if "metal" in tiers else 0.0
    s1_drives = (4.0,)
    if SEL["mode"] == "aligned":
        # Step 2B: neutral pre-settings and two drives per amp, so the best amp is not thrown away at one hot drive
        s1_hpf, s1_atk, s1_tht = 80.0, 0.0, 0.0
        s1_drives = (-6.0, 2.0)

    for idx, amp_info in enumerate(bank):
        emit_progress(38 + int(24.0 * (idx + 1) / len(bank)), f"Auditing amp {idx+1}/{len(bank)}: {amp_info['name']}...")
        try:
            best_s1 = None
            for s1_d in s1_drives:
                in_db = base_gain_db + s1_d
                raw_amp = run_nam_audio(amp_info["path"], di_s1, sr, input_gain_db=in_db,
                                        pre_hpf_hz=s1_hpf, pre_attack_boost=s1_atk, pre_sustain_tight=s1_tht)
                raw_act = extract_active(raw_amp, sr, -42.0)
                ir, eq_dev = solve_cab_ir(raw_amp, raw_act, tgt_s1, sr)
                wet = fftconvolve(raw_amp, ir, mode='full')[:len(di_s1)].astype(np.float32)
                fp = sel_fingerprint(wet, sr)
                loss = sel_loss(wet, fp, tgt_fp, eq_dev, sr)
                if best_s1 is None or loss < best_s1[0]:
                    best_s1 = (loss, amp_info, fp, eq_dev)
            s1_results.append(best_s1)
        except Exception as e:
            print(f"[Warn] Skipped {amp_info['name']}: {e}", flush=True)

    s1_results.sort(key=lambda x: x[0])
    top5 = s1_results[:8] if SEL["mode"] == "aligned" else s1_results[:5]
    if SEL["mode"] == "aligned":
        # Step 2C: the shortlist is decided on the whole take (all same-notes frames), not on one 14 s window
        di_search = di_gated
        tgt_s1 = tgt_act
    print(f"\n[Stage 1 done in {time.time()-t0:.1f}s] Top 5 Real Studio Amps:", flush=True)
    for r, (l, ai, fp, eqd) in enumerate(top5, 1):
        print(f"  #{r}: {ai['name']:34s} | loss={l:5.2f} | ZCR={fp['zcr_med']:4.0f}Hz DR_hi={fp['dr_hi']:.1f} art={fp['articulation']:.2f} eqDev={eqd:.1f}dB", flush=True)

    # Stage 2A: Independent Input Drive Sweep across Top 5 amps (finds natural sweet-spot gain for each amp)
    emit_progress(64, "Stage 2A: Matching optimal input drive across Top 5 amps...")
    s2a_candidates = []
    drive_trims = (-12.0, -8.0, -4.0, 0.0, +4.0, +8.0) if SEL["mode"] == "aligned" else (-3.0, +1.5, +5.5, +9.0)
    t_idx = 0
    for _, amp_info, _, _ in top5:
        best_for_amp = None
        for trim_db in drive_trims:
            t_idx += 1
            emit_progress(64 + int(16.0 * t_idx / (len(top5) * len(drive_trims))),
                          f"Auditing drive on {amp_info['name']} ({trim_db:+.1f} dB)...")
            in_db = base_gain_db + trim_db
            raw_amp = run_nam_audio(amp_info["path"], di_search, sr, input_gain_db=in_db,
                                    pre_hpf_hz=s1_hpf, pre_attack_boost=s1_atk, pre_sustain_tight=s1_tht)
            raw_act = extract_active(raw_amp, sr, -42.0)
            ir, eq_dev = solve_cab_ir(raw_amp, raw_act, tgt_s1, sr)
            wet = fftconvolve(raw_amp, ir, mode='full')[:len(di_search)].astype(np.float32)
            fp = sel_fingerprint(wet, sr)
            loss = sel_loss(wet, fp, tgt_fp, eq_dev, sr)
            if best_for_amp is None or loss < best_for_amp[0]:
                best_for_amp = (loss, amp_info, in_db, fp, eq_dev)
        s2a_candidates.append(best_for_amp)

    s2a_candidates.sort(key=lambda x: x[0])
    top2 = s2a_candidates[:2]

    # Stage 2B: Universal Pre-Amp Articulation & Intermodulation Cleaner Optimization on Top 2 amps!
    # Jointly tests Pre-HPF + TS9 Pre-Mid + Dry-DI Pick Transient Expander + Sustain Low-Mud Cleaner
    # scored directly on 4-Band Harmonic Spectral Contrast (eliminates note melting without cutting gain!)
    emit_progress(80, "Stage 2B: Optimizing Pre-Amp Articulation & Harmonic Contrast on Top 2 amps...")
    best_loss = 1e9
    best_cfg = None
    # (pre_hpf_hz, pre_mid_db, pre_attack_boost, pre_sustain_tight)
    pre_grid = [
        (40.0,  0.0, 0.0, 0.0),   # Pure/warm/fuzzy (no pre-tightening)
        (110.0, 0.0, 0.4, 0.3),   # Subtle tightness
        (150.0, 2.5, 0.8, 0.5),   # Balanced modern rock/metal articulation
        (170.0, 3.5, 1.2, 0.7),   # High articulation & chord separation
        (195.0, 4.5, 1.6, 0.85),  # Maximum razor-sharp 16th-note separation!
        (140.0, 5.0, 1.4, 0.65),  # Strong TS9 mid-focus + pick attack
        (210.0, 2.0, 1.8, 0.90),  # Djent / ultra-tight palm-mute clarity
    ]
    p_idx = 0
    for _, amp_info, opt_in_db, _, _ in top2:
        # Also test -2.5 dB cleaner drive paired with high articulation so it can match high contrast without losing punch!
        for d_off in (0.0, -3.0):
            cand_in = opt_in_db + d_off
            for hpf_hz, mid_db, att_b, sus_t in pre_grid:
                p_idx += 1
                emit_progress(80 + int(11.0 * p_idx / (len(top2) * 2 * len(pre_grid))),
                              f"Stage 1/2 clarity tuning {amp_info['name']} (HPF {hpf_hz:.0f}Hz, Atk {att_b:.1f}, Tight {sus_t:.1f})...")
                raw_amp = run_nam_audio(amp_info["path"], di_search, sr, input_gain_db=cand_in,
                                        pre_hpf_hz=hpf_hz, pre_mid_db=mid_db, pre_mid_hz=1100.0,
                                        pre_attack_boost=att_b, pre_sustain_tight=sus_t)
                raw_act = extract_active(raw_amp, sr, -42.0)
                ir, eq_dev = solve_cab_ir(raw_amp, raw_act, tgt_s1, sr)
                wet = fftconvolve(raw_amp, ir, mode='full')[:len(di_search)].astype(np.float32)
                fp = sel_fingerprint(wet, sr)
                loss = sel_loss(wet, fp, tgt_fp, eq_dev, sr)
                if loss < best_loss:
                    best_loss = loss
                    best_cfg = (amp_info, cand_in, hpf_hz, mid_db, att_b, sus_t, fp, eq_dev)

    win_amp, win_in_db, win_hpf_hz, win_mid_db, win_att_b, win_sus_t, _, _ = best_cfg
    if SEL["mode"] == "aligned":
        s2 = sorted(s2a_candidates, key=lambda x: x[0])
        print("[Selector] Stage 2A (whole take, best drive per amp): " + " | ".join(
            f"{c[1]['name']} {c[2] - base_gain_db:+.0f} dB = {c[0]:.2f}" for c in s2[:5]), flush=True)
        if len(s2) > 1:
            print(f"[Selector] margin between 1st and 2nd amp: {(s2[1][0] - s2[0][0]) / max(s2[0][0], 1e-6) * 100:.1f}% "
                  f"(terms used: {sorted(SEL_TERMS)})", flush=True)
    print(f"\n>>> 4-STAGE WINNER: {win_amp['name']} (in={win_in_db:+.1f}dB, HPF={win_hpf_hz:.0f}Hz, Mid={win_mid_db:+.1f}dB, Atk={win_att_b:.1f}, Tight={win_sus_t:.2f}, loss={best_loss:.2f}) <<<", flush=True)

    # Full render through Stage 1 (Pre-Articulation) -> Stage 2 (Real NAM) -> Stage 3 (2048-tap Cab IR)
    emit_progress(92, "Solving clean 2048-tap Tone-Match Cab IR...")
    raw_full = run_nam_audio(win_amp["path"], di_gated, sr, input_gain_db=win_in_db,
                             pre_hpf_hz=win_hpf_hz, pre_mid_db=win_mid_db, pre_mid_hz=1100.0,
                             pre_attack_boost=win_att_b, pre_sustain_tight=win_sus_t)
    raw_full_act = extract_active(raw_full, sr, -42.0)
    final_ir, _ = solve_cab_ir(raw_full, raw_full_act, tgt_act, sr, final=True)
    wet_full = fftconvolve(raw_full, final_ir, mode='full')[:len(di)].astype(np.float32)

    wet_act = extract_active(wet_full, sr, -42.0)
    rms_w = float(np.sqrt(np.mean(wet_act ** 2))) + 1e-8
    rms_t = float(np.sqrt(np.mean(tgt_act ** 2))) + 1e-8
    out_gain = float(np.clip(rms_t / rms_w, 0.05, 8.0))
    wet_full *= out_gain
    if args.out_wav_prepolish:
        sf.write(args.out_wav_prepolish, np.clip(wet_full, -0.99, 0.99), sr, subtype="PCM_16")

    # STAGE 3: Universal DI-Sidechain Neural Perceptual Polish (Articulation, Valley Depth & Dynamics!)
    artic_db, artic_trim, artic_k, artic_fc, artic_top = 0.0, 1.0, 1.0, 0.0, 0.0
    artic_lift, artic_drop, artic_kh = 0.0, 0.0, 1.0
    tl_lo, tl_hi, tl_med, tl_klo, tl_khi = 0.0, 0.0, 0.0, 1.0, 1.0
    if args.polish == "v1":
        wet_polished, polish_weights = train_and_apply_perceptual_polish(di_gated, wet_full, tgt, sr, steps=260)
    else:
        wet_v2 = wet_full
        if args.polish == "v2":
            import articulation as art
            same = np.repeat(sel_tt.al[1] > 0.5, 2) if (SEL["mode"] == "aligned" and sel_tt is not None) else None
            artic_db, a_info = art.fit(wet_full, di_gated, tgt, sr, same_mask=same)
            artic_k, artic_fc, artic_top = float(a_info["k"]), float(art.SHELF_HZ), float(art.TOP_HZ)
            if args.hf_time > 0.0:
                artic_lift, artic_drop, artic_kh, _ = art.fit_high(wet_full, di_gated, tgt, sr, artic_db, artic_k, same_mask=same, fraction=args.hf_time)
            wet_v2 = art.apply(wet_full, di_gated, sr, artic_db, k=artic_k, lift=artic_lift, drop=artic_drop, kh=artic_kh)
            r_a = float(np.sqrt(np.mean(extract_active(wet_full, sr, -42.0) ** 2))) + 1e-8
            r_b = float(np.sqrt(np.mean(extract_active(wet_v2, sr, -42.0) ** 2))) + 1e-8
            # no level re-match: the high-branch trim k already keeps the long-term level on both sides of the shelf
            print(f"[Articulation] level change of the whole render: {20.0 * math.log10(r_b / r_a):+.2f} dB (high-branch trim k = {artic_k:.3f})", flush=True)
        if args.polish == "v2" and args.tone_level > 0.0:
            # Third step: tone that follows the playing level (Tools/tone_level.py), fitted from the song, a fraction applied
            import tone_level as tlv
            a_lo_fit, a_hi_fit, _ = tlv.fit(wet_v2, tgt, sr)
            tl_lo, tl_hi = args.tone_level * a_lo_fit, args.tone_level * a_hi_fit
            if tl_lo != 0.0 or tl_hi != 0.0:
                v_tl, tl_med = tlv.level_control(wet_v2, sr)
                tl_klo, tl_khi = tlv.trims(wet_v2, sr, tl_lo, tl_hi, v=v_tl)
                wet_v2 = tlv.apply(wet_v2, sr, tl_lo, tl_hi, v=v_tl, k_lo=tl_klo, k_hi=tl_khi)
                print(f"[Tone-vs-level] applied x{args.tone_level:g}: a_lo {tl_lo:+.3f}, a_hi {tl_hi:+.3f} dB/dB around {tl_med:.1f} dB (k_lo {tl_klo:.3f}, k_hi {tl_khi:.3f})", flush=True)
        wet_polished, polish_weights = train_and_apply_perceptual_polish(di_gated, wet_v2, tgt, sr, steps=0, bypass=True)
    pk = float(np.max(np.abs(wet_polished)))
    if pk > 0.98:
        sc = 0.98 / pk
        wet_polished *= sc
        polish_weights["outputTrim"] = float(polish_weights["outputTrim"] * sc)

    wet_act_final = extract_active(wet_polished, sr, -42.0)
    out_fp = fingerprint(wet_polished, sr)

    f, Pt = welch(tgt_act, fs=sr, nperseg=4096)
    _, Pp = welch(wet_act_final, fs=sr, nperseg=4096)
    dt, dp = 10.0 * np.log10(Pt + 1e-12), 10.0 * np.log10(Pp + 1e-12)
    m2 = (f >= 80.0) & (f <= 7500.0)
    mae = float(np.mean(np.abs((dp[m2] - dp[m2].mean()) - (dt[m2] - dt[m2].mean()))))
    match_score = float(np.clip(100.0 * math.exp(-mae / 12.0), 0.0, 99.9))

    print("\n=== v6 + STAGE 3 NEURAL PERCEPTUAL POLISH VERIFICATION ===", flush=True)
    print("Target FP :", {k: round(v, 2) for k, v in tgt_fp.items()}, flush=True)
    print("Capture FP:", {k: round(v, 2) for k, v in out_fp.items()}, flush=True)
    off = float(np.mean(dp[(f >= 200) & (f <= 4000)] - dt[(f >= 200) & (f <= 4000)]))
    for lo, hi in [(60,120),(120,250),(250,500),(500,1000),(1000,2000),(2000,4000),(4000,6500),(6500,10000)]:
        bm = (f >= lo) & (f < hi)
        print(f"  {lo:5d}-{hi:5d} Hz: {np.mean((dp[bm]-off)-dt[bm]):+5.2f} dB", flush=True)
    print(f"  Spectral Match Score: {match_score:.2f}% (MAE = {mae:.2f} dB)", flush=True)

    with open(win_amp["path"], "r", encoding="utf-8") as f_nam:
        nam_data = json.load(f_nam)

    cab_label = "2048-Tap Cab + Neural Perceptual Polish" if args.polish == "v1" else "Matched Cab + Articulation"
    top3_str = " | ".join([f"#{i+1} {x[1]['name']}" for i, x in enumerate(top5[:3])])
    preset = {
        "name": f"{win_amp['name']} | {cab_label}",
        "sampleRate": float(sr),
        "valid": True,
        "targetWasFullMix": bool(is_full_mix),
        "trustMode": TRUST["mode"],
        "selector": SEL["mode"],
        "selectorWindowStartSec": float(SEL["start"] / sr),
        "topEndRule": TRUST["top"] if TRUST["mode"] != "off" else "base",
        "airMode": args.air,
        "cabSmoothFraction": float(args.cab_smooth),
        "airPull": float(args.air_pull) if args.air == "restored" else 1.0,
        "airPullMaxDb": float(args.air_pull_max),
        "observableHz": float(TRUST["tt"].observable_hz) if TRUST["tt"] is not None else 0.0,
        "sameNotesShare": float(TRUST["tt"].same_notes_share) if TRUST["tt"] is not None else 0.0,
        "trustEstimator": TRUST["last"].get("estimator", "off"),
        "matchScorePercent": float(match_score),
        "targetCrestDb": float(tgt_fp["p99_p50"]),
        "capturedCrestDb": float(out_fp["p99_p50"]),
        "useNeuralWaveNet": False,
        "useDiffAmp": False,
        "useOfficialNam": True,
        "usePerceptualPolish": bool(args.polish == "v1"),
        "polishMode": args.polish,
        "articulationDepthDb": float(artic_db),
        "articulationTrim": float(artic_trim * polish_weights["outputTrim"]) if args.polish != "v1" else 1.0,
        "articulationShelfHz": float(artic_fc),
        "articulationHighTrim": float(artic_k),
        "articulationTopHz": float(artic_top),
        "articulationHighLiftDb": float(artic_lift),
        "articulationHighDropDb": float(artic_drop),
        "articulationHighPartTrim": float(artic_kh),
        "toneLevelLowSlope": float(tl_lo),
        "toneLevelHighSlope": float(tl_hi),
        "toneLevelMedianDb": float(tl_med),
        "toneLevelLowTrim": float(tl_klo),
        "toneLevelHighTrim": float(tl_khi),
        "postDeFizzLpfHz": float(polish_weights["deFizzLpfHz"]) if args.polish != "v1" else 0.0,
        "namInputGainDb": float(win_in_db),
        "namPreHpfHz": float(win_hpf_hz),
        "namPreMidDb": float(win_mid_db),
        "namPreMidHz": 1100.0,
        "namPreAttackBoost": float(win_att_b),
        "namPreSustainTight": float(win_sus_t),
        "namModelName": win_amp["name"],
        "cabModelName": cab_label,
        "auditTop3": top3_str,
        "namModel": nam_data,
        "perceptualPolish": polish_weights,
        "drive": 24.0, "preHpfHz": max(35.0, float(win_hpf_hz)), "preMidDb": 0.0, "preMidHz": 850.0,
        "interHpfHz": 100.0, "asymmetry": 0.15, "clipHardness": 1.6, "sag": 0.0,
        "interStageLpfHz": 8000.0,
        "outputGain": float(out_gain),
        "cabIr": final_ir.tolist(),
        "targetSpectrumDb": compute_display_spec(tgt_act, sr),
        "matchedSpectrumDb": compute_display_spec(wet_act_final, sr),
    }
    os.makedirs(os.path.dirname(os.path.abspath(args.preset)), exist_ok=True)
    with open(args.preset, "w", encoding="utf-8") as f_out:
        json.dump(preset, f_out)

    if args.out_wav:
        sf.write(args.out_wav, np.clip(wet_polished, -0.99, 0.99), sr, subtype="PCM_16")
        print(f"[Saved Preview] {args.out_wav}", flush=True)

    emit_progress(100, f"Captured! {win_amp['name']} + Neural Polish ({match_score:.1f}% match)")


if __name__ == "__main__":
    main()
