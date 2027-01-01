# SPDX-License-Identifier: GPL-3.0-or-later
"""Drive the two-screen setup wizard and its optional settings through a real PTY.

CPU-only. Uses a driverless environment, a loopback TCP listener for the
optional reachability check, and temporary HOME/XDG directories. Never contacts
a pool, starts mining or inspects live hardware.
"""
import codecs
import fcntl
import json
import os
import pathlib
import pty
import re
import select
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import termios
import time

program = str(pathlib.Path(sys.argv[1]).resolve())
fake_nvml = str(pathlib.Path(sys.argv[2]).resolve())
source_root = pathlib.Path(__file__).resolve().parents[1]
checks = 0


def check(ok, why):
    global checks
    if not ok:
        raise AssertionError(why)
    checks += 1


ANSI = re.compile(r"\x1b\[[0-9;?]*[A-Za-z]|\x1b\][^\x07]*\x07")


def strip_ansi(text):
    return ANSI.sub("", text)


class Wizard:
    def __init__(self, root, config=None, width=80, height=24, env_extra=None, profile=None, executable=program):
        env = {
            "HOME": str(root / "home"),
            "XDG_CONFIG_HOME": str(root / "config"),
            "XDG_STATE_HOME": str(root / "state"),
            "TST_CUDA_DRIVER_LIB": "/nonexistent/libcuda.so.1",
            "TST_NVML_LIBRARY": "/nonexistent/libnvidia-ml.so.1",
            "TST_NVAPI_LIBRARY": "/nonexistent/libnvidia-api.so.1",
            "LANG": "C.UTF-8",
            "LC_ALL": "C.UTF-8",
            "TERM": "xterm-256color",
            "PATH": os.environ.get("PATH", "/usr/bin:/bin"),
        }
        for name in ("TST_MINER_CONFIG", "TST_MINER_PROFILE", "TST_MINER_PREFERENCES", "NO_COLOR", "COLUMNS"):
            env.pop(name, None)
        if env_extra:
            env.update(env_extra)
        pathlib.Path(env["HOME"]).mkdir(parents=True, exist_ok=True)
        self.master, slave = pty.openpty()
        fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", height, width, 0, 0))
        self.env = env
        args = [str(executable), "--setup"]
        if config is not None:
            args += ["--config", str(config)]
        if profile is not None:
            args += ["--profile", profile]
        self.process = subprocess.Popen(args, stdin=slave, stdout=slave, stderr=slave,
                                        env=env, close_fds=True, start_new_session=True)
        os.close(slave)
        self.text = ""
        self.decoder = codecs.getincrementaldecoder("utf-8")(errors="replace")
        self.position = 0

    def read(self, timeout=0.2):
        deadline = time.time() + timeout
        while time.time() < deadline:
            ready, _, _ = select.select([self.master], [], [], 0.05)
            if not ready:
                continue
            try:
                data = os.read(self.master, 65536)
            except OSError:
                return
            if not data:
                return
            self.text += self.decoder.decode(data)

    def expect(self, needle, timeout=8):
        deadline = time.time() + timeout
        while time.time() < deadline:
            self.read(0.1)
            found = self.text.find(needle, self.position)
            if found != -1:
                self.position = found + len(needle)
                return
            if self.process.poll() is not None and not self.text[self.position:]:
                break
        raise AssertionError(f"expected {needle!r}; recent output:\n{strip_ansi(self.text[-1500:])}")

    def send(self, keys, delay=0.03):
        os.write(self.master, keys.encode())
        time.sleep(delay)
        self.read(0.1)

    def enter(self, delay=0.03):
        self.send("\r", delay)

    def left(self, delay=0.03):
        self.send("\x1b[D", delay)

    def wait(self, timeout=6):
        deadline = time.time() + timeout
        while time.time() < deadline:
            self.read(0.1)
            if self.process.poll() is not None:
                self.read(0.2)
                return self.process.returncode
        raise AssertionError("wizard did not exit")

    def kill(self):
        if self.process.poll() is None:
            os.killpg(self.process.pid, signal.SIGKILL)
        try:
            os.close(self.master)
        except OSError:
            pass


def config_path(root):
    return root / "config" / "tst-swap-miner" / "config.json"


def validate(path):
    result = subprocess.run([program, "--validate-config", str(path)],
                            capture_output=True, text=True, timeout=15)
    return result


def lines_of(text):
    return strip_ansi(text).splitlines()


def compile_fake_driver(root, name="libfakecuda.so", *flags):
    root.mkdir(parents=True, exist_ok=True)
    source = root / (name + ".c")
    source.write_text((source_root / "tests/fixtures/synthetic_cuda_driver.c").read_text())
    library = root / name
    result = subprocess.run(["cc", "-shared", "-fPIC", "-O0", *flags,
                             "-o", str(library), str(source)],
                            capture_output=True, text=True)
    check(result.returncode == 0, "fake driver compile failed: " + result.stderr)
    return library



TAB, UP, DOWN, RIGHT, LEFT = "\t", "\x1b[A", "\x1b[B", "\x1b[C", "\x1b[D"
SPACE = " "


def screen_text(wizard):
    """Plain text of the most recently drawn screen."""
    wizard.read(0.12)
    return strip_ansi(wizard.text.split("\x1b[2J\x1b[H")[-1])


def flat(text):
    return " ".join(text.replace("\u258c", " ").split())


