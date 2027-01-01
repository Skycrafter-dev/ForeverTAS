// Black-box Group + Shard regression check. Intentionally only a loopback relay.
// Start the local Worker first, and run: node search_capability_check.mjs http://127.0.0.1:8787
import WebSocket from "ws";
import assert from "node:assert/strict";
const base = new URL(process.argv[2] ?? "http://127.0.0.1:8787");
if (base.protocol !== "http:" || !["127.0.0.1","[::1]"].includes(base.hostname))
  throw new Error("this capability test is for an isolated loopback Worker only");
const sockets=[], sleep=ms=>new Promise(r=>setTimeout(r,ms));
let checks=0;
function check(value,msg){assert.ok(value,msg);++checks;}
function id(){return crypto.randomUUID().replaceAll("-","");}
const member=(name)=>({member:id(),secret:id(),memberName:name});
const a=member("Test A"), b=member("Test B"), v="9.9", abi=v+":compute-a", alt=v+":compute-b";
const features=["lastImprovementCar","carTriggerDistance","stuntsExpressions","bodyAngularVelocityV1","conditionWindowState","temporalTickPredicatesV1"];
const caps=(f=features,build=abi)=>({protocol:2,abi:build,features:f});
const req=(f,build=abi)=>({version:v,packs:{stadium:"123"},requiresSearch:caps(f,build),
    request:{requestVersion:2,body:{target:"fixture"}},replayName:"fixture.Replay.Gbx",replay:"local-fixture",...(f.includes("lastImprovementCar")?{orderedWire:true}:{})});
