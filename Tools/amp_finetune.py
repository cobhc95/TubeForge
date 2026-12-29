"""Neural fine-tune of a NAM WaveNet amp toward the record (approach C).

The chosen community capture is a real amp; the record's amp was a different one, set differently, through a different
signal chain.  Instead of only correcting the difference afterwards with EQ, the amp network itself is nudged:
its weights are trained for a few hundred steps so that DI -> amp -> cab sounds like the separated record.

  loss = log-mel distance to the record on the same-notes frames (timing tolerant: best of +-2 frames)
       + harmonicity distance per band (Tools/fizz_meter.py, made differentiable): no more and no less hash than the record
       + a pull back toward the original weights (it stays the amp it was, only closer)

Only the evidence the record really gives is used: frames where the DI plays the same notes (aligned selector), and
nothing above 8 kHz (the separator's top end is unreliable).  The result is an ordinary .nam file (same architecture,
new weights) that the plugin plays like any other.
"""
import json, math, os, time
import numpy as np
import torch
import torch.nn.functional as F

BANDS = [(1250.0, 2500.0), (2500.0, 5000.0), (5000.0, 8000.0)]
NOISE_DB = 10 * math.log10(math.e) * 0.5772156649


def forward_grad(model, x):
    """OfficialNamWaveNet.forward without torch.no_grad."""
    cond = x; layer_in = x; head_in = None
    for arr in model.layer_arrays:
        h = arr["rechannel"](layer_in)
        head_accum = torch.zeros_like(h) if head_in is None else head_in
        for lm in arr["layers"]:
            pad = (lm.kernel_size - 1) * lm.dilation
            z = lm["conv"](F.pad(h, (pad, 0))) + lm["input_mixin"](cond)
            z = model._act(z, arr.activation, arr.gated)
            head_accum = head_accum + z
            h = h + lm["conv1x1"](z)
        layer_in = h
        head_in = arr["head_rechannel"](head_accum)
    return head_in * model.head_scale


def export_weights(model, nam_json):
    """The model's weights in NAM order (the same order OfficialNamWaveNet reads them)."""
    w = []
    for arr, lc in zip(model.layer_arrays, nam_json["config"]["layers"]):
        w.append(arr["rechannel"].weight.detach().cpu().numpy().ravel())
        for lm in arr["layers"]:
            w.append(lm["conv"].weight.detach().cpu().numpy().ravel()); w.append(lm["conv"].bias.detach().cpu().numpy().ravel())
            w.append(lm["input_mixin"].weight.detach().cpu().numpy().ravel())
            w.append(lm["conv1x1"].weight.detach().cpu().numpy().ravel()); w.append(lm["conv1x1"].bias.detach().cpu().numpy().ravel())
        w.append(arr["head_rechannel"].weight.detach().cpu().numpy().ravel())
        if bool(lc.get("head_bias", False)):
            w.append(arr["head_rechannel"].bias.detach().cpu().numpy().ravel())
    w.append(np.array([model.head_scale], dtype=np.float32))
    return np.concatenate(w).astype(np.float64)


def _stft_pow(x, n_fft, hop):
    win = torch.hann_window(n_fft).to(x.device)
    Z = torch.stft(x, n_fft, hop, window=win, return_complex=True, center=False)
    return Z.real ** 2 + Z.imag ** 2                      # (batch, freq, frames)


def _mel_fb(n_fft, sr, n_mels=64, fmin=80.0, fmax=8000.0):
    f = np.fft.rfftfreq(n_fft, 1 / sr)
    mel = lambda h: 2595 * np.log10(1 + h / 700); imel = lambda m: 700 * (10 ** (m / 2595) - 1)
    pts = imel(np.linspace(mel(fmin), mel(fmax), n_mels + 2))
    fb = np.zeros((n_mels, len(f)), dtype=np.float32)
    for i in range(n_mels):
        a, c, b = pts[i], pts[i + 1], pts[i + 2]
        fb[i] = np.clip(np.minimum((f - a) / (c - a), (b - f) / (b - c)), 0, None)
    return torch.from_numpy(fb)


