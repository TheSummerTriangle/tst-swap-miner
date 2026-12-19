# SPDX-License-Identifier: GPL-3.0-or-later
"""Independent old-driver, missing-symbol and missing-runtime fake NVML checks."""
import os
import subprocess
import sys

test_program, full_lib, partial_lib, no_shutdown_lib, no_fans_lib = sys.argv[1:]


def run(args, library):
    env = dict(os.environ)
    env["TST_NVML_LIBRARY"] = library
    result = subprocess.run([test_program, *args], capture_output=True, text=True, timeout=30, env=env)
    if result.returncode != 0:
        raise AssertionError(f"{args} failed: {result.stdout}\n{result.stderr}")
    return result


# Older driver: versioned temperature / thermal settings / field values /
# margin / threshold symbols are absent; legacy core/hotspot, power and energy
# remain usable and optional sensors degrade to null/unsupported.
run(["--legacy-driver", full_lib], partial_lib)

# Missing required shutdown symbol: runtime must report unavailable, not crash.
env = dict(os.environ)
env["TST_NVML_LIBRARY"] = no_shutdown_lib
result = subprocess.run([test_program, "--missing-symbol"], capture_output=True, text=True, timeout=20, env=env)
if result.returncode != 0:
    raise AssertionError(f"missing required symbol failed: {result.stdout}\n{result.stderr}")

# All optional fan symbols absent: core telemetry and mining telemetry remain
# available while every fan field degrades to missing_symbol/null.
run(["--missing-fan-symbols"], no_fans_lib)

print("PASS: missing runtime, old driver limited ABI, missing required symbol and missing optional fan symbols")
