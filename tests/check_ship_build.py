# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the ship command's exit status and manifest without a toolchain."""

import contextlib
import hashlib
import importlib.util
import io
import json
from pathlib import Path
from tempfile import TemporaryDirectory
from types import SimpleNamespace
import unittest
from unittest.mock import DEFAULT, patch
from zipfile import ZipFile


SCRIPT = (
    Path(__file__).resolve().parents[1]
    / "research/x10.17-relay/cuda/ship_build.py"
)


class ShipReceiptTest(unittest.TestCase):
    def setUp(self):
        stack = contextlib.ExitStack()
        self.addCleanup(stack.close)
        tmp = stack.enter_context(TemporaryDirectory())
        self.stage = Path(tmp) / "stage"
        self.out = Path(tmp) / "out"
        env = {
            f"X10_{name}": tmp
            for name in ("RP047_ROOT", "TARI_DIR", "WS_DIR", "SHIP_ROOT")
        }
        spec = importlib.util.spec_from_file_location("ship_under_test", SCRIPT)
        self.ship = importlib.util.module_from_spec(spec)
        with patch.dict("os.environ", env):
            spec.loader.exec_module(self.ship)

        digests = {
            name: hashlib.sha256(f"{name}\r\n".encode()).hexdigest()
            for name in ("track", "fallback")
        }
        self.build_variant = stack.enter_context(patch.multiple(
            self.ship, create=True, OUT=self.out, ANCHORS={},
            stage_sources=lambda *_, **__: self.stage,
            check_alias_reduction=lambda _: True,
            prepare_ws=lambda *_, **__: True,
            cmake_text=lambda alias_trim, *_: ("track" if alias_trim else "fallback") + "\n",
            TRACK_A_CMAKE_SHA=digests["track"],
            TRACK_A_S0_CMAKE_SHA=digests["track"],
            S3_D_CMAKE_SHA=digests["fallback"],
            staging=lambda _: contextlib.nullcontext(self.stage),
            subprocess=SimpleNamespace(run=lambda *a, **kw: SimpleNamespace(stdout="commit")),
            build_variant=DEFAULT,
        ))["build_variant"]
        self.stdout = stack.enter_context(contextlib.redirect_stdout(io.StringIO()))

    def compiler_result(self, matches):
        def compile_variant(manifest, *_, **__):
            variant = {"ok": True, "exe_matches_receipt": matches}
            manifest["variants"].append(variant)
            return variant

        self.build_variant.side_effect = compile_variant

    def manifest(self):
        return json.loads((self.out / "ship-build-manifest.json").read_text())

    def test_raw_hash_mismatch_fails_ship_command(self):
        self.compiler_result(False)
        self.assertNotEqual(self.ship.main([]), 0)
        manifest = self.manifest()
        self.assertFalse(manifest["ok"])
        self.assertTrue(manifest["variants"][0]["ok"])
        self.assertFalse(manifest["variants"][0]["exe_matches_receipt"])
        self.assertIn("Executable SHA-256 differs", self.stdout.getvalue())

    def test_matching_raw_hash_passes(self):
        self.compiler_result(True)
        self.assertEqual(self.ship.main([]), 0)
        self.assertTrue(self.manifest()["ok"])

    def test_check_only_has_no_executable_requirement(self):
        self.assertEqual(self.ship.main(["--check-only"]), 0)
        self.build_variant.assert_not_called()
        self.assertEqual(self.manifest()["variants"], [])

    def test_unpinned_sweep_arm_can_build(self):
        self.compiler_result(False)
        args = SimpleNamespace(dship2=False, check_only=False, mem8=False, track_a_s0=False,
                               exploratory_arm=True)
        self.assertEqual(self.ship.build_ship(args, self.stage), 0)
        self.assertFalse(self.manifest()["variants"][0]["exe_matches_receipt"])


