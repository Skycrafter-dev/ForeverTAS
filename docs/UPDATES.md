# Installation and updates

The download links are the same for every release:

- [Windows installer](https://github.com/Skycrafter-dev/ForeverTAS/releases/latest/download/ForeverTAS-Windows-Setup.exe)
- [Linux AppImage](https://github.com/Skycrafter-dev/ForeverTAS/releases/latest/download/ForeverTAS-Linux.AppImage)

There is one ForeverTAS per platform, for every computer. It has no GPU code
of its own: the CPU backends work everywhere, and the GPU backends come as a
**GPU module**.

## GPU modules

At start, ForeverTAS looks at the graphics card (NVIDIA: its compute
capability, through the driver; AMD: any AMD card on Windows, an RDNA chip
or later on Linux) and, if it has no module for it yet, downloads the one for it in the background (a few
MB to a few tens of MB), checks its SHA-256, unpacks it and loads it: the card
appears under Devices, no restart. The Search settings show the
progress, and the log says what happened.

- NVIDIA: one module per GPU generation (sm 5.0, 6.0, 7.0, 8.0, 9.0, 10.0,
  12.0), each with the code compiled for it. The other GPUs of a generation run
  its code (5.2 runs 5.0's, 6.1 6.0's, 7.5 7.0's, 8.6 and 8.9 8.0's, 12.1
  12.0's): code compiled for x.y runs on every x.z with z >= y. A later GPU
  than all of them compiles the 12.0 module's PTX when it loads it (once; the
  driver keeps the result).
- AMD: one HIP module with code for each RDNA family (gfx10-1-generic,
  gfx10-3-generic, gfx11-generic, gfx12-generic: RX 5000 to 9000 and the
  Radeon graphics in Ryzen processors), plus gfx1100 and gfx1101 (RX 7900, 7800
  and 7700: family code would spill registers there), with a HIP runtime.
  The driver runs a chip's own code when there is some, else its family's.
  On Windows the app loads the HIP runtime the graphics driver installed
  (`amdhip64_7.dll` in System32) before the module, so the module uses it;
  the module's own copy (HIP SDK 7, which leaves out the RX 5000 and 6000
  cards) only when the driver has none or the module can't load with it.
  With several AMD cards, HIP works on the one with the most compute units.

Modules live in the app data folder (`compute/`, one folder per module). A
module is only for the app it was built with: each carries a key (a hash of
the code they share), and the app loads only modules with its own key. After
an app update the old module no longer loads, and the new app downloads its
own (often the same size; GPU code only changes with the physics).

The app finds its modules through its own version's `updates.json`
(`releases/download/v<version>/updates.json`), so an older ForeverTAS still
finds the modules made for it.

## App updates

At start, ForeverTAS reads `updates.json` of the latest release. If it is
newer, it offers the update; the download is checked against its SHA-256
before it runs. **Help > Check for updates** checks again at any time, on a
network connection of its own made for that one check
(`src/app/update_manual_check.cpp`, nothing shared with the check at start or
the GPU modules), so it works even when the check at start did not; it only
needs changing when the way releases publish `updates.json` changes. Windows: per-user Inno Setup install, upgraded in place.
Linux: a writable AppImage is replaced after the old process exits (one
`.previous` copy is kept), and started again. Read-only AppImages and copies
not installed by the installer do not update themselves. Nothing is installed
without a click, except the GPU module of the installed version.

## updates.json

```json
{
 "schema": 1,
 "version": "0.3.0",
 "release_url": "https://github.com/Skycrafter-dev/ForeverTAS/releases/tag/v0.3.0",
 "assets": [{"name": "ForeverTAS-0.3.0-linux-universal-x86_64.AppImage", "sha256": "..."}, ...],
 "compute": {
  "linux": [{"id": "cuda-sm80", "backend": "cuda", "sm": 80, "ptx": false, "abi": "...",
             "url": "https://github.com/.../releases/download/compute-modules/forevertas-compute-linux-cuda-sm80-<hash>.tar.zst",
             "sha256": "...", "size": 7300000}, ...],
  "windows": [...]
 }
}
```

`assets` is what ForeverTAS 0.2.7 and earlier read: they update to the
`universal` asset, which is the one app, and that one then installs its GPU
module. The app accepts only HTTPS URLs of this repository's releases, and
checks every download against its SHA-256 before using it.
