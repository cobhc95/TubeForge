# TubeForge engine setup: puts everything the capture engine needs into one folder.
#   - Python 3.12 (python-build-standalone, checked against its published SHA-256)
#   - the Python packages in requirements.txt (from PyPI)
#   - the community NAM amp models (github.com/pelennor2170/NAM_models, GPL-3.0)
#   - the BS-RoFormer guitar separation model (downloaded by audio-separator)
# Needs an internet connection once (about 2.5 GB). After this, captures run fully offline.
# usage: powershell -ExecutionPolicy Bypass -File engine-setup.ps1 -EngineDir "<folder that holds Tools\ and Models\>"
param([Parameter(Mandatory = $true)][string]$EngineDir)

$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"          # Invoke-WebRequest is many times faster without the progress bar

$PythonUrl    = "https://github.com/astral-sh/python-build-standalone/releases/download/20261026/cpython-3.12.16%2B20261026-x86_64-pc-windows-msvc-install_only.tar.gz"
$PythonSha256 = "590dfcbe3a34c07301e6332e13e2188b98655cd072b08afa45a7998dc4c22bc5"
$NamCommit    = "944ca6718581c60cc5365586d2f378d740e181f3"
$NamUrl       = "https://codeload.github.com/pelennor2170/NAM_models/zip/$NamCommit"

function Step($text) { Write-Host ""; Write-Host "== $text" -ForegroundColor Cyan }

$EngineDir = (Resolve-Path $EngineDir).Path
if (-not (Test-Path (Join-Path $EngineDir "Tools\tubforge_engine.py"))) { throw "Not a TubeForge engine folder: $EngineDir" }
$tmp = Join-Path $env:TEMP ("tubeforge-setup-" + [guid]::NewGuid().ToString("N").Substring(0, 8))
New-Item -ItemType Directory -Force $tmp | Out-Null

try {
    # 1. Python
    $py = Join-Path $EngineDir "python\python.exe"
    if (-not (Test-Path $py)) {
        Step "Downloading Python 3.12 (47 MB)"
        $tgz = Join-Path $tmp "python.tar.gz"
        Invoke-WebRequest -Uri $PythonUrl -OutFile $tgz -UseBasicParsing
        $got = (Get-FileHash $tgz -Algorithm SHA256).Hash.ToLower()
        if ($got -ne $PythonSha256) { throw "Python download is not the expected file (SHA-256 $got)." }
        tar -xzf $tgz -C $EngineDir                     # gives <EngineDir>\python\
        if (-not (Test-Path $py)) { throw "Python did not unpack into $EngineDir\python" }
    } else { Step "Python is already there" }

    # 2. Python packages
    Step "Installing the engine's Python packages (about 1.5 GB, several minutes)"
    & $py -m pip install --disable-pip-version-check --no-warn-script-location -r (Join-Path $EngineDir "requirements.txt")
    if ($LASTEXITCODE -ne 0) { throw "Installing the Python packages failed (pip exit code $LASTEXITCODE)." }

    # 3. Amp models
    $namDir = Join-Path $EngineDir "Models\NAM_models"
    if (-not (Test-Path (Join-Path $namDir "COPYING"))) {
        Step "Downloading the community NAM amp models (37 MB, GPL-3.0)"
        $zip = Join-Path $tmp "nam.zip"
        Invoke-WebRequest -Uri $NamUrl -OutFile $zip -UseBasicParsing
        Expand-Archive -Path $zip -DestinationPath $tmp -Force
        New-Item -ItemType Directory -Force $namDir | Out-Null
        Copy-Item -Path (Join-Path $tmp "NAM_models-$NamCommit\*") -Destination $namDir -Recurse -Force
    } else { Step "Amp models are already there" }
    New-Item -ItemType Directory -Force (Join-Path $EngineDir "Models\User_NAMs") | Out-Null

    # 4. Guitar separation model
    $sepDir = Join-Path $EngineDir "Models\separator"
    New-Item -ItemType Directory -Force $sepDir | Out-Null
    if (-not (Test-Path (Join-Path $sepDir "BS-Roformer-SW.ckpt"))) {
        Step "Downloading the BS-RoFormer guitar separation model (700 MB)"
        $code = "from audio_separator.separator import Separator; s = Separator(model_file_dir=r'$sepDir', output_dir=r'$tmp'); s.load_model(model_filename='BS-Roformer-SW.ckpt')"
        & $py -c $code
        if ($LASTEXITCODE -ne 0 -or -not (Test-Path (Join-Path $sepDir "BS-Roformer-SW.ckpt"))) { throw "Downloading the separation model failed." }
    } else { Step "Separation model is already there" }

    # 5. Check: the engine loads and finds all its amps
    Step "Checking the engine"
    $check = "import sys, os; sys.path.insert(0, r'$EngineDir\Tools'); import tubforge_engine as t; a = t.load_v6_amp_bank(r'$EngineDir'); missing = [x['name'] for x in a if not os.path.exists(x['path'])]; print(len(a) - len(missing), 'of', len(a), 'amps found'); sys.exit(1 if missing else 0)"
    & $py -c $check
    if ($LASTEXITCODE -ne 0) { throw "The engine check failed." }

    Step "TubeForge engine is ready in $EngineDir"
}
finally {
    Remove-Item -Recurse -Force $tmp -ErrorAction SilentlyContinue
}
