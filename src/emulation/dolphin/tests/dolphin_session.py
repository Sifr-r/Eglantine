# SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

"""End-to-end GPUI JSONL session tests for the compiled eden-dolphin host."""

import argparse
import ctypes
from ctypes import wintypes
import json
import os
from pathlib import Path
import queue
import struct
import subprocess
import sys
import tempfile
import threading
import time
import unittest


DOLPHIN_BIN: Path
CLI_BIN: Path | None = None


def write_synthetic_dol(path):
    """Create a minimal valid GameCube .dol containing a PowerPC infinite loop."""
    image = bytearray(0x120)
    struct.pack_into(">I", image, 0x00, 0x100)         # text0 file offset
    struct.pack_into(">I", image, 0x48, 0x80003100)    # text0 load address
    struct.pack_into(">I", image, 0x90, 32)            # text0 size (32-byte aligned)
    struct.pack_into(">I", image, 0xE0, 0x80003100)    # entry point
    struct.pack_into(">I", image, 0x100, 0x48000000)   # ppc: b .
    path.write_bytes(image)


class DolphinSessionTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(prefix="eglantine-dolphin-session-")
        cls.addClassCleanup(cls.temp.cleanup)
        cls.root = Path(cls.temp.name)
        (cls.root / "user").mkdir()
        cls.dol = cls.root / "Églantine Test.dol"
        write_synthetic_dol(cls.dol)

    def reap(self, process):
        try:
            if process.poll() is None:
                process.kill()
                process.wait(timeout=10)
        finally:
            if process.stdin:
                process.stdin.close()
            if process.stdout:
                process.stdout.close()

    def start_session(self, game_path=None, *, null_render=True, env=None, pump_fn=None):
        diagnostics = self.root / "dolphin.stderr"
        stderr = diagnostics.open("wb")
        self.addCleanup(stderr.close)
        cmd = [str(DOLPHIN_BIN), "--core-worker", "dolphin", "--gpui-session"]
        if null_render:
            cmd.append("--null-render")
        if game_path is not None:
            cmd.extend(["-g", str(game_path)])
        process = subprocess.Popen(
            cmd,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=stderr,
            encoding="utf-8",
            env=env,
            cwd=self.root,
        )
        self.addCleanup(self.reap, process)
        messages = queue.Queue()

        def read_messages():
            for line in process.stdout:
                messages.put(json.loads(line))
            messages.put(None)

        threading.Thread(target=read_messages, daemon=True).start()

        def receive(event=None):
            deadline = time.monotonic() + 30.0
            while True:
                if pump_fn is not None:
                    pump_fn()
                timeout = min(0.05, max(0.0, deadline - time.monotonic()))
                try:
                    row = messages.get(timeout=timeout)
                    break
                except queue.Empty:
                    if time.monotonic() >= deadline:
                        self.fail(
                            f"Timed out waiting for {event}: "
                            f"{diagnostics.read_text(errors='replace')[-4000:]}"
                        )
            self.assertIsNotNone(row, "eden-dolphin exited early")
            self.assertEqual(row["version"], 1)
            if event is not None:
                self.assertEqual(row["event"], event, row)
            return row

        return process, receive

    def test_missing_game_reports_error_and_stops(self):
        process, receive = self.start_session(None)
        receive("ready")
        err = receive("error")
        self.assertIn("No GameCube or Wii game path", err["message"])
        self.assertEqual(receive("state")["state"], "stopping")
        self.assertEqual(receive("state")["state"], "stopped")
        self.assertNotEqual(process.wait(timeout=15), 0)

    def test_dolphin_gpui_session_lifecycle(self):
        process, receive = self.start_session(self.dol)
        receive("ready")
        self.assertEqual(receive("state")["state"], "running")

        def send_cmd(req_id, payload):
            msg = {"version": 1, "id": req_id, **payload}
            process.stdin.write(json.dumps(msg) + "\n")
            process.stdin.flush()

        send_cmd(1, {"command": "pause"})
        self.assertEqual(receive("state")["state"], "paused")
        self.assertEqual(
            receive("reply"),
            {"version": 1, "event": "reply", "id": 1, "ok": True, "state": "paused"},
        )

        send_cmd(2, {"command": "resume"})
        self.assertEqual(receive("state")["state"], "running")
        self.assertEqual(
            receive("reply"),
            {"version": 1, "event": "reply", "id": 2, "ok": True, "state": "running"},
        )

        for req_id, payload in (
            (3, {"command": "save_state", "slot": 1}),
            (4, {"command": "load_state", "slot": 1}),
            (5, {"command": "set_fast_forward", "enabled": True}),
            (6, {"command": "set_fast_forward", "enabled": False}),
            (7, {"command": "reset"}),
        ):
            send_cmd(req_id, payload)
            reply = receive("reply")
            self.assertEqual(reply["id"], req_id, reply)
            self.assertTrue(reply["ok"], reply)

        send_cmd(8, {"command": "stop"})
        self.assertEqual(receive("state")["state"], "stopping")
        self.assertEqual(
            receive("reply"),
            {"version": 1, "event": "reply", "id": 8, "ok": True, "state": "stopping"},
        )
        self.assertEqual(receive("state")["state"], "stopped")
        self.assertEqual(process.wait(timeout=30), 0)

    @unittest.skipUnless(sys.platform == "win32", "Windows-only HWND embedding test")
    def test_embedded_win32_viewport_and_hardware_renderer(self):
        user32 = ctypes.windll.user32
        kernel32 = ctypes.windll.kernel32
        user32.CreateWindowExW.argtypes = [
            wintypes.DWORD, wintypes.LPCWSTR, wintypes.LPCWSTR, wintypes.DWORD,
            ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
            wintypes.HWND, wintypes.HMENU, wintypes.HINSTANCE, wintypes.LPVOID,
        ]
        user32.CreateWindowExW.restype = wintypes.HWND
        user32.FindWindowExW.restype = wintypes.HWND
        user32.IsWindowVisible.argtypes = [wintypes.HWND]
        user32.IsWindowVisible.restype = wintypes.BOOL
        user32.GetWindowLongW.argtypes = [wintypes.HWND, ctypes.c_int]
        user32.GetWindowLongW.restype = ctypes.c_long
        user32.GetWindowRect.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.RECT)]
        user32.GetWindowRect.restype = wintypes.BOOL
        user32.DestroyWindow.argtypes = [wintypes.HWND]
        kernel32.GetModuleHandleW.restype = wintypes.HMODULE

        ws_overlappedwindow = 0x00CF0000
        hinst = kernel32.GetModuleHandleW(None)
        parent = user32.CreateWindowExW(
            0, "STATIC", "EglantineTestParent", ws_overlappedwindow,
            0, 0, 1280, 720, None, None, hinst, None,
        )
        self.assertTrue(parent, "Failed to create hidden Win32 parent HWND")
        self.addCleanup(user32.DestroyWindow, parent)

        msg = wintypes.MSG()

        def pump_parent():
            while user32.PeekMessageW(ctypes.byref(msg), parent, 0, 0, 1):
                user32.TranslateMessage(ctypes.byref(msg))
                user32.DispatchMessageW(ctypes.byref(msg))

        env = dict(os.environ)
        env["EGLANTINE_GPUI_PARENT_HWND"] = str(int(parent))
        env["EGLANTINE_GPUI_VIEWPORT"] = "0,48,640,480"

        process, receive = self.start_session(
            self.dol, null_render=False, env=env, pump_fn=pump_parent
        )
        receive("ready")
        self.assertEqual(receive("state")["state"], "running")

        child = user32.FindWindowExW(parent, None, "EglantineDolphinWindow", None)
        self.assertTrue(child, "Expected embedded EglantineDolphinWindow child HWND")

        def send_cmd(req_id, payload):
            frame = {"version": 1, "id": req_id, **payload}
            process.stdin.write(json.dumps(frame) + "\n")
            process.stdin.flush()

        send_cmd(10, {"command": "set_viewport", "x": 0, "y": 48, "width": 800, "height": 600})
        reply = receive("reply")
        self.assertEqual(reply["id"], 10)
        self.assertTrue(reply["ok"], reply)

        rect = wintypes.RECT()
        self.assertTrue(user32.GetWindowRect(child, ctypes.byref(rect)))
        self.assertEqual((rect.right - rect.left, rect.bottom - rect.top), (800, 600))

        gwl_style = -16
        ws_visible = 0x10000000

        send_cmd(11, {"command": "pause"})
        self.assertEqual(receive("state")["state"], "paused")
        self.assertTrue(receive("reply")["ok"])
        self.assertEqual(user32.GetWindowLongW(child, gwl_style) & ws_visible, 0)

        send_cmd(12, {"command": "resume"})
        self.assertEqual(receive("state")["state"], "running")
        self.assertTrue(receive("reply")["ok"])
        self.assertNotEqual(user32.GetWindowLongW(child, gwl_style) & ws_visible, 0)

        send_cmd(13, {"command": "stop"})
        self.assertEqual(receive("state")["state"], "stopping")
        self.assertTrue(receive("reply")["ok"])
        self.assertEqual(receive("state")["state"], "stopped")
        self.assertEqual(process.wait(timeout=30), 0)

    def test_cli_library_discovers_dolphin_formats_and_rejects_libretro_dolphin(self):
        if CLI_BIN is None:
            self.skipTest("Pass --cli <path-to-eden-cli> to verify CLI integration")

        scan_dir = self.root / "dolphin-scan"
        scan_dir.mkdir(exist_ok=True)
        exts = ("iso", "gcm", "rvz", "wia", "wbfs", "gcz", "ciso", "dol")
        for ext in exts:
            (scan_dir / f"sample_{ext}.{ext}").write_bytes(b"\x00" * 32)

        lib_res = subprocess.run(
            [str(CLI_BIN), "--core-worker", "nx1", "--gpui-library", str(scan_dir), "--shallow"],
            input="",
            capture_output=True,
            encoding="utf-8",
            cwd=self.root,
            timeout=30,
            check=False,
        )
        self.assertEqual(lib_res.returncode, 0, lib_res.stderr)
        rows = [json.loads(line) for line in lib_res.stdout.splitlines()]
        games = {row["format"]: row for row in rows if row["event"] == "game"}
        for ext in exts:
            self.assertIn(ext, games)
            self.assertEqual(games[ext]["system"], "nintendo-external-candidate")

        env = dict(os.environ, EGLANTINE_GPUI_LIBRETRO="dolphin")
        rej_res = subprocess.run(
            [str(CLI_BIN), "--core-worker", "nx1", "--gpui-session", "-g", "dummy.iso"],
            input="",
            capture_output=True,
            encoding="utf-8",
            env=env,
            cwd=self.root,
            timeout=15,
            check=False,
        )
        self.assertNotEqual(rej_res.returncode, 0)
        rej_rows = [json.loads(line) for line in rej_res.stdout.splitlines()]
        errors = [r["message"] for r in rej_rows if r["event"] == "error"]
        self.assertEqual(errors, ["Unknown Libretro core. Expected cemu."])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="Eglantine Dolphin GPUI session tests")
    parser.add_argument("eglantine_bin", type=Path, help="Path to eglantine executable")
    parser.add_argument("--cli", type=Path, default=None, help="Optional path to eglantine executable for NX1 checks")
    ns, remaining = parser.parse_known_args()
    DOLPHIN_BIN = ns.eglantine_bin.resolve()
    CLI_BIN = ns.cli.resolve() if ns.cli else DOLPHIN_BIN
    unittest.main(argv=[sys.argv[0]] + remaining)
