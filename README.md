# TubeForge

**Capture the guitar tone of a finished song, then play through it.**

TubeForge is a VST3 amp plugin for Windows. You give it a recording of your own clean guitar (a DI) and a mixed song. It separates the guitar from the song, picks the closest of 41 real amp captures, and matches the cabinet and tone to the record. The result is a preset you play through live. Everything runs on your own computer: no account, no cloud, no upload.

![TubeForge window](docs/screenshots/window.png)

## What it does

1. **Your DI.** Load a recording of your clean guitar playing the riff (or record it straight into the plugin with REC DI). The play button lets you hear it through the current rig, and the × removes it.
2. **The song.** Load the mixed song (wav, mp3, flac). TubeForge finds where your riff is in the song and selects that part (15 to 45 seconds). Drag the edges or the whole part to choose another one; the play button plays the selected part.
3. **Capture tone.** The guitar of the selected part is separated with BS-RoFormer, the closest amp is chosen from a bank of community [NAM](https://github.com/sdatkinson/neural-amp-modeler) captures, and the cabinet and tone are matched to the record. The graph shows the record (orange) against your capture (blue) with a match percentage.
4. **Play.** Every capture is saved as a preset under `Documents\TubeForge\Presets`. Nine knobs (input, gate, gain, tight, bass, mid, treble, presence, output) adjust it.

![Song part and match graph](docs/screenshots/song-part-and-match.png)

Capture engines:

- **Pro NAM + RoFormer** (default): guitar separation plus real amp models. On the PC it was developed on (with a Radeon GPU), a capture takes about 4 minutes when the guitar has to be separated from a full mix and about 1.5 minutes for an isolated guitar track; older PCs take longer.
- **Fast C++ Local DSP**: a built-in matcher, a few seconds, tone only.

The target menu tells the engine what the song is: **Auto Detect**, **Full Mix** (isolate the guitar first) or **Isolated Amp Track**.

## Download

Get both from the [Releases](../../releases) page. Windows 10 or 11, 64-bit, and a VST3 host (tested in REAPER).

| | Setup | Portable |
|---|---|---|
| File | `TubeForge-<version>-Setup.exe` | `TubeForge-<version>-Portable.zip` |
| Installs to | `%LOCALAPPDATA%\Programs\Common\VST3\TubeForge.vst3` and `%LOCALAPPDATA%\TubeForge Engine` | wherever you unzip it |
| Admin rights | not needed | not needed |
| Uninstall | `%LOCALAPPDATA%\TubeForge Engine\uninstall.ps1` | delete the folder |

Both downloads are small. On first setup they fetch the engine from its original sources, about **2.5 GB, once**:

- Python 3.12 ([python-build-standalone](https://github.com/astral-sh/python-build-standalone), checked against its published SHA-256)
- the Python packages in [`installer/requirements.txt`](installer/requirements.txt) (PyTorch, audio-separator and others, from PyPI)
- the community NAM amp captures from [pelennor2170/NAM_models](https://github.com/pelennor2170/NAM_models) (GPL-3.0)
- the BS-RoFormer-SW separation model, downloaded by [audio-separator](https://github.com/nomadkaraoke/python-audio-separator)

After that, captures run offline.

**Portable:** unzip, double-click `Set up the engine.cmd` once, then add the folder to your DAW's VST3 paths (REAPER: Options > Preferences > Plug-ins > VST) and rescan. Keep `TubeForge.vst3` and the `TubeForge Engine` folder side by side.

The downloads are not code-signed, so Windows SmartScreen may warn the first time ("More info" > "Run anyway").

## Good to know

- Use a DI of the same riff as the part of the song you capture. If your DI plays different notes, TubeForge still matches the overall tone and says so in the status line.
- A capture uses up to 45 seconds of your DI and the same length of the song.
- With a GPU the amp renders use DirectML when available; otherwise everything runs on the CPU.
- Loaded presets play the same at any sample rate (tested at 44.1 and 48 kHz).

## Build from source

Needs Visual Studio 2022 or newer (C++ workload) and CMake 3.22 or newer. JUCE 8.0.9 is fetched by CMake.

```powershell
cmake -S . -B build-release -DTUBFORGE_RELEASE=ON
cmake --build build-release --config Release --target TubForge_VST3
powershell -ExecutionPolicy Bypass -File installer\build-release.ps1
```

The last step writes the Setup and Portable downloads to `dist\`. The capture engine is in `Tools\tubforge_engine.py` (Python); the plugin runs it in the background and loads the preset it writes.

## Licence

TubeForge is released under the [GNU AGPL-3.0](LICENSE), as JUCE requires for open-source projects.
Third-party parts keep their own licences: [JUCE](https://juce.com) (AGPL-3.0), the [NAM amp captures](https://github.com/pelennor2170/NAM_models) (GPL-3.0, made by the Neural Amp Modeler community), [Neural Amp Modeler](https://github.com/sdatkinson/neural-amp-modeler), [audio-separator](https://github.com/nomadkaraoke/python-audio-separator) and the BS-RoFormer models it downloads, and the Python packages listed in `installer/requirements.txt`. None of these are bundled in the downloads; the setup fetches them from their sources.

Only capture songs you have the right to use.
