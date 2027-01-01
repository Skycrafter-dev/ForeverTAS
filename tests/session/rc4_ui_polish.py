#!/usr/bin/env python3
"""Native X11 mouse/keyboard checks for the RC4 dock/tab fixes.

rc4_ui_polish.py APP OUTPUT fixtures/guided-stacked-layout.json CASE [--target]
Cases: tas-strip, graphics, floating-open. Set FTQA_REPLAY and FTQA_PACKS
for floating-open. This uses a fresh test profile,
KWin without compositing, and a software-rendered private Xvfb desktop.
Use --target for the patched version and omit it for frozen RC4.
"""
import argparse,json,os,subprocess,time
from pathlib import Path
from desk import XDesk

p=argparse.ArgumentParser()
p.add_argument("app",type=Path);p.add_argument("out",type=Path)
p.add_argument("fixture",type=Path)
p.add_argument("case",choices=("tas-strip","graphics","floating-open"))
p.add_argument("--target",action="store_true",help="assert the fix is present")
a=p.parse_args()
out=a.out.resolve();out.mkdir(parents=True,exist_ok=False)
profile=out/"home";conf=profile/".config/ForeverTAS/ForeverTAS.conf";conf.parent.mkdir(parents=True)
layout=json.loads(a.fixture.read_text())
if a.case=="floating-open":
 for group in layout["floating"]:
  if set(group["tabs"])!={"playback"}:
   layout["closed"]+=group["tabs"]
 layout["closed"]=[x for x in dict.fromkeys(layout["closed"])if x!="playback"]
elif a.case=="graphics":
 def find(n):
  if not isinstance(n,dict):return None
  if set(n.get("tabs",[]))=={"graphics","tases"}:return n
  return find(n.get("a"))or find(n.get("b"))
 n=find(layout["root"]);assert n;n.update(style="side",current="graphics")
 for group in layout["floating"]:
  layout["closed"]+=group["tabs"]
 layout["closed"]=list(dict.fromkeys(layout["closed"]))
conf.write_text("[ui]\nlayout="+json.dumps(json.dumps(layout,separators=(",",":")))+"\n")
disp=next(":"+str(i) for i in range(260,300) if not Path(f"/tmp/.X{i}-lock").exists()
          and not Path(f"/tmp/.X11-unix/X{i}").exists())
d=XDesk(out,width=1920,height=1080,display=disp,
        server=f"Xvfb {disp} -screen 0 1920x1080x24 -nolisten tcp -extension GLX")
d.env.update(QT_QUICK_BACKEND="software",QSG_RHI_BACKEND="software",LIBGL_ALWAYS_SOFTWARE="1",
             GALLIUM_DRIVER="llvmpipe",KWIN_COMPOSE="N",VK_ICD_FILENAMES="/usr/share/vulkan/icd.d/lvp_icd.json",
             PULSE_SERVER="unix:"+str(d.runtime/"no-audio"))
def rows(**q):return [r for r in d.items(**q) if r.get("enabled")and r.get("width",0)>0 and r.get("height",0)>0]
def choose(**q):
 r=wait(lambda:rows(**q))
 assert r,("no such live item",q)
 return r[0]
def wait(f,s=2.5):
 limit=time.monotonic()+s
 while True:
  v=f()
  if v or time.monotonic()>=limit:return v
  time.sleep(.06)
def center(r):return r["x"]+r["width"]/2,r["y"]+r["height"]/2
def capture(n):
 with (out/f"{n}.png").open("wb") as file:
  subprocess.run(["bash","-o","pipefail","-c","xwd -root -silent | convert xwd:- -strip png:-"],env=d.env,stdout=file,check=True)
 data=d.app.tool("ui_items",{"limit":600})
 (out/f"{n}.json").write_text(json.dumps(data,ensure_ascii=False,indent=2))
def active_bounds(index):
 r=choose(name=f"tab_{index}")
 view=rows(name="tasTabViewport")
 if view:
  v=view[0]; return r,v["x"]+v["width"]
 return r,choose(name="localVoiceControl")["x"]-4
def full(index):
 r,right=active_bounds(index)
 return r["x"]>=5 and r["x"]+r["width"]<=right+.75

