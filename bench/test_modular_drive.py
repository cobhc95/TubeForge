"""Run from the project root with python -m unittest bench.test_modular_drive."""
import json
import hashlib
import unittest
from pathlib import Path

import numpy as np
import soundfile as sf

from Tools.rig_bank import (DEFAULT_PEDAL, KEYS, amp_only, apply_post_eq,
                            eq_basis, fit_pedal, pedal, record_error)


class ModularDriveTest(unittest.TestCase):
    def test_cabinet_bank(self):
        folder = Path(__file__).resolve().parents[1] / "Captures/Cabinets"
        rows = json.loads((folder/"index.json").read_text(encoding="utf8"))
        self.assertGreaterEqual(len(rows), 60)
        self.assertGreaterEqual(len({r["group"] for r in rows}), 19)
        self.assertEqual(len({r["file"].casefold() for r in rows}), len(rows))
        seen = set()
        for r in rows:
            f = folder/r["file"]
            self.assertEqual(f.stem, r["name"])
            self.assertTrue(r["credit"] and r["source"] and r["group"])
            self.assertEqual(hashlib.sha256(f.read_bytes()).hexdigest(),r["sha256"])
            samples, sr = sf.read(f)
            self.assertEqual((samples.shape,sr),((2048,),48000))
            self.assertTrue(np.isfinite(samples).all())
            self.assertAlmostEqual(np.linalg.norm(samples),1.,places=4)
            self.assertNotIn(samples.tobytes(),seen)
            seen.add(samples.tobytes())
    def test_stock_presets_are_modular(self):
        root = Path(__file__).resolve().parents[1] / "Captures"
        eligible = {a["name"] for a in json.loads((root/"captures.json").read_text())["amps"]
                    if a["frontEnd"]=="amp"}
        cabinets = {c["name"] for c in json.loads((root/"Cabinets/index.json").read_text(encoding="utf8"))}
        files = list((root/"Presets").rglob("*.tubforge"))
        self.assertGreaterEqual(len(files), 5)
        for file in files:
            p = json.loads(file.read_text(encoding="utf8"))
            self.assertIn(p["namModelName"], eligible)
            self.assertIn(p["cabModelName"], cabinets)
            self.assertTrue(p["cleanAmp"]["kept"])
            self.assertTrue(p["driveFit"])
            self.assertTrue(p["engineVersion"].endswith("-modular"))
            self.assertEqual(len(p["baseCabIr"]), 2048)
            self.assertTrue(all(abs(p.get(key,0))<=1 for key in KEYS))

    def test_eq_response_and_silent_reference(self):
        x = np.zeros(48000)
        with self.assertRaises(ValueError):
            record_error(x,x,x,48000)
        x[0] = 1
        np.testing.assert_array_equal(x, apply_post_eq(x,48000,np.zeros(6)))
        frequencies = np.array([100,250,800,2000,5000,8000])
        for i, gains in enumerate(np.eye(6)):
            y = apply_post_eq(x,48000,gains)
            response = 20*np.log10(abs(np.fft.rfft(y)[frequencies]))
            np.testing.assert_allclose(response,eq_basis(frequencies,48000)[:,i],atol=.001)

    def test_stereo_estimate(self):
        from Tools.tubforge_engine import stereo_guitar_estimate
        t = np.arange(48000)/48000
        centre, panned = np.sin(2*np.pi*440*t), np.sin(2*np.pi*1200*t)
        audio = np.column_stack([centre+panned,centre])
        y = stereo_guitar_estimate(audio,48000)
        self.assertEqual(y.shape,t.shape)
        self.assertGreater(abs(y@panned), 4*abs(y@centre))
        self.assertTrue(np.isfinite(stereo_guitar_estimate(centre,48000)).all())

    def test_stock_metadata(self):
        root = Path(__file__).resolve().parents[1]
        pack = json.loads((root / "Captures/captures.json").read_text(encoding="utf8"))
        source = json.loads((root / "Models/bank_config.json").read_text(encoding="utf8"))
        front = {a["name"]: a["frontEnd"] for a in source["amps"]}
        self.assertEqual(front, {a["name"]: a["frontEnd"] for a in pack["amps"]})
        self.assertEqual(front["Vox AC15 Top Boost"], "amp")
        self.assertEqual(front["Boss HM-2 Swedish Chainsaw"], "pedal")
        for a in pack["amps"]:
            if a.get("embeddedDrive"):
                self.assertFalse(amp_only(a))
                self.assertFalse(amp_only({"name": a["name"]}), a["name"])

    def test_old_pack_and_user_labels(self):
        for name in ["Vox AC15 Top Boost", "5150_NoBoost", "JVM-NoDrive"]:
            self.assertTrue(amp_only({"name": name}))
        for name in ["6505+ MXR Drive", "Amp + TS-9", "My_Boosted_Amp", "Amp with SD-1"]:
            self.assertFalse(amp_only({"name": name}))

    def test_bypass_when_improvement_is_negligible(self):
        self.assertEqual(fit_pedal(lambda m, *_: 10 if not m else 9.99)[:2], (0, DEFAULT_PEDAL))
        x = np.linspace(-.1, .1, 512)
        np.testing.assert_array_equal(x, pedal(x, 48000, 0))

    def test_fit_uses_recallable_knobs(self):
        goal = np.array([.62, .22, .52])
        def objective(model, *knobs):
            return (model-2)**2 + np.sum((goal-knobs)**2)
        model, knobs, dry, wet = fit_pedal(objective)
        self.assertEqual(model, 2)
        self.assertLess(wet, dry)
        np.testing.assert_allclose(knobs, goal, atol=.001)
        self.assertTrue(all(0 <= x <= 1 and round(x, 2)==x for x in knobs))

    def test_pedal_is_external(self):
        dry = np.random.default_rng(0).normal(0, .05, 4800).astype('float32')
        for model in range(1, 5):
            output = pedal(dry, 48000, model)
            for axis in range(3):
                knobs = list(DEFAULT_PEDAL)
                knobs[axis] = .8
                self.assertFalse(np.allclose(output, pedal(dry, 48000, model, *knobs)))
