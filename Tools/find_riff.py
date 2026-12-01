"""
TubeForge :: find where the player's DI riff occurs in a finished song (no separation, a few seconds).

The DI is clean and the record is distorted and mixed, so waveforms cannot be compared.  What both share is WHICH
NOTES sound when.  Both are turned into an envelope-whitened log spectrogram (80 Hz - 1.6 kHz, each frame's overall
tone removed, as in trust_mask._whitened), the DI first through a crude high-gain stand-in so its harmonics look like
a distorted guitar.  The DI's sequence of frames is slid along the whole song; at every offset the average frame
similarity is the score.

Confidence = the note similarity at the best offset: the mean, over the frames where the DI plays, of the cosine
similarity between the DI's and the song's whitened spectra (0 = unrelated, 1 = identical).  Measured with
bench/riff_table.py on the hidden-truth mixes and the real record: where the riff is in the song the best offset
scored 0.13-0.29; a DI that is not in the song (another song, or the DI pitched up 3 semitones so the rhythm matches
but the notes do not) scored at most 0.085.  The plugin accepts a result at 0.11 or more (FOUND_MIN), midway.
'peak_z' (how far the best offset stands out from all offsets, in robust standard deviations) is printed for
information; it overlapped between the two groups and is not used.

usage: find_riff.py <di.wav> <song> [--json] [--max-di 45]
prints (with --json): {"start": s, "confidence": c, "found": bool, "peak_z": z, "di_seconds": d, "song_seconds": t}
"""
import argparse, json, sys
import numpy as np
import soundfile as sf
from scipy import signal, ndimage
from scipy.signal import resample_poly

SR = 22050
N_FFT = 2048          # 10.8 Hz bins: semitones are resolved from ~150 Hz up, enough for riff identity
HOP = 1024            # 46 ms coarse grid for the search
FINE = 128            # 5.8 ms grid for the refinement around the best offset
LO, HI = 80.0, 1600.0
FOUND_MIN = 0.11      # see the confidence note above; the plugin uses the same number


def load_mono(path):
    try:
        x, sr = sf.read(path, dtype="float32", always_2d=True)
    except Exception:
        import librosa
        x, sr = librosa.load(path, sr=None, mono=False)
        x = np.atleast_2d(x).T.astype(np.float32)
    if x.shape[1] >= 2:
        # the DI may sit on one channel only: take the louder one; for a mix, the sum of both
        e = (x ** 2).mean(0)
        x = x[:, int(np.argmax(e))] if e.min() < 0.05 * e.max() else x[:, :2].mean(1)
    else:
        x = x[:, 0]
    if sr != SR:
        g = np.gcd(int(sr), SR)
        x = resample_poly(x, SR // g, int(sr) // g).astype(np.float32)
    return x.astype(np.float64)


def distort(di):
    """Cheap stand-in for 'the DI through a high-gain amp' (same as trust_mask.reference_render)."""
    x = di / (np.sqrt(np.mean(di ** 2)) + 1e-9) * 0.05
    sos = signal.butter(1, 200.0, "highpass", fs=SR, output="sos")
    return np.tanh(60.0 * signal.sosfilt(sos, x))


def whitened(x, hop):
    f, _, Z = signal.stft(x, SR, window="hann", nperseg=N_FFT, noverlap=N_FFT - hop, boundary=None, padded=False)
    A = np.abs(Z)
    L = np.log(A + 1e-9)
    W = (L - ndimage.uniform_filter1d(L, 25, axis=0, mode="nearest"))[(f >= LO) & (f <= HI)]
    W = W - W.mean(0)
    W = W / (np.linalg.norm(W, axis=0) + 1e-6)
    e = 10 * np.log10((A ** 2).sum(0) + 1e-20)
    return W, e


def slide(Wd, wd, Ws):
    """Score at every offset o (in frames): weighted mean over DI frames i of <Wd[:, i], Ws[:, i + o]>."""
    nd, ns = Wd.shape[1], Ws.shape[1]
    if ns < nd:
        return np.zeros(0)
    acc = np.zeros(ns - nd + 1)
    for k in range(Wd.shape[0]):
        acc += signal.correlate(Ws[k], Wd[k] * wd, mode="valid", method="fft")
    return acc / (wd.sum() + 1e-9)


def find(di_path, song_path, max_di=45.0):
    return find_arrays(load_mono(di_path)[: int(max_di * SR)], load_mono(song_path))


def find_arrays(di, song, return_scores=False):
    """di, song: mono float arrays at SR."""
    ref = distort(di)

    Wd, ed = whitened(ref, HOP)
    wd = (ed > np.percentile(ed, 95) - 30.0).astype(np.float64)     # only frames where the DI is playing
    Ws, _ = whitened(song, HOP)
    sc = slide(Wd, wd, Ws)
    if len(sc) == 0:
        return {"start": 0.0, "confidence": 0.0, "found": False, "peak_z": 0.0, "di_seconds": len(di) / SR, "song_seconds": len(song) / SR}
    o = int(np.argmax(sc))
    med = float(np.median(sc)); spread = 1.4826 * float(np.median(np.abs(sc - med))) + 1e-9
    peak_z = (float(sc[o]) - med) / spread
    conf = float(sc[o])

    # refine on a 5.8 ms grid within +-0.25 s of the coarse peak
    a0 = max(0, o * HOP - int(0.25 * SR)); a1 = min(len(song), o * HOP + int(0.25 * SR) + len(ref) + N_FFT)
    Wd2, ed2 = whitened(ref, FINE)
    wd2 = (ed2 > np.percentile(ed2, 95) - 30.0).astype(np.float64)
    Ws2, _ = whitened(song[a0:a1], FINE)
    sc2 = slide(Wd2, wd2, Ws2)
    start = (a0 + int(np.argmax(sc2)) * FINE) / SR if len(sc2) else o * HOP / SR
    r = {"start": round(start, 3), "confidence": round(conf, 3), "found": bool(conf >= FOUND_MIN), "peak_z": round(peak_z, 1),
         "di_seconds": round(len(di) / SR, 2), "song_seconds": round(len(song) / SR, 2)}
    return (r, sc) if return_scores else r


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("di"); ap.add_argument("song")
    ap.add_argument("--json", action="store_true")
    ap.add_argument("--max-di", type=float, default=45.0, help="only the first this-many seconds of the DI are used (as by the engine)")
    a = ap.parse_args()
    r = find(a.di, a.song, a.max_di)
    print(json.dumps(r) if a.json else f"start {r['start']:.2f} s, confidence {r['confidence']:.3f} ({'found' if r['found'] else 'not found'})")
    sys.stdout.flush()


if __name__ == "__main__":
    main()
