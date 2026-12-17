#!/usr/bin/env python3
"""Runs the C protocol unit suite for tools/appletv/worker_test.py.
Builds it if needed via proto_test.sh's output convention, or runs a
fresh compile. Kept tiny so the worker suite stays Python-only at the
top level.
MIT License, Copyright (c) 2026 Melodious contributors.
"""
import os
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
sh = HERE / "proto_test.sh"
raise SystemExit(subprocess.run(["sh", str(sh)], env=os.environ).returncode)