def harmonicity_t(P, freqs, sr):
    """Differentiable fizz meter: per band, median-free mean over frames of the fine-structure flatness (dB above noise)."""
    out = []
    for lo, hi in BANDS:
        k = ((freqs >= lo) & (freqs < hi)).to(P.device)
        width = max(3, int(round((lo / 1250.0) * 15 * (2048 / 4096))) | 1)     # ~ the meter's envelope width
        Pk = P[:, k, :] + 1e-12
        S = F.avg_pool1d(Pk.transpose(1, 2).reshape(-1, 1, Pk.shape[1]), width, 1, width // 2, count_include_pad=False)
        S = S.reshape(Pk.shape[0], Pk.shape[2], -1).transpose(1, 2)[:, : Pk.shape[1], :]
        R = Pk / (S + 1e-12)
        v = 10 * torch.log10(R.mean(1)) - (10 * torch.log10(R)).mean(1)        # (batch, frames)
        out.append(v.mean(1) - NOISE_DB)
    return torch.stack(out, 1)                                               # (batch, bands)


def finetune(nam_json, x_model_rate, target_model_rate, weights_mask, cab_ir_model_rate, steps=240, lr=2e-4,
             crop_s=1.5, batch=4, reg=1.0, tex_w=1.2, log=print, seed=0, device=None, lr_=3e-4, tex_bias=(0.0, 0.0, 0.0), anchor_w=0.0):
    """x_model_rate: pre-processed, gained DI at the model's rate (float32, the amp's input as it will be played).
    target_model_rate: the separated record at the same rate, time-aligned to x.  weights_mask: per-sample 0/1 of
    same-notes frames (or None = all active frames).  cab_ir_model_rate: the cab to listen through while training.
    Returns (new nam_json, info dict)."""
    import tubforge_engine as t
    import gpu_backend as gpu
    torch.manual_seed(seed); rng = np.random.default_rng(seed)
    sr = int(nam_json.get("sample_rate") or 48000)
    model = t.OfficialNamWaveNet(nam_json).float()
    dev = device if device is not None else torch.device("cpu")
    try:
        model = model.to(dev)
    except Exception:
        dev = torch.device("cpu"); model = model.to(dev)
    model.train()
    theta0 = [p.detach().clone() for p in model.parameters()]
    for p in model.parameters():
        p.requires_grad_(True)
    opt = gpu.make_optimizer(model.parameters(), lr=lr_, dev=dev)
    fft_dev = dev if gpu.supports_complex_fft(dev) else torch.device("cpu")
    bias = torch.tensor(tex_bias, dtype=torch.float32, device=fft_dev).view(1, -1)  # separator bias of the meter: aim at the true guitar
    n_fft, hop = 2048, 512
    fb_cpu = _mel_fb(n_fft, sr)
    fb = fb_cpu.to(fft_dev)                                        # GPU on CUDA, CPU on DirectML (no complex FFT on DML)
    freqs = torch.from_numpy(np.fft.rfftfreq(n_fft, 1 / sr).astype(np.float32)).to(fft_dev)
    cab = torch.from_numpy(np.asarray(cab_ir_model_rate, dtype=np.float32)).flip(0).view(1, 1, -1).to(dev)
    L = int(crop_s * sr); rf = 8192                                   # receptive-field warm-up, dropped from the loss
    x = np.asarray(x_model_rate, dtype=np.float32); y = np.asarray(target_model_rate, dtype=np.float32)
    n = min(len(x), len(y))
    ok = np.ones(n, dtype=bool) if weights_mask is None else (np.asarray(weights_mask[:n]) > 0.5)
    act = np.convolve(np.abs(y[:n]), np.ones(4800) / 4800, mode="same")
    ok &= act > np.percentile(act, 40)
    starts = np.flatnonzero(ok[rf:n - L - cab.shape[-1]]) + rf
    # whole-take anchor: crops from ANY active part of the take must keep the record's overall tone (time-averaged
    # log-mel shape), so the network does not drift where the DI plays something else than the record
    any_act = np.convolve(np.abs(x[:n]), np.ones(4800) / 4800, mode="same")
    all_starts = np.flatnonzero((any_act > np.percentile(any_act, 40))[rf:n - L - cab.shape[-1]]) + rf
    with torch.no_grad():
        Pg = _stft_pow(torch.from_numpy(y[:n]).unsqueeze(0), n_fft, hop)
        Mg = 10 * torch.log10(torch.einsum("mf,bft->bmt", fb_cpu, Pg) + 1e-9)[0]
        keep = Mg.mean(0) > Mg.mean(0).max() - 30
        My_global = Mg[:, keep].mean(1).to(fft_dev)
        My_global = My_global - My_global.mean()
    if len(starts) < 10:
        log("[Fine-tune] not enough usable frames; skipped")
        return nam_json, {"skipped": True}
    tgt_all = torch.from_numpy(y)
    log_step = max(1, steps // 6)
    t0 = time.time()
    hist = []
    for step in range(steps):
        s = rng.choice(starts, size=batch)
        xb = torch.stack([torch.from_numpy(x[i - rf:i + L]) for i in s]).unsqueeze(1).to(dev)
        yb = torch.stack([tgt_all[i:i + L] for i in s]).to(dev)
        amp = forward_grad(model, xb)[:, :, rf:]                                  # (b,1,L)
        wet = F.conv1d(F.pad(amp, (cab.shape[-1] - 1, 0)), cab)[:, 0, :]          # causal convolution with the cab
        wet = wet.to(fft_dev); yb = yb.to(fft_dev)
        # level-matched: the cab is re-solved afterwards, the loss is about shape and texture, not loudness
        g = (yb.pow(2).mean(1, keepdim=True) / (wet.pow(2).mean(1, keepdim=True) + 1e-9)).sqrt().detach()
        wet = wet * g
        Pw = _stft_pow(wet, n_fft, hop); Py = _stft_pow(yb, n_fft, hop)
        Mw = 10 * torch.log10(torch.einsum("mf,bft->bmt", fb, Pw) + 1e-9)
        My = 10 * torch.log10(torch.einsum("mf,bft->bmt", fb, Py) + 1e-9)
        floor = My.amax(dim=(1, 2), keepdim=True) - 60
        Mw = torch.maximum(Mw, floor); My = torch.maximum(My, floor)
        e = torch.stack([(Mw.roll(sh, 2) - My).abs().mean(1) for sh in (-2, -1, 0, 1, 2)], 0).amin(0)[:, 2:-2]   # (b, t)
        mel_l = e.mean()
        tex_l = (harmonicity_t(Pw, freqs, sr) - (harmonicity_t(Py, freqs, sr).detach() - bias)).abs().mean()
        reg_l = sum(((p - p0) ** 2).sum() for p, p0 in zip(model.parameters(), theta0)).to(fft_dev)
        anc_l = torch.zeros((), device=fft_dev)
        if anchor_w > 0.0 and len(all_starts) > 10:
            s2 = rng.choice(all_starts, size=batch)
            xb2 = torch.stack([torch.from_numpy(x[i - rf:i + L]) for i in s2]).unsqueeze(1).to(dev)
            wet2 = F.conv1d(F.pad(forward_grad(model, xb2)[:, :, rf:], (cab.shape[-1] - 1, 0)), cab)[:, 0, :].to(fft_dev)
            M2 = 10 * torch.log10(torch.einsum("mf,bft->bmt", fb, _stft_pow(wet2, n_fft, hop)) + 1e-9).mean((0, 2))
            d = (M2 - M2.mean()) - My_global
            anc_l = d.abs().mean()
        # High gain can match the average spectrum but leave broadband grit
        # between harmonics. Compare the median bin power to the guitar body
        # across aligned excerpts. Avoid boosting a dark or filtered stem.
        def grit(power):
            body = power[:, (freqs >= 250) & (freqs < 1000)].mean((1, 2))
            upper = power[:, (freqs >= 2500) & (freqs < 4500)].median(1).values.mean(1)
            return 10 * torch.log10((upper + 1e-10) / (body + 1e-10))
        excess = (grit(Pw) - grit(Py) - .25).clamp(0, 4).mean()
        loss = mel_l + tex_w * tex_l + reg * reg_l + anchor_w * anc_l + .22 * excess
        opt.zero_grad(); loss.backward()
        gpu.clip_grad_norm_safe(model.parameters(), 1.0, dev)
        opt.step()
        hist.append((float(mel_l), float(tex_l)))
        if step % log_step == 0 or step == steps - 1:
            m = np.mean(hist[-log_step:], 0)
            log(f"[Fine-tune] step {step + 1}/{steps}: mel {m[0]:.2f} dB, texture {m[1]:.2f} dB, drift {float(reg_l):.4f} "
                f"({time.time() - t0:.0f} s)")
    model.eval()
    new = dict(nam_json); new["weights"] = export_weights(model, nam_json).tolist()
    first, last = np.mean(hist[:20], 0), np.mean(hist[-20:], 0)
    return new, {"mel_before": float(first[0]), "mel_after": float(last[0]), "tex_before": float(first[1]), "tex_after": float(last[1]),
                 "seconds": time.time() - t0}
