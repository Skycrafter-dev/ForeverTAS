#!/usr/bin/env python3
"""The release tools (packaging/release): relinking a module per GPU
generation (Unix and Windows link lines), reproducible module bundles, and
updates.json."""

from __future__ import annotations

import importlib.util
import json
import os
import shlex
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

RELEASE = Path(__file__).resolve().parents[1] / "packaging" / "release"


def load(name: str):
    spec = importlib.util.spec_from_file_location(name, RELEASE / f"{name}.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


compute_modules = load("compute_modules")
verify_hip_targets = load("verify_hip_targets")
release = load("release")

# Run through the same shell as the real link command. Python often lives
# under "Program Files" on Windows.
PYTHON = subprocess.list2cmdline([sys.executable]) if os.name == "nt" else shlex.quote(sys.executable)
AR = shutil.which("ar") or shutil.which("llvm-ar")

# a "linker" that writes what it was given into its output
FAKE_LINK = """
import sys
from pathlib import Path
args = sys.argv[1:]
lines = []
for arg in args:
    lines.append(arg)
    if arg.startswith("@"):
        lines += Path(arg[1:]).read_text().split()
out = next(a[5:] for a in args if a.lower().startswith("/out:")) if any(
    a.lower().startswith("/out:") for a in args) else args[args.index("-o") + 1]
Path(out).write_text("\\n".join(lines))
"""


class Relink(unittest.TestCase):
    def setUp(self):
        self.build = Path(tempfile.mkdtemp())
        (self.build / "link.py").write_text(FAKE_LINK)
        self.addCleanup(shutil.rmtree, self.build)

    def test_unix_link_line(self):
        command = f"{PYTHON} link.py -shared -o forevertas-compute-cuda.so lib/libfv.a lib/libhost.a"
        output = self.build / "sm86" / "forevertas-compute-cuda.so"
        output.parent.mkdir()
        compute_modules.relink(self.build, command, {"lib/libfv.a": "/pruned/sm86/libfv.a"}, output)
        linked = output.read_text().split()
        self.assertIn("/pruned/sm86/libfv.a", linked)
        self.assertNotIn("lib/libfv.a", linked)
        self.assertIn("lib/libhost.a", linked)

    def test_windows_link_line_with_response_file(self):
        (self.build / "CMakeFiles").mkdir()
        (self.build / "CMakeFiles" / "module.rsp").write_text("fv\\core.lib host.lib\n")
        command = (f"{PYTHON} link.py /nologo @CMakeFiles/module.rsp "
                   "/out:forevertas-compute-cuda.dll /implib:forevertas-compute-cuda.lib "
                   "/pdb:forevertas-compute-cuda.pdb /dll")
        output = self.build / "sm86" / "forevertas-compute-cuda.dll"
        output.parent.mkdir()
        compute_modules.relink(self.build, command, {"fv\\core.lib": "C:/pruned/sm86/core.lib"}, output)
        linked = output.read_text().split()
        self.assertIn("C:/pruned/sm86/core.lib", linked)
        self.assertNotIn("fv\\core.lib", linked)
        self.assertIn(f"/implib:{output.with_suffix('.lib')}", linked)
        self.assertIn(f"/pdb:{output.with_suffix('.pdb')}", linked)
        # the original response file is untouched (other generations use it)
        self.assertIn("fv\\core.lib", (self.build / "CMakeFiles" / "module.rsp").read_text())


@unittest.skipUnless(AR, "no ar or llvm-ar")
class ArchiveMembers(unittest.TestCase):
    def test_members_in_order_with_long_names(self):
        with tempfile.TemporaryDirectory() as root:
            root = Path(root)
            names = ["a.o", "a_rather_long_member_name.cu.o", "b.o"]
            for index, name in enumerate(names):
                (root / name).write_bytes(bytes([index]) * (index + 3))
            subprocess.run([AR, "rcs", "lib.a", *names], cwd=root, check=True)
            members = compute_modules.archive_members(root / "lib.a")
            self.assertEqual([name for name, _ in members], names)
            self.assertEqual([body for _, body in members], [(root / n).read_bytes() for n in names])


@unittest.skipUnless(shutil.which("zstd") or importlib.util.find_spec("zstandard"), "no zstd")
class Bundle(unittest.TestCase):
    def test_same_content_same_name(self):
        with tempfile.TemporaryDirectory() as root:
            folder = Path(root) / "module"
            folder.mkdir()
            (folder / "forevertas-compute-cuda.so").write_bytes(b"\x7fELF" + bytes(4096))
            (folder / "module.json").write_text('{"id": "cuda-sm86"}\n')
            first, first_sha = compute_modules.bundle(folder, Path(root), "m")
            again = Path(root) / "again"
            again.mkdir()
            second, second_sha = compute_modules.bundle(folder, again, "m")
            self.assertEqual(first.name, second.name)
            self.assertEqual(first_sha, second_sha)
            (folder / "module.json").write_text('{"id": "cuda-sm89"}\n')
            third, _ = compute_modules.bundle(folder, again, "m")
            self.assertNotEqual(first.name, third.name)


class OfflineSpeech(unittest.TestCase):
    def setUp(self):
        from unittest.mock import patch
        self.sdk = Path(tempfile.mkdtemp()).resolve()
        self.addCleanup(shutil.rmtree, self.sdk)
        header="mse.h"
        for name in (header,"libmse.so","mse.dll","owner.wav","weights.ort"):
            (self.sdk / name).write_bytes(name.encode())
        self.spec={"headerName":header,"header":release.sha256(self.sdk/header)}
        for os,items in [("linux",["libmse.so"]),("windows",["mse.dll"])]:
            self.spec[os]={n:release.sha256(self.sdk/n) for n in items}
        (self.sdk / "voice.json").write_text(json.dumps(self.spec))
        patcher = patch.object(release, "RELEASE", self.sdk)
        patcher.start()
        self.addCleanup(patcher.stop)
        self.args = release.argparse.Namespace(parts=["app"], linux_voice_sdk=self.sdk, windows_voice_sdk=self.sdk)

    def test_only_selected_runtime_and_header(self):
        for os_name in ("windows","linux"):
            folder, files = release.voice_sdk(self.args, os_name)
            self.assertEqual(folder,self.sdk)
            self.assertEqual(set(files),{self.spec["headerName"],*self.spec[os_name]})
        self.args.parts=["cuda"]
        self.assertEqual(release.voice_sdk(self.args,"windows"),(None,[]))

    def test_release_app_requires_speech(self):
        for os_name in ("windows", "linux"):
            with self.assertRaisesRegex(SystemExit, f"--{os_name}-voice-sdk"):
                release.voice_sdk(release.argparse.Namespace(parts=["app"]), os_name)

    def test_wrong_runtime_rejected(self):
        (self.sdk/"libmse.so").write_bytes(b"bad")
        with self.assertRaisesRegex(SystemExit,"voice file"): release.voice_sdk(self.args,"linux")

    def test_absent_engine_rejected(self):
        (self.sdk/"mse.dll").unlink()
        with self.assertRaisesRegex(SystemExit,"voice file"): release.voice_sdk(self.args,"windows")


class CleanProbeResults(unittest.TestCase):
    def problems(self, text, code=0):
        return release.clean_probe_problems(text, ["render-module", "local-voice"], code)

    render = "@@ render-module\nrenderer ready\n@@ exit 0\n"
    ready = "local voice: Moonshine Small English decoder ready"

    def test_exact_decoder_line_with_extra_diagnostics(self):
        self.assertEqual(self.problems(self.render + "@@ local-voice\nlocale warning\n" +
            self.ready + "\n@@ exit 0\n"), [])

    def test_healthy_decoder_absent_model_is_a_distinct_state(self):
        label="local-voice-not-installed";line="local voice: Moonshine runtime ready; model not installed"
        for msg,code,ok in [(line,1,True),(line,0,False),(self.ready,0,False),("lib missing",1,False),("",1,False)]:
            rec=f"@@ {label}\n{msg}\n@@ exit {code}\n"
            self.assertEqual(not release.clean_probe_problems(rec,[label],0),ok)

    def test_exact_native_renderer_abi_response(self):
        for text, expected in (("", False), ("old module", False), ("render module: Stadium, API 3", False),
                               ("render module: Stadium, API 40", False), ("render module: Stadium, API 4 bogus", False),
                               ("render module: Stadium, API 4", True), ("render module: Stadium, API 4, video export", True)):
            with self.subTest(text=text):
                record = "@@ render-module\n" + text + "\n@@ exit 0\n"
                self.assertEqual(not release.clean_probe_problems(record, ["render-module"], 0, 4), expected)

    def test_silent_or_unrelated_success_is_not_decoder_proof(self):
        for report in ("", "other backend ready", self.ready + " (not really)"):
            with self.subTest(report=report):
                self.assertTrue(self.problems(self.render + "@@ local-voice\n" + report +
                    "\n@@ exit 0\n"))

    def test_missing_duplicate_truncated_and_container_failure(self):
        valid = self.render + "@@ local-voice\n" + self.ready + "\n@@ exit 0\n"
        for output, code in ((self.render*2, 0), (valid, 137), (valid[:-5], 0),
                             (self.render.replace("@@ exit 0\n", "") + valid[len(self.render):], 0),
                             (valid.replace(self.ready + "\n@@ exit 0", self.ready + "\n@@ exit 1"), 0)):
            with self.subTest(code=code, output=output):
                self.assertTrue(self.problems(output, code))


class ExactRenderFreeze(unittest.TestCase):
    def test_explicit_freeze_requires_both_packages_and_full_matching_commits(self):
        pin = "f"*40
        with tempfile.TemporaryDirectory() as root:
            out = Path(root)
            linux = out / "linux"
            linux.mkdir()
            (linux / release.app_asset("linux")).write_bytes(b"packaged app")
            (linux / "render-module").write_text(pin + "\n")
            self.assertEqual(release.check_required_render_pin(out, ["linux"], pin), [])
            self.assertTrue(release.check_required_render_pin(out, ["linux"], pin[:10]))
            self.assertTrue(release.check_required_render_pin(out, ["linux", "windows"], pin))
            windows = out / "windows"
            windows.mkdir()
            app = windows / release.app_asset("windows")
            marker = windows / "render-module"
            app.write_bytes(b"")
            marker.write_text(pin)
            self.assertTrue(release.check_required_render_pin(out, ["windows"], pin))
            app.write_bytes(b"installer")
            for old in ("none", pin[:10], pin[:10]+"a"*30):
                marker.write_text(old)
                self.assertTrue(release.check_required_render_pin(out, ["linux", "windows"], pin))
            marker.write_text(pin)
            self.assertEqual(release.check_required_render_pin(out, ["linux", "windows"], pin), [])


class HipScratchSizes(unittest.TestCase):
    """verify_hip_targets.py: AMD scratch sizes that reset or slowed a card (ForeverValidator's ScratchSizeSafe)."""

    def verdict(self, size, wave=32, **more):
        return verify_hip_targets.scratch_verdict({".private_segment_fixed_size": size, ".wavefront_size": wave, **more})

    def test_safe(self):
        for size in (0, 16, 21376 + 16, 13088, 68512):
            self.assertEqual(self.verdict(size), "", size)

    def test_unsafe(self):
        # exact physics' kernels as 0.5.1 shipped them: gfx10.3, gfx1100, gfx12, Windows gfx1100; and one that was 768
        for size in (13056, 68864, 13040, 12928, 68480, 12272, 12288, 68848, 768):
            self.assertIn(f"{size} bytes a thread", self.verdict(size), size)
        self.assertNotEqual(self.verdict(64, wave=64), "")

    def test_unknown_is_unsafe(self):
        self.assertIn("dynamic stack", self.verdict(528, **{".uses_dynamic_stack": True}))
        self.assertNotEqual(self.verdict(None), "")
        self.assertNotEqual(self.verdict(528, wave=None), "")


class ShippedVoiceFiles(unittest.TestCase):
    def setUp(self):
        self.tool=load("voice_payload");self.tmp=tempfile.TemporaryDirectory();self.addCleanup(self.tmp.cleanup)
        self.root=Path(self.tmp.name)/"Install folder";self.root.mkdir()
        self.src=Path(self.tmp.name)/"source notices"; self.src.mkdir()
        self.s={"linux":{},"windows":{},"licenses":{},"runtimeDir":"mse"}
        import hashlib
        h=lambda b:hashlib.sha256(b).hexdigest()
        for os,files in [("linux",["libmse.so"]),("windows",["mse.dll"])]:
            self.s[os]={n:h(n.encode()) for n in files}
        for n in ["MIT.txt","ThirdParty.txt"]:
            (self.src/n).write_bytes(n.encode());self.s["licenses"][n]=h(n.encode())

    def _parakeet_fixture(self):
        import hashlib
        h=lambda s:hashlib.sha256(s.encode()).hexdigest()
        self.pk={"linux":{"libsherpa-onnx-c-api.so":h("libsherpa-onnx-c-api.so"),"libonnxruntime.so":h("libonnxruntime.so")},
                 "windows":{"sherpa-onnx-c-api.dll":h("sherpa-onnx-c-api.dll"),"onnxruntime.dll":h("onnxruntime.dll")},
                 "licenses":{"NOTICE.txt":h("NOTICE.txt")}}
        defs=Path(self.tmp.name)/"test release definitions";defs.mkdir(exist_ok=True)
        (defs/"parakeet-runtime.json").write_text(json.dumps(self.pk))
        self.tool.RELEASE=defs

    def prepare(self,layout):
        self._parakeet_fixture()
        self.layout=layout;win=layout=="windows"
        self.runtime=self.root/("voice" if win else "bin/voice")/"mse"
        self.runtime.mkdir(parents=True,exist_ok=True)
        for n in self.s["windows" if win else "linux"]:(self.runtime/n).write_bytes(n.encode())
        self.notices=self.root/("licenses/voice" if win else "share/doc/ForeverTAS/licenses/voice")
        self.notices.mkdir(parents=True,exist_ok=True)
        for n in self.s["licenses"]:shutil.copyfile(self.src/n,self.notices/n)
        pk=self.runtime.parent/"parakeet";pk.mkdir(exist_ok=True)
        helper=pk/("forevertas-parakeet-worker.exe" if win else "forevertas-parakeet-worker")
        helper.write_bytes(b"MZworker" if win else bytes([127])+b"ELFworker")
        for n in self.pk["windows" if win else "linux"]:(pk/n).write_bytes(n.encode())
        nroot=self.notices.parent/"parakeet";nroot.mkdir(exist_ok=True)
        for n in self.pk["licenses"]:(nroot/n).write_bytes(n.encode())

    def test_exact_parakeet_payload_and_licenses(self):
        self.prepare("windows")
        pk=self.runtime.parent/"parakeet"
        for p in (pk/"onnxruntime.dll",pk/"forevertas-parakeet-worker.exe",self.notices.parent/"parakeet/NOTICE.txt"):
            data=p.read_bytes()
            p.unlink();self.assertTrue(self.problems());p.write_bytes(b"wrong");self.assertTrue(self.problems());p.write_bytes(data)
        for p in (self.root/"onnxruntime.dll",pk/"extra.dll",pk/"model.onnx"):
            p.write_bytes(b"unwanted");self.assertTrue(self.problems());p.unlink()
        self.assertEqual(self.problems(),[])
    # (these fixtures ship no bundled voice module; BundledVoiceModule checks that part)
    def problems(self):return self.tool.verify(self.root,self.layout,self.s,self.src,{"version":""})
    def test_all_layouts(self):
        for layout in ("linux-stage","appimage","windows"):
            with self.subTest(layout=layout):
                self.prepare(layout);self.assertEqual(self.problems(),[])
                shutil.rmtree(self.root);self.root.mkdir()
    def test_changed_binary_or_notice(self):
        self.prepare("windows")
        for p in (self.runtime/"mse.dll",self.notices/"MIT.txt"):
            data=p.read_bytes();p.write_bytes(data+b"!");self.assertTrue(self.problems());p.write_bytes(data)
    def test_weights_old_engine_and_private_payload(self):
        self.prepare("appimage")
        for p in (self.root/"encoder.ort",self.root/"libvosk.so",self.runtime/"private.wav",self.root/"libmse.so",
                  self.root/"libmoonshine.so",self.runtime/"onnxruntime.dll",self.root/"libonnxruntime-13ab8084.so.1"):
            p.write_bytes(b"fixture");self.assertTrue(self.problems());p.unlink()
    def test_unexpected_and_symlinked_directory(self):
        self.prepare("windows")
        (self.runtime/"empty").mkdir();self.assertTrue(self.problems());(self.runtime/"empty").rmdir()
        moved=self.root/"moved";self.runtime.rename(moved)
        try:self.runtime.symlink_to(moved,target_is_directory=True)
        except OSError:return  # account lacks symlink privilege; other assertions still ran
        self.assertTrue(self.problems())


class BundledVoiceModule(ShippedVoiceFiles):
    """voice/module/forevertas-voice.wasm: exactly the pinned module, or none at all."""
    def module(self, wasm=b"\0asm module"):
        import hashlib
        return {"version": "0.5.0-preview.1", "sha256": hashlib.sha256(wasm).hexdigest()}
    def place(self, data=b"\0asm module"):
        folder = self.runtime.parent / "module"; folder.mkdir(exist_ok=True)
        (folder / "forevertas-voice.wasm").write_bytes(data)
    def test_pinned_module_present(self):
        for layout in ("appimage", "windows"):
            with self.subTest(layout=layout):
                self.prepare(layout); self.place()
                self.assertEqual(self.tool.verify(self.root, layout, self.s, self.src, self.module()), [])
                shutil.rmtree(self.root); self.root.mkdir()
    def test_missing_or_changed_module(self):
        self.prepare("windows")
        self.assertTrue(self.tool.verify(self.root, "windows", self.s, self.src, self.module()))
        self.place(b"\0asm other")
        self.assertTrue(self.tool.verify(self.root, "windows", self.s, self.src, self.module()))
    def test_module_when_none_is_pinned(self):
        self.prepare("appimage"); self.place()
        self.assertTrue(self.tool.verify(self.root, "appimage", self.s, self.src, {"version": ""}))


class VoiceModuleRelease(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(); self.addCleanup(self.tmp.cleanup)
    def records(self, text, code):
        return f"@@ voice-module\n{text}\n@@ exit {code}\n"
    def test_clean_check_lines(self):
        version = json.loads((RELEASE / "voice-module.json").read_text()).get("version")
        good = (f"voice module: {version} ready (312 self-test cases, max fuel 4512345)", 0) if version else ("voice module: none bundled", 1)
        self.assertEqual(release.clean_probe_problems(self.records(*good), ["voice-module"], 0), [])
        for text, code in (("voice module: 9.9.9 ready (1 self-test cases, max fuel 1)", 0),
                           ("voice module: none bundled", 0), ("voice module: x refused: trap", 1), ("", 0)):
            if (text, code) == good:
                continue
            with self.subTest(text=text):
                self.assertTrue(release.clean_probe_problems(self.records(text, code), ["voice-module"], 0))
    def test_capabilities_line(self):
        ok = "@@ capabilities\ncapabilities: 516, surface 0123456789abcdef\n@@ exit 0\n"
        self.assertEqual(release.clean_probe_problems(ok, ["capabilities"], 0), [])
        self.assertTrue(release.clean_probe_problems("@@ capabilities\nwritten\n@@ exit 0\n", ["capabilities"], 0))
    def test_pinned_file_required(self):
        import hashlib
        wasm = Path(self.tmp.name) / "m.wasm"; wasm.write_bytes(b"\0asm module")
        spec = {"version": "0.5.0-preview.1", "sha256": hashlib.sha256(b"\0asm module").hexdigest()}
        args = type("A", (), {"parts": ["app"], "voice_module": str(wasm)})()
        real = (RELEASE / "voice-module.json").read_text()
        try:
            (RELEASE / "voice-module.json").write_text(json.dumps(spec))
            self.assertEqual(release.voice_module(args), (wasm.resolve(), "0.5.0-preview.1"))
            args.voice_module = None
            with self.assertRaisesRegex(SystemExit, "--voice-module"): release.voice_module(args)
            wasm.write_bytes(b"\0asm other"); args.voice_module = str(wasm)
            with self.assertRaisesRegex(SystemExit, "not the pinned"): release.voice_module(args)
        finally:
            (RELEASE / "voice-module.json").write_text(real)


class EngineSdk(unittest.TestCase):
    """prepare_voice.py stages only the pinned engine and header from the engine's package."""
    def setUp(self):
        import hashlib
        self.tool=load("prepare_voice");self.tmp=Path(tempfile.mkdtemp());self.addCleanup(shutil.rmtree,self.tmp)
        self.pkg=self.tmp/"mse-1.0.0"
        files={"include/mse.h":b"h","linux/libmse.so":b"so","windows/mse.dll":b"dll","include/extra.h":b"x"}
        for n,b in files.items():(self.pkg/n).parent.mkdir(parents=True,exist_ok=True);(self.pkg/n).write_bytes(b)
        d=lambda b:hashlib.sha256(b).hexdigest()
        (self.pkg/"SHA256SUMS").write_text("".join(f"{d(b)}  {n}\n" for n,b in files.items()))
        spec={"headerName":"mse.h","header":d(b"h"),"linux":{"libmse.so":d(b"so")},"windows":{"mse.dll":d(b"dll")}}
        (self.tmp/"voice.json").write_text(json.dumps(spec))
        from unittest.mock import patch
        real=Path
        self.addCleanup(patch.stopall)
        patch.object(self.tool,"__file__",str(self.tmp/"prepare_voice.py")).start()
    def test_stages_only_pinned_files(self):
        for system,lib in (("linux","libmse.so"),("windows","mse.dll")):
            out=self.tmp/("sdk-"+system);self.tool.prepare(system,self.pkg,out)
            self.assertEqual(sorted(p.name for p in out.iterdir()),sorted(["mse.h",lib]))
    def test_changed_engine_rejected(self):
        (self.pkg/"windows/mse.dll").write_bytes(b"tampered")
        with self.assertRaises(ValueError):self.tool.prepare("windows",self.pkg,self.tmp/"sdk")
        self.assertFalse((self.tmp/"sdk").exists())


class Catalog(unittest.TestCase):
    def test_apps_and_modules(self):
        with tempfile.TemporaryDirectory() as root:
            out = Path(root)
            linux = out / "linux"
            (linux / "compute" / "cuda").mkdir(parents=True)
            (linux / release.app_asset("linux")).write_bytes(b"app")
            module = linux / "compute" / "cuda" / "forevertas-compute-linux-cuda-sm86-0123.tar.zst"
            module.write_bytes(b"module")
            (linux / "compute" / "cuda" / "modules.json").write_text(json.dumps([{
                "id": "cuda-sm86", "backend": "cuda", "sm": 86, "ptx": False, "abi": "k",
                "file": module.name, "sha256": release.sha256(module), "size": 6}]))
            catalog = release.catalog(out)
            self.assertEqual(catalog["schema"], 1)
            self.assertEqual(catalog["assets"], [{"name": release.app_asset("linux"),
                                                  "sha256": release.sha256(linux / release.app_asset("linux"))}])
            entry = catalog["compute"]["linux"][0]
            self.assertEqual(entry["id"], "cuda-sm86")
            self.assertTrue(entry["url"].endswith(f"/releases/download/compute-modules/{module.name}"))
            self.assertNotIn("file", entry)
            self.assertEqual(catalog["compute"]["windows"], [])


class ContentIds(unittest.TestCase):
    """A module's id names its content, so a changed library always reinstalls (the app compares ids)."""

    def test_changed_library_gives_a_new_id(self):
        with tempfile.TemporaryDirectory() as root:
            library = Path(root) / "forevertas-compute-hip.so"
            library.write_bytes(b"built from one ForeverValidator")
            first = compute_modules.content_id("hip", library)
            self.assertEqual(first, compute_modules.content_id("hip", library))
            library.write_bytes(b"built from the next ForeverValidator")
            self.assertNotEqual(first, compute_modules.content_id("hip", library))
            self.assertRegex(first, r"^hip-[0-9a-f]{12}$")
            self.assertRegex(compute_modules.content_id("cuda-sm86", library), r"^cuda-sm86-[0-9a-f]{12}$")

    def test_missing_modules_found_by_backend_and_generation(self):
        generations = release.CONFIG["cuda"]["sm"]
        entries = [{"id": f"cuda-sm{sm}-{'a' * 12}", "backend": "cuda", "sm": sm} for sm in generations]
        entries.append({"id": "hip-" + "b" * 12, "backend": "hip"})
        self.assertEqual(release.missing_modules("linux", entries, ["app", "cuda", "hip"]), [])
        self.assertEqual(release.missing_modules("linux", entries[1:], ["cuda"]),
                         [f"linux: no module for cuda-sm{generations[0]}"])
        self.assertEqual(release.missing_modules("linux", entries[:-1], ["hip"]), ["linux: no module for hip"])


class RenderModulePin(unittest.TestCase):
    """The build from source and releases build the In-game module against one
    ForeverViewer commit: cmake/RenderModule.cmake's."""
    ROOT = RELEASE.parents[1]

    def test_one_full_pin_read_from_cmake(self):
        text = (self.ROOT / "cmake" / "RenderModule.cmake").read_text()
        repository, commit = release.viewer_pin()
        self.assertRegex(commit, r"^[0-9a-f]{40}$")
        self.assertEqual(repository, "https://github.com/Skycrafter-dev/ForeverViewer.git")
        # the pin's only appearance in the file is its GIT_TAG
        self.assertEqual(text.count(commit), 1)
        self.assertRegex(text, rf"GIT_TAG\s+{commit}\b")
        self.assertIn("include(cmake/RenderModule.cmake)", (self.ROOT / "CMakeLists.txt").read_text())

    def test_no_second_pin(self):
        # ForeverViewer is declared nowhere else, and release.py names no commit of its own
        for path in [self.ROOT / "CMakeLists.txt", *(self.ROOT / "cmake").glob("*.cmake"),
                     *(self.ROOT / "src" / "render_module").glob("*.txt"), *RELEASE.glob("*")]:
            if path.name == "RenderModule.cmake" or not path.is_file():
                continue
            with self.subTest(path=path.name):
                self.assertNotRegex(path.read_text(errors="replace"), r"FetchContent_Declare\(\s*ForeverViewer\b")
        self.assertNotRegex((RELEASE / "release.py").read_text(), r"\b[0-9a-f]{40}\b")

    def test_pin_text_rules(self):
        good = ('set(FOREVERTAS_VIEWER_REPOSITORY "https://example/v.git" CACHE STRING "")\n'
                "FetchContent_Declare(\n    ForeverViewer\n    GIT_REPOSITORY x\n    GIT_TAG " + "a" * 40 + ")\n")
        self.assertEqual(release.viewer_pin(good), ("https://example/v.git", "a" * 40))
        for bad in (good.replace("a" * 40, "main"), good.replace("a" * 40, "a" * 12),
                    good + good.split("\n", 1)[1]):
            with self.subTest(bad=bad[-60:]):
                with self.assertRaises(ValueError):
                    release.viewer_pin(bad)

    def test_local_settings_follow_the_pin(self):
        repository, commit = release.viewer_pin()
        self.assertEqual(release.render_module_pin({}), (repository, commit))
        local = release.render_module_pin({"viewer": {"repository": "/offline/ForeverViewer", "commit": commit}})
        self.assertEqual(local, ("/offline/ForeverViewer", commit))
        with self.assertRaises(SystemExit):
            release.render_module_pin({"viewer": {"commit": "0" * 40}})
        with self.assertRaises(SystemExit):
            release.render_module_pin({"render_module": {"repository": "/x", "commit": commit}})

    def test_check_refuses_another_module(self):
        _, commit = release.viewer_pin()
        with tempfile.TemporaryDirectory() as folder:
            out = Path(folder)
            (out / "linux").mkdir()
            self.assertEqual(release.render_module_unpinned(out, "linux", commit), [])
            for shipped, problems in (("none", 0), (commit, 0), ("0" * 40, 1)):
                (out / "linux" / "render-module").write_text(shipped + "\n")
                self.assertEqual(len(release.render_module_unpinned(out, "linux", commit)), problems)

    def test_release_images_build_this_tree(self):
        for system in ("linux", "windows"):
            text = (RELEASE / f"render-module-{system}.Dockerfile").read_text()
            self.assertNotIn("forevertas/build-module.sh", text)
        self.assertIn('f"{RENDER_MODULE_SOURCE}/build-module.sh"', (RELEASE / "release.py").read_text())
        self.assertEqual(release.RENDER_MODULE_SOURCE, "/host/src/render_module")


if __name__ == "__main__":
    unittest.main()
