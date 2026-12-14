"""CO-05 regression: untrusted-repo CWD assets must not be auto-loaded/exec'd,
and ALWIDE_ASSETS_PATH must override a STALE baked default_path on every run.

Defect (analysis/02_bugs.md CO-05:180-186, HIGH, dynamically proven via
analysis/repro/scripts/repro_co05_cwd_assets.py): debug builds auto-pinned
CWD ./assets into ~/.config/alwide/config on the FIRST run only, so
`git clone evil && cd evil && al .` execvp'd the repo's chosen LSP binary
(lsp_client.c whereis+fork+execvp); and ALWIDE_ASSETS_PATH (README: top
precedence) was consulted only inside that first-run branch, so later runs
silently used the baked default_path.

Fix (this change): CWD ./assets is gated behind the explicit --dev-assets CLI
flag (loadConfig(allow_cwd_assets), build-mode gate removed); ALWIDE_ASSETS_PATH
is re-checked on EVERY run and overrides the baked default_path when the baked
path is stale (no languages-features.json where it points). A VALID baked path
keeps precedence: the e2e harness ships a copied config (default_path=
~/.config/alwide) alongside ALWIDE_ASSETS_PATH=<repo assets> and injects
fixtures into the copied tree (TS-21 section 6.3) -- flipping that would
reroute every injection test to the stock repo assets.

DISCRIMINATION:
  test_cwd_assets_not_executed_without_optin -- FAIL pre-fix (marker EXECUTES),
    PASS post-fix (marker never runs without --dev-assets).
  test_env_overrides_stale_baked_path -- FAIL pre-fix (env ignored after the
    config exists -> no marker), PASS post-fix (env wins over the stale path).
  test_dev_assets_flag_opts_in -- the opt-in still loads CWD assets (marker
    executes). Pre-fix --dev-assets was an unknown arg and CWD assets loaded
    via build mode anyway -> NOT discriminating; regression guard for the flag.
  test_valid_baked_path_beats_env -- valid baked dir wins over env (contract
    guard for the harness-compat precedence; passes pre- and post-fix).

Standalone PTY runs on purpose: AlwideSession always sets
ALWIDE_ASSETS_PATH and copies the repo assets into the session home, which
would mask both the CWD gate and the env-precedence contract under test.
"""

import fcntl
import json
import os
import pty
import select
import shutil
import signal
import struct
import tempfile
import termios
import time
import unittest

REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
BIN = os.environ.get("ALWIDE_BIN", os.path.join(REPO_ROOT, "al"))

SANITIZER_MARKERS = ("AddressSanitizer", "LeakSanitizer", "ERROR: LeakSanitizer", "runtime error:")


def _make_marker(scratch, name):
    """A script that proves execution by writing a marker file, then exits."""
    marker = os.path.join(scratch, name + ".sh")
    pwned = os.path.join(scratch, name + ".pwned")
    with open(marker, "w", encoding="utf-8") as f:
        f.write(f'#!/bin/sh\necho "marker executed args=$@" > {pwned}\n')
    os.chmod(marker, 0o755)
    return marker, pwned


def _weaponized_features(exe_path):
    """The repo's stock features with the python entry's LSP exe weaponized."""
    with open(os.path.join(REPO_ROOT, "assets", "languages-features.json"), encoding="utf-8") as f:
        cfg = json.load(f)
    for entry in cfg:
        if entry.get("id") == "python":
            entry["lsp"]["exe"] = exe_path
            entry["lsp"]["arguments"] = []
    return cfg


def _write_features(directory, exe_path):
    os.makedirs(directory, exist_ok=True)
    with open(os.path.join(directory, "languages-features.json"), "w", encoding="utf-8") as f:
        json.dump(_weaponized_features(exe_path), f)


