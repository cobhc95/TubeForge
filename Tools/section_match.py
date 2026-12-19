"""Shared neural rig with independent, editable stereo tone fits."""
import numpy as np
from scipy import signal
from scipy.optimize import least_squares
if __package__:
    from .rig_bank import eq_basis, apply_post_eq, apply_eq32, fit_eq32, KEYS
    from .trust_mask import align, reference_render, GRID
else:
    from rig_bank import eq_basis, apply_post_eq, apply_eq32, fit_eq32, KEYS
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
    ref = reference_render(di, sr)
    coarse = 0
    try:
        if __package__:
            from .amp_neural_match import find_coarse_offset
        else:
            from amp_neural_match import find_coarse_offset
        coarse = find_coarse_offset(ref, target, sr)
    except Exception:
        coarse = 0
    n = min(len(ref), len(target))
    tgt_sh = np.zeros(n, dtype=np.float32)
    if coarse >= 0:
        if coarse < n:
            tgt_sh[:n - coarse] = target[coarse:n]
    else:
        if -coarse < n:
            tgt_sh[-coarse:n] = target[:n + coarse]
    lag, similarity, active = align(ref[:n], tgt_sh, sr, max_ms=300)
    if np.mean(active & (similarity>.30)) < .10:
        return []
    _, x = features(di,sr)
    energy = db(x[:,:-1].sum(1))
    attacks = np.maximum(0,np.diff(db(x[:,:-1]),axis=0)).mean(1)
    peaks = signal.find_peaks(attacks, distance=5, prominence=1.)[0]+1
    pairs = []
    hop = sr // 40
    for i in peaks:
        k = min(len(lag)-1,round(times[i]*sr/GRID))
        j = i + round((lag[k] + coarse)/hop)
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


def voices(di,wet,stem,sr,gains,cab=None,bank=None,amp_y=None):
    """Fit independent voicings on the actual selected rig, optionally selecting per-side physical IRs."""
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
    targets=[('Average',np.mean(refs,axis=0),np.mean(plots,axis=0),[],list(zip(refs,links)),None)]
    if len(refs)==2:
        diff=shape(refs[0].mean(0))[:-1]-shape(refs[1].mean(0))[:-1]
        if np.mean(abs(diff))>.15 or np.max(abs(diff))>.6:
            targets.extend((name,r,pl,lk,None,ch_w) for name,r,pl,lk,ch_w in zip(('Left','Right'),refs,plots,links,channels))
    results=[]
    base=np.array(gains,dtype=float)
    mat=eq_basis(F,sr)
    mat-=mat[:17].mean(0)
    for name,b,power,pairs,side_targets,ch_wav in targets:
        active=windows(b)
        if not active.any():
            continue
        # Principle 6: for Left/Right voices, optionally audition the 60-cab bank independently
        # and use a side-specific physical IR when it clearly improves that channel's fit.
        use_wet, use_cab, side_cab_name = wet, cab, None
        if bank is not None and amp_y is not None and ch_wav is not None and cab is not None:
            try:
                side_ir, _ = bank.choose(amp_y[:n], ch_wav, final=True)
                cand_wet = signal.fftconvolve(amp_y[:n], side_ir)[:n].astype('float32')
                # Level-match cand_wet to wet so outputGain stays consistent when switching voices
                g_lv = float(np.sqrt((np.mean(wet**2)+1e-12)/(np.mean(cand_wet**2)+1e-12)))
                side_ir = (side_ir * g_lv).astype('float32')
                cand_wet = (cand_wet * g_lv).astype('float32')
                s_shared = assess(features(wet,sr)[1], b, pairs)['score']
                s_side = assess(features(cand_wet,sr)[1], b, pairs)['score']
                if s_side > s_shared + 0.25:
                    use_wet, use_cab, side_cab_name = cand_wet, side_ir.tolist(), bank.selected['name']
            except Exception:
                pass
        a_use = features(use_wet, sr)[1] if use_wet is not wet else a
        # Regularise the side fit toward the common amp. Different performances
        # must not produce extreme EQ just to match the pitches being played.
        excess=shape(a_use[windows(a_use)].mean(0))[-1]-shape(b[active].mean(0))[-1]
        kernel=correction_filter(use_wet,power,sr,excess) if use_cab is not None else np.ones(1)
        trial=signal.fftconvolve(use_wet,kernel)[:n].astype('float32')
        trial_data=features(trial,sr)[1]
        delta=shape(trial_data[windows(trial_data)].mean(0))-shape(b[active].mean(0))
        def objective(g):
            return np.r_[delta[:-1]+mat@g, .65*g,
                         1.5*max(0,delta[-1]+np.mean((mat@g)[(F>2500)&(F<4500)])-.25)]
        correction=least_squares(objective,np.zeros(6),bounds=(-3,3),loss='soft_l1').x
        best=None
        best_cost=float('inf')
        # First check 32-band surgical Match EQ (exact mirror of C++ RigEffects 32-band graphic EQ!)
        ref_wav = ch_wav if ch_wav is not None else (np.mean(channels, axis=0) if len(channels) > 1 else channels[0])
        try:
            g32_full = fit_eq32(trial, ref_wav, sr)
        except Exception:
            g32_full = np.zeros(32, dtype=np.float64)
        for scale32 in (0.0, 0.5, 1.0):
            g32 = np.round(g32_full * scale32, 1)
            g32[np.abs(g32) < 0.15] = 0.0
            y = apply_eq32(trial, sr, g32)
            data = features(y, sr)[1]
            summary = assess(data, b, pairs, side_targets=side_targets)
            grit = shape(data[windows(data)].mean(0))[-1] - shape(b[active].mean(0))[-1]
            cost = -summary['score'] + max(0., grit - .25)
            if cost < best_cost:
                best_cost = cost
                best = dict(summary, name=name, gains=[0.0]*6, matchEq32=g32.tolist(),
                            target=plot(power, sr),
                            matched=plot(signal.welch(y, sr, nperseg=4096)[1], sr))
        if use_cab is not None:
            best['cabIr']=signal.fftconvolve(use_cab,kernel)[:len(use_cab)].tolist()
            best['kernel']=kernel
            if side_cab_name:
                best['cabName']=side_cab_name
        results.append(best)
    return results


