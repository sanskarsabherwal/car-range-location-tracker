"""
File:        test_host.py
Module:      firmware / tests
Description: Compiles the firmware's drive_state.cpp and messages.cpp for the laptop, runs
             test_drive_state.cpp, and checks the cloud accepts the messages it prints.
             Skipped without a C++ compiler: g++, clang++, or `pip install ziglang`.
Author(s):   Evan Sipple
Created:     2026-12-15
Revision:    0.1, 2026-12-15, first version
"""

import importlib.util
import shutil
import subprocess
import sys
from datetime import datetime, timezone
from pathlib import Path

import pytest

from shared.ingest import parse_message

HERE = Path(__file__).resolve().parent
FIRMWARE = HERE.parents[1]
DEVICE = "C82E18ACA46C"
# Just after the messages' timestamp (1797300000)
NOW = datetime(2026, 12, 15, 2, 1, tzinfo=timezone.utc)


def compiler():
    """The C++ compiler command, or None."""
    for name in ("g++", "clang++"):
        if shutil.which(name):
            return [name]
    if importlib.util.find_spec("ziglang"):
        return [sys.executable, "-m", "ziglang", "c++"]
    return None


@pytest.mark.skipif(compiler() is None, reason="no C++ compiler")
def test_drive_events_and_messages(tmp_path):
    exe = tmp_path / "test_drive_state.exe"
    build = subprocess.run(
        compiler() + ["-std=c++17", "-Wall", "-Wextra", f"-I{HERE}", f"-I{FIRMWARE / 'include'}",
                      str(HERE / "test_drive_state.cpp"), str(FIRMWARE / "src" / "drive_state.cpp"),
                      str(FIRMWARE / "src" / "messages.cpp"), "-o", str(exe)],
        capture_output=True, text=True)
    assert build.returncode == 0, build.stderr
    run = subprocess.run([str(exe)], capture_output=True, text=True)
    assert run.returncode == 0, run.stdout

    lines = [x[4:] for x in run.stdout.splitlines() if x.startswith("MSG ")]
    msgs = [parse_message(x.encode(), DEVICE, NOW) for x in lines]
    assert [m.t for m in msgs] == ["park", "theft", "hb"] * 2
    assert all(m.has_position for m in msgs[:3]) and not any(m.has_position for m in msgs[3:])
    assert msgs[0].get("fuel") == 100.0 and msgs[3].get("fuel") is None
    assert (msgs[1].get("spd"), msgs[1].get("rpm")) == (158.4, 16383)
