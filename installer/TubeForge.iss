; TubeForge setup (Inno Setup 7). Built by installer\build-release.ps1:
;   ISCC.exe /DAppVersion=0.1.11 /DRuntime=1 /DStageDir=<staged files> /DOutputDir=<dist> installer\TubeForge.iss
; Installs for the current Windows user, no admin rights, and fully offline:
;   plugins -> TubeForge.vst3 and TubeForge Gate.vst3 in a folder the user picks; %LOCALAPPDATA%\Programs\Common\VST3 at first
;              (a folder REAPER and most hosts scan); optional
;   program -> TubeForge.exe (plays a guitar through an audio interface without a DAW) in a folder the user picks;
;              %LOCALAPPDATA%\Programs\TubeForge at first, with a Start menu shortcut; optional
;   The plugins and the program are ticked by default; at least one must stay ticked.  The chosen folders are
;   remembered for the next update.
;   engine  -> %LOCALAPPDATA%\TubeForge Engine (the plugin looks for it there): engine scripts, stock amps and presets
;   runtime -> unpacked from TubeForge-Runtime-<n>.zip (a browser's "(1)" copy works too) next to the setup (Python, packages, separation model), only when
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
SetupIconFile=..\Resources\logo\tubeforge.ico
UninstallDisplayIcon={app}\tubeforge.ico
WizardSmallImageFile=..\Resources\logo\wizard-small-55.bmp,..\Resources\logo\wizard-small-110.bmp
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
WelcomeLabel2=This will install [name/ver]: the TubeForge and TubeForge Gate VST3 plugins, the TubeForge program (play without a DAW), the capture engine and the 41 stock amps.%n%nNothing is downloaded. On a first install, keep {#RuntimeZip} in the same folder as this setup.%n%nClose your DAW before continuing.
FinishedLabel=TubeForge is installed.%n%nIn a DAW: rescan plugins if needed and add the VST3 plugin "TubeForge" (and "TubeForge Gate" in front of any other amp).%n%nWithout a DAW: start TubeForge from the Start menu, press AUDIO to choose your audio interface and its guitar input, then flip STANDBY to ON.

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Types]
Name: "full"; Description: "The plugins and the program"
Name: "custom"; Description: "Choose"; Flags: iscustom

[Components]
Name: "engine"; Description: "Capture engine and stock amps (always installed: the plugins and the program use it)"; Types: full custom; Flags: fixed
Name: "vst3"; Description: "VST3 plugins: TubeForge and TubeForge Gate, for a DAW"; Types: full custom
Name: "app"; Description: "TubeForge program: play through your audio interface (ASIO) without a DAW"; Types: full custom

[Tasks]
Name: "desktopicon"; Description: "A desktop shortcut for the TubeForge program"; Components: app

[InstallDelete]
; the stock amps are replaced as a whole; a new runtime replaces the old one
Type: filesandordirs; Name: "{app}\Captures\Amps"
Type: filesandordirs; Name: "{app}\python"; Check: NeedRuntime
Type: filesandordirs; Name: "{app}\Models\separator"; Check: NeedRuntime
Type: files; Name: "{app}\runtime.json"; Check: NeedRuntime

[Files]
Source: "{#StageDir}\TubeForge.vst3\*"; DestDir: "{code:Vst3Dir}\TubeForge.vst3"; Components: vst3; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "{#StageDir}\TubeForge Gate.vst3\*"; DestDir: "{code:Vst3Dir}\TubeForge Gate.vst3"; Components: vst3; Flags: ignoreversion recursesubdirs createallsubdirs
; the bundles' folder icons (Windows shows a folder's icon from its desktop.ini when the folder has the system attribute)
Source: "..\Resources\logo\tubeforge.ico"; DestDir: "{code:Vst3Dir}\TubeForge.vst3"; DestName: "PlugIn.ico"; Components: vst3; Flags: ignoreversion
Source: "vst3-desktop.ini"; DestDir: "{code:Vst3Dir}\TubeForge.vst3"; DestName: "desktop.ini"; Components: vst3; Attribs: hidden system; Flags: ignoreversion
Source: "..\Resources\logo\gate.ico"; DestDir: "{code:Vst3Dir}\TubeForge Gate.vst3"; DestName: "PlugIn.ico"; Components: vst3; Flags: ignoreversion
Source: "vst3-desktop.ini"; DestDir: "{code:Vst3Dir}\TubeForge Gate.vst3"; DestName: "desktop.ini"; Components: vst3; Attribs: hidden system; Flags: ignoreversion
Source: "{#StageDir}\TubeForge.exe"; DestDir: "{code:ProgramDir}"; Components: app; Flags: ignoreversion
Source: "{#StageDir}\TubeForge Engine\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "..\Resources\logo\tubeforge.ico"; DestDir: "{app}"; Flags: ignoreversion
; the runtime pack, read from the setup's own folder and unpacked into the engine folder
Source: "{code:RuntimeZipPath}"; DestDir: "{app}"; Flags: external extractarchive recursesubdirs createallsubdirs ignoreversion; Check: NeedRuntime

