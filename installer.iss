; PlayLink - مثبّت إضافة OBS
[Setup]
AppId={{8F3A2C1E-5B7D-4E92-A6C4-1D0F9B7E3A58}
AppName=PlayLink for OBS
AppVersion=1.0.0
AppPublisher=PlayLink
DefaultDirName={code:GetObsDir}
DisableProgramGroupPage=yes
DisableDirPage=no
UsePreviousAppDir=no
PrivilegesRequired=admin
ArchitecturesInstallIn64BitMode=x64
ArchitecturesAllowed=x64
UninstallFilesDir={commonappdata}\PlayLink
OutputDir=.
OutputBaseFilename=PlayLink-Setup
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
CloseApplications=yes

[Messages]
FinishedLabel=PlayLink was installed successfully.%n%nRestart OBS Studio, then open: View > Docks > PlayLink

[Files]
Source: "dist\obs-plugins\64bit\playlink.dll"; DestDir: "{app}\obs-plugins\64bit"; Flags: ignoreversion
Source: "dist\data\obs-plugins\playlink\*"; DestDir: "{app}\data\obs-plugins\playlink"; Flags: ignoreversion recursesubdirs createallsubdirs skipifsourcedoesntexist
Source: "ffmpeg.exe"; DestDir: "{app}\data\obs-plugins\playlink"; Flags: ignoreversion

[Code]
function GetObsDir(Param: String): String;
var
  S: String;
begin
  if RegQueryStringValue(HKLM64, 'SOFTWARE\OBS Studio', '', S) and DirExists(S) then
    Result := S
  else
    Result := ExpandConstant('{commonpf64}\obs-studio');
end;

function ObsFound(Dir: String): Boolean;
begin
  Result := FileExists(AddBackslash(Dir) + 'bin\64bit\obs64.exe');
end;

function ShouldSkipPage(PageID: Integer): Boolean;
begin
  Result := (PageID = wpSelectDir) and ObsFound(WizardDirValue);
end;

function NextButtonClick(CurPageID: Integer): Boolean;
begin
  Result := True;
  if CurPageID = wpSelectDir then
    if not ObsFound(WizardDirValue) then
    begin
      MsgBox('OBS Studio was not found in this folder. Please select the OBS Studio installation folder.', mbError, MB_OK);
      Result := False;
    end;
end;
