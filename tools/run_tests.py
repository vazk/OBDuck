#!/usr/bin/env python3
"""Run the schema toolchain's host tests.

    python3 tools/run_tests.py
    python3 tools/run_tests.py --pattern "test_slots*"

Everything here runs on the laptop. No ESP-IDF, no board, no vehicle: per
CLAUDE.md, protocol logic that can only be tested on hardware is not acceptable,
and the schema toolchain has no excuse to need any of it.
"""

import argparse
import os
import sys
import unittest

TOOLS_DIR = os.path.dirname(os.path.abspath(__file__))
TESTS_DIR = os.path.join(TOOLS_DIR, "tests")

sys.path.insert(0, TOOLS_DIR)
sys.path.insert(0, TESTS_DIR)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--pattern", default="test_*.py")
    parser.add_argument("--verbosity", type=int, default=2)
    arguments = parser.parse_args(argv)

    loader = unittest.TestLoader()
    suite = loader.discover(TESTS_DIR, pattern=arguments.pattern, top_level_dir=TESTS_DIR)
    runner = unittest.TextTestRunner(verbosity=arguments.verbosity)
    result = runner.run(suite)
    return 0 if result.wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main())