[Dirs]
Name: "{app}\Models\User_NAMs"
Name: "{code:Vst3Dir}\TubeForge.vst3"; Attribs: system; Components: vst3
Name: "{code:Vst3Dir}\TubeForge Gate.vst3"; Attribs: system; Components: vst3

[Icons]
Name: "{userprograms}\TubeForge"; Filename: "{code:ProgramDir}\TubeForge.exe"; Comment: "Play your guitar through TubeForge without a DAW"; Components: app
Name: "{userdesktop}\TubeForge"; Filename: "{code:ProgramDir}\TubeForge.exe"; Comment: "Play your guitar through TubeForge without a DAW"; Components: app; Tasks: desktopicon

[Run]
Filename: "{code:ProgramDir}\TubeForge.exe"; Description: "Start the TubeForge program"; Components: app; Flags: postinstall nowait skipifsilent unchecked

[UninstallDelete]
; everything in the engine folder, including what the runtime pack and the engine wrote; your captures in Documents stay
; (the plugins, the program and the shortcuts are removed as installed, wherever their folders were)
Type: filesandordirs; Name: "{app}"

[Code]
var
  RuntimeNeeded: Boolean;
  RuntimeZipFound: String;
  FolderPage: TInputDirWizardPage;

// where the plugins and the program go: a page after the components, each folder only for what is ticked
procedure InitializeWizard();
begin
  FolderPage := CreateInputDirPage(wpSelectComponents, 'Folders', 'Where should the plugins and the program go?',
    'TubeForge''s engine always goes to ' + ExpandConstant('{localappdata}\TubeForge Engine') +
    ', where the plugins and the program find it.', False, '');
  FolderPage.Add('VST3 plugins (TubeForge.vst3 and TubeForge Gate.vst3): a folder your DAW scans');
  FolderPage.Add('TubeForge program (TubeForge.exe)');
  FolderPage.Values[0] := GetPreviousData('Vst3Dir', ExpandConstant('{localappdata}\Programs\Common\VST3'));
  FolderPage.Values[1] := GetPreviousData('ProgramDir', ExpandConstant('{localappdata}\Programs\TubeForge'));
end;

procedure RegisterPreviousData(PreviousDataKey: Integer);
begin
  SetPreviousData(PreviousDataKey, 'Vst3Dir', FolderPage.Values[0]);
  SetPreviousData(PreviousDataKey, 'ProgramDir', FolderPage.Values[1]);
end;

function Vst3Dir(Param: String): String;
begin
  Result := RemoveBackslashUnlessRoot(FolderPage.Values[0]);
end;

function ProgramDir(Param: String): String;
begin
  Result := RemoveBackslashUnlessRoot(FolderPage.Values[1]);
end;

