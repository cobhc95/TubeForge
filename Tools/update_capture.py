"""Bring an older capture up to date without the song: the amp inside a .tubforge preset gets today's training (it
learns to ignore noise on the DI, to stay quiet when nothing is played and to keep the notes of a chord apart; see
amp_clean.py), in the same rounds and with the same "is it still the same amp?" checks as a new capture.  The cab is
then corrected so the tone on the DI stays what it was, and the Smart Gate range is measured as in a new capture.
Nothing else in the preset changes.  If no round passes the checks the preset is left as it is.
usage: update_capture.py old.tubforge your_di.wav new.tubforge [--seconds 45] [--drive-restore 3]"""
import argparse, json, os, sys, time
import numpy as np, soundfile as sf
from scipy.signal import fftconvolve, resample_poly, welch
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import tubforge_engine as eng
import amp_clean as acl

ap = argparse.ArgumentParser(); ap.add_argument("preset"); ap.add_argument("di"); ap.add_argument("out")
ap.add_argument("--seconds", type=float, default=45.0); ap.add_argument("--drive-restore", type=float, default=3.0)
ap.add_argument("--steps", type=int, default=1500); ap.add_argument("--train-seconds", type=float, default=300.0)
args = ap.parse_args()
P = json.load(open(args.preset, encoding="utf-8")); sr = int(P.get("sampleRate") or 44100)
di, sr_d = sf.read(args.di, always_2d=True); di = di[:, 0]
if sr_d != sr:
    g = np.gcd(sr, sr_d); di = resample_poly(di, sr // g, sr_d // g)
di = di[: int(args.seconds * sr)].astype(np.float32)
work = os.path.join(os.path.dirname(os.path.abspath(args.out)), ".update_tmp"); os.makedirs(work, exist_ok=True)
orig = os.path.join(work, "orig.nam"); json.dump(P["namModel"], open(orig, "w"))
in_db, hpf, mid = float(P["namInputGainDb"]), float(P.get("namPreHpfHz", 0.0)), float(P.get("namPreMidDb", 0.0))
att, sus = float(P.get("namPreAttackBoost", 0.0)), float(P.get("namPreSustainTight", 0.0))
kw = dict(input_gain_db=in_db, pre_hpf_hz=hpf, pre_mid_db=mid, pre_mid_hz=float(P.get("namPreMidHz", 1100.0)), pre_attack_boost=att, pre_sustain_tight=sus)
cab = np.asarray(P["cabIr"], np.float32); L = eng.CLEAN_LIMITS
cur, best, t0 = None, None, time.time()
for r, w in enumerate(eng.CLEAN_ROUNDS, 1):
    nj2, info = acl.clean_amp(P["namModel"], di, sr, in_db, hpf, mid, att, sus, cab, steps=max(200, args.steps // 3), sens_w=w * 100.0,
                              init_json=cur, seed=r, max_seconds=args.train_seconds / 3, log=lambda m: print(m, flush=True), device=eng.nam_device())
    if info.get("skipped"): break
    c_path = os.path.join(work, "r%d.nam" % r); json.dump(nj2, open(c_path, "w")); c = acl.check(orig, c_path, di, sr, cab, kw)
    same = (c["toneErrorDb"] < L["error"] and c["toneShiftDb"] < L["shift"] and c["dyingShiftDb"] < L["dying_shift"] and abs(c["dyingLevelDb"]) < L["dying_level"]
            and abs(c["softLevelDb"]) < L["soft_level"] and c["softShiftDb"] < L["soft_shift"] and c["thdBeforeDb"] - c["thdAfterDb"] < L["thd_drop"])
    c["cleanerDb"] = float(np.mean([c["hashBeforeDb"] - c["hashAfterDb"], c["hashDyingBeforeDb"] - c["hashDyingAfterDb"], c["hashSustainBeforeDb"] - c["hashSustainAfterDb"],
                                    min(30.0, c["gapLoudNoiseBeforeDb"] - c["gapLoudNoiseAfterDb"]), 2.0 * (c["chordClarityAfterDb"] - c["chordClarityBeforeDb"])]))
    better = c["cleanerDb"] > (best[1]["cleanerDb"] + 0.7 if best else 2.0)
    print("[Update] round %d: noise under loud notes %+.1f -> %+.1f dB, dying notes %+.1f -> %+.1f, sustained chords %+.1f -> %+.1f; chord clarity %.1f -> %.1f; "
          "single-note THD %.1f -> %.1f -> %s" % (r, c["hashBeforeDb"], c["hashAfterDb"], c["hashDyingBeforeDb"], c["hashDyingAfterDb"], c["hashSustainBeforeDb"],
                                                  c["hashSustainAfterDb"], c["chordClarityBeforeDb"], c["chordClarityAfterDb"], c["thdBeforeDb"], c["thdAfterDb"],
                                                  "kept" if same and better else ("no longer the same amp: stop" if not same else "no further gain: stop")), flush=True)
    if not (same and better): break
    best, cur = (c_path, c, nj2), nj2
if not best:
    print("[Update] no round passed the checks: the preset is left as it is"); sys.exit(1)
new_kw = dict(kw, input_gain_db=in_db + args.drive_restore)
old_wet = fftconvolve(eng.run_nam_audio(orig, di, sr, **kw), cab)[: len(di)]; new_raw = eng.run_nam_audio(best[0], di, sr, **new_kw)
new_wet = fftconvolve(new_raw, cab)[: len(di)]
# the tone on this DI stays what it was: the cab takes the (1/6-octave) difference between the old and the new render
f, Po = welch(eng.extract_active(old_wet, sr, -42.0), fs=sr, nperseg=8192); _, Pn = welch(eng.extract_active(new_wet, sr, -42.0), fs=sr, nperseg=8192)
fc = 60.0 * 2 ** (np.arange(0, 46) / 6.0); fc = fc[fc < 0.42 * sr]
band = lambda Pw, c: np.mean(Pw[(f >= c / 2 ** (1 / 12)) & (f < c * 2 ** (1 / 12))])
corr = np.clip(np.array([10 * np.log10((band(Po, c) + 1e-20) / (band(Pn, c) + 1e-20)) for c in fc]), -9.0, 9.0)
cab2 = eng.shape_cab(cab, fc, corr, sr); new_wet = fftconvolve(new_raw, cab2)[: len(di)]
cab2 = (cab2 * np.sqrt(np.mean(old_wet ** 2) / (np.mean(new_wet ** 2) + 1e-20))).astype(np.float32)
print("[Update] cab corrected by %+.1f .. %+.1f dB so the tone stays; drive %+.1f dB into the trained amp" % (corr.min(), corr.max(), args.drive_restore))
P["namModel"] = best[2]; P["namInputGainDb"] = in_db + args.drive_restore; P["cabIr"] = [float(v) for v in cab2]
P["cleanAmp"] = dict({k: (float(v) if isinstance(v, (int, float, np.floating)) else v) for k, v in best[1].items()}, kept=True, seconds=time.time() - t0,
                     driveRestoreDb=args.drive_restore, updatedFromOlderCapture=True)
tail = eng.chord_tail_db(di, eng.run_nam_audio(best[0], di, sr, **new_kw), sr)
if tail is not None:
    P["smartGateRangeDb"] = float(np.clip(24.0 + 30.0 * (-2.0 - tail) / 14.0, 24.0, 54.0)); P["ampTailDb"] = float(tail)
    print("[Update] chord endings through this amp: %+.1f dB after 0.1 s -> Smart Gate range %.0f dB" % (tail, P["smartGateRangeDb"]))
P["engineVersion"] = (P.get("engineVersion") or "older") + " + amp " + eng.ENGINE_VERSION      # the signature shown on the Captures tab
json.dump(P, open(args.out, "w", encoding="utf-8")); print("[Update] written", args.out)
