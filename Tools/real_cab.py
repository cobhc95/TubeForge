"""Real-cab character for a matched cab (approach D).

The engine's matched cab is the smooth curve that makes the long-term spectrum equal to the record's.  A real miked
speaker cabinet has the same kind of broad shape but ALSO dense fine structure above ~3 kHz: narrow peaks and notches
(cone break-up, the mic's distance and angle).  The ear hears that fine structure as "a speaker"; without it the top
end of a high-gain amp is a smooth sheet of hash ("fizz", "no cab").

  rebuild(matched_ir, sr, root) -> (new_ir, name)

keeps the matched cab exactly at 1/6-octave resolution (so the tone match is unchanged) and adds the fine structure
(finer than 1/6 octave, 1.5-12 kHz) of the real cab IR whose broad shape is closest.  Minimum phase, 2048 taps.
"""
import glob, os
import numpy as np
import soundfile as sf
from scipy import signal

N = 2048
NF = 16384
CAB_DIRS = ["Cabs"]      # under Models/: real miked cab IRs (the bench uses these; a release would ship licensed ones)


def _mag_db(ir, sr):
    H = np.fft.rfft(ir, NF)
    return np.fft.rfftfreq(NF, 1 / sr), 20 * np.log10(np.abs(H) + 1e-9)


def _smooth(f, d, frac):
    """Fractional-octave smoothing (running mean over +-1/(2*frac) octave) on the rfft grid."""
    cs = np.concatenate([[0.0], np.cumsum(d)])
    r = 2 ** (1 / (2 * frac)); df = f[1] - f[0]
    lo = np.clip(np.floor(f / r / df).astype(int), 0, len(d) - 1)
    hi = np.clip(np.ceil(f * r / df).astype(int), 0, len(d) - 1)
    hi = np.maximum(hi, lo)
    return (cs[hi + 1] - cs[lo]) / (hi - lo + 1)


def _min_phase(d_db, n=N):
    mag = 10 ** (d_db / 20)
    full = np.concatenate([mag, mag[-2:0:-1]])
    cep = np.fft.ifft(np.log(full + 1e-12)).real
    w = np.zeros(len(full)); w[0] = 1; w[1:len(full) // 2] = 2; w[len(full) // 2] = 1
    h = np.fft.ifft(np.exp(np.fft.fft(cep * w))).real[:n]
    fade = np.ones(n); fade[-256:] = np.hanning(512)[256:]
    return h * fade


def _load(path, sr):
    x, s = sf.read(path, dtype="float64", always_2d=True)
    x = x[:, 0]
    if int(s) != int(sr):
        g = np.gcd(int(s), int(sr)); x = signal.resample_poly(x, int(sr) // g, int(s) // g)
    return x[:N] if len(x) >= N else np.pad(x, (0, N - len(x)))


def candidates(root):
    out = []
    for d in CAB_DIRS:
        for p in glob.glob(os.path.join(root, "Models", d, "**", "*.wav"), recursive=True):
            low = p.lower()
            if "bestplugins" in low or "acoustic" in low or "bass" in low:      # album EQ curves, acoustic and bass cabs
                continue
            out.append(p)
    return sorted(out)


def fine_structure(ir, sr):
    f, H = _mag_db(ir, sr)
    fine = H - _smooth(f, H, 6)
    w = np.clip((f - 1500) / 1500, 0, 1) * np.clip((14000 - f) / 2000, 0, 1)     # 1.5-12 kHz, faded in and out
    return f, fine * w


def rebuild(matched_ir, sr, root, pick=None, depth=1.0):
    matched_ir = np.asarray(matched_ir, dtype=np.float64)
    f, Hm = _mag_db(matched_ir, sr)
    Sm = _smooth(f, Hm, 3)
    band = (f >= 80) & (f <= 5000)
    best = None
    paths = [pick] if pick else candidates(root)
    for p in paths:
        try:
            r = _load(p, sr)
        except Exception:
            continue
        _, Hr = _mag_db(r, sr)
        d = (Sm - _smooth(f, Hr, 3))[band]; d -= d.mean()
        e = float(np.sqrt(np.mean(d ** 2)))
        if best is None or e < best[0]:
            best = (e, p, r)
    if best is None:
        return matched_ir, ""
    _, fine = fine_structure(best[2], sr)
    new_db = _smooth(f, Hm, 6) + depth * fine
    ir = _min_phase(new_db)
    ir *= np.sqrt(np.sum(matched_ir ** 2) / (np.sum(ir ** 2) + 1e-20))
    name = os.path.splitext(os.path.basename(best[1]))[0]
    return ir, name
