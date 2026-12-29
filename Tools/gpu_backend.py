"""Unified GPU backend selection and DirectML-safe training primitives for TubeForge.

Why this module exists:
  1. NVIDIA CUDA (and AMD ROCm via HIP) must be checked BEFORE DirectML, and verified
     with a real dilated Conv1d forward + backward + finite smoke test (catching
     driver/compute-capability mismatches like new GPU architectures on older PyTorch
     wheels so we fall through to DirectML instead of crashing or dropping to CPU).
  2. DirectML (Windows DX12 — works on AMD Radeon RX, NVIDIA GeForce/RTX, Intel Arc)
     must enumerate ALL adapters, strip trailing NUL bytes, rank discrete GPUs above
     integrated GPUs and WARP / Microsoft Basic Render Driver, pre-register the
     bundled DirectML.dll directory, and smoke-test each adapter before accepting it.
  3. PyTorch's built-in torch.optim.Adam calls aten::lerp.Scalar_out (both foreach and
     single-tensor paths), which is NOT implemented in torch-directml and silently
     falls back to CPU on every parameter tensor (~100 CPU<->GPU round trips per step,
     making an RX 9070 look idle and hit timeouts). DmlSafeAdam uses only native DML
     ops (mul_, add_, addcmul_, sqrt, addcdiv_) for ~2x faster training with zero
     CPU fallbacks.
  4. Never use `isinstance(dev, str)` to test for CPU: `"cuda:0"` is a str! Always use
     `is_cpu_device(dev)` / `is_directml_device(dev)` / `supports_complex_fft(dev)`.
"""
from __future__ import annotations

import os
import re
from dataclasses import dataclass
from typing import Iterable, Optional

import torch
import torch.nn as nn
import torch.nn.functional as F


@dataclass(frozen=True)
class DeviceInfo:
    device: object                 # torch.device("cpu"), torch.device("cuda:i"), or torch_directml.device(i)
    backend: str                   # "cuda" | "directml" | "cpu"
    name: str                      # Clean display name (NUL-stripped)
    index: int = 0                 # Adapter index (0 for CPU)
    reason: str = ""               # Diagnostic note (especially when falling back to CPU)

    @property
    def is_gpu(self) -> bool:
        return self.backend != "cpu"

    @property
    def label(self) -> str:
        if self.backend == "cuda":
            return f"GPU (CUDA): {self.name}"
        if self.backend == "directml":
            return f"GPU (DirectML): {self.name}"
        return f"CPU ({self.reason})" if self.reason else "CPU"


_CACHED_INFO: Optional[DeviceInfo] = None


def is_cpu_device(dev) -> bool:
    if dev is None:
        return True
    if isinstance(dev, str):
        return dev.lower().startswith("cpu")
    try:
        return getattr(dev, "type", str(dev)).lower() == "cpu"
    except Exception:
        return str(dev).lower().startswith("cpu")


def is_directml_device(dev) -> bool:
    if dev is None:
        return False
    t = getattr(dev, "type", str(dev)).lower()
    return "privateuseone" in t or "dml" in t


def is_cuda_device(dev) -> bool:
    if dev is None:
        return False
    t = getattr(dev, "type", str(dev)).lower()
    return t.startswith("cuda")


def supports_complex_fft(dev) -> bool:
    """CUDA and CPU support native complex rfft/stft with autograd; DirectML does not."""
    return not is_directml_device(dev)


def _clean_name(raw: object) -> str:
    s = str(raw or "").replace("\x00", "").strip()
    return re.sub(r"\s+", " ", s) or "Unknown GPU"


