"""Shared neural rig with independent, editable stereo tone fits."""
import numpy as np
from scipy import signal
from scipy.optimize import least_squares
if __package__:
    from .rig_bank import eq_basis, apply_post_eq, KEYS
    from .trust_mask import align, reference_render, GRID
else:
    from rig_bank import eq_basis, apply_post_eq, KEYS
    from trust_mask import align, reference_render, GRID

EDGES = np.geomspace(100, 7200, 21)
F = np.sqrt(EDGES[1:] * EDGES[:-1])


def db(x):
    return 10*np.log10(np.maximum(x, 1.e-16))


def features(x, sr):
    # 85 ms windows, 25 ms hop. Pool energy, never sum out-of-phase waveforms.
    hop = sr//40
    f, t, z = signal.stft(x, sr, nperseg=4096, noverlap=4096-hop, boundary=None, padded=False)
    power = np.abs(z)**2
    bands = np.stack([power[(f>=lo)&(f<hi)].sum(0) for lo,hi in zip(EDGES,EDGES[1:])],1)
    grit = np.median(power[(f>=2500)&(f<4500)],axis=0)
    return t, np.column_stack([bands, grit])


def shape(a):
    levels = db(a)
    return np.maximum(levels - db(a[..., :17].mean(-1, keepdims=True)), -40)


def windows(a):
    active = a[:,:-1].sum(1)
    return active > max(1.e-14, np.percentile(active,95)*.001)


def differences(a,b):
    diff = shape(a)-shape(b)
    # Keep broadband grit separate from the bright harmonics in these bands.
    return np.mean(abs(diff[...,:-1]),axis=-1) + .28*np.maximum(diff[...,-1],0)


