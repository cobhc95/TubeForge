# TubeForge changelog

## 0.2.7

- **Fix Master `Match level` Toggle Across All Load Paths:**
  - Calibrate `matchedOutputGain` when restoring saved DAW/Standalone sessions (`setStateInformation`), loading Programs (`loadProgram`), browsing unmatched amps (`playAmpUnmatched`), and loading custom Cabinet IRs (`loadCustomCabIrFile`), fixing cases where toggling **Match level** had no audible effect on reopened projects.
  - Push updated `params_` to the audio engine when switching stereo voices (`Average` / `Left` / `Right`) via `voiceCabDirty_`.
  - Upgrade the level-matching calibration probe to a 4-chord realistic decaying guitar-string probe (`-28.4 dBFS` active DI) with full `cabLow`/`cabHigh`/`cabLevel` and 32-band Match EQ awareness — tightening all 7 stock presets into a **1.99 dB** spread (and matching *Metallica – Master of Puppets* cleanly into the stock bank).
  - Show an immediate status notice with the exact applied dB trim whenever **Match level** is toggled.

## 0.2.6

- **Master Preset Level Matching:** Add a **Match level** toggle (enabled by default, with explanatory tooltip) that automatically aligns the output loudness across all stock and personal presets (including Mono, Left/Right voices, and Stereo Dual-Rig) while keeping manual `Output` and `OUT` volume controls working normally. Also adds a capture-time **Match output to stock presets** option and an in-panel **Match & overwrite current preset** action in **Match song**.
- **Working Standalone Maximize Button:** Enable the native Windows maximize button and resizable scaling (up to `4×`, supporting both Mono and Stereo heights) in the standalone app, restoring window position, size, and maximized state across launches.
- **Per-Preset & Stepping Hotkeys:** Assign custom keyboard shortcuts to any stock or personal preset (via **Key** beside the preset box or **Hotkey** in **Library**), persisted in `Documents\TubeForge\Settings\PresetHotkeys.json`, plus `Alt+Left` / `Alt+Right` prev/next preset stepping.
- **GPU Acceleration Overhaul (AMD DirectML + NVIDIA CUDA/DirectML + CPU Fallback):** Add unified GPU detection (`gpu_backend.py`) that prioritizes CUDA with VRAM ranking + smoke test, ranks discrete AMD/NVIDIA/Intel DirectML adapters over integrated graphics/WARP, introduces `DmlSafeAdam` (zero `aten::lerp` CPU fallbacks across `amp_neural_match.py`, `amp_clean.py`, `amp_finetune.py`, and `amp_from_take.py`), enables `use_directml=True` for BS-RoFormer-SW stem separation with automatic CPU retry, adds GPU chunk-size backoff, and reports the active compute device in the capture progress bar.
- **New Stock Presets:** Bundle Metallica (*Master of Puppets*) and Children of Bodom (*Hate Crew Deathroll – Needled 24/7*) as stock presets (preset rigs only, no source audio files), level-matched to the rest of the stock bank.

## 0.2.5

