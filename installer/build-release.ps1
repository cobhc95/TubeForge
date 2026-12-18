# Builds the setup from a release build of the plugin:
#   dist\TubeForge-<ver>-Setup.exe     (Inno Setup wizard: plugins, the program, engine scripts, stock amps and presets; installs offline)
#   dist\TubeForge-Captures-<ver>.zip  (the Captures pack on its own)
# On a first install the setup also needs dist-runtime\TubeForge-Runtime-<n>.zip (Python and packages,
# made by make-runtime-pack.ps1) in the same folder: upload that once, and again only when its number changes.
# Needs Inno Setup 7 (ISCC.exe). First:
#   cmake -S . -B build-release -DTUBFORGE_RELEASE=ON ; cmake --build build-release --config Release --target TubForge_VST3 TubeForgeGate_VST3 TubForge_Standalone
# The version is the one in CMakeLists.txt (project VERSION), so the setup, the plugin and the tag always agree.
# Also run by GitHub Actions (.github/workflows/release.yml) on every pushed version tag.
param([string]$Version = "", [switch]$Preview)
$ErrorActionPreference = "Stop"
$root  = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
if (-not $Version) {
    $m = Select-String -Path (Join-Path $root "CMakeLists.txt") -Pattern 'project\(\S+\s+VERSION\s+([0-9.]+)' | Select-Object -First 1
    if (-not $m) { throw "No project VERSION in CMakeLists.txt" }
    $Version = $m.Matches[0].Groups[1].Value
}
$vst3  = Join-Path $root "build-release\TubForge_artefacts\Release\VST3\TubeForge.vst3"
$gate  = Join-Path $root "build-release\TubeForgeGate_artefacts\Release\VST3\TubeForge Gate.vst3"
$app   = Join-Path $root "build-release\TubForge_artefacts\Release\Standalone\TubeForge.exe"
$dist  = Join-Path $root "dist"
if (-not (Test-Path (Join-Path $root "Captures\Amps\*.nam"))) { throw "Captures\Amps has no amps: the setup would install none" }
foreach ($p in $vst3, $gate, $app) { if (-not (Test-Path $p)) { throw "Release build not found: $p (build it first, see the top of this script)" } }
foreach ($binary in $app, "$vst3\Contents\x86_64-win\TubeForge.vst3", "$gate\Contents\x86_64-win\TubeForge Gate.vst3") {
    $actual = (Get-Item -LiteralPath $binary).VersionInfo.ProductVersion
    if ($actual -ne $Version) { throw "Expected $Version in $binary, found '$actual'. Rebuild before packaging." }
}

$iscc = @($env:ISCC, "$env:LOCALAPPDATA\Programs\Inno Setup 7\ISCC.exe", "$env:ProgramFiles\Inno Setup 7\ISCC.exe", "${env:ProgramFiles(x86)}\Inno Setup 7\ISCC.exe") |
        Where-Object { $_ -and (Test-Path $_) } | Select-Object -First 1
if (-not $iscc) { throw "Inno Setup 7 (ISCC.exe) not found" }

if ($Preview) {
    $dist = Join-Path $root "build-release\Preview\Setup"
    if (Test-Path (Join-Path $dist "stage")) { throw "Preview staging folder already exists." }
} else {
    Remove-Item -Recurse -Force $dist -ErrorAction SilentlyContinue
}
New-Item -ItemType Directory -Force $dist | Out-Null

# ---- what the setup installs (Python and packages are in the runtime pack)
$stage  = Join-Path $dist "stage"
$engine = Join-Path $stage "TubeForge Engine"
New-Item -ItemType Directory -Force (Join-Path $engine "Tools"), (Join-Path $engine "Models") | Out-Null
Copy-Item $vst3, $gate, $app $stage -Recurse
foreach ($f in "tubforge_engine.py", "find_riff.py", "articulation.py", "tf_metrics.py", "tone_level.py", "trust_mask.py",
                "amp_clean.py", "amp_finetune.py", "fizz_meter.py", "real_cab.py", "rig_bank.py", "library_setup.py", "chord_meter.py") {
    Copy-Item (Join-Path $root "Tools\$f") (Join-Path $engine "Tools")
}
Copy-Item (Join-Path $root "Models\bank_config.json") (Join-Path $engine "Models")
Copy-Item (Join-Path $root "LICENSE") $engine
Copy-Item (Join-Path $root "Captures") $engine -Recurse          # the Captures pack: stock amps, stock presets, credits, licence
Copy-Item (Join-Path $root "installer\runtime-version.txt"), (Join-Path $root "installer\engine-setup.ps1") $engine

# ---- the Captures pack on its own: unzip into the engine folder to update it
Compress-Archive -Path (Join-Path $root "Captures") -DestinationPath (Join-Path $dist "TubeForge-Captures-$Version.zip") -CompressionLevel Optimal -Force

# ---- the setup
$runtime = (Get-Content (Join-Path $root "installer\runtime-version.txt") -Raw).Trim()
& $iscc /Q "/DAppVersion=$Version" "/DRuntime=$runtime" "/DStageDir=$stage" "/DOutputDir=$dist" (Join-Path $root "installer\TubeForge.iss")
if ($LASTEXITCODE -ne 0) { throw "Inno Setup failed (exit code $LASTEXITCODE)" }
Remove-Item -Recurse -Force $stage

$runtimePack = Join-Path $root "dist-runtime\TubeForge-Runtime-$runtime.zip"
if ($Preview) { $runtimePack = Join-Path $dist "TubeForge-Runtime-$runtime.zip" }
if (Test-Path $runtimePack) { Write-Host "Runtime pack for this setup: $runtimePack" }
else { Write-Host "Runtime pack $runtime not built yet: run installer\make-runtime-pack.ps1" -ForegroundColor Yellow }

Get-ChildItem $dist -File | ForEach-Object { "{0}  {1:N1} MB  sha256 {2}" -f $_.Name, ($_.Length / 1MB), (Get-FileHash $_.FullName).Hash.ToLower() }
