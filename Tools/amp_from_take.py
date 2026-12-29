"""An amp of your own from a take: your DI and the same performance through your amp (or amp sim), as two files.

The network (a standard NAM WaveNet, started from the bank amp that is already closest) is trained until it turns the
DI into the take, cab and all.  The result is an ordinary .nam file for Documents\\TubeForge\\Captures\\My amps: the
capture engine then auditions it like any other amp, and its matched cab moves it to the record's tone.

    python Tools/amp_from_take.py di.wav take.wav out.nam [--steps 6000] [--start-from "amp name"]

The two files must be the same performance.  They need not line up to the sample, and the take may even have been
made in several passes with different delays or polarity: the amp is judged on what it SOUNDS like (spectra over
windows of 6 to 93 ms), not on the waveform, so a few milliseconds either way and a flipped sign do not matter.
The last 10 % of the take is not trained on and is used to report how close the amp is (mean difference of the
spectra in dB).  For your own use: do not share a model made from somebody's commercial amp sim."""
import argparse, json, math, os, sys, time
import numpy as np, soundfile as sf, torch, torch.nn.functional as F
from scipy.signal import resample_poly, correlate
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import tubforge_engine as t
from amp_finetune import forward_grad, export_weights


def load_mono(path):
    x, sr = sf.read(path, always_2d=True, dtype="float32")
    ch = int(np.argmax(np.mean(x ** 2, 0)))
    return x[:, ch], sr


