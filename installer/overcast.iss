; overcast installer (Inno Setup 6). Build it with tools/make-installer.ps1, which compiles a distribution build first
; and passes AppVersion and the folder with the files to install (Dist, normally build\Installer).
;
; Installs for the current user only (no admin prompt) to %LOCALAPPDATA%\Programs\overcast, adds a Start menu entry
; (and, if chosen, a desktop shortcut and "start with Windows"), and registers an uninstaller under Settings > Apps.
; The weather sound recordings are never included: their licence forbids redistributing them (see sounds\README.txt).

#ifndef AppVersion
  #define AppVersion "0.0.0"
#endif
#ifndef Dist
  #define Dist "..\build\Installer"
#endif

[Setup]
AppId={{985820F2-EDD6-43AE-BB47-FA507D6189D6}
AppName=overcast
AppVersion={#AppVersion}
AppVerName=overcast {#AppVersion}
AppPublisher=nomfpv
AppPublisherURL=https://github.com/nomfpv/overcast
AppSupportURL=https://github.com/nomfpv/overcast/issues
AppUpdatesURL=https://github.com/nomfpv/overcast/releases
VersionInfoVersion={#AppVersion}
DefaultDirName={localappdata}\Programs\overcast
DisableProgramGroupPage=yes
DisableDirPage=auto
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.19041
LicenseFile=..\LICENSE
SetupIconFile=..\res\overcast.ico
UninstallDisplayIcon={app}\overcast.exe
UninstallDisplayName=overcast
WizardStyle=modern
WizardSmallImageFile=wizard_small_64.bmp,wizard_small_128.bmp
WizardImageAlphaFormat=defined
Compression=lzma2/max
SolidCompression=yes
CloseApplications=force
RestartApplications=no
OutputDir=..\build\package
OutputBaseFilename=overcast-{#AppVersion}-setup

[Tasks]
Name: "desktopicon"; Description: "Create a desktop shortcut"; Flags: unchecked
Name: "autostart"; Description: "Start overcast when I sign in to Windows"; Flags: unchecked

[Files]
Source: "{#Dist}\overcast.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#Dist}\shaders\*"; DestDir: "{app}\shaders"; Flags: ignoreversion recursesubdirs
Source: "{#Dist}\fonts\*"; DestDir: "{app}\fonts"; Flags: ignoreversion recursesubdirs
Source: "..\sounds\README.txt"; DestDir: "{app}\sounds"; Flags: ignoreversion
Source: "..\LICENSE"; DestDir: "{app}"; DestName: "LICENSE.txt"; Flags: ignoreversion

[Icons]
; the same AppUserModelID the app gives itself, so a pinned Start or taskbar entry and the running app are one
Name: "{autoprograms}\overcast"; Filename: "{app}\overcast.exe"; WorkingDir: "{app}"; Comment: "Weather on your desktop, with the lyrics of the song you are playing"; AppUserModelID: "nomfpv.overcast"
Name: "{autodesktop}\overcast"; Filename: "{app}\overcast.exe"; WorkingDir: "{app}"; AppUserModelID: "nomfpv.overcast"; Tasks: desktopicon

[Registry]
; the same entry as the app's own "start with Windows" switch
Root: HKCU; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; ValueType: string; ValueName: "overcast"; ValueData: """{app}\overcast.exe"""; Tasks: autostart

[Run]
Filename: "{app}\overcast.exe"; Description: "Start overcast now"; Flags: nowait postinstall skipifsilent

[UninstallRun]
; stop only the copy installed here gracefully first (so the tray icon clears), then force-stop if still alive
Filename: "{sys}\WindowsPowerShell\v1.0\powershell.exe"; Parameters: "-NoProfile -NonInteractive -Command ""$p = Get-Process overcast -ErrorAction SilentlyContinue | Where-Object {{ $_.Path -eq '{app}\overcast.exe' }}; if ($p) {{ $p | ForEach-Object {{ $_.CloseMainWindow() | Out-Null }}; Start-Sleep -Milliseconds 900; $p | Where-Object {{ !$_.HasExited }} | Stop-Process -Force }}"""; Flags: runhidden; RunOnceId: "StopOvercast"

[Code]
// On uninstall: always take the "start with Windows" entry away (it may have been switched on in the app), and offer
// to remove the settings, lyrics cache and logs in %APPDATA%\overcast (kept by default, for a later reinstall).
procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usUninstall then
    RegDeleteValue(HKEY_CURRENT_USER, 'Software\Microsoft\Windows\CurrentVersion\Run', 'overcast');
  if (CurUninstallStep = usPostUninstall) and DirExists(ExpandConstant('{userappdata}\overcast')) then
    if SuppressibleMsgBox('Also remove your overcast settings, saved presets and lyrics cache?', mbConfirmation, MB_YESNO or MB_DEFBUTTON2, IDNO) = IDYES then
      DelTree(ExpandConstant('{userappdata}\overcast'), True, True, True);
end;
