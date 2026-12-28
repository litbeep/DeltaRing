"""End-to-end tests for DeltaRingSetup.exe (installer_test) against a fake game folder and local server."""

from __future__ import annotations

import ctypes
from ctypes import wintypes
import http.server
import os
from pathlib import Path
import shutil
import socket
import socketserver
import subprocess
import sys
import tempfile
import threading
import time

REPO_ROOT = Path(__file__).resolve().parents[2]
BUILD_DIR = REPO_ROOT / "build"
INSTALLER_TEST_EXE = BUILD_DIR / "installer_test" / "DeltaRingSetup.exe"
LOADER_TEST_DLL = BUILD_DIR / "loader_test" / "WTSAPI32.dll"
FAKE_MOD_010 = BUILD_DIR / "fake_mod_010" / "DeltaRing.dll"
FAKE_MOD_020 = BUILD_DIR / "fake_mod_020" / "DeltaRing.dll"
SIGN_HELPER = BUILD_DIR / "fake" / "release_e2e_sign.exe"

BM_CLICK = 0x00F5
WM_CLOSE = 0x0010
CTRL_PRIMARY_BTN = 101

user32 = ctypes.windll.user32
EnumWindowsProc = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)


def sign_manifest(version: str, loader_path: Path, mod_path: Path) -> bytes:
    proc = subprocess.run(
        [str(SIGN_HELPER), version, str(loader_path), str(mod_path)],
        capture_output=True,
        check=True,
    )
    return proc.stdout


class ReusableTCPServer(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    allow_reuse_address = True


class LocalServer:
    def __init__(self, state: dict, port: int = 0):
        self.state = state

        class Handler(http.server.BaseHTTPRequestHandler):
            def do_GET(self_inner):
                path = self_inner.path
                cur = self.state["routes"].get(path)
                if cur is None:
                    self_inner.send_response(404)
                    self_inner.end_headers()
                    return
                self_inner.send_response(200)
                self_inner.send_header("Content-Type", "application/octet-stream")
                self_inner.send_header("Content-Length", str(len(cur)))
                self_inner.end_headers()
                self_inner.wfile.write(cur)

            def log_message(self_inner, format, *args):
                pass

        self.server = ReusableTCPServer(("127.0.0.1", port), Handler)
        self.base_url = f"http://127.0.0.1:{self.server.server_address[1]}"
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)

    def __enter__(self):
        self.thread.start()
        return self

    def __exit__(self, *args):
        self.server.shutdown()
        self.server.server_close()
        self.thread.join(timeout=2.0)


def find_main_window(pid: int, timeout: float = 10.0) -> int:
    deadline = time.time() + timeout
    while time.time() < deadline:
        found = []

        def callback(hwnd, _):
            win_pid = wintypes.DWORD()
            user32.GetWindowThreadProcessId(hwnd, ctypes.byref(win_pid))
            if win_pid.value == pid and user32.IsWindowVisible(hwnd):
                buf = ctypes.create_unicode_buffer(256)
                user32.GetWindowTextW(hwnd, buf, 256)
                if buf.value == "DeltaRing Setup":
                    found.append(hwnd)
                    return False
            return True

        user32.EnumWindows(EnumWindowsProc(callback), 0)
        if found:
            return found[0]
        time.sleep(0.05)
    raise RuntimeError(f"DeltaRing Setup window not found for pid {pid}")


def get_primary_button_text(hwnd: int) -> tuple[int, str, bool]:
    btn = user32.GetDlgItem(hwnd, CTRL_PRIMARY_BTN)
    if not btn:
        return 0, "", False
    buf = ctypes.create_unicode_buffer(256)
    user32.GetWindowTextW(btn, buf, 256)
    enabled = bool(user32.IsWindowEnabled(btn))
    return btn, buf.value, enabled


def wait_button(hwnd: int, expected: str, timeout: float = 15.0):
    deadline = time.time() + timeout
    last = ""
    while time.time() < deadline:
        btn, text, enabled = get_primary_button_text(hwnd)
        last = f"{text!r} (enabled={enabled})"
        if btn and text == expected and enabled:
            return btn
        time.sleep(0.05)
    raise AssertionError(f"Timed out waiting for button {expected!r}; last={last}")


