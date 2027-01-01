# SPDX-License-Identifier: GPL-3.0-or-later
"""CPU-only command-line campaign checks with loopback pool stand-in."""
import json
import os
import pathlib
import socket
import subprocess
import sys
import tempfile
import threading
import time

program, fixture = sys.argv[1:]
header = pathlib.Path(fixture).read_text().splitlines()[0]
checks = 0


def check(ok, why):
    global checks
    checks += 1
    if not ok:
        raise AssertionError(why)


class PoolServer:
    def __init__(self, expected=1):
        self.expected = expected
        self.listener = socket.socket()
        self.listener.bind(("127.0.0.1", 0))
        self.listener.listen(4)
        self.listener.settimeout(5)
        self.port = self.listener.getsockname()[1]
        self.connections = 0
        self.requests = []
        self.failure = None
        self.stop_event = threading.Event()
        self.thread = threading.Thread(target=self.serve, daemon=True)
        self.thread.start()

    def serve(self):
        try:
            while not self.stop_event.is_set() and self.connections < self.expected:
                try:
                    connection, _ = self.listener.accept()
                except socket.timeout:
                    continue
                self.connections += 1
                with connection, connection.makefile("rb") as stream:
                    connection.settimeout(5)
                    while not self.stop_event.is_set():
                        line = stream.readline()
                        if not line:
                            break
                        request = json.loads(line)
                        self.requests.append(request)
                        method = request["method"]
                        if method == "login":
                            result = "ok"
                        elif method == "getjobtemplate":
                            result = {"algo": "cuckaroo", "edgebits": 29, "proofsize": 32,
                                      "noncebytes": 4, "job_id": "fixture", "height": 16276124,
                                      "difficulty": 1, "pre_pow": header}
                        elif method == "submit":
                            result = "ok"
                        elif method == "keepalived":
                            result = {"status": "KEEPALIVED"}
                        else:
                            result = None
                        connection.sendall(json.dumps({"jsonrpc": "2.0", "id": request["id"],
                                                       "method": method, "result": result}).encode() + b"\n")
        except Exception as error:
            self.failure = error

    def __enter__(self):
        return self

    def __exit__(self, *ignored):
        self.close()

    def close(self):
        self.stop_event.set()
        self.listener.close()
        self.thread.join(timeout=6)
        check(not self.thread.is_alive(), "pool stand-in thread leaked")
        if self.failure:
            raise self.failure


def make_env(root):
    env = {k: v for k, v in os.environ.items()
           if k not in ("NO_COLOR", "TST_MINER_CONFIG", "TST_MINER_PROFILE",
                        "TST_MINER_PREFERENCES", "TST_STANDIN_FAULT_ONCE")}
    env["HOME"] = str(root / "home")
    env["XDG_CONFIG_HOME"] = str(root / "config")
    env["XDG_STATE_HOME"] = str(root / "state")
    env["XDG_CACHE_HOME"] = str(root / "cache")
    env["APPDATA"] = str(root / "config")
    env["LOCALAPPDATA"] = str(root / "state")
    pathlib.Path(env["HOME"]).mkdir(parents=True, exist_ok=True)
    return env


def run(args, env, timeout=12, input=None):
    return subprocess.run([program, *args], env=env, capture_output=True, text=True,
                          timeout=timeout, input=input)


def write(path, text):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text)


