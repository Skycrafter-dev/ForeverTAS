#!/usr/bin/env python3
"""ForeverTAS releases: one app per platform, GPU code as modules.

    release.py build            build everything that changed (Linux in a
                                container here, Windows on the Windows builder)
    release.py check            check what was built (see below)
    release.py publish          upload it (GitHub; asks before anything)
    release.py render-module    build the In-game render module alone (in a
                                container; build does it too)

What a release is (docs/RELEASES.md): the app for Linux (AppImage) and for
Windows (installer), with no GPU code; GPU modules, the search core built
with CUDA for each NVIDIA generation and with HIP for AMD's, which the app
downloads for the GPU it finds; and updates.json, which lists them all.

Fast: sources are synced into the build folders by content, the build folders
and the compiler caches stay between releases, and the GPU code is compiled
once for all generations (modules are split from it by relinking). A release
that changes no GPU code compiles no GPU code. Modules are named by the hash
of their content: an unchanged one is not uploaded again.

Every release ships the In-game render mode: its module (src/render_module)
built against ForeverViewer's source at the commit cmake/RenderModule.cmake
pins, the same as a build from source (docs/RELEASES.md).
--without-render-module builds without it, for tests only: publish refuses
such a build.

Checked (release.py check): every file against its hash; every module of a
platform made for its app (the same interface key); every module unpacked and
loaded by the shipped app itself, on Linux in a clean container with no
GPU toolkit, on Windows with only the system on PATH, and so is the render
module; with --packs/--replay, a search on this computer's GPU must equal the
same search on the CPU.
"""

from __future__ import annotations

import argparse
import hashlib
import io
import json
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
RELEASE = Path(__file__).resolve().parent
CONFIG = json.loads((RELEASE / "release.json").read_text())
# This computer's own settings, never committed: the Windows builder, and a local
# ForeverViewer repository for builds without the network.
LOCAL = RELEASE / "release.local.json"
RENDER_MODULE_SYSTEMS = ("linux", "windows")


def log(message: str) -> None:
    print(f"[{time.strftime('%H:%M:%S')}] {message}", flush=True)


