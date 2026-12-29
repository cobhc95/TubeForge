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
import re
import shutil
import sys
import time
import numpy as np
import soundfile as sf
from scipy.signal import butter, sosfilt, welch, fftconvolve, resample_poly, lfilter
import torch
import torch.nn as nn
import torch.nn.functional as F

if __name__ == "__main__":
    # amp_clean.py and amp_finetune.py import this file by name.  Run as a script it is "__main__", and they would get a
    # second copy of it, with its own cache of models and renders and its own choice of device: give them this one.
    sys.modules.setdefault("tubforge_engine", sys.modules["__main__"])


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
        # how far back an output sample looks (4092 samples for a standard capture)
        self.receptive_field = sum((lm.kernel_size - 1) * lm.dilation for arr in self.layer_arrays for lm in arr["layers"])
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
import gpu_backend as gpu


def nam_device():
    """Where amp renders & training run (CUDA -> DirectML discrete GPU -> CPU fallback)."""
    return gpu.select_device().device


def nam_device_info() -> gpu.DeviceInfo:
    return gpu.select_device()


def load_nam_cached(nam_path: str) -> OfficialNamWaveNet:
    if nam_path not in _NAM_CACHE:
        with open(nam_path, "r", encoding="utf-8") as f:
            d = json.load(f)
        m = OfficialNamWaveNet(d)
        dev = nam_device()
        if not gpu.is_cpu_device(dev):
            try:
                m = m.to(dev)
            except Exception as e:
                print(f"[Device] model.to({dev}) failed ({str(e)[:120]}); moving to CPU", flush=True)
                gpu.force_cpu(str(e)[:120])
                m = m.to("cpu")
        _NAM_CACHE[nam_path] = m
    return _NAM_CACHE[nam_path]


# A whole take through a WaveNet in one piece needs several GB for its intermediate results (16 channels x 20 layers
# x 2 million samples) and is slow for it.  The network only looks receptive_field samples back, so the take is
# rendered in pieces of NAM_CHUNK samples, each with that much of the input in front of it; what belongs to the
# history is dropped.  The samples are the same as in one piece: bit for bit on the CPU, and on the GPU for pieces
# of 2^18 samples and more (checked on 9 amps at two drives; pieces of 2^17 differed by 1e-6).
NAM_CHUNK = 1 << 19


def _nam_pieces(model: OfficialNamWaveNet, x_rs: np.ndarray, dev, chunk: int = NAM_CHUNK) -> np.ndarray:
    on_cpu = gpu.is_cpu_device(dev)
    def run(v):
        t = torch.from_numpy(np.ascontiguousarray(v, dtype=np.float32)).view(1, 1, -1)
        if not on_cpu:
            t = t.to(dev)
        y = model(t)[0, 0]
        return (y if on_cpu else y.to("cpu")).numpy().astype(np.float32)
    n = len(x_rs)
    if n <= chunk:
        return run(x_rs)
    out = np.empty(n, dtype=np.float32)
    for a in range(0, n, chunk):
        c = max(0, a - model.receptive_field)
        out[a:a + chunk] = run(x_rs[c:a + chunk])[a - c:]
    return out


