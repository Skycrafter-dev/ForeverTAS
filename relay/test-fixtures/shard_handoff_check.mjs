// Deterministic message ordering around the real Shard.assign storage await.
// Node's temporary in-memory seam supplies a clock-independent DO RPC barrier;
// this complements, rather than replaces, search_capability_check.mjs on workerd.
import { build } from "esbuild";
import assert from "node:assert/strict";
const source=(await build({entryPoints:["src/group.ts"],bundle:true,format:"esm",platform:"neutral",write:false})).outputFiles[0].text;
const {Shard}=await import("data:text/javascript;base64,"+Buffer.from(source).toString("base64"));
globalThis.WebSocketRequestResponsePair=class {};
const copy=x=>x===undefined?undefined:structuredClone(x);
let attachment={group:"g",machine:"m1"};
const sent=[], items=[], store=new Map();
const socket={deserializeAttachment:()=>copy(attachment),serializeAttachment:x=>{attachment=copy(x);},send:s=>sent.push(JSON.parse(s)),
              close(){throw Error("unexpected close");}};
const state={setWebSocketAutoResponse(){},getWebSockets:id=>id==="m1"?[socket]:[],
             storage:{async put(k,v){store.set(k,copy(v));},async get(k){return copy(store.get(k));},async delete(k){store.delete(k);}}};
const features=["lastImprovementCar"], need={protocol:2,abi:"9.9:abc",features};
const job={version:"9.9",packs:{},requiresSearch:need,orderedWire:true,request:{requestVersion:2}};
let waitJob=async()=>{};
const rpc={async fetch(url,options){if(new URL(url).pathname.endsWith("/job")){await waitJob();return Response.json(job);}
      items.push(...JSON.parse(options.body).items);return Response.json({});}};
const shard=new Shard(state,{GROUPS:{get:()=>rpc,idFromName:x=>x}});
const wr=m=>shard.webSocketMessage(socket,JSON.stringify(m));
const deliver=(m,tag)=>shard.fetch(new Request("https://shard/deliver",{method:"POST",
  body:JSON.stringify({group:"g",machines:["m1"],tags:{m1:tag},message:m})}));
const assign=(instance,slot)=>shard.fetch(new Request("https://shard/assign",{method:"POST",body:JSON.stringify(
  {group:"g",instance,search:"search",assigned:[{machine:"m1",slot}]})}));
const hello=f=>({type:"hello",version:"9.9",packs:{},cpu:{threads:2},searchCapabilities:{...need,features:f}});
await wr(hello(["carTriggerDistance"]));await assign("old",0);
assert.deepEqual(sent,[],"stale coordinator offer passed a nonmatching physical hello");
await wr(hello(features));
let release,entered;
const started=new Promise(resolve=>{entered=resolve;});
waitJob=()=>new Promise(resolve=>{release=resolve;entered();});
const inFlight=assign("turn-one",4);await started;
await deliver({type:"stop",search:"search"},"turn-one:4");
release();await inFlight;
assert.deepEqual(sent,[],"a fetch that lost its reservation started the old job");
waitJob=async()=>{};await assign("turn-two",5);
assert.equal(sent.at(-1).type,"ordered-reserve");
await wr({type:"ordered-ready",search:"search",slot:5});
const jobMsg={type:"ordered-command",search:"search",slot:5,message:{type:"job",job:"cpu-a",ordered:true}};
await deliver(jobMsg,"turn-two:5");assert.equal(sent.at(-1).type,"ordered-command");
let n=sent.length;await deliver({type:"stop",search:"search"},"turn-one:4");
await deliver({...jobMsg,message:{type:"ordered-lease",job:"cpu-a",id:"a"}},"turn-one:4");
assert.equal(sent.length,n,"old allocation affected the replacement on the same socket");
await deliver({type:"stop",search:"search"},"turn-two:5");assert.equal(sent.at(-1).type,"stop");
n=sent.length;await deliver({...jobMsg,message:{type:"ordered-lease",job:"cpu-a",id:"b"}},"turn-two:5");
assert.equal(sent.length,n,"stopped lease accepted commands");
await new Promise(r=>setTimeout(r,140));
assert.ok(items.some(x=>x.message?.type==="reservation-rejected"&&x.message.assignmentTag==="turn-one:4"));
assert.ok(items.some(x=>x.message?.type==="ordered-ready"&&x.message.assignmentTag==="turn-two:5"));
console.log("Shard handoff: refused stale offer, stop-before-job-fetch, stale same-socket stop/lease and post-stop lease; native ack scoped to the new allocation.");
