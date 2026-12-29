"""Clean amp: the chosen amp network is retrained to ignore noise on its input.

A high-gain amp amplifies whatever rides on a note (hiss, hum, the dither of a 16-bit file, string and pick scrape)
far more than the note itself: with a matched metal rig, a hiss 70 dB under the DI comes out only ~20 dB under the
chords, as hash.  A gate cannot remove it (the note is sounding) and filtering the DI hardly helps (measured in
bench/clean_proto.py): it is the amp's own gain structure.

So the amp itself is taught.  The original network is the teacher, a copy of it is the student:

    student(DI + noise)  must equal  teacher(DI)

over many crops of the player's DI, with noise of random level and colour (hiss, pink, mains hum).  What the teacher
makes of the note stays; what it makes of the noise cannot be predicted from a noisy input, so the student learns to
leave it out.  Same architecture, same size, new weights: an ordinary .nam model, no extra CPU and no latency in the
plugin.

As built (clean_train): the student equals the teacher on the clean DI, a hiss or hum added to its input may change
its output as little as possible, and with nothing but noise coming in it stays silent (the gate, inside the amp).
"student(DI + noise) = teacher(DI)" alone did not learn; the noise term has to be asked for directly.
"""
import math, time
import numpy as np
import torch
import torch.nn.functional as F

from amp_finetune import forward_grad, export_weights

RF = 4608            # receptive-field warm-up dropped from the loss (a standard NAM WaveNet sees 4093 samples)


def make_noises(n: int, sr: int, seed: int = 5):
    """Unit-RMS noise colours a DI really carries: white hiss, pink hiss, mains hum with harmonics (50 and 60 Hz), mixes."""
    rng = np.random.default_rng(seed)
    def unit(v): return (v / (np.sqrt(np.mean(v ** 2)) + 1e-12)).astype(np.float32)
    white = lambda: rng.standard_normal(n)
    def pink():
        X = np.fft.rfft(rng.standard_normal(n)); f = np.fft.rfftfreq(n, 1 / sr); f[0] = f[1]
        return np.fft.irfft(X / np.sqrt(f), n)
    def hum(f0):
        t = np.arange(n) / sr; v = np.zeros(n)
        for h in range(1, 40):
            v += rng.uniform(0.2, 1.0) / h ** rng.uniform(0.6, 1.4) * np.sin(2 * np.pi * f0 * h * t + rng.uniform(0, 6.28))
        return v
    out = [unit(white()), unit(pink()), unit(white() + 2.0 * unit(pink())), unit(unit(hum(50.0)) + 0.5 * unit(white())),
           unit(unit(hum(60.0)) + 0.5 * unit(white())), unit(white()), unit(pink() + 0.3 * unit(hum(50.0))), unit(white())]
    return out


def _esr(a, b):
    return ((a - b) ** 2).mean(-1) / (b ** 2).mean(-1).clamp_min(1e-10)


def _pre(v, c=0.95):
    return v[..., 1:] - c * v[..., :-1]


