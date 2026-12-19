"""Larger-capacity neural WaveNet widening and multi-snapshot album-matching trainer.

Upgrades any stock amp-only NAM WaveNet (typically 16+8 channels, ~12k weights) to a
higher-capacity AVX-compatible WaveNet (up to 32+32 channels, ~83k weights) via exact
function-preserving expansion, then trains it toward multiple time-aligned riff/note
snapshots across both stereo channels of the album guitar using:
  - Multi-resolution STFT loss (512 transient, 2048 body, 4096 harmonic)
  - Note-envelope / pick-attack dynamics matching
  - Per-band harmonicity & inter-harmonic fizz suppression (1.25-8 kHz)
  - Multi-quantile distribution anchor (handles both synced and free-play DIs)
  - Joint multi-level (-36 to +6 dB) teacher stability + noise/silence gate loss

Outputs a standard NAM v0.5.0 Tanh WaveNet JSON that runs natively on the C++ AVX
fast path in OfficialNamEngine with zero extra latency.
"""
import copy
import math
import time
import numpy as np
import torch
import torch.nn.functional as F
from scipy.ndimage import maximum_filter1d, minimum_filter1d
from scipy.signal import resample_poly

from amp_finetune import forward_grad, export_weights, _mel_fb, _stft_pow
from amp_clean import make_noises, measured_noise, amp_input, RF as CLEAN_RF

NOISE_DB = 10.0 * math.log10(math.e) * 0.5772156649
HARM_BANDS = [(1250.0, 2500.0), (2500.0, 4500.0), (4500.0, 6000.0), (6000.0, 8000.0)]


def widen_nam(nam_json: dict, new_channels=(48, 48), seed: int = 0, init_scale: float = 0.015) -> dict:
    """Exact function-preserving WaveNet widening (compatible with OfficialNamEngine AVX up to 64 ch).

    Existing channels carry the exact stock NAM weights; newly added channels receive small
    random input/conv weights and zero output projections into existing channels/heads so
    step-0 output is bit-exact with the original NAM while providing up to 14x-24x capacity.
    """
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
        gated = bool(lc.get("gated", False))
        head_bias = bool(lc.get("head_bias", False))
        if gated:
            raise ValueError("widen_nam requires non-gated WaveNet for C++ AVX fast path")
        hs_old = lc["head_size"]
        hs_new = int(min(64, max(hs_old, new_channels[idx + 1]))) if idx + 1 < len(layers_cfg) else hs_old

        # 1. rechannel: (c_new, ic_new, 1)
        w_rech = np.zeros((c_new, ic_new, 1), dtype=np.float32)
        w_rech[:c_old, :ic_old, :] = arr["rechannel"].weight.detach().numpy()
        if c_new > c_old:
            w_rech[c_old:, :ic_old, :] = rng.normal(0.0, init_scale, (c_new - c_old, ic_old, 1)).astype(np.float32)
        weights_out.append(w_rech.ravel())

        # 2. dilated layers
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

        # 3. head_rechannel: zero from new channels into old head slots -> exact step-0 equivalence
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


