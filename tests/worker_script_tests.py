#!/usr/bin/env python3
"""worker/forevertas_worker.py: a GPU module is used only once it was unpacked whole."""

import importlib.util
import subprocess
import tempfile
import unittest
from pathlib import Path
from unittest import mock

SCRIPT = Path(__file__).resolve().parents[1] / "worker" / "forevertas_worker.py"
spec = importlib.util.spec_from_file_location("forevertas_worker", SCRIPT)
worker = importlib.util.module_from_spec(spec)
spec.loader.exec_module(worker)


class Unpack(unittest.TestCase):
    def setUp(self):
        self.folder = tempfile.TemporaryDirectory()
        self.addCleanup(self.folder.cleanup)
        self.root = Path(self.folder.name)
        self.target = self.root / "modules" / "cuda-89"

    def tar(self, stop):
        """tar as the script calls it: module.json first; stopped there, or whole."""
        def run(command, check):
            folder = Path(command[command.index("-C") + 1])
            (folder / "module.json").write_text("{}")
            if stop:
                raise KeyboardInterrupt
            (folder / "module.so").write_text("whole")
            return subprocess.CompletedProcess(command, 0)
        return mock.patch.object(worker.subprocess, "run", run)

    def test_stopped_halfway(self):
        with self.tar(stop=True), self.assertRaises(KeyboardInterrupt):
            worker.unpack(self.root / "module.tar.zst", self.target)
        self.assertFalse(self.target.exists())
        with self.tar(stop=False):
            worker.unpack(self.root / "module.tar.zst", self.target)
        self.assertEqual((self.target / "module.so").read_text(), "whole")
        self.assertEqual([p.name for p in self.target.parent.iterdir()], [self.target.name])

    def test_unpacked_once(self):
        with self.tar(stop=False):
            worker.unpack(self.root / "module.tar.zst", self.target)
        with self.tar(stop=True):  # (not called again)
            worker.unpack(self.root / "module.tar.zst", self.target)


if __name__ == "__main__":
    unittest.main()
