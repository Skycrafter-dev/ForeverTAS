// Prepare in a PRIVATE scratch directory with the relay's locked, offline
// dependencies. The resulting read-only folder runs under Python + glibc
// 2.35 in the pinned app image; Node/Wrangler is not needed in that image.
import { build } from "esbuild";
import { mkdir, copyFile, link, chmod } from "node:fs/promises";
import { createRequire } from "node:module";
import { dirname,join,resolve } from "node:path";
import { fileURLToPath } from "node:url";
const here=dirname(fileURLToPath(import.meta.url)), dir=process.argv[2] && resolve(process.argv[2]);
if(!dir)throw Error("usage: node test-fixtures/prepare-native-group.mjs NEW_SCRATCH_DIRECTORY");
const require=createRequire(import.meta.url);
await mkdir(dir,{recursive:false});
await build({entryPoints:[join(here,"../src/index.ts")],outfile:join(dir,"relay.mjs"),
  bundle:true,platform:"neutral",format:"esm",target:"es2022",logLevel:"silent"});
const workerd=join(dirname(require.resolve("@cloudflare/workerd-linux-64/package.json")),"bin","workerd");
try{await link(workerd,join(dir,"workerd"));}catch(e){if(e.code!=="EXDEV")throw e;await copyFile(workerd,join(dir,"workerd"));}
await copyFile(join(dirname(require.resolve("miniflare")),"workers/ratelimit/ratelimit.worker.js"),join(dir,"ratelimit.mjs"));
for(const name of ["native-group.capnp","native_group.py"])await copyFile(join(here,name),join(dir,name));
await chmod(join(dir,"native_group.py"),0o750);
console.log("Prepared private loopback fixture (no deployment).");
