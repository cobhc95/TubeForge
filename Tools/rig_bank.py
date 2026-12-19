"""Precompute cabinet responses once per sample rate. No per-cab WaveNet passes."""
from pathlib import Path
import json, math, re
import numpy as np
import soundfile as sf
from scipy.signal import welch, resample_poly, lfilter, fftconvolve

DRIVES = ("Bypass", "Boost", "Green OD", "Crunch", "Preamp")
DEFAULT_PEDAL = (.35, .50, .50)


def amp_only(entry):
    """Prefer explicit stock metadata. Imported NAMs are expected to be amp-only."""
    if entry.get("frontEnd"):
        return entry["frontEnd"] == "amp"
    # Best effort for older packs and user filenames. Top Boost is a Vox channel.
    name = entry["name"].lower().replace("_", " ")
    name = re.sub(r"\b(top|no)[ -]?(boost|drive)\b", "", name)
    return not re.search(r"\b(boost(ed)?|drive|ts[ -]?(9|808)?|od[ -]?808|sd[ -]?1|ds[ -]?1|"
                         r"hm[ -]?2|klon|805|m77|overdrive|fuzz|distortion|screamer|cab|[124]x12)\b", name)


def fit_pedal(score, required=None):
    """Search on the actual UI grid. Always measure bypass as the reference."""
    baseline = float(score(0, *DEFAULT_PEDAL))
    if not math.isfinite(baseline):
        raise ValueError("Non-finite bypass score")
    best = (math.inf, 0, DEFAULT_PEDAL)
    tested = set()

    def audition(model, knobs):
        nonlocal best
        knobs = tuple(round(max(0., min(1., v)), 2) for v in knobs)
        if (model, knobs) in tested:
            return
        tested.add((model, knobs))
        cost = float(score(model, *knobs))
        if math.isfinite(cost) and cost < best[0]:
            best = cost, model, knobs

    for model in ([required] if required else range(1, len(DRIVES))):
        for knobs in ((.08, .55, .63), (.42, .42, .45), (.73, .68, .34)):
            audition(model, knobs)
    if not best[1]:
        raise ValueError("No usable pedal render")
    for step in (.20, .07):
        for axis in range(3):
            _, model, current = best
            for sign in (-1, 1):
                knobs = list(current)
                knobs[axis] += step * sign
                audition(model, knobs)
    # Avoid adding a pedal for a marginal improvement or silence.
    if required is None and best[0] >= baseline - max(.02, abs(baseline)*.01):
        return 0, DEFAULT_PEDAL, baseline, baseline
    return best[1], best[2], baseline, best[0]

def pedal(di, sr, model, drive=.35, tone=.5, level=.5):
    if not model:
        return di
    def low(x, hz):
        a = math.exp(-2*math.pi*hz/sr)
        return lfilter([1-a], [1,-a], x)
    x = di - low(di, [0, 65, 480, 160, 80][model])
    if model != 1:
        gain = (2+drive*16) * (2 if model==3 else 1)
        x = .18*np.tanh(x*gain/.18)
    x = low(x, 1600+tone*9000)
    return (x*10**((level-.5)*1.8 + (drive if model==1 else 0))).astype(np.float32)

