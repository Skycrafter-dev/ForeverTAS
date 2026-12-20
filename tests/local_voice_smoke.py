#!/usr/bin/env python3
"""Offline synthetic ASR checks. Never requests a physical audio device.

Usage: python3 tests/local_voice_smoke.py TEST_BINARY MODEL_DIR [--benchmark]
Requires an FFmpeg build with the flite filter. PCM fixtures are temporary.
"""
from pathlib import Path
import os
import subprocess
import sys
import tempfile


def main():
    if len(sys.argv) not in (3, 4) or (len(sys.argv) == 4 and sys.argv[3] != "--benchmark"):
        raise SystemExit(__doc__)
    cases = (
        "speed two", "pause", "status", "next tab", "show inputs", "start search",
        "stop search", "set horizon to two seconds", "press left at one second",
        "switch to tab two", "step back three ticks", "go to checkpoint three",
        "speed half", "search status", "where am I", "list tabs", "go to start",
        "do not start search", "cancel", "play and stop search",
        "disable all passes that modify brake inputs",
        "do not disable all passes that modify brake inputs",
        "disable all passes that modify brake inputs except the first",
        "disable passes that modify brake inputs",
    )
    env = dict(os.environ, QT_QPA_PLATFORM="offscreen", QT_QUICK_BACKEND="software",
               SDL_AUDIO_DRIVER="dummy", SDL_AUDIODRIVER="dummy")
    with tempfile.TemporaryDirectory(prefix="ftas-speech-") as directory:
        root = Path(directory)
        rows = []
        for voice in ("slt", "rms"):
            for phrase in cases:
                name = f"{len(rows)}.pcm"
                subprocess.run([
                    "ffmpeg", "-nostdin", "-threads", "1", "-filter_threads", "1", "-loglevel", "error", "-f", "lavfi",
                    "-i", f"flite=text='{phrase}':voice={voice}",
                    "-af", "adelay=120,apad=pad_dur=0.15", "-ac", "1",
                    "-ar", "16000", "-f", "s16le", str(root / name),
                ], check=True, env=env)
                rows.append(f"{name}\t{voice}\t{phrase}")
        (root / "cases.tsv").write_text("\n".join(rows) + "\n", encoding="utf-8")
        subprocess.run([sys.argv[1], "--voice-test", str(Path(sys.argv[2]).resolve()),
                        str(root), *sys.argv[3:]], check=True, env=env)


if __name__ == "__main__":
    main()
