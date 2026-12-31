#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0

import os
from pathlib import Path
import subprocess
import sys
import tempfile


def main() -> int:
    root = Path(__file__).resolve().parent.parent
    test_src = root / "tests" / "bt_vendor_test.c"
    cc = os.environ.get("CC", "clang")
    with tempfile.TemporaryDirectory(prefix="bt-vendor-test-") as td:
        out = Path(td) / "bt_vendor_test"
        cmd = [
            cc,
            "-std=c11",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-O2",
            "-g",
            "-fsanitize=address,undefined",
            f"-I{root}",
            str(test_src),
            "-pthread",
            "-o",
            str(out),
        ]
        subprocess.run(cmd, check=True)
        subprocess.run([str(out)], check=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
