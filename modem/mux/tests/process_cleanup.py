# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 The LineageOS Project

import os
from pathlib import Path
import signal
import subprocess
import time


def live_group(group):
    proc = Path("/proc")
    if proc.is_dir():
        members = set()
        for entry in proc.iterdir():
            if not entry.name.isdecimal():
                continue
            try:
                fields = (entry / "stat").read_bytes().rsplit(b")", 1)[1].split()
                if int(fields[2]) == group and fields[0] not in (b"Z", b"X"):
                    members.add(int(entry.name))
            except (OSError, IndexError, ValueError):
                continue
        return members
    result = subprocess.run(["ps", "-axo", "pid=,pgid=,state="], check=True, stdout=subprocess.PIPE, timeout=1)
    return {int(pid) for pid, pgid, state in (line.split() for line in result.stdout.splitlines())
            if int(pgid) == group and not state.startswith((b"Z", b"X"))}


def stop_process(child):
    child.poll()
    if not live_group(child.pid):
        return False
    try:
        os.killpg(child.pid, signal.SIGTERM)
    except ProcessLookupError:
        return True
    deadline = time.monotonic() + 8
    grace = time.monotonic() + 1
    try:
        while time.monotonic() < deadline:
            child.poll()
            members = live_group(child.pid)
            if not members:
                child.wait(timeout=1)
                return True
            if time.monotonic() >= grace:
                try:
                    os.killpg(child.pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
            time.sleep(0.05)
        raise TimeoutError(f"Process group cleanup was not proved: {child.pid}")
    except BaseException:
        try:
            os.killpg(child.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        child.wait(timeout=1)
        raise
