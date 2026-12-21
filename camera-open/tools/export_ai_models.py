#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0

import argparse
from collections import OrderedDict
import hashlib
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import urllib.request
from pathlib import Path

MODEL_SOURCES = {
    "pmrid_ckpt": "https://raw.githubusercontent.com/MegEngine/PMRID/main/models/torch_pretrained.ckp",
    "ia3dlut_ckpt": "https://huggingface.co/WeiChen80percent/image-adaptive-3dlut/resolve/main/best.pt",
    "sci_ckpt": "https://raw.githubusercontent.com/vis-opt-group/SCI/main/CVPR/weights/easy.pt",
    "selfie_tflite": "https://storage.googleapis.com/mediapipe-models/image_segmenter/selfie_segmenter/float16/latest/selfie_segmenter.tflite",
}

MODEL_SHA256 = {
    "pmrid_ckpt": "9361614f3514d27351d81909f2215c0fdc38619c0288d936b7266485ac106c14",
    "ia3dlut_ckpt": "6a1bcb229a67f221851cc1314df8279354bd807044f523da5d83b62db44c58fe",
    "sci_ckpt": "b17326a26a93bf187ecbab217f9d3c57467a8b56020d4d9ff600ba257bbffb36",
    "selfie_tflite": "191ac9529ae506ee0beefa6b2c945a172dab9d07d1e802a290a4e4038226658b",
}


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def verify_sha256(path: Path, expected_sha256: str | None, allow_unverified: bool) -> None:
    if allow_unverified:
        return
    if not expected_sha256:
        raise ValueError(f"missing pinned SHA-256 for {path.name}; pass --allow-unverified to override")
    actual = sha256_file(path)
    if actual.lower() != expected_sha256.lower():
        path.unlink(missing_ok=True)
        raise ValueError(
            f"SHA-256 mismatch for {path.name}: expected {expected_sha256}, got {actual}"
        )


def download_file(
    url: str,
    dst: Path,
    expected_sha256: str | None = None,
    allow_unverified: bool = False,
) -> Path:
    dst.parent.mkdir(parents=True, exist_ok=True)
    if dst.is_file() and dst.stat().st_size > 0:
        verify_sha256(dst, expected_sha256, allow_unverified)
        return dst
    tmp = dst.with_suffix(dst.suffix + ".part")
    req = urllib.request.Request(url, headers={"User-Agent": "mindone-camera-open/1.0"})
    try:
        with urllib.request.urlopen(req, timeout=120) as resp, open(tmp, "wb") as out:
            shutil.copyfileobj(resp, out)
        verify_sha256(tmp, expected_sha256, allow_unverified)
        os.replace(tmp, dst)
    finally:
        tmp.unlink(missing_ok=True)
    return dst


def find_mnnconvert(explicit: str | None) -> list[str]:
    if explicit:
        return [explicit]
    for name in ("mnnconvert", "MNNConvert"):
        found = shutil.which(name)
        if found:
            return [found]
    return [sys.executable, "-m", "MNN.tools.mnnconvert"]


def run_mnnconvert(cmd_prefix: list[str], framework: str, src: Path, dst: Path, fp16: bool) -> None:
    cmd = list(cmd_prefix) + [
        "-f",
        framework,
        "--modelFile",
        str(src),
        "--MNNModel",
        str(dst),
    ]
    if fp16:
        cmd.append("--fp16")
    subprocess.run(cmd, check=True)


def build_ia3dlut_classifier():
    import torch.nn as nn

    class Ia3dLutClassifier(nn.Module):
        def __init__(self):
            super().__init__()

            def blk(ci, co, norm=True):
                layers = [nn.Conv2d(ci, co, 3, stride=2, padding=1), nn.LeakyReLU(0.2)]
                if norm:
                    layers.append(nn.InstanceNorm2d(co, affine=True))
                return layers

            self.model = nn.Sequential(
                nn.Identity(),
                *blk(3, 16, True),
                *blk(16, 32, True),
                *blk(32, 64, True),
                *blk(64, 128, True),
                *blk(128, 128, False),
                nn.Identity(),
                nn.Conv2d(128, 3, 8, padding=0),
            )

        def forward(self, x):
            return self.model(x).reshape(x.shape[0], 3)

    return Ia3dLutClassifier()