def focused(wizard):
    screen = screen_text(wizard)
    for line in screen.splitlines():
        line = line.strip()
        if line.startswith(("› ", "> ")):
            return line[2:].strip()
    raise AssertionError("no focused control: " + screen)


def focus(wizard, label):
    for _ in range(12):
        if focused(wizard).startswith(label) or focused(wizard).startswith("[ " + label):
            return
        wizard.send(TAB)
    raise AssertionError(f"cannot focus {label!r}: " + screen_text(wizard))


def choose(wizard, label):
    focus(wizard, label)
    wizard.enter()


def cancel(wizard):
    wizard.send("\x1b")
    wizard.expect("Cancel setup?")
    wizard.send("y")
    wizard.expect("Setup cancelled")
    check(wizard.wait() == 0, "cancel exit code")


def begin(wizard):
    wizard.expect("1 OF 2")
    wizard.expect("Connect to your pool")


def fill_connection(wizard, primary="pool.example:3333", login="PUBLIC-WALLET", preview=False):
    if primary is not None:
        check(focused(wizard).startswith("Pool address"), "initial focus is not the pool")
        wizard.send(primary)
        wizard.enter()
        check(focused(wizard).startswith("Wallet / login"), "Enter did not move to wallet")
        wizard.send(login)
        wizard.enter()
    check(focused(wizard).startswith("[ Continue"), "Continue is not focused after valid fields")
    if preview: capture(wizard, "1. Connection, 80 × 24, required fields entered", 80, 24)
    wizard.enter()
    wizard.expect("2 OF 2")
    wizard.expect("Ready to save")


def to_finish(wizard, primary="pool.example:3333", login="PUBLIC-WALLET"):
    begin(wizard)
    fill_connection(wizard, primary, login)


def save_exit(wizard):
    choose(wizard, "Save and exit")
    wizard.expect("Setup complete")
    check(wizard.wait() == 0, "save-and-exit requires another confirmation or failed")


def customize(wizard, category):
    choose(wizard, "Customize settings")
    wizard.expect("CUSTOMIZE")
    choose(wizard, category)


def done_category(wizard):
    choose(wizard, "Done")
    wizard.expect("Customize settings")
    check(focused(wizard).startswith("[ Done"), "Done not focused after category")


def settings(path, profile=None):
    doc = json.loads(path.read_text())
    return doc["profiles"][profile or doc["default_profile"]]


def fixture_config(root, **extra):
    path = config_path(root)
    path.parent.mkdir(parents=True, exist_ok=True)
    defaults = {"pool": {"endpoints": ["pool.example:3333"], "login": "PUBLIC-WALLET"}}
    defaults.update(extra)
    path.write_text(json.dumps({"schema_version": 1, "default_profile": "keep", "defaults": defaults,
                                "profiles": {"keep": {}, "keeper": {"worker": {"cpu_workers": 1}}}}))
    check(validate(path).returncode == 0, "invalid existing config fixture")
    return path


def gpu_env(driver, thermals="core-only", **extra):
    return {"TST_CUDA_DRIVER_LIB": str(driver), "FAKE_DRIVER_VERSION": "13050",
            "TST_NVML_LIBRARY": fake_nvml, "TST_FAKE_NVML_THERMALS": thermals,
            "TST_FAKE_NVML_PCI": "0000:01:00.0", **extra}


previews = []


def capture(wizard, title, width=None, height=None):
    screen = screen_text(wizard)
    if width:
        check(all(len(line) <= width for line in screen.splitlines()), f"{title}: exceeds terminal width")
    if height:
        check(len(screen.splitlines()) < height, f"{title}: exceeds terminal height")
    previews.append((title, "\n".join(line.rstrip() for line in screen.splitlines()).rstrip()))


def run_normal(root, driver):
    # A supported synthetic GPU with NVML core+hotspot+memory readings.
    wizard = Wizard(root, width=80, env_extra=gpu_env(driver, "all"))
    try:
        begin(wizard)
        screen = screen_text(wizard)
        check(screen.count("▕") == 2 and screen.count("▏") == 2 and "▌" in screen, "input boxes/cursor missing")
        check("pool.example:3333" in screen and "Public wallet address or pool login" in screen, "missing placeholders")
        check("Backup pool" not in screen and "Guardian" not in screen and "Advanced mode" not in screen, "normal connection is cluttered")
        check("\x1b[38;2;" in wizard.text, "default ANSI colors missing")
        capture(wizard, "1. Connection, 80 × 24, empty fields", 80, 24)
        fill_connection(wizard, preview=True)
        screen = screen_text(wizard)
        check(focused(wizard).startswith("[ Save and start mining"), "start is not recommended by default")
        check("automatic settings" in screen and "Guardian" in screen and "GPU 80 C" in screen, "recommended hardware/protection missing")
        check("PUBLIC-WALLET" not in screen and "Aurel" not in screen and "Observatory" not in screen, "optional or private content leaked into normal path")
        check("Ctrl-C stops it" in screen, "foreground consent not explained")
        check(not config_path(root).exists(), "configuration saved before an explicit action")
        check("\x1b[1;38;2;30;30;46;48;2;203;166;247m" in wizard.text, "primary action not visually highlighted")
        capture(wizard, "2. Finish, 80 × 24, supported synthetic GPU", 80, 24)
        wizard.send(DOWN)
        check(focused(wizard).startswith("[ Save and exit"), "down did not move to save-only")
        wizard.send(UP)
        check(focused(wizard).startswith("[ Save and start mining"), "up did not return to primary action")
        save_exit(wizard)
    finally:
        wizard.kill()
    path = config_path(root)
    check(validate(path).returncode == 0, "saved normal config invalid")
    cfg = settings(path)
    check(cfg["pool"]["endpoints"] == ["pool.example:3333"] and cfg["pool"]["login"] == "PUBLIC-WALLET", "connection values lost")
    check(cfg["device"]["memory_layout"] == "auto", "automatic layout lost")
    check(cfg["guardian"]["core_c"] == 80 and cfg["guardian"]["hotspot_c"] == 95 and cfg["guardian"]["memory_c"] == 95, "full coverage limits incorrect")
    check(cfg["guardian"]["pci"] == "0000:01:00.0" and cfg["guardian"]["directory"], "Guardian identity absent")
    check(cfg["statistics"]["persist"] and cfg["statistics"]["history_enabled"], "local statistics defaults wrong")
    check(cfg["console"]["compact"] and not cfg["console"]["accepted_notifications"] and cfg["console"]["summary_interval_ms"] == 180000, "console defaults wrong")
    check(cfg["observatory"]["monitor_port"] is None and not cfg["observatory"]["advanced_thermal"], "optional monitoring unexpectedly enabled")


