"""Exercise upgrade and restore in private temporary directories."""
import shutil
import tempfile
import unittest
from pathlib import Path
import numpy as np
import soundfile as sf
from Tools.library_setup import provision
from Tools.rig_bank import CabinetBank
from Tools import tubforge_engine as engine


class LibraryTests(unittest.TestCase):
    def test_restore(self):
        root = Path(__file__).resolve().parents[1]
        with tempfile.TemporaryDirectory() as temp:
            home = Path(temp)/'before'
            old = Path(temp)/'roaming'
            old.mkdir()
            (old/'Updates.settings').write_text('test')
            (home/'Presets/Live').mkdir(parents=True)
            (home/'Presets/Live/My.tubforge').write_text('own')
            legacy = home/'Captures/My amps/High gain'
            legacy.mkdir(parents=True)
            shutil.copyfile(next((root/'Captures/Amps').glob('*.nam')),legacy/'Solo.nam')
            provision(root, home, old)
            self.assertEqual((home/'Settings/Updates.settings').read_text(),'test')
            self.assertTrue((home/'Presets/Yours/Live/My.tubforge').exists())
            stock = next((home/'Presets/Stock').glob('*.tubforge'))
            stock.unlink()
            another = next((home/'Presets/Stock').glob('*.tubforge'))
            another.write_text('my edit')
            next((home/'Amps/Stock').glob('*.nam')).unlink()
            next((home/'Cabinets/Stock').glob('*.wav')).unlink()
            restored = Path(temp)/'after'
            shutil.copytree(home,restored)
            provision(root,restored,old)
            self.assertFalse((restored/stock.relative_to(home)).exists())
            self.assertEqual((restored/another.relative_to(home)).read_text(),'my edit')
            user = restored/'Cabinets/Yours/Ribbon'
            user.mkdir()
            sf.write(user/'Short.WAV',np.eye(1,128)[0],44100)
            sf.write(user/'Silent.wav',np.zeros(64),48000)
            (user/'Invalid.wav').write_text('invalid')
            dirs = engine.USER_AMP_DIRS
            self.addCleanup(setattr,engine,'USER_AMP_DIRS',dirs)
            engine.USER_AMP_DIRS=[str(restored/'Amps/Yours')]
            for included in (True,False):
                if not included:
                    (user/'Short.WAV.tubmatch').write_text('exclude')
                    (restored/'Amps/Yours/High gain/Solo.nam.tubmatch').write_text('exclude')
                bank=CabinetBank(root,48000,user.parent)
                self.assertEqual(len(bank.items),59+int(included))
                self.assertEqual('User: Ribbon/Short' in [x['name'] for x in bank.items],included)
                self.assertTrue(np.isfinite(bank.response).all())
                amps=engine.load_v6_amp_bank(str(root))
                self.assertEqual(len(amps),57+int(included))
                self.assertEqual('User: High gain/Solo' in [a['name'] for a in amps],included)
