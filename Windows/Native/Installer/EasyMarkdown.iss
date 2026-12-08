#define ApplicationId "{BC5BEA6D-A7B1-4E78-A502-623549D0B0F6}"

[Setup]
AppId={{#ApplicationId}
AppName=EasyMarkdown
AppVersion={#ReleaseVersion}
AppPublisher=EasyMarkdown
AppPublisherURL=https://github.com/OldSixYao/EasyMarkdown
VersionInfoVersion={#ReleaseBuild}
VersionInfoProductName=EasyMarkdown
VersionInfoProductTextVersion={#ReleaseVersion}
VersionInfoDescription=EasyMarkdown Setup
DefaultDirName={localappdata}\Programs\EasyMarkdown
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.19045
SetupIconFile=..\resources\AppIcon.ico
UninstallDisplayIcon={app}\bin\EasyMarkdown.exe
WizardStyle=modern
Compression=lzma2
SolidCompression=yes
CloseApplications=yes
RestartApplications=no

[Languages]
Name: english; MessagesFile: "compiler:Default.isl"
Name: chinesesimplified; MessagesFile: "Languages\ChineseSimplified.isl"
Name: chinesetraditional; MessagesFile: "Languages\ChineseTraditional.isl"

[CustomMessages]
english.ConflictingFolder=Select a folder with an empty or existing EasyMarkdown program directory.
chinesesimplified.ConflictingFolder=请选择其他安装位置。当前路径中的程序目录有其他文件，或指向另一个目录。
chinesetraditional.ConflictingFolder=請選擇其他安裝位置。目前路徑中的程式目錄有其他檔案，或指向另一個目錄。
english.UnsafeUninstallFolder=The program directory is not a regular folder. Restore the original folder before uninstalling.
chinesesimplified.UnsafeUninstallFolder=程序目录已被替换。请恢复原来的目录后再卸载。
chinesetraditional.UnsafeUninstallFolder=程式目錄已被替換。請還原原本的目錄後再解除安裝。
english.NewerVersion=A newer version of EasyMarkdown is already installed in this folder.
chinesesimplified.NewerVersion=这个位置已经安装了更新版本的 EasyMarkdown。
chinesetraditional.NewerVersion=這個位置已經安裝了更新版本的 EasyMarkdown。
english.UpdateInProgress=Wait for EasyMarkdown to finish updating, then try again.
chinesesimplified.UpdateInProgress=请等待 EasyMarkdown 更新完成，然后重试。
chinesetraditional.UpdateInProgress=請等待 EasyMarkdown 更新完成，然後再試一次。
english.FolderUnavailable=Unable to write to the installation folder. Select another location or check its permissions.
chinesesimplified.FolderUnavailable=无法写入安装目录。请选择其他位置或检查目录权限。
chinesetraditional.FolderUnavailable=無法寫入安裝目錄。請選擇其他位置或檢查目錄權限。
english.AssociationRefreshFailed=Could not refresh the existing EasyMarkdown file association. You can repair it from File > Default editor.
chinesesimplified.AssociationRefreshFailed=无法更新现有的 EasyMarkdown 打开方式。请在程序的「文件 → 默认编辑器」中修复。
chinesetraditional.AssociationRefreshFailed=無法更新現有的 EasyMarkdown 開啟方式。請在程式的「檔案 → 預設編輯器」中修復。

[Files]
Source: "{#PayloadDir}\*"; DestDir: "{app}\bin"; Flags: ignoreversion

[Icons]
Name: "{userprograms}\EasyMarkdown"; Filename: "{app}\bin\EasyMarkdown.exe"; WorkingDir: "{app}"

[Run]
Filename: "{app}\bin\EasyMarkdown.exe"; WorkingDir: "{app}"; Description: "{cm:LaunchProgram,EasyMarkdown}"; Flags: nowait postinstall skipifsilent

[Code]
const
  DirectoryAttribute = $10;
  ReparsePointAttribute = $400;
  InvalidAttributes = $FFFFFFFF;
  WriteAndDelete = $40010000;
  CreateNew = 1;
  DeleteOnCloseNoReparse = $04200080;
  SharingViolation = 32;
  FileExistsError = 80;
  AlreadyExists = 183;
  HandoffLockName = '.bin.easymarkdown-handoff.lock';
  DirectoryLockName = '.bin.easymarkdown-update.lock';
  UninstallKey = 'Software\Microsoft\Windows\CurrentVersion\Uninstall\{#ApplicationId}_is1';
  AssociationCommandVersion = '0.1.77.78';

var
  HandoffLock: THandle;
  NewInstallRoot: String;

function GetFileAttributes(const Path: String): Cardinal;
  external 'GetFileAttributesW@kernel32.dll stdcall';

function CreateFile(const Path: String; Access, Share: Cardinal; Security: THandle;
  Disposition, Flags: Cardinal; Template: THandle): THandle;
  external 'CreateFileW@kernel32.dll stdcall';

function CloseHandle(Handle: THandle): Boolean;
  external 'CloseHandle@kernel32.dll stdcall';

function PlainDirectory(const Path: String): Boolean;
var
  Attributes: Cardinal;
begin
  Attributes := GetFileAttributes(Path);
  Result := (Attributes <> InvalidAttributes) and
    ((Attributes and (DirectoryAttribute or ReparsePointAttribute)) = DirectoryAttribute);
end;

function PackageDirectory(const Path: String; var Empty: Boolean): Boolean;
var
  Entry: TFindRec;
begin
  Result := False;
  Empty := True;
  if not PlainDirectory(Path) or not FindFirst(Path + '\*', Entry) then Exit;
  try
    repeat
      if (Entry.Name <> '.') and (Entry.Name <> '..') then begin
        Empty := False;
        if ((Entry.Attributes and (DirectoryAttribute or ReparsePointAttribute)) <> 0) or
          (Pos('|' + Lowercase(Entry.Name) + '|', '|{#ReleaseFiles}|') = 0) then Exit;
      end;
    until not FindNext(Entry);
    Result := True;
  finally
    FindClose(Entry);
  end;
end;

function LockInstallation(const Root: String): String;
var
  ErrorCode: Integer;
begin
  Result := CustomMessage('UpdateInProgress');
  if GetFileAttributes(AddBackslash(Root) + DirectoryLockName) <> InvalidAttributes then Exit;
  { The application holds the same exclusive lock while replacing the program directory. }
  HandoffLock := CreateFile(AddBackslash(Root) + HandoffLockName, WriteAndDelete, 0, 0,
    CreateNew, DeleteOnCloseNoReparse, 0);
  if HandoffLock <> THandle(-1) then begin
    Result := '';
    Exit;
  end;
  ErrorCode := DLLGetLastError;
  HandoffLock := 0;
  if (ErrorCode <> SharingViolation) and (ErrorCode <> FileExistsError) and (ErrorCode <> AlreadyExists) and
    (GetFileAttributes(AddBackslash(Root) + HandoffLockName) = InvalidAttributes) then
    Result := CustomMessage('FolderUnavailable');
end;

procedure UnlockInstallation;
begin
  if HandoffLock = 0 then Exit;
  CloseHandle(HandoffLock);
  HandoffLock := 0;
end;

function CheckProgramDirectory(const Root, ProgramDir: String): String;
var
  Empty: Boolean;
  RegisteredRoot: String;
  Installed, Candidate: Int64;
begin
  Result := '';
  if GetFileAttributes(ProgramDir) = InvalidAttributes then Exit;
  if not PackageDirectory(ProgramDir, Empty) then begin
    Result := CustomMessage('ConflictingFolder');
    Exit;
  end;
  if Empty then Exit;
  if not RegQueryStringValue(HKCU64, UninstallKey, 'InstallLocation', RegisteredRoot) or
    (CompareText(RemoveBackslashUnlessRoot(RegisteredRoot), Root) <> 0) then begin
    Result := CustomMessage('ConflictingFolder');
    Exit;
  end;
  if GetPackedVersion(ProgramDir + '\EasyMarkdown.exe', Installed) and
    StrToVersion('{#ReleaseBuild}', Candidate) and (ComparePackedVersion(Installed, Candidate) > 0) then
    Result := CustomMessage('NewerVersion');
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  Root: String;
begin
  Root := RemoveBackslashUnlessRoot(ExpandConstant('{app}'));
  if GetFileAttributes(Root) = InvalidAttributes then begin
    if not ForceDirectories(Root) then begin
      Result := CustomMessage('FolderUnavailable');
      Exit;
    end;
    NewInstallRoot := Root;
  end;
  Result := CustomMessage('ConflictingFolder');
  if not PlainDirectory(Root) then Exit;
  Result := LockInstallation(Root);
  if Result <> '' then Exit;
  Result := CheckProgramDirectory(Root, AddBackslash(Root) + 'bin');
  if Result <> '' then UnlockInstallation;
end;

procedure DeinitializeSetup;
begin
  UnlockInstallation;
  if NewInstallRoot <> '' then RemoveDir(NewInstallRoot);
end;

procedure UpdateFileAssociation(const Argument: String; Installing: Boolean);
var
  ExitCode: Integer;
  ProgramPath: String;
  Attributes: Cardinal;
  Installed, Minimum: Int64;
begin
  if IsAdmin then begin
    Log('Skipping the per-user EasyMarkdown association command in an elevated process.');
    Exit;
  end;
  ProgramPath := ExpandConstant('{app}\bin\EasyMarkdown.exe');
  Attributes := GetFileAttributes(ProgramPath);
  if (Attributes = InvalidAttributes) or ((Attributes and (DirectoryAttribute or ReparsePointAttribute)) <> 0) or
    not GetPackedVersion(ProgramPath, Installed) or not StrToVersion(AssociationCommandVersion, Minimum) or
    (ComparePackedVersion(Installed, Minimum) < 0) then begin
    Log('The installed program does not support the file-association command.');
    if Installing then SuppressibleMsgBox(CustomMessage('AssociationRefreshFailed'), mbError, MB_OK, IDOK);
    Exit;
  end;
  if not Exec(ProgramPath, Argument, ExpandConstant('{app}'), SW_HIDE, ewWaitUntilTerminated, ExitCode) or (ExitCode <> 0) then begin
    Log('EasyMarkdown association command failed: ' + Argument + ' (' + IntToStr(ExitCode) + ').');
    if Installing then SuppressibleMsgBox(CustomMessage('AssociationRefreshFailed'), mbError, MB_OK, IDOK);
  end;
end;

procedure CurStepChanged(Step: TSetupStep);
begin
  if Step = ssPostInstall then UpdateFileAssociation('--easymarkdown-refresh-file-associations', True);
end;

function InitializeUninstall: Boolean;
var
  Root, ProgramDir, Error: String;
begin
  Root := ExpandConstant('{app}');
  ProgramDir := AddBackslash(Root) + 'bin';
  Error := CustomMessage('UnsafeUninstallFolder');
  if PlainDirectory(Root) and ((GetFileAttributes(ProgramDir) = InvalidAttributes) or PlainDirectory(ProgramDir)) then
    Error := LockInstallation(Root);
  Result := Error = '';
  if not Result and not UninstallSilent then MsgBox(Error, mbError, MB_OK);
end;

function IsUpdateBackup(const Name: String): Boolean;
var
  Prefix, Id: String;
  I: Integer;
begin
  Result := Name = '.bin.easymarkdown-previous';
  if Result then Exit;
  Prefix := '.bin.easymarkdown-kept-';
  if Pos(Prefix, Name) <> 1 then Prefix := '.bin.easymarkdown-replaced-';
  if (Pos(Prefix, Name) <> 1) or (Length(Name) <> Length(Prefix) + 38) then Exit;
  Id := Copy(Name, Length(Prefix) + 1, 38);
  if (Id[1] <> '{') or (Id[38] <> '}') then Exit;
  for I := 2 to 37 do
    if (I = 10) or (I = 15) or (I = 20) or (I = 25) then begin
      if Id[I] <> '-' then Exit;
    end else if Pos(Id[I], '0123456789abcdefABCDEF') = 0 then Exit;
  Result := True;
end;

procedure RemoveUpdateBackup(const Path: String);
var
  Names, Name: String;
  Empty: Boolean;
  Version: Int64;
begin
  if not PackageDirectory(Path, Empty) or Empty or not GetPackedVersion(Path + '\EasyMarkdown.exe', Version) then Exit;
  Names := '{#ReleaseFiles}|';
  while Names <> '' do begin
    Name := Copy(Names, 1, Pos('|', Names) - 1);
    Delete(Names, 1, Length(Name) + 1);
    DeleteFile(Path + '\' + Name);
  end;
  RemoveDir(Path);
end;

procedure CurUninstallStepChanged(Step: TUninstallStep);
var
  Root: String;
  Entry: TFindRec;
begin
  Root := ExpandConstant('{app}');
  if Step = usPostUninstall then begin
    UnlockInstallation;
    if PlainDirectory(Root) then RemoveDir(Root);
  end;
  if Step <> usUninstall then Exit;
  UpdateFileAssociation('--easymarkdown-restore-file-associations', False);
  if not PlainDirectory(Root) or not FindFirst(Root + '\.bin.easymarkdown-*', Entry) then Exit;
  try
    repeat
      if IsUpdateBackup(Entry.Name) then RemoveUpdateBackup(Root + '\' + Entry.Name);
    until not FindNext(Entry);
  finally
    FindClose(Entry);
  end;
end;

procedure DeinitializeUninstall;
begin
  UnlockInstallation;
end;
