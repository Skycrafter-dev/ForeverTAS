#!/usr/bin/env python3
"""In a guarded --network=none application container:
   python3 /relay/native_group.py -- /build/forevertas-remote-parity-tests /game-packs /a12.Replay.Gbx last real-broker-mixed

Runs the given harness in THIS same isolated loopback namespace. Never accepts
a network/address override, prints credentials or sends anything externally.
Only the child receives the three temporary FTQA_GROUP_*_URL values.
"""
import json
import os
from pathlib import Path
import secrets
import socket
import subprocess
import sys
import time
from urllib.parse import urlencode
from urllib.request import build_opener, ProxyHandler, Request

def main(args):
    if len(args) < 2 or args[0] != "--":
        raise SystemExit("usage: native_group.py -- HARNESS [ARGS...]")
    root = Path(__file__).resolve().parent
    opener = build_opener(ProxyHandler({}))
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as listener:
        listener.bind(("127.0.0.1", 0))
        listener.listen(32)
        address = "127.0.0.1:" + str(listener.getsockname()[1])
        process = subprocess.Popen([str(root/"workerd"), "serve", "--experimental",
                                    "--socket-fd=broker="+str(listener.fileno()), "native-group.capnp"],
                                   cwd=root, pass_fds=(listener.fileno(),))
    def post(path, value):
        with opener.open(Request("http://"+address+path, data=json.dumps(value).encode("utf-8"),
                                 headers={"content-type":"application/json"}),timeout=4) as r:
            return json.load(r)
    def member(label):
        return {"member": secrets.token_hex(16), "secret": secrets.token_hex(24), "memberName":label}
    try:
        for i in range(100):
            if process.poll() is not None:
                raise RuntimeError("local relay exited before becoming ready: "+str(process.returncode))
            try:
                with opener.open("http://"+address+"/",timeout=.4) as ready:
                    if ready.status==200: break
            except OSError:
                time.sleep(.05)
        else:
            raise RuntimeError("loopback relay failed to start")
        host,one,two=member("Fixture host"),member("Fixture one"),member("Fixture two")
        group=post("/groups",dict(host,name="Private native fixture"))
        path="/groups/"+group["id"]
        for worker in (one,two):post(path+"/join",dict(worker,invite=group["invite"]))
        def url(role,who):
            return "ws://"+address+path+"/"+role+"?"+urlencode({"member":who["member"],"secret":who["secret"]})
        env=dict(os.environ,FTQA_GROUP_CLIENT_URL=url("client",host),
                 FTQA_GROUP_WORKER_URL_1=url("worker",one), FTQA_GROUP_WORKER_URL_2=url("worker",two))
        print("Private real workerd group ready; launching native harness on the same loopback.",flush=True)
        return subprocess.run(args[1:],env=env,timeout=240,check=False).returncode
    finally:
        if process.poll() is None:
            process.terminate()
            try:process.wait(timeout=3)
            except subprocess.TimeoutExpired:process.kill();process.wait()
if __name__=="__main__":
    sys.exit(main(sys.argv[1:]))