def main():
    ap = argparse.ArgumentParser(); ap.add_argument("di"); ap.add_argument("take"); ap.add_argument("out")
    ap.add_argument("--steps", type=int, default=6000); ap.add_argument("--start-from", default=None)
    ap.add_argument("--root", default=os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    a = ap.parse_args()
    di, sr = load_mono(a.di); take, sr2 = load_mono(a.take)
    if sr2 != sr:
        g = math.gcd(sr, sr2); take = resample_poly(take, sr // g, sr2 // g).astype(np.float32)
    n = min(len(di), len(take)); di, take = di[:n], take[:n]
    # the take's delay against the DI: envelope cross-correlation within +-50 ms, then sample-exact on the waveform is
    # not possible through a distortion, so the envelope's answer is used
    hop = 8; ea = np.abs(di)[:n // hop * hop].reshape(-1, hop).mean(1); eb = np.abs(take)[:n // hop * hop].reshape(-1, hop).mean(1)
    m = int(0.05 * sr / hop); c = correlate(eb - eb.mean(), ea - ea.mean(), "full")[len(ea) - 1 - m:len(ea) + m]
    lag = (int(np.argmax(c)) - m) * hop
    if lag > 0: take = take[lag:]; di = di[:len(take)]
    elif lag < 0: di = di[-lag:]; take = take[:len(di)]
    print(f"[Take] {len(di) / sr:.0f} s, take lags the DI by {lag / sr * 1000:.1f} ms", flush=True)

    bank = t.load_v6_amp_bank(a.root)
    nsr = 48000; g = math.gcd(sr, nsr)
    x = resample_poly(di.astype(np.float64), nsr // g, sr // g).astype(np.float32) if sr != nsr else di
    y = resample_poly(take.astype(np.float64), nsr // g, sr // g).astype(np.float32) if sr != nsr else take
    n = min(len(x), len(y)); x, y = x[:n], y[:n]
    n_val = int(0.1 * n); xv, yv = x[-n_val:], y[-n_val:]; x, y = x[:-n_val], y[:-n_val]
    act = t.extract_active(di, sr, -50.0); lvl = float(np.sqrt(np.mean(act ** 2))) + 1e-9
    gain = 0.08 / lvl                                               # the engine's input-level rule
    dev = t.nam_device()

    def esr_of(model, gscale, out_scale):
        with torch.no_grad():
            p = model(torch.from_numpy(xv * gscale).view(1, 1, -1).to(dev))[0, 0].to("cpu").numpy() * out_scale
        return float(np.mean((p[8192:] - yv[8192:]) ** 2) / (np.mean(yv[8192:] ** 2) + 1e-12))

    # start from the bank amp that is closest already (best output level fitted for each, a few input gains)
    best = None
    for amp in bank:
        if a.start_from and amp["name"] != a.start_from: continue
        with open(amp["path"], "r", encoding="utf-8") as f: nj = json.load(f)
        if int(nj.get("sample_rate") or 48000) != nsr: continue
        try: model = t.OfficialNamWaveNet(nj).float().to(dev)
        except Exception: continue
        for trim in (0.25, 1.0, 4.0):
            with torch.no_grad():
                p = model(torch.from_numpy(xv * gain * trim).view(1, 1, -1).to(dev))[0, 0].to("cpu").numpy()
            s = float(np.dot(p[8192:], yv[8192:]) / (np.dot(p[8192:], p[8192:]) + 1e-12))
            e = float(np.mean((s * p[8192:] - yv[8192:]) ** 2) / (np.mean(yv[8192:] ** 2) + 1e-12))
            if best is None or e < best[0]: best = (e, amp, nj, gain * trim, s)
    e0, amp0, nj, gin, s0 = best
    print(f"[Take] starting from {amp0['name']} (already within ESR {100 * e0:.0f} % with its level fitted)", flush=True)

    import gpu_backend as gpu
    model = t.OfficialNamWaveNet(nj).float().to(dev); model.train()
    for p in model.parameters(): p.requires_grad_(True)
    out_gain = torch.tensor(float(s0), device=dev, requires_grad=True)          # folded into the head at the end
    opt = gpu.make_optimizer(list(model.parameters()) + [out_gain], lr=1e-3, dev=dev)
    lr_mult = lambda k: min(1.0, (k + 1) / 100) * (0.05 + 0.95 * 0.5 * (1 + math.cos(math.pi * min(1.0, k / max(1, a.steps)))))
    RF, L, B = 8192, 16384, 16
    xt, yt = torch.from_numpy(x * gin), torch.from_numpy(y)
    e_act = np.convolve(np.abs(y), np.ones(4800) / 4800, "same"); starts = np.flatnonzero(e_act[RF:len(y) - L] > np.percentile(e_act, 30)) + RF
    rng = np.random.default_rng(0); t0 = time.time(); hist = []
    fft_dev = dev if gpu.supports_complex_fft(dev) else torch.device("cpu")
    wins = {n_: torch.hann_window(n_, device=fft_dev) for n_ in (256, 1024, 4096)}
    def spec_loss(p_, y_):
        """log-magnitude and magnitude differences at three window lengths (timing tolerant, polarity blind)"""
        tot = 0.0
        for n_, w_ in wins.items():
            P_ = torch.stft(p_, n_, n_ // 4, window=w_, return_complex=True).abs(); Y_ = torch.stft(y_, n_, n_ // 4, window=w_, return_complex=True).abs()
            tot = tot + (torch.log(P_ + 1e-4) - torch.log(Y_ + 1e-4)).abs().mean() + ((P_ - Y_) ** 2).sum().sqrt() / ((Y_ ** 2).sum().sqrt() + 1e-8)
        return tot / len(wins)
    for step in range(a.steps):
        opt.param_groups[0]["lr"] = 1e-3 * lr_mult(step)
        s = rng.choice(starts, size=B)
        xb = torch.stack([xt[i - RF:i + L] for i in s]).unsqueeze(1).to(dev); yb = torch.stack([yt[i:i + L] for i in s]).to(fft_dev)
        p = forward_grad(model, xb)[:, 0, RF:] * out_gain
        loss = spec_loss(p.to(fft_dev), yb)
        e = loss.detach().view(1)
        opt.zero_grad(); loss.backward(); gpu.clip_grad_norm_safe(model.parameters(), 1.0, dev); opt.step()
        hist.append(float(e.mean()))
        if step % max(1, a.steps // 10) == 0 or step == a.steps - 1:
            print(f"[Take] step {step + 1}/{a.steps}: spectral distance {np.mean(hist[-200:]):.3f} ({time.time() - t0:.0f} s)", flush=True)
    model.eval()
    with torch.no_grad():
        pv = model(torch.from_numpy(xv * gin).view(1, 1, -1).to(dev))[0, 0].to("cpu") * float(out_gain.detach().to("cpu"))
        Pv = torch.stft(pv, 4096, 1024, window=wins[4096].to("cpu"), return_complex=True).abs(); Yv = torch.stft(torch.from_numpy(yv), 4096, 1024, window=wins[4096].to("cpu"), return_complex=True).abs()
        loudf = Yv.pow(2).sum(0) > Yv.pow(2).sum(0).max() * 1e-3
        val = float((20 * torch.log10(Pv[4:800, loudf] + 1e-5) - 20 * torch.log10(Yv[4:800, loudf] + 1e-5)).abs().mean())
    # the input gain and the output level go into the weights, so the file plays the take from the plain DI
    new = dict(nj); model.head_scale = model.head_scale * float(out_gain)
    with torch.no_grad():
        model.layer_arrays[0]["rechannel"].weight.mul_(gin)
        for arr in model.layer_arrays:
            for lm in arr["layers"]: lm["input_mixin"].weight.mul_(gin)
    new["weights"] = export_weights(model, nj).tolist()
    meta = dict(new.get("metadata") or {}); meta.update({"name": os.path.splitext(os.path.basename(a.out))[0], "modeled_by": "TubeForge amp_from_take",
                "started_from": amp0["name"], "validation_esr": val}); new["metadata"] = meta
    os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
    with open(a.out, "w", encoding="utf-8") as f: json.dump(new, f)
    print(f"[Take] written {a.out}: on the part it was not trained on its spectra differ from the take's by {val:.1f} dB on average, frame by frame up to 9 kHz (in {time.time() - t0:.0f} s)", flush=True)


if __name__ == "__main__":
    main()
