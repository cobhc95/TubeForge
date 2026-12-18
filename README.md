<p align="center">
  <img src="Resources/logo/tubeforge-128.png" width="110" alt="TubeForge logo">
</p>

<h1 align="center">TubeForge</h1>

<p align="center">
  <b>🎸 Get the guitar tone of any song you love, then play through it.</b><br>
  Free · Windows · VST3 plugin <i>and</i> a program of its own · runs on your PC, no account, no cloud
</p>

<p align="center">
  <a href="https://github.com/cobhc95/TubeForge/releases/latest"><b>⬇️ Download TubeForge</b></a>
  &nbsp;·&nbsp;
  <a href="#install">📖 How to install</a>
</p>

![TubeForge window](docs/screenshots/window.png)

## 🔥 What it does

1. 🎙️ **Record your clean guitar** playing a riff, straight into TubeForge (or load a recording of it).
2. 🎵 **Load the song** you want to sound like. TubeForge finds the part where your riff is.
3. ⚡ **Press CAPTURE TONE.** It pulls the guitar out of the song, compares eligible neural amp models through measured cabinets, then refines the drive and EQ.
4. 🤘 **Play.** The result is a preset you play through live, with nine knobs to fine-tune it.

Also inside:

- 🚪 **Smart Gate:** a 4-band noise gate that kills hum and hiss without touching your tone.
- 🏛️ **Reverb:** four real recorded rooms, from a studio to an arena.
- 🎚️ **Tuner** above the pedalboard, for guitar, 7/8-string and bass.
- 💾 **Presets:** save the whole rig (gate, amp, knobs, reverb) in one click.
- 🔌 **No DAW needed:** plug your guitar into your audio interface and play through the TubeForge program.

<a id="install"></a>

## ⬇️ Download and install

You need: 💻 Windows 10 or 11 (64-bit) and 🔌 an audio interface for your guitar (or a DAW such as REAPER).

### 1️⃣ [Download TubeForge-Setup.exe](https://github.com/cobhc95/TubeForge/releases/latest/download/TubeForge-Setup.exe)

Close TubeForge and your DAW, then run Setup. Choose the standalone app, the VST3 plugins or both. No administrator access is required.

Setup reuses runtime 3 if it is installed. Otherwise it checks for `TubeForge-Runtime-3.zip` beside the installer. Only if both are missing does it download the runtime from GitHub (about 400 MB) and verify its SHA-256 checksum before installing.

