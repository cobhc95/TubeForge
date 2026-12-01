# TubeForge setup (run by TubeForge-Setup.exe).  Installs for the current Windows user only, no admin rights needed:
#   plugins -> %LOCALAPPDATA%\Programs\Common\VST3\TubeForge.vst3 and TubeForge Gate.vst3   (a folder REAPER and most hosts scan)
#   engine -> %LOCALAPPDATA%\TubeForge Engine                     (the plugin looks for it there)
$ErrorActionPreference = "Stop"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$vst3Dir   = Join-Path $env:LOCALAPPDATA "Programs\Common\VST3"
$engineDir = Join-Path $env:LOCALAPPDATA "TubeForge Engine"

Write-Host "TubeForge setup" -ForegroundColor Cyan
Write-Host "Plugins: $vst3Dir\TubeForge.vst3 and TubeForge Gate.vst3"
Write-Host "Engine: $engineDir"
Write-Host "The engine needs about 2.5 GB of downloads once. Close your DAW before continuing."
Read-Host "Press Enter to install (or close this window to cancel)" | Out-Null

try {
    $payload = Join-Path $env:TEMP "tubeforge-payload"
    Remove-Item -Recurse -Force $payload -ErrorAction SilentlyContinue
    Expand-Archive -Path (Join-Path $here "payload.zip") -DestinationPath $payload -Force

    New-Item -ItemType Directory -Force $vst3Dir | Out-Null
    foreach ($p in "TubeForge.vst3", "TubeForge Gate.vst3") {
        Remove-Item -Recurse -Force (Join-Path $vst3Dir $p) -ErrorAction SilentlyContinue
        Copy-Item -Path (Join-Path $payload $p) -Destination $vst3Dir -Recurse -Force
    }

    New-Item -ItemType Directory -Force $engineDir | Out-Null
    Copy-Item -Path (Join-Path $payload "TubeForge Engine\*") -Destination $engineDir -Recurse -Force

    & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $engineDir "engine-setup.ps1") -EngineDir $engineDir
    if ($LASTEXITCODE -ne 0) { throw "The engine setup did not finish. Run it again: $engineDir\engine-setup.ps1" }

    Write-Host ""
    Write-Host "Done. Start your DAW and add the VST3 plugin 'TubeForge' (and 'TubeForge Gate' in front of any other amp)." -ForegroundColor Green
    Write-Host "To remove it later, run: $engineDir\uninstall.ps1"
}
catch {
    Write-Host ""
    Write-Host ("Setup failed: " + $_.Exception.Message) -ForegroundColor Red
}
finally {
    Remove-Item -Recurse -Force (Join-Path $env:TEMP "tubeforge-payload") -ErrorAction SilentlyContinue
}
Read-Host "Press Enter to close" | Out-Null
