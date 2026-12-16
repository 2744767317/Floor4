#!/usr/bin/env python3
"""Fit the local Offset model from repeated, confirmed no-X-ray dark MHD frames."""
from __future__ import annotations

import argparse
import csv
import hashlib
import json
import sys
from datetime import datetime, timezone
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "gain"))
from multipoint_gain import check_compatible, parse_mhd  # noqa: E402


def load(path: Path):
    metadata, raw_path, dtype, shape = parse_mhd(path.resolve())
    if metadata.get("DisplayOnly", "0") == "1" or metadata.get("ElementType") != "MET_FLOAT":
        raise ValueError(f"Offset training input must be an un-mapped MET_FLOAT calibration frame: {path}")
    if metadata.get("ExpMode") != "Tomo_Manual" or metadata.get("AppMode") != "Tomo":
        raise ValueError(f"Unsupported mode in {path}: expected Tomo / Tomo_Manual")
    return metadata, np.fromfile(raw_path, dtype=dtype).reshape(shape).astype(np.float32)


def fit(args) -> int:
    paths = []
    with args.manifest.open("r", newline="", encoding="utf-8-sig") as stream:
        reader = csv.DictReader(stream)
        if not reader.fieldnames or "mhd" not in {x.strip().lower() for x in reader.fieldnames}:
            raise ValueError("Offset manifest must contain an 'mhd' column")
        field = next(x for x in reader.fieldnames if x.strip().lower() == "mhd")
        for row in reader:
            value = (row.get(field) or "").strip()
            if value:
                path = Path(value)
                paths.append(path if path.is_absolute() else (args.manifest.parent / path).resolve())
    if len(paths) < args.minimum_frames:
        raise ValueError(f"Need at least {args.minimum_frames} dark frames; found {len(paths)}")
    first_meta, first = load(paths[0])
    arrays = [first]
    for path in paths[1:]:
        metadata, data = load(path)
        check_compatible(first_meta, metadata, path)
        if not np.isfinite(data).all():
            raise ValueError(f"Non-finite dark measurement in {path}")
        arrays.append(data)
    stack = np.stack(arrays, axis=0)
    dark_mean = np.mean(stack, axis=0, dtype=np.float64).astype(np.float32)
    reference = float(np.median(dark_mean))
    residual = (dark_mean.astype(np.float64) - reference).astype(np.float32)
    stability = np.median(np.std(stack.astype(np.float64), axis=0))
    if not np.isfinite(residual).all() or not np.isfinite(stability) or stability > args.maximum_pixel_noise:
        raise ValueError(f"Dark stack failed stability gate: median per-pixel sigma={stability:.6g}")
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    residual_path = out / "offset_residual.npy"
    np.save(residual_path, residual, allow_pickle=False)
    digest = hashlib.sha256(residual_path.read_bytes()).hexdigest()
    geometry = {key: first_meta.get(key, "") for key in (
        "DimSize", "ElementSpacing", "TransformMatrix", "Offset", "CenterOfRotation",
        "AppMode", "ExpMode", "Tube Voltage", "Tube Current")}
    payload = {
        "schema_version": 1,
        "algorithm": "per-pixel_dark_residual_v1",
        "created_utc": datetime.now(timezone.utc).isoformat(),
        "shape_rows_cols": list(residual.shape),
        "geometry": geometry,
        "input_element_type": "MET_FLOAT",
        "input_dtype": "float32",
        "reference_level": reference,
        "median_pixel_noise_sigma": float(stability),
        "minimum_frames": args.minimum_frames,
        "confirmed_no_xray": args.confirmed_no_xray,
        "frames": [str(p) for p in paths],
        "sha256": {"offset_residual.npy": digest},
    }
    (out / "metadata.json").write_text(json.dumps(payload, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    print(f"Offset model created: {out}; frames={len(paths)}; median_sigma={stability:.4g}; reference={reference:.4g}")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--manifest", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--minimum-frames", type=int, default=16)
    parser.add_argument("--maximum-pixel-noise", type=float, default=100.0)
    parser.add_argument("--confirmed-no-xray", action="store_true", required=True,
                        help="affirm that these frames were captured with X-ray output confirmed off")
    args = parser.parse_args()
    if args.minimum_frames < 2 or args.maximum_pixel_noise <= 0:
        raise ValueError("Invalid Offset stability limits")
    return fit(args)


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, ValueError, KeyError) as exc:
        print(f"Error: {exc}", file=sys.stderr)
        raise SystemExit(2)