def run_validation_cancel(root):
    wizard = Wizard(root)
    try:
        begin(wizard)
        wizard.send("invalid")
        wizard.enter()
        check("✗" in screen_text(wizard) and focused(wizard).startswith("Pool address"), "invalid pool did not keep focus")
        wizard.send("\x7f" * len("invalid") + "pool.example:3333")
        wizard.enter()
        wizard.enter()
        check("required" in screen_text(wizard) and focused(wizard).startswith("Wallet / login"), "empty login accepted")
        wizard.send("PUBLIC-WALLET")
        wizard.send(TAB)
        check(focused(wizard).startswith("[ Continue"), "tab failed")
        wizard.send("\x1b[Z")
        check(focused(wizard).startswith("Wallet / login"), "Shift-Tab failed")
        wizard.enter()
        wizard.enter()
        wizard.expect("Ready to save")
        choose(wizard, "Back")
        check(focused(wizard).startswith("[ Continue"), "back lost valid fields")
        check("PUBLIC-WALLET" in screen_text(wizard), "back lost entered login")
        wizard.enter()
        cancel(wizard)
    finally:
        wizard.kill()
    check(not config_path(root).exists(), "cancel saved configuration")


def run_unavailable(root, env=None, width=40, ascii_only=True, preview=True):
    env = dict(env or {})
    if ascii_only:
        env.update({"NO_COLOR": "1", "LANG": "C", "LC_ALL": "C"})
    wizard = Wizard(root, width=width, env_extra=env)
    try:
        begin(wizard)
        if preview: capture(wizard, f"1. Connection, {width} × 24, ASCII fallback", width, 24)
        fill_connection(wizard)
        screen = flat(screen_text(wizard))
        check("Mining unavailable" in screen and "Save and start mining (unavailable)" in screen, "blocked hardware falsely offered start")
        check(focused(wizard).startswith("[ Save and exit"), "safe finish not focused on unavailable hardware")
        check("Guardian" in screen and "Unavailable - no temperature sensors" in screen, "Guardian unavailability not disclosed")
        if preview: capture(wizard, f"2. Finish, {width} × 24, unavailable GPU", width, 24)
        customize(wizard, "Hardware and Guardian")
        screen = flat(screen_text(wizard))
        check("Enabled (unavailable)" in screen and "12G (unavailable)" in screen and "8G (unavailable)" in screen, "unavailable controls not marked")
        check(focused(wizard).startswith("[ Done"), "unavailable hardware choices could receive focus")
        wizard.send(SPACE)  # Done, not a hardware change
        wizard.expect("Customize settings")
        choose(wizard, "Additional monitoring")
        screen = flat(screen_text(wizard))
        check("Aurel adds optional temperatures; reliable VRAM junction arms Guardian." in screen,
              "Aurel/Guardian relationship unclear")
        check("Enabled (unavailable)" in screen and "Install library (unavailable)" in screen, "unavailable Aurel actions not marked")
        check(focused(wizard).startswith("Local dashboard"), "unavailable Aurel options could receive focus")
        if preview: capture(wizard, f"Optional monitoring, {width} × 24, unavailable Aurel", width, 24)
        done_category(wizard)
        choose(wizard, "Done")
        save_exit(wizard)
        if ascii_only:
            check("\x1b[38;2;" not in wizard.text, "NO_COLOR emitted ANSI color")
            check(all(ord(ch) < 128 for ch in strip_ansi(wizard.text)), "ASCII fallback emitted Unicode")
    finally:
        wizard.kill()
    cfg = settings(config_path(root))
    check(cfg["guardian"]["directory"] is None and not cfg["observatory"]["advanced_thermal"], "unavailable protection or Aurel became enabled")
    check(cfg["device"]["memory_layout"] == "auto", "unavailable layout selected")
    check(not (root / "home" / ".cache" / "tst-swap-miner" / "aurel").exists(), "unavailable installation created acquisition cache")