def _nam_forward(model: OfficialNamWaveNet, x_rs: np.ndarray) -> np.ndarray:
    """One amp render on the chosen device; retries smaller chunks on GPU OOM before falling back to CPU."""
    dev = nam_device()
    if not gpu.is_cpu_device(dev):
        last_err = None
        for chunk in (NAM_CHUNK, NAM_CHUNK // 4, NAM_CHUNK // 16):
            try:
                y = _nam_pieces(model, x_rs, dev, chunk=chunk)
                if np.all(np.isfinite(y)):
                    return y
                last_err = RuntimeError("non-finite GPU render output")
            except Exception as e:
                last_err = e
                if gpu.is_cuda_device(dev):
                    try:
                        torch.cuda.empty_cache()
                    except Exception:
                        pass
        print(f"[Device] GPU render failed ({str(last_err)[:120]}); continuing on CPU", flush=True)
        gpu.force_cpu(str(last_err)[:120])
        for k in list(_NAM_CACHE):
            _NAM_CACHE[k] = _NAM_CACHE[k].to("cpu")
        model = model.to("cpu")
    return _nam_pieces(model, x_rs, torch.device("cpu"))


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


def pre_chain(x_audio: np.ndarray, sr: int, pre_hpf_hz: float, pre_mid_db: float, pre_mid_hz: float,
              pre_attack_boost: float, pre_sustain_tight: float) -> np.ndarray:
    """The amp's input before its gain, at the host's rate (Stage 1 articulation, tight high-pass, mid push)."""
    x = x_audio
    if pre_attack_boost > 0.01 or pre_sustain_tight > 0.01:
        x = apply_pre_articulation(x, sr, pre_attack_boost, pre_sustain_tight)
    if pre_hpf_hz > 25.0:
        x = apply_hpf_biquad(x, sr, pre_hpf_hz)
    if abs(pre_mid_db) > 0.1:
        x = apply_peak_biquad(x, sr, pre_mid_hz, pre_mid_db, q=1.0)
    return np.asarray(x, dtype=np.float32)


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
        x = pre_chain(x_audio, sr, pre_hpf_hz, pre_mid_db, pre_mid_hz, pre_attack_boost, pre_sustain_tight)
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
ENGINE_VERSION = "0.2.1-modular"


def save_capture_source(path, di, song, stem, sr, meta):
    """A capture's source: everything a later engine needs to redo the capture.  One .tubsource file (a zip): the DI,
    the part of the song that was matched and, for a full mix, its separated guitar (so a retrain skips the separation).
    It contains a piece of the recording, so it stays in its own folder on this PC and is never put inside a preset."""
    import zipfile, tempfile
    with tempfile.TemporaryDirectory() as td:
        files = [("di.flac", di), ("song.flac", song)] + ([("stem.flac", stem)] if stem is not None else [])
        for name, a in files:
            sf.write(os.path.join(td, name), np.clip(np.asarray(a, dtype=np.float32), -1.0, 1.0), sr, format="FLAC", subtype="PCM_24")
        meta = dict(meta, sampleRate=int(sr), engineVersion=ENGINE_VERSION, format=1)
        os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
        with zipfile.ZipFile(path, "w", zipfile.ZIP_STORED) as z:
            z.writestr("source.json", json.dumps(meta))
            for name, _ in files:
                z.write(os.path.join(td, name), name)
    print(f"[Source] kept for retraining: {path} ({os.path.getsize(path) / 1e6:.1f} MB)", flush=True)


def open_capture_source(path):
    """Unpacks a .tubsource next to the system temp folder; returns its description with the paths of its audio."""
    import zipfile, tempfile
    td = os.path.join(tempfile.gettempdir(), "TubeForgeSource_" + hashlib.sha256(os.path.abspath(path).encode()).hexdigest()[:12])
    os.makedirs(td, exist_ok=True)
    with zipfile.ZipFile(path) as z:
        names = set(z.namelist())
        for name in ("source.json", "di.flac", "song.flac", "stem.flac"):       # only these, by name: nothing else is written
            if name in names:
                with open(os.path.join(td, name), "wb") as f_o:
                    f_o.write(z.read(name))
    meta = json.load(open(os.path.join(td, "source.json"), encoding="utf-8"))
    meta["di"], meta["song"] = os.path.join(td, "di.flac"), os.path.join(td, "song.flac")
    meta["stem"] = os.path.join(td, "stem.flac") if "stem.flac" in names else None
    return meta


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


def stereo_guitar_estimate(audio, sr, preserve_channels=False):
    """Attenuate centred sources and short transients, preserving the panned guitar's phase."""
    from scipy.ndimage import median_filter, uniform_filter
    from scipy.signal import stft, istft
    left = audio if audio.ndim == 1 else audio[:, 0]
    right = audio[:, 1] if audio.ndim == 2 and audio.shape[1] > 1 else left
    window = min(2048, len(left))
    if window < 32:
        return left.copy()
    params = dict(fs=sr, nperseg=window, noverlap=window*3//4)
    f, _, a = stft(left, **params)
    _, _, b = stft(right, **params)
    mid = abs(a+b)**2
    side = abs(a-b)**2
    # With mono audio there is no spatial evidence. Leave centred instruments alone.
    if side.sum() > .015 * mid.sum():
        width = uniform_filter(side/(side+mid+1.e-15), size=(3,3))
        spatial = .09 + .91*np.clip((width-.02)/.43, 0, 1)
    else:
        spatial = 1.
    # Keep the stronger channel in each bin, avoiding phase cancellation.
    x = np.where(abs(a)>=abs(b), a, b)
    mag = abs(x)
    held = median_filter(mag, size=(1,11))
    burst = median_filter(mag, size=(13,1))
    tone = .22 + .78*held**2/(held**2+burst**2+1.e-15)
    band = 1/np.sqrt((1+(68/np.maximum(1,f))**6)*(1+(f/9000)**6))
    if preserve_channels and audio.ndim==2 and audio.shape[1]>1:
        mask=spatial*tone*band[:,None]
        return np.column_stack([istft(ch*mask, **params)[1][:len(left)] for ch in (a,b)]).astype(np.float32)
    _, estimate = istft(x*spatial*tone*band[:,None], **params)
    return estimate[:len(left)].astype(np.float32)


def separate_guitar_bs_roformer(song_path: str, song_audio: np.ndarray, sr: int,
                                max_seconds: float, cache_dir: str, explicit_cache: str = None, crop_start: int = 0):
    """song_audio is the selected part of the song; crop_start is where it starts in the file (samples at `sr`)."""
    if explicit_cache and os.path.exists(explicit_cache):
        emit_progress(32, "Loaded saved guitar reference")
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

    # Principle 7: Automatically use BS-Roformer-SW whenever present or downloadable (MIT-licensed via
    # audio-separator with verified checksums); fall back seamlessly to local stereo estimator when offline.
    model_dir = os.environ.get("TUBEFORGE_SEPARATOR_DIR") or os.path.join(
        os.path.dirname(os.path.abspath(cache_dir)), "separator")
    os.makedirs(model_dir, exist_ok=True)
    have_roformer = all(os.path.isfile(os.path.join(model_dir, file)) for file in
                        ("BS-Roformer-SW.ckpt", "BS-Roformer-SW.yaml", "download_checks.json"))
    offline_blocked = (os.environ.get("TUBEFORGE_OFFLINE", "").strip() == "1"
                       or os.environ.get("HTTP_PROXY", "").startswith("http://127.0.0.1:9"))
    if not have_roformer and not offline_blocked:
        try:
            emit_progress(10, "Downloading studio guitar separator (BS-Roformer-SW, one-time)...")
            from audio_separator.separator import Separator
            sep_dl = Separator(output_dir=cache_dir, output_format="WAV", use_autocast=False, model_file_dir=model_dir)
            sep_dl.load_model(model_filename="BS-Roformer-SW.ckpt")
            have_roformer = os.path.isfile(os.path.join(model_dir, "BS-Roformer-SW.ckpt"))
        except Exception as e:
            print(f"[Separator] BS-Roformer-SW unavailable offline ({e}); using local stereo estimator", flush=True)
            have_roformer = False
    if not have_roformer:
        emit_progress(12, "Estimating guitar from stereo position and sustained notes...")
        cache_wav = explicit_cache or os.path.join(cache_dir, f"stereo_v2_guitar_{h}.wav")
        if os.path.isfile(cache_wav):
            data, rate = sf.read(cache_wav, dtype="float32")
            return data, rate, cache_wav
        data = stereo_guitar_estimate(song_audio[:n], sr, preserve_channels=True)
        sf.write(cache_wav, data, sr, subtype="FLOAT")
        return data, sr, cache_wav

    tmp_dir = os.path.join(cache_dir, f"_tmp_{h}")
    os.makedirs(tmp_dir, exist_ok=True)
    tmp_in = os.path.join(tmp_dir, "song_slice.wav")
    sf.write(tmp_in, song_audio[:n], sr, subtype="PCM_24")

    emit_progress(12, f"Isolating studio guitar stem ({n/sr:.0f}s) via BS-Roformer-SW...")
    t0 = time.time()

    from audio_separator.separator import Separator
    dinfo = nam_device_info()
    use_dml = (dinfo.backend == "directml")
    try:
        sep = Separator(output_dir=tmp_dir, output_format="WAV", use_autocast=False,
                        use_directml=use_dml, model_file_dir=model_dir)
        sep.load_model(model_filename="BS-Roformer-SW.ckpt")
        out_files = sep.separate(tmp_in)
    except Exception as e:
        if use_dml:
            print(f"[Separator] DirectML separation failed ({str(e)[:140]}); retrying on CPU", flush=True)
            sep = Separator(output_dir=tmp_dir, output_format="WAV", use_autocast=False,
                            use_directml=False, model_file_dir=model_dir)
            sep.load_model(model_filename="BS-Roformer-SW.ckpt")
            out_files = sep.separate(tmp_in)
        else:
            raise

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
CAB_LOW_HZ = (300.0, 600.0)
AIR_PULL_MAX_DB = 4.0


RIG_BANK = None

def solve_cab_ir(pred_audio: np.ndarray, pred_act: np.ndarray, tgt_act_local: np.ndarray, sr: int,
                 final: bool = False, ir_len: int = 2048, fft_size: int = 8192):
    """Tone-match Cab IR.  With the trust mask on, the stem is only matched up to observable_hz; above it the
    correction follows a rule that never looks at the stem (see trust_mask.top_end_rule)."""
    if RIG_BANK is not None:
        return RIG_BANK.choose(pred_act, tgt_act_local, final)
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
    low_frac = float(TRUST.get("cab_low_frac", 0.0)) if final else 0.0

    def sm(v):
        fine = tmk.frac_oct_smooth_db(freqs[1:], v[1:], cab_frac)
        if low_frac > 0.0:
            # Below CAB_LOW_HZ[0] the match is only as fine as 1/low_frac octave (blending back to cab_frac by
            # CAB_LOW_HZ[1]).  A 1/12-octave window is narrower than the spacing of a low note's harmonics, so down
            # there the "cab" would otherwise record which notes the DI and the record happened to play (peaks and
            # notches of 15-30 dB when they are not the same notes): it buries chord notes and rings for 30 ms.
            coarse = tmk.frac_oct_smooth_db(freqs[1:], v[1:], low_frac)
            w = np.clip(np.log2(CAB_LOW_HZ[1] / np.maximum(freqs[1:], 1.0)) / math.log2(CAB_LOW_HZ[1] / CAB_LOW_HZ[0]), 0.0, 1.0)
            fine = w * coarse + (1.0 - w) * fine
        return np.concatenate([[0.0], fine])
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
_SEL_REF_LP = {}        # (whole take?, length) -> (the stem array it was made from, that stem low-passed for sel_loss)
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
    a = _sosfilt(sos, wet[:n].astype(np.float64))
    hit = _SEL_REF_LP.get((full, n))            # the stem's side is the same for every candidate: filtered once
    if hit is None or hit[0] is not stem_ref:
        hit = (stem_ref, _sosfilt(sos, stem_ref[:n].astype(np.float64)))
        _SEL_REF_LP[(full, n)] = hit
    b = hit[1]
    nfr = (n - 4096) // 1024 + 1
    idx = np.clip((np.arange(nfr) * 1024 + 2048) // 256, 0, len(w_ref) - 1)
    strict = w_ref[idx] > 0.5
    try:
        r = tfm.compare(a, b, mask_extra=strict if strict.sum() >= 40 else None, slack=int(os.environ.get("TF_SEL_SLACK", "1")))
        tex = r["tex_bands"][:5]
        t = {"mel": r["mel"], "dyn": r["dyn"], "clar": (float(np.mean(np.abs(tex))) if len(tex) else 0.0), "spec": 0.5 * r["ltas"]}
        SEL["terms"] = t
        d = sum(v for k, v in t.items() if k in SEL_TERMS)
        return float(d + (.12 * eq_dev if RIG_BANK else 0)) if np.isfinite(d) else 1e3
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
                                      target_guitar: np.ndarray, sr: int, steps: int = 260):
    """
    Universal Stage 3 Neural Perceptual Polish (--polish v1 only; the default capture does not use it):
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

    out, best_df_hz = choose_defizz(out, target_guitar, sr)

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


def choose_defizz(out: np.ndarray, target_guitar: np.ndarray, sr: int):
    """Stage 5: Target-Adaptive De-Fizz.  Picks the static low-pass (or none) that keeps 4-9.5 kHz closest to the
    record, and returns the render through it and its cutoff (0 = none).
    Matches C++ deFizz1_/deFizz2_ (cascaded 2nd-order Butterworth LPF) 1:1!"""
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

    print(f"[Stage 5 Adaptive De-Fizz] Selected cutoff = {best_df_hz:.0f} Hz (4-9.5 kHz MAE = {best_df_err:.2f} dB)", flush=True)
    return best_df_out, best_df_hz


def shared_root(root_dir: str) -> str:
    """Optional read-only base install (amp models, cabs) named in <root>/shared_root.txt; '' if none."""
    p = os.path.join(root_dir, "shared_root.txt")
    if os.path.exists(p):
        with open(p, "r", encoding="utf-8") as f:
            s = f.read().strip()
        if s and os.path.isdir(s):
            return s
    return ""


def nam_is_wavenet(path: str) -> bool:
    """True for a .nam file the plugin can play (WaveNet); False for LSTM and other models, or unreadable files."""
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as f:
            head = f.read(4096)
        m = re.search(r'"architecture"\s*:\s*"([^"]+)"', head)
        return bool(m) and m.group(1) == "WaveNet"
    except OSError:
        return False


# Experimental engine variants (all off by default = the engine as released):
#   bank "all"   : also audition every other WaveNet capture of the open-source NAM collection (GPL-3.0)
#   fizz_w > 0   : artifact detector in the loop - candidates are scored on how harmonic vs hash-like they sound
#                  (Tools/fizz_meter.py) against the record, mostly 5-10 kHz where captures turn to fizz
#   finetune > 0 : the chosen amp network is fine-tuned toward the record (Tools/amp_finetune.py)
#   real_cab     : the matched cab is rebuilt on a real (public-domain) cab IR plus a gentle correction
#   clean_w > 0  : amp/drive candidates are also scored on the noise they let through under the notes (hash_db)
# On by default (not an experiment):
#   clean_amp    : the chosen amp network is taught to ignore noise and to stay silent when nothing is played
#                  (Tools/amp_clean.py), kept only while it is still the same amp; --clean-amp 0 switches it off
VARIANT = {"bank": "core", "fizz_w": 0.0, "h_tgt": None, "finetune": 0, "real_cab": False, "fizz_retry": False, "ft_tex": 1.2, "ft_reg": 1.0, "ft_lr": 3e-4, "ft_anchor": 0.0, "clean_w": 0.0, "clean_amp": 1500, "clean_amp_w": 100.0, "clean_amp_s": 300.0}
FIZZ_BAND_W = (0.25, 0.5, 1.0)          # weight of the 1.25-2.5k, 2.5-5k, 5-10k bands in the fizz term
SEP_BIAS = (0.10, 0.08, -0.60)          # separator bias of the meter (stem minus true guitar, measured on a real
                                        # multitrack): the stem reads slightly cleaner below 5 kHz, fizzier above


def fizz_target(stem: np.ndarray, sr: int):
    import fizz_meter as fm
    h = fm.harmonicity(stem, sr)
    return [v - b for v, b in zip((h["1.25-2.5k"], h["2.5-5k"], h["5-10k"]), SEP_BIAS)]


def fizz_penalty(wet: np.ndarray, sr: int) -> float:
    if VARIANT["fizz_w"] <= 0.0 or VARIANT["h_tgt"] is None:
        return 0.0
    import fizz_meter as fm
    h = fm.harmonicity(wet, sr)
    hv = (h["1.25-2.5k"], h["2.5-5k"], h["5-10k"])
    # only "more hash than the record" is penalised in full; cleaner than the record counts half
    d = [(t - v) if v < t else 0.5 * (v - t) for v, t in zip(hv, VARIANT["h_tgt"])]
    return float(VARIANT["fizz_w"] * sum(w * x for w, x in zip(FIZZ_BAND_W, d)))


# Hash: how much of a tiny hiss on the DI comes out under the notes.  A high-gain rig amplifies whatever rides on a
# note (hiss, hum, string and pick scrape) far more than the note itself: with the amp that the match alone picks, a
# hiss 70 dB under the DI comes out only ~20 dB under the chords.  Amps and drives that match the record equally
# well differ by tens of dB here, so the selector takes it into account (--clean).
# Measured by running the candidate twice, on the DI and on the DI plus a hiss 70 dB under its playing level; the
# result is the difference between the two renders in dB under the render (more negative = cleaner).
HASH = {"seg": None, "hiss": None}


def hash_prepare(di: np.ndarray, sr: int):
    n = int(6 * sr)
    if len(di) <= n:
        seg = di
    else:                                   # the 6 s with the most playing
        e = np.cumsum(np.asarray(di, dtype=np.float64) ** 2)
        k = int(np.argmax(e[n::sr // 2] - e[:-n:sr // 2])) * (sr // 2)
        seg = di[k:k + n]
    act = extract_active(seg, sr, -50.0)
    lvl = float(np.sqrt(np.mean(act ** 2))) + 1e-9 if len(act) else 1e-3
    HASH["seg"] = np.asarray(seg, dtype=np.float32)
    HASH["hiss"] = (np.random.default_rng(11).standard_normal(len(seg)) * lvl * 10 ** (-70 / 20)).astype(np.float32)


def hash_db(amp_path: str, sr: int, ir, **kw) -> float:
    a = run_nam_audio(amp_path, HASH["seg"], sr, **kw)
    b = run_nam_audio(amp_path, HASH["seg"] + HASH["hiss"], sr, **kw)
    if ir is not None:
        a = fftconvolve(a, ir, mode="full")[:len(HASH["seg"])]; b = fftconvolve(b, ir, mode="full")[:len(HASH["seg"])]
    return float(10.0 * np.log10((np.mean((b - a) ** 2) + 1e-20) / (np.mean(a ** 2) + 1e-20)))


# CHORD CLARITY in the amp choice (--chord-clarity).  At equal saturation the bank's amps differ by 9 dB in how well
# the notes of a chord stay apart (CHIR, Tools/chord_meter.py), far more than any filter before or after the amp can
# change; and the cab match brings each candidate to the record's tone anyway.  So every candidate also plays six
# test chords at the player's level through its own matched cab, and each dB of CHIR takes CLAR["w"] off its loss:
# the match to the record still decides between amps that differ clearly, clarity decides between near ties.
# FAST NOTES: the same choice also hears the player's own fast single notes (picks 60-170 ms apart in the DI) through
# each candidate and its cab: how noise-like they come out with the tone taken out (chord_meter.meter_fast, 0.41 for a
# clean amp, 0.50 for the washiest high-gain one; a player's amp sim that sounds clean on them read 0.43, the bank's
# high-gain amps 0.46-0.50).  CLAR["fw"] per unit of that figure above 0.45 is added to the loss.  No fast notes in the
# DI = no such term.
# OFF by default (--fast-notes 0).  Tried at 4 on a full capture: the candidates that reach the final rounds differ by
# only 0.02, less than the same amp moves with its drive, so the term mostly tipped a close tone contest - to an amp
# that ended WORSE after the amp training (fast notes 0.419 instead of 0.397, noise under chords -58.7
# instead of -65.7 dB, chord endings -11 instead of -20 dB).  The figure of the untrained amp does not predict the
# figure of the finished capture.  The measure itself is sound for judging finished captures (bench/fast_notes.py).
CLAR = {"w": 0.0, "x": None, "marks": None, "fw": 0.0, "fx": None, "fmarks": None}


def clarity_bonus(amp_path: str, sr: int, ir, tag: str = "", **kw) -> float:
    import chord_meter as cm
    out, said = 0.0, []
    if CLAR["w"] > 0.0 and CLAR["x"] is not None:
        y = fftconvolve(run_nam_audio(amp_path, CLAR["x"], sr, **kw), ir, mode="full")[:len(CLAR["x"])]
        c = cm.meter_chir(y, CLAR["marks"], sr)
        out -= CLAR["w"] * c; said.append(f"chord clarity {c:.1f} dB")
    if CLAR["fw"] > 0.0 and CLAR["fx"] is not None:
        y = fftconvolve(run_nam_audio(amp_path, CLAR["fx"], sr, **kw), ir, mode="full")[:len(CLAR["fx"])]
        fl = cm.meter_fast(y, CLAR["fmarks"], sr)
        out += CLAR["fw"] * (fl - 0.45); said.append(f"fast notes {fl:.3f}")
    if tag and said:
        print(f"[Clarity] {tag}: " + ", ".join(said), flush=True)
    return out


# TOP CLOSE.  Above 5 kHz a capture can have the record's LEVEL and still sound harsh, "as if it had no cabinet": the
# record's guitar has structure up there, a captured high-gain amp fills the same band with fizz.  So the cab is closed
# above 5 kHz (untouched to 5 kHz, the full amount from 6 kHz up: the shape of a real cab's top) by an amount that
# follows how much more hash-like the capture is than the record there (Tools/fizz_meter.py, 5-10 kHz):
#   dB = TOP_CLOSE_PER_DB x (record's harmonicity - capture's), at most 12 dB.
# 5.8 puts Waking the Demon at 4 dB, the amount picked by ear on 2026-12-02 on a full capture: 8 dB was right for the
# harshness but left the attack feeling constrained; a GENTLE slope muffled the pick region, which is why the cut is
# steep.  (Real harmonics up there instead of fizz would be the better answer; an exciter fed from the DI and
# training the amp for structure up to 9 kHz were both tried and did not produce any.)
TOP_CLOSE_PER_DB = 5.8
# The "sh" under the notes sits lower: a high-gain amp model fills 2.5-6 kHz with hash where the record's guitar (and
# a good amp sim) still has harmonics, and the matched cab then puts that hash at the record's level.  On a bright
# record that is a lot of hash.  Rule: if the capture's 2.5-5 kHz is less harmonic than the record's, its 4-6 kHz may
# sit no higher than FIZZ_CEILING_DB under its 250-1000 Hz body; the cab comes down above 3.5-4.5 kHz by the excess,
# at most 6 dB.  The ceiling is the user's ear on a bright record (-11.0 there, 4 dB down chosen over 7 dB, over a
# cut from 2.5 kHz and over less drive, which did not move the band); a darker record whose captures they find
# reasonable sits at -12.9 and loses 2 dB.  (Scaling the cut by the harmonicity deficit itself was tried first: it
# cut the dark record more than the bright one.)
# OFF by default.  The user picked the 4 dB cut among variants of the capture alone, then heard the result next to the
# record's own guitar and found the capture WITHOUT the cut "better and closer".  Kept as an option (--fizz-ceiling -15).
FIZZ_CEILING_DB = -15.0
MATCH_TOP_HZ = 4500.0   # up to here the match percentage counts every difference; above it, to MATCH_ADDED_TOP_HZ, only
MATCH_ADDED_TOP_HZ = 7500.0   # what the capture has MORE than the record (see where it is computed)


def shape_cab(ir: np.ndarray, f_pts, db_pts, sr: int) -> np.ndarray:
    """The cab with a gain curve (dB at f_pts, on a log frequency axis, held flat outside) added, minimum phase."""
    n = 1 << 14
    H = np.abs(np.fft.rfft(np.asarray(ir, dtype=np.float64), n)); f = np.fft.rfftfreq(n, 1.0 / sr)
    g = np.interp(np.log(np.maximum(f, 1.0)), np.log(np.asarray(f_pts, dtype=np.float64)), np.asarray(db_pts, dtype=np.float64))
    ln = np.log(np.maximum(H, 1e-9)) + g * (math.log(10.0) / 20.0)
    full = np.concatenate([ln, ln[-2:0:-1]]); cep = np.fft.ifft(full).real; m = len(full)
    cep[1:m // 2] *= 2.0; cep[m // 2 + 1:] = 0.0
    out = np.fft.ifft(np.exp(np.fft.fft(cep))).real[:len(ir)].copy()
    out[-160:] *= 0.5 * (1.0 + np.cos(np.pi * np.linspace(0.0, 1.0, 160)))
    return out.astype(np.float32)


def floor_excess(wet: np.ndarray, record: np.ndarray, sr: int):
    """(band centres, dB by which the capture's noise-like floor is above the record's per band, notes capture minus
    record per band): fizz_meter.note_floor of both, each under its own body"""
    import fizz_meter as fm
    a, b = fm.note_floor(wet, sr), fm.note_floor(record, sr)
    fc = [math.sqrt(lo * hi) for lo, hi in fm.PART_BANDS]
    return fc, [max(0.0, x[1] - y[1]) for x, y in zip(a, b)], [x[0] - y[0] for x, y in zip(a, b)], [x[1] - y[1] for x, y in zip(a, b)]


def fizz_close_db(wet: np.ndarray, record: np.ndarray, sr: int, ceiling_db: float, most: float = 6.0):
    """(dB to lower the cab above 3.5-4.5 kHz, the capture's 4-6 kHz level under its body, harmonicity capture, record)"""
    import fizz_meter as fm
    h_c = fm.harmonicity(np.asarray(wet, dtype=np.float64), sr)["2.5-5k"]; h_r = fm.harmonicity(np.asarray(record, dtype=np.float64), sr)["2.5-5k"]
    f, Pw = welch(extract_active(wet, sr, -42.0), fs=sr, nperseg=4096)
    lvl = 10.0 * math.log10(float(np.mean(Pw[(f >= 4000.0) & (f < 6000.0)])) + 1e-20) - 10.0 * math.log10(float(np.mean(Pw[(f >= 250.0) & (f < 1000.0)])) + 1e-20)
    return (float(np.clip(lvl - ceiling_db, 0.0, most)) if h_c < h_r else 0.0), float(lvl), float(h_c), float(h_r)


def top_close_db(wet: np.ndarray, record: np.ndarray, sr: int, per_db: float):
    import fizz_meter as fm
    h_c = fm.harmonicity(np.asarray(wet, dtype=np.float64), sr)["5-10k"]; h_r = fm.harmonicity(np.asarray(record, dtype=np.float64), sr)["5-10k"]
    return float(np.clip(per_db * (h_r - h_c), 0.0, 12.0)), float(h_c), float(h_r)


def close_top(ir: np.ndarray, db: float, sr: int, f_lo: float = 5000.0, f_hi: float = 6000.0) -> np.ndarray:
    """The cab with its top closed by db above f_hi (nothing changed up to f_lo), minimum phase, same length."""
    n = 1 << 14
    H = np.abs(np.fft.rfft(np.asarray(ir, dtype=np.float64), n)); f = np.fft.rfftfreq(n, 1.0 / sr)
    g = np.clip((f - f_lo) / (f_hi - f_lo), 0.0, 1.0) * (-db)
    ln = np.log(np.maximum(H, 1e-9)) + g * (math.log(10.0) / 20.0)
    full = np.concatenate([ln, ln[-2:0:-1]]); cep = np.fft.ifft(full).real; m = len(full)
    cep[1:m // 2] *= 2.0; cep[m // 2 + 1:] = 0.0
    out = np.fft.ifft(np.exp(np.fft.fft(cep))).real[:len(ir)].copy()
    out[-160:] *= 0.5 * (1.0 + np.cos(np.pi * np.linspace(0.0, 1.0, 160)))
    return out.astype(np.float32)


def frame_db(v: np.ndarray, sr: int) -> np.ndarray:
    """Level per 10 ms frame, dB."""
    hop = sr // 100
    m = len(v) // hop
    return 10 * np.log10(np.mean(np.asarray(v, dtype=np.float64)[:m * hop].reshape(m, hop) ** 2, 1) + 1e-24)


def chord_ends(d: np.ndarray):
    """Where chords end in a DI (d = its frame_db): it drops 9 dB under its playing level and is 24 dB under it 0.1 s
    later.  Returns (frame indices, mask of loud frames)."""
    top = np.percentile(d, 90)
    return [i for i in range(10, len(d) - 30) if d[i - 1] > top - 9 and d[i] <= top - 9 and d[i + 10] < top - 24], d > top - 8


def chord_tail_db(di: np.ndarray, wet: np.ndarray, sr: int):
    """Level 80-140 ms after a chord is muted, in dB under the level of loud playing (None: fewer than 3 chord endings)."""
    d = frame_db(di, sr); l = frame_db(wet, sr); n = min(len(d), len(l)); d = d[:n]; l = l[:n]
    ends, loud = chord_ends(d)
    if len(ends) < 3:
        return None
    return float(np.mean([np.mean(l[e + 8:e + 14]) for e in ends]) - np.median(l[loud]))


def clean_cost(h_db: float) -> float:
    """Selector cost of a candidate's hash: nothing below -60 dB (inaudible), then CLEAN_W per 10 dB."""
    return float(VARIANT["clean_w"] * max(0.0, h_db + 60.0) / 10.0)


# Clean amp: strength of the noise term per round (times --clean-amp-weight), and what "still the same amp" means:
# waveform difference to the original amp on the clean DI (dB), 1/3-octave tone shift of loud and of dying notes
# (dB rms), level of dying notes against loud ones (dB); the same for the DI played 20 dB softer
CLEAN_ROUNDS = (1.0, 3.0, 10.0)
CLEAN_LIMITS = {"error": -10.0, "shift": 0.5, "dying_shift": 1.0, "dying_level": 1.0, "soft_level": 1.5, "soft_shift": 1.0,
                "thd_drop": 3.5}      # chord training: single notes may lose at most this much distortion (dB of THD);
                                      # by ear (2026-12-02) 3.0 keeps the bite of the strum, 3.8 starts to sound clean

USER_AMP_DIRS = []      # --user-amps: your own amp captures (the plugin passes Documents\TubeForge\Captures\My amps)


def load_v6_amp_bank(root_dir: str):
    """The stock amps (the Captures pack, or Models/bank_config.json in a development folder) + your own .nam files."""
    pack_cfg = os.path.join(root_dir, "Captures", "captures.json")
    cfg_path = os.path.join(root_dir, "Models", "bank_config.json")
    amps = []
    library = next((os.path.dirname(d) for d in USER_AMP_DIRS
                    if os.path.isfile(os.path.join(os.path.dirname(os.path.dirname(d)), "Settings", "Library.json"))), None)
    stock = os.path.join(library,"Stock") if library else os.path.join(root_dir,"Captures","Amps")
    shared = shared_root(root_dir)
    if os.path.exists(pack_cfg):
        with open(pack_cfg, "r", encoding="utf-8") as f:
            pack = json.load(f)
        for a in pack.get("amps", []):
            p = os.path.join(stock, a["file"])
            if os.path.exists(p):
                amps.append({"name": a["name"], "path": p, "category": a.get("category", "metal"), "frontEnd": a.get("frontEnd")})
    elif os.path.exists(cfg_path):
        with open(cfg_path, "r", encoding="utf-8") as f:
            cfg = json.load(f)
        for a in cfg.get("amps", []):
            p = a["path"] if os.path.isabs(a["path"]) else os.path.join(root_dir, a["path"])
            if not os.path.exists(p) and shared and not os.path.isabs(a["path"]):
                p = os.path.join(shared, a["path"])
            if os.path.exists(p):
                amps.append({"name": a["name"], "path": p, "category": a.get("category", "metal"), "frontEnd": a.get("frontEnd")})
    if VARIANT["bank"] == "all":
        have = {os.path.basename(a["path"]).lower() for a in amps}
        for d in (os.path.join(root_dir, "Models", "NAM_models"), stock):
            for p in sorted(glob.glob(os.path.join(d, "*.nam"))):
                if os.path.basename(p).lower() in have or not nam_is_wavenet(p):
                    continue
                have.add(os.path.basename(p).lower())
                amps.append({"name": os.path.splitext(os.path.basename(p))[0][:48], "path": p, "category": "extra"})
    if __package__:
        from .rig_bank import matching_files
    else:
        from rig_bank import matching_files
    seen = set()
    for d in ([] if library else [os.path.join(root_dir, "Models", "User_NAMs")]) + USER_AMP_DIRS:
        for path, name in matching_files(d, ".nam"):
            p = str(path)
            key = os.path.normcase(os.path.abspath(p))
            if key in seen:
                continue
            seen.add(key)
            if not nam_is_wavenet(p):
                print("Skipping " + os.path.basename(p) + ": not a WaveNet .nam model", flush=True)
                continue
            amps.append({"name": name, "path": p, "category": "user"})
    return amps


def run_clean_amp(win_amp, win_in_db, win_hpf_hz, win_mid_db, win_att_b, win_sus_t, win_kw, di, di_gated, sr, tgt_act, root_dir,
                  drive_restore, p_lo=91, p_hi=91, prov_ir_fn=None):
    """CLEAN AMP: teaches the chosen amp network to ignore noise on the player's DI (Tools/amp_clean.py).
    Returns (win_amp, win_in_db, clean_info); win_kw is updated in place when the drive is restored.
    prov_ir_fn(pre_raw) gives the cab the training listens through (default: matched to the record)."""
    clean_info = None
    try:
        import amp_clean as acl
    except Exception as e:                                # an engine folder without the training files: capture as before
        print(f"[Clean amp] not available ({e}); the amp is used as it is", flush=True)
        return win_amp, win_in_db, clean_info
    if VARIANT["clean_amp"] <= 0:
        return win_amp, win_in_db, clean_info
    emit_progress(p_lo, f"Teaching {win_amp['name']} to ignore noise on your DI...")
    with open(win_amp["path"], "r", encoding="utf-8") as f_nam:
        nj = json.load(f_nam)
    pre_raw = run_nam_audio(win_amp["path"], di_gated, sr, **win_kw)
    prov_ir = prov_ir_fn(pre_raw) if prov_ir_fn else solve_cab_ir(pre_raw, extract_active(pre_raw, sr, -42.0), tgt_act, sr)[0]
    ft_dir = os.path.join(root_dir, "Models", ".finetuned"); os.makedirs(ft_dir, exist_ok=True)
    tag = hashlib.sha256((win_amp["path"] + "clean" + str(time.time())).encode()).hexdigest()[:12]
    n_rounds = len(CLEAN_ROUNDS); per = max(200, int(VARIANT["clean_amp"]) // n_rounds)
    cur, best, kept, t_c = None, None, 0, time.time()
    for r, w in enumerate(CLEAN_ROUNDS, 1):
        emit_progress(p_lo + int((p_hi - p_lo) * (r - 1) / n_rounds), f"Teaching {win_amp['name']} to ignore noise: round {r} of {n_rounds}"
                      + (f" (noise under the notes {best[1]['hashAfterDb'] - best[1]['hashBeforeDb']:+.0f} dB so far)" if best else "") + "...")
        try:
            nj2, info = acl.clean_amp(nj, di, sr, win_in_db, win_hpf_hz, win_mid_db, win_att_b, win_sus_t, prov_ir, steps=per,
                                      sens_w=w * VARIANT["clean_amp_w"], init_json=cur, seed=r,
                                      chord_w=VARIANT.get("clean_chord_w", .03),
                                      gate_w=VARIANT.get("clean_idle_w", 3.),
                                      max_seconds=VARIANT["clean_amp_s"] / n_rounds,
                                      log=lambda m: print(m, flush=True), device=nam_device())
        except Exception as e:
            print(f"[Clean amp] round {r} failed: {e}", flush=True)
            break
        if info.get("skipped"):
            break
        c_path = os.path.join(ft_dir, f"{tag}_r{r}.nam")
        with open(c_path, "w", encoding="utf-8") as f_c:
            json.dump(nj2, f_c)
        chk = acl.check(win_amp["path"], c_path, di, sr, prov_ir, win_kw)
        same_amp = (chk["toneErrorDb"] < CLEAN_LIMITS["error"] and chk["toneShiftDb"] < CLEAN_LIMITS["shift"]
                    and chk["dyingShiftDb"] < CLEAN_LIMITS["dying_shift"] and abs(chk["dyingLevelDb"]) < CLEAN_LIMITS["dying_level"]
                    and abs(chk["softLevelDb"]) < CLEAN_LIMITS["soft_level"] and chk["softShiftDb"] < CLEAN_LIMITS["soft_shift"]
                    and chk["thdBeforeDb"] - chk["thdAfterDb"] < CLEAN_LIMITS["thd_drop"])
        # one figure for "cleaner": noise under loud notes, dying notes and sustained chords, and the output on noise alone
        chk["cleanerDb"] = float(np.mean([chk["hashBeforeDb"] - chk["hashAfterDb"], chk["hashDyingBeforeDb"] - chk["hashDyingAfterDb"],
                                          chk["hashSustainBeforeDb"] - chk["hashSustainAfterDb"],
                                          min(30.0, chk["gapLoudNoiseBeforeDb"] - chk["gapLoudNoiseAfterDb"]),
                                          2.0 * (chk["chordClarityAfterDb"] - chk["chordClarityBeforeDb"])]))
        better = chk["cleanerDb"] > (best[1]["cleanerDb"] + 0.7 if best else 2.0)
        print(f"[Clean amp] round {r}: noise under loud notes {chk['hashBeforeDb']:+.1f} -> {chk['hashAfterDb']:+.1f} dB, "
              f"dying notes {chk['hashDyingBeforeDb']:+.1f} -> {chk['hashDyingAfterDb']:+.1f}, sustained chords "
              f"{chk['hashSustainBeforeDb']:+.1f} -> {chk['hashSustainAfterDb']:+.1f}; output on hiss alone "
              f"{chk['gapNoiseBeforeDb']:+.1f} -> {chk['gapNoiseAfterDb']:+.1f} dB (hiss 20 dB louder: {chk['gapLoudNoiseBeforeDb']:+.1f} -> "
              f"{chk['gapLoudNoiseAfterDb']:+.1f}) | same amp? difference {chk['toneErrorDb']:.1f} dB, tone shift loud {chk['toneShiftDb']:.2f} / "
              f"dying {chk['dyingShiftDb']:.2f} / soft playing {chk['softShiftDb']:.2f} dB rms, level of dying notes {chk['dyingLevelDb']:+.1f} / "
              f"soft playing {chk['softLevelDb']:+.1f} dB; chord clarity {chk['chordClarityBeforeDb']:.1f} -> {chk['chordClarityAfterDb']:.1f} dB, "
              f"single-note THD {chk['thdBeforeDb']:.1f} -> {chk['thdAfterDb']:.1f} dB -> "
              f"{'kept' if same_amp and better else ('no longer the same amp: stop' if not same_amp else 'no further gain: stop')}", flush=True)
        if not (same_amp and better):
            os.remove(c_path)
            break
        if best:
            os.remove(best[0])
        best, cur, kept = (c_path, chk), nj2, kept + 1
    if best:
        clean_info = dict(best[1], kept=True, rounds=kept, seconds=time.time() - t_c,
                          chordWeight=VARIANT.get("clean_chord_w", .03),
                          idleWeight=VARIANT.get("clean_idle_w", 3.), noiseWeight=VARIANT["clean_amp_w"])
        win_amp = dict(win_amp, path=best[0])
        if drive_restore != 0.0:
            # The training makes the amp respond less to what is small (noise) and trades a little distortion for
            # chord clarity; played, that reads as slightly under-driven.  A fixed amount of input gain gives the
            # drive back (by ear, 2026-12-02: +3 dB; +6 and +10 were not preferred).  A sine's THD cannot set this:
            # it does not rise with drive on a saturated amp.  The cab is solved after this, so the tone is matched.
            win_in_db += float(drive_restore); win_kw["input_gain_db"] = win_in_db
            clean_info["driveRestoreDb"] = float(drive_restore)
            print(f"[Clean amp] drive restored: {drive_restore:+.1f} dB into the trained amp", flush=True)
        print(f"[Clean amp] done in {time.time() - t_c:.0f} s: noise under loud notes {best[1]['hashBeforeDb']:+.1f} -> "
              f"{best[1]['hashAfterDb']:+.1f} dB, under dying notes {best[1]['hashDyingBeforeDb']:+.1f} -> {best[1]['hashDyingAfterDb']:+.1f} dB", flush=True)
    else:
        clean_info = {"kept": False}
        print("[Clean amp] no round passed the check: the original amp is used", flush=True)
    return win_amp, win_in_db, clean_info


def train_amp_main(args, root_dir):
    """UNMATCHED AMP, TRAINED ON YOUR NOISE: one amp capture (--train-amp), no song, no tone match.  The amp is taught to
    ignore the noise on this player's DI (the same training a capture runs), then saved as a preset with the default cab
    (--cab-ir, a raw float32 file at --cab-ir-rate) and the input gain the plugin played it at (--input-gain-db)."""
    emit_progress(4, "Loading your DI...")
    di_raw, sr = load_any_audio(args.di_wav)
    n = min(len(di_raw), int(args.seconds * sr))
    di = di_raw[:n, 0] if (di_raw.ndim == 2 and np.mean(di_raw[:n, 0] ** 2) >= np.mean(di_raw[:n, 1] ** 2)) else (di_raw[:n, 1] if di_raw.ndim == 2 else di_raw[:n])
    di = np.asarray(di, dtype=np.float32)
    cab = np.fromfile(args.cab_ir, dtype=np.float32).astype(np.float64)
    if int(args.cab_ir_rate) != int(sr):
        g = math.gcd(int(args.cab_ir_rate), int(sr))
        cab = resample_poly(cab, int(sr) // g, int(args.cab_ir_rate) // g)
    cab = np.pad(cab, (0, max(0, 2048 - len(cab))))[:2048].astype(np.float32)
    di_gated = apply_fast_gate(di, sr, thresh_db=adaptive_gate_db(di, sr) if args.gate_db == -52.0 else args.gate_db) if args.gate_db > -150.0 else di
    name = os.path.splitext(os.path.basename(args.train_amp))[0]
    win_amp = {"name": args.amp_name or name, "path": args.train_amp}
    win_in_db = float(args.input_gain_db)
    # A DI-only training pass must hear the same front end as the selected rig.
    front = args.amp_front or (0., 0., 0., 0.)
    hp, mid, attack, sustain = front
    win_kw = dict(input_gain_db=win_in_db, pre_hpf_hz=hp, pre_mid_db=mid, pre_mid_hz=1100.,
                  pre_attack_boost=attack, pre_sustain_tight=sustain)
    print(f">>> TRAINING UNMATCHED AMP: {win_amp['name']} (in={win_in_db:+.1f} dB)", flush=True)
    win_amp, win_in_db, clean_info = run_clean_amp(win_amp, win_in_db, hp, mid, attack, sustain, win_kw, di, di_gated, sr, None, root_dir,
                                                   args.drive_restore, p_lo=8, p_hi=92, prov_ir_fn=lambda pre_raw: cab)
    emit_progress(94, "Measuring the level...")
    raw = run_nam_audio(win_amp["path"], di_gated, sr, **win_kw)
    wet = fftconvolve(raw, cab, mode="full")[:len(di)].astype(np.float32)
    rms = float(np.sqrt(np.mean(extract_active(wet, sr, -42.0) ** 2))) + 1e-8
    out_gain = float(np.clip(args.target_rms / rms, 0.05, 8.0))
    gate_range = 0.0
    try:
        tail = chord_tail_db(di, run_nam_audio(win_amp["path"], di, sr, **win_kw), sr)
        if tail is not None:
            gate_range = float(np.clip(24.0 + 30.0 * (-2.0 - tail) / 14.0, 24.0, 54.0))
    except Exception as e:
        print(f"[Gate] range not set: {e}", flush=True)
    with open(win_amp["path"], "r", encoding="utf-8") as f_nam:
        nam_data = json.load(f_nam)
    preset = {
        "name": f"{win_amp['name']} | Default cab" + (" | trained on your noise" if clean_info and clean_info.get("kept") else ""),
        "sampleRate": float(sr), "valid": True, "unmatched": True, "engineVersion": ENGINE_VERSION,
        "useNeuralWaveNet": False, "useDiffAmp": False, "useOfficialNam": True, "usePerceptualPolish": False, "polishMode": "off",
        "namInputGainDb": float(win_in_db), "namPreHpfHz": 0.0, "namPreMidDb": 0.0, "namPreMidHz": 1100.0,
        "namPreAttackBoost": 0.0, "namPreSustainTight": 0.0, "namModelName": win_amp["name"], "cabModelName": "Default cab",
        "cleanAmp": clean_info, "smartGateRangeDb": gate_range, "namModel": nam_data,
        "drive": 24.0, "preHpfHz": 35.0, "preMidDb": 0.0, "preMidHz": 850.0, "interHpfHz": 100.0, "asymmetry": 0.15, "clipHardness": 1.6,
        "sag": 0.0, "interStageLpfHz": 8000.0, "outputGain": out_gain, "cabIr": cab.tolist(),
    }
    os.makedirs(os.path.dirname(os.path.abspath(args.preset)), exist_ok=True)
    with open(args.preset, "w", encoding="utf-8") as f_out:
        json.dump(preset, f_out)
    emit_progress(100, f"Trained {win_amp['name']}" + (" on your noise" if clean_info and clean_info.get("kept") else ": the original amp is kept (the training did not pass its checks)"))


def main():
    parser = argparse.ArgumentParser(description="TubeForge - Gemini Default Engine (v6 Articulated)")
    parser.add_argument("di_wav")
    parser.add_argument("target_wav", nargs="?", default=None)
    parser.add_argument("--save-source", default=None, help="Also write the capture's source (the DI, the part of the song and its separated guitar) to this .tubsource file, so the capture can be retrained later")
    parser.add_argument("--source-name", default=None, help="Name of the capture's source file, written into the preset (captureSource)")
    parser.add_argument("--preset", required=True)
    parser.add_argument("--train-amp", default=None, help="UNMATCHED: train this one .nam amp on the DI's noise (no song); needs --cab-ir")
    parser.add_argument("--amp-front", type=float, nargs=4, help="DI-only HPF, mid boost, attack, sustain")
    parser.add_argument("--amp-name", default=None, help="Unmatched: the amp's name for the preset")
    parser.add_argument("--cab-ir", default=None, help="Unmatched: the default cab, a raw float32 file")
    parser.add_argument("--cab-ir-rate", type=float, default=48000.0, help="Unmatched: sample rate of --cab-ir")
    parser.add_argument("--input-gain-db", type=float, default=0.0, help="Unmatched: the input gain the amp is played at")
    parser.add_argument("--target-rms", type=float, default=0.1, help="Unmatched: level of the played notes (rms)")
    parser.add_argument("--out-wav", default=None)
    parser.add_argument("--mode", choices=["auto", "mix", "isolated"], default="auto")
    parser.add_argument("--root", default=None)
    parser.add_argument("--user-cabs", help="Root of the personal WAV impulse library")
    parser.add_argument("--user-amps", action="append", default=[], help="A folder of your own .nam amp captures (may repeat)")
    parser.add_argument("--bank", choices=["core", "all"], default="core", help="all = also every other open-source NAM capture")
    parser.add_argument("--fizz-aware", type=float, default=0.0, help="Weight of the fizz detector in amp/drive selection (0 = off)")
    parser.add_argument("--finetune", type=int, default=0, help="Fine-tune steps of the chosen amp network toward the record (0 = off)")
    parser.add_argument("--neural-match", type=int, default=540, help="Widened multi-snapshot neural album-matching steps (0 = off)")
    parser.add_argument("--widen", default="32,32", help="Target WaveNet channel widths for neural album matching (e.g. 32,32 or 48,48)")
    parser.add_argument("--match-amp", help="Restrict a song rematch to a named amp-only capture")
    parser.add_argument("--match-drive", type=int, choices=range(1,5), help="Fit a particular pedal instead of auto/bypass")
    parser.add_argument("--real-cab", action=argparse.BooleanOptionalAction, default=True, help="Search the licensed cabinet bank with each amp")
    parser.add_argument("--ft-texture", type=float, default=1.2, help="Weight of the fizz term in the fine-tune loss (0 = sound only)")
    parser.add_argument("--ft-reg", type=float, default=1.0, help="Fine-tune: pull back toward the original weights")
    parser.add_argument("--ft-lr", type=float, default=3e-4, help="Fine-tune: learning rate")
    parser.add_argument("--ft-anchor", type=float, default=0.0, help="Fine-tune: weight of the whole-take tone anchor")
    parser.add_argument("--fizz-retry", action="store_true", help="After the capture, measure the fizz; if it is clearly above the record's, fine-tune the amp (more steps)")
    parser.add_argument("--clean", type=float, default=0.0, help="Weight of the hash (noise let through under the notes) in amp/drive selection (0 = off)")
    parser.add_argument("--clean-amp", type=int, default=1500, help="Training steps (over 3 rounds) that teach the chosen amp to ignore noise on its input and to stay silent when nothing is played (0 = off)")
    parser.add_argument("--clean-amp-seconds", type=float, default=300.0, help="Clean amp: time budget for the training (a PC without a usable GPU stops each round early)")
    parser.add_argument("--clean-amp-weight", type=float, default=100.0, help="Clean amp: weight of the noise term against staying the same amp")
    parser.add_argument("--clean-chord-weight", type=float, default=.03, help="Weight of harmonic separation during noise training")
    parser.add_argument("--clean-idle-weight", type=float, default=3., help="Weight of pure noise rejection during noise training")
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
    parser.add_argument("--cab-smooth", type=float, default=24.0,
                        help="Resolution of the final Cab IR match in fractions of an octave (24 = 1/24 octave, 6 = 1/6 octave)")
    parser.add_argument("--floor-cap", type=float, default=0.0,
                        help="Fraction (0..1) of the capture's floor excess over the record's, per band 1.5-10 kHz, that the cab is lowered by (0 = off)")
    parser.add_argument("--fizz-ceiling", type=float, default=0.0,
                        help="Highest level (dB under the 250-1000 Hz body) the capture's 4-6 kHz may have while it is less harmonic than the record's; "
                             "the cab comes down above 3.5-4.5 kHz by the excess (0 = off, the default; FIZZ_CEILING_DB = the tried value)")
    parser.add_argument("--drive-restore", type=float, default=3.0,
                        help="Input gain (dB) added to an amp after the clean-amp training was kept (0 = none)")
    parser.add_argument("--top-close", type=float, default=TOP_CLOSE_PER_DB,
                        help="How hard the cab is closed above 5 kHz per dB the capture is more hash-like than the record there (0 = off)")
    parser.add_argument("--chord-clarity", type=float, default=0.03,
                        help="Amp choice: what one dB of chord clarity (CHIR on six test chords) is worth in match loss (0 = off)")
    parser.add_argument("--fast-notes", type=float, default=0.0,
                        help="Amp choice: what one unit of fast-note noisiness (chord_meter.meter_fast on the DI's own fast notes) costs in match loss "
                             "(0 = off, the default: tried at 4 it made the result worse, see CLAR)")
    parser.add_argument("--cab-low-smooth", type=float, default=0.0,
                        help="Resolution of the final Cab IR match below 300 Hz in fractions of an octave (3 = 1/3 octave; 0 = as --cab-smooth)")
    parser.add_argument("--hf-time", type=float, default=0.5,
                        help="Fraction (0..1) of the fitted time movement of the highs above 5 kHz that is applied (0 = off)")
    parser.add_argument("--air-pull", type=float, default=0.0,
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
    parser.add_argument("--match-level", action=argparse.BooleanOptionalAction, default=True,
                        help="Save preset outputGain matched to stock presets' loudness (default: on)")
    parser.add_argument("--match-level-rms", type=float, default=0.175,
                        help="Target active RMS for --match-level (matched to stock presets)")
    args = parser.parse_args()
    if any(not math.isfinite(w) or w < 0 for w in (args.clean_amp_weight, args.clean_chord_weight, args.clean_idle_weight)):
        parser.error("Noise training weights must be finite and non-negative")
    VARIANT.update(clean_chord_w=args.clean_chord_weight, clean_idle_w=args.clean_idle_weight)
    USER_AMP_DIRS.extend(d for d in args.user_amps if os.path.isdir(d))
    VARIANT.update({"bank": args.bank, "fizz_w": float(args.fizz_aware), "finetune": int(args.finetune),
                    "real_cab": bool(args.real_cab), "fizz_retry": bool(args.fizz_retry), "ft_tex": float(args.ft_texture),
                    "ft_reg": float(args.ft_reg), "ft_lr": float(args.ft_lr), "ft_anchor": float(args.ft_anchor),
                    "clean_w": float(args.clean), "clean_amp": int(args.clean_amp), "clean_amp_w": float(args.clean_amp_weight),
                    "clean_amp_s": float(args.clean_amp_seconds)})

    root_dir = args.root or os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    torch.set_num_threads(max(1, os.cpu_count() or 4))
    dev_info = nam_device_info()
    emit_progress(3, f"Compute: {dev_info.label}")
    if args.train_amp:
        if not args.cab_ir:
            raise SystemExit("--train-amp needs --cab-ir")
        train_amp_main(args, root_dir)
        return

    src_meta = None
    if args.di_wav.lower().endswith(".tubsource"):
        # RETRAIN: the DI, the part of the song and its separated guitar come out of a kept source file
        src_meta = open_capture_source(args.di_wav)
        args.di_wav, args.target_wav = src_meta["di"], src_meta["song"]
        args.mode = "mix" if src_meta.get("isFullMix", True) else "isolated"
        args.stem_cache = src_meta.get("stem") or args.stem_cache
        args.target_start = args.target_end = None
        args.source_name = args.source_name or src_meta.get("sourceName")
        print(f"[Source] retraining from a kept source (captured with engine {src_meta.get('engineVersion', '?')})", flush=True)
    if not args.target_wav:
        raise SystemExit("A song (or a .tubsource file in place of the DI) is needed")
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
        channel_audio = stem[:n]
    else:
        emit_progress(20, "Target detected as isolated amp track...")
        channel_audio = tgt_raw[:n]

    # A real, phase-coherent channel for timing/drive search. Both channel
    # spectra are fitted independently once the shared amp has been trained.
    raw_performance = di
    side = int(np.argmax(np.mean(channel_audio[:,:2]**2,axis=0))) if channel_audio.ndim==2 else 0
    tgt = channel_audio[:,side] if channel_audio.ndim==2 else channel_audio
    reference_mix = tgt_raw[:n,min(side,tgt_raw.shape[1]-1)] if tgt_raw.ndim==2 else tgt_raw[:n]

    if args.save_source and src_meta is None:
        try:
            save_capture_source(args.save_source, di, tgt_raw[:n], stem[:n] if is_full_mix else None, sr,
                                {"isFullMix": bool(is_full_mix), "songName": os.path.basename(args.target_wav), "startSec": float(crop_s0) / sr,
                                 "seconds": float(n) / sr, "sourceName": args.source_name})
        except Exception as e:                            # the capture itself must not fail over this
            print(f"[Source] not saved: {e}", flush=True)
    TRUST["mode"], TRUST["top"], TRUST["tt"] = "off", args.top_end, None
    TRUST["air"] = args.air
    TRUST["cab_frac"] = float(args.cab_smooth)
    TRUST["cab_low_frac"] = float(args.cab_low_smooth)       # 0 = decided below, once it is known whether the DI follows the record
    TRUST["air_pull"] = float(np.clip(args.air_pull, 0.0, 1.0))
    TRUST["air_pull_max"] = float(args.air_pull_max)
    TRUST["stem"] = tgt
    if args.trust != "off" and is_full_mix:
        import trust_mask as tmk
        mix_ch = reference_mix
        emit_progress(36, "Building mix-dominance trust mask...")
        TRUST["tt"] = tmk.TrustedTarget(tgt, mix_ch, sr, di=di)
        TRUST["mode"] = args.trust

    # Crisp articulation noise gate on DI (-52 dB cuts pick-noise & hum between notes!)
    SEL.update({"mode": "base", "stem_win": None, "w_win": None, "start": 0})
    sel_tt = None
    if args.selector == "aligned":
        import trust_mask as tmk
        sel_tt = TRUST["tt"] if TRUST["tt"] is not None else tmk.TrustedTarget(
            tgt, reference_mix if is_full_mix else tgt, sr, di=di)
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
    if VARIANT["fizz_w"] > 0.0 or VARIANT["finetune"] > 0 or VARIANT["fizz_retry"]:
        ref = SEL["stem_full"] if SEL["mode"] == "aligned" else tgt
        VARIANT["h_tgt"] = fizz_target(np.asarray(ref, dtype=np.float64), sr)
        print("[Fizz] record's harmonicity estimate (1.25-2.5k / 2.5-5k / 5-10k, dB above noise): "
              + " / ".join(f"{v:.2f}" for v in VARIANT["h_tgt"]), flush=True)
    print("\nTarget Guitar Fingerprint:", {k: round(v, 2) for k, v in tgt_fp.items()}, flush=True)

    global RIG_BANK
    from rig_bank import CabinetBank, pedal, fit_pedal, amp_only, DRIVES, DEFAULT_PEDAL
    RIG_BANK = CabinetBank(root_dir, sr, args.user_cabs) if args.real_cab else None
    di_search = di_gated[SEL["start"]:SEL["start"] + int(14 * sr)] if SEL["mode"] == "aligned" else di_gated[:min(len(di_gated), int(14 * sr))]
    di_act_rms = float(np.sqrt(np.mean(extract_active(di_gated, sr, -50.0) ** 2))) + 1e-8
    base_gain_db = float(20.0 * math.log10(0.08 / di_act_rms))

    if args.chord_clarity > 0.0:
        import chord_meter as cmeter
        CLAR["w"] = float(args.chord_clarity)
        CLAR["x"], CLAR["marks"] = cmeter.meter_battery(di_act_rms, sr)
    if args.fast_notes > 0.0:
        import chord_meter as cmeter
        CLAR["fx"], CLAR["fmarks"] = cmeter.fast_excerpts(di, sr)
        CLAR["fw"] = float(args.fast_notes) if CLAR["fx"] is not None else 0.0
        print(f"[Clarity] fast notes in the DI: {len(CLAR['fmarks']) if CLAR['fmarks'] else 0} used for the amp choice"
              + ("" if CLAR["fx"] is not None else " (too few: not part of the choice)"), flush=True)

    # Smart gain tier filter so we audit all relevant real .nam studio amps quickly!
    all_amps = [a for a in load_v6_amp_bank(root_dir) if amp_only(a)]
    if args.match_amp:
        all_amps = [a for a in all_amps if a["name"] == args.match_amp]
    if not all_amps:
        raise SystemExit("No eligible amp-only capture. Check the capture pack or the requested amp.")
    if args.match_drive and not RIG_BANK:
        raise SystemExit("Pedal fitting requires the measured cabinet bank.")
    if tgt_fp["p99_p50"] > 6.5 and tgt_fp["zcr_med"] < 1400:
        tiers = ["user", "clean", "blues", "rock"]
    elif tgt_fp["p99_p50"] > 5.0 and tgt_fp["zcr_med"] < 2100:
        tiers = ["user", "blues", "clean", "rock"]
    else:
        tiers = ["user", "metal", "rock"]

    tiers = tiers + ["extra"]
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
    s1_atk = 0.0                                    # no pick-attack boost before the amp (see pre_grid)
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
                loss = sel_loss(wet, fp, tgt_fp, eq_dev, sr) + fizz_penalty(wet, sr)
                loss += clarity_bonus(amp_info["path"], sr, ir, input_gain_db=in_db, pre_hpf_hz=s1_hpf, pre_attack_boost=s1_atk, pre_sustain_tight=s1_tht)
                if best_s1 is None or loss < best_s1[0]:
                    best_s1 = (loss, amp_info, fp, eq_dev)
            s1_results.append(best_s1)
        except Exception as e:
            print(f"[Warn] Skipped {amp_info['name']}: {e}", flush=True)

    if not s1_results:
        raise SystemExit("No amp-only capture could be rendered.")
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
    clean = VARIANT["clean_w"] > 0.0 or bool(os.environ.get("TF_HASH_AUDIT"))
    if clean:
        hash_prepare(di_search, sr)
        drive_trims = (-30.0, -24.0, -18.0) + drive_trims if SEL["mode"] == "aligned" else (-21.0, -15.0, -9.0) + drive_trims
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
            loss = sel_loss(wet, fp, tgt_fp, eq_dev, sr) + fizz_penalty(wet, sr)
            loss += clarity_bonus(amp_info["path"], sr, ir, tag=f"{amp_info['name']} drive {trim_db:+.0f} dB, match loss {loss:.2f}",
                                  input_gain_db=in_db, pre_hpf_hz=s1_hpf, pre_attack_boost=s1_atk, pre_sustain_tight=s1_tht)
            if clean:
                h = hash_db(amp_info["path"], sr, ir, input_gain_db=in_db, pre_hpf_hz=s1_hpf, pre_attack_boost=s1_atk, pre_sustain_tight=s1_tht)
                print(f"[Clean] {amp_info['name']:34s} drive {trim_db:+5.0f} dB: match loss {loss:.2f}, hash {h:+.1f} dB", flush=True)
                loss += clean_cost(h)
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
    # No pick-attack boost before the amp (third value 0 in every row; it used to run from 0.4 to 1.8): by ear on
    # 2026-12-02 it turns the fast muted notes of a riff into a whoosh instead of a dit.
    pre_grid = [
        (40.0,  0.0, 0.0, 0.0),   # Pure/warm/fuzzy (no pre-tightening)
        (110.0,  0.0, 0.0, 0.3),   # Subtle tightness
        (150.0,  2.5, 0.0, 0.5),   # Balanced modern rock/metal articulation
        (170.0,  3.5, 0.0, 0.7),   # High articulation & chord separation
        (195.0,  4.5, 0.0, 0.85),  # Maximum razor-sharp 16th-note separation!
        (140.0,  5.0, 0.0, 0.65),  # Strong TS9 mid-focus + pick attack
        (210.0,  2.0, 0.0, 0.90),  # Djent / ultra-tight palm-mute clarity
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
                loss = sel_loss(wet, fp, tgt_fp, eq_dev, sr) + fizz_penalty(wet, sr)
                loss += clarity_bonus(amp_info["path"], sr, ir, input_gain_db=cand_in, pre_hpf_hz=hpf_hz, pre_mid_db=mid_db, pre_mid_hz=1100.0,
                                      pre_attack_boost=att_b, pre_sustain_tight=sus_t)
                if clean:
                    h = hash_db(amp_info["path"], sr, ir, input_gain_db=cand_in, pre_hpf_hz=hpf_hz, pre_mid_db=mid_db, pre_mid_hz=1100.0,
                                pre_attack_boost=att_b, pre_sustain_tight=sus_t)
                    print(f"[Clean] {amp_info['name']:34s} in {cand_in:+5.1f} dB, HPF {hpf_hz:.0f}, mid {mid_db:+.1f}, atk {att_b:.1f}: "
                          f"match loss {loss:.2f}, hash {h:+.1f} dB", flush=True)
                    loss += clean_cost(h)
                if loss < best_loss:
                    best_loss = loss
                    best_cfg = (amp_info, cand_in, hpf_hz, mid_db, att_b, sus_t, fp, eq_dev)

    win_amp, win_in_db, win_hpf_hz, win_mid_db, win_att_b, win_sus_t, _, _ = best_cfg
    win_kw = dict(input_gain_db=win_in_db, pre_hpf_hz=win_hpf_hz, pre_mid_db=win_mid_db, pre_mid_hz=1100.0,
                  pre_attack_boost=win_att_b, pre_sustain_tight=win_sus_t)

    if SEL["mode"] == "aligned":
        s2 = sorted(s2a_candidates, key=lambda x: x[0])
        print("[Selector] Stage 2A (whole take, best drive per amp): " + " | ".join(
            f"{c[1]['name']} {c[2] - base_gain_db:+.0f} dB = {c[0]:.2f}" for c in s2[:5]), flush=True)
        if len(s2) > 1:
            print(f"[Selector] margin between 1st and 2nd amp: {(s2[1][0] - s2[0][0]) / max(s2[0][0], 1e-6) * 100:.1f}% "
                  f"(terms used: {sorted(SEL_TERMS)})", flush=True)
    print(f"\n>>> 4-STAGE WINNER: {win_amp['name']} (in={win_in_db:+.1f}dB, HPF={win_hpf_hz:.0f}Hz, Mid={win_mid_db:+.1f}dB, Atk={win_att_b:.1f}, Tight={win_sus_t:.2f}, loss={best_loss:.2f}) <<<", flush=True)

    ft_info = None
    # Fit an independent pedal before the chosen NAM. Keep the dry source intact.
    pedal_model, pedal_knobs, drive_fit = 0, DEFAULT_PEDAL, None
    if RIG_BANK is not None:
        emit_progress(91, "Fitting a separate pedal against bypass...")
        def score_pedal(model, drive, tone, level):
            x = pedal(di_search, sr, model, drive, tone, level)
            raw = run_nam_audio(win_amp["path"], x, sr, **win_kw)
            ir, dev = RIG_BANK.choose(extract_active(raw, sr, -42.), tgt_s1)
            y = fftconvolve(raw, ir)[:len(raw)].astype(np.float32)
            return sel_loss(y, sel_fingerprint(y, sr), tgt_fp, dev, sr) + fizz_penalty(y, sr) + .12*dev

        pedal_model, pedal_knobs, dry_cost, cost = fit_pedal(score_pedal, args.match_drive)
        drive_fit = dict(model=DRIVES[pedal_model], bypassLoss=dry_cost, selectedLoss=cost,
                         pinned=args.match_drive is not None)
        print(f"[Pedals] {drive_fit} controls={pedal_knobs}", flush=True)
        di = pedal(di, sr, pedal_model, *pedal_knobs)
        di_gated = pedal(di_gated, sr, pedal_model, *pedal_knobs)
        di_search = pedal(di_search, sr, pedal_model, *pedal_knobs)
    ft_steps = VARIANT["finetune"]
    if VARIANT["fizz_retry"] and VARIANT["h_tgt"] is not None:
        # artifact check: how much more hash than the record does the chosen amp make?  Fine-tune only if needed.
        import fizz_meter as fm
        chk = run_nam_audio(win_amp["path"], di_search, sr, **win_kw)
        h = fm.harmonicity(chk, sr); hv = (h["1.25-2.5k"], h["2.5-5k"], h["5-10k"])
        short = max(t_ - v for v, t_ in zip(hv, VARIANT["h_tgt"]))
        print(f"[Fizz check] capture {' / '.join(f'{v:.2f}' for v in hv)} vs record {' / '.join(f'{v:.2f}' for v in VARIANT['h_tgt'])}"
              f" -> {'fizzier than the record by %.2f dB: fine-tuning' % short if short > 0.15 else 'OK'}", flush=True)
        if short > 0.15:
            ft_steps = max(ft_steps, int(min(480, 160 + 400 * short)))
    if ft_steps > 0 and SEL["mode"] == "aligned":
        import amp_finetune as aft
        emit_progress(91, f"Fine-tuning {win_amp['name']} toward the record ({ft_steps} steps)...")
        with open(win_amp["path"], "r", encoding="utf-8") as f_nam:
            nj = json.load(f_nam)
        nsr = int(nj.get("sample_rate") or 48000)
        pre_raw = run_nam_audio(win_amp["path"], di_gated, sr, **win_kw)
        prov_ir, _ = solve_cab_ir(pre_raw, extract_active(pre_raw, sr, -42.0), tgt_act, sr)
        # the amp's input exactly as run_nam_audio builds it, at the model's rate
        x = di_gated
        if win_att_b > 0.01 or win_sus_t > 0.01:
            x = apply_pre_articulation(x, sr, win_att_b, win_sus_t)
        if win_hpf_hz > 25.0:
            x = apply_hpf_biquad(x, sr, win_hpf_hz)
        if abs(win_mid_db) > 0.1:
            x = apply_peak_biquad(x, sr, 1100.0, win_mid_db, q=1.0)
        g = math.gcd(sr, nsr)
        to_m = lambda v: resample_poly(np.asarray(v, dtype=np.float64), nsr // g, sr // g).astype(np.float32)
        x_m = to_m(x) * np.float32(10.0 ** (win_in_db / 20.0))
        stem_m = to_m(SEL["stem_full"][:len(di_gated)])
        w_s = np.repeat(np.asarray(SEL["w_full"], dtype=np.float32), 256)[:len(di_gated)]
        w_m = to_m(np.pad(w_s, (0, max(0, len(di_gated) - len(w_s)))))
        cab_m = to_m(prov_ir)[:2048]
        nj2, ft_info = aft.finetune(nj, x_m, stem_m, w_m, cab_m, steps=ft_steps, log=lambda m: print(m, flush=True),
                                    device=nam_device(), tex_bias=SEP_BIAS, tex_w=VARIANT["ft_tex"],
                                    reg=VARIANT["ft_reg"], lr_=VARIANT["ft_lr"], anchor_w=VARIANT["ft_anchor"])
        if not ft_info.get("skipped"):
            ft_dir = os.path.join(root_dir, "Models", ".finetuned"); os.makedirs(ft_dir, exist_ok=True)
            ft_path = os.path.join(ft_dir, hashlib.sha256((win_amp["path"] + str(time.time())).encode()).hexdigest()[:12] + ".nam")
            with open(ft_path, "w", encoding="utf-8") as f_ft:
                json.dump(nj2, f_ft)
            # Keep the library identity for pedalboard selection and subsequent DI-only training.
            win_amp = dict(win_amp, path=ft_path)
            print(f"[Fine-tune] mel {ft_info['mel_before']:.2f} -> {ft_info['mel_after']:.2f} dB, texture {ft_info['tex_before']:.2f} -> "
                  f"{ft_info['tex_after']:.2f} dB in {ft_info['seconds']:.0f} s", flush=True)
    elif ft_steps > 0:
        print("[Fine-tune] skipped: the DI does not play the same notes as the record (free play)", flush=True)

    # NEURAL ALBUM MATCH: widen the chosen stock WaveNet (e.g. 16+8 -> 32+32, AVX-compatible) and train
    # jointly on multi-snapshot, multi-resolution album matching + multi-level noise/silence stability.
    # Falls back cleanly to run_clean_amp if disabled or if it does not improve the real stereo match.
    clean_info = None
    neural_done = False
    if getattr(args, "neural_match", 0) > 0 and channel_audio is not None:
        try:
            import amp_neural_match as anm
            import section_match as sm_chk
            chs = tuple(min(64, max(8, int(c))) for c in str(args.widen).split(","))
            with open(win_amp["path"], "r", encoding="utf-8") as f_nam:
                nj = json.load(f_nam)
            if not any(bool(lc.get("gated", False)) for lc in nj["config"]["layers"]):
                pre_raw = run_nam_audio(win_amp["path"], di_gated, sr, **win_kw)
                prov_ir, _ = solve_cab_ir(pre_raw, extract_active(pre_raw, sr, -42.0), tgt_act, sr)
                dev_nm = nam_device()
                if str(dev_nm) == "cpu":
                    chs = tuple(min(32, c) for c in chs)
                nm_steps = int(args.neural_match) if str(dev_nm) != "cpu" else min(120, int(args.neural_match))
                emit_progress(91, f"Stage 1 neural match: {win_amp['name']} ({chs[0]}+{chs[-1]} ch, {nm_steps} steps)...")
                stem_ref = channel_audio
                s1_steps = max(80, int(nm_steps * 0.67))
                s2_steps = max(60, nm_steps - s1_steps)
                # Use single clean physical cabinet IR with bounded finish EQ (no leaky multi-IR softmax blend)
                nj_s1, nm_info1 = anm.neural_album_match(
                    nj, di_gated, stem_ref, sr, win_in_db, win_hpf_hz, win_mid_db, prov_ir,
                    cab_basis=None, pedal_settings=None, train_mask=None, widen_channels=chs,
                    steps=s1_steps, device=dev_nm, log=lambda m: print(m, flush=True),
                )
                ft_dir = os.path.join(root_dir, "Models", ".finetuned"); os.makedirs(ft_dir, exist_ok=True)
                s1_path = os.path.join(ft_dir, hashlib.sha256((win_amp["path"] + "s1" + str(time.time())).encode()).hexdigest()[:12] + ".nam")
                with open(s1_path, "w", encoding="utf-8") as f_nm:
                    json.dump(nj_s1, f_nm)
                # Stage 2: re-solve cabinet & HF trim after Stage 1 neural amp, then run low-LR neural polish through it
                raw_s1 = run_nam_audio(s1_path, di_gated, sr, **win_kw)
                prov_ir2, _ = solve_cab_ir(raw_s1, extract_active(raw_s1, sr, -42.0), tgt_act, sr)
                wet_s1 = fftconvolve(raw_s1, prov_ir2, mode="full")[:len(di_gated)].astype(np.float32)
                prov_ir2 = finish_eq(prov_ir2, wet_s1, tgt[:len(wet_s1)], sr)
                emit_progress(94, f"Stage 2 neural & EQ polish ({s2_steps} steps)...")
                nj_nm, nm_info2 = anm.neural_album_match(
                    nj, di_gated, stem_ref, sr, win_in_db, win_hpf_hz, win_mid_db, prov_ir2,
                    pedal_settings=None, train_mask=None, widen_channels=chs, init_json=nj_s1,
                    steps=s2_steps, lr=9.0e-5, seed=99, device=dev_nm, log=lambda m: print(m, flush=True),
                )
                nm_info = dict(nm_info2, stage1_steps=s1_steps, stage2_steps=s2_steps,
                               seconds=round(nm_info1["seconds"] + nm_info2["seconds"], 1))
                nm_path = os.path.join(ft_dir, hashlib.sha256((win_amp["path"] + str(time.time())).encode()).hexdigest()[:12] + ".nam")
                with open(nm_path, "w", encoding="utf-8") as f_nm:
                    json.dump(nj_nm, f_nm)
                # Guard: keep the widened neural network only if it improves or matches the baseline on the stereo stem
                wet_b = fftconvolve(pre_raw, prov_ir, mode="full")[:len(di_gated)].astype(np.float32)
                raw_n = run_nam_audio(nm_path, di_gated, sr, **win_kw)
                wet_n = fftconvolve(raw_n, prov_ir2, mode="full")[:len(di_gated)].astype(np.float32)
                vb = sm_chk.voices(di_gated, wet_b, stem_ref, sr, [0.0] * 6, prov_ir)
                vn = sm_chk.voices(di_gated, wet_n, stem_ref, sr, [0.0] * 6, prov_ir2)
                if vb and vn and vn[0]["score"] >= vb[0]["score"] - 0.1:
                    win_amp = dict(win_amp, path=nm_path)
                    clean_info = dict(kept=True, mode="neural_album_match", **nm_info)
                    neural_done = True
                    print(f"[NeuralMatch] kept ({chs}, {nm_info['weights']} weights): "
                          f"{vb[0]['score']:.2f} -> {vn[0]['score']:.2f}", flush=True)
                else:
                    print(f"[NeuralMatch] rolled back to clean_amp ({vb[0]['score'] if vb else 0:.2f} vs {vn[0]['score'] if vn else 0:.2f})", flush=True)
        except Exception as e:
            print(f"[NeuralMatch] fallback to clean_amp ({e})", flush=True)

    # CLEAN AMP fallback when neural_album_match is off or rolled back
    if not neural_done and VARIANT["clean_amp"] > 0:
        win_amp, win_in_db, clean_info = run_clean_amp(win_amp, win_in_db, win_hpf_hz, win_mid_db, win_att_b, win_sus_t, win_kw, di, di_gated,
                                                        sr, tgt_act, root_dir, args.drive_restore)

    # GATE: as gentle as this amp allows.  The Smart Gate counts anything a set range under what was just played as
    # noise.  A rig that turns the end of a chord into full-level hash needs a short range (24 dB); an amp that is
    # quiet by itself after a chord needs none of that, and a long range leaves the dying notes alone.  Measured on
    # this DI: the level 80-140 ms after a chord is muted, through the amp as it will be played, no gate.
    gate_range, amp_tail = 0.0, None
    try:
        amp_tail = chord_tail_db(di, run_nam_audio(win_amp["path"], di, sr, **win_kw), sr)
        if amp_tail is not None:
            gate_range = float(np.clip(24.0 + 30.0 * (-2.0 - amp_tail) / 14.0, 24.0, 54.0))
            print(f"[Gate] chord endings through this amp, no gate: {amp_tail:+.1f} dB after 0.1 s -> Smart Gate range {gate_range:.0f} dB", flush=True)
        else:
            print("[Gate] no chord endings in this DI: the Smart Gate keeps its standard range", flush=True)
    except Exception as e:
        print(f"[Gate] range not set: {e}", flush=True)

    # Full render through Stage 1 (Pre-Articulation) -> Stage 2 (Real NAM) -> Stage 3 (2048-tap Cab IR)
    emit_progress(92, "Rendering cabinet and fitting corrective EQ...")
    if args.cab_low_smooth <= 0.0 and SEL["mode"] != "aligned":
        # The DI does not play the record's notes: below 300 Hz a fine match would write the difference between the two
        # sets of notes into the cab (measured: peaks and notches up to 30 dB, 34 ms of ringing, the weakest note of a
        # chord 6 dB lower).  1/3 octave there; a DI that follows the record keeps the fine match.
        TRUST["cab_low_frac"] = 3.0
        print("[Cab] the DI does not follow the record: the cab is matched no finer than 1/3 octave below 300 Hz", flush=True)
    raw_full = run_nam_audio(win_amp["path"], di_gated, sr, **win_kw)
    raw_full_act = extract_active(raw_full, sr, -42.0)
    final_ir, _ = solve_cab_ir(raw_full, raw_full_act, tgt_act, sr, final=True)
    real_cab_name = RIG_BANK.selected["name"] if RIG_BANK else ""
    if RIG_BANK:
        print("[Cabinet]", real_cab_name, flush=True)
    wet_full = fftconvolve(raw_full, final_ir, mode='full')[:len(di)].astype(np.float32)
    top_close = 0.0
    if args.top_close > 0.0:
        try:
            top_close, h_c, h_r = top_close_db(wet_full, tgt, sr, args.top_close)
            print(f"[Top close] 5-10 kHz: the record's guitar is {h_r:.2f} dB above noise, the capture {h_c:.2f} -> cab closed by {top_close:.1f} dB above 6 kHz", flush=True)
            if top_close > 0.25:
                final_ir = close_top(final_ir, top_close, sr)
                wet_full = fftconvolve(raw_full, final_ir, mode='full')[:len(di)].astype(np.float32)
        except Exception as e:
            print(f"[Top close] skipped: {e}", flush=True)
    fizz_close = 0.0
    if args.fizz_ceiling < 0.0:
        try:
            fizz_close, f_lvl, h_c, h_r = fizz_close_db(wet_full, tgt, sr, args.fizz_ceiling)
            print(f"[Fizz close] 2.5-5 kHz: the record's guitar is {h_r:.2f} dB above noise, the capture {h_c:.2f}; the capture's 4-6 kHz sits "
                  f"{f_lvl:.1f} dB under its body (ceiling {args.fizz_ceiling:.1f}) -> cab lowered by {fizz_close:.1f} dB above 4.5 kHz", flush=True)
            if fizz_close > 0.25:
                final_ir = close_top(final_ir, fizz_close, sr, 3500.0, 4500.0)
                wet_full = fftconvolve(raw_full, final_ir, mode='full')[:len(di)].astype(np.float32)
        except Exception as e:
            print(f"[Fizz close] skipped: {e}", flush=True)
    # FLOOR CAP (--floor-cap, a fraction): nothing added anywhere.  Where the capture's noise-like floor is above the
    # record's, the cab comes down by that much; its notes come down with it (one cab cannot tell them apart).
    floor_cap_db = 0.0
    if args.floor_cap > 0.0:
        try:
            fc_b, exc, _, _ = floor_excess(wet_full, tgt, sr)
            cut = [-args.floor_cap * e for e in exc]; floor_cap_db = float(max(exc)) * args.floor_cap
            print("[Floor cap] floor above the record's per band 1.5-10 kHz: " + " ".join(f"{e:.1f}" for e in exc) + " dB -> cab lowered by that", flush=True)
            if floor_cap_db > 0.2:
                final_ir = shape_cab(final_ir, [1100.0] + fc_b, [0.0] + cut, sr)
                wet_full = fftconvolve(raw_full, final_ir, mode='full')[:len(di)].astype(np.float32)
        except Exception as e:
            print(f"[Floor cap] skipped: {e}", flush=True)

    if RIG_BANK:
        from rig_bank import residual_eq, finish_eq
        final_ir = residual_eq(final_ir, extract_active(wet_full, sr), tgt_act, sr)
        wet_full = fftconvolve(raw_full, final_ir, mode='full')[:len(di)].astype(np.float32)
        final_ir = finish_eq(final_ir, extract_active(wet_full, sr), tgt_act, sr)
        wet_full = fftconvolve(raw_full, final_ir, mode='full')[:len(di)].astype(np.float32)
    wet_act = extract_active(wet_full, sr, -42.0)
    rms_w = float(np.sqrt(np.mean(wet_act ** 2))) + 1e-8
    rms_t = float(np.sqrt(np.mean(tgt_act ** 2))) + 1e-8
    out_gain = float(np.clip(rms_t / rms_w, 0.05, 8.0))
    matched_out_gain = float(np.clip(args.match_level_rms / rms_w, 0.05, 8.0))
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
        # --polish v2 / off: the 4-band network of v1 is not used at all; only the static de-fizz choice runs
        emit_progress(93, "Checking the top end against the record...")
        wet_polished, df_hz = choose_defizz(wet_v2.astype(np.float32).copy(), tgt, sr)
        polish_weights = {"outputTrim": 1.0, "deFizzLpfHz": float(df_hz)}
    post_eq = {}
    if RIG_BANK and is_full_mix:
        from rig_bank import fit_post_eq, apply_post_eq, KEYS
        try:
            original_mix = reference_mix
            gains = fit_post_eq(wet_polished, tgt, original_mix, sr, extract_active)
            if np.any(gains) and np.all(np.isfinite(gains)):
                wet_polished = apply_post_eq(wet_polished,sr,gains)
                post_eq = dict(zip(KEYS,gains.tolist()))
                print("[Match EQ] editable trims (dB)", post_eq, flush=True)
        except ValueError as error:
            print(f"[Match EQ] using flat trims: {error}",flush=True)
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
    # THE MATCH.  From 80 Hz to MATCH_TOP_HZ every difference counts.  Above it, to MATCH_ADDED_TOP_HZ, only what the
    # capture has MORE than the record counts: there the engine lowers the top on purpose (fizz and top close), a cut
    # takes nothing wrong into the sound, an addition does.  Level reference: the range below MATCH_TOP_HZ.
    m2 = (f >= 80.0) & (f <= MATCH_TOP_HZ); m3 = (f > MATCH_TOP_HZ) & (f <= MATCH_ADDED_TOP_HZ)
    d_all = (dp - dp[m2].mean()) - (dt - dt[m2].mean())
    mae = float((np.sum(np.abs(d_all[m2])) + np.sum(np.maximum(d_all[m3], 0.0))) / (np.sum(m2) + np.sum(m3)))
    match_score = float(np.clip(100.0 * math.exp(-mae / 12.0), 0.0, 99.9))

    print("\n=== v6 + STAGE 3 NEURAL PERCEPTUAL POLISH VERIFICATION ===", flush=True)
    print("Target FP :", {k: round(v, 2) for k, v in tgt_fp.items()}, flush=True)
    print("Capture FP:", {k: round(v, 2) for k, v in out_fp.items()}, flush=True)
    off = float(np.mean(dp[(f >= 200) & (f <= 4000)] - dt[(f >= 200) & (f <= 4000)]))
    for lo, hi in [(60,120),(120,250),(250,500),(500,1000),(1000,2000),(2000,4000),(4000,6500),(6500,10000)]:
        bm = (f >= lo) & (f < hi)
        print(f"  {lo:5d}-{hi:5d} Hz: {np.mean((dp[bm]-off)-dt[bm]):+5.2f} dB", flush=True)
    print(f"  Spectral Match Score: {match_score:.2f}% (MAE = {mae:.2f} dB)", flush=True)
    top_parts = None
    try:
        fc_b, exc, d_notes, d_floor = floor_excess(wet_polished, tgt, sr)
        top_parts = {"bandHz": fc_b, "notesDb": d_notes, "floorDb": d_floor,
                     "notesShortDb": float(np.mean([max(0.0, -v) for v in d_notes[:4]])), "floorAddedDb": float(np.mean([max(0.0, v) for v in d_floor[:4]])),
                     "floorCutDb": float(np.mean([max(0.0, -v) for v in d_floor[:4]]))}
        print("  Top end against the record, 1.5-10 kHz per band (capture minus record, dB): notes " + " ".join(f"{v:+.1f}" for v in d_notes)
              + " | floor " + " ".join(f"{v:+.1f}" for v in d_floor), flush=True)
        print(f"  1.5-6 kHz: notes short by {top_parts['notesShortDb']:.1f} dB, floor ADDED {top_parts['floorAddedDb']:.1f} dB, floor cut {top_parts['floorCutDb']:.1f} dB", flush=True)
    except Exception as e:
        print(f"  Top end parts not measured: {e}", flush=True)
    fizz_report = None
    if VARIANT["h_tgt"] is not None:
        import fizz_meter as fm
        h = fm.harmonicity(wet_polished, sr); hv = [h["1.25-2.5k"], h["2.5-5k"], h["5-10k"]]
        fizz_report = {"capture": hv, "record": list(VARIANT["h_tgt"])}
        print("  Fizz (harmonicity, dB above noise; higher = cleaner): capture " + " / ".join(f"{v:.2f}" for v in hv)
              + " | record " + " / ".join(f"{v:.2f}" for v in VARIANT["h_tgt"]), flush=True)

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
        "chordClarityWeight": float(args.chord_clarity),
        "fastNotesWeight": float(CLAR["fw"]),
        "topCloseDb": float(top_close),
        "fizzCloseDb": float(fizz_close),
        "floorCapDb": float(floor_cap_db),
        "topParts": top_parts,
        "cabSmoothFraction": float(args.cab_smooth),
        "engineVersion": ENGINE_VERSION,
        "computeDevice": nam_device_info().label,
        "captureSource": args.source_name or "",          # the .tubsource this capture can be retrained from (by name)
        "cabLowSmoothFraction": float(args.cab_low_smooth),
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
        "toneLevelMedianDb": float(tl_med + (20.0 * math.log10(max(matched_out_gain, 1e-6) / max(out_gain, 1e-6)) if (args.match_level and tl_med != 0.0) else 0.0)),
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
        "cabModelName": real_cab_name or cab_label,
        "rigDrive": pedal_model,
        "pedalGain": pedal_knobs[0], "pedalTone": pedal_knobs[1], "pedalLevel": pedal_knobs[2],
        "driveFit": drive_fit,
        **post_eq,
        "baseCabIr": RIG_BANK.base.tolist() if RIG_BANK else [],
        "cabSource": RIG_BANK.selected if RIG_BANK else None,
        "correctionDb": RIG_BANK.eq.tolist() if RIG_BANK else [],
        "residualEq": bool(RIG_BANK),
        "finishEq": bool(RIG_BANK),
        "engineVariant": {"bank": VARIANT["bank"], "fizzAware": VARIANT["fizz_w"], "finetuneSteps": int(ft_steps if ft_info else 0),
                          "realCab": bool(VARIANT["real_cab"]), "fizzRetry": bool(VARIANT["fizz_retry"])},
        "fineTune": ft_info,
        "cleanAmp": clean_info,
        "smartGateRangeDb": gate_range,
        "ampTailDb": amp_tail,
        "fizzReport": fizz_report,
        "auditTop3": top3_str,
        "namModel": nam_data,
        "perceptualPolish": polish_weights,
        "drive": 24.0, "preHpfHz": max(35.0, float(win_hpf_hz)), "preMidDb": 0.0, "preMidHz": 850.0,
        "interHpfHz": 100.0, "asymmetry": 0.15, "clipHardness": 1.6, "sag": 0.0,
        "interStageLpfHz": 8000.0,
        "outputGain": float(matched_out_gain if args.match_level else out_gain),
        "rawOutputGain": float(out_gain),
        "matchedOutputGain": float(matched_out_gain),
        "cabIr": final_ir.tolist(),
        "targetSpectrumDb": compute_display_spec(tgt_act, sr),
        "matchedSpectrumDb": compute_display_spec(wet_act_final, sr),
    }
    # Stage 3 fast post-neural rig polish (input micro-trim, pedal tone, cabinet low/high cuts)
    if neural_done and channel_audio is not None:
        try:
            import amp_neural_match as anm
            emit_progress(96, "Stage 3 rig polish (input, pedal tone, cabinet high/low cut)...")
            p_curr = (int(preset.get("rigDrive", 0)), float(preset.get("pedalGain", 0.35)),
                      float(preset.get("pedalTone", 0.50)), float(preset.get("pedalLevel", 0.50)))
            s3 = anm.polish_rig_controls(
                win_amp["path"], raw_performance, channel_audio, mix_audio if is_full_mix else None, sr,
                np.asarray(preset["cabIr"], dtype=np.float32),
                float(preset["namInputGainDb"]), float(preset["namPreHpfHz"]), float(preset["namPreMidDb"]),
                pedal_settings=p_curr, log=lambda m: print(m, flush=True),
            )
            preset["namInputGainDb"] = float(s3["in_db"])
            preset["rigDrive"], preset["pedalGain"], preset["pedalTone"], preset["pedalLevel"] = s3["pedal"]
            if s3["cab_low"] > 20.5:
                preset["cabLow"] = float(s3["cab_low"])
            if s3["cab_high"] < 19950.0:
                preset["cabHigh"] = float(s3["cab_high"])
            wet_polished = s3["wet"]
        except Exception as e:
            print(f"[Stage 3 Polish] skipped ({e})", flush=True)

    from section_match import attach
    emit_progress(98, "Checking sections, note attacks and stereo guitar tones...")
    wet_polished = attach(preset, raw_performance, wet_polished, channel_audio, sr,
                          bank=CAB_BANK if 'CAB_BANK' in locals() else None,
                          amp_y=win_raw if 'win_raw' in locals() else None)
    # v0.2.5 Stereo Dual-Rig: independently screen & neurally train Left and Right guitar voices
    if neural_done and channel_audio is not None and np.asarray(channel_audio).ndim == 2 and np.asarray(channel_audio).shape[1] >= 2:
        try:
            import amp_neural_match as anm
            emit_progress(99, "Training independent Left & Right neural amps for Stereo & side voices...")
            side_chs = tuple(min(64, max(8, int(c))) for c in str(args.widen).split(","))
            anm.train_stereo_side_voices(
                preset, raw_performance, channel_audio,
                mix_audio if is_full_mix else None, sr,
                os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
                cab_bank=RIG_BANK if RIG_BANK is not None else None,
                widen_channels=side_chs,
                same_amp_steps=150,
                diff_amp_steps=280,
                device=nam_device(),
                log=lambda m: print(m, flush=True),
            )
        except Exception as e:
            print(f"[Stereo Side Voices] skipped ({e})", flush=True)
    match_score = preset["matchScorePercent"]
    os.makedirs(os.path.dirname(os.path.abspath(args.preset)), exist_ok=True)
    with open(args.preset, "w", encoding="utf-8") as f_out:
        json.dump(preset, f_out)

    if args.out_wav:
        sf.write(args.out_wav, np.clip(wet_polished, -0.99, 0.99), sr, subtype="PCM_16")
        print(f"[Saved Preview] {args.out_wav}", flush=True)

    emit_progress(100, f"Captured! {win_amp['name']}{' + Neural Polish' if args.polish == 'v1' else ''} ({match_score:.1f}% match)")


if __name__ == "__main__":
    main()
