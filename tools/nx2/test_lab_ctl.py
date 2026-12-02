#!/usr/bin/env python3

# SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

import argparse
import os
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import lab_ctl  # noqa: E402


class LabCtlBinaryResolutionTests(unittest.TestCase):
    def test_default_binary_resolves_eglantine_per_platform(self):
        with mock.patch.object(lab_ctl.os, "name", "posix"):
            expected = os.path.join(lab_ctl.REPO, "build", "bin", "eglantine")
            self.assertEqual(lab_ctl.default_binary(), expected)

        with mock.patch.object(lab_ctl.os, "name", "nt"):
            expected = os.path.join(lab_ctl.REPO, "build", "bin", "eglantine.exe")
            self.assertEqual(lab_ctl.default_binary(), expected)

    def test_launch_uses_default_binary_and_respects_explicit_override(self):
        with tempfile.TemporaryDirectory() as tmp:
            for override, expected_bin in (
                (None, lab_ctl.default_binary()),
                ("/custom/bin/eglantine", "/custom/bin/eglantine"),
            ):
                with self.subTest(override=override):
                    diag_dir = os.path.join(tmp, "diag-" + ("override" if override else "default"))
                    args = argparse.Namespace(
                        diag_dir=diag_dir,
                        game="/roms/game.nsp",
                        dump_dir=None,
                        tensor=False,
                        hidden=False,
                        keys=None,
                        env=None,
                        max_seconds=0,
                        binary=override,
                        config=None,
                    )
                    fake_proc = mock.Mock(pid=4242)
                    with mock.patch.object(lab_ctl.subprocess, "Popen", return_value=fake_proc) as popen:
                        lab_ctl.command_launch(args)
                    cmd = popen.call_args.args[0]
                    self.assertEqual(cmd, [expected_bin, "--core-worker", "nx2", "-g", "/roms/game.nsp"])
                    env = popen.call_args.kwargs["env"]
                    self.assertEqual(env["EDEN_NX2_DIAG"], "1")
                    self.assertEqual(env["EDEN_NX2_DIAG_DIR"], diag_dir)
                    log_handle = popen.call_args.kwargs["stdout"]
                    log_handle.close()


if __name__ == "__main__":
    unittest.main()
