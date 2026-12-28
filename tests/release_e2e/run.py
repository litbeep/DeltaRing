"""End-to-end tests for release/loader using fake_mcc, fake_mod, and a local HTTP server."""

from __future__ import annotations

import concurrent.futures
import ctypes
from ctypes import wintypes
import http.server
import json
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
LOADER_TEST_DLL = BUILD_DIR / "loader_test" / "WTSAPI32.dll"
FAKE_MCC_EXE = BUILD_DIR / "fake" / "MCC-Win64-Shipping.exe"
FAKE_MOD_010 = BUILD_DIR / "fake_mod_010" / "DeltaRing.dll"
FAKE_MOD_020 = BUILD_DIR / "fake_mod_020" / "DeltaRing.dll"
SIGN_HELPER = BUILD_DIR / "fake" / "release_e2e_sign.exe"

ERROR_INVALID_PARAMETER = 87
BM_CLICK = 0x00F5


def sign_manifest(version: str, loader_path: Path, mod_path: Path) -> bytes:
    proc = subprocess.run(
        [str(SIGN_HELPER), version, str(loader_path), str(mod_path)],
        capture_output=True,
        check=True,
    )
    return proc.stdout


def unused_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return int(s.getsockname()[1])


class ReusableTCPServer(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    allow_reuse_address = True


class LocalServer:
    def __init__(self, handler_fn):
        self.handler_fn = handler_fn

        class Handler(http.server.BaseHTTPRequestHandler):
            def do_GET(self_inner):
                handler_fn(self_inner)

            def log_message(self_inner, format, *args):
                pass

        self.server = ReusableTCPServer(("127.0.0.1", 0), Handler)
        self.port = self.server.server_address[1]
        self.base_url = f"http://127.0.0.1:{self.port}"
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)

    def __enter__(self) -> "LocalServer":
        self.thread.start()
        return self

    def __exit__(self, exc_type, exc, tb):
        self.server.shutdown()
        self.server.server_close()
        self.thread.join(timeout=2.0)


def send_bytes(handler: http.server.BaseHTTPRequestHandler, data: bytes, status: int = 200):
    handler.send_response(status)
    handler.send_header("Content-Type", "application/octet-stream")
    handler.send_header("Content-Length", str(len(data)))
    handler.end_headers()
    handler.wfile.write(data)