def notes(di, target, sr, times):
    lag, similarity, active = align(reference_render(di,sr),target,sr,max_ms=200)
    if np.mean(active & (similarity>.30)) < .10:
        return []
    _, x = features(di,sr)
    energy = db(x[:,:-1].sum(1))
    attacks = np.maximum(0,np.diff(db(x[:,:-1]),axis=0)).mean(1)
    peaks = signal.find_peaks(attacks, distance=5, prominence=1.)[0]+1
    pairs = []
    for i in peaks:
        k = min(len(lag)-1,round(times[i]*sr/GRID))
        j = i + round(lag[k]/(sr//40))
        if (active[k] and similarity[k]>.30 and energy[i]>energy.max()-28
                and 0<=j<len(times)-4 and i<len(times)-4):
            pairs.append((int(i),int(j)))
    return pairs


def assess(a,b,pairs,side_targets=None):
    ax,bx = windows(a),windows(b)
    if not ax.any() or not bx.any():
        return dict(score=0.,sections=0,notes=0)
    overall = float(differences(a[ax].mean(0), b[bx].mean(0)))
    sections, events, envelope = [], [], []
    for start in range(0,len(a),80):
        sl = slice(start,start+80)
        if min(ax[sl].sum(),bx[sl].sum())<10:
            continue
        sections.append(float(differences(a[sl][ax[sl]].mean(0), b[sl][bx[sl]].mean(0))))
    # Score each side with its own alignments before pooling when evaluating stereo Average.
    sources = side_targets if side_targets else [(b, pairs)]
    note_sections = set()
    for target_b, side_pairs in sources:
        sbx = windows(target_b)
        for i,j in side_pairs:
            u,v = a[i:i+4],target_b[j:j+4]
            if not ax[i] or not sbx[j]:
                continue
            events.append(float(differences(u.mean(0),v.mean(0))))
            envelope.append(abs(float(db(u[0,:-1].sum())-db(u[-1,:-1].sum())
                                      -db(v[0,:-1].sum())+db(v[-1,:-1].sum()))))
            note_sections.add(i//80)
    def robust(values):
        return .7*np.mean(values)+.3*np.percentile(values,85)
    segment = robust(sections) if sections else overall
    error = .35*overall+.65*segment
    # A few coincidental hits do not establish a matched performance.
    usable = len(events)>=5 and len(note_sections)>=2
    if usable:
        error = .60*error + .32*robust(events) + .08*robust(envelope)
    return dict(score=round(float(100*np.exp(-error/12)),2), sections=len(sections),
                notes=len(events) if usable else 0, sectionDb=sections,
                noteDb=float(robust(events)) if usable else None, overallDb=overall)


def plot(power,sr):
    f=np.fft.rfftfreq(4096,1/sr)
    values=np.interp(np.geomspace(60,10000,128),f,db(power))
    return np.clip(values-values.max(),-55,0).tolist()


def correction_filter(y, power, sr, excess):
    # Minimum phase, capped partial correction against each channel's own
    # envelope. Smooth narrow pitch peaks before comparing different takes.
    from scipy.ndimage import gaussian_filter1d
    f,p=signal.welch(y,sr,nperseg=4096)
    delta=db(gaussian_filter1d(power,4))-db(gaussian_filter1d(p,4))
    delta-=np.median(delta[(f>180)&(f<4200)])
    curve=np.clip(.60*delta,-2.5,2.5)*np.interp(f,[55,130,5500,7800],[0,1,1,0])
    # Broad upper-mid compensation for excess inter-harmonic noise. Keep the
    # treble outside this band and avoid overreacting to tiny level changes.
    curve-=np.clip(excess-.2,0,1.25)*np.interp(f,[1800,2800,4100,5200],[0,1,1,0])
    curve[f>4000]=np.minimum(0,curve[f>4000])
    cep=np.fft.irfft(curve*np.log(10)/20)
    cep[1:2048]*=2
    cep[2049:]=0
    return np.fft.irfft(np.exp(np.fft.rfft(cep)))[:1024]


def voices(di,wet,stem,sr,gains,cab=None):
    """Fit independent voicings on the actual selected rig, retaining raw IR and NAM."""
    n=min(len(di),len(wet),len(stem))
    if n<max(sr,8192):
        return []
    di,wet=di[:n],wet[:n]
    channels=np.asarray(stem[:n]).reshape(n,-1)[:,:2].T
    energy=np.mean(channels**2,axis=1)
    if max(energy)<1.e-12:
        return []
    channels=channels[energy>max(energy)*.01]
    times,a=features(wet,sr)
    if not windows(a).any():
        return []
    refs=[features(x,sr)[1] for x in channels]
    plots=[signal.welch(x,sr,nperseg=4096)[1] for x in channels]
    links=[notes(di,x,sr,times) for x in channels]
    targets=[('Average',np.mean(refs,axis=0),np.mean(plots,axis=0),[],list(zip(refs,links)))]
    if len(refs)==2:
        diff=shape(refs[0].mean(0))[:-1]-shape(refs[1].mean(0))[:-1]
        if np.mean(abs(diff))>.15 or np.max(abs(diff))>.6:
            targets.extend((name,r,pl,lk,None) for name,r,pl,lk in zip(('Left','Right'),refs,plots,links))
    results=[]
    base=np.array(gains,dtype=float)
    mat=eq_basis(F,sr)
    mat-=mat[:17].mean(0)
    for name,b,power,pairs,side_targets in targets:
        active=windows(b)
        if not active.any():
            continue
        # Regularise the side fit toward the common amp. Different performances
        # must not produce extreme EQ just to match the pitches being played.
        excess=shape(a[windows(a)].mean(0))[-1]-shape(b[active].mean(0))[-1]
        kernel=correction_filter(wet,power,sr,excess) if cab is not None else np.ones(1)
        trial=signal.fftconvolve(wet,kernel)[:n].astype('float32')
        trial_data=features(trial,sr)[1]
        delta=shape(trial_data[windows(trial_data)].mean(0))-shape(b[active].mean(0))
        def objective(g):
            return np.r_[delta[:-1]+mat@g, .65*g,
                         1.5*max(0,delta[-1]+np.mean((mat@g)[(F>2500)&(F<4500)])-.25)]
        correction=least_squares(objective,np.zeros(6),bounds=(-3,3),loss='soft_l1').x
        best=None
        best_cost=float('inf')
        for amount in (0.,.5,1.):
            settings=np.clip(np.round(base+amount*correction,1),-12,12)
            y=apply_post_eq(trial,sr,settings-base)
            data=features(y,sr)[1]
            summary=assess(data,b,pairs,side_targets=side_targets)
            grit=shape(data[windows(data)].mean(0))[-1]-shape(b[active].mean(0))[-1]
            cost=-summary['score']+max(0.,grit-.25)
            if cost<best_cost:
                best_cost=cost
                best=dict(summary,name=name,gains=settings.tolist(),target=plot(power,sr),
                          matched=plot(signal.welch(y,sr,nperseg=4096)[1],sr))
        if cab is not None:
            best['cabIr']=signal.fftconvolve(cab,kernel)[:len(cab)].tolist()
            best['kernel']=kernel
        results.append(best)
    return results


def attach(preset,di,wet,stem,sr):
    gains=[preset.get(k,0.) for k in KEYS]
    options=voices(di,wet,stem,sr,gains,preset['cabIr'])
    if not options:
        return wet
    main=options[0]
    kernel=main['kernel']
    for item in options:
        del item['kernel']
    wet=signal.fftconvolve(wet,kernel)[:len(wet)].astype('float32')
    preset.update(cabIr=main['cabIr'],matchVoices=options,matchVoice=0,matchScorePercent=main['score'],
                  targetSpectrumDb=main['target'],matchedSpectrumDb=main['matched'])
    preset.update(zip(KEYS,main['gains']))
    return apply_post_eq(wet,sr,np.array(main['gains'])-gains)