def run_optional(root, driver):
    listener = socket.socket()
    listener.bind(("127.0.0.1", 0))
    listener.listen(1)
    listener.settimeout(5)
    port = listener.getsockname()[1]
    wizard = Wizard(root, env_extra=gpu_env(driver, "core-only", FAKE_TOTAL_MIB="8192", FAKE_FREE_MIB="8192"))
    try:
        to_finish(wizard, f"127.0.0.1:{port}")
        choose(wizard, "Customize settings")
        capture(wizard, "Optional customization menu, 80 × 24", 80, 24)
        choose(wizard, "Pool and worker")
        wizard.send("backup.example:4444")
        wizard.enter()
        wizard.send("demo-worker-secret")
        check("demo-worker-secret" not in strip_ansi(wizard.text) and "******************" in screen_text(wizard), "worker field leaked")
        wizard.enter()
        wizard.enter()
        wizard.expect("Pool reachable")
        connection, _ = listener.accept()
        with connection:
            connection.settimeout(1)
            check(connection.recv(64) == b"", "connectivity check sent protocol bytes")
        check("✓" in screen_text(wizard), "reachability success banner missing")
        listener.close()
        wizard.enter()
        wizard.expect("Pool NOT reachable")
        check("✗" in screen_text(wizard), "reachability failure banner missing")
        done_category(wizard)
        choose(wizard, "Hardware and Guardian")
        check("12G (unavailable)" in flat(screen_text(wizard)), "unsupported 12G not disabled")
        focus(wizard, "Memory layout")
        wizard.send(RIGHT)  # skips unavailable 12G, chooses 8G
        check("◉ 8G" in screen_text(wizard), "choice navigation did not skip unsupported layout")
        done_category(wizard)
        choose(wizard, "Additional monitoring")
        focus(wizard, "Local dashboard")
        wizard.send(SPACE)
        wizard.send(TAB)
        check(focused(wizard).startswith("Dashboard port"), "enabled dashboard port not accessible")
        wizard.send("\x7f" * 4 + "9420")
        done_category(wizard)
        choose(wizard, "Display and statistics")
        focus(wizard, "Keep history")
        wizard.send(SPACE)
        focus(wizard, "Electricity rate")
        wizard.send("0.18")
        focus(wizard, "Console")
        wizard.send(SPACE)
        focus(wizard, "Notifications")
        wizard.send(RIGHT)
        done_category(wizard)
        choose(wizard, "Profile and file")
        focus(wizard, "Profile name")
        wizard.send("\x7f" * 7 + "custom")
        focus(wizard, "Configuration file")
        path = root / "custom.json"
        # Clear the complete path (the rendered field may show only the tail).
        wizard.send("\x7f" * len(str(config_path(root))) + str(path))
        done_category(wizard)
        choose(wizard, "Done")
        save_exit(wizard)
    finally:
        wizard.kill()
        listener.close()
    cfg = settings(path, "custom")
    check(validate(path).returncode == 0, "customized config invalid")
    check(cfg["pool"]["endpoints"] == [f"127.0.0.1:{port}", "backup.example:4444"], "backup not saved")
    check(cfg["pool"]["password"] == "demo-worker-secret", "worker credential not saved")
    check(cfg["device"]["memory_layout"] == "8g", "layout choice not saved")
    check(cfg["guardian"]["core_c"] == 80 and cfg["guardian"]["hotspot_c"] == 0 and cfg["guardian"]["memory_c"] == 0, "core-only Guardian recommendation incorrect")
    check(cfg["observatory"]["monitor_port"] == 9420, "dashboard port not saved")
    check(cfg["statistics"]["persist"] and not cfg["statistics"]["history_enabled"] and cfg["statistics"]["electricity_rate_per_kwh"] == .18, "statistics settings not saved")
    check(not cfg["console"]["compact"] and cfg["console"]["accepted_notifications"], "console settings not saved")