report={"case":a.case,"target":a.target}
try:
 d.start();d.wm.terminate();d.wm.wait(8)
 d.wm=subprocess.Popen(["kwin_x11","--replace"],env=d.env,stdout=(out/"kwin.log").open("w"),stderr=subprocess.STDOUT)
 d.env["XDG_CURRENT_DESKTOP"]="KDE";time.sleep(2)
 d.launch([str(a.app)],profile)
 w,h=(1420,820) if a.case=="floating-open" else (1240,650)
 d.xdotool("windowsize",d.window_id(),str(w),str(h))
 d.xdotool("windowmove",d.window_id(),"24","45");d.xdotool("windowactivate","--sync",d.window_id())
 if offer:=wait(lambda:rows(name="guideOfferLater"),.7):d.click(*center(offer[0]))
 if a.case=="tas-strip":
  for _ in range(17):
   d.key("ctrl+t");time.sleep(.065)
  last=choose(name="tab_17")
  short_fit=full(17)
  assert short_fit,"test fixture active provisional tab is already clipped"
  d.move(*center(last));d.xdotool("click","--repeat","2","--delay","55","1")
  field=choose(name="tabRenameField")
  d.click(*center(field))
  d.key("ctrl+a")
  name="A very long A12 Guided First Run history tab"
  d.xdotool("type","--clearmodifiers","--delay","1",name)
  assert any(r.get("text")==name for r in rows(name="tabRenameField")),"rename typed into the wrong control"
  d.key("Return")
  assert wait(lambda:rows(text=name,exact=True)),"tab rename was not committed"
  time.sleep(.28)
  current,end=active_bounds(17)
  # UI automation reports the clipped bounds, not the delegate's
  # unclipped width. The close button and growth of the measured span
  # distinguish a fully revealed widened tab from an unchanged clip.
  close=[r for r in rows(name="tabCloseButton")if current["x"]<=r["x"]<current["x"]+current["width"]
         and abs(r["y"]-current["y"])<current["height"]]
  report["expanded_tab_full"]=current["width"]>last["width"]+35 and bool(close)
  report["expanded_bounds"]=(current,end)
  report["active_close_after_rename"]=bool(close)
  capture("expanded")
  before=choose(name="tab_12")["x"]
  d.wheel(340,45,-4)
  time.sleep(.4)
  after=choose(name="tab_12")["x"]
  report["vertical_wheel_dx"]=after-before
  capture("wheel")
  if a.target:
   assert report["expanded_tab_full"],report
   assert after-before>40,"plain vertical mouse wheel did not scroll toward earlier tabs"
  else:
   assert not report["expanded_tab_full"],"stock tab fit after late rename, fixture not red"
   assert abs(after-before)<2,"stock vertical wheel unexpectedly moved the strip"
 elif a.case=="floating-open":
  d.app.tool("load_scenario",{"path":os.environ["FTQA_REPLAY"],"packs_directory":os.environ["FTQA_PACKS"],"extract_inputs":False},timeout=105)
  playback_before=choose(name="playbackPanel")
  assert not rows(name="speedometerPanel"),"speedometer did not start closed"
  capture("before-open")
  d.click(*center(choose(type="MenuBarItem",text="View",exact=True)))
  # A cascading submenu opens with real pointer hover.
  entry=choose(text="Speedometer",exact=True)
  d.move(*center(entry))
  show=choose(name="panelShownMenuItem",text="Open",exact=True)
  d.click(*center(show))
  speed=choose(name="speedometerPanel")
  live=choose(name="playbackPanel")
  capture("open")
  box=lambda x:(x["x"],x["y"],x["width"],x["height"])
  px,py,pw,ph=box(live);sx,sy,sw,sh=box(speed)
  overlap=max(0,min(px+pw,sx+sw)-max(px,sx))*max(0,min(py+ph,sy+sh)-max(py,sy))
  report["playback_fixed"]=box(playback_before)==box(live)
  report["overlap_pixels"]=overlap
  report["speedometer"]=box(speed)
  assert report["playback_fixed"],"new panel moved an existing control"
  if a.target:assert overlap==0,("new overlay covers Playback",report)
  else:assert overlap>0,("fixture did not reproduce overlay over Playback",report)
 else:
  graphic=choose(name="graphicsPanel")
  t=next((x for x in rows(text="Overlays",exact=True)if graphic["x"]<=x["x"]<=graphic["x"]+graphic["width"]),None)
  assert t,("no graphics Overlays tab",graphic)
  d.click(*center(t))
  check=choose(name="checkpointNumbersCheckBox")
  hs=[r for r in rows(text="Name",exact=True) if r["y"]>=check["y"]
      and graphic["x"]-1<=r["x"]<graphic["x"]+graphic["width"]]
  report["panel_width"]=graphic["width"]
  report["checkbox_height"]=check["height"]
  report["heading_gap"]=min((h["y"]-check["y"]-check["height"]for h in hs),default=None)
  capture("overlays")
  if a.target:
   assert check["height"]>31 and (report["heading_gap"] is None or report["heading_gap"]>=0),report
  else:
   assert check["height"]<=31,report
finally:
 (out/"report.json").write_text(json.dumps(report,indent=2,ensure_ascii=False))
 print(json.dumps(report,ensure_ascii=False),flush=True)
 d.stop()
