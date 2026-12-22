#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""launch.env and --emit-env no longer pin NXRT_NVN_QUAD_SPLIT: [nvn] quad_split in nxrt.ini must win."""
import importlib.util
import pathlib
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]


def load_setup():
    spec = importlib.util.spec_from_file_location("xc3_setup", ROOT / "tools" / "setup" / "xc3_setup.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


class SetupLaunchEnvTest(unittest.TestCase):
    def test_game_env_does_not_pin_quad_split(self):
        setup = load_setup()
        self.assertNotIn("NXRT_NVN_QUAD_SPLIT", setup.GAME_ENV)

    def test_launch_env_omits_quad_split_but_keeps_core_switches(self):
        setup = load_setup()
        with tempfile.TemporaryDirectory() as tmp:
            install = pathlib.Path(tmp)
            setup.launch_env(install)
            text = (install / "launch.env").read_text(encoding="utf-8")
        lines = text.splitlines()
        keys = [line.split("=", 1)[0] for line in lines if "=" in line]
        self.assertNotIn("NXRT_NVN_QUAD_SPLIT", keys)
        self.assertIn("XC3_301_BOOTPARAM=1", lines)

    def test_emit_env_omits_quad_split(self):
        script = ROOT / "tools" / "setup" / "xc3_setup.py"
        proc = subprocess.run([sys.executable, str(script), "--emit-env"],
                              cwd=ROOT, capture_output=True, text=True, encoding="utf-8", errors="replace")
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertNotIn("NXRT_NVN_QUAD_SPLIT=", proc.stdout)


if __name__ == "__main__":
    unittest.main()