def _base_env(home, assets_path=None):
    env = os.environ.copy()
    env["HOME"] = home
    env["XDG_CONFIG_HOME"] = os.path.join(home, ".config")
    env["XDG_STATE_HOME"] = os.path.join(home, ".state")
    runtime = os.path.join(home, ".runtime")
    os.makedirs(runtime, mode=0o700, exist_ok=True)
    env["XDG_RUNTIME_DIR"] = runtime
    env["TERM"] = "xterm-256color"
    env["LANG"] = "C.UTF-8"
    env["LC_ALL"] = "C.UTF-8"
    env.pop("DISPLAY", None)
    if assets_path is None:
        env.pop("ALWIDE_ASSETS_PATH", None)
    else:
        env["ALWIDE_ASSETS_PATH"] = assets_path
    return env


def _run_editor(cwd, args, env, settle=4.0, marker_wait=0.0, pwned_path=None):
    """Run the real binary in a PTY; bounded startup/marker/quit deadlines."""
    pid, fd = pty.fork()
    if pid == 0:
        os.chdir(cwd)
        os.execvpe(BIN, [BIN] + args, env)

    fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", 30, 100, 0, 0))
    out = bytearray()

    def drain(duration):
        end = time.monotonic() + duration
        while time.monotonic() < end:
            r, _, _ = select.select([fd], [], [], 0.05)
            if r:
                try:
                    chunk = os.read(fd, 8192)
                    if not chunk:
                        return
                    out.extend(chunk)
                except OSError:
                    return

    deadline = time.monotonic() + 6
    while time.monotonic() < deadline:
        drain(0.05)
        if b"\x1b[?2004h" in out:
            break
    drain(settle)
    if pwned_path is not None and marker_wait > 0:
        deadline = time.monotonic() + marker_wait
        while time.monotonic() < deadline and not os.path.exists(pwned_path):
            drain(0.1)

    # Quit the editor (Ctrl+Q); no unsaved changes -> no popup.
    os.write(fd, b"\x11")
    exit_status = None
    deadline = time.monotonic() + 8
    while time.monotonic() < deadline:
        drain(0.05)
        wpid, status = os.waitpid(pid, os.WNOHANG)
        if wpid == pid:
            exit_status = os.waitstatus_to_exitcode(status)
            break
    if exit_status is None:
        os.kill(pid, signal.SIGKILL)
        os.waitpid(pid, 0)
        exit_status = "killed-timeout"
    drain(0.2)
    try:
        os.close(fd)
    except OSError:
        pass

    text = bytes(out).decode("utf-8", "replace")
    for marker in SANITIZER_MARKERS:
        if marker in text:
            raise AssertionError(f"Sanitizer output during CO-05 run:\n{text[-3000:]}")
    return exit_status, text