def _score_adapter_name(name: str) -> int:
    """Higher score = stronger preference. Strongly prefers discrete GPUs over iGPUs and software renderers."""
    low = name.lower()
    # Software / virtual renderers must be last resort
    if any(tok in low for tok in ("microsoft basic render", "warp", "llvmpipe", "swiftshader", "virtual", "remote")):
        return -1000
    score = 0
    # Discrete NVIDIA
    if any(tok in low for tok in ("nvidia", "geforce", "rtx", "gtx", "quadro", "titan", "tesla", "l40", "a100", "h100")):
        score += 300
        if "rtx" in low:
            score += 40
    # Discrete AMD
    if "radeon" in low or "amd" in low:
        if any(tok in low for tok in (" rx ", "rx ", "pro w", "pro v", "instinct", "firepro", "vega 56", "vega 64", "vii")):
            score += 300
        elif "radeon(tm) graphics" in low or "radeon graphics" in low or "vega" in low or "780m" in low or "680m" in low:
            score += 50   # Integrated AMD APU graphics
        else:
            score += 180
    # Discrete Intel Arc vs integrated Intel UHD/HD/Iris
    if "intel" in low:
        if "arc" in low:
            score += 240
        else:
            score += 40
    return score


def _smoke_test_device(dev, is_dml: bool = False) -> Optional[str]:
    """Verify dilated Conv1d forward + backward + optimizer step + finite output on `dev`.
    Returns None on success, or an error string on failure."""
    try:
        conv = nn.Conv1d(4, 4, kernel_size=3, dilation=8, bias=True).to(dev)
        x = torch.linspace(-0.5, 0.5, 4 * 128, dtype=torch.float32).view(1, 4, 128).to(dev)
        y = torch.tanh(conv(F.pad(x, (16, 0))))
        loss = (y * y).mean()
        loss.backward()
        if is_dml:
            opt = DmlSafeAdam(conv.parameters(), lr=1e-3)
            opt.step()
        else:
            opt = torch.optim.Adam(conv.parameters(), lr=1e-3)
            opt.step()
        val = float(loss.detach().to("cpu").item())
        if not (val == val and abs(val) < 1e12):
            return f"non-finite output ({val})"
        y_cpu = y.detach().to("cpu")
        if not bool(torch.isfinite(y_cpu).all().item()):
            return "non-finite conv1d activations"
        return None
    except Exception as e:
        return f"{type(e).__name__}: {str(e)[:160]}"


def _prepare_directml_dlls() -> None:
    """Ensure bundled DirectML.dll inside torch_directml is discoverable before System32's older copy."""
    if os.name != "nt" or not hasattr(os, "add_dll_directory"):
        return
    try:
        import importlib.util
        spec = importlib.util.find_spec("torch_directml")
        if spec and spec.submodule_search_locations:
            for loc in spec.submodule_search_locations:
                if os.path.isdir(loc):
                    try:
                        os.add_dll_directory(loc)
                    except OSError:
                        pass
    except Exception:
        pass