def run_start(root, driver):
    # Reconstruct the shipping layout using the actual launcher and CPU CLI,
    # with inert solvers that record argv and terminal inheritance instead of mining.
    package = root / "miner package"
    package.mkdir(parents=True)
    launcher = package / "tst-miner"
    cli = package / "tst-cli"
    if os.environ.get("TST_TEST_PACKAGE_DIR"):
        extracted = pathlib.Path(os.environ["TST_TEST_PACKAGE_DIR"])
        shutil.copy2(extracted / "tst-miner", launcher)
        shutil.copy2(extracted / "tst-cli", cli)
    else:
        shutil.copy2(program, cli)
        yyjson = root / "yyjson.o"
        subprocess.run(["cc", "-std=c99", "-O0", "-DYYJSON_DISABLE_UTILS=1",
                        "-DYYJSON_DISABLE_NON_STANDARD=1", "-DYYJSON_DISABLE_FAST_FP_CONV=1",
                        "-c", str(source_root / "third_party/yyjson/yyjson.c"),
                        "-o", str(yyjson)], check=True)
        subprocess.run(["c++", "-std=c++20", "-O0",
                        "-I" + str(source_root / "include"), "-I" + str(source_root / "src/cli"),
                        "-I" + str(source_root / "third_party/yyjson"),
                        str(source_root / "research/x10.17-relay/cuda/ship_launcher_linux.cpp"),
                        str(source_root / "src/cli/hardware.cpp"), str(source_root / "src/config/config.cpp"),
                        str(yyjson), "-ldl", "-o", str(launcher)], check=True)
    marker = root / "solver-dispatch.json"
    for name in ("tst-miner-8g", "tst-miner-12g"):
        solver = package / name
        solver.write_text("#!/usr/bin/env python3\n"
                          "import json, os, pathlib, sys\n"
                          "args = sys.argv[1:]\n"
                          "config = pathlib.Path(args[args.index('--config') + 1])\n"
                          "pathlib.Path(os.environ['TST_TEST_MARKER']).write_text(json.dumps({\n"
                          "    'solver': pathlib.Path(sys.argv[0]).name, 'args': args,\n"
                          "    'tty': all(os.isatty(fd) for fd in (0, 1, 2)),\n"
                          "    'saved': config.is_file()}))\n"
                          "sys.exit(37)\n")
        solver.chmod(0o755)

    env = gpu_env(driver, TST_TEST_MARKER=str(marker))
    profile = "owner-playtest"
    for action in ("save", "start-12g", "start-8g", "missing"):
        path = root / action / "config with spaces; test.json"
        if action == "missing":
            launcher.unlink()
        case_env = dict(env)
        preferences = root / "console-preferences.json"
        preferences.write_text(json.dumps({"compact": action == "start-8g"}))
        case_env["TST_MINER_PREFERENCES"] = str(preferences)
        if action == "start-8g":
            case_env.update(FAKE_TOTAL_MIB="8192", FAKE_FREE_MIB="8192")
        wizard = Wizard(root / action, config=path, profile=profile, env_extra=case_env,
                        executable=cli if action == "missing" else launcher)
        try:
            to_finish(wizard)
            check(not path.exists() and not marker.exists(), "saved or launched before explicit consent")
            check(focused(wizard).startswith("[ Save and start mining"), "start not focused")
            if action == "start-8g":
                customize(wizard, "Display and statistics")
                focus(wizard, "Console")
                wizard.send(RIGHT)
                done_category(wizard)
                choose(wizard, "Done")
                focus(wizard, "Save and start mining")
            if action == "save":
                save_exit(wizard)
                check(not marker.exists(), "Save and exit launched a solver")
            else:
                wizard.enter()  # only explicit consent needed
                wizard.expect("Starting mining")
                code = wizard.wait()
                output = strip_ansi(wizard.text)
                check("Start mining now?" not in output, "redundant mining consent required")
                if action == "missing":
                    check(code != 0 and "packaged miner launcher is missing or inaccessible" in output,
                          "missing sibling launcher did not fail clearly")
                    check(not marker.exists(), "missing launcher unexpectedly dispatched")
                else:
                    layout = action.removeprefix("start-")
                    check(code == 37 and marker.is_file(), "foreground solver exit was not propagated")
                    dispatch = json.loads(marker.read_text())
                    check(dispatch == {"solver": "tst-miner-" + layout,
                                       "args": ["--run", "--config", str(path), "--profile", profile,
                                                "--console", "detailed" if action == "start-8g" else "compact",
                                                "--mem-mode", layout], "tty": True, "saved": True},
                          "packaged launcher selected the wrong solver or changed arguments: " + repr(dispatch))
                    marker.unlink()
            check(path.is_file() and validate(path).returncode == 0, "saved config missing or invalid")
            check(settings(path, profile)["pool"]["login"] == "PUBLIC-WALLET", "wrong profile saved")
            check(settings(path, profile)["console"]["compact"] == (action != "start-8g"),
                  "saved console mode differs from wizard choice")
        finally:
            wizard.kill()


def run_existing(root, driver, cancel_first=False):
    guard = {"directory": str(root / "guardian"), "pci": "0000:01:00.0", "core_c": 73,
             "hotspot_c": 88, "memory_c": 89, "hysteresis": 6, "minimum_gps": 124}
    path = fixture_config(root, guardian=guard,
        pool={"endpoints": ["pool.example:3333", "backup.example:4444", "third.example:5555"], "login": "PUBLIC-WALLET", "password": "masked"},
        device={"memory_layout": "8g"},
        console={"color": "never", "output": "json", "compact": False, "job_notifications": True, "accepted_notifications": False},
        statistics={"persist": True, "history_enabled": False, "electricity_rate_per_kwh": .12345678, "currency": "EUR"},
        observatory={"monitor_port": 9433})
    before = path.read_bytes()
    wizard = Wizard(root, env_extra=gpu_env(driver, "all"))
    try:
        to_finish(wizard, None)
        check("GPU 73 C" in screen_text(wizard) and "memory 89 C" in screen_text(wizard), "existing limits not shown")
        choose(wizard, "Save and exit")
        wizard.expect("Profile already exists")
        if cancel_first:
            cancel(wizard)
        else:
            wizard.send("n")
            wizard.expect("New profile name")
            wizard.send("\x7f" * len("keep-2") + "new")
            wizard.enter()
            wizard.expect("Ready to save")
            save_exit(wizard)
    finally:
        wizard.kill()
    if cancel_first:
        check(path.read_bytes() == before, "cancelled profile replacement modified file")
        return
    cfg = settings(path, "new")
    check(all(cfg["guardian"][k] == v for k, v in guard.items()), "existing strict protection changed")
    check(cfg["device"]["memory_layout"] == "8g" and cfg["pool"]["endpoints"][-1] == "third.example:5555", "existing layout or additional pools lost")
    check(cfg["console"]["output"] == "json" and cfg["console"]["job_notifications"] and not cfg["console"]["accepted_notifications"], "existing console settings lost")
    check(cfg["statistics"]["currency"] == "EUR" and cfg["statistics"]["electricity_rate_per_kwh"] == .12345678 and not cfg["statistics"]["history_enabled"], "existing statistics settings changed")
    check(cfg["observatory"]["monitor_port"] == 9433, "existing dashboard port reset")
    check(settings(path, "keeper")["worker"]["cpu_workers"] == 1 and settings(path, "keep")["guardian"]["core_c"] == 73, "other profiles overwritten")


