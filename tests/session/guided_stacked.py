#!/usr/bin/env python3
"""Native X11 guided-cursor check, using a fresh disposable profile.

Set FTQA_REPLAY (a replay with a small, available map) and FTQA_PACKS
(its game's Packs directory). Requires Xvfb, xdotool, X11 capture tools
and at least two CPU workers visible to the app. KWin/no compositing is
the default; --wm openbox is also available.

guided_stacked.py APP OUTPUT fixtures/guided-stacked-layout.json
    --current base --expect review

Only --apply clicks the offered review button; the default validates
visibility and the untouched value before approval. No search runs.
"""
import argparse,json,os,subprocess,time
from pathlib import Path
from desk import XDesk

p=argparse.ArgumentParser()
p.add_argument("app",type=Path);p.add_argument("out",type=Path)
p.add_argument("fixture",type=Path);p.add_argument("--current",choices=("base","search"),required=True)
p.add_argument("--expect",choices=("review","blocked","measure"),default="measure")
p.add_argument("--width",type=int,default=1420);p.add_argument("--height",type=int,default=820)
p.add_argument("--wm",choices=("openbox","kwin"),default="kwin")
p.add_argument("--apply",action="store_true",help="also click the offered card and check the value")
p.add_argument("--worker-below-fold",action="store_true",help="open CPU details by hand, then scroll them out of view")
p.add_argument("--fold-search",action="store_true",help="leave the whole Search section folded")

a=p.parse_args()
out=a.out.resolve();out.mkdir(parents=True,exist_ok=False)
raw=json.loads(a.fixture.read_text())
def group(n):
 if isinstance(n,dict):
  if "tabs" in n and "search"in n["tabs"]:return n
  return next((v for x in n.values()if (v:=group(x))is not None),None)
 if isinstance(n,list):return next((v for x in n if (v:=group(x))is not None),None)
 return None
g=group(raw)
assert g and g["style"]=="stacked" and set(g["expanded"])=={"passes","search"},g
g["current"]=a.current
if a.fold_search:
 g["expanded"].remove("search")

profile=out/"home";conf=profile/".config/ForeverTAS/ForeverTAS.conf";conf.parent.mkdir(parents=True)
conf.write_text("[LocalControl]\ncueMode=0\n\n[backends]\ncpu\\workerCount=2\n\n[ui]\nlayout="+
                json.dumps(json.dumps(raw,separators=(",",":")))+"\n")
disp=next(":"+str(i) for i in range(260,300) if not Path(f"/tmp/.X{i}-lock").exists()
          and not Path(f"/tmp/.X11-unix/X{i}").exists())
d=XDesk(out,width=1920,height=1080,display=disp,
        server=f"Xvfb {disp} -screen 0 1920x1080x24 -nolisten tcp -extension GLX")
d.env.update(QT_QUICK_BACKEND="software",QSG_RHI_BACKEND="software",LIBGL_ALWAYS_SOFTWARE="1",
             GALLIUM_DRIVER="llvmpipe",KWIN_COMPOSE="N",VK_ICD_FILENAMES="/usr/share/vulkan/icd.d/lvp_icd.json",
             PULSE_SERVER="unix:"+str(d.runtime/"no-audio"))
def live(**q):return [r for r in d.items(**q)if r.get("reaches")and r.get("enabled")]
def wait(f,s=3.0):
 t=time.monotonic()+s
 while True:
  x=f()
  if x or time.monotonic()>=t:return x
  time.sleep(0.055)
def center(r):return r["x"]+r["width"]/2,r["y"]+r["height"]/2
def snap(name):
 f=out/f"{name}.png"
 with f.open("wb") as file:
  subprocess.run(["bash","-o","pipefail","-c","xwd -root -silent | convert xwd:- -strip png:-"],env=d.env,stdout=file,check=True)
 data=d.app.tool("ui_items",{"limit":600})
 (out/f"{name}.json").write_text(json.dumps(data,ensure_ascii=False,indent=1))
def rows(name):return d.items(name=name,limit=35)
def inside(field, viewport):
 x=max(field["x"],viewport["x"]);y=max(field["y"],viewport["y"])
 w=min(field["x"]+field["width"],viewport["x"]+viewport["width"])-x
 h=min(field["y"]+field["height"],viewport["y"]+viewport["height"])-y
 return w>=5 and h>=10
def shown_worker():
 return [x for x in rows("cpuWorkerCountField") if any(inside(x,v)for v in rows("searchScroll"))]
