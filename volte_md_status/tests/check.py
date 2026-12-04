# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
import argparse
import errno
import os
from pathlib import Path
import random
import re
import struct
import subprocess
import tempfile


def run(command, **kwargs):
    return subprocess.run(command, check=True, timeout=60, **kwargs)


def main():
    parser = argparse.ArgumentParser(description="Verify the production C volte_md_status binary using deterministic binary replay under ASan+UBSan")
    parser.add_argument("--cc", default=os.environ.get("CC", "clang"))
    args = parser.parse_args()
    tests = Path(__file__).resolve().parent
    source = tests.parent
    c_source = re.sub(r"^#include[^\n]*\n", "", (source / "volte_md_status.c").read_text(), flags=re.M)
    c_source = c_source.replace("int main(void)", "int status_main(void)")
    fixture = (tests / "replay.c").read_text().replace("@SOURCE@", c_source)
    rng = random.Random(886)
    stream = bytearray()
    publications = 0
    expected_kinds = []

    def record(data):
        stream.extend(struct.pack("<i", len(data)))
        stream.extend(data)

    def error(code):
        stream.extend(struct.pack("<i", -code))

    for kind in list(range(16)) + [-1, -2147483648, 16, 2147483647]:
        payload = bytearray(rng.randbytes(56))
        struct.pack_into("<i", payload, 20, kind)
        record(payload)
        publications += 1
        expected_kinds.append(kind)
    record(b"")
    for length in range(56):
        error(errno.EINTR)
        record(rng.randbytes(length))
    for _ in range(10000):
        kind = rng.randrange(8)
        if kind == 0:
            error(errno.EINTR)
        elif kind == 1:
            error(rng.choice([errno.EIO, errno.EAGAIN, errno.ENODEV]))
        else:
            length = 56 if kind >= 4 else rng.randrange(56)
            data = rng.randbytes(length)
            record(data)
            if length == 56:
                publications += 1
                expected_kinds.append(struct.unpack_from("<i", data, 20)[0])
    record(b"")
    with tempfile.TemporaryDirectory(prefix="volte-c-check-") as directory:
        output = Path(directory)
        (output / "replay.c").write_text(fixture)
        run([args.cc, "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-fno-omit-frame-pointer", str(output / "replay.c"), "-o", str(output / "c-replay")])
        c = run([str(output / "c-replay")], input=stream, capture_output=True)
        lines = c.stdout.splitlines()
        pub_lines = [line for line in lines if line.startswith(b"publish ")]
        if len(pub_lines) != publications:
            raise AssertionError(f"Expected {publications} complete-event publications, got {len(pub_lines)}")
        actual_kinds = [int(line.split()[1]) for line in pub_lines]
        if actual_kinds != expected_kinds:
            raise AssertionError("Published event kinds diverged from deterministic replay sequence")
        print(f"PASS: C replay verified for {len(lines)} operations, {len(pub_lines)} complete events, all 56 short-read sizes, seed 886")


if __name__ == "__main__":
    main()