def run(command: list[str], **kwargs) -> str:
    return subprocess.run(command, check=True, text=True, capture_output=True, **kwargs).stdout


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as file:
        for block in iter(lambda: file.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def version() -> str:
    match = re.search(r"project\(ForeverTAS\s+VERSION\s+([0-9.]+)", (ROOT / "CMakeLists.txt").read_text())
    return match.group(1)


def validator_pin() -> str:
    match = re.search(r"FetchContent_Declare\(\s*ForeverValidator\b.*?GIT_TAG\s+([0-9a-f]{40})",
                      (ROOT / "CMakeLists.txt").read_text(), re.S)
    return match.group(1)


RENDER_MODULE_CMAKE = ROOT / "cmake" / "RenderModule.cmake"


def viewer_pin(text: str | None = None) -> tuple[str, str]:
    """ForeverViewer's repository and pinned commit, as cmake/RenderModule.cmake
    has them: the build from source and releases use the same pin."""
    text = RENDER_MODULE_CMAKE.read_text() if text is None else text
    declared = re.findall(r"FetchContent_Declare\(\s*ForeverViewer\b(.*?)\)", text, re.S)
    repository = re.search(r'set\(FOREVERTAS_VIEWER_REPOSITORY\s+"([^"]+)"', text)
    if len(declared) != 1 or repository is None:
        raise ValueError(f"{RENDER_MODULE_CMAKE.name} must declare ForeverViewer once, with its repository")
    tag = re.search(r"\bGIT_TAG\s+(\S+)", declared[0])
    if tag is None or not re.fullmatch(r"[0-9a-f]{40}", tag.group(1)):
        raise ValueError(f"{RENDER_MODULE_CMAKE.name} must pin ForeverViewer to a full commit")
    return repository.group(1), tag.group(1)


def dist_dir(args) -> Path:
    return Path(args.dist).resolve() / version()


# --- sources -----------------------------------------------------------------

def stage(repository: Path, revision: str, target: Path, leave_out: tuple[str, ...] = (),
          only: tuple[str, ...] = (".",)) -> int:
    """repository at revision, in target, by content: files that did not
    change keep their time, so the build folders rebuild only what did.
    leave_out: its folders the build never reads; only: the paths staged."""
    incoming = target.with_name(target.name + ".incoming")
    shutil.rmtree(incoming, ignore_errors=True)
    incoming.mkdir(parents=True)
    archive = subprocess.run(["git", "-C", str(repository), "archive", revision, "--", *only,
                              *(f":(exclude){folder}" for folder in leave_out)],
                             check=True, capture_output=True).stdout
    with tarfile.open(fileobj=io.BytesIO(archive)) as tar:
        if hasattr(tarfile, "data_filter"):
            tar.extractall(incoming, filter="data")
        else:
            tar.extractall(incoming)
    target.mkdir(parents=True, exist_ok=True)
    run(["rsync", "-rlc", "--delete", f"{incoming}/", f"{target}/"])
    shutil.rmtree(incoming)
    return int(run(["git", "-C", str(repository), "log", "-1", "--format=%ct", revision]).strip())


def prepare_sources(args) -> int:
    cache = Path(args.cache).expanduser()
    if run(["git", "-C", str(ROOT), "status", "--porcelain", "--untracked-files=no"]).strip() and not args.allow_dirty:
        raise SystemExit("ForeverTAS has uncommitted changes; a release is built from a commit "
                         "(--allow-dirty builds HEAD anyway, without them)")
    validator = Path(args.validator).expanduser()
    pin = validator_pin()
    if subprocess.run(["git", "-C", str(validator), "cat-file", "-e", f"{pin}^{{commit}}"]).returncode != 0:
        raise SystemExit(f"{validator} does not have the pinned ForeverValidator commit {pin}")
    epoch = stage(ROOT, "HEAD", cache / "src")
    stage(validator, pin, cache / "validator")
    # The builds fetch ForeverValidator by its pin from this bare repository
    # (FOREVERTAS_VALIDATOR_REPOSITORY): exactly the pinned commit and its history.
    bare = cache / "validator.git"
    if not (bare / "HEAD").exists():
        run(["git", "init", "-q", "--bare", str(bare)])
    run(["git", "-C", str(validator), "push", "-q", "--force", str(bare), f"{pin}:refs/heads/pinned"])
    log(f"sources: ForeverTAS {run(['git', '-C', str(ROOT), 'rev-parse', '--short', 'HEAD']).strip()}, "
        f"ForeverValidator {pin[:7]}")
    return epoch


# --- the In-game render module -------------------------------------------------

def render_module_pin(settings: dict | None = None) -> tuple[str, str]:
    """Where ForeverViewer's pinned commit comes from and the commit, which is
    always cmake/RenderModule.cmake's. release.local.json may name a local
    ForeverViewer repository for builds without the network:
    {"viewer": {"repository": "~/path/to/ForeverViewer"}}."""
    repository, commit = viewer_pin()
    if settings is None:
        settings = json.loads(LOCAL.read_text()) if LOCAL.exists() else {}
    if "render_module" in settings:
        raise SystemExit(f"{LOCAL.name}: render_module is gone, {RENDER_MODULE_CMAKE.name} pins ForeverViewer; "
                         f'a local ForeverViewer repository goes in {{"viewer": {{"repository": ...}}}}')
    local = settings.get("viewer") or {}
    if local.get("commit") and local["commit"] != commit:
        raise SystemExit(f"{LOCAL.name} names ForeverViewer {local['commit']}, but "
                         f"{RENDER_MODULE_CMAKE.name} pins {commit}: releases build the pin")
    if local.get("repository"):
        repository = str(Path(local["repository"]).expanduser())
    return repository, commit


def viewer_source(repository: str, commit: str, cache: Path) -> Path:
    """A bare repository in the cache with ForeverViewer's pinned commit."""
    bare = cache / "viewer.git"
    if not (bare / "HEAD").exists():
        run(["git", "init", "-q", "--bare", str(bare)])
    if subprocess.run(["git", "-C", str(bare), "cat-file", "-e", f"{commit}^{{commit}}"],
                      capture_output=True).returncode != 0:
        if subprocess.run(["git", "-C", str(bare), "fetch", "-q", repository, commit]).returncode != 0:
            raise SystemExit(f"ForeverViewer's pinned commit {commit} is not in {repository}")
    return bare


def render_module_key(commit: str) -> str:
    """What the cached module was built from: ForeverViewer's commit and the
    module's own source at HEAD."""
    tree = run(["git", "-C", str(ROOT), "rev-parse", "HEAD:src/render_module"]).strip()
    api = run(["git", "-C", str(ROOT), "rev-parse", "HEAD:src/viewer/render_module_api.h"]).strip()
    return f"{commit} {tree} {api}"


# where the release images see the module's source (build-module.sh's folder)
RENDER_MODULE_SOURCE = "/host/src/render_module"


def render_module(args, systems: list[str]) -> dict[str, Path]:
    """The render module's files per system (and their licenses, in
    licenses/), built in a container (render-module-<system>.Dockerfile)
    from ForeverTAS's src/render_module at HEAD and ForeverViewer at its pin,
    into the cache (kept there until either changes). A computer without
    Docker or Podman takes them from its cache, copied from one that has."""
    if args.without_render_module:
        log("render module: none (--without-render-module: a test build, not a release)")
        return {}
    repository, commit = render_module_pin()
    cache = Path(args.cache).expanduser() / "render-module"
    key = render_module_key(commit)
    built = {}
    for system in systems:
        folder = cache / "out" / system
        stamp = cache / f"{system}.commit"
        built_from = cache / f"{system}.source"
        if not (stamp.exists() and stamp.read_text().strip() == commit and built_from.exists()
                and built_from.read_text().strip() == key and folder.is_dir()):
            if not shutil.which("docker") and not shutil.which("podman"):
                raise SystemExit(f"the {system} render module of {commit[:10]} is not in {cache}: build it on a "
                                 f"computer with Docker or Podman (release.py render-module --os {system}) and "
                                 f"copy {cache} here")
            # ForeverViewer without what its build never reads; the module and its interface from HEAD
            viewer = viewer_source(repository, commit, cache)
            stage(viewer, commit, cache / "viewer", leave_out=("artifacts",))
            # (the build date compiled in is the pinned commit's: the same module from the same sources)
            epoch = run(["git", "-C", str(viewer), "show", "-s", "--format=%ct", commit]).strip()
            stage(ROOT, "HEAD", cache / "host", only=("src/render_module", "src/viewer/render_module_api.h"))
            container = engine()
            tag = image(container, RELEASE / f"render-module-{system}.Dockerfile",
                        f"forevertas-render-module-{system}")
            shutil.rmtree(folder, ignore_errors=True)
            # A clean module build folder: nothing of an older build in the module, and the same
            # sources give the same bytes (ccache keeps it fast; the dependencies stay, build-module.sh)
            shutil.rmtree(cache / f"build-{system}", ignore_errors=True)
            stamp.unlink(missing_ok=True)
            built_from.unlink(missing_ok=True)
            log(f"render module: building {system} with ForeverViewer {commit[:10]}")
            subprocess.run([
                    container, "run", "--rm", "--init", *user_args(container),
                    "-v", f"{cache / 'host'}:/host:ro", "-v", f"{cache / 'viewer'}:/viewer:ro",
                    "-v", f"{cache}:/work", "-e", "FOREVERVIEWER_SOURCE_DIR=/viewer",
                    "-e", "FVM_WORK=/work", "-e", "OUT=/work/out", "-e", f"JOBS={args.jobs}",
                    "-e", "FVM_LAUNCHER=ccache", "-e", "CCACHE_DIR=/work/ccache", "-e", f"SOURCE_DATE_EPOCH={epoch}",
                    tag, "bash", f"{RENDER_MODULE_SOURCE}/build-module.sh", system], check=True)
            stamp.write_text(commit + "\n")
            built_from.write_text(key + "\n")
        files = sorted(path.name for path in folder.iterdir() if path.is_file())
        if not files or not any((folder / "licenses").glob("*.txt")):
            raise SystemExit(f"the {system} render module build left no files or no licenses in {folder}")
        log(f"render module ({system}, ForeverViewer {commit[:10]}): {', '.join(files)}")
        built[system] = folder
    return built


def build_render_module(args) -> None:
    render_module(args, [system for system in args.os if system in RENDER_MODULE_SYSTEMS])


def record_render_module(out: Path, system: str, folder: Path | None) -> None:
    """dist/<version>/<system>/render-module: what the build shipped (check and publish read it)."""
    marker = out / system / "render-module"
    marker.parent.mkdir(parents=True, exist_ok=True)
    if folder is None:
        marker.write_text("none\n")
    else:
        marker.write_text((folder.parent.parent / f"{system}.commit").read_text())


# --- offline speech -----------------------------------------------------------

def voice_sdk(args, platform: str) -> tuple[Path | None, list[str]]:
    """Only stage known release inputs. A developer SDK may contain unrelated files."""
    path = getattr(args, platform + "_voice_sdk", None)
    if "app" not in args.parts:
        return None, []
    if not path:
        raise SystemExit(f"a release app requires --{platform}-voice-sdk (see prepare_voice.py)")
    root = Path(path).expanduser().resolve()
    spec = json.loads((RELEASE / "voice.json").read_text())
    files = {spec["headerName"]: spec["header"], **spec[platform]}
    for name, digest in files.items():
        file = root / name
        if file.resolve() != file or not file.is_file() or sha256(file) != digest:
            raise SystemExit(f"missing or incorrect voice file: {file}")
    return root, sorted(files)


def parakeet_sdk(args, platform):
    if "app" not in args.parts:
        return None, []
    raw = getattr(args, platform + "_parakeet_sdk", None)
    if not raw:
        raise SystemExit(f"a release app requires --{platform}-parakeet-sdk (see prepare_parakeet.py)")
    root = Path(raw).expanduser().resolve()
    spec = json.loads((RELEASE / "parakeet-runtime.json").read_text())
    files = {"include/sherpa-onnx/c-api/c-api.h":spec["header"],
             **{"lib/"+name:want for name,want in spec[platform].items()}}
    if platform=="windows":
        files["lib/sherpa-onnx-c-api.lib"]=spec["windows_import_lib"]
    for rel,want in files.items():
        path=root/rel
        if path.resolve()!=path or not path.is_file() or sha256(path)!=want:
            raise SystemExit(f"missing or incorrect Parakeet SDK input: {rel}")
    return root,sorted(files)


def voice_module(args) -> tuple[Path | None, str]:
    """The bundled voice module (voice-module.json): the file given with --voice-module, checked against the pin."""
    spec = json.loads((RELEASE / "voice-module.json").read_text())
    if "app" not in args.parts or not spec.get("version"):
        return None, ""
    if not args.voice_module:
        raise SystemExit(f"this release bundles voice module {spec['version']}: pass --voice-module (its .wasm)")
    file = Path(args.voice_module).expanduser().resolve()
    if not file.is_file() or sha256(file) != spec["sha256"]:
        raise SystemExit(f"the voice module {file} is not the pinned {spec['version']} ({spec['sha256'][:12]})")
    return file, spec["version"]


# --- Linux -------------------------------------------------------------------

def engine() -> str:
    for candidate in ("docker", "podman"):
        if shutil.which(candidate):
            return candidate
    raise SystemExit("Linux builds need Docker or Podman")


def image(container: str, dockerfile: Path, name: str) -> str:
    tag = f"{name}:{sha256(dockerfile)[:12]}"
    if subprocess.run([container, "image", "inspect", tag], capture_output=True).returncode != 0:
        log(f"building the {name} image (once per change of {dockerfile.name})")
        with tempfile.TemporaryDirectory() as context:
            subprocess.run([container, "build", "-f", str(dockerfile), "-t", tag, context], check=True)
    return tag


def user_args(container: str) -> list[str]:
    # files the container writes belong to whoever runs the release
    if container == "podman":
        return ["--userns=keep-id"]
    return ["--user", f"{os.getuid()}:{os.getgid()}", "-e", "HOME=/tmp"]


def build_linux(args, epoch: int, out: Path, render: Path | None) -> None:
    cache = Path(args.cache).expanduser()
    container = engine()
    tag = image(container, RELEASE / "linux.Dockerfile", "forevertas-linux")
    for folder in ("build-linux", "cache-linux"):
        (cache / folder).mkdir(parents=True, exist_ok=True)
    out.mkdir(parents=True, exist_ok=True)
    parts = " ".join(args.parts)
    sdk, _ = voice_sdk(args, "linux")
    pk_sdk, _ = parakeet_sdk(args, "linux")
    module, module_version = voice_module(args)
    log(f"Linux: {parts}" + (" + local speech" if sdk else "") + (f" + voice module {module_version}" if module else ""))
    # the In-game render module and its libraries, beside the app, and their licenses with its own
    extra = []
    if render is not None:
        files = sorted(path.name for path in render.iterdir() if path.is_file())
        licenses = sorted(path.name for path in (render / "licenses").iterdir() if path.is_file())
        extra = ["-v", f"{render}:/extra:ro",
                 "-e", "FOREVERTAS_EXTRA_LIBRARIES=" + ":".join(f"/extra/{name}" for name in files),
                 "-e", "FOREVERTAS_EXTRA_LICENSES=" + ";".join(f"/extra/licenses/{name}" for name in licenses)]
    subprocess.run([
        container, "run", "--rm", "--init", *user_args(container),
        "-v", f"{cache / 'src'}:/src:ro", "-v", f"{cache / 'validator'}:/validator:ro",
        "-v", f"{cache / 'validator.git'}:/validator.git:ro", "-e", f"VALIDATOR_PIN={validator_pin()}",
        "-v", f"{cache / 'build-linux'}:/build", "-v", f"{cache / 'cache-linux'}:/cache",
        "-v", f"{out}:/out", *extra,
        *(["-v", f"{pk_sdk}:/parakeet-sdk:ro", "-e", "FOREVERTAS_PARAKEET_SDK_DIR=/parakeet-sdk"] if pk_sdk else []),
        *(["-v", f"{sdk}:/voice-sdk:ro", "-e", "FOREVERTAS_LOCAL_SPEECH_SDK_DIR=/voice-sdk"] if sdk else []),
        *(["-v", f"{module}:/voice-module/forevertas-voice.wasm:ro",
           "-e", "FOREVERTAS_VOICE_MODULE=/voice-module/forevertas-voice.wasm",
           "-e", f"FOREVERTAS_VOICE_MODULE_VERSION={module_version}"] if module else []),
        "-e", f"PARTS={parts}", "-e", f"JOBS={args.jobs}",
        "-e", f"CUDA_SM={','.join(str(sm) for sm in CONFIG['cuda']['sm'])}",
        "-e", f"CUDA_PTX={CONFIG['cuda']['ptx']}",
        "-e", f"HIP_GFX={';'.join(CONFIG['hip']['gfx'])}",
        "-e", f"SOURCE_DATE_EPOCH={epoch}", "-e", "APPIMAGE_EXTRACT_AND_RUN=1",
        *(["-e", f"CCACHE_MAXSIZE={os.environ['CCACHE_MAXSIZE']}"] if "CCACHE_MAXSIZE" in os.environ else []),
        tag, "bash", "/src/packaging/release/build-linux.sh"], check=True)
    # the interface key the Linux modules must carry
    abi = (cache / "build-linux" / "app" / "generated" / "forevertas_compute_abi.h")
    if abi.exists():
        shutil.copy2(abi, out / "linux" / "compute-abi.h")


# --- Windows -----------------------------------------------------------------

def local_windows() -> dict:
    """This computer's Windows builder, from release.local.json: {"host": "user@address", "sccache": "C:/..."}."""
    return json.loads(LOCAL.read_text()).get("windows", {}) if LOCAL.exists() else {}


def windows_host(args) -> str:
    host = args.windows_host or local_windows().get("host")
    if not host:
        raise SystemExit(f"no Windows builder: pass --windows-host or set windows.host in {LOCAL.name}")
    return host


def build_windows(args, epoch: int, out: Path, render: Path | None) -> None:
    cache = Path(args.cache).expanduser()
    host = windows_host(args)
    root = CONFIG["windows"]["root"]
    log(f"Windows on {host}: {' '.join(args.parts)}")
    sdk, voice_inputs = voice_sdk(args, "windows")
    pk_sdk, pk_inputs = parakeet_sdk(args, "windows")
    module, module_version = voice_module(args)
    bundle = cache / "windows-sources.tar"
    with tarfile.open(bundle, "w") as tar:
        tar.add(cache / "src", arcname="src")
        tar.add(cache / "validator", arcname="validator")
        tar.add(cache / "validator.git", arcname="validator.git")
        if pk_sdk:
            for name in pk_inputs:
                tar.add(pk_sdk/name,arcname="parakeet-sdk/"+name,recursive=False)
        if sdk:
            for name in voice_inputs:
                tar.add(sdk / name, arcname="voice-sdk/" + name, recursive=False)
        if module:
            tar.add(module, arcname="voice-module/forevertas-voice.wasm", recursive=False)
    ssh = ["ssh", "-o", "BatchMode=yes", host]
    subprocess.run([*ssh, f"New-Item -ItemType Directory -Force '{root}' | Out-Null"], check=True)
    subprocess.run(["scp", "-q", str(bundle), f"{host}:{root}/sources.tar"], check=True)
    subprocess.run(["scp", "-q", str(RELEASE / "build-windows.ps1"), f"{host}:{root}/build-windows.ps1"], check=True)
    subprocess.run([*ssh, f"if (Test-Path '{root}/extra') {{ Remove-Item -Recurse -Force '{root}/extra' }}"],
                   check=True)
    if render is not None:
        # the In-game render module and its DLLs, beside the app (licenses/: theirs)
        subprocess.run(["scp", "-q", "-r", str(render), f"{host}:{root}/extra"], check=True)
    sm = ",".join(str(value) for value in CONFIG["cuda"]["sm"])
    gfx = ";".join(CONFIG["hip"]["gfx"])
    subprocess.run([*ssh, f"powershell -NoProfile -ExecutionPolicy Bypass -File '{root}/build-windows.ps1' "
                          f"-Root '{root}' -Parts '{' '.join(args.parts)}' -CudaSm '{sm}' "
                          f"-CudaPtx {CONFIG['cuda']['ptx']} -HipGfx '{gfx}' -SourceDateEpoch {epoch} "
                          f"-VcpkgCommit {CONFIG['windows']['vcpkg_commit']} -ValidatorPin {validator_pin()}"
                          + (" -WithVoice" if sdk else "")
                          + (f" -VoiceModuleVersion '{module_version}'" if module else "")
                          + (f" -Sccache '{local_windows()['sccache']}'" if local_windows().get("sccache") else "")],
                   check=True)
    target = out / "windows"
    shutil.rmtree(target, ignore_errors=True)
    out.mkdir(parents=True, exist_ok=True)
    subprocess.run(["scp", "-q", "-r", f"{host}:{root}/out/windows", str(out)], check=True)


def build(args) -> None:
    epoch = prepare_sources(args)
    out = dist_dir(args)
    started = time.time()
    render = render_module(args, [system for system in args.os if system in RENDER_MODULE_SYSTEMS]) \
        if "app" in args.parts else {}
    if "linux" in args.os:
        build_linux(args, epoch, out, render.get("linux"))
        if "app" in args.parts:
            record_render_module(out, "linux", render.get("linux"))
    if "windows" in args.os:
        build_windows(args, epoch, out, render.get("windows"))
        if "app" in args.parts:
            record_render_module(out, "windows", render.get("windows"))
    log(f"built in {time.time() - started:.0f} s; checking")
    check(args)


# --- catalog and checks ------------------------------------------------------

def app_asset(platform: str) -> str:
    return (f"ForeverTAS-{version()}-linux-universal-x86_64.AppImage" if platform == "linux"
            else f"ForeverTAS-{version()}-windows-universal-x86_64-Setup.exe")


def modules(out: Path, platform: str) -> list[dict]:
    entries = []
    for listing in sorted((out / platform / "compute").glob("*/modules.json")):
        for entry in json.loads(listing.read_text()):
            entry["path"] = listing.parent / entry["file"]
            entries.append(entry)
    return entries


def catalog(out: Path) -> dict:
    """updates.json: schema 1 for apps up to 0.2.7 (the app is its "universal"
    asset), plus "compute", the GPU modules per platform."""
    repository = CONFIG["repository"]
    assets, compute = [], {}
    for platform in ("linux", "windows"):
        app = out / platform / app_asset(platform)
        if app.exists():
            assets.append({"name": app.name, "sha256": sha256(app)})
        compute[platform] = [
            {key: value for key, value in entry.items() if key not in ("path", "file", "size")} |
            {"url": f"https://github.com/{repository}/releases/download/"
                    f"{CONFIG['compute_release']}/{entry['file']}",
             "size": entry["size"]}
            for entry in modules(out, platform)]
    return {"schema": 1, "version": version(),
            "release_url": f"https://github.com/{repository}/releases/tag/v{version()}",
            "assets": assets, "compute": compute}


def render_module_shipped(out: Path, platform: str) -> str | None:
    """The render module commit the platform's app ships, or None."""
    marker = out / platform / "render-module"
    text = marker.read_text().strip() if marker.exists() else "none"
    return None if text == "none" else text[:10]


def render_module_unpinned(out: Path, platform: str, pin: str) -> list[str]:
    """A shipped render module must be the one of ForeverViewer's pin."""
    marker = out / platform / "render-module"
    shipped = marker.read_text().strip() if marker.exists() else "none"
    if shipped in ("none", pin):
        return []
    return [f"{platform}: the app ships the render module of ForeverViewer {shipped}, "
            f"not of the pinned {pin} (cmake/RenderModule.cmake)"]


def interface_key(out: Path, platform: str) -> str | None:
    header = out / platform / "compute-abi.h"
    if not header.exists():
        return None
    return re.search(r'kComputeAbi\[\] = "([0-9a-f]+)"', header.read_text()).group(1)


def missing_modules(platform: str, entries: list[dict], parts: list[str]) -> list[str]:
    """One module per configured CUDA generation and one HIP module, found by backend and generation: ids name
    the module's content (compute_modules.content_id), so they are not known in advance."""
    expected = ({("cuda", sm) for sm in CONFIG["cuda"]["sm"]} if "cuda" in parts else set()) | \
               ({("hip", 0)} if "hip" in parts else set())
    present = {(entry.get("backend"), int(entry.get("sm", 0)) if entry.get("backend") == "cuda" else 0)
               for entry in entries}
    missing = sorted(expected - present)
    names = [f"cuda-sm{sm}" if backend == "cuda" else backend for backend, sm in missing]
    return [f"{platform}: no module for {', '.join(names)}"] if names else []


def check_required_render_pin(out: Path, systems: list[str], expected: str) -> list[str]:
    """Gate an integration milestone on the complete, externally nominated merge SHA."""
    if not re.fullmatch(r"[a-f0-9]{40}", expected):
        return ["--expected-render-pin requires the full lowercase 40-character commit"]
    if not systems or set(systems) - {"linux", "windows"}:
        return ["pass linux and/or windows to --os"]
    problems = []
    for system in systems:
        app = out / system / app_asset(system)
        if not app.is_file() or app.stat().st_size == 0:
            problems.append(f"{system}: expected packaged app is missing or empty")
        marker = out / system / "render-module"
        if not marker.is_file() or marker.read_text().strip() != expected:
            problems.append(f"{system}: the recorded renderer is not the nominated full merge {expected}")
    return problems


def check(args) -> None:
    out = dist_dir(args)
    pin = getattr(args, "expected_render_pin", None)
    if pin is not None:
        failures = check_required_render_pin(out, args.os, pin)
        if failures:
            raise SystemExit("\n".join(failures))
    problems = []
    for platform in ("linux", "windows"):
        if not (out / platform).exists():
            continue
        app = out / platform / app_asset(platform)
        entries = modules(out, platform)
        key = interface_key(out, platform)
        if not app.exists() and "app" in args.parts:
            problems.append(f"{platform}: no app ({app.name})")
        for entry in entries:
            if sha256(entry["path"]) != entry["sha256"]:
                problems.append(f"{entry['file']}: does not match its hash")
            if key and entry["abi"] != key:
                problems.append(f"{entry['file']}: made for another app (key {entry['abi']}, app {key})")
        problems += missing_modules(platform, entries, args.parts)
        problems += render_module_unpinned(out, platform, viewer_pin()[1])
        log(f"{platform}: app {'present' if app.exists() else 'MISSING'}, {len(entries)} modules, "
            f"{sum(entry['size'] for entry in entries) / 1e6:.0f} MB of modules, "
            f"render module {render_module_shipped(out, platform) or 'none'}")
    if "linux" in args.os and (out / "linux" / app_asset("linux")).exists():
        problems += check_linux_modules(args, out)
    if "windows" in args.os and (out / "windows").exists():
        problems += check_windows_modules(args, out)
    if problems:
        for problem in problems:
            log(f"PROBLEM: {problem}")
        raise SystemExit(1)
    (out / "updates.json").write_text(json.dumps(catalog(out), indent=1) + "\n")
    notes = release_notes()
    if notes:
        (out / "notes.md").write_text(notes)
    else:
        log(f"CHANGELOG.md has no section for {version()}: the release will have no notes")
    log(f"all good: {out}")


def release_notes() -> str:
    """This version's section of CHANGELOG.md, with the download links."""
    text = (ROOT / "CHANGELOG.md").read_text()
    match = re.search(rf"^## {re.escape(version())}\s*$(.*?)(?=^## |\Z)", text, re.M | re.S)
    if not match:
        return ""
    repository = CONFIG["repository"]
    downloads = (f"## Downloads\n\n"
                 f"- **Windows:** [the installer](https://github.com/{repository}/releases/download/v{version()}/ForeverTAS-Windows-Setup.exe)\n"
                 f"- **Linux:** [the AppImage](https://github.com/{repository}/releases/download/v{version()}/ForeverTAS-Linux.AppImage)\n\n"
                 "Installed ForeverTAS updates itself, and installs the GPU support for your graphics card.\n\n"
                 "To search on Google Colab's GPU (or lend it to a group, or the public pool): "
                 f"[open the notebook in Colab](https://colab.research.google.com/github/{repository}/blob/v{version()}/worker/colab.ipynb).\n")
    return f"# ForeverTAS {version()}\n\n{downloads}{match.group(1).rstrip()}\n"


def native_render_api() -> int:
    text = (ROOT / "src/viewer/render_module_api.h").read_text()
    matches = re.findall(r"^#define\s+FTRM_API_VERSION\s+([1-9]\d*)\s*$", text, re.M)
    if len(matches) != 1:
        raise ValueError("the release host does not declare one render module API")
    return int(matches[0])


def clean_probe_problems(output: str, expected: list[str], returncode: int, render_api: int | None = None) -> list[str]:
    """Require one completed check per requested artifact, not just a count."""
    problems = []
    if returncode:
        problems.append(f"the clean-system check process exited {returncode}")
    records = re.findall(r"^@@ (\S+)\n((?:(?!^@@ ).)*?)^@@ exit (\d+)[ \t]*$", output, re.M | re.S)
    names = [name for name, _, _ in records]
    if names != expected:
        problems.append(f"unexpected clean-system checks: expected {expected!r}, got {names!r}")
    for name, text, code in records:
        if name == "local-voice-not-installed":
            if code != "1" or "local voice: Moonshine runtime ready; model not installed" not in text.splitlines():
                problems.append("local voice: fresh install did not confirm healthy runtime with optional model absent")
            continue
        if name == "voice-module":
            version = json.loads((RELEASE / "voice-module.json").read_text()).get("version")
            if version and (code != "0" or not any(re.fullmatch(rf"voice module: {re.escape(version)} ready \(\d+ self-test cases, max fuel \d+\)", line)
                                                   for line in text.splitlines())):
                problems.append(f"voice-module: the bundled module {version} did not load and pass its self-test: {text.strip()[-400:]}")
            if not version and (code != "1" or "voice module: none bundled" not in text.splitlines()):
                problems.append(f"voice-module: expected no bundled module: {text.strip()[-400:]}")
            continue
        if name == "capabilities" and code == "0" and not re.search(r"^capabilities: \d+, surface [0-9a-f]{16}$", text, re.M):
            problems.append(f"capabilities: the export did not report its surface: {text.strip()[-400:]}")
        if code != "0":
            problems.append(f"{name}: the app could not load it: {text.strip()[-400:]}")
        elif name == "render-module" and render_api is not None and not any(
                re.fullmatch(rf"render module: .+, API {render_api}(?:, video export)?", line)
                for line in text.splitlines()):
            problems.append(f"render-module: app did not confirm the expected native API {render_api}")
        elif name == "local-voice" and "local voice: Moonshine Small English decoder ready" not in text.splitlines():
            problems.append("local-voice: app exited successfully without confirming the verified Moonshine decoder")
    return problems


def check_linux_modules(args, out: Path) -> list[str]:
    """Each module loaded by the shipped AppImage in a clean system: no CUDA,
    no ROCm, nothing a user would not have. On this computer too, with a
    search, for the modules its GPU runs (--packs/--replay)."""
    container = engine()
    tag = image(container, RELEASE / "linux-check.Dockerfile", "forevertas-linux-check")
    app = out / "linux" / app_asset("linux")
    problems = []
    entries = modules(out, "linux")
    with tempfile.TemporaryDirectory() as extracted:
        # the AppImage unpacked once; one container checks every module
        subprocess.run([str(app), "--appimage-extract"], cwd=extracted, check=True, capture_output=True)
        script = "".join(
                f'echo "@@ {entry["file"]}"; /app/AppRun --check-compute-module /compute/{entry["path"].relative_to(out / "linux" / "compute")}; echo "@@ exit $?"\n'
                for entry in entries)
        render = render_module_shipped(out, "linux")
        if render:
            script += 'echo "@@ render-module"; timeout 60s /app/AppRun --check-render-module; echo "@@ exit $?"\n'
        script += 'echo "@@ local-voice-not-installed"; timeout 60s /app/AppRun --check-local-voice; echo "@@ exit $?"\n'
        script += 'echo "@@ voice-module"; timeout 60s /app/AppRun --check-voice-module; echo "@@ exit $?"\n'
        script += 'echo "@@ capabilities"; timeout 60s /app/AppRun --export-capabilities /tmp/capabilities.json; echo "@@ exit $?"\n'
        expected = [entry["file"] for entry in entries] + (["render-module"] if render else []) + \
                   ["local-voice-not-installed", "voice-module", "capabilities"]
        result = subprocess.run([
                container, "run", "--rm", "--network", "none", *user_args(container),
                "-v", f"{extracted}/squashfs-root:/app:ro", "-v", f"{out / 'linux' / 'compute'}:/compute:ro",
                "-e", "QT_QPA_PLATFORM=offscreen", tag, "bash", "-c", script],
                text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        problems.extend(clean_probe_problems(result.stdout, expected, result.returncode, native_render_api() if render else None))
        if not problems:
            log(f"Linux passed all {len(expected)} clean-system checks, including the absent-model state with healthy speech engine, "
                "the bundled voice module's self-test and the capabilities export")
        licenses = Path(extracted) / "squashfs-root/usr/share/doc/ForeverTAS/licenses/render-module"
        if render and not any(licenses.glob("*.txt")):
            problems.append("the AppImage ships the render module without its libraries' licenses")
        prefix = Path(extracted) / "squashfs-root/usr"
        speech = subprocess.run([sys.executable, "-I", str(RELEASE / "voice_payload.py"), "appimage", str(prefix)],
                                text=True, capture_output=True)
        if speech.returncode:
            problems.append(f"the AppImage speech payload did not verify: {speech.stderr.strip()[-600:]}")
        if args.packs and args.replay:
            searched = 0
            for entry in entries:
                result = subprocess.run(
                        [f"{extracted}/squashfs-root/AppRun", "--check-compute-module", str(entry["path"]),
                         args.packs, args.replay],
                        text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
                if result.returncode == 3:
                    continue   # not this GPU's module
                searched += 1
                log(f"  {result.stdout.strip()}")
                if result.returncode != 0:
                    problems.append(f"{entry['file']}: search on this GPU: {result.stdout.strip()[-400:]}")
            log(f"searches on this computer's GPU: {searched}")
    return problems


def check_windows_modules(args, out: Path) -> list[str]:
    host = windows_host(args)
    root = CONFIG["windows"]["root"]
    result = subprocess.run(
            ["ssh", "-o", "BatchMode=yes", host,
             f"powershell -NoProfile -ExecutionPolicy Bypass -File '{root}/build-windows.ps1' -Root '{root}' -Check"
             + (" -ExpectRenderModule" if render_module_shipped(out, "windows") else "")
             + (f" -VoiceModuleVersion '{version}'"
                if (version := json.loads((RELEASE / "voice-module.json").read_text()).get("version")) else "")],
            text=True, capture_output=True)
    print(result.stdout.strip())
    return [] if result.returncode == 0 else [f"Windows module check: {result.stderr.strip()[-400:]}"]


# --- publish -----------------------------------------------------------------

def publish(args) -> None:
    if not (ROOT / "packaging" / "voice" / "voice-index.pub").is_file():
        raise SystemExit("no voice module key: run packaging/voice/voice-sign.py keygen on the signing computer "
                         "and commit the public key it prints as packaging/voice/voice-index.pub")
    out = dist_dir(args)
    tag = f"v{version()}"
    repository = CONFIG["repository"]
    modules_release = CONFIG["compute_release"]
    updates = out / "updates.json"
    if not updates.exists():
        raise SystemExit("run release.py check first (it writes updates.json)")
    if json.loads(updates.read_text()) != catalog(out):
        raise SystemExit("updates.json does not list what is in the release folder (apps or GPU modules "
                         "added after the last check): run release.py check again")
    for platform in ("linux", "windows"):
        if not render_module_shipped(out, platform):
            raise SystemExit(f"the {platform} app was built without the render module (a test build): "
                             "a release ships it")
    if run(["git", "-C", str(ROOT), "rev-parse", "HEAD"]).strip() != \
            run(["git", "-C", str(ROOT), "rev-parse", f"{tag}^{{commit}}"]).strip():
        raise SystemExit(f"{tag} is not HEAD: tag the commit that was built")
    gh = ["gh", "-R", repository]
    hosted = set()
    listing = subprocess.run([*gh, "release", "view", modules_release, "--json", "assets"],
                             text=True, capture_output=True)
    if listing.returncode == 0:
        hosted = {asset["name"] for asset in json.loads(listing.stdout)["assets"]}
    new_modules = [entry["path"] for platform in ("linux", "windows")
                   for entry in modules(out, platform) if entry["file"] not in hosted]
    apps = [out / platform / app_asset(platform) for platform in ("linux", "windows")]
    # the worker kit (docs/REMOTE.md): what a notebook, a server or a container fetches from the release
    kit = [ROOT / "worker" / "forevertas_worker.py", ROOT / "worker" / "colab.ipynb", ROOT / "worker" / "kaggle.ipynb"]
    print(f"{tag}: {len(apps)} apps, updates.json, the worker kit; {len(new_modules)} new GPU modules "
          f"({sum(path.stat().st_size for path in new_modules) / 1e6:.0f} MB) for {modules_release}")
    if args.dry_run or input("publish? [y/N] ").strip().lower() != "y":
        return
    if listing.returncode != 0:
        # never "latest": updates.json is read from the latest release
        subprocess.run([*gh, "release", "create", modules_release, "--prerelease", "--latest=false",
                        "--title", "GPU modules", "--notes",
                        "GPU modules ForeverTAS downloads for your graphics card. Nothing to download here."],
                       check=True)
    if new_modules:
        subprocess.run([*gh, "release", "upload", modules_release, *map(str, new_modules)], check=True)
    with tempfile.TemporaryDirectory() as stable:
        copies = [Path(stable) / "ForeverTAS-Linux.AppImage", Path(stable) / "ForeverTAS-Windows-Setup.exe"]
        for source, copy in zip(apps, copies):
            shutil.copy2(source, copy)
        subprocess.run([*gh, "release", "create", tag, "--draft", "--title", f"ForeverTAS {version()}",
                        "--notes-file", str(out / "notes.md") if (out / "notes.md").exists() else "/dev/null",
                        *map(str, apps), *map(str, copies), str(updates), *map(str, kit)], check=True)
    print(f"{tag} is a draft: check it on GitHub, then publish it there")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("command", choices=("build", "check", "publish", "render-module"))
    parser.add_argument("--os", default="linux,windows", type=lambda text: text.split(","))
    parser.add_argument("--parts", default="app,cuda,hip", type=lambda text: text.split(","))
    parser.add_argument("--validator", default=str(ROOT.parent / "ForeverValidator"),
                        help="a ForeverValidator git repository with the pinned commit")
    parser.add_argument("--cache", default="~/.cache/forevertas-release")
    parser.add_argument("--dist", default=str(ROOT / "dist"))
    parser.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    parser.add_argument("--windows-host")
    for system in ("linux", "windows"):
        parser.add_argument(f"--{system}-parakeet-sdk", type=Path, help="pinned CPU speech SDK from prepare_parakeet.py")
        parser.add_argument(f"--{system}-voice-sdk", type=Path,
                            help=f"prepared {system} native speech SDK (runtime and header only, no weights; prepare_voice.py)")
    parser.add_argument("--voice-module", help="the bundled voice module (.wasm) voice-module.json pins")
    parser.add_argument("--allow-dirty", action="store_true")
    parser.add_argument("--packs", help="check: a Packs folder, to search on this computer's GPU")
    parser.add_argument("--replay", help="check: a replay for that search")
    parser.add_argument("--dry-run", action="store_true")
    parser.add_argument("--expected-render-pin", metavar="FULL_SHA",
                        help="check: require every requested platform's app and exact recorded renderer commit")
    parser.add_argument("--without-render-module", action="store_true",
                        help="a test build without the In-game render module (publish refuses it)")
    args = parser.parse_args()
    {"build": build, "check": check, "publish": publish, "render-module": build_render_module}[args.command](args)


if __name__ == "__main__":
    sys.exit(main())