def run_guardian_conflict(root, driver, thermals, resolve, multi=False):
    guard = {"directory": str(root / "guardian"), "pci": "0000:01:00.0", "core_c": 73,
             "hotspot_c": 88, "memory_c": 89, "hysteresis": 6, "minimum_gps": 124}
    extra = {"multi_gpu": {"enabled": True, "devices": ["0", "1"]}} if multi else {}
    path = fixture_config(root, guardian=guard, **extra)
    before = path.read_bytes()
    wizard = Wizard(root, env_extra=gpu_env(driver, thermals, FAKE_COUNT="2" if multi else "1"))
    try:
        to_finish(wizard, None)
        screen = flat(screen_text(wizard))
        check("Resolve protection settings before saving" in screen and "Save and exit (unavailable)" in screen and "Save and start mining (unavailable)" in screen, "incompatible existing protection did not block save/start")
        check(focused(wizard).startswith("[ Customize settings"), "resolution not focused")
        if resolve != "cancel" and not multi: capture(wizard, f"Existing Guardian conflict ({thermals}, {resolve}), 80 × 24", 80, 24)
        wizard.enter()
        check(focused(wizard).startswith("[ Hardware and Guardian"), "resolution category not focused")
        wizard.enter()
        check("configured sensors unavailable" in flat(screen_text(wizard)), "missing sensor warning")
        if resolve == "cancel":
            cancel(wizard)
            check(path.read_bytes() == before, "cancelled protection conflict changed config")
            return
        if resolve == "repair":
            check(focused(wizard).startswith("[ Use supported temperature limits"), "recommended repair not focused")
            capture(wizard, "Optional Guardian resolution, 80 × 24", 80, 24)
            wizard.enter()
            wizard.expect("Change Guardian temperature protection?")
            wizard.send("n")
            check("configured sensors unavailable" in flat(screen_text(wizard)), "declining repair modified limits")
            wizard.enter()
            wizard.expect("Change Guardian temperature protection?")
            wizard.send("y")
        elif resolve == "keep":
            choose(wizard, "Keep protection and save only")
            wizard.expect("Keep existing protection?")
            wizard.send("y")
        else:
            focus(wizard, "Guardian")
            wizard.send(SPACE)
            wizard.expect("Disable Guardian protection?")
            wizard.send("n")
            check("configured sensors unavailable" in flat(screen_text(wizard)), "declining disable modified limits")
            wizard.send(SPACE)
            wizard.expect("Disable Guardian protection?")
            wizard.send("y")
        done_category(wizard)
        choose(wizard, "Done")
        if resolve == "keep":
            check(focused(wizard).startswith("[ Save and exit") and "Save and start mining (unavailable)" in flat(screen_text(wizard)), "keep-existing allowed mining or failed to focus save-only")
            if not multi: capture(wizard, "Explicitly retained protection, save-only, 80 × 24", 80, 24)
        choose(wizard, "Save and exit")
        wizard.expect("Profile already exists")
        wizard.send("r")
        wizard.expect("Setup complete")
        check(wizard.wait() == 0, "resolved Guardian save failed")
    finally:
        wizard.kill()
    cfg = settings(path)
    if resolve == "repair":
        check(cfg["guardian"]["core_c"] == 73 and cfg["guardian"]["hotspot_c"] == 0 and cfg["guardian"]["memory_c"] == 0 and cfg["guardian"]["minimum_gps"] == 124, "explicit repair lost supported protection")
    elif resolve == "keep":
        check(all(cfg["guardian"][k] == v for k, v in guard.items()), "keep-existing removed protection")
        if multi:
            check(cfg["multi_gpu"] == extra["multi_gpu"], "existing multi-GPU selection changed")
    else:
        check(cfg["guardian"]["directory"] is None, "explicit Guardian disable not applied")


# The Linux pairing Guardian accepts as authoritative for VRAM junction.
QUALIFIED_LINUX_DRIVER = "620.70.10"
UNQUALIFIED_DRIVER = "560.35.03"


def compile_driver_stack(root, name, driver_line):
    """A preload library plus the /proc files it serves for one simulated stack."""
    proc = root / name
    proc.mkdir(parents=True, exist_ok=True)
    (proc / "osrelease").write_text("6.8.0-generic\n")
    (proc / "version").write_text("Linux version 6.8.0-generic (synthetic)\n")
    (proc / "driver_version").write_text(driver_line + "\n")
    library = root / "libsimulated-driver-stack.so"
    if not library.exists():
        result = subprocess.run(["cc", "-shared", "-fPIC", "-O0", "-o", str(library),
                                 str(source_root / "tests/fixtures/simulated_driver_stack.c"), "-ldl"],
                                capture_output=True, text=True)
        check(result.returncode == 0, "driver stack fixture compile failed: " + result.stderr)
    return {"LD_PRELOAD": str(library), "TST_SIMULATED_PROC": str(proc),
            "ASAN_OPTIONS": "verify_asan_link_order=0"}


