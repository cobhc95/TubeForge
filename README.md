<p align="center">
  <img src="Resources/logo/tubeforge-128.png" width="110" alt="TubeForge logo">
</p>

<h1 align="center">TubeForge</h1>

<p align="center">
  <b>🎸 Capture the guitar tone of any song you love — with a multi-stage neural amp &amp; cabinet engine — then play it live at zero latency.</b><br>
  Free · Open Source (AGPL-3.0) · Windows · VST3 Plugins <i>and</i> Portable Standalone App · Runs Locally on Your PC
</p>

<p align="center">
  <a href="https://github.com/cobhc95/TubeForge/releases/latest"><b>⬇️ Download TubeForge</b></a>
  &nbsp;·&nbsp;
  <a href="https://youtu.be/adNxwfk5qS4"><b>🎧 Live Audio Demo (YouTube)</b></a>
  &nbsp;·&nbsp;
  <a href="#install">📖 How to install</a>
  &nbsp;·&nbsp;
  <a href="#neural-pipeline">🧠 How the 0.2.5 neural engine works</a>
</p>

![TubeForge window](docs/screenshots/window.png)

> 🎧 **Live Play-Along Demo:** [**Watch on YouTube — *The Darkest Nights* (As I Lay Dying) play-along**](https://youtu.be/adNxwfk5qS4)  
> *Casual live play-through using TubeForge 0.2.5 (guitar on the Left channel vs the album on the Right) — please excuse a few playing mistakes here and there!*

## 🔥 What TubeForge does

1. 🎙️ **Record your clean guitar DI** playing a riff straight inside TubeForge (or load a WAV/FLAC recording).
2. 🎵 **Load any song** (WAV, MP3, FLAC). TubeForge scans the full track to line up your performance with the album guitar — even if you started recording seconds early or late.
3. ⚡ **Press CAPTURE TONE.** A multi-stage GPU-accelerated neural engine isolates the stereo album guitars, screens 39 amp-only stock [NAM](https://github.com/sdatkinson/neural-amp-modeler) captures for tone, low fizz, ultrasonic speaker roll-off, and quiet idle floor, widens the winning neural amp to **32+32 channels (~86k weights, 6.3x larger than stock NAM)**, and trains independent neural chains for **Average**, **Left**, and **Right** stereo album channels.
4. 🤘 **Play live in Mono or True Stereo.** Your finished rig runs locally at zero latency via a runtime-dispatched **AVX2 + FMA3** C++ engine (`~13–14%` of one CPU core in Mono) with editable Drive, Amp, Cabinet, **32-band interactive Match EQ (`40 Hz–16 kHz`)**, 4-band Smart Gate, shared Stereo Convolution Reverb, Limiter, Match Input, and header **IN / OUT** rotary trims. Flick the **Mono / Stereo** switch beside the preset selector at any time to split the centered **Smart Gate** into parallel **Left** and **Right** pedalboard chains (`Drive → Amp → Cabinet → Match EQ`) merging into one shared **Stereo Reverb**!

Also included:
- 🚪 **Smart Gate:** zero-latency 4-band noise expander (also shipped as a standalone **TubeForge Gate** VST3 for any other amp sim).
- 🏛️ **Real Convolution Reverb:** four measured acoustic rooms (Room, Studio, Hall, Arena) with live background crossfade rebuilding.
- 🎚️ **Chromatic Tuner:** supports standard guitar, 7/8-string, and bass down to low B (31 Hz).
- 🎛️ **Mono & Stereo Dual-Rig Mode:** Default **Mono** mode lets you switch between **Average**, **Left**, and **Right** voices — each recalling its own full neural amp, drive, cabinet IR, and Match EQ. Flip the **Mono / Stereo** switch next to the preset selector to unfold a second parallel pedalboard underneath and run independent **Left** and **Right** neural rigs into one shared stereo Reverb & Limiter!
- 🔌 **DAW or No DAW:** run inside REAPER/Cubase/Ableton/Studio One as VST3, or launch `TubeForge.exe` directly through your ASIO/Windows audio interface.

---

<a id="install"></a>

## ⬇️ Download and install

**Requirements:** Windows 10 or 11 (64-bit) and an audio interface (or DAW). An NVIDIA (CUDA) or AMD/Intel (DirectML) GPU accelerates neural matching; CPU fallback is built in automatically.

Every GitHub release ships **three assets**:

| Download | What it is |
|---|---|
| **[TubeForge-Setup.exe](https://github.com/cobhc95/TubeForge/releases/latest/download/TubeForge-Setup.exe)** | Full Windows installer (no admin needed). Installs VST3 plugins (`TubeForge.vst3`, `TubeForge Gate.vst3`), Standalone app (`TubeForge.exe`), capture engine, 58 stock amps, 60 measured IRs, and 7 stock presets. |
| **[TubeForge-Standalone.zip](https://github.com/cobhc95/TubeForge/releases/latest/download/TubeForge-Standalone.zip)** | Portable standalone app (`TubeForge.exe` + `TubeForge Engine`). Extract and play without running an installer. |
| **[TubeForge-Runtime-3.zip](https://github.com/cobhc95/TubeForge/releases/download/runtime-3/TubeForge-Runtime-3.zip)** | Optional offline Python 3.12 + PyTorch runtime pack (~400 MB) for offline installation. |

### Online or Offline Runtime 3 Handling (Both Setup and Standalone)

- **Setup (`TubeForge-Setup.exe`)**: Reuses an already-installed Runtime 3 automatically. If missing, it first looks for `TubeForge-Runtime-3.zip` in the same folder as Setup (offline install). Only if neither is found does Setup download Runtime 3 from GitHub and verify its pinned SHA-256 checksum before extracting.
- **Portable Standalone (`TubeForge-Standalone.zip`)**: Lets you play all stock amps and presets immediately. On launch, if Runtime 3 is not installed yet, it checks for `TubeForge-Runtime-3.zip` beside `TubeForge.exe` (offering one-click offline setup) or offers to download and SHA-256-verify Runtime 3 from GitHub so **Match Song** and neural training are ready.
- **Updating from 0.2.0–0.2.6 to 0.2.7**: 0.2.7 reuses the same **Runtime 3**. Close your DAW and TubeForge, then run the new Setup. Your custom presets, imports, and `Documents\TubeForge` library are preserved.

### First-time launch

- **Without a DAW:** Launch **TubeForge**, click **AUDIO** to choose your audio interface (ASIO preferred) and guitar input channel, check the **IN** meter, then flip **STANDBY** to **ON**.
- **In a DAW:** Rescan VST3 plugins (default install path: `%LOCALAPPDATA%\Programs\Common\VST3`) and insert **TubeForge** on a mono/stereo guitar track.

### 🆘 Troubleshooting

| Problem | Fix |
|---|---|
| Setup or Standalone cannot download Runtime 3 | Download `TubeForge-Runtime-3.zip` separately and place it **still zipped** beside `TubeForge-Setup.exe` or `TubeForge.exe` (browser copies like `TubeForge-Runtime-3 (1).zip` also work). |
| DAW does not see TubeForge | Rescan `%LOCALAPPDATA%\Programs\Common\VST3` (or your custom VST3 path chosen during Setup). |
| No audio in Standalone | Verify **STANDBY** is flipped to **ON**, the correct single guitar input is chosen in **AUDIO**, and Windows output volume is not muted. |
| Uninstall | Windows **Settings → Apps → Installed apps → TubeForge**. Your `Documents\TubeForge` library is left untouched. |

---

<a id="neural-pipeline"></a>

# 🧠 Under the Hood: The 0.2.5 Neural Tone-Matching Pipeline

Most tone matchers stop at static EQ matching — applying a single averaged EQ curve on top of an unchanged amp model. That can match a long-term frequency graph while still feeling wrong on pick attacks, palm-muted chugs, chord clarity, and upper-mid fizz.

TubeForge 0.2.5 runs a **10-stage modular DSP + Stereo Dual-Rig neural matching pipeline** in `Tools/tubforge_engine.py`, `Tools/amp_neural_match.py`, `Tools/rig_bank.py`, `Tools/trust_mask.py`, and `Tools/section_match.py`:

```
Raw DI + Full Mix Song
   │
   ├─► 1. Studio Guitar Isolation (BS-RoFormer-SW auto-verified; offline stereo fallback)
   ├─► 2. Automatic DI Level Normalization (2nd-highest 250 ms peak → -10 dBFS reference)
   ├─► 3. Full-Clip Coarse-to-Fine Alignment (FFT 12-bin chroma + ±300 ms per-note tracking)
   ├─► 4. Fizz, Quiet-Floor & Speaker Roll-Off 39-Amp Screening (harmonicity + p10 + 8–15 kHz)
   ├─► 5. Exact Function-Preserving WaveNet Widening (16+8 → 32+32 ch, 85,954 weights, AVX2)
   ├─► 6. Stage 1: 4-Resolution Multi-Snapshot Neural Amp Training (single clean physical cab)
   │         • 256-pt pick snap · 512-pt chug transient & envelope · 2048-pt body · 4096-pt harmonics
   │         • 4-band harmonicity & inter-harmonic fizz suppression (1.25–8 kHz)
   │         • Full-range dynamic stability (-46 dB dying notes to +15 dB hot pickups + DI brightness tilt)
   │         • True-idle silence floor (-88 to -62 dB) preserving 100% natural note sustain
   ├─► 7. Stage 2: 60-Cabinet Anti-Fizz Re-Search + Cut-Only High-End Roll-Off + Low-LR Neural Polish
   ├─► 8. Stage 3: Fast Post-Neural Rig Control Polish + 32-Band Graphic Match EQ (40 Hz–16 kHz)
   ├─► 9. Stereo Dual-Rig Training: Independent Left & Right Neural Amps + Waveform Phase Lock
   └─► 10. Stricter Multi-Point Scoring + Real-Time C++ AVX2+FMA3 Mono / Stereo Playback (Zero Latency)
```

### Why 0.2.5 Match Scores Typically Sit in the 80s
Older single-spectrum matchers average the entire song into one static EQ curve, making it easy to hit `95%+` even when pick attacks, palm mutes, or upper-mid fizz feel wrong. TubeForge 0.2.5 uses a **much stricter multi-point grading algorithm** across the full song:
- **Multi-section consistency:** Splits the track into active time windows so tone must hold across intro, verse, chorus, and palm-muted riffs.
- **Aligned note attacks & envelope decay:** Lines up your played notes against the album's matching notes (`±300 ms` tracking) and grades both spectral accuracy and transient/decay shape.
- **Upper-mid fizz penalty:** Explicitly penalizes broadband inter-harmonic grit in the `2.5–4.5 kHz` harshness band.

Because every local mismatch is penalized, an **80–89%** score in 0.2.5 represents a much tighter, more realistic live-guitar match than a `95%+` single-spectrum average.

### Stage-by-stage technical breakdown

1. **Guitar Isolation (`separate_guitar_bs_roformer`)**
   - When online, TubeForge automatically downloads and checksum-verifies **BS-RoFormer-SW** (MIT-licensed via `python-audio-separator`) on first use into `Models/separator`, isolating true Left and Right stereo guitar stems from drums, bass, and vocals.
   - When completely offline without weights, it seamlessly falls back to `stereo_guitar_estimate` (spatial side-energy + sustained-harmonic vs percussive-burst masking). Cached stems are reused automatically on rematches.

2. **Automatic DI Reference Normalization (`measure_di_ref_db`)**
   - Measures the DI's 2nd-highest 250 ms peak (the exact same detector used by live **Match Input** in `Source/dsp/InputMatch.h`) and normalizes the internal capture reference toward **−10 dBFS** so weak and hot pickups enter the saturation screener at a consistent level.

3. **Full-Clip Coarse-to-Fine Alignment (`find_coarse_offset` + `trust_mask.align`)**
   - **Coarse pass (~0.08 s):** Vectorized FFT cross-correlation across 12 normalized pitch-chroma bands (`80–2000 Hz`) searches and verifies the *entire* clip for the true riff offset — even if your DI starts several seconds before or after the song section.
   - **Fine pass (±300 ms):** Tracks local micro-timing and slight tempo drift across both Left and Right guitar channels independently, masking out silent, unrelated, or cymbal-bleed regions.

4. **Fizz-, Noise- & Roll-Off-Aware 39-Amp Screening (`select_cleanest_amp_rig` + `CabinetBank`)**
   - Screens all **39 amp-only stock NAMs** (out of 58 bundled captures; combined amp+pedal captures remain available manually) plus eligible user imports across **Bypass**, **Boost**, **Green OD**, **Crunch**, and **Preamp** front-ends paired with the **60 measured IRs** (`19` source groups).
   - Evaluates **multi-section spectral accuracy**, **2.5–4.5 kHz harmonicity**, **broadband floor excess**, **quiet-gap pickup hiss (`p10`)**, **raw-mix accuracy** (`rig_bank.record_error`), and **8–15 kHz cabinet speaker roll-off** so no flat/unfiltered IR or noisy overdriven capture beats a tight, authentic speaker rig.

5. **Exact Function-Preserving WaveNet Widening (`widen_nam`)**
   - Standard NAM WaveNets typically use `16+8` channels (~13,500 weights). TubeForge widens the winning amp into a **32+32 channel WaveNet (85,954 weights — 6.3x larger; the C++ engine supports up to 64+64 channels)** via exact mathematical expansion:
     - Existing channels retain the exact stock NAM weights; newly added channels receive small random input projections and zero output projections into existing channels/heads.
     - At Step 0, the widened network reproduces the stock NAM **bit-for-bit (−200 dB error)** while unlocking 6.3x more nonlinear capacity at half the CPU of 48+48 (`~12–13%` of one core in Mono, `~25%` in Dual-Amp Stereo).
   - Runs **GPU-first** (`CUDA` → `DirectML` on AMD/Intel/NVIDIA Windows GPUs) with automatic CPU fallback.

6. **Stage 1 — 4-Resolution Multi-Snapshot Neural Amp Training**
   - Draws stratified 1-second snapshots from up to **12 time buckets across both Left and Right album channels** (strictly masked to confident aligned frames; free-play DIs with `< 12%` alignment automatically switch to multi-quantile spectral + harmonicity distribution matching).
   - Trains the widened `32+32` WaveNet through a single clean physical measured cabinet IR under a joint multi-term loss:
     - **4-Resolution Log-Mel STFT** (`256`-pt pick snap, `512`-pt chug transient, `2048`-pt midrange body, `4096`-pt chord harmonics & low end) with local ±1..2 frame timing tolerance.
     - **Envelope / Pick-Attack Dynamics** on the `512`-pt transient STFT to match palm-mute tightness and attack-to-sustain punch.
     - **4-Band Harmonicity & Inter-Harmonic Fizz Floor** (`1.25–2.5`, `2.5–4.5`, `4.5–6`, `6–8 kHz`) to push harmonic definition up and suppress broadband hash between harmonics.
     - **Joint Multi-Level Stability, Pickup Jitter & Real Pickup-Hum Gate:** Every training step simultaneously runs `-36 dB` dying notes, normal playing, `+6 dB` hot pickups, `±4 dB` pickup jitter on album snapshots, and synthetic + measured DI hiss/hum up to `-48 dB` — preserving natural sustain while keeping quiet gaps between notes dead silent (`−48` to `−83 dB`).

7. **Stage 2 — 60-Cabinet Re-Search, Ultrasonic Roll-Off Trim & Secondary Neural Polish**
   - Once Stage 1 reshapes the amp's harmonics, the engine re-searches all **60 measured IRs** against the new neural amp output and applies bounded minimum-phase residual EQ + cut-only ultrasonic roll-off (`finish_eq` matching the album's natural `>7.5 kHz` speaker roll-off).
   - Runs a **low-learning-rate Stage 2 neural polish** through that updated cabinet so amp and speaker lock together.

8. **Stage 3 — Fast Post-Neural Pedalboard Control Polish (`polish_rig_controls`)**
   - Without modifying the trained weights, sweeps real-time pedalboard controls — **input micro-trim (`±2 dB`, guarded by steady-state idle floor)**, **pedal tone**, and real-time **cabinet low-cut / high-cut (`cabLow` / `cabHigh`)** — keeping changes only when they improve the stereo stem & raw-mix match without raising noise.

9. **Stereo Dual-Rig Training (`train_stereo_side_voices` + `section_match.py`)**
   - Screens the amp library independently for **Left** and **Right** album channels. If an album used two genuinely different amps side-to-side (e.g., on *I Am Broken Too*, Left picks `Magnatone Super 59 Pushed` while Right picks `Friedman Dirty Shirley Crunch G8`), each side trains its own dedicated `32+32` neural amp from scratch; otherwise each side warm-starts from **Average** and specializes its `32+32` neural amp and physical cabinet IR for that channel.
   - **Exact Waveform Phase & Polarity Lock (`align_ir_to_reference_waveform`):** FFT-aligns Left and Right cabinet IRs to exact 0-sample lag and matching polarity against Average so Stereo mode has zero Haas delay or mono-sum comb-filtering.
   - All three complete neural rigs (`Average`, `Left`, `Right`) live inside a single `~7.7 MB` `.tubforge` preset — seamlessly backwards-compatible with older single-amp presets.

10. **Real-Time C++ AVX2 + FMA3 Mono & Stereo Playback (`NamKernel.h`, `NamKernelAvx2.cpp`, `PluginProcessor.cpp`, `RoomReverb.h`)**
    - Runtime CPUID dispatch automatically picks **AVX2 + FMA3** (register-tiled 4-sample batching), falling back seamlessly to **AVX** or **SSE** on older CPUs, with exact sample-rate parity (`CabRate.h` matches 44.1 and 48 kHz within `0.003 dB`).
    - **Mono mode (default)** runs one neural rig (`~12–13%` of one core). **Stereo mode** runs two independent neural rigs (`Left → Out L`, `Right → Out R`) into one shared **Stereo Convolution Reverb** (`RoomReverb::processStereo`), shared **Smart Gate**, and shared **Stereo Limiter**.

---

# 📚 Pedalboard & Features in Detail

## Pedalboard & Modular Signal Chain

Signal flow: **IN trim → Match Input → Smart Gate → Drive Pedal → Neural Amp → Tone Stack → Cabinet IR + Low/High Cut → Match EQ (6 bands) → Reverb → OUT trim → Optional Linked Stereo Limiter** *(Limiter can also be moved before Reverb)*.

- **Click any pedal's top-left light** to bypass/enable it without leaving your current editor (orange = active, grey = bypassed).
- **Match song** opens the DI recorder/loader and song waveform selector. Drag the selection handles (15–45 s) and audition either DI or Song inline.
- **Train on my noise** lets you pick any stock or imported amp + drive + cabinet manually and train it on your own DI noise floor without needing a song.

![Song part and match graph](docs/screenshots/song-part-and-match.png)

### Match your input (`Source/dsp/InputMatch.h`)

Open **Amp → Calibrate 5s** and play several hard chords at your normal interface gain. TubeForge measures the second-highest 250 ms peak across five seconds (rejecting clipping or silent takes), trims half the excess above the preset reference (default `−10 dBFS`, capped at `−6 dB`, never boosting), and holds that fixed gain while you play — never chasing volume with continuous AGC. Editing the rig locks the fixed trim; **Reset** clears it.

### Mono / Stereo Dual-Rig Switch & Voices (Average / Left / Right)

- **Mono mode (default):** Switch **Average**, **Left**, and **Right** beside the preset name to recall each side's complete neural amp, drive pedal, physical cabinet IR, 6-band Match EQ, and saved spectrum graph (with full backwards compatibility for older single-amp presets).
- **Stereo mode:** Click **Mono / Stereo** beside the voice selector to unfold a parallel pedalboard row underneath (`L` on top → Out L, `R` below → Out R). Click any pedal on either row to browse amps/cabs, import `.nam`/`.wav` gear, or edit knobs independently per channel, feeding one shared Stereo Reverb and Stereo Limiter. Panning hard Left or hard Right in a DAW isolates that side's exact album tone automatically.

### Amp & Cabinet Library (58 Stock NAMs · 60 Measured IRs · 7 Stock Rigs)

Select **Amp → Import NAM** or **Cabinet → Import IR** (or drag-and-drop files onto the card). Your imports appear first with a blue **Yours** badge and support nested folders (`Documents\TubeForge\Amps\Yours`, `Cabinets\Yours`, `Presets\Yours`). Search by model, author, folder, or tag (**clean**, **blues**, **crunch**, **rock**, **metal**, **high gain**, **distorted**).

![Amp browser showing imported and stock clean amps](docs/screenshots/amp-browser.png)

![Cabinet browser showing imported and stock impulse responses](docs/screenshots/cabinet-browser.png)

## Smart Gate & Standalone TubeForge Gate VST3

A zero-latency 4-band expander (`~0.1%` CPU) that learns per-band hum and hiss automatically (or via **Learn noise**) while leaving active playing bit-for-bit untouched. Drag any band's orange threshold line directly or double-click for automatic. Also ships as a separate **TubeForge Gate** VST3 plugin for use ahead of any other amp sim.

![Smart Gate](docs/screenshots/smart-gate.png)

## Real Convolution Reverb

Four recorded acoustic spaces (**Room**, **Studio**, **Hall**, **Arena**) with zero-latency convolution, background crossfaded parameter rebuilding (Decay, Bass/High Decay, Size, Pre-Delay, Low/High Cut, Width, Early Reflections), and 11 stock room presets. Uses zero CPU when bypassed.

![Reverb controls](docs/screenshots/reverb-tab.png)

## Chromatic Tuner

Always visible in the header, listening directly to your clean DI before the gate. Click ⚙ to pick **Guitar (40 ms)**, **7/8-string (70 ms)**, or **Bass (120 ms)** and A4 reference calibration.

![Tuner settings](docs/screenshots/tuner-settings.png)

## Presets, Capture Sources & Retraining

- **Programs** (`Documents\TubeForge\Programs`) save the entire TubeForge state (gate, rig, knobs, reverb).
- **Capture Sources** (`Documents\TubeForge\Capture Sources\*.tubsource`) archive your private DI, song slice, and separated stem locally so **Library → Retrain** can rerun newer TubeForge engines on your captures without re-separating. Capture sources are never embedded inside shared `.tubforge` presets.
- **Seven modular stock presets** are bundled with Setup and Standalone: Amon Amarth (*Pursuit Of Vikings*), As I Lay Dying (*The Darkest Nights*), Bullet For My Valentine (*Waking the Demon*), Children of Bodom (*Needled 24/7*), Kalmah (*Hades*), Killswitch Engage (*I Am Broken Too*), and Metallica (*Master of Puppets*).

---

## Build from source

Requires Visual Studio 2022 or newer (C++ workload), CMake 3.22+, and Inno Setup 7 (`ISCC.exe`) for packaging. JUCE 8.0.9 is fetched automatically by CMake.

```powershell
cmake -S . -B build-release -DTUBFORGE_RELEASE=ON
cmake --build build-release --config Release --target TubForgeBench TubForge_VST3 TubeForgeGate_VST3 TubForge_Standalone --parallel 6
powershell -ExecutionPolicy Bypass -File installer\build-release.ps1
powershell -ExecutionPolicy Bypass -File installer\make-runtime-pack.ps1
```

`build-release.ps1` produces both `dist\TubeForge-<ver>-Setup.exe` and `dist\TubeForge-<ver>-Standalone.zip`. GitHub Actions (`.github/workflows/release.yml`) builds on a clean Windows runner whenever a `v<version>` tag matching `CMakeLists.txt` is pushed, verifies `TubeForge-Runtime-<n>.zip` against the pinned SHA-256 in `installer/TubeForge.iss`, and publishes all three files atomically from a draft release.

---

## Licence & Credits

TubeForge is released under the [GNU AGPL-3.0](LICENSE) licence. Third-party components retain their own licences:

- **Bundled Stock Amps:** 58 NAM captures in `Captures/Amps` (39 marked amp-only for matching) from community contributors via [pelennor2170/NAM_models](https://github.com/pelennor2170/NAM_models) under GPL-3.0 (see `Captures/CREDITS.txt` and `Captures/COPYING.txt`). Stock presets inherit GPL-3.0.
- **Bundled Cabinet IRs:** 60 measured impulse responses across 19 source groups (CC0, CC BY 4.0, and public domain; see `Captures/Cabinets/CREDITS.txt` and `index.json`).
- **Bundled Reverb IRs:** Four recorded rooms from RSoANU and Detmold University of Music under CC BY 4.0 (see [Resources/reverb/CREDITS.md](Resources/reverb/CREDITS.md)).
- **Runtime Pack (`TubeForge-Runtime-3.zip`):** Python 3.12 ([python-build-standalone](https://github.com/astral-sh/python-build-standalone), PSF licence), packages in `installer/requirements.txt`, and [audio-separator](https://github.com/nomadkaraoke/python-audio-separator) (MIT).
- **Frameworks & SDKs:** [JUCE](https://juce.com) (AGPL-3.0), [Neural Amp Modeler](https://github.com/sdatkinson/neural-amp-modeler), and Steinberg ASIO SDK 2.3 (`external/asiosdk`, GPL-3.0 option).
- Amp and brand names (Mesa/Boogie, Marshall, Peavey, EVH, Vox, ENGL, Orange, and others) are trademarks of their respective owners and are used solely to identify capture sources; TubeForge is not affiliated with or endorsed by them.

Only capture songs you have the right to use.