def detect_device(force_refresh: bool = False) -> DeviceInfo:
    """Pick the best working compute device (CUDA/ROCm -> DirectML discrete GPU -> CPU).

    Environment overrides:
      TF_DEVICE=cpu          Force CPU
      TF_DEVICE=cuda         Prefer CUDA only (falls back to CPU if unavailable)
      TF_DEVICE=cuda:<idx>   Use specific CUDA adapter
      TF_DEVICE=dml          Prefer DirectML (skips CUDA)
      TF_DEVICE=dml:<idx>    Use specific DirectML adapter
      TF_DEVICE=auto         Default: CUDA -> DirectML -> CPU
    """
    global _CACHED_INFO
    if _CACHED_INFO is not None and not force_refresh:
        return _CACHED_INFO

    pref = os.environ.get("TF_DEVICE", "auto").strip().lower()
    notes = []

    if pref == "cpu":
        _CACHED_INFO = DeviceInfo(torch.device("cpu"), "cpu", "CPU", 0, "forced by TF_DEVICE=cpu")
        print(f"[Device] {_CACHED_INFO.label}", flush=True)
        return _CACHED_INFO

    # ------------------------------------------------------------------
    # 1. Native CUDA (NVIDIA) or ROCm/HIP (AMD Linux/Windows ROCm build)
    # ------------------------------------------------------------------
    if pref in ("auto", "cuda") or pref.startswith("cuda:"):
        try:
            if torch.cuda.is_available() and torch.cuda.device_count() > 0:
                if pref.startswith("cuda:"):
                    indices = [int(pref.split(":", 1)[1])]
                else:
                    n_cuda = torch.cuda.device_count()
                    ranked = []
                    for i in range(n_cuda):
                        nm = _clean_name(torch.cuda.get_device_name(i))
                        try:
                            mem_gb = torch.cuda.get_device_properties(i).total_memory / (1024 ** 3)
                        except Exception:
                            mem_gb = 0.0
                        ranked.append((_score_adapter_name(nm) + int(mem_gb), i, nm))
                    ranked.sort(reverse=True)
                    indices = [i for _, i, _ in ranked]
                for i in indices:
                    nm = _clean_name(torch.cuda.get_device_name(i))
                    cand = torch.device(f"cuda:{i}")
                    err = _smoke_test_device(cand, is_dml=False)
                    if err is None:
                        _CACHED_INFO = DeviceInfo(cand, "cuda", nm, i, "")
                        print(f"[Device] amp renders & training on {_CACHED_INFO.label}", flush=True)
                        return _CACHED_INFO
                    notes.append(f"CUDA[{i}] {nm} failed smoke test: {err}")
                    print(f"[Device] skipping CUDA[{i}] {nm}: {err}", flush=True)
            else:
                if getattr(torch.version, "cuda", None) is None and getattr(torch.version, "hip", None) is None:
                    notes.append("PyTorch build has no CUDA/HIP (using DirectML on Windows)")
                else:
                    notes.append("no CUDA device available")
        except Exception as e:
            notes.append(f"CUDA probe error: {e}")

    # ------------------------------------------------------------------
    # 2. DirectML (Windows DX12: AMD RX, NVIDIA GeForce/RTX, Intel Arc)
    # ------------------------------------------------------------------
    if pref in ("auto", "dml", "directml") or pref.startswith("dml:"):
        _prepare_directml_dlls()
        try:
            import torch_directml
            if torch_directml.is_available() and torch_directml.device_count() > 0:
                n_dml = torch_directml.device_count()
                if pref.startswith("dml:"):
                    indices = [int(pref.split(":", 1)[1])]
                else:
                    ranked = []
                    for i in range(n_dml):
                        nm = _clean_name(torch_directml.device_name(i))
                        sc = _score_adapter_name(nm)
                        ranked.append((sc, -i, i, nm))
                    ranked.sort(reverse=True)
                    indices = [i for _, _, i, _ in ranked]
                    if n_dml > 1:
                        desc = ", ".join(f"[{i}] {_clean_name(torch_directml.device_name(i))}" for i in range(n_dml))
                        print(f"[Device] DirectML adapters found: {desc}", flush=True)
                for i in indices:
                    nm = _clean_name(torch_directml.device_name(i))
                    if _score_adapter_name(nm) <= -1000 and pref == "auto":
                        notes.append(f"skipped software DirectML adapter [{i}] {nm}")
                        continue
                    cand = torch_directml.device(i)
                    err = _smoke_test_device(cand, is_dml=True)
                    if err is None:
                        _CACHED_INFO = DeviceInfo(cand, "directml", nm, i, "")
                        print(f"[Device] amp renders & training on {_CACHED_INFO.label} (adapter {i})", flush=True)
                        return _CACHED_INFO
                    notes.append(f"DirectML[{i}] {nm} failed smoke test: {err}")
                    print(f"[Device] skipping DirectML[{i}] {nm}: {err}", flush=True)
            else:
                notes.append("torch-directml reports no DX12 device")
        except ImportError:
            notes.append("torch-directml not installed")
        except Exception as e:
            notes.append(f"DirectML init error: {e}")

    # ------------------------------------------------------------------
    # 3. CPU fallback
    # ------------------------------------------------------------------
    reason = "; ".join(notes) if notes else "no GPU backend available"
    _CACHED_INFO = DeviceInfo(torch.device("cpu"), "cpu", "CPU", 0, reason)
    print(f"[Device] amp renders & training on CPU ({reason})", flush=True)
    return _CACHED_INFO