def run_aurel_default(root, driver, library, mode, stack):
    version = UNQUALIFIED_DRIVER if mode == "unqualified-driver" else QUALIFIED_LINUX_DRIVER
    env = gpu_env(driver, "none", TST_NVAPI_LIBRARY=str(library), TST_FAKE_NVAPI_BUS="1",
                  TST_FAKE_NVML_DRIVER_VERSION=version, **stack)
    if mode == "unsupported":
        env["TST_FAKE_NVAPI_UNSUPPORTED"] = "1"
    if mode == "existing-disabled":
        path = fixture_config(root, observatory={"advanced_thermal": False})
    else:
        path = config_path(root)
    wizard = Wizard(root, env_extra=env)
    try:
        to_finish(wizard, None if mode == "existing-disabled" else "pool.example:3333")
        check(focused(wizard).startswith("[ Save and start mining"), "optional Aurel blocked mining")
        check("Aurel" not in screen_text(wizard), "Aurel added a normal-path prompt")
        if mode == "custom-disabled":
            customize(wizard, "Additional monitoring")
            focus(wizard, "Aurel")
            check("◉ Enabled" in screen_text(wizard), "installed Aurel was not selected by default")
            wizard.send(LEFT)
            done_category(wizard)
            choose(wizard, "Done")
        if mode == "existing-disabled":
            choose(wizard, "Save and exit")
            wizard.expect("Profile already exists")
            wizard.send("r")
            wizard.expect("Setup complete")
            check(wizard.wait() == 0, "existing disabled configuration save failed")
        else:
            save_exit(wizard)
    finally:
        wizard.kill()
    cfg = settings(path)
    # An unqualified driver keeps display-only monitoring but must not arm.
    check(cfg["observatory"]["advanced_thermal"] == (mode in ("installed", "unqualified-driver")),
          f"{mode}: incorrect saved Aurel preference")
    check(cfg["observatory"]["monitor_port"] is None,
          "Aurel enabled unrelated monitoring")
    reliable_junction = mode in ("installed", "custom-disabled")
    if reliable_junction:
        check(cfg["guardian"]["directory"] is not None and
              cfg["guardian"]["core_c"] == 0 and cfg["guardian"]["hotspot_c"] == 0 and
              cfg["guardian"]["memory_c"] == 0 and cfg["guardian"]["memory_junction_c"] == 0,
              "reliable VRAM junction did not arm automatic Guardian protection")
    else:
        check(cfg["guardian"]["directory"] is None,
              "unavailable or unsupported VRAM junction enabled Guardian")
    for data in (".cache", ".local/share"):
        check(not (root / "home" / data / "tst-swap-miner" / "aurel").exists(),
              "automatic detection created an acquisition cache or private installation")


def run_aurel_conflict(root, disable):
    path = fixture_config(root, observatory={"advanced_thermal": True})
    wizard = Wizard(root)
    try:
        to_finish(wizard, None)
        check("Aurel" in screen_text(wizard) and "optional monitoring" in flat(screen_text(wizard)), "existing Aurel unavailability not disclosed")
        check(focused(wizard).startswith("[ Save and exit"), "optional Aurel blocked unrelated saving")
        if disable:
            customize(wizard, "Additional monitoring")
            focus(wizard, "Aurel")
            check("Enabled (unavailable)" in flat(screen_text(wizard)), "existing Aurel shown as selectable")
            wizard.send(RIGHT)  # explicitly selects Disabled, skipping unavailable install
            done_category(wizard)
            choose(wizard, "Done")
        choose(wizard, "Save and exit")
        wizard.expect("Profile already exists")
        wizard.send("r")
        wizard.expect("Setup complete")
        check(wizard.wait() == 0, "Aurel config save failed")
    finally:
        wizard.kill()
    check(settings(path)["observatory"]["advanced_thermal"] == (not disable), "existing optional Aurel changed without user selection")


def run_new_profile(root):
    path = fixture_config(root)
    wizard = Wizard(root, config=path, profile="requested-new")
    try:
        to_finish(wizard, None)
        save_exit(wizard)
    finally:
        wizard.kill()
    doc = json.loads(path.read_text())
    check(doc["default_profile"] == "requested-new" and "keep" in doc["profiles"] and "keeper" in doc["profiles"],
          "requesting an unused profile lost existing profiles")


def run_no_sensors(root, driver):
    wizard = Wizard(root, env_extra=gpu_env(driver, "none"))
    try:
        to_finish(wizard)
        check(focused(wizard).startswith("[ Save and start mining") and "Unavailable - no temperature sensors" in flat(screen_text(wizard)),
              "available GPU with missing Guardian sensors was not disclosed")
        customize(wizard, "Hardware and Guardian")
        check("Enabled (unavailable)" in flat(screen_text(wizard)), "missing Guardian sensors did not disable enable option")
        check(focused(wizard).startswith("Memory layout"), "unavailable Guardian received focus")
        wizard.send(TAB)
        check(focused(wizard).startswith("[ Done"), "Tab selected unavailable Guardian")
        done_category(wizard)
        choose(wizard, "Done")
        save_exit(wizard)
    finally:
        wizard.kill()
    check(settings(config_path(root))["guardian"]["directory"] is None, "Guardian enabled without any sensor")


