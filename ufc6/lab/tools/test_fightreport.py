#!/usr/bin/env python3
"""test_fightreport.py - Automated verification suite for fightreport.py.

Runs against the five provided fight logs (plus synthetic edge cases, --vs,
--table CSV upsert, filename-vs-log disagreement, and mock llvm-symbolizer).
Standard library only (unittest).
"""

from __future__ import annotations

import csv
import os
import subprocess
from unittest import mock
import sys
import tempfile
import unittest
from pathlib import Path

# Ensure sibling fightreport.py is importable regardless of working directory
SCRIPT_DIR = Path(__file__).resolve().parent
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))

import fightreport as fr


def _find_logs_dir() -> Path:
    env_dir = os.environ.get("FIGHTREPORT_LOGS_DIR")
    if env_dir and Path(env_dir).is_dir():
        return Path(env_dir)
    candidates = [
        SCRIPT_DIR / "logs",
        Path.cwd() / "logs",
        SCRIPT_DIR.parent / "intermediate" / "work" / "logs",
    ]
    for c in candidates:
        if c.is_dir():
            return c
    raise FileNotFoundError(
        "Could not locate logs/ directory. Place logs/ next to test_fightreport.py "
        "or set FIGHTREPORT_LOGS_DIR."
    )


LOGS_DIR = _find_logs_dir()

LOG_002422 = LOGS_DIR / "20261206_002422_perf_1440_fullshadows_shaders_replace_ab-flushdeps_crowd_nozones.log"
LOG_020901 = LOGS_DIR / "20261206_020901_perf_1440_fullshadows_shaders_replace_crowd_nozones.log"
LOG_040241 = LOGS_DIR / "20261206_040241_perf_fullshadows_shaders_pro_replace_crowd_native1440_dlaa_nozones.log"
LOG_045346 = LOGS_DIR / "20261206_045346_perf_fullshadows_shaders_basedlss_replace_crowd_native1440_quality.log"
LOG_045857 = LOGS_DIR / "20261206_045857_perf_fullshadows_shaders_pro_replace_crowd_native1440_dlaa.log"


