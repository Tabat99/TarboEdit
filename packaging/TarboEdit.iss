; Define the per-user Windows installer, Explorer integration, and image-loader registration.

[Setup]
AppId={{D680BC0F-6F52-4F9B-81BF-879823FD2B75}
AppName=TarboEdit
AppVersion={#TarboVersion}
DefaultDirName={localappdata}\Programs\TarboEdit
DefaultGroupName=TarboEdit
PrivilegesRequired=lowest
ChangesAssociations=yes
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0
OutputDir={#TarboOutput}
OutputBaseFilename=TarboEdit-{#TarboVersion}-Windows-x86_64-Setup
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
SetupIconFile=tarboedit.ico
UninstallDisplayIcon={app}\bin\tarboedit.exe,0

[Files]
Source: "{#TarboSource}\*"; DestDir: "{app}"; Flags: recursesubdirs createallsubdirs ignoreversion

[Icons]
Name: "{group}\TarboEdit"; Filename: "{app}\bin\tarboedit.exe"; WorkingDir: "{app}\bin"; IconFilename: "{app}\bin\tarboedit.exe"; IconIndex: 0

[Registry]
; A private verb on all files leaves extension associations and default apps intact.
Root: HKCU; Subkey: "Software\Classes\*\shell\TarboEdit.Open"; ValueType: string; ValueName: ""; ValueData: "Open with TarboEdit"; Flags: uninsdeletekey
Root: HKCU; Subkey: "Software\Classes\*\shell\TarboEdit.Open"; ValueType: string; ValueName: "Icon"; ValueData: """{app}\bin\tarboedit.exe"",0"
Root: HKCU; Subkey: "Software\Classes\*\shell\TarboEdit.Open\command"; ValueType: string; ValueName: ""; ValueData: """{app}\bin\tarboedit.exe"" -- ""%1"""

[Run]
Filename: "{app}\bin\gdk-pixbuf-query-loaders.exe"; Parameters: "--update-cache"; WorkingDir: "{app}\bin"; StatusMsg: "Registering image loaders..."; Flags: runhidden
Filename: "{app}\bin\tarboedit.exe"; WorkingDir: "{app}\bin"; Description: "Launch TarboEdit"; Flags: nowait postinstall skipifsilent

[UninstallDelete]
Type: files; Name: "{app}\lib\gdk-pixbuf-2.0\2.10.0\loaders.cache"