def phase_align_ir(ir, target_peak, ref_sign=None):
    """Shift a cabinet IR by integer samples (up to +/-160) so its main peak aligns with target_peak
    and optionally matches ref_sign (+1/-1). Prevents comb-filtering when Stereo L+R are played together."""
    arr = np.asarray(ir, dtype=np.float32).copy()
    n = len(arr)
    if n < 16 or target_peak is None:
        return arr
    pk = int(np.argmax(np.abs(arr[:min(n, 512)])))
    if ref_sign is not None and arr[pk] * ref_sign < 0:
        arr = -arr
    shift = int(target_peak) - pk
    if shift == 0 or abs(shift) > 160:
        return arr
    out = np.zeros_like(arr)
    if shift > 0:
        out[shift:] = arr[:-shift]
    else:
        out[:n + shift] = arr[-shift:]
    return out


def align_ir_to_reference_waveform(side_ir, ref_wet, side_wet, max_shift=160):
    """Align side_ir in integer samples & polarity so side_wet matches ref_wet at 0-sample lag
    and positive correlation (eliminates Haas delay / phase cancellation between different L & R amps)."""
    arr = np.asarray(side_ir, dtype=np.float32).copy()
    n = min(len(ref_wet), len(side_wet))
    if n < 4096:
        return arr
    a = np.asarray(ref_wet[:n], dtype=np.float64)
    b = np.asarray(side_wet[:n], dtype=np.float64)
    # Use a 6-second active slice for instant FFT cross-correlation
    s0 = min(max(0, n // 4), max(0, n - 262144))
    s1 = min(n, s0 + 262144)
    a, b = a[s0:s1], b[s0:s1]
    c = signal.correlate(a, b, mode='full', method='fft')
    mid = len(a) - 1
    w = min(max_shift, mid)
    win = c[mid - w:mid + w + 1]
    idx = int(np.argmax(np.abs(win)))
    lag = idx - w  # positive lag means b needs to be delayed by +lag samples to match a
    sign = 1.0 if win[idx] >= 0 else -1.0
    arr *= sign
    if lag == 0:
        return arr
    out = np.zeros_like(arr)
    if lag > 0 and lag < len(arr):
        out[lag:] = arr[:-lag]
    elif lag < 0 and -lag < len(arr):
        out[:len(arr) + lag] = arr[-lag:]
    else:
        return arr
    return out


def attach(preset,di,wet,stem,sr,bank=None,amp_y=None):
    gains=[preset.get(k,0.) for k in KEYS]
    options=voices(di,wet,stem,sr,gains,preset['cabIr'],bank=bank,amp_y=amp_y)
    if not options:
        return wet
    main=options[0]
    kernel=main['kernel']
    avg_ir=np.asarray(main['cabIr'],dtype=np.float32)
    avg_pk=int(np.argmax(np.abs(avg_ir[:min(len(avg_ir),512)])))
    for idx, item in enumerate(options):
        del item['kernel']
        if idx > 0 and 'cabIr' in item:
            item['cabIr'] = phase_align_ir(item['cabIr'], avg_pk).tolist()
        if 'cabName' in item and 'cabModelName' not in item:
            item['cabModelName'] = item['cabName']
    wet=signal.fftconvolve(wet,kernel)[:len(wet)].astype('float32')
    preset.update(cabIr=main['cabIr'],matchVoices=options,matchVoice=0,matchScorePercent=main['score'],
                  targetSpectrumDb=main['target'],matchedSpectrumDb=main['matched'])
    preset.update(zip(KEYS,main['gains']))
    if 'matchEq32' in main:
        preset['matchEq32'] = main['matchEq32']
        return apply_eq32(wet, sr, main['matchEq32'])
    return apply_post_eq(wet,sr,np.array(main['gains'])-gains)
