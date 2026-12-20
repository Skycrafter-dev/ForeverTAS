#!/usr/bin/env python3
"""Encode the captured Qt test window and generated Flite PCM. No screen access."""
import argparse
import csv
from contextlib import ExitStack
from pathlib import Path
import subprocess
import tempfile


def capture_inputs(folder, expected_arrow, files):
    with (folder / "frames.tsv").open(encoding="utf-8") as file:
        frames = list(csv.DictReader(file, delimiter="\t"))
    if not frames or any(row["arrow"] == "1" for row in frames) != expected_arrow:
        raise ValueError(f"{folder.name}: unexpected pointer state in test recording")
    # Use each image's measured timestamp. Resample to 60 Hz without
    # interpolating the flight or speeding up recognition.
    script = files.enter_context(tempfile.NamedTemporaryFile(
        "w", dir=folder, suffix=".ffconcat", encoding="utf-8"))
    script.write("ffconcat version 1.0\n")
    for i, row in enumerate(frames):
        name = f"{i:03}.png"
        if row["frame"] != name:
            raise ValueError("expected a sequential test recording")
        script.write(f"file {name}\noption framerate 1000\n")
        if i + 1 < len(frames):
            span = int(frames[i+1]["ms"]) - int(row["ms"])
            if span <= 0:
                raise ValueError("non-monotonic timestamps")
            script.write(f"duration {span / 1000:.3f}\n")
    script.flush()
    # Hold the last captured frame for a quarter second. This is separate
    # from the real two-second visual receipt and doesn't alter its timing.
    duration = max(.25, (int(frames[-1]["ms"]) - int(frames[0]["ms"])) / 1000 + .25)
    media = ["-threads", "1", "-f", "concat", "-safe", "0", "-i", script.name,
             "-f", "s16le", "-ar", "16000", "-ac", "1", "-i", str(folder / "fixture.pcm")]
    return media, duration


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("proof", type=Path, help="FOREVERTAS_LOCAL_PROOF_DIR used by local_voice_smoke.py")
    parser.add_argument("output", type=Path, help="new .mp4 output, never overwritten")
    args = parser.parse_args()
    with ExitStack() as files:
        command = ["ffmpeg", "-nostdin", "-n", "-loglevel", "error", "-filter_complex_threads", "1"]
        filters, streams = [], []
        for i, (name, positive) in enumerate((("voice", True), ("negative", False))):
            folder = args.proof / name
            if not positive and not folder.exists():
                continue
            media, seconds = capture_inputs(folder, positive, files)
            command += media
            filters.append(f"[{2*i}:v]fps=60,tpad=stop_mode=clone:stop_duration=0.30,"
                           f"trim=duration={seconds:.3f},format=yuv420p,setsar=1[v{i}]")
            filters.append(f"[{2*i+1}:a]apad,atrim=duration={seconds:.3f}[a{i}]")
            streams.append(f"[v{i}][a{i}]")
        filters.append("".join(streams) + f"concat=n={len(streams)}:v=1:a=1[v][a]")
        command += ["-filter_complex", ";".join(filters), "-map", "[v]", "-map", "[a]",
                    "-vcodec", "libx264", "-threads", "2", "-preset", "slow", "-tune", "stillimage", "-crf", "21",
                    "-acodec", "aac", "-b:a", "28k", "-movflags", "+faststart",
                    "-metadata", "title=ForeverTAS compact voice | synthetic commands | offscreen Qt",
                    str(args.output.resolve())]
        subprocess.run(command, check=True)


if __name__ == "__main__":
    main()
