# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
import argparse
import os
from pathlib import Path
import subprocess
import tempfile


def extract(source, signature, end="\n}"):
    if source.count(signature) != 1:
        raise ValueError(f"Expected one production definition: {signature}")
    start = source.index(signature)
    return source[start:source.index(end, start) + len(end)]


def main():
    parser = argparse.ArgumentParser(
        description="Verify Sensors lifecycle, wakeLock instant stop, and binder death handling"
    )
    parser.add_argument("--cxx", default=os.environ.get("CXX", "clang++"))
    args = parser.parse_args()
    source = Path(__file__).resolve().parents[1]
    cpp_src = (source / "Sensors.cpp").read_text()
    h_src = (source / "Sensors.h").read_text()
    template = (source / "tests/lifecycle.cpp").read_text()
    state = extract(h_src, "    struct SensorState {", "\n    };")
    methods = "\n\n".join(extract(cpp_src, sig) for sig in (
        "bool Sensors::enableSensorLocked(",
        "void Sensors::deactivateAllSensorsLocked(",
        "void Sensors::onOneShotTriggered(",
        "void Sensors::stopWakeLockThreadLocked(",
        "void Sensors::readWakeLockFMQ(",
        "void Sensors::onClientDied(",
        "void Sensors::onCallbackBinderDied(",
        "void Sensors::onCallbackBinderUnlinked(",
    ))
    rendered = template.replace("PRODUCTION_STATE", state).replace("PRODUCTION_METHODS", methods)
    with tempfile.TemporaryDirectory(prefix="mindone-sensors-lifecycle-") as td:
        cpp = Path(td) / "lifecycle.cpp"
        bin_path = Path(td) / "lifecycle"
        cpp.write_text(rendered)
        subprocess.run([
            args.cxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-O1", "-g",
            "-pthread", "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
            str(cpp), "-o", str(bin_path),
        ], check=True, timeout=60)
        res = subprocess.run([str(bin_path)], check=True, capture_output=True, text=True, timeout=15)
        print(res.stdout, end="")


if __name__ == "__main__":
    main()