def residual_eq(ir, rendered, reference, sr):
    """Correct audible residuals after speaker selection. Never boost deep cone nulls, harshness, or separator highs."""
    f, out = welch(rendered, fs=sr, nperseg=min(4096,len(rendered),len(reference)), nfft=4096)
    _, target = welch(reference, fs=sr, nperseg=min(4096,len(rendered),len(reference)), nfft=4096)
    delta = 10*np.log10((target+1e-12)/(out+1e-12))
    delta -= np.mean(delta[(f>=100)&(f<4500)])
    # Smooth across neighbouring bins, widening above 2 kHz.
    width = np.maximum(1, np.rint(f*.009/(f[1]-f[0])).astype(int))
    idx = np.arange(len(f))
    a,b = np.maximum(0,idx-width),np.minimum(len(f),idx+width+1)
    acc = np.r_[0,np.cumsum(delta)]
    # Cap boosts tightly in the 2.5-5 kHz presence/harshness zone and make >4.8 kHz strictly cut-only!
    max_boost = np.interp(f, [0, 2500, 3500, 4800, 24000], [5.5, 5.5, 2.0, 0.0, 0.0])
    eq = np.minimum(np.maximum((acc[b]-acc[a])/(b-a), -10.0), max_boost)
    eq *= np.interp(f,[0,60,110,6000,7400],[0,0,1,1,0])
    eq[f>4800] = np.minimum(0.0, eq[f>4800])
    cep = np.fft.irfft(eq*np.log(10)/20)
    cep[1:2048] *= 2
    cep[2049:] = 0
    kernel = np.fft.irfft(np.exp(np.fft.rfft(cep)))[:1536]
    revised = fftconvolve(ir,kernel)[:2048]
    revised[-96:] *= np.linspace(1,0,96)
    return revised.astype(np.float32)


def finish_eq(ir, rendered, reference, sr):
    """Trim excess fizz and high-end harshness without boosting above 4.2 kHz."""
    n = min(4096,len(rendered),len(reference))
    f, p = welch(rendered, fs=sr, nperseg=n, nfft=4096)
    _, t = welch(reference, fs=sr, nperseg=n, nfft=4096)
    delta = 10*np.log10((t+1e-12)/(p+1e-12))
    delta -= delta[(f>=80)&(f<=4500)].mean()
    sm_d = np.convolve(delta,[.10,.20,.40,.20,.10],'same')
    eq = np.clip(sm_d,-10.0,3.5) * np.interp(f,[0,50,90,7500,8500],[0,0,1,1,0])
    eq[f>4200] = np.minimum(0.0, eq[f>4200])
    # Ultrasonic speaker roll-off guard (>7.2 kHz): cut-only tracking so no cab leaks raw >8 kHz buzzsaw
    hf_w = np.interp(f,[7000,8200,16000],[0,1,1])
    hf_cut = np.clip(np.minimum(0.0, sm_d + 1.0), -24.0, 0.0) * hf_w
    eq = np.minimum(eq, hf_cut) if np.any(hf_cut < 0) else eq
    cep = np.fft.irfft(eq*np.log(10)/20)
    cep[1:2048] *= 2
    cep[2049:] = 0
    kernel = np.fft.irfft(np.exp(np.fft.rfft(cep)))[:1800]
    revised = fftconvolve(ir,kernel)[:2048]
    revised[-96:] *= np.linspace(1,0,96)
    return revised.astype(np.float32)


def matching_files(directory, extension):
    """Match the pedalboard's recursive library and per-file opt-out."""
    root = Path(directory)
    for path in sorted(root.rglob("*")):
        if path.suffix.lower() != extension or path.is_symlink() or not path.is_file():
            continue
        flag = path.with_name(path.name + ".tubmatch")
        try:
            if flag.is_file() and flag.read_text(encoding="utf-8-sig").strip() == "exclude":
                continue
        except (OSError, UnicodeError):
            continue
        yield path, "User: " + path.relative_to(root).with_suffix("").as_posix()


