; Inno Setup script. The CI calls:  iscc /DAppVersion=1.0.5 /DSourceDir=dist\FileServer installer\FileServer.iss
#ifndef AppVersion
  #define AppVersion "1.0.0"
#endif
#ifndef SourceDir
  #define SourceDir "..\dist\FileServer"
#endif

[Setup]
AppId={{6B0D2D0E-4F5E-4B7B-9C55-3F1E7A2C9D11}
AppName=File Server
AppVersion={#AppVersion}
AppPublisher=File Server
DefaultDirName={autopf}\File Server
DefaultGroupName=File Server
UninstallDisplayIcon={app}\FileServer.exe
OutputBaseFilename=FileServer-Setup-{#AppVersion}
OutputDir=..\dist
Compression=lzma2
SolidCompression=yes
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
WizardStyle=modern
DisableProgramGroupPage=yes

[Files]
Source: "{#SourceDir}\*"; DestDir: "{app}"; Flags: recursesubdirs createallsubdirs ignoreversion

[Icons]
Name: "{group}\File Server"; Filename: "{app}\FileServer.exe"
Name: "{autodesktop}\File Server"; Filename: "{app}\FileServer.exe"; Tasks: desktopicon

[Tasks]
Name: "desktopicon"; Description: "Create a desktop shortcut"; Flags: unchecked

[Run]
Filename: "{app}\FileServer.exe"; Description: "Start File Server"; Flags: nowait postinstall skipifsilent

[UninstallRun]
Filename: "{sys}\taskkill.exe"; Parameters: "/F /IM FileServer.exe"; Flags: runhidden skipifdoesntexist; RunOnceId: "KillFileServer"