def answer():
 blocked=[r for r in rows("localVoiceReceipt") if r.get("text")=="No visible control"]
 if blocked:return "blocked",blocked[0]
 review=rows("localVoiceApprove")
 if review and any(r.get("text")=="Apply" for r in review):
  return "review",next((r for r in rows("localVoiceReceipt")if "CPU" in (r.get("text")or "")),review[0])
 return None
result={"current":a.current,"width":a.width,"height":a.height,"app":str(a.app)}
try:
 d.start()
 if a.wm=="kwin":
  d.wm.terminate();d.wm.wait(8)
  d.wm=subprocess.Popen(["kwin_x11","--replace"],env=d.env,stdout=(out/"kwin.log").open("w"),stderr=subprocess.STDOUT)
  d.env["XDG_CURRENT_DESKTOP"]="KDE";time.sleep(2.2)
 d.launch([str(a.app)],profile)
 d.xdotool("windowsize",d.window_id(),str(a.width),str(a.height))
 d.xdotool("windowmove",d.window_id(),"24","45")
 d.xdotool("windowactivate","--sync",d.window_id())
 if offer:=wait(lambda:live(name="guideOfferLater"),1.0):d.click(*center(offer[0]))
 fixtures=Path(os.environ["FTQA_PACKS"])
 scene=d.app.tool("load_scenario",{"path":os.environ["FTQA_REPLAY"],"packs_directory":str(fixtures),"extract_inputs":False},timeout=125)
 result["map"]=scene.get("map",scene.get("map_name",str(scene)[:100]))
 sec=wait(lambda:d.items(name="dockSection",text="Search",exact=True))
 scroll=wait(lambda:rows("searchScroll"))
 snap("state")
 result["sections"]=rows("dockSection")
 assert sec,(sec,d.window())
 if not a.fold_search:
  assert scroll and scroll[0]["height"]>=45,(scroll,d.window())
  sx,sy=center(scroll[0])
 if a.worker_below_fold:
  assert not a.fold_search
  def disclosure():
   return next((r for r in rows("searchDeviceSettings_cpu") if inside(r,scroll[0])),None)
  for _ in range(20):
   item=disclosure()
   if item:break
   d.wheel(sx,sy,1);time.sleep(.065)
  assert item,"CPU details could not be reached by scrolling"
  d.click(*center(item))
  assert wait(lambda:rows("cpuWorkerCountField"),1),"CPU details did not unfold"
  d.wheel(sx,sy,-30);time.sleep(.3)

 # The CPU details start folded; the actual Guided route must reveal
 # their disclosure and then scroll to Worker threads, not fake a click.
 result["disclosure_before"]=rows("searchDeviceSettings_cpu")
 results=rows("cpuWorkerCountField")
 result["before_control"]=results
 assert not shown_worker(),("worker control already reachable",results)
 snap("before")
 d.key("ctrl+e")
 assert wait(lambda:live(name="localCommandField"),2.0),"Ctrl+E did not open the normal command field"
 d.xdotool("type","--clearmodifiers","--delay","2","use 1 cpu worker")
 d.key("Return")
 outcome=wait(answer,6.0)
 result["outcome"]=outcome[0] if outcome else "no-card"
 result["notice"]=outcome[1] if outcome else None
 result["after_control"]=rows("cpuWorkerCountField")
 snap("after")
 print(json.dumps({k:v for k,v in result.items() if k not in ("before_control","after_control","notice")}),flush=True)
 if a.expect!="measure":
  assert result["outcome"]==a.expect,("unexpected guided response",result)
 if result["outcome"]=="review":
  assert shown_worker(),("card without visible Worker threads",result)
  assert any(r.get("text")=="2" for r in rows("cpuWorkerCountField")),"pre-approval edit or wrong initial CPU workers"
  approve=next((k for k in rows("localVoiceApprove") if k.get("text")=="Apply"),None)
  assert approve,"guided card has no real Apply button"
  if a.apply:
   d.click(*center(approve))
   result["applied"]=bool(wait(lambda:any(r.get("text")=="1" for r in rows("cpuWorkerCountField")),2.5))
   snap("after-apply")
   assert result["applied"],("Apply did not update to 1 worker",rows("localVoiceReceipt"),rows("cpuWorkerCountField"))
  else:
   result["applied"]=False
   d.key("Escape")
 else:
  result["applied"]=False
  assert "cpu\\workerCount=2" in conf.read_text(),"no-card path changed the worker count"
 # The profile is disposable and a loaded scenario may present a save
 # prompt on close. Verify the actual field/setting above, then let the
 # owned XDesk tear down its app without touching any other session.
finally:
 (out/"report.json").write_text(json.dumps(result,ensure_ascii=False,indent=2))
 d.stop()
