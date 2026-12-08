; TubeForge setup (Inno Setup 7). Built by installer\build-release.ps1:
;   ISCC.exe /DAppVersion=0.1.11 /DRuntime=1 /DStageDir=<staged files> /DOutputDir=<dist> installer\TubeForge.iss
; Installs for the current Windows user, no admin rights, and fully offline:
;   plugins -> %LOCALAPPDATA%\Programs\Common\VST3\TubeForge.vst3 and TubeForge Gate.vst3 (a folder REAPER and most hosts scan)
;   engine  -> %LOCALAPPDATA%\TubeForge Engine (the plugin looks for it there): engine scripts, stock amps and presets
;   runtime -> unpacked from TubeForge-Runtime-<n>.zip next to the setup (Python, packages, separation model), only when
;              the engine does not have runtime <n> yet, so an update needs only the new setup
#ifndef AppVersion
  #define AppVersion "0.0.0-dev"
#endif
#ifndef Runtime
  #define Runtime "1"
#endif
#ifndef StageDir
  #define StageDir "..\dist\stage"
#endif
#ifndef OutputDir
  #define OutputDir "..\dist"
#endif
#define RuntimeZip "TubeForge-Runtime-" + Runtime + ".zip"

[Setup]
AppId={{8C1E5A72-3F4B-4D6A-9B2E-5D7F1A3C9E64}
AppName=TubeForge
AppVersion={#AppVersion}
AppVerName=TubeForge {#AppVersion}
AppPublisher=TubeForge contributors
AppPublisherURL=https://github.com/cobhc95/TubeForge
AppSupportURL=https://github.com/cobhc95/TubeForge/issues
AppUpdatesURL=https://github.com/cobhc95/TubeForge/releases
VersionInfoVersion={#AppVersion}
VersionInfoProductName=TubeForge
; per user: no admin prompt; the folders are fixed because the plugin looks for the engine there
PrivilegesRequired=lowest
DefaultDirName={localappdata}\TubeForge Engine
DisableDirPage=yes
DisableProgramGroupPage=yes
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
LicenseFile=setup-licence.txt
OutputDir={#OutputDir}
OutputBaseFilename=TubeForge-{#AppVersion}-Setup
Compression=lzma2/ultra64
SolidCompression=yes
WizardStyle=modern
; the runtime pack is a zip: unpacking it needs Inno's full archive support
ArchiveExtraction=full
UninstallDisplayName=TubeForge {#AppVersion}
; REAPER and other hosts keep the plugin files open
CloseApplications=yes

[Messages]
WelcomeLabel2=This will install [name/ver]: the TubeForge and TubeForge Gate VST3 plugins, the capture engine and the 41 stock amps.%n%nNothing is downloaded. On a first install, keep {#RuntimeZip} in the same folder as this setup.%n%nClose your DAW before continuing.
FinishedLabel=TubeForge is installed.%n%nStart your DAW, rescan plugins if needed, and add the VST3 plugin "TubeForge" (and "TubeForge Gate" in front of any other amp).

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[InstallDelete]
; the stock amps are replaced as a whole; a new runtime replaces the old one
Type: filesandordirs; Name: "{app}\Captures\Amps"
Type: filesandordirs; Name: "{app}\python"; Check: NeedRuntime
Type: filesandordirs; Name: "{app}\Models\separator"; Check: NeedRuntime
Type: files; Name: "{app}\runtime.json"; Check: NeedRuntime

[Files]
Source: "{#StageDir}\TubeForge.vst3\*"; DestDir: "{localappdata}\Programs\Common\VST3\TubeForge.vst3"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "{#StageDir}\TubeForge Gate.vst3\*"; DestDir: "{localappdata}\Programs\Common\VST3\TubeForge Gate.vst3"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "{#StageDir}\TubeForge Engine\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs
; the runtime pack, read from the setup's own folder and unpacked into the engine folder
Source: "{src}\{#RuntimeZip}"; DestDir: "{app}"; Flags: external extractarchive recursesubdirs createallsubdirs ignoreversion; Check: NeedRuntime

[Dirs]
Name: "{app}\Models\User_NAMs"

[UninstallDelete]
; everything in the engine folder, including what the runtime pack and the engine wrote; your captures in Documents stay
Type: filesandordirs; Name: "{app}"
Type: filesandordirs; Name: "{localappdata}\Programs\Common\VST3\TubeForge.vst3"
Type: filesandordirs; Name: "{localappdata}\Programs\Common\VST3\TubeForge Gate.vst3"

[Code]
var
  RuntimeNeeded: Boolean;

function EngineDir(): String;
begin
  Result := ExpandConstant('{localappdata}\TubeForge Engine');
end;

// true when the engine folder does not have runtime {#Runtime} yet (runtime.json says {"runtime": n, ...})
function RuntimeMissing(): Boolean;
var
  Info: AnsiString;
  Text: String;
begin
  Result := True;
  if not FileExists(EngineDir() + '\python\python.exe') then Exit;
  if not FileExists(EngineDir() + '\Models\separator\BS-Roformer-SW.ckpt') then Exit;
  if not LoadStringFromFile(EngineDir() + '\runtime.json', Info) then Exit;
  Text := String(Info);
  StringChangeEx(Text, ' ', '', True);
  Result := Pos('"runtime":{#Runtime}', Text) = 0;
end;

function NeedRuntime(): Boolean;
begin
  Result := RuntimeNeeded;
end;

function InitializeSetup(): Boolean;
begin
  RuntimeNeeded := RuntimeMissing();
  Result := True;
  if RuntimeNeeded and not FileExists(ExpandConstant('{src}\{#RuntimeZip}')) then
  begin
    MsgBox('TubeForge needs the engine runtime, {#RuntimeZip}.' + #13#10 + #13#10 +
           'Download it from the release "TubeForge runtime {#Runtime}" on TubeForge''s GitHub page' + #13#10 +
           '(github.com/cobhc95/TubeForge/releases/tag/runtime-{#Runtime}) and put it in the same folder as this setup:' + #13#10 +
           ExpandConstant('{src}') + #13#10 + #13#10 + 'Then run the setup again. Nothing is downloaded by the setup itself.',
           mbError, MB_OK);
    Result := False;
  end;
end;

// the last step: the engine loads and finds all its stock amps, with the network blocked
procedure CurStepChanged(CurStep: TSetupStep);
var
  Code: Integer;
begin
  if CurStep = ssPostInstall then
  begin
    WizardForm.StatusLabel.Caption := 'Checking the engine...';
    if not Exec(ExpandConstant('{sys}\WindowsPowerShell\v1.0\powershell.exe'),
                '-NoProfile -ExecutionPolicy Bypass -File "' + EngineDir() + '\engine-setup.ps1" -EngineDir "' + EngineDir() + '"',
                EngineDir(), SW_HIDE, ewWaitUntilTerminated, Code) or (Code <> 0) then
      MsgBox('TubeForge is installed, but the engine check did not pass, so captures may not work.' + #13#10 +
             'Run the setup again; if it keeps failing, please report it at github.com/cobhc95/TubeForge/issues.',
             mbError, MB_OK);
  end;
end;