procedure CurPageChanged(CurPageID: Integer);
var
  Plugins, App: Boolean;
begin
  if CurPageID = FolderPage.ID then
  begin
    Plugins := WizardIsComponentSelected('vst3');
    App := WizardIsComponentSelected('app');
    FolderPage.Edits[0].Enabled := Plugins;
    FolderPage.Buttons[0].Enabled := Plugins;
    FolderPage.PromptLabels[0].Enabled := Plugins;
    FolderPage.Edits[1].Enabled := App;
    FolderPage.Buttons[1].Enabled := App;
    FolderPage.PromptLabels[1].Enabled := App;
  end;
end;

function NextButtonClick(CurPageID: Integer): Boolean;
begin
  Result := True;
  if (CurPageID = wpSelectComponents) and not WizardIsComponentSelected('vst3') and not WizardIsComponentSelected('app') then
  begin
    MsgBox('Tick the VST3 plugins, the TubeForge program, or both.', mbError, MB_OK);
    Result := False;
  end;
end;

// the runtime zip next to the setup: TubeForge-Runtime-<n>.zip, or a copy the browser renamed, such as
// "TubeForge-Runtime-<n> (1).zip"; the character after the number must not be a digit, so runtime 1 never takes runtime 10
function FindRuntimeZip(): String;
var
  F: TFindRec;
  Prefix, Rest: String;
begin
  Result := '';
  Prefix := 'TubeForge-Runtime-{#Runtime}';
  if FileExists(ExpandConstant('{src}\{#RuntimeZip}')) then
  begin
    Result := ExpandConstant('{src}\{#RuntimeZip}');
    Exit;
  end;
  if FindFirst(AddBackslash(ExpandConstant('{src}')) + Prefix + '*.zip', F) then
  try
    repeat
      if (F.Attributes and FILE_ATTRIBUTE_DIRECTORY) = 0 then
      begin
        Rest := Copy(F.Name, Length(Prefix) + 1, Length(F.Name));
        if (Length(Rest) > 0) and not ((Rest[1] >= '0') and (Rest[1] <= '9')) then
        begin
          Result := AddBackslash(ExpandConstant('{src}')) + F.Name;
          Exit;
        end;
      end;
    until not FindNext(F);
  finally
    FindClose(F);
  end;
end;

function RuntimeZipPath(Param: String): String;
begin
  Result := RuntimeZipFound;
  if Result = '' then Result := ExpandConstant('{src}\{#RuntimeZip}');
end;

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

// A DAW or the program that has TubeForge open locks its files, and the setup would fail half-way, after it has
// already removed the old engine runtime. A loaded file can still be renamed: move each one aside first, so the new
// one installs next to it (the open DAW keeps the old one until it restarts). If even that fails, stop here,
// before anything is removed.
function MoveAside(F: String): Boolean;
begin
  Result := True;
  if not FileExists(F) then Exit;
  DeleteFile(F + '.old');                                  // a leftover from a previous update, if no longer in use
  if FileExists(F + '.old') then Result := RenameFile(F, F + '.old2')
  else Result := RenameFile(F, F + '.old');
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  V: String;
begin
  Result := '';
  V := Vst3Dir('');
  if not (MoveAside(V + '\TubeForge.vst3\Contents\x86_64-win\TubeForge.vst3') and
          MoveAside(V + '\TubeForge Gate.vst3\Contents\x86_64-win\TubeForge Gate.vst3') and
          MoveAside(ProgramDir('') + '\TubeForge.exe')) then
    Result := 'TubeForge is open in another program (your DAW or the TubeForge program), so its files cannot be replaced.' + #13#10 +
              'Close it and run the setup again. Nothing was changed.';
end;

function InitializeSetup(): Boolean;
begin
  RuntimeNeeded := RuntimeMissing();
  Result := True;
  if RuntimeNeeded then RuntimeZipFound := FindRuntimeZip();
  if RuntimeNeeded and (RuntimeZipFound = '') then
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
