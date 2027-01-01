#ifndef CompressionMode
  #define CompressionMode "lzma2/fast"
#endif

[Setup]
AppId=dev.skycrafter.forevertas
AppName=ForeverTAS
AppVersion={#AppVersion}
AppPublisher=Skycrafter-dev
AppPublisherURL=https://github.com/Skycrafter-dev/ForeverTAS
DefaultDirName={localappdata}\Programs\ForeverTAS
DefaultGroupName=ForeverTAS
UninstallDisplayIcon={app}\ForeverTAS.exe
PrivilegesRequired=lowest
ArchitecturesAllowed=x64
OutputDir={#OutputDir}
OutputBaseFilename={#OutputBaseFilename}
Compression={#CompressionMode}
SolidCompression=yes
WizardStyle=modern
CloseApplications=yes
RestartApplications=no

[Files]
Source: "{#SourceDir}\*"; DestDir: "{app}"; Flags: recursesubdirs createallsubdirs ignoreversion overwritereadonly uninsremovereadonly
Source: "{#AddBackslash(SourcePath)}installed.marker"; DestDir: "{app}"; DestName: ".forevertas-installed"; Flags: ignoreversion overwritereadonly uninsremovereadonly

[InstallDelete]
Type: files; Name: "{app}\amdhip64*.dll"
Type: files; Name: "{app}\cudart64_*.dll"
Type: files; Name: "{app}\nvrtc64_*.dll"
Type: files; Name: "{app}\nvrtc-builtins64_*.dll"
Type: files; Name: "{app}\nvJitLink_*.dll"

[Icons]
Name: "{autoprograms}\ForeverTAS"; Filename: "{app}\ForeverTAS.exe"
Name: "{autodesktop}\ForeverTAS"; Filename: "{app}\ForeverTAS.exe"; Tasks: desktopicon

[Tasks]
Name: desktopicon; Description: "Create a desktop shortcut"; GroupDescription: "Additional shortcuts:"

[UninstallDelete]
Type: filesandordirs; Name: "{app}\replaced"

[Run]
Filename: "{app}\ForeverTAS.exe"; Description: "Launch ForeverTAS"; Flags: nowait postinstall skipifsilent
Filename: "{app}\ForeverTAS.exe"; Flags: nowait skipifnotsilent

[Code]
// An in-app update starts this setup and then quits, but quitting can take a while (0.4.7 crashed while
// closing on Windows, and the crash report holds the process). Before replacing files, wait for this install's
// ForeverTAS.exe to be released, so the update does not stop at "file in use". After 60 s, go on as before.
const
  GENERIC_WRITE = $40000000;
  OPEN_EXISTING = 3;
  INVALID_HANDLE_VALUE = -1;
  ERROR_SHARING_VIOLATION = 32;
  ERROR_LOCK_VIOLATION = 33;

function CreateFile(lpFileName: String; dwDesiredAccess, dwShareMode, lpSecurityAttributes,
  dwCreationDisposition, dwFlagsAndAttributes, hTemplateFile: Cardinal): Integer;
  external 'CreateFileW@kernel32.dll stdcall';
function CloseHandle(hObject: Integer): Boolean;
  external 'CloseHandle@kernel32.dll stdcall';

// Inno Setup 6 runs the setup code in a 32-bit process, also when installing an x64 app.
// PROCESSENTRY32W is 36 bytes of scalar fields followed by MAX_PATH UTF-16 characters.
type
  TProcessEntry = record
    Size, Usage, Pid, HeapId, ModuleId, Threads, ParentPid, BasePriority, Flags: Cardinal;
    ImageName: array[0..259] of Char;
  end;

function WaitClock: Int64;
  external 'GetTickCount64@kernel32.dll stdcall';
function ProcessSnapshot(Flags, Pid: Cardinal): Integer;
  external 'CreateToolhelp32Snapshot@kernel32.dll stdcall';
function FirstProcess(Snapshot: Integer; var Entry: TProcessEntry): Integer;
  external 'Process32FirstW@kernel32.dll stdcall';
function NextProcess(Snapshot: Integer; var Entry: TProcessEntry): Integer;
  external 'Process32NextW@kernel32.dll stdcall';
function OpenQueryProcess(Access: Cardinal; Inherit: Integer; Pid: Cardinal): Integer;
  external 'OpenProcess@kernel32.dll stdcall';
function QueryImage(Process: Integer; Flags: Cardinal; Buffer: String; var Count: Cardinal): Integer;
  external 'QueryFullProcessImageNameW@kernel32.dll stdcall';

// While this setup is open, forevertas-mcp.exe does not start ForeverTAS (src/app/mcp_protocol.cpp, McpSetupRunning).
function InitializeSetup: Boolean;
begin
  CreateMutex('ForeverTAS-setup');
  Result := True;
end;

// Only query an image path for same-named candidates. No WMI service, remote provider,
// elevation or process control. The local snapshot loop respects the caller's deadline.
function ProcessRunning(const Path: String; Deadline: Int64): Boolean;
var
  Snapshot, ProcessHandle, More, I: Integer;
  Count: Cardinal;
  Entry: TProcessEntry;
  Wanted, Name, Image: String;
begin
  Result := False;
  Wanted := ExtractFileName(Path);
  Snapshot := ProcessSnapshot(2, 0); // TH32CS_SNAPPROCESS
  if Snapshot = INVALID_HANDLE_VALUE then Exit;
  try
    Entry.Size := 556;
    More := FirstProcess(Snapshot, Entry);
    while More <> 0 do
    begin
      if WaitClock >= Deadline then begin Result := True; Exit; end;
      Name := '';
      for I := 0 to 259 do begin
        if Entry.ImageName[I] = #0 then Break;
        Name := Name + Entry.ImageName[I];
      end;
      if CompareText(Wanted, Name) = 0 then begin
        ProcessHandle := OpenQueryProcess($1000, 0, Entry.Pid); // PROCESS_QUERY_LIMITED_INFORMATION
        if ProcessHandle <> 0 then
        try
          Count := 32768;
          SetLength(Image, Count);
          if QueryImage(ProcessHandle, 0, Image, Count) <> 0 then begin
            SetLength(Image, Count);
            if CompareText(Path, Image) = 0 then begin Result := True; Exit; end;
          end;
        finally
          CloseHandle(ProcessHandle);
        end;
      end;
      More := NextProcess(Snapshot, Entry);
    end;
  finally
    CloseHandle(Snapshot);
  end;
end;

// Another process holds the file (a sharing or lock violation). Any other refusal, such as a read-only file nobody runs
// (access denied), is no reason to wait: the install reports it.
function FileInUse(const Path: String): Boolean;
var
  Handle: Integer;
  Error: Integer;
begin
  Result := False;
  Handle := CreateFile(Path, GENERIC_WRITE, 0, 0, OPEN_EXISTING, 0, 0);
  if Handle <> INVALID_HANDLE_VALUE then
  begin
    CloseHandle(Handle);
    Exit;
  end;
  Error := DLLGetLastError();
  Result := (Error = ERROR_SHARING_VIOLATION) or (Error = ERROR_LOCK_VIOLATION);
end;

// In use = the app still runs from it, or another process holds the file.
function ExecutableFree(const Path: String; Deadline: Int64): Boolean;
begin
  Result := True;
  if not FileExists(Path) then Exit;
  if ProcessRunning(Path, Deadline) then
  begin
    Result := False;
    Exit;
  end;
  Result := not FileInUse(Path);
end;

// An AI assistant keeps the forevertas-mcp.exe it started running for as long as it is open, also when ForeverTAS is
// closed. That program and the DLLs it uses are in use then, and Windows replaces no such file. It does let one be
// renamed: each moves to {app}\replaced, where the running program goes on using it, and a copy takes its place at once
// (the folder is whole at every moment) for this setup to replace. The next setup deletes what was left there.
var
  MovedCount: Integer;

procedure MoveAside(const Path, Kept: String);
var
  Moved: String;
begin
  if not ForceDirectories(Kept) then Exit;
  MovedCount := MovedCount + 1;
  Moved := Kept + '\' + IntToStr(MovedCount) + '-' + ExtractFileName(Path);
  if not RenameFile(Path, Moved) then
  begin
    Log('In use, and could not be moved aside: ' + Path);
    Exit;
  end;
  if FileCopy(Moved, Path, True) then
    Log('In use, moved aside: ' + Path)
  else if not RenameFile(Moved, Path) then
    Log('Moved aside, and could not be put back: ' + Path);
end;

procedure MoveProgramsInUseAside(const Folder, Replaced, Kept: String);
var
  Found: TFindRec;
  Path, Extension: String;
begin
  if not FindFirst(Folder + '\*', Found) then Exit;
  try
    repeat
      Path := Folder + '\' + Found.Name;
      if (Found.Attributes and FILE_ATTRIBUTE_DIRECTORY) <> 0 then
      begin
        if (Found.Name <> '.') and (Found.Name <> '..') and (CompareText(Path, Replaced) <> 0) then
          MoveProgramsInUseAside(Path, Replaced, Kept);
      end
      else begin
        Extension := Lowercase(ExtractFileExt(Found.Name));
        // (ForeverTAS.exe itself is closed, by the wait below or by Setup's own page)
        if ((Extension = '.dll') or (Extension = '.exe')) and (CompareText(Found.Name, 'ForeverTAS.exe') <> 0) then
          // (a read-only file refuses before it says whether it is in use)
          if ((Found.Attributes and 1) <> 0) or FileInUse(Path) then MoveAside(Path, Kept);
      end;
    until not FindNext(Found);
  finally
    FindClose(Found);
  end;
end;

procedure FreeFilesOfMcpServers;
var
  App, Replaced: String;
begin
  App := ExpandConstant('{app}');
  Replaced := App + '\replaced';
  // (what an assistant still open uses stays)
  if DirExists(Replaced) then DelTree(Replaced, True, True, True);
  if ProcessRunning(App + '\forevertas-mcp.exe', WaitClock + 10000) then
    MoveProgramsInUseAside(App, Replaced, Replaced + '\' + IntToStr(WaitClock));
end;

procedure WaitForApp;
var
  Exe: String;
  Started, Deadline, Remaining, Elapsed: Int64;
begin
  // Hand-launched installs use the ordinary close-applications page.
  if not WizardSilent then Exit;
  Exe := ExpandConstant('{app}\ForeverTAS.exe');
  Started := WaitClock;
  Deadline := Started + 60000;
  while WaitClock < Deadline do
  begin
    if ExecutableFree(Exe, Deadline) then Break;
    Remaining := Deadline - WaitClock;
    if Remaining <= 0 then Break;
    if Remaining > 250 then Sleep(250) else Sleep(Integer(Remaining));
  end;
  Elapsed := WaitClock - Started;
  if Elapsed > 0 then Log(Format('Waited %d ms for ForeverTAS.exe to close.', [Elapsed]));
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  Result := '';
  WaitForApp;
  FreeFilesOfMcpServers;
end;
