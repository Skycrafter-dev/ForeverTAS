"""Run the shipping PrepareToInstall Pascal logic with deterministic clocks (fpc or ppcx64)."""
import argparse
import pathlib
import subprocess
import tempfile

ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument("--compiler", default="fpc")
ap.add_argument("--unit-dir")
ap.add_argument("--installer", type=pathlib.Path,
                default=pathlib.Path(__file__).resolve().parents[1] / "packaging/windows/ForeverTAS.iss")
args = ap.parse_args()
script = args.installer.read_text()
entry = script[script.index("function PrepareToInstall("):]
harness = """program CheckTimedClose;
{$mode delphi}{$H+}
uses SysUtils;
var
  clock, work, busyUntil: Int64;
  probes, sleeps: Integer;
  silent, restart: Boolean;
  messageText: String;
function WizardSilent: Boolean; begin Result := silent; end;
function ExpandConstant(const key: String): String; begin Result := key; end;
function WaitClock: Int64; begin Result := clock; end;
procedure Sleep(ms: Integer); begin Inc(sleeps); Inc(clock, ms); end;
procedure Log(const value: String); begin messageText := value; end;
function ExecutableFree(const Path: String): Boolean; overload;
begin Inc(probes); Inc(clock, work); Result := clock >= busyUntil; end;
function ExecutableFree(const Path: String; deadline: Int64): Boolean; overload;
var remaining: Int64;
begin
  Inc(probes); remaining := deadline-clock;
  if work < remaining then Inc(clock, work) else Inc(clock, remaining);
  Result := clock >= busyUntil;
end;
""" + entry + """
procedure RunCase(const title: String; s: Boolean; cost, busy, expected: Int64; expectLog: Boolean);
var start: Int64; response: String;
begin
  clock := 9000000000; start := clock; work := cost; busyUntil := clock+busy;
  silent := s; probes := 0; sleeps := 0; messageText := '';
  response := PrepareToInstall(restart);
  if (response <> '') or (clock-start <> expected) or (not s and (probes<>0)) or
     (expectLog and (Pos(IntToStr(expected)+' ms', messageText)=0)) then begin
    WriteLn(stderr,title,': elapsed=',clock-start,' probes=',probes,' log=',messageText); Halt(1);
  end;
end;
begin
  RunCase('slow polls bounded by wall clock', True, 250, 600000, 60000, True);
  RunCase('single probe reaches deadline', True, 90000, 600000, 60000, True);
  RunCase('close after one poll and UI grace', True, 5, 250, 260, True);
  RunCase('already free', True, 0, 0, 0, False);
  RunCase('interactive does not poll', False, 120000, 600000, 0, False);
  WriteLn('5 timed-close cases passed');
end.
"""
# Also run the production path filter + lock handling, substituting only the Win32 calls.
probe = script[script.index("function ProcessRunning("):script.index("function PrepareToInstall(")]
record = (script[script.index("type\n  TProcessEntry"):script.index("function WaitClock:")]
          if "type\n  TProcessEntry" in script else "")
path_harness = """program CheckTimedClosePath;
{$mode delphiunicode}{$H+}
uses SysUtils;
const INVALID_HANDLE_VALUE=-1; ERROR_SHARING_VIOLATION=32; ERROR_LOCK_VIOLATION=33;
  GENERIC_WRITE=$40000000; OPEN_EXISTING=3;
""" + record + """
var now, step: Int64; paths: array[0..2] of String; next, opens, closes, err: Integer;
function WaitClock: Int64; begin Inc(now,step); Result:=now; end;
function ProcessSnapshot(Flags,Pid: Cardinal):Integer; begin next:=0; Result:=77; end;
function NextProcess(s:Integer; var e:TProcessEntry):Integer;
var n:String; i:Integer;
begin
  if (s<>77) or (e.Size<>556) then Halt(2);
  if next>=Length(paths) then begin Result:=0; Exit; end;
  n:=ExtractFileName(paths[next]); e.Pid:=next+1;
  for i:=1 to Length(n) do e.ImageName[i-1]:=n[i]; e.ImageName[Length(n)]:=#0;
  Inc(next); Result:=1;
end;
function FirstProcess(s:Integer; var e:TProcessEntry):Integer;
begin Result:=NextProcess(s,e); end;
function OpenQueryProcess(a:Cardinal; inherit:Integer; pid:Cardinal):Integer;
begin if (a<>$1000) or (inherit<>0) or (pid=1) then Halt(2); Inc(opens); Result:=pid+100; end;
function QueryImage(p:Integer; flags:Cardinal; var image:String; var count:Cardinal):Integer;
begin image:=paths[p-101]; count:=Length(image); Result:=1; end;
procedure CloseHandle(h:Integer); begin Inc(closes); end;
function FileExists(const p:String):Boolean; begin Result:=True; end;
function CreateFile(p:String;a,b,c,d,e,f:Cardinal):Integer; begin Result:=-1; end;
function DLLGetLastError:Integer; begin Result:=err; end;
""" + probe + """
procedure RunCase(const title:String; const desired:String; free:Boolean; expectedOpens,expectedCloses:Integer);
begin
  now:=0; opens:=0; closes:=0;
  if (ExecutableFree(desired,4)<>free) or (opens<>expectedOpens) or (closes<>expectedCloses)
    then begin WriteLn(stderr,title,': opens=',opens,' closes=',closes); Halt(1); end;
end;
begin
  if SizeOf(TProcessEntry)<>556 then Halt(3);
  paths[0]:='/unrelated/Desktop.exe'; paths[1]:='/other/ForeverTAS.exe'; paths[2]:='/mine/FOREVERTAS.EXE';
  step:=0; err:=5;
  RunCase('exact running image is busy even for a read-only executable','/mine/ForeverTAS.exe',False,2,3);
  RunCase('same name only, closed read-only image is free','/not-running/ForeverTAS.exe',True,2,3);
  err:=32; RunCase('separate file lock is busy','/not-running/ForeverTAS.exe',False,2,3);
  step:=2; RunCase('deadline returns conservatively and closes snapshot','/mine/ForeverTAS.exe',False,0,1);
  WriteLn('4 exact-image / lock cases passed');
end.
"""
with tempfile.TemporaryDirectory() as temp:
    root = pathlib.Path(temp)
    compile_args = [args.compiler]
    if args.unit_dir:
        compile_args.append("-Fu" + args.unit_dir)
    for name, body in (("waitprobe", harness), ("pathprobe", path_harness)):
        (root / (name + ".pas")).write_text(body)
        subprocess.run([*compile_args, name + ".pas"], cwd=root, check=True)
        subprocess.run([root / name], cwd=root, check=True)