def send_slow(
    handler: http.server.BaseHTTPRequestHandler,
    data: bytes,
    total_seconds: float,
    chunks: int = 20,
    stop_event: threading.Event | None = None,
):
    handler.send_response(200)
    handler.send_header("Content-Type", "application/octet-stream")
    handler.send_header("Content-Length", str(len(data)))
    handler.end_headers()
    chunk_size = max(1, (len(data) + chunks - 1) // chunks)
    delay = total_seconds / max(1, (len(data) + chunk_size - 1) // chunk_size)
    offset = 0
    while offset < len(data):
        if stop_event is not None and stop_event.is_set():
            return
        end = min(len(data), offset + chunk_size)
        try:
            handler.wfile.write(data[offset:end])
            handler.wfile.flush()
        except OSError:
            return
        offset = end
        if offset < len(data):
            time.sleep(delay)


def make_env(base_url: str | None, bench: bool = True) -> dict[str, str]:
    env = os.environ.copy()
    if base_url is not None:
        env["DELTARING_TEST_URL"] = base_url
    else:
        env.pop("DELTARING_TEST_URL", None)
    if bench:
        env["DR_BENCH_PORT"] = "1"
    else:
        env.pop("DR_BENCH_PORT", None)
    return env


def setup_dir(
    tmp: Path,
    mod_src: Path | None = FAKE_MOD_010,
    manifest: bytes | None = None,
    exe_name: str = "MCC-Win64-Shipping.exe",
) -> Path:
    shutil.copy2(FAKE_MCC_EXE, tmp / exe_name)
    shutil.copy2(LOADER_TEST_DLL, tmp / "WTSAPI32.dll")
    if mod_src is not None:
        shutil.copy2(mod_src, tmp / "DeltaRing.dll")
    if manifest is not None:
        (tmp / "deltaring.txt").write_bytes(manifest)
    return tmp / exe_name


def run_exe(exe: Path, env: dict[str, str], timeout: float = 30.0) -> tuple[dict, float]:
    t0 = time.monotonic()
    proc = subprocess.run(
        [str(exe)],
        cwd=str(exe.parent),
        env=env,
        capture_output=True,
        text=True,
        timeout=timeout,
    )
    elapsed = time.monotonic() - t0
    if proc.returncode != 0:
        raise AssertionError(f"exit {proc.returncode}, stderr={proc.stderr!r}, stdout={proc.stdout!r}")
    line = proc.stdout.strip().splitlines()[-1]
    return json.loads(line), elapsed


def assert_common(data: dict, expect_mod: bool, expect_ver: str = "", log_dir: Path | None = None):
    log_tail = ""
    if log_dir is not None:
        lp = log_dir / "deltaring_update.log"
        if lp.exists():
            log_tail = "\nLOG:\n" + lp.read_text(errors="replace").strip()
    assert data["main_ran"] is True, f"main did not run: {data}{log_tail}"
    assert data["main_tid"] == data["entry_tid"], f"tid mismatch: {data}{log_tail}"
    assert data["entry_bytes_match"] is True, f"entry bytes mismatch: {data}{log_tail}"
    assert data["entry_protect_normal"] is True, f"entry protect not normal: {data}{log_tail}"
    assert data["wts_last_error"] == ERROR_INVALID_PARAMETER, f"unexpected wts error: {data}{log_tail}"
    assert data["mod_loaded"] is expect_mod, f"mod_loaded mismatch: {data}{log_tail}"
    if expect_mod:
        assert data["fake_version"] == expect_ver, f"version mismatch: {data}{log_tail}"


def make_default_handler(manifest: bytes, mod_bytes: bytes, mod_name: str = "0.2.0"):
    def handler(req: http.server.BaseHTTPRequestHandler):
        if req.path == "/latest/download/deltaring.txt":
            send_bytes(req, manifest)
        elif req.path == f"/download/v{mod_name}/DeltaRing.dll":
            send_bytes(req, mod_bytes)
        else:
            send_bytes(req, b"not found", status=404)

    return handler


def case_update_010_to_020(mod010: bytes, mod020: bytes, m010: bytes, m020: bytes):
    with tempfile.TemporaryDirectory(prefix="dr_e2e_upd_") as td:
        exe = setup_dir(Path(td), FAKE_MOD_010, m010)
        with LocalServer(make_default_handler(m020, mod020, "0.2.0")) as srv:
            data, elapsed = run_exe(exe, make_env(srv.base_url))
        assert_common(data, True, "0.2.0", Path(td))
        assert (Path(td) / "deltaring.txt").read_bytes() == m020
        return f"{elapsed:.2f}s"


def case_up_to_date(mod010: bytes, mod020: bytes, m010: bytes, m020: bytes):
    with tempfile.TemporaryDirectory(prefix="dr_e2e_utd_") as td:
        exe = setup_dir(Path(td), FAKE_MOD_010, m010)
        with LocalServer(make_default_handler(m010, mod010, "0.1.0")) as srv:
            data, elapsed = run_exe(exe, make_env(srv.base_url))
        assert_common(data, True, "0.1.0")
        return f"{elapsed:.2f}s"


def case_server_down(mod010: bytes, mod020: bytes, m010: bytes, m020: bytes):
    with tempfile.TemporaryDirectory(prefix="dr_e2e_down_") as td:
        exe = setup_dir(Path(td), FAKE_MOD_010, m010)
        url = f"http://127.0.0.1:{unused_port()}"
        data, elapsed = run_exe(exe, make_env(url))
        assert_common(data, True, "0.1.0")
        return f"{elapsed:.2f}s"


def case_server_hangs(mod010: bytes, mod020: bytes, m010: bytes, m020: bytes):
    release = threading.Event()

    def handler(req: http.server.BaseHTTPRequestHandler):
        release.wait(timeout=15.0)

    with tempfile.TemporaryDirectory(prefix="dr_e2e_hang_") as td:
        exe = setup_dir(Path(td), FAKE_MOD_010, m010)
        with LocalServer(handler) as srv:
            try:
                data, elapsed = run_exe(exe, make_env(srv.base_url), timeout=12.0)
            finally:
                release.set()
        assert_common(data, True, "0.1.0")
        assert elapsed < 7.0, f"server_hangs took too long: {elapsed:.2f}s"
        return f"{elapsed:.2f}s"


def case_check_stuck(mod010: bytes, mod020: bytes, m010: bytes, m020: bytes):
    # The check never comes back at all: the game starts anyway, and nothing is swapped under it later.
    with tempfile.TemporaryDirectory(prefix="dr_e2e_stuck_") as td:
        exe = setup_dir(Path(td), FAKE_MOD_010, m010)
        with LocalServer(make_default_handler(m020, mod020, "0.2.0")) as srv:
            env = make_env(srv.base_url)
            env["DELTARING_TEST_STUCK"] = "1"
            data, elapsed = run_exe(exe, env)
        assert_common(data, True, "0.1.0")
        assert 7.5 < elapsed < 11.0, f"started after {elapsed:.2f}s"
        return f"{elapsed:.2f}s"


def case_bad_signature(mod010: bytes, mod020: bytes, m010: bytes, m020: bytes):
    # The first letter has no spare bits: any other one is another signature.
    at = len(b"signature ")
    bad_manifest = m020[:at] + (b"A" if m020[at : at + 1] != b"A" else b"B") + m020[at + 1 :]
    with tempfile.TemporaryDirectory(prefix="dr_e2e_badsig_") as td:
        exe = setup_dir(Path(td), FAKE_MOD_010, m010)
        with LocalServer(make_default_handler(bad_manifest, mod020, "0.2.0")) as srv:
            data, elapsed = run_exe(exe, make_env(srv.base_url))
        assert_common(data, True, "0.1.0")
        return f"{elapsed:.2f}s"


def case_wrong_hash(mod010: bytes, mod020: bytes, m010: bytes, m020: bytes):
    corrupt = bytearray(mod020)
    corrupt[0] ^= 0xFF
    with tempfile.TemporaryDirectory(prefix="dr_e2e_hash_") as td:
        exe = setup_dir(Path(td), FAKE_MOD_010, m010)
        with LocalServer(make_default_handler(m020, bytes(corrupt), "0.2.0")) as srv:
            data, elapsed = run_exe(exe, make_env(srv.base_url))
        assert_common(data, True, "0.1.0")
        return f"{elapsed:.2f}s"


def case_truncated_download(mod010: bytes, mod020: bytes, m010: bytes, m020: bytes):
    def handler(req: http.server.BaseHTTPRequestHandler):
        if req.path == "/latest/download/deltaring.txt":
            send_bytes(req, m020)
        elif req.path == "/download/v0.2.0/DeltaRing.dll":
            half = mod020[: len(mod020) // 2]
            req.send_response(200)
            req.send_header("Content-Type", "application/octet-stream")
            req.send_header("Content-Length", str(len(mod020)))
            req.end_headers()
            try:
                req.wfile.write(half)
                req.wfile.flush()
            except OSError:
                pass
        else:
            send_bytes(req, b"not found", status=404)

    with tempfile.TemporaryDirectory(prefix="dr_e2e_trunc_") as td:
        exe = setup_dir(Path(td), FAKE_MOD_010, m010)
        with LocalServer(handler) as srv:
            data, elapsed = run_exe(exe, make_env(srv.base_url))
        assert_common(data, True, "0.1.0")
        return f"{elapsed:.2f}s"


def case_older_version_offered(mod010: bytes, mod020: bytes, m010: bytes, m020: bytes):
    with tempfile.TemporaryDirectory(prefix="dr_e2e_old_") as td:
        exe = setup_dir(Path(td), FAKE_MOD_020, m020)
        with LocalServer(make_default_handler(m010, mod010, "0.1.0")) as srv:
            data, elapsed = run_exe(exe, make_env(srv.base_url))
        assert_common(data, True, "0.2.0", Path(td))
        return f"{elapsed:.2f}s"


def case_mod_missing_repaired(mod010: bytes, mod020: bytes, m010: bytes, m020: bytes):
    with tempfile.TemporaryDirectory(prefix="dr_e2e_repair_") as td:
        exe = setup_dir(Path(td), mod_src=None, manifest=m010)
        with LocalServer(make_default_handler(m020, mod020, "0.2.0")) as srv:
            data, elapsed = run_exe(exe, make_env(srv.base_url))
        assert_common(data, True, "0.2.0", Path(td))
        return f"{elapsed:.2f}s"


def case_mod_missing_offline(mod010: bytes, mod020: bytes, m010: bytes, m020: bytes):
    with tempfile.TemporaryDirectory(prefix="dr_e2e_missoff_") as td:
        exe = setup_dir(Path(td), mod_src=None, manifest=None)
        url = f"http://127.0.0.1:{unused_port()}"
        data, elapsed = run_exe(exe, make_env(url))
        assert_common(data, False)
        return f"{elapsed:.2f}s"


def case_old_left_mod_missing(mod010: bytes, mod020: bytes, m010: bytes, m020: bytes):
    with tempfile.TemporaryDirectory(prefix="dr_e2e_oldleft_") as td:
        d = Path(td)
        exe = setup_dir(d, mod_src=None, manifest=m010)
        shutil.copy2(FAKE_MOD_010, d / "DeltaRing.old")
        url = f"http://127.0.0.1:{unused_port()}"
        data, elapsed = run_exe(exe, make_env(url))
        assert_common(data, True, "0.1.0")
        assert (d / "DeltaRing.dll").exists()
        assert not (d / "DeltaRing.old").exists()
        return f"{elapsed:.2f}s"


def case_two_copies_at_once(mod010: bytes, mod020: bytes, m010: bytes, m020: bytes):
    def handler(req: http.server.BaseHTTPRequestHandler):
        if req.path == "/latest/download/deltaring.txt":
            send_bytes(req, m020)
        elif req.path == "/download/v0.2.0/DeltaRing.dll":
            send_slow(req, mod020, total_seconds=0.8, chunks=8)
        else:
            send_bytes(req, b"not found", status=404)

    with tempfile.TemporaryDirectory(prefix="dr_e2e_two_") as td:
        d = Path(td)
        exe = setup_dir(d, FAKE_MOD_010, m010)
        with LocalServer(handler) as srv:
            env = make_env(srv.base_url)
            t0 = time.monotonic()
            p1 = subprocess.Popen([str(exe)], cwd=td, env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
            p2 = subprocess.Popen([str(exe)], cwd=td, env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
            o1, e1 = p1.communicate(timeout=20.0)
            o2, e2 = p2.communicate(timeout=20.0)
            elapsed = time.monotonic() - t0
        assert p1.returncode == 0 and p2.returncode == 0, f"p1={p1.returncode} {e1!r}, p2={p2.returncode} {e2!r}"
        d1 = json.loads(o1.strip().splitlines()[-1])
        d2 = json.loads(o2.strip().splitlines()[-1])
        assert d1["main_ran"] and d2["main_ran"]
        assert d1["mod_loaded"] and d2["mod_loaded"]
        versions = {d1["fake_version"], d2["fake_version"]}
        assert "0.2.0" in versions, f"neither copy updated: {d1}, {d2}"
        assert versions <= {"0.1.0", "0.2.0"}, f"unexpected versions: {versions}"
        assert not (d / "DeltaRing.new").exists()
        return f"{elapsed:.2f}s versions={sorted(versions)}"


def case_other_exe_name(mod010: bytes, mod020: bytes, m010: bytes, m020: bytes):
    with tempfile.TemporaryDirectory(prefix="dr_e2e_other_") as td:
        exe = setup_dir(Path(td), FAKE_MOD_010, m010, exe_name="OtherGame.exe")
        with LocalServer(make_default_handler(m020, mod020, "0.2.0")) as srv:
            data, elapsed = run_exe(exe, make_env(srv.base_url))
        assert data["main_ran"] is True
        assert data["mod_loaded"] is False, f"loader should be inactive for OtherGame.exe: {data}"
        assert data["wts_last_error"] == ERROR_INVALID_PARAMETER
        return f"{elapsed:.2f}s"


def case_garbage_mod_offline(mod010: bytes, mod020: bytes, m010: bytes, m020: bytes):
    with tempfile.TemporaryDirectory(prefix="dr_e2e_garb_") as td:
        d = Path(td)
        exe = setup_dir(d, mod_src=None, manifest=None)
        (d / "DeltaRing.dll").write_bytes(b"not a valid pe dll garbage")
        url = f"http://127.0.0.1:{unused_port()}"
        data, elapsed = run_exe(exe, make_env(url))
        assert_common(data, False)
        return f"{elapsed:.2f}s"


def case_slow_download_8s(mod010: bytes, mod020: bytes, m010: bytes, m020: bytes):
    def handler(req: http.server.BaseHTTPRequestHandler):
        if req.path == "/latest/download/deltaring.txt":
            send_bytes(req, m020)
        elif req.path == "/download/v0.2.0/DeltaRing.dll":
            send_slow(req, mod020, total_seconds=8.0, chunks=16)
        else:
            send_bytes(req, b"not found", status=404)

    with tempfile.TemporaryDirectory(prefix="dr_e2e_slow_") as td:
        exe = setup_dir(Path(td), FAKE_MOD_010, m010)
        with LocalServer(handler) as srv:
            data, elapsed = run_exe(exe, make_env(srv.base_url), timeout=25.0)
        assert_common(data, True, "0.2.0", Path(td))
        assert elapsed >= 7.0, f"slow download finished too quickly: {elapsed:.2f}s"
        return f"{elapsed:.2f}s"


def _find_skip_button_for_pid(target_pid: int) -> int:
    user32 = ctypes.windll.user32
    found_hwnd = 0

    EnumWindowsProc = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)

    def cb(hwnd, lparam):
        nonlocal found_hwnd
        pid = wintypes.DWORD(0)
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
        if pid.value != target_pid:
            return True
        cls_buf = ctypes.create_unicode_buffer(128)
        user32.GetClassNameW(hwnd, cls_buf, 128)
        if cls_buf.value == "DeltaRingUpdateWindow":
            btn = user32.FindWindowExW(hwnd, 0, "BUTTON", "Skip")
            if btn:
                found_hwnd = int(btn)
                return False
        return True

    user32.EnumWindows(EnumWindowsProc(cb), 0)
    return found_hwnd


def case_skip_button(mod010: bytes, mod020: bytes, m010: bytes, m020: bytes):
    stop_srv = threading.Event()

    def handler(req: http.server.BaseHTTPRequestHandler):
        if req.path == "/latest/download/deltaring.txt":
            send_bytes(req, m020)
        elif req.path == "/download/v0.2.0/DeltaRing.dll":
            send_slow(req, mod020, total_seconds=10.0, chunks=20, stop_event=stop_srv)
        else:
            send_bytes(req, b"not found", status=404)

    with tempfile.TemporaryDirectory(prefix="dr_e2e_skip_") as td:
        exe = setup_dir(Path(td), FAKE_MOD_010, m010)
        with LocalServer(handler) as srv:
            env = make_env(srv.base_url, bench=False)
            t0 = time.monotonic()
            proc = subprocess.Popen(
                [str(exe)], cwd=td, env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True
            )
            clicked = False
            deadline = time.monotonic() + 8.0
            while time.monotonic() < deadline and proc.poll() is None:
                btn = _find_skip_button_for_pid(proc.pid)
                if btn:
                    ctypes.windll.user32.PostMessageW(btn, BM_CLICK, 0, 0)
                    clicked = True
                    break
                time.sleep(0.05)
            try:
                stdout, stderr = proc.communicate(timeout=15.0)
            finally:
                stop_srv.set()
            elapsed = time.monotonic() - t0
        assert clicked, "never found DeltaRingUpdateWindow Skip button"
        assert proc.returncode == 0, f"exit {proc.returncode}: {stderr!r}"
        data = json.loads(stdout.strip().splitlines()[-1])
        assert_common(data, True, "0.1.0")
        return f"{elapsed:.2f}s"


def main() -> int:
    for p in (LOADER_TEST_DLL, FAKE_MCC_EXE, FAKE_MOD_010, FAKE_MOD_020, SIGN_HELPER):
        if not p.exists():
            print(f"MISSING BUILD ARTIFACT: {p}", file=sys.stderr)
            return 2

    mod010 = FAKE_MOD_010.read_bytes()
    mod020 = FAKE_MOD_020.read_bytes()
    m010 = sign_manifest("0.1.0", LOADER_TEST_DLL, FAKE_MOD_010)
    m020 = sign_manifest("0.2.0", LOADER_TEST_DLL, FAKE_MOD_020)

    cases = [
        ("update_010_to_020", case_update_010_to_020),
        ("up_to_date", case_up_to_date),
        ("server_down", case_server_down),
        ("server_hangs", case_server_hangs),
        ("check_stuck", case_check_stuck),
        ("bad_signature", case_bad_signature),
        ("wrong_hash", case_wrong_hash),
        ("truncated_download", case_truncated_download),
        ("older_version_offered", case_older_version_offered),
        ("mod_missing_repaired", case_mod_missing_repaired),
        ("mod_missing_offline", case_mod_missing_offline),
        ("old_left_mod_missing", case_old_left_mod_missing),
        ("two_copies_at_once", case_two_copies_at_once),
        ("other_exe_name", case_other_exe_name),
        ("garbage_mod_offline", case_garbage_mod_offline),
        ("slow_download_8s", case_slow_download_8s),
        ("skip_button", case_skip_button),
    ]

    failed = 0
    results: dict[str, tuple[bool, str]] = {}
    t_start = time.monotonic()
    with concurrent.futures.ThreadPoolExecutor(max_workers=8) as pool:
        futs = {pool.submit(fn, mod010, mod020, m010, m020): name for name, fn in cases}
        for fut in concurrent.futures.as_completed(futs):
            name = futs[fut]
            try:
                note = fut.result()
                results[name] = (True, note)
            except Exception as exc:
                results[name] = (False, str(exc))
                failed += 1

    for name, _ in cases:
        ok, note = results[name]
        status = "PASS" if ok else "FAIL"
        print(f"{status} {name}: {note}")

    total = time.monotonic() - t_start
    print(f"Summary: {len(cases) - failed}/{len(cases)} passed in {total:.2f}s")
    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
