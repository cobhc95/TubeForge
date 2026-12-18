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