class SwapPackageTest(unittest.TestCase):
    def setUp(self):
        spec = importlib.util.spec_from_file_location(
            "package_under_test", SCRIPT.with_name("ship_package.py"),
        )
        self.package = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(self.package)

    def test_pinned_zip_and_reference_are_both_checked(self):
        with TemporaryDirectory() as tmp:
            path = Path(tmp) / "release.zip"
            pools = {name: name.encode() for name in self.package.BASELINE_POOL_FATBIN}
            with ZipFile(path, "w") as archive:
                archive.writestr("track-a-reference.exe", b"reference")
                for name, data in pools.items():
                    archive.writestr(name, data)
            with self.assertRaisesRegex(ValueError, "baseline ZIP differs"):
                self.package.read_swap_baseline(path, b"reference")
            with patch.object(self.package, "SWAP_BASELINE_ZIP_SHA256", self.package.sha(path.read_bytes())):
                with self.assertRaisesRegex(ValueError, "Track A bytes differ"):
                    self.package.read_swap_baseline(path, b"altered")
                self.assertEqual(self.package.read_swap_baseline(path, b"reference"), pools)

    def test_manifest_serialized_after_cli_and_covers_all_executables(self):
        manifest = {
            "tst-miner-12g.exe": {"mode": "pool", "sha256": self.package.sha(b"pool12")},
            "tst-miner-8g.exe": {"mode": "mem8-pool", "sha256": self.package.sha(b"pool8")},
            "track-a-reference.exe": {"mode": "track-a", "sha256": self.package.sha(b"reference")},
        }
        files = {
            "tst-miner-12g.exe": b"pool12",
            "tst-miner-8g.exe": b"pool8",
            "track-a-reference.exe": b"reference",
        }
        launcher = b"synthetic-launcher"
        cli = b"synthetic-cli"
        licenses = {"LICENSE": b"license", "LICENSE.yyjson": b"yyjson-license"}
        readme = b"readme"
        self.package.finalize_windows_package(
            manifest, files, launcher_bytes=launcher, cli_bytes=cli,
            licenses=licenses, readme_bytes=readme,
        )
        document = json.loads(files["manifest.json"].decode())
        for name, payload in (("tst-miner.exe", launcher), ("tst-cli.exe", cli),
                              ("tst-miner-12g.exe", b"pool12"),
                              ("tst-miner-8g.exe", b"pool8"),
                              ("track-a-reference.exe", b"reference"),
                              ("README-WINDOWS.md", readme),
                              ("LICENSE", b"license")):
            self.assertEqual(document[name]["sha256"], self.package.sha(payload), name)
            self.assertEqual(document[name]["bytes"], len(payload), name)
            self.assertEqual(files[name], payload, name)
        self.assertEqual(document["version"], "2.3.0-early-access")
        # The serialized manifest inside the archive must match the final file map.
        with TemporaryDirectory() as tmp:
            archive = Path(tmp) / "release.zip"
            with ZipFile(archive, "w") as zipped:
                for name in sorted(files):
                    zipped.writestr(name, files[name])
            with ZipFile(archive) as zipped:
                archived = json.loads(zipped.read("manifest.json").decode())
            self.assertEqual(archived["tst-cli.exe"]["sha256"], self.package.sha(cli))
            self.assertEqual(archived["tst-cli.exe"]["bytes"], len(cli))

    def test_finalize_rejects_missing_cli_or_executable_coverage(self):
        manifest = {"tst-miner-12g.exe": {"sha256": self.package.sha(b"pool12")},
                    "tst-miner-8g.exe": {"sha256": self.package.sha(b"pool8")}}
        files = {"tst-miner-12g.exe": b"pool12", "tst-miner-8g.exe": b"pool8"}
        with self.assertRaisesRegex(ValueError, "manifest missing final executable coverage"):
            self.package.finalize_windows_package(
                dict(manifest), dict(files), launcher_bytes=b"launcher",
                cli_bytes=b"cli", licenses={}, readme_bytes=b"readme",
            )

    def test_each_layout_checks_both_gpu_artifacts(self):
        cuda_images = {"86": [b"sm86"], "89": [b"sm89"], "120": [b"sm120"]}
        ptx = {"86": [b"ptx86"], "120": [b"ptx120"]}
        cases = [
            (b"new", cuda_images, r"\.nv_fatb differs"),
            (b"candidate", {"86": [b"bad"]}, "sm_86 cubins differ"),
            (b"candidate", cuda_images, None),
        ]
        for filename in self.package.BASELINE_POOL_FATBIN:
            for baseline, baseline_sass, error in cases:
                with self.subTest(filename=filename, error=error), patch.multiple(
                    self.package, fatbin_sha=lambda _: self.package.BASELINE_POOL_FATBIN[filename],
                    fatbin_section=lambda image: image,
                    extract_images=DEFAULT,
                ) as mocks:
                    mocks["extract_images"].side_effect = [cuda_images, cuda_images, ptx, baseline_sass]
                    args = (Path("cuobjdump"), Path("stage"), filename, b"candidate", b"old")
                    if error:
                        with self.assertRaisesRegex(ValueError, error):
                            self.package.check_pool_images(*args, swap_baseline=baseline)
                    else:
                        result = self.package.check_pool_images(*args, swap_baseline=baseline)
                        self.assertTrue(result["swap_baseline_sm_86_cubins_match"])
                        self.assertEqual(result["swap_baseline_nv_fatb_sha256"], self.package.sha(baseline))


