# SPDX-License-Identifier: GPL-3.0-or-later
"""Native Windows launcher dispatch checks using the synthetic CUDA DLL.

This is a launcher/configuration dispatch test, not physical GPU qualification.
"""
import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile

launcher_source = pathlib.Path(sys.argv[1]).resolve()
fake_solver = pathlib.Path(sys.argv[2]).resolve()
fake_driver = pathlib.Path(sys.argv[3]).resolve()
checks = 0


def check(ok, why):
    global checks
    if not ok:
        raise AssertionError(why)
    checks += 1


def write_config(path, document):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(document, indent=2))


with tempfile.TemporaryDirectory(prefix="tst-launcher-win-") as temporary:
    root = pathlib.Path(temporary)
    program_dir = root / "package"
    program_dir.mkdir()
    program = program_dir / "tst-miner.exe"
    shutil.copyfile(launcher_source, program)
    for name in ("tst-miner-12g.exe", "tst-miner-8g.exe"):
        shutil.copyfile(fake_solver, program_dir / name)
    logdir = root / "logs"
    logdir.mkdir()
    env_base = {k: v for k, v in os.environ.items()
                if k not in ("NO_COLOR", "TST_MINER_CONFIG", "TST_MINER_PROFILE",
                             "TST_MINER_PREFERENCES", "TST_CONSTELLATION_DEVICES",
                             "TST_CUDA_DRIVER_LIB")}
    env_base.update({
        "APPDATA": str(root / "config"),
        "LOCALAPPDATA": str(root / "state"),
        "TST_CUDA_DRIVER_LIB": str(fake_driver),
        "TST_TEST_LOG_DIR": str(logdir),
        "FAKE_COUNT": "2",
        "FAKE_DRIVER_VERSION": "13050",
        "FAKE_CC_MAJOR": "8", "FAKE_CC_MINOR": "6",
        "FAKE_GPU0_TOTAL_MIB": "12288", "FAKE_GPU0_FREE_MIB": "12000",
        "FAKE_GPU1_TOTAL_MIB": "12288", "FAKE_GPU1_FREE_MIB": "12000",
        "FAKE_GPU0_NAME": "Synthetic GPU Zero", "FAKE_GPU1_NAME": "Synthetic GPU One",
    })
    (root / "config").mkdir()
    (root / "state").mkdir()

    def clear_logs():
        for item in logdir.iterdir():
            item.unlink()

    def run(args, **overrides):
        env = dict(env_base)
        env.update({k: str(v) for k, v in overrides.items()})
        return subprocess.run([str(program), *args], capture_output=True, text=True,
                              env=env, timeout=20)

    def logged(name):
        path = logdir / f"{name}.txt"
        if not path.exists():
            return None
        lines = path.read_text().splitlines()
        args = [line[4:] for line in lines if line.startswith("arg=")]
        devices = ""
        for line in lines:
            if line.startswith("devices="):
                devices = line[len("devices="):]
        return args, devices

    multi_config = root / "multi.json"
    write_config(multi_config, {
        "schema_version": 1, "default_profile": "default",
        "defaults": {
            "pool": {"endpoints": ["127.0.0.1:14650"], "login": "CANARY"},
            "multi_gpu": {"enabled": True, "devices": []},
            "device": {"memory_layout": "auto"},
            "console": {"output": "json"},
        },
        "profiles": {"default": {}},
    })
    clear_logs()
    completed = run(["--run", "--config", str(multi_config)])
    chosen = logged("tst-miner-12g.exe")
    check(completed.returncode == 0 and chosen is not None and
          "launcher constellation=on devices=2 binary=12g" in completed.stderr,
          "multi_gpu all-device Windows launch failed: " + completed.stderr)
    args, devices = chosen
    check(args.count("--mem-mode") == 1 and args[args.index("--mem-mode") + 1] == "auto",
          "multi_gpu auto layout was not forwarded as auto")
    check(devices ==
          "GPU-47505501-0000-0000-0000-000000000000:12g,"
          "GPU-47505502-0000-0000-0000-000000000000:12g",
          "Windows launcher resolved device identity/layout contract missing: " + repr(devices))

    clear_logs()
    completed = run(["--run", "--config", str(multi_config)],
                    FAKE_GPU1_TOTAL_MIB=8192, FAKE_GPU1_FREE_MIB=8000)
    chosen = logged("tst-miner-8g.exe")
    check(completed.returncode == 0 and chosen is not None and
          "launcher constellation=on devices=2 binary=8g" in completed.stderr,
          "mixed-VRAM multi_gpu did not select compact Windows solver: " + completed.stderr)
    _, devices = chosen
    check(devices ==
          "GPU-47505501-0000-0000-0000-000000000000:12g,"
          "GPU-47505502-0000-0000-0000-000000000000:8g",
          "mixed per-device layout contract missing: " + repr(devices))

    clear_logs()
    completed = run(["--run", "--config", str(multi_config)],
                    FAKE_GPU1_CC_MAJOR=8, FAKE_GPU1_CC_MINOR=9)
    check(completed.returncode == 0 and logged("tst-miner-12g.exe") is not None,
          "mixed supported architectures rejected: " + completed.stderr)

    clear_logs()
    completed = run(["--run", "--config", str(multi_config), "--mem-mode", "12g"],
                    FAKE_GPU1_TOTAL_MIB=8192, FAKE_GPU1_FREE_MIB=8000)
    check(completed.returncode == 2 and "GPU 1 need 9216 MiB usable VRAM" in completed.stderr and
          not list(logdir.iterdir()),
          "multi_gpu explicit 12g admitted an 8G device: " + completed.stderr)

    index_config = root / "selected-index.json"
    write_config(index_config, {
        "schema_version": 1, "default_profile": "default",
        "defaults": {
            "pool": {"endpoints": ["127.0.0.1:14650"], "login": "CANARY"},
            "device": {"index": 1, "memory_layout": "auto"},
            "console": {"output": "json"},
        },
        "profiles": {"default": {}},
    })
    clear_logs()
    completed = run(["--run", "--config", str(index_config)],
                    FAKE_DEVICE_GET_FAIL_ORDINAL=0)
    chosen = logged("tst-miner-12g.exe")
    check(completed.returncode == 0 and chosen is not None and
          "launcher constellation=on devices=1 binary=12g" in completed.stderr,
          "explicit non-default Windows device.index failed: " + completed.stderr)
    _, devices = chosen
    check(devices == "GPU-47505502-0000-0000-0000-000000000000:12g",
          "index selection did not resolve to stable UUID: " + repr(devices))

    uuid_config = root / "selected-uuid.json"
    write_config(uuid_config, {
        "schema_version": 1, "default_profile": "default",
        "defaults": {
            "pool": {"endpoints": ["127.0.0.1:14650"], "login": "CANARY"},
            "device": {"uuid": "GPU-47505502-0000-0000-0000-000000000000",
                       "memory_layout": "auto"},
            "console": {"output": "json"},
        },
        "profiles": {"default": {}},
    })
    clear_logs()
    completed = run(["--run", "--config", str(uuid_config)],
                    FAKE_GPU0_TOTAL_MIB=8192, FAKE_GPU0_FREE_MIB=8000)
    chosen = logged("tst-miner-12g.exe")
    check(completed.returncode == 0 and chosen is not None and
          "launcher constellation=on devices=1 binary=12g" in completed.stderr,
          "explicit stable UUID Windows selection failed: " + completed.stderr)
    _, devices = chosen
    check(devices == "GPU-47505502-0000-0000-0000-000000000000:12g",
          "UUID selection did not resolve to stable identity: " + repr(devices))

    duplicate_config = root / "duplicate.json"
    write_config(duplicate_config, {
        "schema_version": 1, "default_profile": "default",
        "defaults": {
            "pool": {"endpoints": ["127.0.0.1:14650"], "login": "CANARY"},
            "multi_gpu": {"enabled": True, "devices": [
                "GPU-47505501-0000-0000-0000-000000000000",
                "GPU-47505501-0000-0000-0000-000000000000"]},
            "console": {"output": "json"},
        },
        "profiles": {"default": {}},
    })
    clear_logs()
    completed = run(["--run", "--config", str(duplicate_config)])
    check(completed.returncode == 2 and "duplicate" in completed.stderr and
          not list(logdir.iterdir()),
          "duplicate Windows device selection accepted: " + completed.stderr)

print(f"PASS: {checks} native Windows launcher dispatch assertions; synthetic driver only")