def _harmonicity_4band(P, freqs):
    """Differentiable per-band harmonicity (dB above broadband noise floor) on 4096-pt STFT power."""
    out = []
    for lo, hi in HARM_BANDS:
        k = (freqs >= lo) & (freqs < hi)
        width = max(5, int(round((lo / 1250.0) * 15)) | 1)
        Pk = P[:, k, :] + 1e-12
        S = F.avg_pool1d(Pk.transpose(1, 2).reshape(-1, 1, Pk.shape[1]),
                         width, 1, width // 2, count_include_pad=False)
        S = S.reshape(Pk.shape[0], Pk.shape[2], -1).transpose(1, 2)[:, :Pk.shape[1], :]
        R = Pk / (S + 1e-12)
        v = 10.0 * torch.log10(R.mean(1)) - (10.0 * torch.log10(R)).mean(1)
        out.append(v.mean(1) - NOISE_DB)
    return torch.stack(out, 1)  # (B, 4)


def _grit_floor(P, freqs):
    """Median broadband floor in 2.5-4.5 kHz and 4.5-6 kHz relative to 250-1000 Hz guitar body (dB)."""
    body = P[:, (freqs >= 250.0) & (freqs < 1000.0)].mean((1, 2)) + 1e-12
    g25 = P[:, (freqs >= 2500.0) & (freqs < 4500.0)].median(1).values.mean(1) + 1e-12
    g45 = P[:, (freqs >= 4500.0) & (freqs < 6000.0)].median(1).values.mean(1) + 1e-12
    return torch.stack([10.0 * torch.log10(g25 / body), 10.0 * torch.log10(g45 / body)], 1)


def _pre(v, c=0.95):
    return v[..., 1:] - c * v[..., :-1]


def build_alignment_bank(di, stem, sr, train_mask=None, max_ms=500):
    """Build time-aligned target tracks and stratified multi-snapshot start indices for all stereo channels."""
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
        lag, sim, act = tm.align(ref, st, sr, max_ms=max_ms)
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
                j0 = s0 + int(lag[k])
                if 0 <= j0 and j0 + (s1 - s0) <= n:
                    aligned[s0:s1] = st[j0:j0 + (s1 - s0)]
                    mask[s0:s1] = float(min(1.0, (sim[k] - 0.20) / 0.35))
        tracks.append((aligned, mask, float(np.mean(mask > 0.2))))
    return tracks


def neural_album_match(
    nam_json: dict,
    di: np.ndarray,
    stem: np.ndarray,
    sr: int,
    in_db: float,
    hpf_hz: float,
    mid_db: float,
    cab_ir: np.ndarray,
    pedal_settings=None,
    train_mask=None,
    widen_channels=(48, 48),
    steps: int = 500,
    lr: float = 2.0e-4,
    batch: int = 4,
    crop_s: float = 1.0,
    album_w: float = 1.0,
    mr_w: float = 1.0,
    env_w: float = 0.7,
    harm_w: float = 0.85,
    grit_w: float = 0.5,
    teacher_w: float = 0.40,
    sens_w: float = 1.2,
    gate_w: float = 3.2,
    reg_w: float = 0.012,
    init_json=None,
    seed: int = 42,
    device=None,
    log=print,
):
    """Train a widened (32+32) AVX-compatible WaveNet directly toward multi-snapshot album guitar
    while preserving multi-level playability, quiet sustain, and noise/silence gating.
    """
    import tubforge_engine as te
    torch.manual_seed(seed)
    rng = np.random.default_rng(seed)

    nsr = int(nam_json.get("sample_rate") or 48000)
    di = np.asarray(di, dtype=np.float32)
    n_di = len(di)

    # 1. Build real modular amp input (pedal + pre_chain + resample + gain)
    def front(v):
        if pedal_settings and pedal_settings[0]:
            import rig_bank as rb
            v = rb.pedal(v, sr, *pedal_settings)
        return amp_input(v, sr, nsr, in_db, hpf_hz, mid_db, 0.0, 0.0)

    x_mr = front(di)
    n_mr = len(x_mr)

    # Noise pool for joint noise-suppression + silence gating
    act_di = te.extract_active(di, sr, -50.0)
    lvl = float(np.sqrt(np.mean(act_di ** 2))) + 1e-9 if len(act_di) else 1e-3
    ref_nz = lvl * 10.0 ** (-70.0 / 20.0)
    deltas = [front(di + ref_nz * nz) - x_mr for nz in make_noises(n_di, sr, seed=seed + 5)]
    room = measured_noise(di, sr, lvl)
    if room is not None:
        deltas.append(front(di + ref_nz * room) - x_mr)

    # Resample cab IR to model rate
    g_sr = math.gcd(sr, nsr)
    cab_mr = (resample_poly(np.asarray(cab_ir, dtype=np.float64), nsr // g_sr, sr // g_sr)[:2048].astype(np.float32)
              if sr != nsr else np.asarray(cab_ir, dtype=np.float32)[:2048])

    # 2. Build multi-snapshot aligned tracks (both L & R stereo channels)
    tracks_sr = build_alignment_bank(di, stem, sr, train_mask=train_mask, max_ms=500)
    tracks_mr = []
    for aligned, mask, cov in tracks_sr:
        if sr != nsr:
            al_m = resample_poly(aligned.astype(np.float64), nsr // g_sr, sr // g_sr).astype(np.float32)[:n_mr]
            mk_m = resample_poly(mask.astype(np.float64), nsr // g_sr, sr // g_sr).astype(np.float32)[:n_mr]
        else:
            al_m, mk_m = aligned[:n_mr], mask[:n_mr]
        tracks_mr.append((al_m, mk_m, cov))

    # Build stratified snapshot start pools across the song for aligned training
    L = int(crop_s * nsr)
    rf = CLEAN_RF
    snap_pools = []
    for ch_idx, (al_m, mk_m, cov) in enumerate(tracks_mr):
        if cov < 0.12:
            continue
        # Require at least 40% aligned frames inside each 1.0 s snapshot
        win_cov = np.convolve((mk_m > 0.25).astype(np.float32), np.ones(L) / L, mode="valid")
        valid_starts = np.flatnonzero(win_cov[rf:min(len(win_cov), n_mr - L)] > 0.35) + rf
        if len(valid_starts) < 12:
            continue
        # Stratify into up to 12 time buckets across the song so every section is sampled equally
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
    log(f"[NeuralMatch] Widening { [lc['channels'] for lc in nam_json['config']['layers']] } -> {list(widen_channels)}, "
        f"aligned_tracks={len(snap_pools)}, max_cov={total_cov*100:.1f}%")

    # 3. Create frozen teacher (original stock NAM) and widened trainable student (or continue from init_json)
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

    opt = torch.optim.Adam(student.parameters(), lr=lr)
    sched = torch.optim.lr_scheduler.LambdaLR(
        opt, lambda s: min(1.0, (s + 1) / 30) * (0.12 + 0.88 * 0.5 * (1.0 + math.cos(math.pi * min(1.0, s / steps))))
    )
    cab_t = torch.from_numpy(cab_mr).flip(0).view(1, 1, -1).to(dev)
    C = cab_t.shape[-1]

    # 4-resolution STFT filterbanks (CPU for DirectML compatibility)
    mr_specs = [
        (256,   64, _mel_fb(256,  nsr, n_mels=28, fmin=120.0, fmax=8000.0)),   # Sharp pick-attack snap
        (512,  128, _mel_fb(512,  nsr, n_mels=40, fmin=100.0, fmax=8000.0)),   # Transient / chug punch
        (2048, 512, _mel_fb(2048, nsr, n_mels=64, fmin=80.0,  fmax=8000.0)),   # Note body / midrange
        (4096, 1024, _mel_fb(4096, nsr, n_mels=80, fmin=70.0, fmax=8000.0)),   # Chord harmonics / low end
    ]
    freqs_4k = torch.from_numpy(np.fft.rfftfreq(4096, 1.0 / nsr).astype(np.float32))

    # Active playing & gap masks for joint multi-level stability + silence gate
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

    with torch.no_grad():
        ls = np.flatnonzero(act_mr[rf:n_mr - L] > np.percentile(act_mr, 99) * 10.0 ** (-12.0 / 20.0)) + rf
        lb = torch.stack([xt[i - rf:i + L] for i in rng.choice(ls if len(ls) else play_starts, size=6)]).unsqueeze(1).to(dev)
        p_ref = float((F.conv1d(teacher(lb), cab_t)[:, 0, rf - C + 1:] ** 2).mean()) + 1e-12

    # Unaligned multi-quantile target reference (always computed for distribution anchor / free-play)
    st_ref = np.asarray(stem[:n_di], dtype=np.float32).reshape(n_di, -1)[:, :2]
    st_ch = st_ref[:, 0] if sr == nsr else resample_poly(st_ref[:, 0].astype(np.float64), nsr // g_sr, sr // g_sr).astype(np.float32)
    with torch.no_grad():
        P_tgt_all = _stft_pow(torch.from_numpy(st_ch[:n_mr]).unsqueeze(0), 2048, 512)
        M_tgt_all = 10.0 * torch.log10(torch.einsum("mf,bft->bmt", mr_specs[2][2], P_tgt_all) + 1e-9)[0]
        keep_t = M_tgt_all.mean(0) > M_tgt_all.mean(0).max() - 28.0
        M_tgt_q = torch.quantile(M_tgt_all[:, keep_t], torch.tensor([0.25, 0.50, 0.75]), dim=1)
        M_tgt_q = M_tgt_q - M_tgt_q.mean(dim=1, keepdim=True)

    t0 = time.time()
    hist = []
    log_step = max(1, steps // 10)
    L_stab = int(0.45 * nsr)

    for step in range(steps):
        loss = torch.zeros((), device=dev)
        alb_val = 0.0
        harm_val = 0.0
        stab_val = 0.0

        # ---- PART A: Multi-Snapshot Multi-Resolution Album Matching (STRICTLY MASKED to aligned frames!) ----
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
            # Teach the widened WaveNet to keep clean album tone & low fizz across weaker (-4 dB) and hotter (+4 dB) pickups
            if rng.random() < 0.35:
                jit = torch.from_numpy((10.0 ** (rng.uniform(-4.0, 4.0, size=(batch, 1, 1)) / 20.0)).astype(np.float32)).to(dev)
                xb = xb * jit
            yb = torch.stack(yb_list)  # CPU
            mb = torch.stack(mb_list)  # CPU, per-sample alignment confidence [0..1]

            amp_s = forward_grad(student, xb)[:, :, rf:]
            wet_s = F.conv1d(F.pad(amp_s, (C - 1, 0)), cab_t)[:, 0, :].to("cpu")

            # Level-match ONLY on aligned active samples (never divide by zero-filled unaligned regions!)
            m_act = (mb > 0.25).float()
            y_pow = ((yb ** 2) * m_act).sum(1, keepdim=True) / m_act.sum(1, keepdim=True).clamp_min(1.0)
            w_pow = ((wet_s ** 2) * m_act).sum(1, keepdim=True) / m_act.sum(1, keepdim=True).clamp_min(1.0)
            g_match = (y_pow / (w_pow + 1e-9)).sqrt().detach()
            wet_m = wet_s * g_match

            # 1. 4-resolution STFT log-mel loss (256 snap, 512 transient, 2048 body, 4096 harmonic), MASKED to aligned frames!
            mr_loss = torch.zeros(())
            for (n_fft, hop, fb), w_res in zip(mr_specs, (0.15, 0.25, 0.35, 0.25)):
                Pw = _stft_pow(wet_m, n_fft, hop)
                Py = _stft_pow(yb, n_fft, hop)
                # Downsample alignment mask to STFT frames (frame is valid only if >=80% aligned)
                mf = F.avg_pool1d(m_act.unsqueeze(1), n_fft, stride=hop)[:, 0, :Pw.shape[2]]
                valid = (mf > 0.80).float()  # (B, T)
                if valid.sum() < 2.0:
                    continue
                Mw = 10.0 * torch.log10(torch.einsum("mf,bft->bmt", fb, Pw) + 1e-9)
                My = 10.0 * torch.log10(torch.einsum("mf,bft->bmt", fb, Py) + 1e-9)
                # Remove per-frame mean loudness offset so network matches spectral SHAPE & timbre, not stem volume
                Mw_s = Mw - Mw.mean(dim=1, keepdim=True)
                My_s = My - My.mean(dim=1, keepdim=True)
                shifts = (-2, -1, 0, 1, 2) if n_fft <= 2048 else (-1, 0, 1)
                e_mr = torch.stack([(Mw_s.roll(sh, 2) - My_s).abs().mean(1) for sh in shifts], 0).amin(0)  # (B, T)
                e_mr = (e_mr[:, 2:-2] * valid[:, 2:-2]).sum() / valid[:, 2:-2].sum().clamp_min(1.0)
                mr_loss = mr_loss + w_res * (e_mr / 4.0)  # normalized scale (~0.5-1.0)

                # 2. Frame-level envelope / pick-attack dynamics on the 512-pt transient STFT (masked!)
                if n_fft == 512 and env_w > 0.0:
                    ew = 10.0 * torch.log10(Pw.sum(1) + 1e-9)
                    ey = 10.0 * torch.log10(Py.sum(1) + 1e-9)
                    dw = ew[:, 1:] - ew[:, :-1]
                    dy = ey[:, 1:] - ey[:, :-1]
                    vd = valid[:, 1:] * valid[:, :-1]
                    if vd[:, 2:-2].sum() >= 2.0:
                        env_l = torch.stack([(dw.roll(sh, 1) - dy).abs() for sh in (-2, -1, 0, 1, 2)], 0).amin(0)
                        env_l = (env_l[:, 2:-2] * vd[:, 2:-2]).sum() / vd[:, 2:-2].sum().clamp_min(1.0)
                        mr_loss = mr_loss + env_w * (env_l / 4.0)

                # 3. 4-band fine-structure harmonicity + inter-harmonic grit floor on 4096-pt STFT (masked!)
                if n_fft == 4096:
                    # Only evaluate harmonicity & grit on batches/frames that are aligned
                    w_v = valid.unsqueeze(1)  # (B, 1, T)
                    if w_v.sum() >= 2.0:
                        Pw_v = Pw * w_v + 1e-12
                        Py_v = Py * w_v + 1e-12
                        hw = _harmonicity_4band(Pw_v, freqs_4k)
                        hy = _harmonicity_4band(Py_v, freqs_4k).detach()
                        h_diff = hy - hw
                        harm_l = (F.relu(h_diff) * 1.5 + F.relu(-h_diff) * 0.3).mean()
                        gw = _grit_floor(Pw_v, freqs_4k)
                        gy = _grit_floor(Py_v, freqs_4k).detach()
                        grit_l = F.relu(gw - gy - 0.15).clamp(0.0, 5.0).mean()
                        harm_val = float(harm_l)
                        mr_loss = mr_loss + harm_w * harm_l + grit_w * (grit_l / 3.0)

            alb_val = float(mr_loss)
            loss = loss + (album_w * mr_w * mr_loss).to(dev)

        # ---- PART B: Multi-Level Stability + Noise Suppression + Silence Gate (keeps real-amp feel!) ----
        s_st = rng.choice(play_starts, size=3)
        xb_st = torch.stack([xt[i - rf:i + L_stab] for i in s_st])
        ng = 10.0 ** (rng.uniform(-10.0, 10.0, size=3) / 20.0)
        nb_st = torch.stack([dts[int(rng.integers(len(dts)))][i - rf:i + L_stab] * float(g_) for i, g_ in zip(s_st, ng)])
        ngt = torch.from_numpy((ng ** 2).astype(np.float32)).to(dev)
        # Span soft (-36 dB), normal (-6..+2 dB), and hot (+2..+6 dB) pickup levels!
        ldb = np.array([rng.uniform(-36.0, -10.0), rng.uniform(-4.0, 2.0), rng.uniform(2.0, 6.0)], dtype=np.float32)
        lv_ = (10.0 ** (ldb / 20.0)).astype(np.float32)
        gm = torch.from_numpy(np.stack([gap_mask(env_mr[i:i + L_stab] * l_) for i, l_ in zip(s_st, lv_)])).to(dev)
        lvl_t = torch.from_numpy(lv_.reshape(-1, 1))
        xb_st = (xb_st * lvl_t).unsqueeze(1).to(dev)
        nb_st = nb_st.unsqueeze(1).to(dev)

        with torch.no_grad():
            yt_st = F.conv1d(teacher(xb_st), cab_t)[:, 0, rf - C + 1:]
        yc_st = F.conv1d(forward_grad(student, xb_st), cab_t)[:, 0, rf - C + 1:]
        yn_st = F.conv1d(forward_grad(student, xb_st + nb_st), cab_t)[:, 0, rf - C + 1:]

        wn = 1.0 - gm
        pw = ((yt_st ** 2) * wn).mean(-1).clamp_min(0.003 * p_ref)
        pwh = ((_pre(yt_st) ** 2) * wn[:, 1:]).mean(-1).clamp_min(1e-10)
        # Gentle teacher anchor (keeps soft/hot gain staging & sustain alive without blocking album tone!)
        e_t = (((yc_st - yt_st) ** 2) * wn).mean(-1) / pw
        sn = ((yn_st - yc_st) ** 2).mean(-1) / pw / ngt
        snh = (_pre(yn_st - yc_st) ** 2).mean(-1) / pwh / ngt
        stab_l = (teacher_w * e_t + sens_w * (sn + 0.6 * snh)).mean()

        # Pure-noise & pause silence gate inside the amp
        gp = ((yn_st ** 2) * gm).sum(-1) / (gm.sum(-1) + 1.0) + ((yc_st ** 2) * gm).sum(-1) / (gm.sum(-1) + 1.0)
        has_gap = (gm.sum(-1) > 0.02 * nsr).float()
        sil1 = (torch.sqrt(gp / p_ref + 1e-9) * has_gap).sum() / has_gap.sum().clamp_min(1.0)
        sg = 10.0 ** (rng.uniform(-22.0, 14.0, size=2) / 20.0)
        si = rng.integers(rf, n_mr - L_stab, size=2)
        zb = torch.stack([dts[int(rng.integers(len(dts)))][i - rf:i + L_stab // 2] * float(g_) for i, g_ in zip(si, sg)]).unsqueeze(1).to(dev)
        yz = F.conv1d(forward_grad(student, zb), cab_t)[:, 0, rf - C + 1:]
        sil2 = torch.sqrt((yz ** 2).mean(-1) / p_ref + 1e-9).mean()
        loss = loss + stab_l + gate_w * (sil1 + sil2)
        stab_val = float(stab_l)

        # Free-play multi-quantile distribution match (strong when unaligned, light anchor when aligned)
        if not has_aligned or step % 4 == 0:
            Pw_q = _stft_pow(yc_st.to("cpu"), 2048, 512)
            Mw_q = 10.0 * torch.log10(torch.einsum("mf,bft->bmt", mr_specs[2][2], Pw_q) + 1e-9)
            Mw_flat = Mw_q.permute(1, 0, 2).reshape(Mw_q.shape[1], -1)
            q_w = torch.quantile(Mw_flat, torch.tensor([0.25, 0.50, 0.75]), dim=1)
            q_w = q_w - q_w.mean(dim=1, keepdim=True)
            dist_l = (q_w - M_tgt_q).abs().mean()
            loss = loss + ((0.8 if not has_aligned else 0.15) * dist_l).to(dev)

        if reg_w > 0.0:
            reg_l = sum(((p - p0) ** 2).sum() for p, p0 in zip(student.parameters(), theta0))
            loss = loss + reg_w * reg_l

        opt.zero_grad()
        loss.backward()
        torch.nn.utils.clip_grad_norm_(student.parameters(), 1.0)
        opt.step()
        sched.step()
        hist.append((alb_val, harm_val, stab_val, float(sil2)))

        if step % log_step == 0 or step == steps - 1:
            m = np.mean(hist[-log_step:], axis=0)
            log(f"[NeuralMatch] step {step + 1}/{steps}: album={m[0]:.3f}, harm={m[1]:.3f}, "
                f"stab={m[2]:.3f}, noise={20*math.log10(m[3]+1e-9):.1f} dB ({time.time() - t0:.0f}s)")

    student.eval()
    out_json = copy.deepcopy(wide_json)
    out_json["weights"] = export_weights(student, wide_json).tolist()
    return out_json, dict(
        seconds=round(time.time() - t0, 1),
        channels=list(widen_channels),
        weights=len(out_json["weights"]),
        aligned_tracks=len(snap_pools),
        album_first=float(np.mean([h[0] for h in hist[:20]])),
        album_last=float(np.mean([h[0] for h in hist[-20:]])),
    )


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
    """Stage 3 fast post-neural rig polish (general, ~10 s, zero extra backprop).

    Auditions fine input gain micro-trim (+-2 dB), pedal tone tweak (if pedal active),
    and real-time cabinet low-cut / high-cut (cabLow / cabHigh) around the trained neural amp,
    scoring against BOTH the stereo stem (per-side aligned section_match + grit floor) AND
    guitar-dominant regions of the stereo mix. Keeps changes only when they clearly improve.
    """
    import tubforge_engine as te
    import rig_bank as rb
    import section_match as sm
    from scipy.signal import fftconvolve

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

    # Baseline before Stage 3
    best_in = float(in_db)
    best_pedal = tuple(pedal_settings)
    best_lo, best_hi = 20.0, 20000.0
    best_wet = render_amp(best_in, best_pedal)
    base_obj, base_sc, base_grit = score_wet(best_wet)
    best_obj, best_sc, best_grit = base_obj, base_sc, base_grit

    # 1. Input gain micro-trim (+-2 dB)
    for delta in (-2.0, -1.0, 1.0, 2.0):
        cand_in = round(in_db + delta, 2)
        w = render_amp(cand_in, best_pedal)
        obj, sc, gr = score_wet(w)
        if obj > best_obj + 0.08:
            best_obj, best_sc, best_grit, best_in, best_wet = obj, sc, gr, cand_in, w

    # 2. Pedal tone micro-trim (only if a drive pedal is active)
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

    # 3. Cabinet low-cut & high-cut sweep (real-time RigEffects.h biquads)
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
