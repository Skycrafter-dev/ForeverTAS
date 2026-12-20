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

// In use = the app still runs from it, or another process holds the file (a sharing or lock violation). Any other
// refusal, such as a read-only file nobody runs (access denied), is no reason to wait: the install reports it.
function ExecutableFree(const Path: String; Deadline: Int64): Boolean;
var
  Handle: Integer;
  Error: Integer;
begin
  Result := True;
  if not FileExists(Path) then Exit;
  if ProcessRunning(Path, Deadline) then
  begin
    Result := False;
    Exit;
  end;
  Handle := CreateFile(Path, GENERIC_WRITE, 0, 0, OPEN_EXISTING, 0, 0);
  if Handle <> INVALID_HANDLE_VALUE then
  begin
    CloseHandle(Handle);
    Exit;
  end;
  Error := DLLGetLastError();
  Result := (Error <> ERROR_SHARING_VIOLATION) and (Error <> ERROR_LOCK_VIOLATION);
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  Exe: String;
  Started, Deadline, Remaining, Elapsed: Int64;
begin
  Result := '';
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
