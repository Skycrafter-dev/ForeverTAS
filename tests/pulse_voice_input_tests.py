"""Private Linux server with a virtual microphone. Never touch the desktop audio server."""
import os
from pathlib import Path
import subprocess as sp
import sys
import tempfile
import time

with tempfile.TemporaryDirectory(prefix="forevertas-voice-qa-") as tmp:
    root = Path(tmp)
    rt = root / "rt"
    rt.mkdir(mode=0o700)
    sock, cookie, config = root / "private-forevertas-qa.sock", root / "cookie", root / "client.conf"
    cookie.write_bytes(os.urandom(256))
    cookie.chmod(0o600)
    config.write_text(f"autospawn=no\ndefault-server=unix:{sock}\n")
    env = dict(os.environ, HOME=tmp, XDG_RUNTIME_DIR=str(rt), XDG_CONFIG_HOME=str(root / "config"),
               PULSE_SERVER=f"unix:{sock}", PULSE_COOKIE=str(cookie), PULSE_CLIENTCONFIG=str(config))
    proc = sp.Popen([sys.argv[1], "-n", "--daemonize=no", "--use-pid-file=no","--exit-idle-time=-1",
                     "-L",f"module-native-protocol-unix socket={sock} auth-cookie={cookie}",
                     "-L","module-null-sink sink_name=voiceqa",
                     "-L","module-remap-source source_name=voiceqa_input master=voiceqa.monitor source_properties=device.description=ForeverTAS_QA_Input"],
                    env=env, stdout=sp.DEVNULL,stderr=sp.DEVNULL)
    try:
        for _ in range(80):
            if sock.is_socket(): break
            if proc.poll() is not None: raise RuntimeError("Private virtual Pulse server failed to start")
            time.sleep(.025)
        names=sp.check_output([sys.argv[2],"list","short","sources"],env=env,text=True,timeout=3)
        if {line.split()[1] for line in names.splitlines()}!={"voiceqa.monitor","voiceqa_input"}:
            raise RuntimeError("Test requires exactly the two private virtual sources")
        sys.exit(sp.run([sys.argv[3],str(sock)],env=env,timeout=15).returncode)
    finally:
        if proc.poll() is None: proc.terminate()
        proc.wait(timeout=4)
