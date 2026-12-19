import unittest
import numpy as np
from scipy import signal
from Tools import section_match as sm


class SectionMatchTest(unittest.TestCase):
    def setUp(self):
        self.sr = 44100
        rng = np.random.default_rng(10)
        self.x = rng.normal(0, .05, self.sr*5).astype("float32")

    def fit(self, stereo):
        return sm.voices(self.x, self.x, stereo, self.sr, [0.]*6, np.r_[1.,np.zeros(2047)])

    def test_polarity_and_mono(self):
        x = self.x
        for channels in [x, np.column_stack((x,-x)), np.column_stack((x,0*x))]:
            v = self.fit(channels)
            self.assertEqual(len(v),1)
            self.assertGreater(v[0]["score"],99)
        self.assertFalse(self.fit(0*x))

    def test_different_sides(self):
        x = self.x
        y = signal.lfilter([.15],[1,-.85],x)
        v = self.fit(np.column_stack((x,y)))
        self.assertEqual([a["name"] for a in v],["Average","Left","Right"])
        self.assertFalse(np.allclose(v[1]["cabIr"],v[2]["cabIr"]))
        self.assertGreaterEqual(v[1]["sections"],2)

    def test_same_average_wrong_sections(self):
        a = np.ones((160,21))
        a[:80,:4] = 20
        a[80:,12:15] = 20
        b = a[::-1]
        score = sm.assess(a,b,[])
        self.assertEqual(score["overallDb"],0.)
        self.assertEqual(score["notes"],0)
        self.assertLess(score["score"],90)

    def test_note_windows_penalise_local_error(self):
        a = np.ones((160,21))
        b = a.copy()
        pairs = [(i,i) for i in range(0,150,15)]
        for i,j in pairs:
            b[j:j+4,13:17] = 10
        self.assertLess(sm.assess(a,b,pairs)["score"],sm.assess(a,b,[])["score"])

    def test_stereo_average_pools_per_side_and_swap_invariant(self):
        a = np.ones((160,21))
        b_left = a.copy()
        b_right = a.copy()
        pairs_l = [(i,i) for i in range(0,150,15)]
        pairs_r = [(i,i+2) for i in range(0,145,15)]
        for _,j in pairs_r:
            b_right[j:j+4,13:17] = 10
        avg = 0.5*(b_left+b_right)
        pooled = sm.assess(a, avg, [], side_targets=[(b_left, pairs_l), (b_right, pairs_r)])
        swapped = sm.assess(a, avg, [], side_targets=[(b_right, pairs_r), (b_left, pairs_l)])
        self.assertEqual(pooled["score"], swapped["score"])
        self.assertEqual(pooled["notes"], len(pairs_l) + len(pairs_r))
        # Left/Right swap invariance on voices()
        x = self.x
        y = signal.lfilter([.15],[1,-.85],x)
        v_lr = self.fit(np.column_stack((x,y)))
        v_rl = self.fit(np.column_stack((y,x)))
        self.assertAlmostEqual(v_lr[0]["score"], v_rl[0]["score"], places=2)
        self.assertAlmostEqual(v_lr[1]["score"], v_rl[2]["score"], places=2)
        self.assertAlmostEqual(v_lr[2]["score"], v_rl[1]["score"], places=2)

    def test_widen_nam_preserves_step0_output(self):
        import json, torch
        from pathlib import Path
        from Tools import amp_neural_match as anm, tubforge_engine as te
        nam_path = next((Path(__file__).resolve().parents[1] / "Captures" / "Amps").glob("*.nam"))
        nam_orig = json.loads(nam_path.read_text(encoding="utf-8"))
        wide = anm.widen_nam(nam_orig, new_channels=(48, 48), seed=0)
        self.assertEqual([lc["channels"] for lc in wide["config"]["layers"]], [48, 48])
        self.assertGreater(len(wide["weights"]), len(nam_orig["weights"]) * 10)
        x = torch.from_numpy(self.x[:4096].reshape(1, 1, -1))
        y0 = te.OfficialNamWaveNet(nam_orig).float()(x).detach().numpy()
        y1 = te.OfficialNamWaveNet(wide).float()(x).detach().numpy()
        np.testing.assert_allclose(y0, y1, atol=1e-5)

    def test_coarse_offset_finds_multisecond_shift(self):
        from Tools import amp_neural_match as anm
        sr = 22050
        t = np.arange(sr * 8) / sr
        # Multi-note riff with distinct pitch progression so coarse chroma locks unambiguously
        freqs = np.where(t < 2, 110.0, np.where(t < 4, 146.83, np.where(t < 6, 164.81, 130.81)))
        sig = (0.3 * np.sin(2 * np.pi * np.cumsum(freqs) / sr) +
               0.15 * np.sin(4 * np.pi * np.cumsum(freqs) / sr)).astype("float32")
        shift = int(2.2 * sr)
        shifted = np.concatenate([np.zeros(shift, dtype="float32"), sig[:-shift]])
        found = anm.find_coarse_offset(sig, shifted, sr)
        self.assertLess(abs(found - shift), int(0.15 * sr))