def user_impulse(path, sr):
    # Use the same channel, peak window, tail fade and energy as loadCustomCabIrFile.
    samples, rate = sf.read(path, frames=6144, always_2d=True)
    x = samples[:, 0].copy()
    if not 8000 <= rate <= 384000 or not x.size or not np.isfinite(x).all():
        raise ValueError("Invalid impulse")
    peak = np.argmax(np.abs(x[:4096]))
    if abs(x[peak]) <= 1e-6:
        raise ValueError("Silent impulse")
    x = x[max(0, peak-8):][:2048]
    x = np.pad(x, (0,2048-len(x)))
    x[-64:] *= .5*(1+np.cos(np.pi*np.arange(64)/64))
    x /= np.linalg.norm(x)
    if rate != sr:
        g = math.gcd(sr,rate)
        x = resample_poly(x,sr//g,rate//g)
    return np.pad(x,(0,max(0,2048-len(x))))[:2048].astype(np.float32)


class CabinetBank:
    def __init__(self, root, sr, user_cabs=None):
        folder = Path(root)/'Captures'/'Cabinets'
        self.items = json.loads((folder/'index.json').read_text(encoding="utf-8"))
        if user_cabs and (Path(user_cabs).parent.parent/"Settings/Library.json").exists():
            folder = Path(user_cabs).parent/"Stock"
            self.items = [row for row in self.items if (folder/row["file"]).is_file()]
        self.sr = sr
        self.freq = np.fft.rfftfreq(4096, 1/sr)
        self.points = np.geomspace(75, 6100, 36)
        self.bins = [np.where((self.freq>=f*.90)&(self.freq<=f*1.11))[0] for f in self.points]
        self.ir = []
        for item in self.items:
            x,rate = sf.read(folder/item['file'])
            if rate!=sr:
                g = math.gcd(sr,rate)
                x = resample_poly(x,sr//g,rate//g)
            self.ir.append(np.pad(x,(0,max(0,2048-len(x))))[:2048].astype(np.float32))
        if user_cabs:
            for path, name in matching_files(user_cabs, ".wav"):
                try:
                    ir = user_impulse(path, sr)
                except (ValueError, RuntimeError, OSError):
                    continue
                self.ir.append(ir)
                self.items.append(dict(name=name, file=path.name, credit="Yours"))
        if not self.ir:
            raise ValueError("No cabinet responses available. Import a WAV in Cabinet and include it in matching.")
        mag = abs(np.fft.rfft(self.ir,4096))**2
        self.response = np.stack([10*np.log10(mag[:,b].mean(axis=1)+1e-12) for b in self.bins],axis=1)
        self.mid_bins = np.where((self.freq>=200)&(self.freq<=1000))[0]
        self.pres_bins = np.where((self.freq>=2500)&(self.freq<=5000))[0]
        self.fizz_bins = np.where((self.freq>=5000)&(self.freq<=8000))[0]
        self.hf_bins = np.where((self.freq>=8000)&(self.freq<=min(15000,0.45*sr)))[0]
        mid_db = 10*np.log10(mag[:,self.mid_bins].mean(axis=1)+1e-12)
        self.pres_resp = 10*np.log10(mag[:,self.pres_bins].mean(axis=1)+1e-12) - mid_db
        self.fizz_resp = 10*np.log10(mag[:,self.fizz_bins].mean(axis=1)+1e-12) - mid_db
        self.hf_resp = 10*np.log10(mag[:,self.hf_bins].mean(axis=1)+1e-12) - mid_db
        self.ref = None

    def spectrum(self,x):
        _,psd = welch(x,fs=self.sr,nperseg=min(4096,len(x)),nfft=4096)
        return np.array([10*np.log10(psd[b].mean()+1e-14) for b in self.bins])

    def _hf_ratio(self,x):
        _,psd = welch(x,fs=self.sr,nperseg=min(4096,len(x)),nfft=4096)
        return float(10*np.log10(psd[self.hf_bins].mean()+1e-14) - 10*np.log10(psd[self.mid_bins].mean()+1e-14))

    def choose(self,x,target,final=False,index=None):
        if target is not self.ref:
            self.target = self.spectrum(target)
            self.target_hf = self._hf_ratio(target)
            self.ref = target
        delta = self.target-self.spectrum(x)-self.response
        delta -= delta.mean(axis=1,keepdims=True)
        loss = np.sqrt(np.mean(delta**2,axis=1))
        # Penalize cabs that leak excessive >8 kHz buzzsaw OR have spiky cone-cap 2.5-8 kHz harshness
        hf_excess = np.maximum(0.0, (self._hf_ratio(x) + self.hf_resp) - self.target_hf - 4.0)
        fizz_excess = np.maximum(0.0, self.fizz_resp - (-3.5))
        pres_excess = np.maximum(0.0, self.pres_resp - 4.0)
        select_loss = loss + 0.35 * hf_excess + 0.25 * fizz_excess + 0.20 * pres_excess
        i = int(select_loss.argmin()) if index is None else index
        self.selected = self.items[i]
        self.base = self.ir[i]
        if not final:
            return self.base, float(loss[i])
        # Retain measured phase. Cascade a bounded, smooth minimum-phase EQ (strictly capped in 3.5-6 kHz fizz band).
        self.eq = np.clip(np.convolve(np.pad(delta[i],1,mode='edge'),[.2,.6,.2],'valid'),-8.0,6.5)
        self.eq[self.points > 3200] = np.minimum(self.eq[self.points > 3200], 2.0)
        self.eq[self.points > 4800] = np.minimum(self.eq[self.points > 4800], 0.0)
        db = np.interp(np.log(np.maximum(1,self.freq)),np.log(self.points),self.eq)
        cep = np.fft.irfft(db*(np.log(10)/20))
        cep[1:2048]*=2
        cep[2049:]=0
        correction = np.fft.irfft(np.exp(np.fft.rfft(cep)))[:1024]
        self.correction = correction
        return fftconvolve(self.base,correction)[:2048].astype(np.float32),float(loss[i])


def record_error(y, stem, mix, sr, curve=False):
    """Compare octave fractions where guitar dominates the actual mix.
    Free-play DI can differ in pitch and timing, so compare distributions.
    """
    from scipy.signal import stft
    n=min(len(mix),len(stem))
    if n<4096 or len(y)<4096 or not np.any(y):
        raise ValueError("Insufficient audio to fit EQ")
    mix,stem=mix[:n],stem[:n]
    def bands(x):
        f, _, z = stft(x, sr, nperseg=4096, noverlap=2048, boundary=None, padded=False)
        p = np.abs(z)**2
        return np.array([p[(f>=lo)&(f<lo*2**(1/3))].sum(axis=0)
                         for lo in 80*2**(np.arange(19)/3)])
    song, guitar, rig = bands(mix), bands(stem), bands(y)
    active = guitar.sum(0) > np.max(guitar.sum(0))*1.e-3
    playing = rig.sum(0) > np.max(rig.sum(0))*1.e-3
    # Compare the actual song in cells where the separated guitar is strong
    # and has similar power. Use the same loudness ranks on the independent take.
    ds, dynamics, centres = [], [], []
    for band, (m, g, r) in enumerate(zip(song, guitar, rig)):
        mask = active & (g>.55*m) & (g<1.55*m) & (m>m.max()*1.e-4)
        if mask.sum()<25:
            continue
        ranks = np.percentile(np.searchsorted(np.sort(g[active]),g[mask])/active.sum()*100,[20,50,80])
        diff = 10*np.log10((np.percentile(r[playing],ranks)+1.e-14)/(np.percentile(m[mask],[20,50,80])+1.e-14))
        ds.append(diff[1])
        dynamics.append(diff[-1]-diff[0])
        centres.append(80*2**((band+.5)/3))
    if len(ds)<5:
        raise ValueError("Insufficient guitar-dominant bands")
    if curve:
        return np.array(centres), np.asarray(ds)-np.mean(ds)
    return dict(mixBands=len(ds), mixError=float(np.std(ds)), dynamics=float(np.sqrt(np.mean(np.square(dynamics)))))


FREQ = np.array([100,250,800,2000,5000,8000])
KEYS = ('eq100','eq250','eq800','eq2k','eq5k','eq8k')


def eq_basis(f, sr):
    # Magnitude in dB for each 1 dB bell at the Q used in RigEffects.h.
    z = np.exp(-2j*np.pi*f[:,None]/sr)
    w = 2*np.pi*FREQ/sr
    a = np.sin(w)/2.2
    k = 10**.025
    base = 1-2*np.cos(w)*z+z*z
    slope = a*(1-z*z)
    return 20*np.log10(abs((base+slope*k)/(base+slope/k)))


def fit_post_eq(y, stem, mix, sr, extract_active):
    from scipy.optimize import minimize
    centres, delta = record_error(y,stem,mix,sr,curve=True)
    m = eq_basis(centres,sr)
    m -= m.mean(axis=0)
    f, p = welch(extract_active(y,sr),sr,nperseg=4096)
    _, t = welch(extract_active(stem,sr,-38.),sr,nperseg=4096)
    diff = 10*np.log10((p+1e-12)/(t+1e-12))
    mid = (f>=80)&(f<=4500)
    high = (f>4500)&(f<=7500)
    diff -= diff[mid].mean()
    b = eq_basis(f,sr)
    b -= b[mid].mean(axis=0)

    def objective(g):
        d=diff+b@g
        residual=(np.abs(d[mid]).sum()+np.maximum(d[high],0).sum())/(mid.sum()+high.sum())
        return residual + .26*np.std(delta+m@g) + .012*np.sum(g*g)

    zero=np.zeros(6)
    result=minimize(objective,zero,bounds=[(-1.,1.)]*5+[(-1.,0.)],method="L-BFGS-B")
    gains=np.round(result.x,1)
    return gains if objective(gains)<objective(zero)-.002 else zero


def apply_post_eq(y, sr, gains):
    """Mirror the six independently editable JUCE peaking filters."""
    from scipy.signal import sosfilt
    coeff=[]
    for freq,db in zip(FREQ,gains):
        if abs(db)<.01:
            continue
        w=2*np.pi*min(.45*sr,freq)/sr
        a=np.sin(w)/2.2
        k=10**(db/40)
        c=-2*np.cos(w)
        coeff.append(np.array([1+a*k,c,1-a*k,1+a/k,c,1-a/k])/(1+a/k))
    return sosfilt(coeff,y).astype(np.float32) if coeff else y


# 32-band fine Match EQ matching Source/dsp/RigEffects.h bit-for-bit (1/3-oct 40..2k + 1/6-oct 2.5..10k!)
EQ32_HZ = np.array([
    40, 50, 63, 80, 100, 125, 160, 200,
    250, 315, 400, 500, 630, 800, 1000, 1250,
    1600, 2000, 2500, 3000, 3500, 4000, 4500, 5000,
    5600, 6300, 7100, 8000, 9000, 10000, 12500, 16000
], dtype=np.float64)

EQ32_Q = np.array([
    3.2, 3.2, 3.2, 3.2, 3.2, 3.2, 3.2, 3.2,
    3.2, 3.2, 3.2, 3.2, 3.2, 3.2, 3.2, 3.2,
    3.2, 3.2, 4.5, 4.8, 4.8, 4.8, 4.8, 4.8,
    4.8, 4.8, 4.8, 4.8, 4.8, 4.5, 3.4, 3.0
], dtype=np.float64)


def eq32_basis(f, sr):
    """Exact magnitude response in dB per +1 dB for each of the 32 RigEffects peaking filters."""
    z = np.exp(-2j * np.pi * f[:, None] / sr)
    w = 2.0 * np.pi * np.minimum(0.45 * sr, EQ32_HZ) / sr
    a = np.sin(w) / (2.0 * EQ32_Q)
    k = 10.0 ** 0.025
    base = 1.0 - 2.0 * np.cos(w) * z + z * z
    slope = a * (1.0 - z * z)
    return 20.0 * np.log10(np.abs((base + slope * k) / (base + slope / k)) + 1e-12)


def apply_eq32(y, sr, gains32):
    """Mirror Source/dsp/RigEffects.h 32-band Match EQ bit-for-bit."""
    from scipy.signal import sosfilt
    coeff = []
    for freq, q, db in zip(EQ32_HZ, EQ32_Q, gains32):
        if abs(db) < 0.02:
            continue
        w = 2.0 * np.pi * min(0.45 * sr, float(freq)) / sr
        a = np.sin(w) / (2.0 * float(q))
        k = 10.0 ** (float(db) / 40.0)
        c = -2.0 * np.cos(w)
        a0 = 1.0 + a / k
        coeff.append(np.array([1.0 + a * k, c, 1.0 - a * k, a0, c, 1.0 - a / k]) / a0)
    return sosfilt(coeff, np.asarray(y, dtype=np.float64)).astype(np.float32) if coeff else np.asarray(y, dtype=np.float32)


def fit_eq32(y, target, sr, mix=None):
    """Fit a smooth, surgical 32-band Match EQ curve on active guitar frames with strict high-end fizz tailoring."""
    from scipy.signal import stft
    from scipy.optimize import minimize

    def _act_psd(sig):
        f, _, z = stft(sig, fs=sr, nperseg=4096, noverlap=3072, boundary=None, padded=False)
        P = np.abs(z) ** 2 + 1e-18
        e = P[(f >= 100) & (f <= 7200)].sum(0)
        act = e > max(1e-14, np.percentile(e, 95) * 0.005)
        if not np.any(act):
            return f, P.mean(1)
        return f, P[:, act].mean(1)

    f, p = _act_psd(y)
    _, t = _act_psd(target)
    diff = 10.0 * np.log10((p + 1e-12) / (t + 1e-12))
    mid = (f >= 75.0) & (f <= 4500.0)
    hi_cut = (f > 4500.0) & (f <= 14000.0)
    diff -= float(diff[mid].mean())
    B = eq32_basis(f, sr)
    B -= B[mid].mean(axis=0, keepdims=True)

    has_mix = False
    if mix is not None:
        try:
            centres, delta = record_error(y, target, mix, sr, curve=True)
            M = eq32_basis(centres, sr)
            M -= M.mean(axis=0, keepdims=True)
            has_mix = True
        except Exception:
            has_mix = False

    # Per-band bounds: musical sculpting in lows/mids, strictly capped presence, CUT-ONLY above 5 kHz!
    bounds = []
    for fc in EQ32_HZ:
        if fc < 80.0:
            bounds.append((-6.0, 2.0))
        elif fc <= 2500.0:
            bounds.append((-5.5, 4.0))
        elif fc <= 4000.0:
            bounds.append((-6.5, 2.0))
        elif fc <= 5000.0:
            bounds.append((-8.0, 0.5))
        else:
            bounds.append((-11.0, 0.0))

    w_mid = np.ones(int(mid.sum()), dtype=np.float64)
    # Weight 2-4.5 kHz presence precision slightly higher
    f_mid = f[mid]
    w_mid[(f_mid >= 2000.0) & (f_mid <= 4500.0)] = 1.35

    def objective(g):
        d = diff + B @ g
        err_mid = float(np.mean(np.abs(d[mid]) * w_mid))
        # Above 4.5 kHz: strongly penalize excess high-end/fizz (d > 0), gently match roll-off (d < 0)
        d_hi = d[hi_cut]
        err_hi = float(np.mean(np.maximum(d_hi, 0.0) * 1.4 + np.maximum(-d_hi, 0.0) * 0.25))
        # Smoothness across adjacent bands + L2 regularizer so the 32-band curve stays natural & musical
        smooth = 0.065 * float(np.mean(np.diff(g) ** 2)) + 0.015 * float(np.mean(g * g))
        mix_term = 0.22 * float(np.std(delta + M @ g)) if has_mix else 0.0
        return err_mid + 0.45 * err_hi + mix_term + smooth

    zero = np.zeros(32, dtype=np.float64)
    res = minimize(objective, zero, bounds=bounds, method="L-BFGS-B")
    gains = np.round(res.x, 1)
    # Remove tiny noise (<0.15 dB) so flat bands stay truly 0.0 dB
    gains[np.abs(gains) < 0.15] = 0.0
    return gains if objective(gains) < objective(zero) - 0.01 else zero
