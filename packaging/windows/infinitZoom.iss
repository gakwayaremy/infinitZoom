[Setup]
AppId=com.eligapris.infinitzoom
AppName=infinitZoom
AppVersion={#AppVersion}
DefaultDirName={autopf}\infinitZoom
DefaultGroupName=infinitZoom
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
#if AppArch == "arm64"
ArchitecturesAllowed=arm64
ArchitecturesInstallIn64BitMode=arm64
#else
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
#endif
MinVersion=10.0.19041
OutputDir=..\..\dist
OutputBaseFilename=infinitZoom-{#AppVersion}-windows-{#AppArch}-setup
SetupIconFile=..\..\build\windows-{#AppArch}\infinitZoom.ico
UninstallDisplayIcon={app}\infinitZoom.exe
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
CloseApplications=yes

[Files]
Source: "..\..\dist\infinitZoom\*"; DestDir: "{app}"; Flags: recursesubdirs ignoreversion

[Icons]
Name: "{group}\infinitZoom"; Filename: "{app}\infinitZoom.exe"
Name: "{autodesktop}\infinitZoom"; Filename: "{app}\infinitZoom.exe"; Tasks: desktop

[Tasks]
Name: desktop; Description: "Put a shortcut on the desktop"; Flags: unchecked

[Run]
Filename: "{app}\infinitZoom.exe"; Description: "Open infinitZoom"; Flags: nowait postinstall skipifsilent