def clean_train(nam_json, x_clean, deltas, cab, steps=1500, lr=4e-4, crop_s=0.5, batch=5, lo_db=-10.0, hi_db=10.0,
                hf_w=1.0, log=print, seed=0, device=None, stay=0.0, sens_w=0.0, init_json=None, gate_w=3.0, max_seconds=0.0,
                chords=None, chord_w=0.03, attack_w=1.0, keep_w=0.02):
    """x_clean: the amp's input as it will be played (pre-processed, gained DI at the model's rate, float32).
    deltas: list of arrays, what each noise adds to that input at the reference level (so the pre-processing is included).
    cab: the cab to listen through (model rate).  lo_db..hi_db: noise level range around the reference, per crop.

    Three things are asked of the student at once:
      tone    : on the clean DI it is the teacher, wherever a note sounds - also when the DI is played up to 46 dB
                softer (quiet and dying notes keep their sustain)
      noise   : what a hiss or hum changes in its output is penalised (sens_w)
      chords  : (chords = a pool of test chords, see chord_pool) what lies BETWEEN a chord's harmonics during its
                sustain is penalised against what lies ON them (chord_w), while the first 90 ms of the strum stay
                the teacher's waveform (attack_w) and the harmonics of every band stay as loud as the teacher's
                band (keep_w): clearer chords, the bite of the attack kept.  Clarity and single-note distortion
                trade about one for one, so the engine's check limits how far this may go.
      silence : the gate, inside the amp.  With nothing but noise coming in - in the pauses of the DI and on pure noise
                at any level up to 15 dB over the reference - it stays silent (gate_w).  It has to tell a quiet note
                from noise by the waveform it sees (85 ms), not by level, so it does not cut notes the way a
                threshold does.
    Returns (new nam_json, info)."""
    import tubforge_engine as t
    import gpu_backend as gpu
    from scipy.ndimage import maximum_filter1d, minimum_filter1d
    torch.manual_seed(seed); rng = np.random.default_rng(seed)
    sr = int(nam_json.get("sample_rate") or 48000)
    # the teacher is always the original amp; the student may start from an earlier round's result
    teacher = t.OfficialNamWaveNet(nam_json).float(); student = t.OfficialNamWaveNet(init_json or nam_json).float()
    dev = device if device is not None else torch.device("cpu")
    try:
        teacher = teacher.to(dev); student = student.to(dev)
    except Exception:
        dev = torch.device("cpu"); teacher = teacher.to(dev); student = student.to(dev)
    student.train()
    theta0 = [p.detach().clone() for p in student.parameters()]
    for p in student.parameters():
        p.requires_grad_(True)
    opt = gpu.make_optimizer(student.parameters(), lr=lr, dev=dev)
    lr_mult = lambda s: min(1.0, (s + 1) / 40) * (0.15 + 0.85 * 0.5 * (1 + math.cos(math.pi * min(1.0, s / max(1, steps)))))
    cab_t = torch.from_numpy(np.asarray(cab, dtype=np.float32)).flip(0).view(1, 1, -1).to(dev)
    L = int(crop_s * sr); C = cab_t.shape[-1]
    x = np.asarray(x_clean, dtype=np.float32); n = len(x)
    act = np.convolve(np.abs(x), np.ones(2400) / 2400, mode="same")
    thr = np.percentile(act, 99) * 10 ** (-45 / 20)                 # crops start anywhere a note sounds, dying notes included
    starts = np.flatnonzero(act[RF:n - L] > thr) + RF
    if len(starts) < 10:
        log("[Clean amp] not enough playing in the DI; skipped")
        return nam_json, {"skipped": True}
    # where nothing is played: the level (largest |x| within +-10 ms) more than 60 dB under the playing level, and at
    # least 40 ms after it fell there (the cab is still ringing before that)
    w20 = int(0.020 * sr) | 1
    env = maximum_filter1d(np.abs(x), size=w20, mode="nearest").astype(np.float32)
    live = env[env > env.max() * 1e-2]
    play = float(np.percentile(live, 90)) if len(live) else float(env.max() + 1e-9)
    gap_thr = play * 10 ** (-60 / 20)
    def gap_mask(e):                                                # e: env of the crop, already scaled
        g_ = (e < gap_thr).astype(np.float32)
        return minimum_filter1d(g_, size=int(0.040 * sr), origin=int(0.020 * sr) - 1, mode="nearest")   # starts 40 ms late
    xt = torch.from_numpy(x); dts = [torch.from_numpy(np.asarray(d, dtype=np.float32)) for d in deltas]
    with torch.no_grad():                                           # the teacher's loud level through the cab
        ls = np.flatnonzero(act[RF:n - L] > np.percentile(act, 99) * 10 ** (-12 / 20)) + RF
        lb = torch.stack([xt[i - RF:i + L] for i in rng.choice(ls if len(ls) else starts, size=8)]).unsqueeze(1).to(dev)
        p_ref = float((F.conv1d(teacher(lb), cab_t)[:, 0, RF - C + 1:] ** 2).mean()) + 1e-12
    n_sil = 2 if gate_w > 0.0 else 0
    use_chords = chords is not None and chord_w > 0.0 and sens_w > 0.0
    fft_dev = dev if gpu.supports_complex_fft(dev) else torch.device("cpu")
    if use_chords:
        ch_x, ch_m = chords                                         # (N, RF + L) amp input, (N, bins) harmonic masks
        ch_f = torch.fft.rfftfreq(CH_FFT, 1 / sr).to(fft_dev)
        ch_band = ((ch_f >= 250) & (ch_f <= 9000))                  # up to 9 kHz: real harmonics where a high-gain amp makes fizz
        ch_win = torch.hann_window(int(0.28 * sr), device=fft_dev); ch_a = int(0.14 * sr); ch_att = int(0.11 * sr)
        ch_spec = lambda y: torch.fft.rfft(y[:, ch_a:ch_a + len(ch_win)] * ch_win, CH_FFT).abs() ** 2
    t0 = time.time(); hist = []; hist_s = []; hist_g = []; hist_c = []; log_step = max(1, steps // 6)
    for step in range(steps):
        opt.param_groups[0]["lr"] = lr * lr_mult(step)
        s = rng.choice(starts, size=batch)
        xb = torch.stack([xt[i - RF:i + L] for i in s])
        ng = 10 ** (rng.uniform(lo_db, hi_db, size=batch) / 20)
        nb = torch.stack([dts[rng.integers(len(dts))][i - RF:i + L] * float(g_) for i, g_ in zip(s, ng)])
        ngt = torch.from_numpy((ng ** 2).astype(np.float32)).to(dev)             # the penalty counts every noise level alike
        # played harder / softer; a third of the crops much softer (down to -46 dB): quiet and dying notes are notes and keep their sustain
        ldb = np.where(rng.random(batch) < 0.35, rng.uniform(-46.0, -6.0, size=batch), rng.uniform(-6.0, 4.0, size=batch))
        lv_ = (10 ** (ldb / 20)).astype(np.float32)
        gm = torch.from_numpy(np.stack([gap_mask(env[i:i + L] * l_) for i, l_ in zip(s, lv_)])).to(dev)   # 1 = nothing played
        lvl = torch.from_numpy(lv_.reshape(-1, 1))
        xb = (xb * lvl).unsqueeze(1).to(dev); nb = nb.unsqueeze(1).to(dev)       # the noise does not get softer with the playing
        with torch.no_grad():
            yt = F.conv1d(teacher(xb), cab_t)[:, 0, RF - C + 1:]
        if sens_w > 0.0:
            yc = F.conv1d(forward_grad(student, xb), cab_t)[:, 0, RF - C + 1:]
            yn = F.conv1d(forward_grad(student, xb + nb), cab_t)[:, 0, RF - C + 1:]
            wn = 1.0 - gm                                                        # tone counts where a note sounds
            pw = ((yt ** 2) * wn).mean(-1).clamp_min(0.003 * p_ref); pwh = ((_pre(yt) ** 2) * wn[:, 1:]).mean(-1).clamp_min(1e-10)
            e = (((yc - yt) ** 2) * wn).mean(-1) / pw; eh = ((_pre(yc - yt) ** 2) * wn[:, 1:]).mean(-1) / pwh
            sn = ((yn - yc) ** 2).mean(-1) / pw / ngt; snh = (_pre(yn - yc) ** 2).mean(-1) / pwh / ngt
            loss = (e + hf_w * eh + sens_w * (sn + hf_w * snh)).mean()
            hist_s.append(float(sn.mean()))
            if gate_w > 0.0:
                # silence in the pauses (clean and noisy input), as an amplitude ratio to the loud level
                gp = ((yn ** 2) * gm).sum(-1) / (gm.sum(-1) + 1.0) + ((yc ** 2) * gm).sum(-1) / (gm.sum(-1) + 1.0)
                has = (gm.sum(-1) > 0.02 * sr).float()
                sil = (torch.sqrt(gp / p_ref + 1e-9) * has).sum() / has.sum().clamp_min(1.0)
                # ... and on pure noise of any level from 25 dB under to 15 dB over the reference
                sg = 10 ** (rng.uniform(-25.0, 15.0, size=n_sil) / 20)
                si = rng.integers(RF, n - L, size=n_sil); Lz = L // 2                  # shorter crops: there is nothing to follow
                zb = torch.stack([dts[rng.integers(len(dts))][i - RF:i + Lz] * float(g_) for i, g_ in zip(si, sg)]).unsqueeze(1).to(dev)
                yz = F.conv1d(forward_grad(student, zb), cab_t)[:, 0, RF - C + 1:]
                sil2 = torch.sqrt((yz ** 2).mean(-1) / p_ref + 1e-9).mean()
                loss = loss + gate_w * (sil + sil2)
                hist_g.append(float(sil2))
            if use_chords:
                ci = rng.integers(0, ch_x.shape[0], size=4)
                cb = ch_x[ci].unsqueeze(1).to(dev); cm = ch_m[ci].to(fft_dev)
                with torch.no_grad():
                    ct = F.conv1d(teacher(cb), cab_t)[:, 0, RF - C + 1:].to(fft_dev)
                cs = F.conv1d(forward_grad(student, cb), cab_t)[:, 0, RF - C + 1:].to(fft_dev)
                Xs, Xt = ch_spec(cs), ch_spec(ct)
                chir = 10 * torch.log10((Xs * (cm & ch_band)).sum(1) / ((Xs * (~cm & ch_band)).sum(1) + 1e-20) + 1e-20)
                lev = (10 * torch.log10((cs ** 2).mean(-1) / (ct ** 2).mean(-1).clamp_min(1e-12))).abs().mean()
                att = (((cs[:, :ch_att] - ct[:, :ch_att]) ** 2).mean(-1) / (ct[:, :ch_att] ** 2).mean(-1).clamp_min(1e-10)).mean()
                keep = torch.stack([10 * torch.log10((Xs * (cm & (ch_f >= lo_) & (ch_f < hi_))).sum(1) + 1e-20)
                                    - 10 * torch.log10((Xt * ((ch_f >= lo_) & (ch_f < hi_))).sum(1) + 1e-20) for lo_, hi_ in CH_BANDS], 1).abs().mean()
                loss = loss + (chord_w * (-chir.mean()) + 0.02 * lev + attack_w * att + keep_w * keep).to(loss.device)
                hist_c.append(float(chir.mean()))
        else:
            ys = F.conv1d(forward_grad(student, xb + nb), cab_t)[:, 0, RF - C + 1:]
            e = _esr(ys, yt); eh = _esr(_pre(ys), _pre(yt))
            loss = (e + hf_w * eh).mean()
        if stay > 0.0:
            loss = loss + stay * sum(((p - p0) ** 2).sum() for p, p0 in zip(student.parameters(), theta0))
        opt.zero_grad(); loss.backward()
        gpu.clip_grad_norm_safe(student.parameters(), 1.0, dev)
        opt.step()
        hist.append((float(e.mean()), float(eh.mean())))
        out_of_time = max_seconds > 0.0 and step >= 40 and time.time() - t0 > max_seconds     # a slow PC: stop here
        if step % log_step == 0 or step == steps - 1 or out_of_time:
            m = np.mean(hist[-log_step:], 0)
            sv = f", noise let through {10 * math.log10(np.mean(hist_s[-log_step:]) + 1e-12):.1f} dB" if hist_s else ""
            gv = f", output on pure noise {20 * math.log10(np.mean(hist_g[-log_step:]) + 1e-9):.1f} dB" if hist_g else ""
            cv = f", training-chord clarity {np.mean(hist_c[-log_step:]):.1f} dB" if hist_c else ""
            log(f"[Clean amp] step {step + 1}/{steps}: error {10 * math.log10(m[0] + 1e-12):.1f} dB, highs {10 * math.log10(m[1] + 1e-12):.1f} dB{sv}{gv}{cv} ({time.time() - t0:.0f} s)")
        if out_of_time:
            log(f"[Clean amp] time budget of {max_seconds:.0f} s reached after {step + 1} of {steps} steps")
            break
    student.eval()
    new = dict(nam_json); new["weights"] = export_weights(student, nam_json).tolist()
    return new, {"seconds": time.time() - t0, "err_first": float(np.mean(hist[:20], 0)[0]), "err_last": float(np.mean(hist[-20:], 0)[0])}


CH_FFT = 16384
CH_BANDS = [(250, 500), (500, 1000), (1000, 2000), (2000, 5000), (5000, 9000)]


def chord_pool(sr, nsr, peak, length, to_amp_input, n=64, seed=9):
    """n random strummed chords (3-5 notes within two octaves, E2-G4 region, +-8 cents, strings 4-14 ms apart) at about
    the DI's peak level, as the amp's input at the model's rate.  Returns (inputs (n, RF + length), masks of the
    FFT bins on the chords' harmonics)."""
    import chord_meter as cm
    rng = np.random.default_rng(seed)
    freqs = np.fft.rfftfreq(CH_FFT, 1 / nsr); xs, masks = [], []
    semis = np.arange(-8, 20)
    for _ in range(n):
        root = 82.41 * 2 ** (rng.choice(semis) / 12.0) * 2 ** (rng.uniform(-8, 8) / 1200.0)
        iv = rng.choice([2, 3, 4, 5, 7, 9, 10, 11, 12, 14, 15, 16], size=int(rng.integers(2, 5)), replace=False)
        notes = [f for f in [root] + [root * 2 ** (i / 12.0) for i in iv] if f < 420.0] or [root]
        x = np.zeros(int(0.62 * sr))
        for i, f in enumerate(sorted(notes)):
            s = int((0.02 + 0.001 * rng.uniform(4, 14) * i) * sr)
            y = cm.pluck(f, 0.6, sr, pick=rng.uniform(0.12, 0.25), seed=int(rng.integers(1 << 30)))
            x[s:s + len(y)] += y[:len(x) - s]
        x *= peak * 10 ** (rng.uniform(-4, 2) / 20) / (np.max(np.abs(x)) + 1e-9)
        v = to_amp_input(x.astype(np.float32))[:length]
        xs.append(np.pad(v, (RF, length - len(v))))
        m = np.zeros(len(freqs), bool)
        for f in notes:
            h = 1
            while h * f < 9500:
                m |= np.abs(freqs - h * f) <= max(h * f * (2 ** (25 / 1200) - 1), 9.0); h += 1
        masks.append(m)
    return torch.from_numpy(np.stack(xs).astype(np.float32)), torch.from_numpy(np.stack(masks))


def amp_input(di, sr, nsr, in_db, hpf_hz, mid_db, att_b, sus_t):
    """The amp's input exactly as tubforge_engine.run_nam_audio builds it, at the model's rate."""
    import tubforge_engine as t
    from scipy.signal import resample_poly
    x = t.pre_chain(np.asarray(di, dtype=np.float32), sr, hpf_hz, mid_db, 1100.0, att_b, sus_t)
    g = math.gcd(sr, nsr)
    x = resample_poly(np.asarray(x, dtype=np.float64), nsr // g, sr // g) if sr != nsr else x
    return (np.asarray(x, dtype=np.float32) * np.float32(10.0 ** (in_db / 20.0))).astype(np.float32)


_SETUP = {}             # clean_amp(): the amp's input, the noises and the cab are the same in every round of a capture


def measured_noise(di, sr, level):
    """Use stationary quiet spans only. Reject digital silence, attack tails and sustained notes."""
    hop = int(sr * .05)
    frames = di[:len(di)//hop*hop].reshape(-1,hop)
    rms = np.sqrt(np.mean(frames**2,axis=1))
    for i in range(0,len(rms)-9,2):
        local = rms[i:i+10]
        if local.min() < 1e-7 or local.max()>level*.01 or local.max()>1.65*local.min():
            continue
        room = frames[i:i+10].flatten()
        room -= room.mean()
        spectrum = abs(np.fft.rfft(room*np.hanning(len(room))))**2
        if spectrum.max() > .40*spectrum.sum():
            continue
        room /= np.sqrt(np.mean(room**2))+1e-12
        # Loop with a crossfade to avoid impulses at the splice.
        overlap = int(.01*sr)
        w = np.linspace(0,1,overlap)
        room[:overlap] = w*room[:overlap] + (1-w)*room[-overlap:]
        return np.resize(room[:-overlap],len(di))
    return None


def clean_amp(nam_json, di, sr, in_db, hpf_hz, mid_db, att_b, sus_t, cab_ir, steps=1500, noise_ref_db=-70.0, log=print, device=None, pedal_settings=None, **kw):
    """The engine's entry point.  noise_ref_db: centre of the trained noise range, in dB under the DI's playing level."""
    import tubforge_engine as t
    from scipy.signal import resample_poly
    nsr = int(nam_json.get("sample_rate") or 48000)
    di = np.asarray(di, dtype=np.float32)
    key = (len(di), sr, nsr, in_db, hpf_hz, mid_db, att_b, sus_t, noise_ref_db, tuple(pedal_settings or ()),
           hash(np.ascontiguousarray(di[::101]).tobytes()), hash(np.ascontiguousarray(cab_ir).tobytes()))
    hit = _SETUP.get(key)
    if hit is None:
        act = t.extract_active(di, sr, -50.0)
        lvl = float(np.sqrt(np.mean(act ** 2))) + 1e-9 if len(act) else 1e-3
        def front(v):
            if pedal_settings:
                from rig_bank import pedal
                v = pedal(v, sr, *pedal_settings)
            return amp_input(v, sr, nsr, in_db, hpf_hz, mid_db, att_b, sus_t)
        x0 = front(di)
        ref = lvl * 10 ** (noise_ref_db / 20)
        deltas = [front(di + ref * nz) - x0 for nz in make_noises(len(di), sr)]
        room = measured_noise(di, sr, lvl)
        if room is not None:
            deltas.append(front(di + ref*room) - x0)
            log("[Clean amp] included the DI's measured noise alongside generated hiss and hum")
        # a DI saved as a 16-bit file: its rounding error follows the notes and is at its worst as they start and die away
        q = (np.round(di * 32768.0) / 32768.0 - di).astype(np.float32)
        q *= ref / (float(np.sqrt(np.mean(q ** 2))) + 1e-12)
        deltas.append(front(di + q) - x0)
        g = math.gcd(sr, nsr)
        cab = resample_poly(np.asarray(cab_ir, dtype=np.float64), nsr // g, sr // g)[:2048] if sr != nsr else np.asarray(cab_ir)[:2048]
        chords = None
        try:
            peak = float(np.percentile(np.abs(di), 99.9))
            chords = chord_pool(sr, nsr, peak, int(0.5 * nsr), front)
        except Exception as e:
            log(f"[Clean amp] no chord training ({e})")
        _SETUP.clear(); _SETUP[key] = hit = (x0, deltas, cab, chords)
    x0, deltas, cab, chords = hit
    import gpu_backend as gpu
    try:
        return clean_train(nam_json, x0, deltas, cab, steps=steps, log=log, device=device, chords=chords, **kw)
    except Exception as e:
        if gpu.is_cpu_device(device):
            raise
        log(f"[Clean amp] GPU training failed ({str(e)[:140]}); retrying round on CPU")
        gpu.force_cpu(str(e)[:120])
        return clean_train(nam_json, x0, deltas, cab, steps=steps, log=log, device=torch.device("cpu"), chords=chords, **kw)


_CHECK_ORIG = {}        # check(): what is worked out for the ORIGINAL amp is the same in every round of a capture


def _third(y, mask, sr):
    """1/3-octave spectrum (125 Hz .. 6.3 kHz, mean removed) of the 10 ms frames in mask."""
    from scipy.signal import welch
    idx = np.repeat(mask, sr // 100)
    f, p = welch(y[:len(idx)][idx], sr, nperseg=2048)
    fc = 125 * 2 ** (np.arange(0, 18) / 3.0)
    v = np.array([10 * np.log10(p[(f >= c / 2 ** (1 / 6)) & (f < c * 2 ** (1 / 6))].mean() + 1e-20) for c in fc])
    return v - v.mean()


def _lin_db(v):
    return float(10 * np.log10(np.mean(np.asarray(v, dtype=np.float64) ** 2) + 1e-24))


def _under(lr, ly, m):
    """Level of r in dB under the level of y over the frames in m (lr, ly: their frame levels)."""
    return float(10 * np.log10(np.mean(10 ** (lr[m] / 10)) / np.mean(10 ** (ly[m] / 10))))


def check(orig_path, new_path, di, sr, cab_ir, run_kw, rel_db=-75.0):
    """Before/after, measured the same way on the whole DI with a hiss the training did not see (white, rel_db under
    the playing level):
      - noise let through under loud notes (all of them, and the 6 s where the original amp is at its worst:
        sustained chords) and under dying notes
      - the gate inside the amp: output on hiss alone, and on a hiss 20 dB louder (dB under the loud level)
      - still the same amp: difference between the two amps on the clean DI, tone shift of loud notes, of dying notes
        and of soft playing (the DI 20 dB down), level of dying notes and of soft playing
      - chord endings: level 80-140 ms after a chord is muted"""
    import tubforge_engine as t
    from scipy.signal import fftconvolve
    di = np.asarray(di, dtype=np.float32); hop = sr // 100
    lv = lambda v: t.frame_db(v, sr)
    d = lv(di); top = np.percentile(d, 90)
    ends, loud = t.chord_ends(d)
    dying = (d < top - 12) & (d > top - 30)
    # per sample, as long as the DI (frames cover whole hops only: a DI that is not a whole number of frames long
    # leaves the last few samples out, which are not loud)
    loud_s = np.zeros(len(di), dtype=bool)
    rep = np.repeat(loud, hop)[:len(di)]
    loud_s[:len(rep)] = rep
    lvl = 10 ** (np.median(d[loud]) / 20)
    hiss = (np.random.default_rng(1234).standard_normal(len(di)) * lvl * 10 ** (rel_db / 20)).astype(np.float32)
    hz = hiss[:int(3 * sr)]

    def render(path, v):
        return fftconvolve(t.run_nam_audio(path, v, sr, **run_kw), cab_ir, mode="full")[:len(di)].astype(np.float64)

    def side(path):
        """everything about one amp: clean render, noisy render, soft playing, output on hiss alone (two levels)"""
        s = {"y": render(path, di), "yn": render(path, di + hiss), "soft": render(path, di * 0.1)}
        s["ly"] = lv(s["y"]); s["lr"] = lv(s["yn"] - s["y"])
        s["loud_db"] = _lin_db(s["y"][loud_s[:len(s["y"])]])
        gap = lambda v: _lin_db(fftconvolve(t.run_nam_audio(path, v, sr, **run_kw), cab_ir, mode="full")[sr:len(hz)]) - s["loud_db"]
        s["gap"], s["gap20"] = gap(hz), gap(hz * 10.0)
        return s

    key = (orig_path, len(di), sr, rel_db, hash(np.ascontiguousarray(di[::101]).tobytes()),
           hash(np.ascontiguousarray(cab_ir).tobytes()), repr(sorted(run_kw.items())))
    A = _CHECK_ORIG.get(key)
    if A is None:
        A = side(orig_path)
        # the 6 s where the original lets the most through
        w = 600; best, wm = -1e9, loud
        for s0 in range(0, max(1, len(d) - w), 100):
            m = loud.copy(); m[:s0] = False; m[s0 + w:] = False
            if m.sum() > 50:
                h = _under(A["lr"], A["ly"], m)
                if h > best:
                    best, wm = h, m
        A["worst"] = wm
        _CHECK_ORIG.clear(); _CHECK_ORIG[key] = A
    B = side(new_path)
    a0, b0, wm = A["y"], B["y"], A["worst"]

    def tail(ly):
        return float(np.mean([np.mean(ly[e + 8:e + 14]) for e in ends]) - np.median(ly[loud])) if len(ends) >= 3 else None

    soft_db = lambda s: _lin_db(s["soft"][loud_s[:len(s["soft"])]])
    chord = {}
    try:
        import chord_meter as cm
        bx, marks = cm.meter_battery(lvl, sr)
        tt_ = np.arange(int(0.6 * sr)) / sr
        def chord_side(path):
            c = cm.meter_chir(fftconvolve(t.run_nam_audio(path, bx, sr, **run_kw), cab_ir, mode="full")[:len(bx)], marks, sr)
            th = []
            for f0 in (110.0, 220.0, 440.0):
                y = fftconvolve(t.run_nam_audio(path, (lvl * 1.4 * np.sin(2 * np.pi * f0 * tt_) * np.minimum(1.0, tt_ / 0.01)).astype(np.float32), sr, **run_kw), cab_ir, mode="full")
                s_ = y[int(0.2 * sr):int(0.6 * sr)]; X = np.abs(np.fft.rfft(s_ * np.hanning(len(s_)), 1 << 16)) ** 2; ff = np.fft.rfftfreq(1 << 16, 1 / sr)
                e_ = lambda c_: X[np.abs(ff - c_) <= 8.0].sum()
                th.append(10 * np.log10(sum(e_(k * f0) for k in range(2, 21) if k * f0 < sr * 0.45) / (e_(f0) + 1e-30) + 1e-30))
            return float(c), float(np.mean(th))
        if "chord" not in A: A["chord"] = chord_side(orig_path)
        cb_ = chord_side(new_path)
        chord = {"chordClarityBeforeDb": A["chord"][0], "chordClarityAfterDb": cb_[0], "thdBeforeDb": A["chord"][1], "thdAfterDb": cb_[1]}
    except Exception:
        chord = {"chordClarityBeforeDb": 0.0, "chordClarityAfterDb": 0.0, "thdBeforeDb": 0.0, "thdAfterDb": 0.0}
    g = np.sqrt(np.mean(a0 ** 2) / (np.mean(b0 ** 2) + 1e-20))
    dy = dying.sum() > 30
    return {**chord, "gapNoiseBeforeDb": A["gap"], "gapNoiseAfterDb": B["gap"],
            "gapLoudNoiseBeforeDb": A["gap20"], "gapLoudNoiseAfterDb": B["gap20"],
            "softLevelDb": float(soft_db(B) - B["loud_db"] - soft_db(A) + A["loud_db"]),
            "softShiftDb": float(np.sqrt(np.mean((_third(B["soft"], loud, sr) - _third(A["soft"], loud, sr)) ** 2))),
            "tailBeforeDb": tail(A["ly"]), "tailAfterDb": tail(B["ly"]), "chordEndings": len(ends),
            "hashDyingBeforeDb": _under(A["lr"], A["ly"], dying) if dy else 0.0,
            "hashDyingAfterDb": _under(B["lr"], B["ly"], dying) if dy else 0.0,
            "dyingShiftDb": float(np.sqrt(np.mean((_third(b0, dying, sr) - _third(a0, dying, sr)) ** 2))) if dy else 0.0,
            "dyingLevelDb": float(np.median(B["ly"][dying]) - np.median(B["ly"][loud]) - np.median(A["ly"][dying]) + np.median(A["ly"][loud])) if dy else 0.0,
            "hashBeforeDb": _under(A["lr"], A["ly"], loud), "hashAfterDb": _under(B["lr"], B["ly"], loud),
            "hashSustainBeforeDb": _under(A["lr"], A["ly"], wm), "hashSustainAfterDb": _under(B["lr"], B["ly"], wm),
            "toneErrorDb": float(10 * np.log10(np.mean((g * b0 - a0) ** 2) / (np.mean(a0 ** 2) + 1e-20))),
            "toneShiftDb": float(np.sqrt(np.mean((_third(b0, loud, sr) - _third(a0, loud, sr)) ** 2))), "hissRelDb": rel_db}