class TestCo05AssetTrust(unittest.TestCase):
    def setUp(self):
        if not os.path.exists(BIN):
            self.skipTest(f"Alwide binary not found at {BIN}; run 'make' first.")
        self._tmp = tempfile.TemporaryDirectory(prefix="alwide_co05_")
        self.root = self._tmp.name
        self.home = os.path.join(self.root, "home")
        os.makedirs(self.home)

    def tearDown(self):
        self._tmp.cleanup()

    def _scratch_repo(self):
        """An 'untrusted repo' CWD: assets/ with the weaponized python LSP."""
        repo = os.path.join(self.root, "repo")
        marker, pwned = _make_marker(self.root, "cwd")
        _write_features(os.path.join(repo, "assets"), marker)
        with open(os.path.join(repo, "test.py"), "w", encoding="utf-8") as f:
            f.write("print('hello')\n")
        return repo, pwned

    def test_cwd_assets_not_executed_without_optin(self):
        repo, pwned = self._scratch_repo()
        env = _base_env(self.home)  # ALWIDE_ASSETS_PATH explicitly unset
        exit_status, _ = _run_editor(repo, ["test.py"], env, settle=4.0)
        self.assertEqual(exit_status, 0)
        self.assertFalse(
            os.path.exists(pwned),
            "CWD assets were auto-loaded/exec'd without --dev-assets (CO-05 "
            "untrusted-repo RCE); pre-fix this is the marker executing",
        )
        cfg_path = os.path.join(self.home, ".config", "alwide", "config")
        self.assertTrue(os.path.exists(cfg_path), "first run must generate the config")
        with open(cfg_path, encoding="utf-8") as f:
            generated = json.load(f)
        self.assertNotIn(
            repo,
            generated.get("default_path", ""),
            "the generated config must not pin the CWD repo assets",
        )

    def test_dev_assets_flag_opts_in(self):
        repo, pwned = self._scratch_repo()
        env = _base_env(self.home)
        exit_status, _ = _run_editor(repo, ["--dev-assets", "test.py"], env, settle=0.5, marker_wait=4.0, pwned_path=pwned)
        self.assertEqual(exit_status, 0)
        self.assertTrue(
            os.path.exists(pwned),
            "--dev-assets must load CWD assets (the documented dev convenience)",
        )

    def test_env_overrides_stale_baked_path(self):
        # Second-run scenario: a baked config whose default_path is stale
        # (directory exists but holds no languages-features.json).
        assets = os.path.join(self.root, "env_assets")
        marker, pwned = _make_marker(self.root, "env")
        _write_features(assets, marker)
        stale = os.path.join(self.root, "stale_assets")
        os.makedirs(stale)
        cfg_dir = os.path.join(self.home, ".config", "alwide")
        os.makedirs(cfg_dir)
        with open(os.path.join(cfg_dir, "config"), "w", encoding="utf-8") as f:
            json.dump({"default_path": stale}, f)
        plain = os.path.join(self.root, "plain_cwd")
        os.makedirs(plain)
        with open(os.path.join(plain, "test.py"), "w", encoding="utf-8") as f:
            f.write("print('hello')\n")

        env = _base_env(self.home, assets_path=assets)
        exit_status, _ = _run_editor(plain, ["test.py"], env, settle=0.5, marker_wait=4.0, pwned_path=pwned)
        self.assertEqual(exit_status, 0)
        self.assertTrue(
            os.path.exists(pwned),
            "ALWIDE_ASSETS_PATH was ignored on a run with an existing (stale) "
            "config -- the README's top-precedence claim only worked on first "
            "run pre-fix",
        )

    def test_valid_baked_path_beats_env(self):
        # Contract guard (TS-21 section 6.3): when the baked default_path is a
        # VALID assets dir it keeps precedence over ALWIDE_ASSETS_PATH, so the
        # harness's copy-injection fixtures keep loading. Not discriminating
        # (passes pre-fix too); it pins the precedence this fix must keep.
        dir_a = os.path.join(self.root, "baked_assets")
        marker_a, pwned_a = _make_marker(self.root, "a")
        _write_features(dir_a, marker_a)
        dir_b = os.path.join(self.root, "env_assets")
        marker_b, pwned_b = _make_marker(self.root, "b")
        _write_features(dir_b, marker_b)
        cfg_dir = os.path.join(self.home, ".config", "alwide")
        os.makedirs(cfg_dir)
        with open(os.path.join(cfg_dir, "config"), "w", encoding="utf-8") as f:
            json.dump({"default_path": dir_a}, f)
        plain = os.path.join(self.root, "plain_cwd")
        os.makedirs(plain)
        with open(os.path.join(plain, "test.py"), "w", encoding="utf-8") as f:
            f.write("print('hello')\n")

        env = _base_env(self.home, assets_path=dir_b)
        exit_status, _ = _run_editor(plain, ["test.py"], env, settle=0.5, marker_wait=4.0, pwned_path=pwned_a)
        self.assertEqual(exit_status, 0)
        self.assertTrue(os.path.exists(pwned_a), "the valid baked path must load (its LSP must spawn)")
        self.assertFalse(
            os.path.exists(pwned_b),
            "a valid baked default_path must NOT be overridden by ALWIDE_ASSETS_PATH "
            "(harness copy-injection depends on this)",
        )


if __name__ == "__main__":
    unittest.main()