# Builds the two downloads from a release build of the plugin:
#   dist\TubeForge-<ver>-Setup.exe     (self-extracting installer made with Windows' own IExpress)
#   dist\TubeForge-<ver>-Portable.zip  (unzip anywhere, run "Set up the engine.cmd" once)
# First: cmake -S . -B build-release -DTUBFORGE_RELEASE=ON ; cmake --build build-release --config Release --target TubForge_VST3 TubeForgeGate_VST3
param([string]$Version = "0.1.5")
$ErrorActionPreference = "Stop"
$root  = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$vst3  = Join-Path $root "build-release\TubForge_artefacts\Release\VST3\TubeForge.vst3"
$dist  = Join-Path $root "dist"
$gate  = Join-Path $root "build-release\TubeForgeGate_artefacts\Release\VST3\TubeForge Gate.vst3"
foreach ($p in $vst3, $gate) { if (-not (Test-Path $p)) { throw "Release plugin not found: $p (build it first, see the top of this script)" } }

Remove-Item -Recurse -Force $dist -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $dist | Out-Null

# the engine files both downloads carry (no Python, packages or models: engine-setup.ps1 fetches those)
function Copy-Engine($dest) {
    New-Item -ItemType Directory -Force (Join-Path $dest "Tools"), (Join-Path $dest "Models\User_NAMs") | Out-Null   # User_NAMs: drop your own .nam captures here
    foreach ($f in "tubforge_engine.py", "find_riff.py", "articulation.py", "tf_metrics.py", "tone_level.py", "trust_mask.py") {
        Copy-Item (Join-Path $root "Tools\$f") (Join-Path $dest "Tools")
    }
    Copy-Item (Join-Path $root "Models\bank_config.json") (Join-Path $dest "Models")
    Copy-Item (Join-Path $root "Presets") $dest -Recurse          # stock presets
    Copy-Item (Join-Path $root "installer\requirements.txt"), (Join-Path $root "installer\engine-setup.ps1"), (Join-Path $root "installer\uninstall.ps1") $dest
}

# ---- portable
$port = Join-Path $dist "TubeForge-$Version-Portable"
New-Item -ItemType Directory -Force $port | Out-Null
Copy-Item $vst3, $gate $port -Recurse
Copy-Engine (Join-Path $port "TubeForge Engine")
Remove-Item (Join-Path $port "TubeForge Engine\uninstall.ps1")
Copy-Item (Join-Path $root "installer\Set up the engine.cmd") $port
Copy-Item (Join-Path $root "installer\README-portable.txt") (Join-Path $port "README.txt")
Compress-Archive -Path $port -DestinationPath (Join-Path $dist "TubeForge-$Version-Portable.zip") -CompressionLevel Optimal

# ---- setup
$stage = Join-Path $dist "setup-stage"
$pay   = Join-Path $stage "payload"
New-Item -ItemType Directory -Force $pay | Out-Null
Copy-Item $vst3, $gate $pay -Recurse
Copy-Engine (Join-Path $pay "TubeForge Engine")
Compress-Archive -Path (Join-Path $pay "*") -DestinationPath (Join-Path $stage "payload.zip") -CompressionLevel Optimal
Copy-Item (Join-Path $root "installer\install.ps1") $stage
$exe = Join-Path $dist "TubeForge-$Version-Setup.exe"
$sed = @"
[Version]
Class=IEXPRESS
SEDVersion=3
[Options]
PackagePurpose=InstallApp
ShowInstallProgramWindow=1
HideExtractAnimation=1
UseLongFileName=1
InsideCompressed=0
CAB_FixedSize=0
CAB_ResvCodeSigning=0
RebootMode=N
InstallPrompt=
DisplayLicense=
FinishMessage=
TargetName=$exe
FriendlyName=TubeForge $Version Setup
AppLaunched=powershell.exe -NoProfile -ExecutionPolicy Bypass -File install.ps1
PostInstallCmd=<None>
AdminQuietInstCmd=
UserQuietInstCmd=
SourceFiles=SourceFiles
[Strings]
FILE0="install.ps1"
FILE1="payload.zip"
[SourceFiles]
SourceFiles0=$stage\
[SourceFiles0]
%FILE0%=
%FILE1%=
"@
$sedFile = Join-Path $stage "setup.sed"
Set-Content -Path $sedFile -Value $sed -Encoding ASCII
& "$env:WINDIR\System32\iexpress.exe" /N /Q $sedFile | Out-Null
$t0 = Get-Date
while (-not (Test-Path $exe) -and ((Get-Date) - $t0).TotalSeconds -lt 120) { Start-Sleep -Milliseconds 500 }
if (-not (Test-Path $exe)) { throw "IExpress did not produce $exe" }
Remove-Item -Recurse -Force $stage, $port

Get-ChildItem $dist | ForEach-Object { "{0}  {1:N1} MB  sha256 {2}" -f $_.Name, ($_.Length / 1MB), (Get-FileHash $_.FullName).Hash.ToLower() }
