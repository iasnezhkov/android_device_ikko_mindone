#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0

import os
from pathlib import Path
import subprocess
import sys
import tempfile

EXPECTED_EXPORTS = {
    "mt_ion_open",
    "mt_ion_close",
    "ion_custom_ioctl",
    "ion_share_close",
}

FORBIDDEN_IMPORTS = {
    "close",
    "dumping_callstack",
    "ion_alloc",
    "ion_close",
    "ion_open",
}

HARNESS_LINES = (
    "#include <assert.h>",
    "#include <errno.h>",
    "#include <fcntl.h>",
    "#include <stdio.h>",
    "#include <unistd.h>",
    "",
    "extern int mt_ion_open(const char *name);",
    "extern int mt_ion_close(int fd);",
    "extern int ion_custom_ioctl(int fd, unsigned int cmd, void *arg);",
    "extern int ion_share_close(int fd, int handle_fd);",
    "",
    "static void test_open_unavailable(void)",
    "{",
    '    errno = 0;',
    '    assert(mt_ion_open("vcodec_utility") == -1);',
    '    assert(errno == ENOENT);',
    '    errno = 0;',
    '    assert(mt_ion_open(NULL) == -1);',
    '    assert(errno == ENOENT);',
    "}",
    "",
    "static void test_close_contract(void)",
    "{",
    "    errno = 0;",
    "    assert(mt_ion_close(-1) == -1);",
    "    assert(errno == EBADF);",
    "    int fds[2] = {-1, -1};",
    "    assert(pipe(fds) == 0);",
    "    errno = 0;",
    "    assert(mt_ion_close(fds[0]) == -1);",
    "    assert(errno == ENOTTY);",
    "    assert(fcntl(fds[0], F_GETFD) != -1);",
    "    assert(fcntl(fds[1], F_GETFD) != -1);",
    "    assert(close(fds[0]) == 0);",
    "    assert(close(fds[1]) == 0);",
    "}",
    "",
    "static void test_share_close_contract(void)",
    "{",
    "    errno = 0;",
    "    assert(ion_share_close(-1, -1) == -1);",
    "    assert(errno == EBADF);",
    "    int fds[2] = {-1, -1};",
    "    assert(pipe(fds) == 0);",
    "    errno = 0;",
    "    assert(ion_share_close(-1, fds[1]) == -1);",
    "    assert(errno == EBADF);",
    "    assert(fcntl(fds[1], F_GETFD) != -1);",
    "    errno = 0;",
    "    assert(ion_share_close(fds[0], -1) == -1);",
    "    assert(errno == EBADF);",
    "    assert(fcntl(fds[0], F_GETFD) != -1);",
    "    errno = 0;",
    "    assert(ion_share_close(fds[0], fds[1]) == -1);",
    "    assert(errno == ENOTTY);",
    "    assert(fcntl(fds[0], F_GETFD) != -1);",
    "    assert(fcntl(fds[1], F_GETFD) != -1);",
    "    assert(close(fds[0]) == 0);",
    "    assert(close(fds[1]) == 0);",
    "}",
    "",
    "static void test_custom_ioctl_contract(void)",
    "{",
    "    unsigned int payload[4] = {1U, 2U, 3U, 4U};",
    "    errno = 0;",
    "    assert(ion_custom_ioctl(-1, 1U, payload) == -EBADF);",
    "    assert(errno == EBADF);",
    "    int fds[2] = {-1, -1};",
    "    assert(pipe(fds) == 0);",
    "    errno = 0;",
    "    assert(ion_custom_ioctl(fds[0], 0U, payload) == -ENOTTY);",
    "    assert(errno == ENOTTY);",
    "    assert(fcntl(fds[0], F_GETFD) != -1);",
    "    assert(close(fds[0]) == 0);",
    "    assert(close(fds[1]) == 0);",
    "}",
    "",
    "int main(void)",
    "{",
    "    test_open_unavailable();",
    "    test_close_contract();",
    "    test_share_close_contract();",
    "    test_custom_ioctl_contract();",
    '    printf("PASS libion_mtk_open: 4/4 tests (open, inert close, inert share_close, custom_ioctl)\\n");',
    "    return 0;",
    "}",
)


def _norm_sym(sym: str) -> str:
    return sym[1:] if sym.startswith("_") else sym


def check_exports(obj_path: Path) -> None:
    nm = os.environ.get("NM", "nm")
    proc = subprocess.run([nm, "-g", str(obj_path)], capture_output=True, text=True, check=True)
    exported = set()
    for line in proc.stdout.splitlines():
        parts = line.split()
        if len(parts) >= 3 and parts[1] == "T":
            exported.add(_norm_sym(parts[2]))
    if exported != EXPECTED_EXPORTS:
        raise RuntimeError(
            f"unexpected exported symbols: got {sorted(exported)}, expected {sorted(EXPECTED_EXPORTS)}"
        )


def check_imports(obj_path: Path) -> None:
    nm = os.environ.get("NM", "nm")
    proc = subprocess.run([nm, "-u", str(obj_path)], capture_output=True, text=True, check=True)
    imported = set()
    for line in proc.stdout.splitlines():
        parts = line.split()
        if parts:
            imported.add(_norm_sym(parts[-1]))
    bad = sorted(sym for sym in imported if sym in FORBIDDEN_IMPORTS or sym.startswith("ion_"))
    if bad:
        raise RuntimeError(f"unexpected undefined symbols in libion_mtk_open: {bad}")


def check_bp_wiring(root: Path) -> None:
    bp_text = (root / "Android.bp").read_text(encoding="utf-8")
    for token in (
        'name: "libion_mtk_open"',
        'stem: "libion_mtk"',
        'overrides: ["libion_mtk"]',
    ):
        if token not in bp_text:
            raise RuntimeError(f"ion-open/Android.bp missing {token}")


def main() -> int:
    root = Path(__file__).resolve().parent.parent
    src = root / "ion_mtk_open.c"
    check_bp_wiring(root)
    cc = os.environ.get("CC", "clang")
    with tempfile.TemporaryDirectory(prefix="ion-mtk-test-") as td:
        obj = Path(td) / "ion_mtk_open.o"
        subprocess.run(
            [
                cc,
                "-std=c11",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-fvisibility=hidden",
                "-O2",
                "-c",
                str(src),
                "-o",
                str(obj),
            ],
            check=True,
        )
        check_exports(obj)
        check_imports(obj)

        test_src = Path(td) / "ion_mtk_harness.c"
        test_src.write_text("\n".join(HARNESS_LINES) + "\n", encoding="utf-8")
        out = Path(td) / "ion_mtk_test"
        subprocess.run(
            [
                cc,
                "-std=c11",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-fvisibility=hidden",
                "-O2",
                "-g",
                "-fsanitize=address,undefined",
                "-fno-sanitize-recover=all",
                str(src),
                str(test_src),
                "-o",
                str(out),
            ],
            check=True,
        )
        subprocess.run([str(out)], check=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
