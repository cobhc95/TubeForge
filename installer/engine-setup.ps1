# TubeForge engine setup: puts the engine runtime into the engine folder, fully offline (nothing is downloaded).
#   The runtime pack TubeForge-Runtime-<n>.zip holds Python 3.12 with the engine's packages. The stock amp captures come with the setup itself (the Captures pack).
#   An engine folder that already has runtime <n> keeps it, so an update needs only the new setup.
# usage: powershell -ExecutionPolicy Bypass -File engine-setup.ps1 -EngineDir "<engine folder>" [-RuntimePack "<...\TubeForge-Runtime-n.zip>"]
param([Parameter(Mandatory = $true)][string]$EngineDir, [string]$RuntimePack = "")

$ErrorActionPreference = "Stop"
function Step($text) { Write-Host ""; Write-Host "== $text" -ForegroundColor Cyan }

$EngineDir = (Resolve-Path $EngineDir).Path
if (-not (Test-Path (Join-Path $EngineDir "Tools\tubforge_engine.py"))) { throw "Not a TubeForge engine folder: $EngineDir" }
$need   = (Get-Content (Join-Path $EngineDir "runtime-version.txt") -Raw).Trim()
$py     = Join-Path $EngineDir "python\python.exe"

# 1. The runtime: keep the one installed when it is the right one, otherwise unpack the pack
$have = ""
$info = Join-Path $EngineDir "runtime.json"
if (Test-Path $info) { try { $have = [string](Get-Content $info -Raw | ConvertFrom-Json).runtime } catch { $have = "" } }
$complete = (Test-Path $py)
if ($have -eq $need -and $complete) {
    Step "The engine runtime $need is already installed"
} else {
    if ($RuntimePack -eq "" -or -not (Test-Path $RuntimePack)) {
        throw "The engine runtime is missing. Put TubeForge-Runtime-$need.zip in the same folder as the setup and run the setup again."
    }
    Step "Installing the engine runtime $need (Python, packages) - a few minutes"
    foreach ($d in (Join-Path $EngineDir "python"), $info) { Remove-Item -Recurse -Force $d -ErrorAction SilentlyContinue }
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    [System.IO.Compression.ZipFile]::ExtractToDirectory($RuntimePack, $EngineDir)
    $have = [string](Get-Content $info -Raw | ConvertFrom-Json).runtime
    if ($have -ne $need) { throw "$(Split-Path $RuntimePack -Leaf) is runtime $have; this version of TubeForge needs runtime $need." }
}
New-Item -ItemType Directory -Force (Join-Path $EngineDir "Models\User_NAMs") | Out-Null

# 2. Check, with the network blocked: the engine loads and finds all its stock amps
Step "Checking the engine"
$env:HTTP_PROXY = "http://127.0.0.1:9"; $env:HTTPS_PROXY = "http://127.0.0.1:9"; $env:NO_PROXY = ""
$check = "import sys, os, json; sys.path.insert(0, r'$EngineDir\Tools'); import tubforge_engine as t; d = r'$EngineDir'; n = len(json.load(open(os.path.join(d, 'Captures', 'captures.json')))['amps']); a = [x for x in t.load_v6_amp_bank(d) if x['category'] != 'user']; print(len(a), 'of', n, 'stock amps found'); sys.exit(0 if len(a) == n else 1)"
& $py -c $check
$code = $LASTEXITCODE
Remove-Item Env:HTTP_PROXY, Env:HTTPS_PROXY, Env:NO_PROXY -ErrorAction SilentlyContinue
if ($code -ne 0) { throw "The engine check failed." }

Step "Preparing the TubeForge library in Documents"
$homeFolder = Join-Path ([Environment]::GetFolderPath('MyDocuments')) "TubeForge"
& $py -I (Join-Path $EngineDir 'Tools\library_setup.py') $EngineDir $homeFolder (Join-Path $env:APPDATA 'TubeForge')
if ($LASTEXITCODE -ne 0) { throw "Could not prepare the personal library in $homeFolder." }

Step "TubeForge engine is ready in $EngineDir"