def run_save_failure(root, driver):
    root.mkdir(parents=True)
    blocked = root / "blocked"
    blocked.write_text("file, not a directory")
    path = blocked / "config.json"
    wizard = Wizard(root, config=path, env_extra=gpu_env(driver))
    try:
        to_finish(wizard)
        wizard.enter()
        wizard.expect("Configuration was not saved")
        check("Starting mining" not in strip_ansi(wizard.text), "mining started despite save failure")
        wizard.enter()
        wizard.expect("Ready to save")
        cancel(wizard)
    finally:
        wizard.kill()
    check(blocked.read_text() == "file, not a directory", "failed save damaged existing path")


def run_ctrl_c(root):
    wizard = Wizard(root)
    try:
        begin(wizard)
        wizard.send("\x03")
        wizard.expect("Setup cancelled")
        check(wizard.wait() == 0, "Ctrl-C cancellation failed")
    finally:
        wizard.kill()
    check(not config_path(root).exists(), "Ctrl-C wrote configuration")


def run_cancel_invalid(root):
    path = config_path(root)
    path.parent.mkdir(parents=True)
    path.write_text("invalid json")
    before = path.read_bytes()
    wizard = Wizard(root)
    try:
        to_finish(wizard)
        choose(wizard, "Save and exit")
        wizard.expect("Replace invalid configuration?")
        cancel(wizard)
    finally:
        wizard.kill()
    check(path.read_bytes() == before, "invalid original replaced without consent")


def run_narrow_custom(root, driver):
    wizard = Wizard(root, width=32, env_extra=gpu_env(driver, "all"))
    try:
        to_finish(wizard)
        capture(wizard, "2. Finish, 32 × 24, supported synthetic GPU", 32, 24)
        customize(wizard, "Display and statistics")
        focus(wizard, "Notifications")
        capture(wizard, "Optional preferences, 32 × 24, scrolled to focused choice", 32, 24)
        wizard.send(SPACE)
        done_category(wizard)
        choose(wizard, "Done")
        cancel(wizard)
    finally:
        wizard.kill()


with tempfile.TemporaryDirectory(prefix="tst-setup-pty-") as temporary:
    base = pathlib.Path(temporary)
    driver = compile_fake_driver(base / "driver")
    if "--aurel-only" in sys.argv[3:]:
        library = base / "libnvidia-api.so.1"
        shutil.copyfile(sys.argv[4], library)
        library.chmod(0o700)
        conventional = compile_driver_stack(base / "stack", "conventional",
            f"NVRM version: NVIDIA UNIX x86_64 Kernel Module  {QUALIFIED_LINUX_DRIVER}  (synthetic)")
        community = compile_driver_stack(base / "stack", "community",
            "NVRM version: nvdriver clean-room module (synthetic)")
        for mode in ("installed", "unavailable", "unsupported", "existing-disabled", "custom-disabled",
                     "unqualified-driver", "community-stack"):
            run_aurel_default(base / mode, driver,
                              base / "missing.so" if mode == "unavailable" else library, mode,
                              community if mode == "community-stack" else conventional)
        print(f"PASS: {checks} Aurel wizard default assertions; synthetic hardware, no mining")
        sys.exit(0)
    if "--handoff-only" in sys.argv[3:]:
        run_start(base / "start", driver)
        print(f"PASS: {checks} packaged setup handoff assertions; synthetic hardware, no mining")
        sys.exit(0)
    run_normal(base / "normal", driver)
    run_validation_cancel(base / "validation")
    run_unavailable(base / "unavailable", width=40)
    run_unavailable(base / "missing-gpu0", gpu_env(driver, "none", FAKE_COUNT="2", FAKE_DEVICE_GET_FAIL_ORDINAL="0"), width=32)
    run_unavailable(base / "unsupported", gpu_env(driver, "none", FAKE_DRIVER_VERSION="13000", FAKE_CC_MINOR="7"), width=80, preview=False)
    run_optional(base / "optional", driver)
    run_start(base / "start", driver)
    run_existing(base / "preservation", driver)
    run_existing(base / "cancel-existing", driver, cancel_first=True)
    run_guardian_conflict(base / "guardian-cancel", driver, "core-only", "cancel")
    run_guardian_conflict(base / "guardian-repair", driver, "core-only", "repair")
    run_guardian_conflict(base / "guardian-disable", driver, "none", "disable")
    run_guardian_conflict(base / "guardian-keep", driver, "none", "keep")
    run_guardian_conflict(base / "guardian-multi", driver, "all", "keep", multi=True)
    run_aurel_conflict(base / "aurel-existing", disable=False)
    run_aurel_conflict(base / "aurel-disable", disable=True)
    run_new_profile(base / "new-profile")
    run_no_sensors(base / "no-sensors", driver)
    run_save_failure(base / "save-failure", driver)
    run_ctrl_c(base / "ctrl-c")
    run_cancel_invalid(base / "invalid")
    run_narrow_custom(base / "narrow", driver)

if len(sys.argv) > 3:
    out = ["# Two-screen setup wizard previews", "", "Captured from the actual CPU-only setup wizard via a PTY. Supported hardware and temperature readings are synthetic. ANSI color has been stripped; the ASCII cases use NO_COLOR and LANG=C.", ""]
    for title, screen in previews:
        out.extend([f"## {title}", "", "```text", screen, "```", ""])
    pathlib.Path(sys.argv[3]).write_text("\n".join(out).rstrip() + "\n")

print(f"PASS: {checks} PTY setup wizard assertions; synthetic hardware, loopback-only checks, no mining")
