# CPU speech recognition for 0.5.0

Voice is experimental. The microphone is never opened to check the model or
show Preferences. Commands can also be typed with the configured Local commands
shortcut (Ctrl+E by default). Voice is not a cloud service.

## Packaging

The app keeps the existing Moonshine SDK for fallback and adds sherpa-onnx
2.0.4 / ONNX Runtime 1.28.2, CPU only. Get the Linux and Windows *no-tts,
shared, lib* archives named in `packaging/release/parakeet-runtime.json` from
https://github.com/k2-fsa/sherpa-onnx/releases/tag/v2.0.4. The Windows archive
is x64 MD Release, not Debug, CUDA, or a full tools package. Get `c-api.h` from
`sherpa-onnx/c-api/c-api.h` at commit
`4d40f91e0ddedf4bc7937aee5a2ca5862785a745` in that repository.

```sh
python3 packaging/release/prepare_parakeet.py --platform linux \
  --archive /path/to/linux-archive.tar.bz2 --header /path/to/c-api.h --output /new/sdk-linux
python3 packaging/release/prepare_parakeet.py --platform windows \
  --archive /path/to/windows-archive.tar.bz2 --header /path/to/c-api.h --output /new/sdk-windows
```

Pass `--linux-parakeet-sdk` and/or `--windows-parakeet-sdk` alongside the
existing voice SDK arguments to the private release builder. CMake development
builds accept `-DFOREVERTAS_PARAKEET_SDK_DIR=...`. Without it, the existing
Moonshine-only development configuration still works. The worker and its exact
runtime set go in `voice/parakeet/` beside the application. The per-platform
payload validator must pass; don't bundle model weights.

## Model assets: publication is separate

`packaging/release/parakeet-model.json` fixes all four names, byte counts and
SHA-256 digests, the source revisions and the official safetensors fingerprint.
The release owner, **only after independent approval to publish**, hosts the
four assets (not a ZIP) on the `speech-parakeet-ultra-3282a6e` release in
`Skycrafter-dev/ForeverTAS-Voice`. Preferences > Voice stores the selected engine without opening the microphone or starting a download. Parakeet Ultra is the fresh-profile default following user microphone evaluation; an explicitly saved Moonshine choice (142.5 MB) is preserved. Selecting Parakeet on a fresh profile must show a separate explicit 629.5 MB prompt on first use. Before those assets exist, exercise failures with isolated
fixtures; do not silently substitute a mirror. A smaller, separately consented
Moonshine download remains available. Keep the two install directories distinct.

## Runtime contract

Push-to-talk and the pause gate feed the same 16 kHz mono stream. The worker
cannot access the command dispatcher or open an input device. Its one shared
CPU model allows one opportunistic partial decode on a lower-priority thread
while the final uses its own stream without queueing behind the partial. Finals use a four-path modified beam with 31 catalog terms at a boost of 1.5. Partials use the same single encoder and an unboosted beam. The
first partial can be requested at 300 ms of audio; the interval then increases
with measured cost. Only complete native finals can submit edits. The offline
NeMo interface returns one hypothesis; the host does not invent confidence or
N-best alternatives. There is no English-forcing language switch for this TDT
model in the pinned API. Keep real accented-English checks as a release gate.

Runtime and weight attribution: see `packaging/licenses/parakeet/NOTICE.txt`.
The original weights, quantized conversion and native runtime are three
different provenance checks; matching one is not evidence for the other two.
