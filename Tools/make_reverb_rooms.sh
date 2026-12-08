#!/bin/sh
# Rebuilds Resources/reverb/{room,studio,hall,arena}.flac/.json from the published recordings (Resources/reverb/CREDITS.md):
#   $1  a folder holding, unpacked:
#       rsoanu_wood_S1_R03x03y_fuma.wav, rsoanu_felt_S1_R03x03y_fuma.wav
#           the Bformat W, X, Y, Z of RSoANU_RIRs_Bformat_RodeNTSF1/{Wood,Felt}_Source1/MAT Files/RIR_S1_R03x03y.mat
#           (zenodo.org/records/10720345) written as 4-channel float WAVs, in that order
#       C1S1R2_RevC3.wav, C1S1R2_RevC7.wav
#           SetA_SingleSources/Data/KonzertHaus/OpenArray/ArtificialReverb/ of DetmoldSRIR_v01.zip (zenodo.org/records/4116247)
#   PY  a Python with numpy, scipy and soundfile (TubeForge's runtime has them)
set -e
S="$1"; PY="${PY:-python}"
R="$(dirname "$0")/../Resources/reverb"; T="$(dirname "$0")/prepare_reverb_ir.py"
ANU="RSoANU, Chesworth, Bastine, Abhayapala (2024), CC BY 4.0"
DET="Detmold SRIR database, Amengual Gari et al. (2020), CC BY 4.0"
"$PY" "$T" "$S/rsoanu_wood_S1_R03x03y_fuma.wav" "$R" room --format fuma --diffuse-eq --early-ms 25 \
    --place "Recording studio of the ANU Research School of Physics, wood wall panels (live)" --credit "$ANU"
"$PY" "$T" "$S/rsoanu_felt_S1_R03x03y_fuma.wav" "$R" studio --format fuma --diffuse-eq --early-ms 25 \
    --place "Recording studio of the ANU Research School of Physics, felt wall panels (treated)" --credit "$ANU"
"$PY" "$T" "$S/C1S1R2_RevC3.wav" "$R" hall --format stereo --channels 3,2 --early-ms 80 \
    --place "Konzerthaus Detmold, seat 163, symphonic acoustics (about 2 s)" --credit "$DET"
"$PY" "$T" "$S/C1S1R2_RevC7.wav" "$R" arena --format stereo --channels 3,2 --early-ms 120 \
    --slap "260:-18:-0.5,430:-14:0.4,610:-20:0.2,860:-22:-0.3" \
    --place "Konzerthaus Detmold, seat 163, its longest acoustics (about 5 s), with the slap echoes of a stadium bowl added" --credit "$DET"
