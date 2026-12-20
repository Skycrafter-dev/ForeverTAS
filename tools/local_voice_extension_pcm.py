#!/usr/bin/env python3
"""Generate 16 kHz, mono, signed PCM for --registry-voice-test-12.

This is synthetic, never a microphone test or a claim about unseen speakers.
Generate into a fresh directory, then run forevertas-local-control-tests
--registry-voice-test-12 PACKS MODEL_DIR DIRECTORY. Requires ffmpeg with Flite.
"""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess

COMMANDS = {
    "layout": ("show the map layout", "slt"),
    "splits": ("compare all splits with the comparison car", "slt"),
    "notify": ("ping me at five thousand attempts", "slt"),
    "cancel": ("remove my attempt alert", "slt"),
    "export": ("export the best inputs as finish run", "slt"),
    "undo": ("undo the last export", "slt"),
    "open": ("open history search one", "slt"),
}


def generate(destination: Path, speaker: str | None = None):
    destination.mkdir(parents=True, exist_ok=False)
    manifest = {}
    for key, (phrase, default) in COMMANDS.items():
        voice = speaker or default
        path = destination / (key + ".pcm")
        subprocess.run(["ffmpeg", "-nostdin", "-n", "-threads", "1", "-filter_threads", "1",
                        "-loglevel", "error", "-f", "lavfi", "-i", f"flite=text='{phrase}':voice={voice}",
                        "-af", "adelay=120,apad=pad_dur=0.15", "-ac", "1", "-ar", "16000",
                        "-f", "s16le", str(path)], check=True)
        data = path.read_bytes()
        manifest[key] = {"text": phrase, "voice": voice, "sha256": hashlib.sha256(data).hexdigest(),
                         "seconds": len(data) / 32000}
    (destination / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("destination", type=Path)
    parser.add_argument("--speaker", choices=("slt", "rms", "awb", "kal", "kal16"))
    args = parser.parse_args()
    generate(args.destination, args.speaker)
