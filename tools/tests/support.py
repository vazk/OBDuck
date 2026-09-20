"""Shared helpers for the host tests."""

import os
import subprocess
import sys

TOOLS_DIR = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
REPO_ROOT = os.path.dirname(TOOLS_DIR)
SCHEMA_DIR = os.path.join(REPO_ROOT, "schema")
SIGNALS = os.path.join(SCHEMA_DIR, "signals.yaml")
LOCK = os.path.join(SCHEMA_DIR, "slots.lock.json")
VECTORS = os.path.join(SCHEMA_DIR, "testvectors")
PROFILE = os.path.join(SCHEMA_DIR, "vehicle", "subaru-wrx-sti-2014")
CAPTURE = os.path.join(PROFILE, "captures", "synthetic_idle_v1.log")
TESTDATA = os.path.join(TOOLS_DIR, "testdata")
SLOT_FIXTURES = os.path.join(TESTDATA, "slots")

if TOOLS_DIR not in sys.path:
    sys.path.insert(0, TOOLS_DIR)


def run_tool(name, *arguments):
    """Run one of the tools as a subprocess, the way CI does."""
    completed = subprocess.run(
        [sys.executable, os.path.join(TOOLS_DIR, name)] + list(arguments),
        capture_output=True,
        text=True,
        cwd=REPO_ROOT,
        check=False,
    )
    return completed


def read(path):
    with open(path, "r", encoding="utf-8") as handle:
        return handle.read()


def write(path, text):
    directory = os.path.dirname(path)
    if directory:
        os.makedirs(directory, exist_ok=True)
    with open(path, "w", encoding="utf-8") as handle:
        handle.write(text)