def build_sci_enhance():
    import torch
    import torch.nn as nn

    class SciEnhance(nn.Module):
        def __init__(self, channels=3):
            super().__init__()
            self.in_conv = nn.Sequential(nn.Conv2d(3, channels, 3, 1, 1), nn.ReLU())
            self.conv = nn.Sequential(
                nn.Conv2d(channels, channels, 3, 1, 1),
                nn.BatchNorm2d(channels),
                nn.ReLU(),
            )
            self.out_conv = nn.Sequential(nn.Conv2d(channels, 3, 3, 1, 1), nn.Sigmoid())

        def forward(self, x):
            fea = self.in_conv(x)
            fea = fea + self.conv(fea)
            return torch.clamp(self.out_conv(fea) + x, 0.0001, 1.0)

    return SciEnhance(3)


def export_onnx_to_mnn(model, dummy, onnx_path: Path, mnn_path: Path, mnn_cmd: list[str], fp16: bool) -> None:
    import torch

    model.eval()
    with torch.no_grad():
        _ = model(dummy)
    torch.onnx.export(
        model,
        dummy,
        str(onnx_path),
        opset_version=13,
        dynamo=False,
        input_names=["input"],
        output_names=["output"],
    )
    run_mnnconvert(mnn_cmd, "ONNX", onnx_path, mnn_path, fp16)


