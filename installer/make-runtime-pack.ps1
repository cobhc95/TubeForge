# Builds the engine runtime pack: dist-runtime\TubeForge-Runtime-<n>.zip
#   python\            Python 3.12 (python-build-standalone) with every package in requirements.txt installed
#   Models\separator\  the BS-RoFormer guitar separation model (with the files audio-separator reads, so it never downloads)
#   runtime.json       which runtime this is
# The setup installs it offline. It changes only when Python, the packages or the separation model change:
# then raise the number in runtime-version.txt, run this again and upload the new pack once.
# Downloads happen here, on the build machine only (Python, and packages pip has not cached yet).
# usage: powershell -ExecutionPolicy Bypass -File installer\make-runtime-pack.ps1 [-SeparatorDir C:\tmp\audio-separator-models]
param([string]$SeparatorDir = "C:\tmp\audio-separator-models")
$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"

$PythonUrl    = "https://github.com/astral-sh/python-build-standalone/releases/download/20261026/cpython-3.12.16%2B20261026-x86_64-pc-windows-msvc-install_only.tar.gz"
$PythonSha256 = "590dfcbe3a34c07301e6332e13e2188b98655cd072b08afa45a7998dc4c22bc5"
$SevenZip     = "C:\Program Files\7-Zip\7z.exe"

$root    = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$runtime = (Get-Content (Join-Path $root "installer\runtime-version.txt") -Raw).Trim()
$work    = Join-Path $root "build-runtime"
$stage   = Join-Path $work "stage"
$out     = Join-Path $root "dist-runtime"
$pack    = Join-Path $out "TubeForge-Runtime-$runtime.zip"
function Step($text) { Write-Host ""; Write-Host "== $text" -ForegroundColor Cyan }

foreach ($f in "BS-Roformer-SW.ckpt", "BS-Roformer-SW.yaml", "download_checks.json") {
    if (-not (Test-Path (Join-Path $SeparatorDir $f))) { throw "Separation model file missing: $SeparatorDir\$f" }
}
if (-not (Test-Path $SevenZip)) { throw "7-Zip not found: $SevenZip" }

Remove-Item -Recurse -Force $stage -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $stage, $out | Out-Null

# 1. Python (kept in build-runtime as a download cache)
$tgz = Join-Path $work "python-3.12.16.tar.gz"
if (-not (Test-Path $tgz) -or (Get-FileHash $tgz -Algorithm SHA256).Hash.ToLower() -ne $PythonSha256) {
    Step "Downloading Python 3.12 (47 MB)"
    Invoke-WebRequest -Uri $PythonUrl -OutFile $tgz -UseBasicParsing
    $got = (Get-FileHash $tgz -Algorithm SHA256).Hash.ToLower()
    if ($got -ne $PythonSha256) { throw "Python download is not the expected file (SHA-256 $got)." }
}
tar -xzf $tgz -C $stage
$py = Join-Path $stage "python\python.exe"
if (-not (Test-Path $py)) { throw "Python did not unpack into $stage\python" }

# 2. Packages
Step "Installing the engine's Python packages"
# --no-deps: requirements.txt pins every package the engine needs, and only those.  Left to itself pip would also pull
# in diffq-fixed, which audio-separator lists for its Demucs models only (TubeForge uses BS-RoFormer) and which is
# CC BY-NC 4.0, a non-commercial licence that cannot ship in an AGPL-3.0 release.
& $py -m pip install --disable-pip-version-check --no-warn-script-location --no-deps -r (Join-Path $root "installer\requirements.txt")
if ($LASTEXITCODE -ne 0) { throw "Installing the Python packages failed (pip exit code $LASTEXITCODE)." }
& $py -c "import importlib.util, sys; sys.exit(1 if importlib.util.find_spec('diffq') else 0)"
if ($LASTEXITCODE -ne 0) { throw "diffq is installed (CC BY-NC 4.0, must not ship)." }
Get-ChildItem (Join-Path $stage "python") -Recurse -Directory -Filter "__pycache__" | Remove-Item -Recurse -Force

# 3. Separation model
$sep = Join-Path $stage "Models\separator"
New-Item -ItemType Directory -Force $sep | Out-Null
foreach ($f in "BS-Roformer-SW.ckpt", "BS-Roformer-SW.yaml", "download_checks.json") { Copy-Item (Join-Path $SeparatorDir $f) $sep }

@{ runtime = [int]$runtime; python = "3.12.16"; made = (Get-Date -Format "yyyy-MM-dd") } | ConvertTo-Json | Set-Content (Join-Path $stage "runtime.json") -Encoding ASCII

# 4. Check with the network blocked: the engine imports and the separation model loads
Step "Checking the runtime offline"
$env:HTTP_PROXY = "http://127.0.0.1:9"; $env:HTTPS_PROXY = "http://127.0.0.1:9"; $env:NO_PROXY = ""
$tmp = Join-Path $work "check"; Remove-Item -Recurse -Force $tmp -ErrorAction SilentlyContinue; New-Item -ItemType Directory $tmp | Out-Null
& $py -c "import sys; sys.path.insert(0, r'$root\Tools'); import tubforge_engine, torch; from audio_separator.separator import Separator; s = Separator(model_file_dir=r'$sep', output_dir=r'$tmp', log_level=30); s.load_model(model_filename='BS-Roformer-SW.ckpt'); print('runtime OK, torch', torch.__version__)"
$code = $LASTEXITCODE
Remove-Item Env:HTTP_PROXY, Env:HTTPS_PROXY, Env:NO_PROXY -ErrorAction SilentlyContinue
if ($code -ne 0) { throw "The runtime check failed." }
Get-ChildItem (Join-Path $stage "python") -Recurse -Directory -Filter "__pycache__" | Remove-Item -Recurse -Force

# 5. Pack (zip: the setup unpacks it with Windows' own .NET, no extra tools on the user's machine)
Step "Packing $pack"
Remove-Item $pack -ErrorAction SilentlyContinue
Push-Location $stage
& $SevenZip a -tzip -mx=7 -mmt=on $pack ".\*" | Out-Null
Pop-Location
if ($LASTEXITCODE -ne 0 -or -not (Test-Path $pack)) { throw "Packing failed." }
$size = (Get-Item $pack).Length
"{0}  {1:N0} MB  sha256 {2}" -f (Split-Path $pack -Leaf), ($size / 1MB), (Get-FileHash $pack).Hash.ToLower()
if ($size -ge 2GB) { Write-Host "Warning: over 2 GB - GitHub will not take it as one release file." -ForegroundColor Yellow }