class RecipeInputsTest(unittest.TestCase):
    def setUp(self):
        stack = contextlib.ExitStack()
        self.addCleanup(stack.close)
        tmp = stack.enter_context(TemporaryDirectory())
        env = {f"X10_{name}": tmp for name in ("RP047_ROOT", "TARI_DIR", "WS_DIR", "SHIP_ROOT")}
        spec = importlib.util.spec_from_file_location("ship_inputs_under_test", SCRIPT)
        self.ship = importlib.util.module_from_spec(spec)
        with patch.dict("os.environ", env):
            spec.loader.exec_module(self.ship)

    def test_pool_recipes_stage_complete_current_cli_source_set(self):
        required_sources = {
            "session.cpp", "observatory.cpp", "monitor_api.cpp", "guardian.cpp",
            "pool_display.cpp", "console_panels.cpp", "keyboard.cpp", "stats_store.cpp",
            "pool_telemetry.cpp", "aurel_thermal.cpp", "aurel_installer.cpp",
            "energy_accounting.cpp", "config.cpp",
            "dashboard_assets.cpp", "node_monitor.cpp",
            "coordinator.cpp", "setup_wizard.cpp", "diagnostics.cpp", "hardware.cpp",
            "sha256.cpp", "client.cpp", "protocol.cpp", "supervisor.cpp", "yyjson.c",
            "coin.cpp", "swap_pool_dialect.cpp", "coin_plugin.cpp",
            "constellation_session.cpp", "constellation_worker.cpp",
            "constellation_supervisor.cpp", "constellation_c2_ipc.cpp",
            "constellation_c2_process.cpp", "constellation_c2_runtime.cpp",
        }
        required_inputs = {
            "src/cli/pool_telemetry.cpp", "src/cli/pool_telemetry.hpp",
            "src/cli/aurel_thermal.cpp", "src/cli/aurel_thermal.hpp",
            "src/cli/aurel_installer.cpp", "src/cli/aurel_installer.hpp",
            "src/cli/aurel_installer_context.hpp",
            "src/cli/energy_accounting.cpp", "src/cli/energy_accounting.hpp",
            "src/cli/nvml_abi.hpp", "src/cli/observatory.cpp",
            "src/cli/console_panels.cpp", "src/cli/keyboard.cpp", "src/cli/stats_store.cpp",
            "src/cli/setup_wizard.cpp", "src/cli/setup_wizard.hpp",
            "src/cli/diagnostics.cpp", "src/cli/diagnostics.hpp",
            "src/cli/hardware.cpp", "src/cli/hardware.hpp",
            "src/cli/sha256.cpp", "src/cli/sha256.hpp",
            "src/config/config.cpp", "include/tst/config.hpp",
            "include/tst/cli_contract.hpp", "include/tst/cuda.hpp",
            "include/tst/hardware_discovery.hpp", "include/tst/memory_admission.hpp",
            "include/tst/solver.hpp", "include/tst/version.hpp",
            "include/tst/cuckaroo29s.hpp",
            "include/tst/constellation.hpp", "include/tst/constellation_c2.hpp",
            "include/tst/constellation_worker.hpp", "include/tst/device_selection.hpp",
        }
        self.assertTrue(required_sources <= set(self.ship.POOL_TARGET_SOURCES))
        self.assertTrue(required_inputs <= set(self.ship.POOL_REPO_INPUTS))
        # Every target source must have a staged source input by basename; this
        # catches omissions independently of the normal CPU CMake build.
        staged_basenames = {
            self.ship.POOL_SOURCE_RENAMES.get(name, Path(name).name)
            for name in self.ship.POOL_REPO_INPUTS
        }
        missing_targets = {name for name in self.ship.POOL_TARGET_SOURCES
                           if name not in staged_basenames}
        self.assertEqual(missing_targets, set(),
                         "shipping target sources lack staged inputs: %s" % sorted(missing_targets))
        # Explicit dependency closure for the telemetry/energy translation units.
        for consumer, includes in {
            "src/cli/pool_telemetry.cpp": ("energy_accounting.hpp", "nvml_abi.hpp", "aurel_thermal.hpp"),
            "src/cli/observatory.cpp": ("energy_accounting.hpp",),
            "src/cli/energy_accounting.cpp": ("energy_accounting.hpp",),
            "src/cli/aurel_thermal.cpp": ("aurel_thermal.hpp", "nvapi_abi.hpp"),
            "src/cli/diagnostics.cpp": ("aurel_thermal.hpp",),
        }.items():
            text = (SCRIPT.parents[3] / consumer).read_text(encoding="utf-8")
            for header in includes:
                self.assertIn('#include "%s"' % header, text, (consumer, header))
                self.assertIn("src/cli/" + header, self.ship.POOL_REPO_INPUTS)
        for relative in self.ship.POOL_REPO_INPUTS:
            self.assertTrue((SCRIPT.parents[3] / relative).exists(), relative)
        linux = SCRIPT.with_name("ship_build_linux.py").read_text()
        required_overlay = {
            "include/tst/cuda.hpp", "src/cuda/native.cpp", "src/cuda/backend.cpp",
        }
        self.assertEqual(required_overlay, set(self.ship.POOL_RUNTIME_OVERLAY))
        for relative, pinned in self.ship.POOL_RUNTIME_OVERLAY.items():
            digest = hashlib.sha256((SCRIPT.parents[3] / relative).read_bytes()).hexdigest()
            self.assertEqual(digest, pinned, relative)
        self.assertIn("sb.POOL_REPO_INPUTS", linux)
        self.assertIn("sb.POOL_TARGET_SOURCES", linux)
        self.assertIn("sb.POOL_RUNTIME_OVERLAY", linux)
        self.assertIn('include/tst/', linux)
        package = SCRIPT.with_name("ship_package.py").read_text()
        self.assertIn("finalize_windows_package", package)
        self.assertNotIn("manifest.json\"] = json.dumps(manifest", package.split("finalize_windows_package")[0])
        # The shipping solver entry point must route the real worker mode, and
        # the shared adapter must require CUDA identity verification.
        relay_main = (SCRIPT.parents[3] / "research/x10.17-relay/cuda/swap_sm86.relay.cu").read_text()
        self.assertIn("--constellation-worker", relay_main)
        self.assertIn("tst_pool_main", relay_main)
        self.assertIn("mem_mode_copy(mem_mode)", relay_main)
        worker_source = (SCRIPT.parents[3] / "src/constellation/constellation_worker.cpp").read_text()
        self.assertIn("verify_identity", worker_source)
        self.assertIn("device_identity_mismatch", worker_source)

    def test_pool_shipping_targets_compile_host_cxx_as_utf8_only(self):
        self.assertEqual(
            self.ship.POOL_HOST_COMPILE_OPTIONS,
            ("$<$<COMPILE_LANGUAGE:CXX>:/utf-8>",),
        )
        for tag in ("pool", "mem8-pool", "mem8-pool-forced"):
            self.assertTrue(self.ship.is_pool_target(tag), tag)
        for tag in ("track-a", "track-a-s0", "dship2"):
            self.assertFalse(self.ship.is_pool_target(tag), tag)
        fragment = self.ship.pool_target_cmake("pool/session.cpp pool/console_panels.cpp")
        self.assertIn("target_compile_options(tst_x10_swap PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/utf-8>)",
                      fragment)
        self.assertEqual(fragment.count("/utf-8"), 1)
        self.assertIn("target_sources(tst_x10_swap PRIVATE pool/session.cpp pool/console_panels.cpp)",
                      fragment)
        self.assertEqual(
            self.ship.POOL_CODEGEN,
            (
                "-gencode=arch=compute_86,code=[sm_86,compute_86]",
                "-gencode=arch=compute_89,code=sm_89",
                "-gencode=arch=compute_120,code=[sm_120,compute_120]",
            ),
        )
        with patch.object(self.ship, "ROOT", SCRIPT.parents[3] / "research/x10.17-relay/rp047"):
            for mem8 in (False, True):
                generated = self.ship.cmake_text(True, 1, mem8)
                self.assertNotIn("/utf-8", generated)
            # Both shipping modes use the same pool target overlay and host-only flag.
            for mode_tag, mem8 in (("pool", False), ("mem8-pool", True)):
                self.assertTrue(self.ship.is_pool_target(mode_tag))
                fragment = self.ship.pool_target_cmake("pool/unit.cpp")
                self.assertEqual(
                    fragment.count(
                        "target_compile_options(tst_x10_swap PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/utf-8>)"),
                    1,
                )
                generated = self.ship.cmake_text(True, 1, mem8)
                if mem8:
                    self.assertIn("-DX10_MEM8=1", generated)


if __name__ == "__main__":
    unittest.main()