def build_pmrid_network():
    import torch.nn as nn

    def conv2d_block(
        in_channels: int,
        out_channels: int,
        kernel_size: int,
        stride: int,
        padding: int,
        is_separable: bool = False,
        has_relu: bool = False,
    ):
        modules = OrderedDict()
        if is_separable:
            modules["depthwise"] = nn.Conv2d(
                in_channels,
                in_channels,
                kernel_size,
                stride,
                padding,
                groups=in_channels,
                bias=False,
            )
            modules["pointwise"] = nn.Conv2d(
                in_channels,
                out_channels,
                kernel_size=1,
                stride=1,
                padding=0,
                bias=True,
            )
        else:
            modules["conv"] = nn.Conv2d(
                in_channels,
                out_channels,
                kernel_size,
                stride,
                padding,
                bias=True,
            )
        if has_relu:
            modules["relu"] = nn.ReLU()
        return nn.Sequential(modules)

    class EncoderBlock(nn.Module):
        def __init__(self, in_channels: int, mid_channels: int, out_channels: int, stride: int = 1):
            super().__init__()
            self.conv1 = conv2d_block(
                in_channels,
                mid_channels,
                kernel_size=5,
                stride=stride,
                padding=2,
                is_separable=True,
                has_relu=True,
            )
            self.conv2 = conv2d_block(
                mid_channels,
                out_channels,
                kernel_size=5,
                stride=1,
                padding=2,
                is_separable=True,
                has_relu=False,
            )
            self.proj = (
                nn.Identity()
                if stride == 1 and in_channels == out_channels
                else conv2d_block(
                    in_channels,
                    out_channels,
                    kernel_size=3,
                    stride=stride,
                    padding=1,
                    is_separable=True,
                    has_relu=False,
                )
            )
            self.relu = nn.ReLU()

        def forward(self, x):
            proj = self.proj(x)
            x = self.conv1(x)
            x = self.conv2(x)
            return self.relu(x + proj)

    def encoder_stage(in_channels: int, out_channels: int, num_blocks: int):
        blocks = [
            EncoderBlock(
                in_channels=in_channels,
                mid_channels=out_channels // 4,
                out_channels=out_channels,
                stride=2,
            )
        ]
        for _ in range(num_blocks - 1):
            blocks.append(
                EncoderBlock(
                    in_channels=out_channels,
                    mid_channels=out_channels // 4,
                    out_channels=out_channels,
                    stride=1,
                )
            )
        return nn.Sequential(*blocks)

    class DecoderBlock(nn.Module):
        def __init__(self, in_channels: int, out_channels: int, kernel_size: int = 3):
            super().__init__()
            padding = kernel_size // 2
            self.conv0 = conv2d_block(
                in_channels,
                out_channels,
                kernel_size=kernel_size,
                padding=padding,
                stride=1,
                is_separable=True,
                has_relu=True,
            )
            self.conv1 = conv2d_block(
                out_channels,
                out_channels,
                kernel_size=kernel_size,
                padding=padding,
                stride=1,
                is_separable=True,
                has_relu=False,
            )

        def forward(self, x):
            inp = x
            x = self.conv0(x)
            x = self.conv1(x)
            return x + inp

    class DecoderStage(nn.Module):
        def __init__(self, in_channels: int, skip_in_channels: int, out_channels: int):
            super().__init__()
            self.decode_conv = DecoderBlock(in_channels, in_channels, kernel_size=3)
            self.upsample = nn.ConvTranspose2d(in_channels, out_channels, kernel_size=2, stride=2, padding=0)
            self.proj_conv = conv2d_block(
                skip_in_channels,
                out_channels,
                kernel_size=3,
                stride=1,
                padding=1,
                is_separable=True,
                has_relu=True,
            )

        def forward(self, inputs):
            inp, skip = inputs
            x = self.decode_conv(inp)
            x = self.upsample(x)
            y = self.proj_conv(skip)
            return x + y

    class PmridNetwork(nn.Module):
        def __init__(self):
            super().__init__()
            self.conv0 = conv2d_block(
                in_channels=4,
                out_channels=16,
                kernel_size=3,
                padding=1,
                stride=1,
                is_separable=False,
                has_relu=True,
            )
            self.enc1 = encoder_stage(in_channels=16, out_channels=64, num_blocks=2)
            self.enc2 = encoder_stage(in_channels=64, out_channels=128, num_blocks=2)
            self.enc3 = encoder_stage(in_channels=128, out_channels=256, num_blocks=4)
            self.enc4 = encoder_stage(in_channels=256, out_channels=512, num_blocks=4)
            self.encdec = conv2d_block(
                in_channels=512,
                out_channels=64,
                kernel_size=3,
                padding=1,
                stride=1,
                is_separable=True,
                has_relu=True,
            )
            self.dec1 = DecoderStage(in_channels=64, skip_in_channels=256, out_channels=64)
            self.dec2 = DecoderStage(in_channels=64, skip_in_channels=128, out_channels=32)
            self.dec3 = DecoderStage(in_channels=32, skip_in_channels=64, out_channels=32)
            self.dec4 = DecoderStage(in_channels=32, skip_in_channels=16, out_channels=16)
            self.out0 = DecoderBlock(in_channels=16, out_channels=16, kernel_size=3)
            self.out1 = conv2d_block(
                in_channels=16,
                out_channels=4,
                kernel_size=3,
                stride=1,
                padding=1,
                is_separable=False,
                has_relu=False,
            )

        def forward(self, inp):
            conv0 = self.conv0(inp)
            conv1 = self.enc1(conv0)
            conv2 = self.enc2(conv1)
            conv3 = self.enc3(conv2)
            conv4 = self.enc4(conv3)
            conv5 = self.encdec(conv4)
            up3 = self.dec1((conv5, conv3))
            up2 = self.dec2((up3, conv2))
            up1 = self.dec3((up2, conv1))
            x = self.dec4((up1, conv0))
            x = self.out0(x)
            x = self.out1(x)
            return inp + x

    return PmridNetwork()