- **Stereo Dual-Rig Mode (Split-and-Merge Pedalboard):** Add a **Mono / Stereo** toggle next to the preset/voice selector (Mono default). Switching to Stereo keeps **one shared centered Smart Gate** that splits via colored `L` (orange) and `R` (cyan) arrows into two parallel independent `Drive → Neural Amp → Cabinet → 32-Band Match EQ` chains, which merge back into **one shared centered Stereo Convolution Reverb** and **one shared Stereo Limiter**, with full independent amp/cabinet browsing and `.nam`/`.wav` import on either row.
- **Header `IN` & `OUT` Rotary Knobs:** Move `IN` and `OUT` trims to rotary knobs beside the header meters, wiring `IN` as the very first stage entering TubeForge (before Match Input, Tuner, Gate, Drive, and Amp) and `OUT` as the very last stage leaving TubeForge (after Reverb and Limiter).
- **32-Band Interactive Graphic Match EQ (`40 Hz–16 kHz`):** Upgrade the `MATCH EQ` panel from 6 knobs to a draggable 32-band graphic EQ (`1/3`-octave `40 Hz–2.5 kHz` + extra-fine `1/6`-octave precision across `2.5–10 kHz`), with zero-CPU bypass on flat bands, independent Left/Right curves in Stereo, and 100% backwards compatibility with older 6-band presets.
- **Full Per-Voice Neural Chains (Average / Left / Right):** Each stereo voice inside a `.tubforge` preset can now carry its own complete neural amp, drive pedal, cabinet IR, and 32-band Match EQ — so even in Mono mode, choosing **Left** vs **Right** can switch between completely different neural amps when an album used different rigs side-to-side (100% backwards-compatible with older presets).
- **Reworked Multi-Stage `32+32` (85,954-weight) Neural Engine + AVX2/FMA3 Runtime Dispatch:**
  - Expand the native C++ WaveNet engine up to 64 channels per layer array with runtime CPUID dispatch to a new **AVX2 + FMA3** kernel (`NamKernelAvx2.cpp`), running `32+32` widened amps at `~13–14%` of one CPU core in Mono.
  - Rework neural stability across the full `-46 dB` dying-note to `+15 dB` hot-pickup envelope (plus DI brightness generalization) while confining silence suppression strictly to true idle (`-88..-62 dB`) — eliminating dying-note sustain choking and hot-guitar instability.
  - Add high-gain category/crest screening (removing artificial `+6 dB` saturation caps and preventing blues/clean amp selection on metal tracks), anti-fizz cabinet selection (`2.5–15 kHz` speaker roll-off + cut-only high-end tailoring above `4.8–5 kHz`), full-clip FFT chroma alignment, independent Left/Right neural amp training with exact waveform phase & polarity lock (`+0.95..+0.996` correlation), and automatic verified BS-RoFormer-SW guitar isolation (with offline fallback).
  - Retrain all five bundled stock presets (*Waking the Demon*, *Pursuit Of Vikings*, *The Darkest Nights*, *Hades*, and *I Am Broken Too*) with verified natural sustain (`-3.0..+1.1 dB` vs stock tube amps down to `-58 dB`), clean `+10 dB` hot-guitar stability, and natural `5–16 kHz` speaker roll-off.