class TestFiveFightLogs(unittest.TestCase):
    def test_002422_base_1440_ab_flushdeps(self) -> None:
        p = fr.parse_log(LOG_002422)
        self.assertEqual(p.setup.mode, "base")
        self.assertEqual(p.setup.render_res, "2560x1440")
        self.assertEqual(p.setup.output_res, "1920x1080")
        self.assertEqual(p.setup.upscaler, "none")
        self.assertFalse(p.setup.gpu_zones)
        self.assertTrue(p.setup.crowd)
        self.assertTrue(p.setup.full_shadows)
        self.assertTrue(p.setup.is_clean)
        self.assertEqual(len(p.setup.shader_replaces), 1)
        self.assertFalse(p.crash.crashed)

        # Fight windows: W3..W6
        self.assertEqual([w.index for w in p.summary.fight_windows], [3, 4, 5, 6])
        self.assertAlmostEqual(p.summary.fps_mean or 0.0, 41.9, delta=0.5)

        # A/B flushdeps: ON beats OFF, >= 6 pairs, positive median & mean delta
        self.assertIsNotNone(p.ab)
        assert p.ab is not None
        self.assertEqual(p.ab.feature, "flushdeps")
        self.assertGreaterEqual(len(p.ab.pairs), 6)
        self.assertGreater(p.ab.on_wins, len(p.ab.pairs) // 2)
        self.assertGreater(p.ab.on_fps, p.ab.off_fps)
        self.assertGreater(p.ab.median_delta_fps, 0.0)
        self.assertGreater(p.ab.mean_delta_fps, 0.0)
        self.assertGreater(p.engine.chain_flush_totals["deferred"], 0)
        self.assertGreater(p.engine.chain_deps_totals["placed"], 0)

    def test_020901_base_1440_crowd_nozones(self) -> None:
        p = fr.parse_log(LOG_020901)
        self.assertEqual(p.setup.mode, "base")
        self.assertEqual(p.setup.render_res, "2560x1440")
        self.assertEqual(p.setup.output_res, "1920x1080")
        self.assertEqual(p.setup.upscaler, "none")
        self.assertFalse(p.setup.gpu_zones)
        self.assertTrue(p.setup.crowd)
        self.assertTrue(p.setup.full_shadows)
        self.assertTrue(p.setup.is_clean)
        self.assertIsNone(p.ab)
        self.assertFalse(p.crash.crashed)
        self.assertEqual(len(p.setup.shader_replaces), 2)
        self.assertEqual([w.index for w in p.summary.fight_windows], [3, 4, 5, 6, 7])

    def test_040241_pro_native1440_dlaa_nozones(self) -> None:
        p = fr.parse_log(LOG_040241)
        self.assertEqual(p.setup.mode, "Pro")
        self.assertEqual(p.setup.render_res, "2560x1440")
        self.assertEqual(p.setup.output_res, "2560x1440")
        self.assertEqual(p.setup.upscaler, "DLAA")
        self.assertFalse(p.setup.gpu_zones)
        self.assertTrue(p.setup.crowd)
        self.assertTrue(p.setup.full_shadows)
        self.assertTrue(p.setup.is_clean)
        self.assertFalse(p.crash.crashed)
        self.assertEqual(len(p.setup.shader_replaces), 4)
        self.assertGreaterEqual(len(p.summary.fight_windows), 4)
        self.assertGreater(p.summary.gpu_busy_mean or 0.0, 23.0)
        self.assertLess(p.summary.gpu_busy_mean or 99.0, 27.0)

    def test_045346_basedlss_native1440_quality_zones_crash(self) -> None:
        p = fr.parse_log(LOG_045346)
        self.assertEqual(p.setup.mode, "base")
        self.assertEqual(p.setup.render_res, "1708x960")
        self.assertEqual(p.setup.output_res, "2560x1440")
        self.assertEqual(p.setup.upscaler, "base DLSS (quality)")
        self.assertTrue(p.setup.gpu_zones)
        self.assertTrue(p.setup.crowd)
        self.assertTrue(p.setup.full_shadows)
        self.assertTrue(p.crash.crashed)
        self.assertEqual(p.crash.blocks[-1].file_line, "masterSemaphore.cpp:381")
        self.assertEqual(len(p.crash.device_fault_lines), 1)
        self.assertEqual([w.index for w in p.summary.fight_windows], [3])

    def test_045857_pro_native1440_dlaa_zones_bda_crash(self) -> None:
        p = fr.parse_log(LOG_045857)
        self.assertEqual(p.setup.mode, "Pro")
        self.assertEqual(p.setup.render_res, "2560x1440")
        self.assertEqual(p.setup.output_res, "2560x1440")
        self.assertEqual(p.setup.upscaler, "DLAA")
        self.assertTrue(p.setup.gpu_zones)
        self.assertFalse(p.setup.is_clean)
        self.assertTrue(any("bda-capture (267 lines)" in f for f in p.setup.debug_flags))
        self.assertTrue(p.crash.crashed)
        self.assertEqual(len(p.crash.blocks), 2)
        self.assertEqual(p.crash.blocks[-1].file_line, "masterSemaphore.cpp:381")
        self.assertEqual(len(p.summary.fight_windows), 15)
        self.assertAlmostEqual(p.summary.fps_min or 0.0, 31.5, delta=0.2)
        self.assertAlmostEqual(p.summary.fps_max or 0.0, 36.3, delta=0.2)


class TestFeaturesAndEdgeCases(unittest.TestCase):
    def test_vs_comparison_warnings(self) -> None:
        a = fr.parse_log(LOG_040241)
        b = fr.parse_log(LOG_045857)
        md = fr.render_comparison(a, b)
        self.assertIn("Comparability Warnings", md)
        self.assertIn("GPU zones differ", md)
        self.assertIn("bda-capture (267 lines)", md)
        self.assertIn("Crash:", md)
        self.assertIn("masterSemaphore.cpp:381", md)

    def test_csv_table_append_and_update(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            csv_path = Path(td) / "runs.csv"
            p1 = fr.parse_log(LOG_002422)
            p2 = fr.parse_log(LOG_040241)
            fr.update_csv_table(csv_path, [p1])
            fr.update_csv_table(csv_path, [p1, p2])  # update p1 in place, append p2

            with csv_path.open("r", encoding="utf-8", newline="") as fh:
                rows = list(csv.DictReader(fh))
            self.assertEqual(len(rows), 2)
            self.assertEqual(rows[0]["log"], LOG_002422.name)
            self.assertEqual(rows[0]["mode"], "base")
            self.assertEqual(rows[0]["ab_feature"], "flushdeps")
            self.assertEqual(rows[1]["log"], LOG_040241.name)
            self.assertEqual(rows[1]["mode"], "Pro")

    def test_filename_log_disagreement_log_wins(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            # Filename claims Pro + nozones, but log has base + gpu-zones
            fake_log = Path(td) / "20261206_999999_perf_pro_nozones.log"
            fake_log.write_text(
                "Title profile PPSA23566: red zone protection\n"
                "drain-stats: 30.0s frames=1200 (40.0/s) presents=1200 | "
                "full-drain n=100 100.0ms (0.08ms/frame) | tick-wait n=100 100.0ms (0.08ms/frame) | "
                "priority-wait n=10 1.0ms (0.00ms/frame) | blocked-poll n=0 0.0ms (0.00ms/frame) | "
                "submit n=12000 200.0ms (0.17ms/frame) | queue-lock-wait n=10000 5.0ms (0.00ms/frame) | "
                "gpu-busy n=10000 24000.0ms (20.00ms/frame) | gpu-gap n=10000 6000.0ms (5.00ms/frame) | "
                "readback n=1000 100.0MiB clean=5\n"
                "  gpu-zones      19.80ms/frame: game-draw=10.00ms/500\n",
                encoding="utf-8",
            )
            p = fr.parse_log(fake_log)
            self.assertEqual(p.setup.mode, "base")
            self.assertTrue(p.setup.gpu_zones)
            self.assertGreaterEqual(len(p.setup.disagreements), 2)
            md = fr.render_report(p)
            self.assertIn("Setup disagreement", md)

    def test_truncated_and_no_fight_logs_do_not_crash(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            empty_log = Path(td) / "20261206_000000_perf_empty.log"
            empty_log.write_text("", encoding="utf-8")
            p_empty = fr.parse_log(empty_log)
            md_empty = fr.render_report(p_empty)
            self.assertIn("No `drain-stats:` windows found", md_empty)

            menu_only = Path(td) / "20261206_000001_perf_menu.log"
            menu_only.write_text(
                "drain-stats: 30.0s frames=2900 (96.7/s) presents=2900 | "
                "full-drain n=100 50.0ms (0.02ms/frame) | tick-wait n=100 50.0ms (0.02ms/frame) | "
                "priority-wait n=10 1.0ms (0.00ms/frame) | blocked-poll n=0 0.0ms (0.00ms/frame) | "
                "submit n=10000 200.0ms (0.07ms/frame) | queue-lock-wait n=9000 2.0ms (0.00ms/frame) | "
                "gpu-busy n=8000 6000.0ms (2.07ms/frame) | gpu-gap n=8000 8000.0ms (2.76ms/frame) | "
                "readback n=1000 50.0MiB clean=1\n"
                "  frame-times    p50=7ms p95=15ms p99=25ms max=100ms >=25ms=20 of 2900 (0.7%)\n",
                encoding="utf-8",
            )
            p_menu = fr.parse_log(menu_only)
            self.assertEqual(len(p_menu.summary.fight_windows), 0)
            md_menu = fr.render_report(p_menu)
            self.assertIn("No fight windows detected", md_menu)

    def test_symbolizer_invocation_and_address_minus_one(self) -> None:
        captured: dict[str, object] = {}

        def fake_run(cmd, input=None, **kwargs):
            captured["cmd"] = cmd
            captured["input"] = input
            names = {
                "0x140f97d31": "Common::DbgNotImplementedHandler(char const *, char const *, int)",
                "0x140922a04": "Libs::Graphics::MasterSemaphore::Wait(unsigned __int64)",
                "0x1408ca9c5": "Libs::Graphics::CommandScheduler::Wait(unsigned __int64)",
            }
            out_lines = []
            for ln in (input or "").splitlines():
                out_lines.append(names.get(ln.strip().lower(), "??"))
                out_lines.append("??:0:0")
                out_lines.append("")
            return subprocess.CompletedProcess(cmd, 0, stdout="\n".join(out_lines), stderr="")

        with mock.patch("fightreport.subprocess.run", side_effect=fake_run) as m_run:
            p = fr.parse_log(
                LOG_045346,
                exe_path="kyty_emulator.exe",
                symbolizer_path="llvm-symbolizer.exe",
            )
            self.assertEqual(m_run.call_count, 1)
            self.assertEqual(captured["cmd"], ["llvm-symbolizer.exe", "--obj=kyty_emulator.exe"])
            received = str(captured["input"]).splitlines()
            self.assertIn("0x140f97d31", received)
            self.assertIn("0x140922a04", received)
            self.assertIn("0x1408ca9c5", received)
            md = fr.render_report(p)
            self.assertIn("Common::DbgNotImplementedHandler", md)
            self.assertIn("Libs::Graphics::MasterSemaphore::Wait", md)


if __name__ == "__main__":
    unittest.main(verbosity=2)