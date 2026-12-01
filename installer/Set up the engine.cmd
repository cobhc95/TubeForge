@echo off
rem TubeForge portable: downloads Python, the engine packages and the models into the "TubeForge Engine" folder next to this file.
rem Run once (needs internet, about 2.5 GB). Afterwards the folder works offline and can be moved as a whole.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0TubeForge Engine\engine-setup.ps1" -EngineDir "%~dp0TubeForge Engine"
pause