**Installing offline?** Download [TubeForge-Runtime-3.zip](https://github.com/cobhc95/TubeForge/releases/download/runtime-3/TubeForge-Runtime-3.zip) in advance. Leave it zipped in the same folder as Setup.

### 2️⃣ Play! 🎸

- **Without a DAW:** open **TubeForge** from the Start menu. Click **AUDIO**, pick your audio interface and the input your guitar is plugged into, then flip **STANDBY** to **ON**.
- **In a DAW:** rescan your plugins and add **TubeForge** to a track.

### 🔄 Updating later

**0.2.1 uses the same runtime 3 as 0.2.0.** Close your DAW and TubeForge. Run the latest Setup and it will fetch runtime 3 if needed. Your personal captures and presets are kept. Once runtime 3 is installed, updates that use the same runtime only need Setup. See the [changelog](CHANGELOG.md) for details.

### 🆘 Something went wrong?

| Problem | Fix |
|---|---|
| Setup can't download or verify the runtime | Put `TubeForge-Runtime-3.zip` in the **same folder** as the setup (both in Downloads is fine), and don't unzip it. A browser's renamed copy such as `TubeForge-Runtime-3 (1).zip` works too. |
| My DAW doesn't show TubeForge | Rescan plugins. The setup puts them in `%LOCALAPPDATA%\Programs\Common\VST3`, unless you chose another folder. |
| I hear nothing in the program | Check that **STANDBY** is flipped to **ON**, and that the right input is chosen under **AUDIO**. The **IN** meter shows if your guitar is coming in. |
| It's too quiet or too loud | The program follows your Windows volume. |

To uninstall: Windows **Settings > Apps > Installed apps > TubeForge**. Your captures in Documents are kept.

---

# 📚 Everything in detail

## Pedalboard

**Match song** opens the DI and song panels. Record or load your DI, then drop a song, browse for it or paste a copied file or full path. Drag the waveform handles to choose a section. The graph shows the saved comparison. Editing controls does not calculate a new score.

Click the **light** at the top left of a pedal to bypass or enable it without changing the selected editor. Orange means active and grey means bypassed. Click anywhere else on the card to browse models or adjust settings.

Use the arrows to page through amps and cabinets. The gate feeds a single drive before the amp. Match EQ follows the cabinet. Use **+** after Reverb to add the stereo sample-peak limiter. Moving it before Reverb lets the room exceed the limiter ceiling.

To train an original tone, choose an amp and cabinet, set the drive, open **Amp** and record or load a DI with playing and a quiet stretch. Start noise training there. TubeForge adapts a copy of the neural amp, checks the tone on soft and loud playing and saves a new preset if it passes. The cabinet stays fixed. The four-band expander is separate.

### Match your input

Select **Amp → Calibrate 5s** and play several hard chords at your usual interface gain. The meter uses the second-highest quarter-second peak across five seconds. It rejects near-clipping and very quiet takes. Stock rigs start with **Match input** checked but use zero correction until you calibrate. The −10 dBFS target estimates a hard strum across the stock takes. Adjust it if needed. A recording cannot reveal the maximum your guitar could have produced.

TubeForge reduces half of any excess in dB, capped at 6 dB. It never boosts. The trim stays fixed while you play. Editing the rig locks that trim and clears the check. **Reset** removes it. Your last calibration follows stock presets in the same instance. Saved user presets use a fixed trim. The separate **IN** and **OUT** sliders control the rig before the gate and after reverb, ahead of a final limiter. Double-click for unity. Recording and calibration see the original DI.

### Choose the recorded side

**Average**, **Left** and **Right** recall different cabinet corrections, Match EQ settings and graphs for the same amp and drive. Average combines spectral power. It does not isolate a third guitarist in the centre. The selector stays on Average for mono or closely matching spectra. Changing sides replaces the six EQ trims, so save any edits you want to keep. Older presets show Single until rematched.

### Find your amps and cabinets

Use **Import NAM** in Amp or **Import IR** in Cabinet. Your imports appear first with a blue **Yours** badge, even inside subfolders. Search by name, filter by folder or narrow the amps by tone. The examples below use demo imports alongside the stock library.

![Amp browser showing imported and stock clean amps](docs/screenshots/amp-browser.png)

![Cabinet browser showing imported and stock impulse responses](docs/screenshots/cabinet-browser.png)

### Editable drive

Pro NAM song matching starts with the 39 stock entries marked as amp-only in `Captures/captures.json` and eligible imports. The matcher shortlists amps by tone, selects an amp and cabinet, and compares bypass with Boost, Green OD, Crunch and Preamp. It refines Drive, Tone and Level on the same grid as the plugin and keeps bypass for marginal changes. Noise training hears the chosen pedal feeding the amp. The saved rig runs that pedal separately so you can bypass it, replace it or turn the knobs without retraining. A boost controls level into the amp. Green OD, Crunch and Preamp also clip the signal.

Older combined captures keep their recorded drive. Open **Drive → Rematch from source** on a saved preset with a fixed drive to create a new match from the archived DI and song. This estimates a fresh rig and may change the amp and cabinet. The original pedal settings cannot be read from the neural weights. Training on DI alone preserves your chosen amp, including any effects already in it.

Use amp-only NAMs for imports. TubeForge screens common pedal and cabinet terms in filenames for untagged captures. A filename cannot establish what hardware was in the recording.

## How a capture works

1. **Your DI.** Load a recording of your clean guitar playing the riff (or record it straight into the plugin with REC DI). The play button lets you hear it through the current rig, and the × removes it.
2. **The song.** Load the mixed song (wav, mp3, flac). TubeForge finds where your riff is in the song and selects that part (15 to 45 seconds). Drag the edges or the whole part to choose another one; the play button plays the selected part.
3. **Capture tone.** The guitar of the selected part is estimated locally, the closest amp is chosen from a bank of community [NAM](https://github.com/sdatkinson/neural-amp-modeler) captures (how clearly it plays chords counts too, see Chords and top end), and the cabinet and tone are matched to the record. The graph shows the record (orange) against your capture (blue) with a match percentage.
4. **Play.** The five modular stock presets cover Amon Amarth (*Pursuit of Vikings*), As I Lay Dying (*The Darkest Nights*), Bullet For My Valentine (*Waking the Demon*), Kalmah (*Hades*) and Killswitch Engage (*I Am Broken Too*). Select a device on the pedalboard to adjust it.

### Organising presets in Explorer

Open **Library → All files** for the complete TubeForge folder. **Library → Presets** opens its Presets folder with **Stock** and **Yours** side by side. You can delete factory presets. Setup remembers previously installed names so updates preserve deletions and edits. Keep your own additions in Yours.

Create subfolders in either location and move your `.tubforge` files into them. The picker and Library group entries by folder, including nested paths such as **Yours / Live / Drop C**. If the picker is open, close and reopen it after a moment. Double-click a preset in the Library to load it. Presets in different folders can have the same filename.

Your archived DI and song sections stay in `Documents\TubeForge\Capture Sources`. Leave these files where they are when reorganising presets. A copied stock rig can play without these private recordings. Rematching needs the original source archive.

![Song part and match graph](docs/screenshots/song-part-and-match.png)

Capture engines:

- **Pro NAM + guitar isolation** estimates the guitar in stereo mixes by favouring panned, sustained notes over centred sounds and percussion. This can miss centred guitars and include other instruments. For best results, supply an isolated guitar track. Archived sources reuse their saved guitar stem. A complete, separately supplied local BS-RoFormer-SW model in `Models/separator` or `TUBEFORGE_SEPARATOR_DIR` takes precedence over stereo estimation. Runtime 3 excludes those weights because their redistribution terms are unclear.
- **Fast matcher**: a built-in matcher, a few seconds, tone only.

The song menu tells the engine what the song is: **auto detect**, **full mix** (isolate the guitar first) or **isolated amp track**. Both menus only affect the next capture; the sound you have loaded does not change.

## Clean amp

A high-gain amp amplifies whatever rides on a note (hiss, hum, the rounding of a 16-bit file) far more than the note itself, and turns it into hash under your playing. A gate cannot remove that, because the note is sounding. So after the amp is chosen, the capture engine retrains that amp's network on your DI:

- **It ignores noise on its input.** A hiss or hum added to the DI may change its output as little as possible.
- **It stays silent when nothing is played.** With only noise coming in, the amp itself is quiet; quiet and dying notes keep their sustain, because it tells them from noise by the waveform, not by level.
- **It stays the same amp.** The training runs in rounds of rising strength. After each round the amp is measured with noise it was not trained on, and the round is kept only while the tone of loud notes, dying notes and soft playing is still within fractions of a dB of the original amp.
- **The Smart Gate is relaxed to match.** The engine measures how the trained amp ends a chord by itself and stores a gate range in the capture: a noisy rig keeps the tight standard range, a quiet one gets a long range that leaves dying notes alone.

The network keeps its size: no extra CPU and no latency in the plugin. Measured in the plugin on the development DI (a high-gain capture, gates off, hiss at the DI's own noise level): noise under loud chords 15 dB lower, under dying notes 16 dB lower, the amp's output on hiss alone from 11 dB to 67 dB under its loud level, and the match to the record unchanged (88.7% before, 88.8% after). With a 16-bit DI file: 11 dB lower under loud notes, 15 dB under dying ones.

The step needs a GPU that DirectML can use to finish its training; on the CPU alone it stops at its time budget (about 5 minutes) with a weaker result, or keeps the original amp if the result does not pass its check. `--clean-amp 0` on the engine's command line switches it off.

## Chords and top end

Since 0.1.9 the engine also looks after what the match percentage does not show:

- **Chord clarity in the amp choice.** Each candidate amp plays six test chords at your playing level through its matched cab, and the engine measures how far the chord's own harmonics stand above the mud between them. Among amps that match the record about equally, the clearer one wins; tone remains the main factor. The clean-amp training also keeps chords clear (and may lower the distortion of single notes by at most 3.5 dB for it), then gives the amp 3 dB more drive.
- **A steadier cab in the lows.** If your DI does not play the record's notes, the cab is matched no finer than 1/3 octave below 300 Hz. A finer match there writes the difference between the two sets of notes into the cab as peaks and notches.
- **Top closed where it is only fizz.** Above 5 to 6 kHz the engine compares how much of the record's guitar is real harmonics with how much of the capture's is, and closes the cab's top by the difference (4 dB on the development song).
- **Cab resolution.** The matched cab follows the record in steps of 1/24 octave (`--cab-smooth 24`), which keeps a speaker's narrow resonances. On the test song it raised the match from 96.0 % to 97.1 % against 1/12 octave; a real cab response with a gentle correction (`--real-cab`) scored lower (92.3 %).
- **Reading the score.** New captures compare tone and broadband grit over the take and in two-second sections. When enough attacks line up across multiple sections, the score also compares short note windows and how they decay. Otherwise the graph says Sections only. The percentage is a diagnostic on the training performance, not a measure of perceived identity. Legacy Spectrum scores use a different calculation.
- **Notes and floor.** A band can reach the record's level with fewer notes and more noise-like floor between them. Every capture reports, for 1.5 to 6 kHz, how far its notes fall short of the record's and how much floor it adds (`topParts` in the preset, and in the engine's log).

## Smart Gate

A 4-band noise gate for your DI. It is on the **Smart Gate** pedal (before the amp; off in a new TubeForge, since the trained amps are quiet by themselves; turn it on for a noisy rig) and comes as a plugin of its own, **TubeForge Gate**, for use in front of any other amp.

![Smart Gate](docs/screenshots/smart-gate.png)

- It splits the guitar into lows, low mids, high mids and highs, and finds the noise of each band by itself: the hum in the lows, the hiss in the highs. Or stop playing and press **Learn noise** to measure it.
- A band is turned down when it falls toward its noise. A band you are playing in stays exactly as it was: while you play, the output is your input, bit for bit.
- **Threshold** (up to +60 dB over the noise; +10 dB to start), **depth** (up to 90 dB), **release** (60 ms to start, so pinch harmonics fade out instead of being cut off). Drag a band's orange threshold line to set that band by hand; double-click it to go back to automatic.
- **Evenness** keeps the bands together (100% = one ordinary gate). **Tone match** gives a band back what the gate took from the guitar, never more than came in.
- Zero latency, about 0.1% of one CPU core.

On a real DI with hum and hiss added (bench: `TubForgeBench --gate-test`), the noise in the gaps went down by 12 dB on the DI and by 17 dB after a high-gain capture, and the tone while playing was unchanged.

## Reverb

A room after the amp, under **Reverb**. It's off in a new TubeForge and uses no CPU until you turn it on; it's independent of the amp, so changing the amp or its preset leaves it as it is.

- **Four real rooms:** every one is a recording of a real space (an impulse response measured with a sine sweep), not a model:
  - **Room:** a recording studio's live room, wood panels (about 0.9 s).
  - **Studio:** the same studio with its felt panels: treated and even (about 0.75 s).
  - **Hall:** the Konzerthaus of the Detmold University of Music, from seat 163 (about 2.4 s).
  - **Arena:** the same hall on its longest acoustics (about 5 s), with the slap echoes of a stadium's stands added. Nobody has published a freely licensed recording of a stadium, so this is the largest real space there is to use.

  Who recorded them, their licence (CC BY 4.0) and what was changed are in [Resources/reverb/CREDITS.md](Resources/reverb/CREDITS.md).
- **Controls:** they shape the recording rather than replace it. **Decay** (25 to 200 % of the recorded room), **High decay** and **Bass decay** speed up or slow down the room's own decay in each octave; **Size** stretches the room (bigger: reflections further apart, longer, deeper); pre-delay, low cut and high cut (on the reverb only), width and early reflections. At their defaults you hear the room as it was recorded. A graph shows the room's decay and how long each octave rings.
![Reverb controls](docs/screenshots/reverb-tab.png)

- **Presets:** 11 stock rooms (Small Room to Ambient Wash) in `Documents\TubeForge\Reverb Presets`, plus your own.
- **How it's heard:** a zero-latency convolution that crossfades to the new room when you change a setting (the room is rebuilt in the background in 40 to 300 ms). About 5 % of one CPU core while on (bench: `TubForgeBench --reverb-test`, which also measures that every setting gives the decay it should).

## Presets

The **Program** bar under the title saves the whole of TubeForge in one file: the gate, the amp and its knobs, the reverb and the learned noise. They're kept in `Documents\TubeForge\Programs`, for every project (the folder keeps the name it had when they were called programs, so older ones still load). They're separate from the amp presets below it. A saved rig can also restore its effect controls.

## Play without a DAW

The setup can also install **TubeForge** as a program of its own (`TubeForge.exe`, in the Start menu): the same rig, played straight through your audio interface.

- **AUDIO** picks the interface (ASIO first, or Windows Audio), the one input your guitar is plugged into, the outputs, the sample rate and the buffer size. They're remembered, so the window opens by itself only on the first start.
- **STANDBY** works like an amp's standby switch. The program starts on STANDBY and goes back to it while the audio settings are open: nothing you play reaches the rig until you flip it to **ON**. If the wrong input (a microphone, say) is chosen, it can't hiss or feed back through your speakers.
- **IN and OUT** sit beside the switch: a tube that glows with the level and the peak in dB. IN shows your guitar on STANDBY too, so you can check the input before switching on.
- **The output follows the Windows volume**, even with an ASIO driver, which otherwise plays at full level.
- The strip shows what is playing: the interface, the input and the volume; its tooltip adds the sample rate and buffer.

## Tuner

A small tuner sits in TubeForge's header and is there above the pedalboard: the note, a needle for the cents (green within 3 cents) and the frequency. It listens to your clean DI. The ⚙ button sets the listening window (Guitar 40 ms, 7/8-string 70 ms, Bass 120 ms; longer finds lower notes, shorter reacts faster) and the reference A4. On test notes from a bass's low B (31 Hz) to the 12th fret of the high E it reads within 1 cent.

![Tuner settings](docs/screenshots/tuner-settings.png)

## Captures

Setup includes all 58 stock amp captures, 60 cabinet impulse responses and five presets, along with credits and licences. Your imports are stored separately from stock files.

The **Library** lists stock and imported captures, including older models with fixed effects.

### Import amps and cabinet responses

Select **Amp → Import NAM** or **Cabinet → Import IR**. Choose one or more files, or drag them onto the corresponding pedal or browser. Dropping audio onto the DI or song input still loads a recording. A single import also loads the model. Batch imports leave your sound unchanged. TubeForge skips identical personal files and numbers different files with the same name.

Use compatible WaveNet **amp-only** NAMs. LSTM models are unsupported. WAV responses use the first channel and a peak-aligned 2,048-sample window. Short IRs are padded. Imported models appear first in both browsers. Look for the **Yours** badge beside the illustration. The filename and folder appear below it. **Open folder** opens the selected library in Explorer. Add nested folders under **Yours**, then use the folder selector. Refresh rescans the library. The active browser also checks for changes automatically.

Search by model, author, folder or filename. For stock amps, try **clean**, **blues**, **crunch**, **rock**, **metal**, **high gain** or **distorted**. Distorted groups rock, crunch and metal. These are catalog tags. Imported gear is searchable by the names you give files and folders.

Eligible imports are included in Pro NAM song matching and rematching by default. Uncheck **Include in matching** to use a file manually only. Keep its adjacent `.tubmatch` file with it when moving it. A saved rig embeds the amp and processed response, so the original files can be removed without breaking playback.

### Back up and restore

Close TubeForge and your DAW. Copy the whole `Documents\TubeForge` folder, including Settings, Capture Sources, Programs, Gate Presets, Reverb Presets and these libraries:

| Folder | Stock | Yours |
|---|---|---|
| Amps | Factory NAMs | Imported NAMs |
| Cabinets | Factory WAVs | Imported IRs |
| Presets | Factory rigs | Personal rigs |

After reinstalling TubeForge with Setup, close the app and DAW. Rename the newly created TubeForge folder as a precaution and put your backed-up folder in its place. Replacing the folder preserves intentional deletions. Merging may bring back factory files. On different hardware, select your audio interface again. Keep DAW projects, external media, optional local separator models and interface drivers separately. Capture Sources can contain private audio. Do not distribute your backup as a public content pack.

## Playing any amp without a match

You do not have to capture a song to use an amp. On the **Library**, click any amp in the list (the 58 stock captures and your own) and press **Play amp** (or double-click it). It plays at once, as it is: the amp with the current cabinet, its level set so amps are about equally loud, no song and no matching.

- **Train on my noise** teaches that amp to ignore the noise on your DI (the same training a capture runs, without a song). Load or record your DI first. It takes a few minutes and saves the result as a preset, *amp name (trained)*, which shows up in the preset list. If the training does not pass its checks, the amp is kept as it was.
- Untrained or trained, the amp stays with the rig when you save a program or the project.

## Retraining a capture

Every capture keeps its **source** next to your presets, in `Documents\TubeForge\Capture Sources`: one `.tubsource` file with the DI you played, the part of the song that was matched and the guitar separated from it (about 10 MB). A preset says which engine version trained it; the Library shows both.

- **Retrain** (Library): click a preset, press Retrain. Today's engine runs again on the kept source and saves the result beside the old preset as *name retrained*, so you can compare the two. The separation is not repeated.
- **The source stays on your PC.** It holds a piece of the recording, so it is a separate file and is never inside a preset: share the preset, keep the source. To retrain on another PC, copy the `.tubsource` into that PC's `Capture Sources` folder.
- **Older captures** have no source. `Tools/update_capture.py old.tubforge your_di.wav new.tubforge` gives the amp inside one today's training (noise, chords) and keeps the tone; the amp choice and the cab match cannot be redone without the song.

## Install details

- The setup asks what to install: the VST3 plugins, the program, or both (both are ticked), and the folder for each. The plugins go to `%LOCALAPPDATA%\Programs\Common\VST3\` (`TubeForge.vst3` and `TubeForge Gate.vst3`) and the program to `%LOCALAPPDATA%\Programs\TubeForge` unless you pick other folders; the next update remembers your choice. The engine always goes to `%LOCALAPPDATA%\TubeForge Engine`.
- `TubeForge-Runtime-<n>.zip` holds Python 3.12 with the engine's packages (PyTorch, audio-separator and others) without external separator weights. It has a release of its own, **TubeForge runtime &lt;n&gt;**. Each version's notes say at the top which runtime it needs and whether it's new, and the setup won't install with the wrong one: it names the file it needs. Once installed, the zip can be deleted.

## Good to know

- **A new TubeForge** opens with the stock Killswitch Engage preset, ready to play. Projects you saved keep their own capture.
- **The window resizes:** drag its corner or an edge. Everything scales together, and the size is kept with the project.
- **Update check:** while the TubeForge window is open, at most once a day, it reads the version number of the latest release from GitHub. If there's a newer one, the **CHECK UPDATE** button in the header turns orange and reads **Update x.y.z**. Clicking it opens the release page in your own browser; nothing is downloaded or installed. **CHECK UPDATE** turns the check off (**Never check for updates**) or back on at any time. The setting is kept in `Documents\TubeForge\Settings\Updates.settings`.

- Current stock presets include the measured gate range. The tuner listens to the DI before the gate. Save a Program to retain the complete rig and learned gate data.
- Captures made before 0.1.7 keep the amp they have. Capture again to get the clean amp.
- Use a DI of the same riff as the part of the song you capture. If your DI plays different notes, TubeForge still matches the overall tone and says so in the status line.
- A capture uses up to 45 seconds of your DI and the same length of the song.
- With a GPU the amp renders and the clean-amp training use DirectML when available; otherwise everything runs on the CPU.
- Loaded presets play the same at any sample rate (tested at 44.1 and 48 kHz).
- Captures made before 0.1.9 keep their amp choice, cab and top end. Capture again to get the chord and top-end steps.
- Playing a capture takes about 3% of one CPU core (measured on a Ryzen 7 9700X at 44.1 and 48 kHz, 64- and 512-sample blocks) and adds no latency at 48 kHz (21 samples at 44.1 kHz, reported to the host). On a processor without AVX it is about 5.5%. Both paths give the same samples, bit for bit.

## Build from source

Needs Visual Studio 2022 or newer (C++ workload) and CMake 3.22 or newer. JUCE 8.0.9 is fetched by CMake.

```powershell
cmake -S . -B build-release -DTUBFORGE_RELEASE=ON
cmake --build build-release --config Release --target TubForge_VST3 TubeForgeGate_VST3 TubForge_Standalone
powershell -ExecutionPolicy Bypass -File installer\build-release.ps1
powershell -ExecutionPolicy Bypass -File installer\make-runtime-pack.ps1
```

Releases are built by GitHub Actions (`.github/workflows/release.yml`): raise `VERSION` in `CMakeLists.txt`, push, then push the tag `v<version>`. The setup is built on a clean Windows machine and published with the matching changelog entry as its notes. **Actions > Release > Run workflow** builds a setup without releasing it.

`build-release.ps1` writes the setup to `dist\`. `make-runtime-pack.ps1` writes `TubeForge-Runtime-<n>.zip` to `dist-runtime\`. Only rebuild the runtime pack when Python or `installer/requirements.txt` change; when you do, raise the number in `installer/runtime-version.txt` and update the version guard and SHA-256 in `installer/TubeForge.iss` to match the published ZIP. The capture engine is in `Tools\tubforge_engine.py` (Python); the plugin runs it in the background and loads the preset it writes.

## Licence

TubeForge is released under the [GNU AGPL-3.0](LICENSE), as JUCE requires for open-source projects.
Third-party parts keep their own licences:

- **Bundled:** the 58 stock captures in `Captures/Amps`, made by members of the Neural Amp Modeler community and collected in [pelennor2170/NAM_models](https://github.com/pelennor2170/NAM_models), under the GPL-3.0 (`Captures/COPYING.txt`; who made each one is in `Captures/CREDITS.txt`). The stock presets each contain one of them, so they are GPL-3.0 too.
- **Bundled:** the reverb's four rooms in `Resources/reverb`, impulse responses recorded by the RSoANU (Australian National University) and Detmold University of Music research teams, under CC BY 4.0, modified as described in [Resources/reverb/CREDITS.md](Resources/reverb/CREDITS.md).
- **Bundled in the runtime pack** (`TubeForge-Runtime-<n>.zip`): Python 3.12 ([python-build-standalone](https://github.com/astral-sh/python-build-standalone), PSF licence), the packages in `installer/requirements.txt` (each under its own licence, kept in its `*.dist-info` folder), [audio-separator](https://github.com/nomadkaraoke/python-audio-separator) (MIT).
- [JUCE](https://juce.com) (AGPL-3.0) and [Neural Amp Modeler](https://github.com/sdatkinson/neural-amp-modeler).
- **Bundled:** the program's ASIO support is built with Steinberg's ASIO SDK 2.3 (`external/asiosdk`), used under the GPL-3.0 option of its licence (`external/asiosdk/LICENSE.txt`). ASIO is a trademark of Steinberg Media Technologies GmbH.
- Amp and brand names (Mesa/Boogie, Marshall, Peavey, EVH, Vox, ENGL, Orange and others) are trademarks of their owners, used only to describe what each capture was made from; TubeForge is not affiliated with or endorsed by them.

The 60 measured IRs cover 19 source groups, including multiple takes and microphone positions. Physical cabinet identity is incomplete for some groups. See Captures/Cabinets/CREDITS.txt and index.json for CC0, CC BY 4.0 and public domain sources, credits and modifications.

Only capture songs you have the right to use.