async function post(path,body) {
  const r=await fetch(new URL(path,base),{method:"POST",body:JSON.stringify(body)});
  check(r.ok,"local group setup "+path+" "+r.status); return r.json();
}
async function connect(g,m,role) {
  const url=new URL("/groups/"+g+"/"+role,base); url.protocol="ws:";
  url.search=new URLSearchParams({member:m.member,secret:m.secret});
  const ws=new WebSocket(url), msgs=[];
  ws.on("message",raw=>msgs.push(JSON.parse(raw.toString())));
  // A listener holds all frames until consumed; none is lost between awaits.
  await new Promise((ok,no)=>{ws.once("open",ok);ws.once("error",no);});
  const peer={send:x=>ws.send(JSON.stringify(x)),close:()=>ws.close(),msgs,
    async until(match,ms=4500){
      const predicate=typeof match==="string"?x=>x.type===match||x.event===match:match;
      const end=Date.now()+ms;while(Date.now()<end){const k=msgs.findIndex(predicate);if(k>=0)return msgs.splice(k,1)[0];await sleep(12);}
      throw new Error("timed out waiting for "+String(match)+"; saw: "+msgs.map(x=>x.type||x.event).join(","));
    },
    async absent(match,ms=220){await sleep(ms);check(!msgs.some(match),"an unassigned or stale frame was delivered");}};
  sockets.push(peer);
  if(role==="client") {
    const h=await peer.until("searchCapabilities");check(h.protocol===2&&h.orderedWire===true,"relay did not positively negotiate");
  }
  return peer;
}
async function machine(g,m,c) {
  const x=await connect(g,m,"worker");
  x.send({type:"hello",version:v,packs:{stadium:"123"},gpus:[],cpu:{threads:2},
          searchFamiliesV2:true,...(c?{searchCapabilities:c}:{})});return x;
}
const submit=(w,s,j)=>w.send({type:"search",id:s,job:j});
async function maybeAssigned(peers,kind) {
  const end=Date.now()+4500;
  while(Date.now()<end){for(const p of peers)if(p.msgs.some(x=>x.type===kind))return {p,frame:await p.until(kind)};await sleep(12);}
  throw new Error("no assignment "+kind);
}
async function exercise(){
  const {id:g,invite}=await post("/groups",{...a,name:"Local ABI fixture"});
  await post("/groups/"+g+"/join",{...b,invite});
  const host=await connect(g,a,"client");
  const legacy=await machine(g,b), old=await machine(g,b,{...caps(),protocol:1});
  const wrong=await machine(g,b,caps(features,alt)), sub=await machine(g,b,caps(["carTriggerDistance"]));
  const nonordered=features.filter(x=>x!=="lastImprovementCar");
  const j=req(nonordered), sid=id();
  for(const candidate of [
    {...j,requiresSearch:undefined}, {...j,requiresSearch:{...j.requiresSearch,protocol:3}},
    {...j,requiresSearch:caps([])}, {...j,requiresSearch:caps(["futureFeature"])},
    {...j,requiresSearch:caps(nonordered,"")}, {...j,orderedWire:true},
    {...req(["lastImprovementCar"]),orderedWire:false}]) {
    const no=id();submit(host,no,candidate);const e=await host.until(m=>m.event==="error"&&m.search===no);
    check(/capability|ordered/.test(e.message),"missing explicit requirement rejection");
  }
  submit(host,sid,j);await host.until("searching");
  const diag=await host.until("capability-wait");
  check(diag.compatiblePresent===false && nonordered.every(f=>diag.features.includes(f)&&diag.message.includes(f)),
        "missing positive-feature empty-pool diagnostic");
  for(const m of [legacy,old,wrong,sub])check(!m.msgs.some(x=>x.type==="job"),"a nonmatching peer got the v2 job");
  const match=await machine(g,b,caps()); const started=await match.until("job");
  check(started.search===sid && JSON.stringify(started.job)===JSON.stringify(j),"late matching worker got altered job");
  host.send({type:"stop"});const stop=await match.until("stop");check(stop.search===sid,"stop routed to wrong job");
  match.send({type:"final",search:sid,iterations:2,seconds:0.1});await host.until("ended");
  match.send({type:"busy"});await sleep(160);
  const mid=id();submit(host,mid,j);await host.until("searching");
  const waiting=await host.until(m=>m.event==="capability-wait"&&m.search===mid);
  check(waiting.compatiblePresent===true,"a compatible but busy worker was mistaken for a missing build");
  match.send({type:"free"});check((await match.until("job")).search===mid,"busy worker never joined after freeing");
  host.send({type:"stop"});await match.until("stop");match.send({type:"final",search:mid,iterations:1,seconds:.1});await host.until("ended");
  const m2=await machine(g,b,caps()),m3=await machine(g,b,caps()),peers=[match,m2,m3];
  const ordered=id(), job=req(["lastImprovementCar","carTriggerDistance"]);submit(host,ordered,job);await host.until("searching");
  const first=await maybeAssigned(peers,"ordered-reserve"), second=await maybeAssigned(peers.filter(p=>p!==first.p),"ordered-reserve");
  const left=peers.find(x=>x!==first.p&&x!==second.p);
  check(first.frame.slot!==second.frame.slot&&first.frame.search===ordered&&second.frame.search===ordered,"bad reserved slots");
  await left.absent(x=>x.type==="job"||x.type==="ordered-reserve");await host.absent(x=>x.event==="ordered-worker",50);
  for(const worker of [first,second]) {
    worker.p.send({type:"ordered-ready",search:ordered,slot:worker.frame.slot+999});
    worker.p.send({type:"ordered-ready",search:ordered,slot:worker.frame.slot});
    worker.ready=await host.until("ordered-worker");check(worker.ready.search===ordered&&worker.ready.hello.searchCapabilities.abi===abi,"wrong real worker capabilities");
  }
  check(first.ready.worker!==second.ready.worker,"two reservations announced one machine");
  check((await host.until(x=>x.event==="machines"&&x.count===2)).count===2,"ready machine count not two");
  const foreign=await connect(g,b,"client"),other=id();submit(foreign,other,req(["lastImprovementCar"],alt));await foreign.until("searching");
  const otherReservation=await wrong.until("ordered-reserve");wrong.send({type:"ordered-ready",search:other,slot:otherReservation.slot});
  const otherReady=await foreign.until("ordered-worker");
  const send=(w,search,worker,message)=>w.send({type:"ordered-command",search,worker,message});
  const privateJob={type:"job",job:"cpu-a",ordered:true,request:{requestVersion:2},replayName:job.replayName,replay:job.replay};
  send(foreign,ordered,first.ready.worker,privateJob);
  send(host,ordered,otherReady.worker,privateJob);
  await first.p.absent(x=>x.type==="ordered-command");await wrong.absent(x=>x.type==="ordered-command",40);
  send(host,ordered,first.ready.worker,{...privateJob,replay:"different-fixture"});
  check((await host.until("error")).search===ordered,"wrong-scenario private job did not fail clearly");
  send(host,ordered,first.ready.worker,privateJob);
  check((await first.p.until("ordered-command")).message.job==="cpu-a","private job not delivered to its reserved machine");
  send(host,ordered,first.ready.worker,{type:"baseline",job:"cpu-a"});
  send(host,ordered,first.ready.worker,{type:"ordered-lease",job:"cpu-b"});
  send(host,ordered,first.ready.worker,{type:"job",job:"cpu-c"});
  await first.p.absent(x=>x.type==="ordered-command");
  send(host,ordered,first.ready.worker,{type:"ordered-lease",job:"cpu-a",id:"42",epoch:"7"});
  check((await first.p.until("ordered-command")).message.id==="42","ordered lease missing");
  first.p.send({type:"ordered-event",search:other,message:{type:"ordered-attempt",job:"cpu-a",id:"100"}});
  first.p.send({type:"ordered-event",search:ordered,message:{type:"ordered-attempt",job:"wrong-job",id:"101"}});
  first.p.send({type:"ordered-event",search:ordered,message:{type:"ordered-lease",job:"cpu-a",id:"102"}});
  first.p.send({type:"ordered-event",search:ordered,message:{type:"ordered-attempt",job:"cpu-a",id:"42"}});
  const seen=await host.until("ordered-event");
  check(seen.worker===first.ready.worker&&seen.search===ordered&&seen.message.id==="42","attempt did not remain scoped to its private job");
  await foreign.absent(x=>x.event==="ordered-event",80);
  const duplicate=await connect(g,a,"client");duplicate.send({type:"search",id:ordered,resume:true});
  check((await duplicate.until("gone")).search===ordered,"second window acquired ordered authority");
  first.p.close();check((await host.until("ordered-left")).worker===first.ready.worker,"disconnect did not retire the actual worker");
  const late=await left.until("ordered-reserve");left.send({type:"ordered-ready",search:ordered,slot:late.slot});
  check((await host.until("ordered-worker")).worker!==first.ready.worker,"replacement leaked previous machine identity");
  host.send({type:"stop"});for(const p of [second.p,left]){await p.until("stop");p.send({type:"final",search:ordered,iterations:4,seconds:.2});}
  await host.until("ended");
  // A changed hello on the live physical socket invalidates the reservation immediately.
  wrong.send({type:"hello",version:v,packs:{stadium:"123"},cpu:{threads:2},searchCapabilities:caps(["carTriggerDistance"],alt)});
  check((await foreign.until("ordered-left")).worker===otherReady.worker,"withdrawn on-socket capability stayed assigned");
  const alternate=await machine(g,b,caps(features,alt));
  const resumed=await alternate.until("ordered-reserve");
  alternate.send({type:"ordered-ready",search:other,slot:resumed.slot}); await foreign.until("ordered-worker");
  foreign.close();check((await alternate.until("stop")).search===other,"loss of authoritative host did not stop its reservations");
  alternate.send({type:"final",search:other,iterations:0,seconds:0});
  console.log("Local real relay: "+checks+" checks; all feature IDs, legacy/ABI filtering, empty/busy/late, two native-acked slots, scoped private job traffic, disconnect, stop and credit handoff.");
}
try{await exercise();}finally{for(const socket of sockets)socket.close();}
