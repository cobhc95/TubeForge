# TubeForge changelog

## 0.2.5

- **Stereo Dual-Rig Mode (Mono default + Stereo toggle):** Add a **Mono / Stereo** toggle next to the preset/voice selector. Mono remains the default single-rig layout; switching to Stereo unfolds a parallel pedalboard row underneath (`L` top → Out L, `R` bottom → Out R) running two independent Drive + Neural Amp + Cabinet + Match EQ chains into one shared **Stereo Convolution Reverb**, shared **Smart Gate**, and shared **Stereo Limiter**, with full independent amp/cabinet browsing and `.nam`/`.wav` import on either row.
- **Full Per-Voice Neural Chains (Average / Left / Right):** Each stereo voice inside a `.tubforge` preset can now carry its own complete neural amp, drive pedal, cabinet IR, and Match EQ — so even in Mono mode, choosing **Left** vs **Right** can switch between completely different neural amps when an album used different rigs side-to-side (100% backwards-compatible with older presets).
- **Multi-Stage `32+32` (85,954-weight) Neural Engine + AVX2/FMA3 Runtime Dispatch:**
  - Expand the native C++ WaveNet engine up to 64 channels per layer array with runtime CPUID dispatch to a new **AVX2 + FMA3** kernel (`NamKernelAvx2.cpp`), running `32+32` widened amps at `~12–13%` of one CPU core in Mono (~0.003 dB 44.1/48 kHz parity).
  - Add full-clip FFT chroma coarse-to-fine alignment (`find_coarse_offset`), automatic `-10 dBFS` DI reference normalization, ultrasonic `8–15 kHz` speaker roll-off screening (`CabinetBank` + cut-only `finish_eq`), quiet-gap pickup-hum (`-48 dB`) silence training, Stage 3 pedalboard control polish (`cabLow`/`cabHigh` recall), independent Left/Right neural amp training with exact waveform phase & polarity lock, and automatic verified BS-RoFormer-SW guitar isolation (with offline fallback).
  - Retrain all five bundled stock presets (*Waking the Demon*, *Pursuit Of Vikings*, *The Darkest Nights*, *Hades*, and *I Am Broken Too*) — improving every song across Average, Left, and Right stereo voices (`+0.8` to `+3.4` points, `-40` to `-83 dB` quiet floors).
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
