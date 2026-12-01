# Removes what TubeForge setup installed for this Windows user.  Your captures (Documents\TubeForge\Presets) are kept.
$vst3   = Join-Path $env:LOCALAPPDATA "Programs\Common\VST3\TubeForge.vst3"
$gate   = Join-Path $env:LOCALAPPDATA "Programs\Common\VST3\TubeForge Gate.vst3"
$engine = Join-Path $env:LOCALAPPDATA "TubeForge Engine"
Write-Host "This removes:"; Write-Host "  $vst3"; Write-Host "  $gate"; Write-Host "  $engine"
if ((Read-Host "Type YES to remove") -ne "YES") { Write-Host "Nothing removed."; exit 0 }
Set-Location $env:TEMP
Remove-Item -Recurse -Force $vst3 -ErrorAction SilentlyContinue
Remove-Item -Recurse -Force $gate -ErrorAction SilentlyContinue
Remove-Item -Recurse -Force $engine -ErrorAction SilentlyContinue
Write-Host "TubeForge removed. Your saved captures were kept."