def launch_installer(url: str, game_dir: Path, excl_log: Path) -> tuple[subprocess.Popen, int]:
    env = os.environ.copy()
    env["DELTARING_TEST_URL"] = url
    env["DELTARING_TEST_GAME"] = str(game_dir)
    env["DELTARING_TEST_CONFIRM"] = "yes"
    env["DELTARING_TEST_EXCLUSION"] = "yes"
    env["DELTARING_TEST_EXCLUSION_LOG"] = str(excl_log)
    proc = subprocess.Popen([str(INSTALLER_TEST_EXE)], env=env)
    hwnd = find_main_window(proc.pid)
    return proc, hwnd


def close_installer(proc: subprocess.Popen, hwnd: int):
    user32.PostMessageW(hwnd, WM_CLOSE, 0, 0)
    try:
        proc.wait(timeout=5.0)
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.wait(timeout=2.0)


def main():
    for req in (INSTALLER_TEST_EXE, LOADER_TEST_DLL, FAKE_MOD_010, FAKE_MOD_020, SIGN_HELPER):
        if not req.exists():
            raise FileNotFoundError(f"Missing build artifact: {req}")

    loader_bytes = LOADER_TEST_DLL.read_bytes()
    mod010_bytes = FAKE_MOD_010.read_bytes()
    mod020_bytes = FAKE_MOD_020.read_bytes()
    man010 = sign_manifest("0.1.0", LOADER_TEST_DLL, FAKE_MOD_010)
    man020 = sign_manifest("0.2.0", LOADER_TEST_DLL, FAKE_MOD_020)

    state = {
        "routes": {
            "/latest/download/deltaring.txt": man010,
            "/download/v0.1.0/WTSAPI32.dll": loader_bytes,
            "/download/v0.1.0/DeltaRing.dll": mod010_bytes,
            "/download/v0.2.0/WTSAPI32.dll": loader_bytes,
            "/download/v0.2.0/DeltaRing.dll": mod020_bytes,
        }
    }

    with tempfile.TemporaryDirectory(prefix="dr_setup_e2e_") as td:
        root = Path(td)
        win64 = root / "MCC" / "Binaries" / "Win64"
        win64.mkdir(parents=True)
        (win64 / "MCC-Win64-Shipping.exe").write_bytes(b"fake-mcc")
        excl_log = root / "excl.log"

        # 0) Server down first -> button says "Try again"; bring server up -> Try again -> Install
        with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
            s.bind(("127.0.0.1", 0))
            port = s.getsockname()[1]
        base_url = f"http://127.0.0.1:{port}"

        proc, hwnd = launch_installer(base_url, root, excl_log)
        try:
            retry_btn = wait_button(hwnd, "Try again")
            with LocalServer(state, port=port) as srv:
                user32.SendMessageW(retry_btn, BM_CLICK, 0, 0)
                btn = wait_button(hwnd, "Install")
                user32.SendMessageW(btn, BM_CLICK, 0, 0)
                wait_button(hwnd, "Uninstall")
                assert (win64 / "WTSAPI32.dll").read_bytes() == loader_bytes
                assert (win64 / "DeltaRing.dll").read_bytes() == mod010_bytes
                assert (win64 / "deltaring.txt").exists()
                assert excl_log.exists() and "Add-MpPreference" in excl_log.read_text(encoding="utf-8")
        finally:
            close_installer(proc, hwnd)

        with LocalServer(state, port=port) as srv:
            # 2) Server now serves 0.2.0 -> button says "Update to 0.2.0" -> Uninstall
            state["routes"]["/latest/download/deltaring.txt"] = man020
            proc, hwnd = launch_installer(srv.base_url, root, excl_log)
            try:
                btn = wait_button(hwnd, "Update to 0.2.0")
                user32.SendMessageW(btn, BM_CLICK, 0, 0)
                wait_button(hwnd, "Uninstall")
                assert (win64 / "DeltaRing.dll").read_bytes() == mod020_bytes
            finally:
                close_installer(proc, hwnd)

            # 3) Uninstall -> button changes Uninstall -> Install
            proc, hwnd = launch_installer(srv.base_url, root, excl_log)
            try:
                btn = wait_button(hwnd, "Uninstall")
                user32.SendMessageW(btn, BM_CLICK, 0, 0)
                wait_button(hwnd, "Install")
                assert not (win64 / "WTSAPI32.dll").exists()
                assert not (win64 / "DeltaRing.dll").exists()
                assert not (win64 / "deltaring.txt").exists()
            finally:
                close_installer(proc, hwnd)

    print("release_e2e setup.py: OK")


if __name__ == "__main__":
    main()
