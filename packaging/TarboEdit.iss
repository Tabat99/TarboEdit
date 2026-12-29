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
; The manifest is extracted for comparison before replacing its installed copy.
Source: "{#TarboSource}\runtime-dlls.txt"; Flags: dontcopy noencryption
Source: "{#TarboSource}\*"; DestDir: "{app}"; Excludes: "runtime-dlls.txt"; Flags: recursesubdirs createallsubdirs ignoreversion
Source: "{#TarboSource}\runtime-dlls.txt"; DestDir: "{app}"; Flags: ignoreversion; BeforeInstall: RemoveObsoleteRuntime

[Icons]
Name: "{group}\TarboEdit"; Filename: "{app}\bin\tarboedit.exe"; WorkingDir: "{app}\bin"; IconFilename: "{app}\bin\tarboedit.exe"; IconIndex: 0

[Registry]
; A private verb on all files leaves extension associations and default apps intact.
Root: HKCU; Subkey: "Software\Classes\*\shell\TarboEdit.Open"; ValueType: string; ValueName: ""; ValueData: "Open with TarboEdit"; Flags: uninsdeletekey
Root: HKCU; Subkey: "Software\Classes\*\shell\TarboEdit.Open"; ValueType: string; ValueName: "Icon"; ValueData: """{app}\bin\tarboedit.exe"",0"
Root: HKCU; Subkey: "Software\Classes\*\shell\TarboEdit.Open\command"; ValueType: string; ValueName: ""; ValueData: """{app}\bin\tarboedit.exe"" -- ""%1"""

[Run]
Filename: "{app}\bin\gdk-pixbuf-query-loaders.exe"; Parameters: "{code:RuntimeLoaderParameters}"; WorkingDir: "{app}\bin"; StatusMsg: "Registering image loaders..."; Flags: runhidden
Filename: "{app}\bin\tarboedit.exe"; WorkingDir: "{app}\bin"; Description: "Launch TarboEdit"; Flags: nowait postinstall skipifsilent

[UninstallDelete]
Type: files; Name: "{app}\lib\gdk-pixbuf-2.0\2.10.0\loaders.cache"


[Code]
const
  RuntimeManifest = 'runtime-dlls.txt';
  LoaderPrefix = 'lib\gdk-pixbuf-2.0\2.10.0\loaders\';
  InvalidAttributes = $FFFFFFFF;
  ReparsePoint = $400;
  DirectoryAttribute = $10;

function RuntimeAttributes(Path: String): Cardinal;
  external 'GetFileAttributesW@kernel32.dll stdcall';

{ Only direct DLLs in two runtime directories can be removed. Never accept
  directory traversal, wildcards, streams, drive names, or arbitrary files. }
function IsRuntimeDLL(Path: String): Boolean;
var
  Name: String;
  I: Integer;
  C: Char;
begin
  Result := False;
  if CompareText(Copy(Path, 1, 4), 'bin\') = 0 then
    Name := Copy(Path, 5, Length(Path))
  else if CompareText(Copy(Path, 1, Length(LoaderPrefix)), LoaderPrefix) = 0 then
    Name := Copy(Path, Length(LoaderPrefix) + 1, Length(Path))
  else
    Exit;
  if (Length(Name) <= 4) or (Length(Name) > 255) then Exit;
  if (CompareText(Copy(Name, Length(Name) - 3, 4), '.dll') <> 0) or
     (Name[1] = '.') then Exit;
  for I := 1 to Length(Name) do begin
    C := Name[I];
    if not (((C >= 'a') and (C <= 'z')) or ((C >= 'A') and (C <= 'Z')) or
      ((C >= '0') and (C <= '9')) or (C = '_') or (C = '-') or
      (C = '+') or (C = '.')) then Exit;
  end;
  Result := True;
end;

function ManifestContains(const Entries: TArrayOfString; Path: String): Boolean;
var
  I: Integer;
begin
  Result := True;
  for I := 0 to GetArrayLength(Entries) - 1 do
    if CompareText(Entries[I], Path) = 0 then Exit;
  Result := False;
end;

{ Refuse to traverse junctions or symbolic links within the install tree. }
function PlainRuntimePath(Base, Relative: String): Boolean;
var
  I: Integer;
  Attributes: Cardinal;
begin
  Result := False;
  Attributes := RuntimeAttributes(Base);
  if (Attributes = InvalidAttributes) or ((Attributes and ReparsePoint) <> 0) then Exit;
  for I := 1 to Length(Relative) do
    if Relative[I] = '\' then begin
      Attributes := RuntimeAttributes(Base + '\' + Copy(Relative, 1, I - 1));
      if (Attributes = InvalidAttributes) or ((Attributes and ReparsePoint) <> 0) or
        ((Attributes and DirectoryAttribute) = 0) then Exit;
    end;
  Attributes := RuntimeAttributes(Base + '\' + Relative);
  Result := (Attributes <> InvalidAttributes) and
    ((Attributes and (ReparsePoint or DirectoryAttribute)) = 0);
end;

procedure RemoveObsoleteRuntime;
var
  OldEntries, NewEntries: TArrayOfString;
  Base, Path: String;
  I: Integer;
begin
  Base := ExpandConstant('{app}');
  if not FileExists(Base + '\' + RuntimeManifest) then begin
    Log('No previous runtime manifest; leaving untracked files alone.');
    Exit;
  end;
  ExtractTemporaryFile(RuntimeManifest);
  if not LoadStringsFromFile(ExpandConstant('{tmp}\') + RuntimeManifest, NewEntries) then
    RaiseException('Could not read the new runtime manifest.');
  if not LoadStringsFromFile(Base + '\' + RuntimeManifest, OldEntries) then
    RaiseException('Could not read the previous runtime manifest.');
  if GetArrayLength(NewEntries) = 0 then
    RaiseException('The new runtime manifest is empty.');
  for I := 0 to GetArrayLength(NewEntries) - 1 do
    if not IsRuntimeDLL(NewEntries[I]) then
      RaiseException('Invalid entry in the new runtime manifest.');
  for I := 0 to GetArrayLength(OldEntries) - 1 do begin
    if not IsRuntimeDLL(OldEntries[I]) then
      RaiseException('Invalid entry in the previous runtime manifest.');
  end;
  for I := 0 to GetArrayLength(OldEntries) - 1 do begin
    if not ManifestContains(NewEntries, OldEntries[I]) then begin
      Path := Base + '\' + OldEntries[I];
      if FileExists(Path) then begin
        if not PlainRuntimePath(Base, OldEntries[I]) then
          RaiseException('Unsafe obsolete runtime path: ' + Path);
        if not DeleteFile(Path) then
          RaiseException('Could not remove obsolete runtime DLL. Close TarboEdit and retry: ' + Path);
        Log('Removed obsolete runtime DLL: ' + Path);
      end;
    end;
  end;
end;


{ Register only loaders shipped in this build, not leftovers from a legacy
  installation which had no manifest, or unrelated files in the loader folder. }
function RuntimeLoaderParameters(Param: String): String;
var
  Entries: TArrayOfString;
  Base, Entry: String;
  I, Count: Integer;
begin
  Base := ExpandConstant('{app}');
  if not LoadStringsFromFile(Base + '\' + RuntimeManifest, Entries) then
    RaiseException('Could not read the installed runtime manifest.');
  Result := '--update-cache';
  Count := 0;
  for I := 0 to GetArrayLength(Entries) - 1 do begin
    Entry := Entries[I];
    if not IsRuntimeDLL(Entry) then
      RaiseException('Invalid entry in the installed runtime manifest.');
    if CompareText(Copy(Entry, 1, Length(LoaderPrefix)), LoaderPrefix) = 0 then begin
      if not PlainRuntimePath(Base, Entry) then
        RaiseException('Missing or unsafe image loader: ' + Entry);
      Result := Result + ' "' + Base + '\' + Entry + '"';
      Count := Count + 1;
    end;
  end;
  if Count = 0 then RaiseException('No image loaders in the runtime manifest.');
end;