def export_pmrid(
    cache_dir: Path,
    work_dir: Path,
    out_dir: Path,
    mnn_cmd: list[str],
    fp16: bool,
    allow_unverified: bool,
) -> dict:
    import torch

    ckpt = download_file(
        MODEL_SOURCES["pmrid_ckpt"],
        cache_dir / "pmrid_torch_pretrained.ckp",
        MODEL_SHA256["pmrid_ckpt"],
        allow_unverified,
    )
    net = build_pmrid_network()
    net.load_state_dict(torch.load(str(ckpt), map_location="cpu", weights_only=True))
    mnn_path = out_dir / "pmrid_256_fp16.mnn"
    export_onnx_to_mnn(
        net,
        torch.rand(1, 4, 256, 256),
        work_dir / "pmrid_256.onnx",
        mnn_path,
        mnn_cmd,
        fp16,
    )
    return {
        "file": mnn_path.name,
        "bytes": mnn_path.stat().st_size,
        "sha256": sha256_file(mnn_path),
        "license": "Apache-2.0",
        "source": "https://github.com/MegEngine/PMRID",
    }


def write_ia3dlut_basis_bin(luts_np, out_path: Path) -> None:
    import numpy as np

    arr = np.asarray(luts_np, dtype=np.float32)
    if arr.ndim != 5 or arr.shape[1] != 3:
        raise ValueError(f"unexpected IA-3DLUT tensor shape {arr.shape}")
    num_luts = arr.shape[0]
    dim = arr.shape[2]
    axis2_r = float(arr[0, 0, dim - 1, 0, 0] - arr[0, 0, 0, 0, 0])
    axis4_r = float(arr[0, 0, 0, 0, dim - 1] - arr[0, 0, 0, 0, 0])
    if axis2_r >= axis4_r:
        bgr_c = np.ascontiguousarray(arr.transpose(0, 4, 3, 2, 1), dtype=np.float32)
    else:
        bgr_c = np.ascontiguousarray(arr.transpose(0, 2, 3, 4, 1), dtype=np.float32)
    with open(out_path, "wb") as f:
        f.write(b"MLUT")
        f.write(struct.pack("<II", num_luts, dim))
        f.write(bgr_c.tobytes())


def export_ia3dlut(
    cache_dir: Path,
    work_dir: Path,
    out_dir: Path,
    mnn_cmd: list[str],
    fp16: bool,
    allow_unverified: bool,
) -> dict:
    import torch

    ckpt = download_file(
        MODEL_SOURCES["ia3dlut_ckpt"],
        cache_dir / "ia3dlut_best.pt",
        MODEL_SHA256["ia3dlut_ckpt"],
        allow_unverified,
    )
    sd = torch.load(str(ckpt), map_location="cpu", weights_only=True)
    if "model" in sd:
        sd = sd["model"]
    cls = build_ia3dlut_classifier()
    cls_sd = {k.replace("classifier.", ""): v for k, v in sd.items() if k.startswith("classifier.")}
    cls.load_state_dict(cls_sd, strict=True)
    mnn_path = out_dir / "ia3dlut_256_fp16.mnn"
    export_onnx_to_mnn(
        cls,
        torch.rand(1, 3, 256, 256),
        work_dir / "ia3dlut_256.onnx",
        mnn_path,
        mnn_cmd,
        fp16,
    )
    basis_path = out_dir / "ia3dlut_basis.bin"
    write_ia3dlut_basis_bin(sd["luts"].cpu().numpy(), basis_path)
    return {
        "file": mnn_path.name,
        "bytes": mnn_path.stat().st_size,
        "sha256": sha256_file(mnn_path),
        "basis_file": basis_path.name,
        "basis_bytes": basis_path.stat().st_size,
        "basis_sha256": sha256_file(basis_path),
        "license": "Apache-2.0",
        "source": "https://github.com/HuiZeng/Image-Adaptive-3DLUT",
    }