def force_cpu(reason: str = "") -> DeviceInfo:
    """Drop the cached device to CPU after an unrecoverable GPU runtime error."""
    global _CACHED_INFO
    _CACHED_INFO = DeviceInfo(torch.device("cpu"), "cpu", "CPU", 0, reason or "runtime GPU fallback")
    return _CACHED_INFO


class DmlSafeAdam:
    """Exact Adam optimizer implemented purely with ops native to DirectML.

    Avoids torch.optim.Adam's aten::lerp.Scalar_out / _foreach_lerp_ calls which fall
    back to CPU on every parameter tensor in torch-directml. Supports both a flat
    iterable of Parameters and PyTorch-style param-group dicts.
    """
    def __init__(self, params: Iterable, lr: float = 1e-3,
                 betas: tuple[float, float] = (0.9, 0.999), eps: float = 1e-8):
        raw = list(params)
        self.param_groups = []
        if raw and isinstance(raw[0], dict):
            for g in raw:
                gp = [p for p in g["params"] if p.requires_grad]
                glr = float(g.get("lr", lr))
                self.param_groups.append({"params": gp, "lr": glr, "initial_lr": glr})
        else:
            gp = [p for p in raw if p.requires_grad]
            self.param_groups.append({"params": gp, "lr": float(lr), "initial_lr": float(lr)})
        self.params = [p for g in self.param_groups for p in g["params"]]
        self.b1, self.b2 = float(betas[0]), float(betas[1])
        self.eps = float(eps)
        self.t = 0
        self._state = {
            id(p): (torch.zeros_like(p), torch.zeros_like(p))
            for p in self.params
        }

    def zero_grad(self, set_to_none: bool = True) -> None:
        for p in self.params:
            if set_to_none:
                p.grad = None
            elif p.grad is not None:
                p.grad.zero_()

    @torch.no_grad()
    def step(self) -> None:
        self.t += 1
        bc1 = 1.0 - self.b1 ** self.t
        bc2 = 1.0 - self.b2 ** self.t
        inv_sqrt_bc2 = 1.0 / (bc2 ** 0.5)
        one_minus_b1 = 1.0 - self.b1
        one_minus_b2 = 1.0 - self.b2
        for group in self.param_groups:
            step_size = float(group["lr"]) / bc1
            for p in group["params"]:
                g = p.grad
                if g is None:
                    continue
                m, v = self._state[id(p)]
                m.mul_(self.b1).add_(g, alpha=one_minus_b1)
                v.mul_(self.b2).addcmul_(g, g, value=one_minus_b2)
                denom = v.sqrt().mul_(inv_sqrt_bc2).add_(self.eps)
                p.addcdiv_(m, denom, value=-step_size)


def make_optimizer(params, lr: float, dev):
    """Return DmlSafeAdam on DirectML (zero CPU fallback) and native torch.optim.Adam on CUDA/CPU."""
    if is_directml_device(dev):
        return DmlSafeAdam(params, lr=lr)
    return torch.optim.Adam(params, lr=lr)


def clip_grad_norm_safe(params, max_norm: float, dev) -> None:
    """Clip global L2 grad norm without triggering _foreach_norm CPU fallbacks on DirectML."""
    if not is_directml_device(dev):
        torch.nn.utils.clip_grad_norm_(params, max_norm)
        return
    plist = [p for p in params if p.grad is not None]
    if not plist:
        return
    with torch.no_grad():
        total_sq = None
        for p in plist:
            g = p.grad.detach()
            s = (g * g).sum()
            total_sq = s if total_sq is None else (total_sq + s)
        total_norm = total_sq.sqrt()
        scale = torch.clamp(float(max_norm) / (total_norm + 1e-6), max=1.0)
        for p in plist:
            p.grad.mul_(scale)
