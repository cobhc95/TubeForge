# The reverb's recorded rooms

TubeForge's four reverb rooms are real impulse responses, measured in real spaces by the researchers below, and built
into the plugin. All four are licensed under the
[Creative Commons Attribution 4.0 International licence (CC BY 4.0)](https://creativecommons.org/licenses/by/4.0/).

| TubeForge room | Recorded in | From |
|---|---|---|
| Room | The recording studio of the ANU Research School of Physics, Canberra, with its wall panels on the wood (live) side. Source 1, receiver R03x03y, first-order B-format (RØDE NT-SF1). | RSoANU dataset |
| Studio | The same studio with the panels on the felt (treated) side. Source 1, receiver R03x03y. | RSoANU dataset |
| Hall | The Konzerthaus of the Detmold University of Music, seat 163, with its acoustic enhancement system on the "Sinfonieorchester" setting (about 2 s). Set A, C1S1R2_RevC3, the left and right capsules of the open array (10 cm apart). | Detmold SRIR database |
| Arena | The same hall and seat with the system on its longest setting, "Organ/Choir" (about 5 s), C1S1R2_RevC7, with four slap echoes added (see below). No freely licensed recording of a stadium or arena exists; this is the largest real space available, with the echoes a stadium's stands give. | Detmold SRIR database |

## Sources

- **RSoANU:** J. Chesworth, A. Bastine, T. Abhayapala, "Room Impulse Response Dataset of a Recording Studio with
  Variable Wall Paneling Measured Using a 32-Channel Spherical Microphone Array and a B-Format Microphone Array",
  *Applied Sciences* 14(5), 2095 (2024), doi:10.3390/app14052095. Data: https://doi.org/10.5281/zenodo.10720345,
  CC BY 4.0.
- **Detmold SRIR database:** S. V. Amengual Garí, B. Şahin, D. Eddy, M. Kob, "Open Database of Spatial Room Impulse
  Responses at Detmold University of Music", AES Convention 149 (2020). Data: https://doi.org/10.5281/zenodo.4116247,
  CC BY 4.0.

## What was changed

The recordings were modified by `Tools/prepare_reverb_ir.py`:

- made stereo: the B-format ones decoded to two virtual cardioids at ±50° after calibrating X, Y and Z on the
  diffuse tail (the published channel gains are not consistent with FuMa); the Detmold ones are the open array's left
  and right capsules;
- resampled to 48 kHz where needed, started at the direct sound, and the direct sound itself removed (TubeForge
  plays the dry signal on its own);
- in each octave, the part after the recording reaches its noise floor replaced by a synthetic continuation of the
  room's own decay (noise with the room's spectrum, decay rate and left/right coherence), so the tail fades cleanly;
- left and right balanced to the same energy, the level normalised, and stored flattened (times the inverse of the
  slowest band's decay) as 24-bit FLAC;
- Arena only: four slap echoes added at 260, 430, 610 and 860 ms, each a short, low-passed copy of the room's first
  30 ms of reflections.

The plugin then changes them further with the reverb's controls (size, decay, high and bass decay, pre-delay, early
level, cuts and width).