base = pathlib.Path(tempfile.mkdtemp(prefix="tst-campaign-"))
env = make_env(base)
try:
    help_result = run(["--help"], env)
    check(help_result.returncode == 0 and "--config" in help_result.stdout and
          "--list-devices" in help_result.stdout and "--list-profiles" in help_result.stdout,
          "help missing new configuration commands")

    template = base / "template.json"
    generated = run(["--generate-config", str(template)], env)
    check(generated.returncode == 0 and template.exists() and "schema_version" in template.read_text(),
          "configuration generation failed")
    check(run(["--generate-config", str(template)], env).returncode == 2, "template overwrite accepted")
    check(run(["--generate-config", str(template), "--force", "--profile", "quiet"], env).returncode == 0,
          "forced template generation with profile failed")
    document = json.loads(template.read_text())
    check(document["schema_version"] == 1 and document["default_profile"] == "quiet" and
          {"default", "quiet", "detailed"} <= set(document["profiles"]), "generated template content")
    validated = run(["--validate-config", str(template)], env, timeout=5)
    check(validated.returncode == 0 and "configuration valid" in validated.stdout and
          "profile quiet" in validated.stdout and "login <unset>" in validated.stdout,
          "configuration validation without mining failed")
    check(run(["--validate-config", str(template), "--profile", "detailed"], env, timeout=5).returncode == 0,
          "profile validation failed")
    listed = run(["--list-profiles", "--config", str(template)], env, timeout=5)
    check(listed.returncode == 0 and "default" in listed.stdout and "quiet" in listed.stdout and
          "detailed" in listed.stdout, "profile listing failed")
    devices = run(["--list-devices"], env, timeout=5)
    check(devices.returncode == 0 and "backend=cpu-reference" in devices.stdout and "backend=cuda" in devices.stdout,
          "list devices failed")

    def reject_config(name, text, needle, *extra):
        path = base / f"invalid-{name}.json"
        write(path, text)
        result = run(["--validate-config", str(path), *extra], env, timeout=5)
        check(result.returncode == 2 and needle in result.stderr,
              f"{name}: expected rc2 and {needle!r}, got {result.returncode} {result.stderr}")
        return result

    reject_config("unknown", '{"schema_version":1,"defaults":{"mystery":{"x":1}}}', "unknown field")
    reject_config("engine", '{"schema_version":1,"defaults":{"engine":{"id":"supernova"}}}',
                  "recognized but not implemented")
    for name, document in (
            ("multigpu", '{"schema_version":1,"defaults":{"multi_gpu":{"enabled":true}}}'),
            ("multigpu-list",
             '{"schema_version":1,"defaults":{"multi_gpu":{"enabled":true,"devices":["GPU-a","1"]}}}'),
            ("device-index", '{"schema_version":1,"defaults":{"device":{"index":1}}}'),
            ("device-uuid", '{"schema_version":1,"defaults":{"device":{"uuid":"GPU-123"}}}')):
        path = base / f"valid-{name}.json"
        write(path, document)
        result = run(["--validate-config", str(path)], env, timeout=5)
        check(result.returncode == 0, f"{name}: valid selection rejected: {result.stderr}")
    reject_config("multigpu-noenable",
                  '{"schema_version":1,"defaults":{"multi_gpu":{"devices":["GPU-a"]}}}',
                  "requires multi_gpu.enabled")
    reject_config("autotune", '{"schema_version":1,"defaults":{"autotune":{"mode":"automatic"}}}',
                  "automatic tuning")
    reject_config("memlayout", '{"schema_version":1,"defaults":{"device":{"memory_layout":"16g"}}}',
                  "expected one of")
    reject_config("syntax", '{"schema_version":1,', "not valid JSON")
    reject_config("schema", '{"schema_version":9,"defaults":{}}', "newer than supported")

    discovery_home = base / "discovery"
    legacy_discovered = discovery_home / "tst-miner" / "config.json"
    discovered = discovery_home / "tst-swap-miner" / "config.json"
    write(legacy_discovered, '{"schema_version":1,"default_profile":"default","profiles":{"default":{},"field":{}}}')
    env_discovery = dict(env)
    env_discovery["XDG_CONFIG_HOME"] = str(discovery_home)
    env_discovery["APPDATA"] = str(discovery_home)
    discovered_profiles = run(["--list-profiles"], env_discovery, timeout=5)
    check(discovered_profiles.returncode == 0 and "field" in discovered_profiles.stdout,
          "cross-platform configuration discovery failed")
    check(discovered.exists() and legacy_discovered.exists(),
          "legacy configuration was not safely migrated to canonical discovery")
    write(discovered, "{corrupt")
    corrupt_discovered = run(["--list-profiles"], env_discovery, timeout=5)
    check(corrupt_discovered.returncode == 2 and "not valid JSON" in corrupt_discovered.stderr,
          "corrupted discovered configuration did not fail closed")

    with PoolServer(expected=1) as server:
        config_path = base / "mine.json"
        write(config_path, json.dumps({
            "schema_version": 1,
            "default_profile": "fast",
            "defaults": {
                "pool": {"endpoints": [f"127.0.0.1:{server.port}"], "login": "config-login",
                         "password": "config-secret", "agent": "TST-Miner/Swap", "failover_after": 3},
                "session": {"coin": "xwp", "duration_ms": 5000, "max_reconnects": 1},
                "worker": {"cpu_workers": 1},
                "watchdog": {"enabled": True, "timeout_ms": 30000, "max_restarts": 2},
                "console": {"output": "human", "color": "never", "verbosity": "quiet", "compact": True}
            },
            "profiles": {
                "fast": {"session": {"duration_ms": 5000}, "console": {"output": "json"}},
                "quiet": {"console": {"output": "json", "verbosity": "quiet", "compact": True}}
            }
        }))
        result = run(["--config", str(config_path), "--run", "--duration-ms", "700"], env)
        check(result.returncode == 0, f"config-driven mining failed: {result.stderr}")
        report = json.loads(result.stdout)
        check(report["reason"] == "duration_limit" and report["accepted"] == 1 and
              report["elapsed_seconds"] < 1.1, "config limits or CLI duration override not applied")
        logins = [request for request in server.requests if request["method"] == "login"]
        check(logins and "config-login" in json.dumps(logins[0]), "config pool login not used")
        server.close()

    # Explicit 12G configuration is accepted by the 12G/standard runtime; 8G is
    # rejected by this non-X10_MEM8 build before any pool connection starts.
    with PoolServer(expected=1) as server:
        config_path = base / "mine-12g.json"
        write(config_path, json.dumps({
            "schema_version": 1,
            "default_profile": "default",
            "defaults": {
                "pool": {"endpoints": [f"127.0.0.1:{server.port}"], "login": "config-login",
                         "password": "config-secret"},
                "session": {"duration_ms": 5000, "max_reconnects": 1},
                "device": {"memory_layout": "12g"},
                "console": {"output": "json", "color": "never", "verbosity": "quiet", "compact": True}
            },
            "profiles": {"default": {}}
        }))
        offered = run(["--validate-config", str(config_path)], env, timeout=5)
        check(offered.returncode == 0 and "layout 12g" in offered.stdout,
              "schema validation rejected explicit 12g layout")
        result = run(["--config", str(config_path), "--run", "--duration-ms", "700"], env)
        check(result.returncode == 0 and json.loads(result.stdout)["accepted"] == 1,
              f"explicit 12g configuration mining failed: {result.stderr}")
        server.close()
    config_path = base / "mine-8g.json"
    write(config_path, json.dumps({
        "schema_version": 1, "default_profile": "default",
        "defaults": {"pool": {"endpoints": ["127.0.0.1:14650"], "login": "config-login"},
                     "device": {"memory_layout": "8g"}, "console": {"output": "json"}},
        "profiles": {"default": {}}
    }))
    offered = run(["--validate-config", str(config_path)], env, timeout=5)
    check(offered.returncode == 0 and "layout 8g" in offered.stdout,
          "schema validation rejected explicit 8g layout")
    result = run(["--config", str(config_path), "--run", "--duration-ms", "500"], env)
    check(result.returncode == 2 and "requires the 8G pool package" in result.stderr,
          f"8g layout was accepted by the 12G build: {result.stderr}")

    with PoolServer(expected=1) as server:
        config_path = base / "mine-override.json"
        write(config_path, json.dumps({
            "schema_version": 1,
            "default_profile": "fast",
            "defaults": {
                "pool": {"endpoints": [f"127.0.0.1:{server.port}"], "login": "config-login",
                         "password": "config-secret"},
                "session": {"duration_ms": 5000, "max_reconnects": 1},
                "console": {"output": "human", "color": "never", "verbosity": "quiet", "compact": True}
            },
            "profiles": {"fast": {}, "quiet": {"console": {"verbosity": "quiet"}}}
        }))
        result = run(["--config", str(config_path), "--profile", "quiet", "--output", "json",
                      "--run", "--duration-ms", "700"], env)
        check(result.returncode == 0 and json.loads(result.stdout)["accepted"] == 1,
              "CLI output override did not take precedence")
        server.close()

    # Human startup summary and credential redaction.
    with PoolServer(expected=1) as server:
        config_path = base / "mine-human.json"
        write(config_path, json.dumps({
            "schema_version": 1,
            "default_profile": "default",
            "defaults": {
                "pool": {"endpoints": [f"127.0.0.1:{server.port}"], "login": "private-worker",
                         "password": "private-secret"},
                "session": {"duration_ms": 2000, "max_reconnects": 1},
                "console": {"output": "human", "color": "never", "verbosity": "normal"},
                "watchdog": {"enabled": True, "timeout_ms": 30000, "max_restarts": 2}
            },
            "profiles": {"default": {}}
        }))
        # no_watchdog avoids supervisor split but human output still shows summary
        result = run(["--config", str(config_path), "--run", "--no-watchdog",
                      "--output", "human", "--color", "never", "--duration-ms", "700"], env)
        check(result.returncode == 0 and result.stdout == "", "human run produced stdout data")
        check("TST Swap Miner" in result.stderr and "profile: default" in result.stderr and
              "login=<redacted>" in result.stderr and "password=<redacted>" in result.stderr,
              "startup configuration summary missing redaction")
        check("private-secret" not in result.stderr and "private-secret" not in result.stdout,
              "credential leaked in human output")
        server.close()

    # Persisted preferences and profile precedence.
    prefs_env = dict(env)
    prefs_env["XDG_CONFIG_HOME"] = str(base / "prefs-config")
    prefs_env["APPDATA"] = str(base / "prefs-config")
    with PoolServer(expected=1) as server:
        config_path = base / "prefs-mine.json"
        write(config_path, json.dumps({
            "schema_version": 1, "default_profile": "first",
            "defaults": {
                "pool": {"endpoints": [f"127.0.0.1:{server.port}"], "login": "fixture",
                         "password": "fixture-pass"},
                "session": {"duration_ms": 2000, "max_reconnects": 1},
                "console": {"output": "json", "verbosity": "normal"}
            },
            "profiles": {
                "first": {"console": {"output": "json"}},
                "saved": {"console": {"output": "json", "compact": True, "verbosity": "quiet"},
                          "logging": {"event_verbosity": "verbose"}}
            }
        }))
        result = run(["--config", str(config_path), "--profile", "saved", "--run",
                      "--duration-ms", "500", "--save-preferences"], prefs_env)
        check(result.returncode == 0 and json.loads(result.stdout)["accepted"] == 1,
              "preference save run failed")
        prefs_file = pathlib.Path(prefs_env["XDG_CONFIG_HOME"]) / "tst-swap-miner" / "preferences.json"
        saved = json.loads(prefs_file.read_text())
        check(saved["profile"] == "saved" and saved["output"] == "json" and saved["compact"] is True,
              "preferences file content wrong")
        server.close()
    with PoolServer(expected=1) as server:
        config_path = base / "prefs-mine2.json"
        write(config_path, json.dumps({
            "schema_version": 1, "default_profile": "first",
            "defaults": {
                "pool": {"endpoints": [f"127.0.0.1:{server.port}"], "login": "fixture",
                         "password": "fixture-pass"},
                "session": {"duration_ms": 2000, "max_reconnects": 1},
                "console": {"output": "human", "color": "never", "verbosity": "normal"}
            },
            "profiles": {"first": {"console": {"output": "json"}},
                         "saved": {"console": {"output": "human", "color": "never", "compact": True,
                                               "verbosity": "quiet"},
                                   "logging": {"event_verbosity": "verbose"}}}
        }))
        result = run(["--config", str(config_path), "--run", "--output", "human",
                      "--color", "never", "--duration-ms", "500", "--no-watchdog"], prefs_env)
        check(result.returncode == 0 and "profile: saved" in result.stderr,
              "persistent preferences profile was not applied")
        check("compact" in result.stderr or "quiet" in result.stderr, "persistent preferences console settings")
        server.close()

    # Persistent statistics across sessions, corruption recovery and watchdog restart accounting.
    state_path = base / "persistent" / "statistics.json"
    for index in range(2):
        with PoolServer(expected=1) as server:
            config_path = base / f"stats-{index}.json"
            write(config_path, json.dumps({
                "schema_version": 1, "default_profile": "default",
                "defaults": {
                    "pool": {"endpoints": [f"127.0.0.1:{server.port}"], "login": "fixture",
                             "password": "fixture-pass"},
                    "session": {"duration_ms": 2000, "max_reconnects": 1},
                    "console": {"output": "json", "verbosity": "normal"}
                },
                "profiles": {"default": {}}
            }))
            result = run(["--config", str(config_path), "--run", "--duration-ms", "500",
                          "--persist-stats", "--stats-path", str(state_path)], env)
            check(result.returncode == 0 and json.loads(result.stdout)["accepted"] == 1,
                  "persistent statistics mining session failed")
            server.close()
    stats = json.loads(state_path.read_text())
    check(stats["schema_version"] == 1 and stats["lifetime"]["sessions"] == 2 and
          stats["lifetime"]["accepted"] == 2 and stats["lifetime"]["graphs_completed"] > 0,
          f"persistent lifetime totals wrong: {stats}")
    check(stats["lifetime"]["energy_joules"] is None and stats["lifetime"]["energy_complete"] is False,
          "missing energy measurement was fabricated")
    check(stats["open_session"] is None and len(stats["sessions"]) == 2 and
          all(session["accepted"] == 1 and session["reason"] in ("duration_limit", "worker_exited", "duration")
              for session in stats["sessions"]),
          f"session history wrong: {stats}")
    check(not pathlib.Path(str(state_path) + ".tmp").exists(), "statistics temporary file leaked")

    state_path.write_text("{corrupted")
    with PoolServer(expected=1) as server:
        config_path = base / "stats-corrupt.json"
        write(config_path, json.dumps({
            "schema_version": 1, "default_profile": "default",
            "defaults": {
                "pool": {"endpoints": [f"127.0.0.1:{server.port}"], "login": "fixture",
                         "password": "fixture-pass"},
                "session": {"duration_ms": 2000, "max_reconnects": 1},
                "console": {"output": "json"}
            },
            "profiles": {"default": {}}
        }))
        result = run(["--config", str(config_path), "--run", "--duration-ms", "500",
                      "--persist-stats", "--stats-path", str(state_path)], env)
        check(result.returncode == 0 and "Corrupted statistics recovered" in result.stderr,
              "corrupted statistics recovery warning missing")
        check(pathlib.Path(str(state_path) + ".corrupt").exists(), "corrupted statistics backup missing")
        recovered = json.loads(state_path.read_text())
        check(recovered["lifetime"]["sessions"] == 1 and recovered["lifetime"]["accepted"] == 1,
              "recovered statistics state wrong")
        server.close()

    restart_stats = base / "persistent" / "restart-statistics.json"
    marker = base / "restart-marker"
    restart_env = dict(env)
    restart_env["TST_STANDIN_FAULT_ONCE"] = str(marker)
    with PoolServer(expected=2) as server:
        config_path = base / "stats-restart.json"
        write(config_path, json.dumps({
            "schema_version": 1, "default_profile": "default",
            "defaults": {
                "pool": {"endpoints": [f"127.0.0.1:{server.port}"], "login": "fixture",
                         "password": "fixture-pass"},
                "session": {"duration_ms": 5000, "max_reconnects": 1},
                "console": {"output": "json", "verbosity": "normal"},
                "watchdog": {"enabled": True, "timeout_ms": 30000, "max_restarts": 2}
            },
            "profiles": {"default": {}}
        }))
        result = run(["--config", str(config_path), "--run", "--duration-ms", "4600",
                      "--report-interval-ms", "1000", "--persist-stats",
                      "--stats-path", str(restart_stats)], restart_env, timeout=15)
        check(result.returncode == 0, f"watchdog restart session failed: {result.stderr}")
        check(marker.exists(), "synthetic restart marker was not triggered")
        check(server.connections == 2, f"worker was not restarted once: {server.connections}")
        server.close()
    restart_record = json.loads(restart_stats.read_text())
    check(restart_record["lifetime"]["sessions"] == 1 and
          restart_record["sessions"][0]["attempts"] == 2 and
          restart_record["lifetime"]["accepted"] == 2,
          f"watchdog restart statistics double counted or lost attempts: {restart_record}")

    # JSON/redirected output disables keyboard handling and preserves contracts.
    with PoolServer(expected=1) as server:
        result = subprocess.run(
            [program, "--run", "--pool", f"127.0.0.1:{server.port}", "--login", "fixture",
             "--duration-ms", "800", "--output", "json", "--no-watchdog"],
            env=env, input="PHQR", capture_output=True, text=True, timeout=8)
        check(result.returncode == 0 and json.loads(result.stdout)["reason"] == "duration_limit",
              "redirected JSON run failed or keyboard hijacked shutdown")
        check("\x1b[" not in result.stderr and "CONTROL" not in result.stderr and
              "Interactive keys" not in result.stderr, "keyboard output leaked into JSON mode")
        server.close()

    with PoolServer(expected=1) as server:
        result = subprocess.run(
            [program, "--run", "--pool", f"127.0.0.1:{server.port}", "--login", "fixture",
             "--duration-ms", "800", "--output", "human", "--color", "never", "--no-watchdog"],
            env=env, input="QPH", capture_output=True, text=True, timeout=8)
        check(result.returncode == 0, "redirected human run failed or keyboard hijacked shutdown")
        check("TST Swap Miner" in result.stderr and "EXIT" in result.stderr and
              "CONTROL" not in result.stderr and "Interactive keys" not in result.stderr,
              "redirected human output enabled keyboard controls")
        server.close()

    print(f"PASS: {checks} campaign CLI, configuration, persistence and JSON assertions; loopback only")
finally:
    import shutil
    shutil.rmtree(base, ignore_errors=True)