- **Stricter Multi-Point Matching Score (Why Scores Sit in the 80s):** Replaced single-spectrum average grading with a much stricter multi-point scoring metric (`section_match.py`) that simultaneously evaluates:
  1. Overall active spectral balance (`100 Hz–7.2 kHz`),
  2. Multiple time-sliced song sections across the full track (so a preset cannot score high by matching one riff while drifting on another),
  3. Per-note aligned attack snapshots and envelope decay (comparing your exact played notes against the album's matching notes), and
  4. Upper-mid broadband grit/fizz penalty (`2.5–4.5 kHz`).
  Because this multi-point standard penalizes local section drift, transient/envelope mismatch, and upper-mid fizz, realistic studio-grade matches now typically score in the **80–89%** range rather than the inflated 95%+ averages of single-spectrum matchers.
- **Portable Standalone + Offline/Online Runtime 3:** Release `TubeForge-Standalone.zip` alongside `TubeForge-Setup.exe` and `TubeForge-Runtime-3.zip` in GitHub Actions, with automatic local-ZIP offline detection and GitHub download prompt in both Setup and Standalone.

## 0.2.1

- Calibrate the input with five seconds of hard strums. Stock presets use a conservative, adjustable target. The correction stays fixed during play, never adds gain and cuts by at most 6 dB. Manual IN and OUT controls stay visible on the pedalboard.
- Retrain the five stock neural amps and fit separate Average, Left and Right cabinet corrections and editable Match EQ settings. Switch sides beside the preset name. Mono and similar sides use Average.
- Compare multiple sections, upper-mid noise and aligned note attacks when available. All five stock presets have section scores. Only *Waking the Demon* had enough aligned attacks for a note comparison. Scores from earlier versions used a different method.
- Retain the stereo channels in the local guitar estimator. Old mono stems remain mono. Use the original stereo recording for a new capture to recover the side options.
- Setup reuses runtime 3. The release workflow verifies the existing runtime and uploads it before Setup in a GitHub Actions draft.

## 0.2.0

### Pedalboard and controls

- Wait two seconds after the pointer stops moving before showing tooltips. Highlight selectors, knobs, cards and buttons on hover.
- Click the light on any pedal to bypass or enable it while keeping the current editor open. Orange means active and grey means bypassed. Each heading is centred across its card. Bypassing the drive preserves its model. Bypassing the limiter keeps it on the board. The amp and cabinet can run independently.
- Load your own WAV impulse response from **Cabinet → Import IR**. The former bottom settings strip has been removed.
- Fix a sudden jump in sample level at −0.54 dBFS that could cause crackling on loud notes even with the limiter enabled. Audio now retains floating-point headroom through the EQ. Use the limiter after Reverb to constrain final sample peaks.
- Edit the entire rig from one pedalboard in the standalone app and TubeForge VST3. Select a picture to change the model or adjust its controls. Page through the amp and cabinet libraries and see the capture credits and licence.
- Keep the tuner, input and output meters and a small song comparison graph beside the preset controls. The graph shows the last saved match. Turning a knob leaves that score unchanged.
- Open **Match song** for the DI and song panels. Record or load a DI, drop a song into the window, paste a file or path, or browse. Audition the selection and drag its boundaries on the waveform.
- View the four bands of the Smart Gate expander separately from the amp's noise training status. TubeForge Gate remains available as a separate VST3.
- Use **+** after Reverb to insert a stereo sample-peak limiter. Move it before Reverb to let the room decay naturally. Reverb can then raise the output above the limiter ceiling.

### Modular tone matching

- Match an amp and measured cabinet response before adjusting the pedal and final EQ. Pro NAM considers 39 amp-only stock captures and eligible imports, leaving known combined captures available for manual use.
- Compare bypass, Boost, Green OD, Crunch and Preamp ahead of the amp. The matcher keeps bypass when the improvement is marginal. Change the drive model, level, tone or gain after matching without training again.
- Train with input noise passing through the selected drive. The pedal stays separate from the trained amp. Switch cabinets and adjust six post-cabinet Match EQ bands independently.
- For an original tone, choose the drive, amp and cabinet, then use **Train on my noise** with a DI containing playing and a quiet stretch. Training checks soft and loud playing before saving a new preset. No song is required.
- Older captures with a recorded pedal keep that sound. **Drive → Rematch from source** uses the archived DI and song to estimate a new editable rig. The original pedal settings cannot be recovered from a combined neural capture.

### Library and presets

- Show imported amps and cabinets first in both browsers. A **Yours** badge identifies each import, including those in subfolders.

- Import individual or multiple NAMs and WAV cabinet IRs from the pedalboard, including drag and drop, duplicate checks and automatic numbering for name collisions.
- Browse Stock and Yours, search by name or amp tone, filter by nested folders and exclude individual imports from future song matches without disabling manual playback.
- Back up Documents/TubeForge as a single folder. Setup copies older imports, standalone preferences and update settings into the library. Previously deleted or edited stock presets stay that way across updates.

- Add 17 neural captures for a total of 58. The cabinet browser includes 60 measured WAV impulse responses across 19 source groups. Some are different microphones or positions on the same cabinet. The sources do not identify 30 distinct physical cabinets.
- Organise presets in Explorer. Subfolders appear as groups in the preset list. Personal presets and capture sources remain separate from the installed stock pack.
- Add Amon Amarth's *Pursuit of Vikings* and retrain all five stock rigs, including *The Darkest Nights*, *I Am Broken Too*, *Hades* and *Waking the Demon*. The pack contains the rigs without the source recordings.
- Mean spectral match on the five training takes rose from 94.72% for the originals to 97.29%. On a separate chord test, harmonic separation improved by 0.60 dB and noise during normal playing fell by 3.41 dB on average versus the previous modular pass. Soft playing was 0.66 dB quieter relative to loud playing. *Waking the Demon* had 0.30 dB more noise on loud strums. These measurements do not predict listening preference.

### Inside the pedalboard

These examples show demo imports alongside stock gear. The blue **Yours** badge stays visible when you search or filter by folder.

![Amp browser](https://raw.githubusercontent.com/cobhc95/TubeForge/v0.2.0/docs/screenshots/amp-browser.png)

![Cabinet browser](https://raw.githubusercontent.com/cobhc95/TubeForge/v0.2.0/docs/screenshots/cabinet-browser.png)

### Windows installation

- Close TubeForge and your DAW before upgrading. Setup reuses runtime 3 or a local **TubeForge-Runtime-3.zip** beside the installer. If neither is present it downloads the ZIP from GitHub and verifies its SHA-256 checksum before installation. Setup updates the standalone app, TubeForge VST3, TubeForge Gate VST3 and engine in place according to your component choices.
- Runtime 3 omits the BS-RoFormer-SW weights. Without a local model or saved stem, the engine estimates guitar from the stereo mix. Centred and mono parts can be harder to isolate. An isolated guitar track works best in those cases.
- Refresh Windows file versions on incremental builds and check the app and both plugin versions before packaging.