def export_sci(
    cache_dir: Path,
    work_dir: Path,
    out_dir: Path,
    mnn_cmd: list[str],
    fp16: bool,
    allow_unverified: bool,
) -> dict:
    import torch

    ckpt = download_file(
        MODEL_SOURCES["sci_ckpt"],
        cache_dir / "sci_easy.pt",
        MODEL_SHA256["sci_ckpt"],
        allow_unverified,
    )
    sd = torch.load(str(ckpt), map_location="cpu", weights_only=True)
    sci = build_sci_enhance()
    clean = {
        k.replace("enhance.", ""): v
        for k, v in sd.items()
        if k.startswith("enhance.") and not k.startswith("enhance.blocks.")
    }
    sci.load_state_dict(clean, strict=True)
    mnn_path = out_dir / "sci_256_fp16.mnn"
    export_onnx_to_mnn(
        sci,
        torch.rand(1, 3, 256, 256),
        work_dir / "sci_256.onnx",
        mnn_path,
        mnn_cmd,
        fp16,
    )
    return {
        "file": mnn_path.name,
        "bytes": mnn_path.stat().st_size,
        "sha256": sha256_file(mnn_path),
        "license": "MIT",
        "source": "https://github.com/vis-opt-group/SCI",
    }


def export_selfie(
    cache_dir: Path,
    out_dir: Path,
    mnn_cmd: list[str],
    fp16: bool,
    allow_unverified: bool,
) -> dict:
    tflite_path = download_file(
        MODEL_SOURCES["selfie_tflite"],
        cache_dir / "selfie_segmenter.tflite",
        MODEL_SHA256["selfie_tflite"],
        allow_unverified,
    )
    mnn_path = out_dir / "selfie_segmenter_fp16.mnn"
    run_mnnconvert(mnn_cmd, "TFLITE", tflite_path, mnn_path, fp16)
    return {
        "file": mnn_path.name,
        "bytes": mnn_path.stat().st_size,
        "sha256": sha256_file(mnn_path),
        "license": "Apache-2.0",
        "source": "https://developers.google.com/mediapipe",
    }


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Export MindOne open-camera AI photo models (PMRID, IA-3DLUT, SCI, Selfie) to Alibaba MNN FP16."
    )
    parser.add_argument("--out", required=True, help="Output directory for .mnn and basis .bin files")
    parser.add_argument("--cache", default="", help="Download cache directory (defaults to temporary dir)")
    parser.add_argument(
        "--models",
        default="pmrid,ia3dlut,sci,selfie",
        help="Comma-separated list of models to export: pmrid,ia3dlut,sci,selfie",
    )
    parser.add_argument("--mnn-convert", default="", help="Explicit path to mnnconvert / MNNConvert binary")
    parser.add_argument("--no-fp16", action="store_true", help="Disable FP16 weight quantization in MNNConvert")
    parser.add_argument(
        "--allow-unverified",
        action="store_true",
        help="Skip pinned SHA-256 verification for custom or updated checkpoints",
    )
    args = parser.parse_args()

    out_dir = Path(args.out).resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    mnn_cmd = find_mnnconvert(args.mnn_convert or None)
    fp16 = not args.no_fp16
    selected = [m.strip().lower() for m in args.models.split(",") if m.strip()]

    with tempfile.TemporaryDirectory(prefix="mindone_ai_export_") as tmp_s:
        work_dir = Path(tmp_s)
        cache_dir = Path(args.cache).resolve() if args.cache else (work_dir / "cache")
        cache_dir.mkdir(parents=True, exist_ok=True)
        manifest = {"fp16": fp16, "models": {}}

        for name in selected:
            if name == "pmrid":
                manifest["models"]["pmrid"] = export_pmrid(
                    cache_dir, work_dir, out_dir, mnn_cmd, fp16, args.allow_unverified
                )
            elif name == "ia3dlut":
                manifest["models"]["ia3dlut"] = export_ia3dlut(
                    cache_dir, work_dir, out_dir, mnn_cmd, fp16, args.allow_unverified
                )
            elif name == "sci":
                manifest["models"]["sci"] = export_sci(
                    cache_dir, work_dir, out_dir, mnn_cmd, fp16, args.allow_unverified
                )
            elif name == "selfie":
                manifest["models"]["selfie"] = export_selfie(
                    cache_dir, out_dir, mnn_cmd, fp16, args.allow_unverified
                )
            else:
                raise ValueError(f"unsupported model target: {name}")

        manifest_path = out_dir / "manifest.json"
        manifest_path.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
        print(json.dumps(manifest, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
